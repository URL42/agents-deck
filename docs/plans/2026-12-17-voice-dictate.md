# Plan: talk to an agent from the board (dictation through Wispr Flow)

Date: 2026-12-17 · Branch: `feat/voice-dictate` (from `feat/rex-harness`; fork only until it's ready for upstream)
Research: [docs/research/2026-12-17-voice-commands.md](../research/2026-12-17-voice-commands.md), Option A3

## Goal

On an agent's card on the board, tap **talk**. The deck brings that agent's terminal (or the Claude
app) to the front on the Mac and starts Wispr Flow's hands-free dictation. You speak. Tap **talk**
again: Flow stops and types your words into the agent's prompt. A **send** button then presses
Return. This works for every agent the deck can focus: iTerm, Terminal, cmux, herdr, Rex and the
Claude app.

This is phase 1 of voice. The Mac's microphone listens, and Wispr's cloud transcribes, as it already
does for you every day. Phase 2 (the board's own mic, transcribed by a Whisper server you choose) is
the research's Option B. It gets its own plan.

## What's already proven (2026-12-17, Wispr Flow 1.6.1882)

- `open -g -b com.electron.wispr-flow wispr-flow://start-hands-free` starts hands-free dictation.
  `…/stop-hands-free` stops it, and Flow types the text into whatever has focus.
- **`-g` is required.** Without it, `open` brings Flow's own window forward and the text lands there.
- Flow ignores the stop link unless it is in hands-free mode, so a stray stop does no harm. This is
  Flow's own check, found in its app bundle.
- Flow keeps no state we can read: no API and no log on disk. The deck can't ask whether Flow is
  listening, so it keeps its own record of what it started.

## Approach

### 1. Backend: `dictate` (Go standard library only)

- **Config**, in `config.json`, off unless set:
  ```json
  "dictation": {
    "app": "com.electron.wispr-flow",
    "start": "wispr-flow://start-hands-free",
    "stop": "wispr-flow://stop-hands-free",
    "max_seconds": 120
  }
  ```
  Nothing names Wispr in the code. The README gives this block as the Wispr example. Any dictation
  app that starts and stops from a URL fits the same block.
- **`backend/internal/daemon/dictate.go`** keeps one active dictation: the agent and when it started.
  - **start(agent):**
    - If another agent is dictating, stop that first.
    - Focus the agent through its harness's existing `focus`.
    - Wait about 300 ms, then `open -g -b <app> <start>`.
    - Arm a timer: after `max_seconds` the deck stops by itself, in case the board went away.
  - **stop(agent):**
    - Focus the agent again, so the text lands in its prompt even if you clicked elsewhere meanwhile.
    - Run `open -g -b <app> <stop>`, then clear the record.
  - **enter(agent):** press Return in the agent's terminal through its harness. This is the "send"
    after you've seen the words arrive. It needs a small addition to `harness` (a `key` func, or
    `send` with Return): check what each harness already has. The Claude app and Codex app threads
    have no key path, so there `enter` returns 409 and the board hides **send**.
  - Dictation is allowed wherever `focus` is.
  - Runs `open` through `os/exec`, as `focusLive` already does.
- **Tests:**
  - A fake `open` on `PATH`, as the Rex tests fake `rex`.
  - Cases:
    - start then stop runs focus and then the right URL, with `-g`;
    - a second start stops the first;
    - the timer stops by itself;
    - with dictation off, every call is refused;
    - `enter` on an app-only agent returns 409.

### 2. The web API and Deck Link, at parity (same PR)

- **Web API:** `POST /v1/agents/{id}/dictate` with body `{"do": "start" | "stop" | "enter"}`.
  - Scope `act`, like `focus`.
  - Responses:
    - `204` on success;
    - `404` when there is no such agent;
    - `409` when dictation is off, or `enter` has no key path for this agent.
- **Telling the board dictation is on:** `GET /v1/state` gets `"server": {…, "dictation": true}`.
  The link's `Server` gets `bool dictation = 5`. The board only learns it in `SnapshotBegin`, which
  is fine: the setting changes only on restart.
- **`link.proto`:**
  - `message Dictate { string agent_id = 1; DictateDo do = 2; }` and an enum
    `DictateDo { DICTATE_START = 0; DICTATE_STOP = 1; DICTATE_ENTER = 2; }`.
  - `Frame` field `dictate = 73` in the "more commands" block, commented `// POST /v1/agents/{id}/dictate`.
- **Limits:** `link.options` gets `Dictate.agent_id max_size:12`, and the Go limits table in
  `backend/internal/link/limits.go` matches it.
- **`backend/internal/link/session.go`:** map `Frame_Dictate` to the HTTP call, as `Focus` is
  mapped.
- **Regenerate both sides:**
  - Go: `protoc`, as in `backend/internal/link/generate.go`.
  - Firmware: `firmware/deck-link/tools/generate.sh` (nanopb).
  - **Needs `protoc`, `protoc-gen-go` and nanopb on this Mac.** None is installed (a backlog item
    already). Install them with Homebrew and `pip`: these are build tools, not dependencies of the
    deck. Ask before installing.
- **`docs/protocol.md`:** the API table row, the `server.dictation` field, and the scope table
  (`act`). The parity tests check the table against Deck Link.

### 3. Board firmware (panel-core, the big layout: LCD-4 and LCD-4B)

- `deck_cmd.h`: `DeckCmd::Dictate` with a start/stop/enter argument. Guard it with
  `#ifdef agentsdeck_link_v1_Frame_dictate_tag`, as `kCanHatch` is.
- `model.h` / `deck_model.h`: keep `Server.dictation` in the fleet.
- **`layout_big.h`, an agent's card:**
  - A square **talk** button (`kBtnH` wide) between **back** and the rest of the row, only when
    `dictation` is on and the agent isn't the deck's own demo.
  - **talk** is a toggle. Tap it to start: the button shows **listening** in the accent colour, with
    a seconds counter. Tap again to stop, and the button turns into **send** for 30 s.
  - **send** sends `enter`.
  - Leaving the card while listening sends `stop`.
  - On a question that wants free text (`kind == "input"`, the orange page), the same button sits by
    "open in …". That's where talking helps most.
- The board's "listening" is local. The deck's timer is the backstop if the board resets.
- **Host tests:** the button is there only with `dictation`; the toggle sends start, then stop; leaving
  the card sends stop; **send** sends enter.
- Other layouts (round, small tiles) ignore `dictation` for now.

### 4. Docs

- `docs/features.md`: a "Talk to an agent" section. Say what it does from your side, that the Mac's
  mic and your dictation app do the listening, and the Wispr Flow example config.
- `README.md`: one line in the features list.

## Design choices (my picks, say if you disagree)

| question | pick | why |
|---|---|---|
| Toggle on screen, or hold BOOT to talk? | **On-screen toggle** now; BOOT hold later | BOOT already means "back", and held for 5 s it offers to forget Bluetooth. Hold-to-talk would collide with that. A toggle works on every touch board. |
| Press Return automatically after stop? | **No: a separate send** | Flow types a second or two after stop, and the deck can't see when it's done. A send button is also the confirm step the research asked for. You glance at the Mac, or at the screen on the card for Rex and cmux agents, before sending. |
| Wispr only, or any app? | **Any app that starts and stops from a URL**, Wispr as the documented example | Keeps the code provider-neutral. Wispr is a choice in config, not in code. |
| Where does `max_seconds` live? | Deck side, 120 s default | The board can lose power or Wi-Fi mid-dictation; the deck still stops Flow. |

## Phases

1. **This plan:** talk, stop and send on the card, through Wispr, for the LCD-4B (and LCD-4).
2. BOOT hold-to-talk on the 4B, if the toggle feels slow in use.
3. Option B, the board's own mic: its own plan. The mic test already passed.

## Architecture check

This repo has no `ARCHITECTURE.md` or decision records. It's an upstream project, and its rules
live in `AGENTS.md`. Checked against them:

- **Web API ↔ Deck Link parity:** kept. The endpoint, the `Server` field and `Dictate` land in the
  same PR, and both sides are regenerated.
- **Security model:** unchanged.
  - No new listener and nothing new on the network.
  - The endpoint sits on the existing listeners behind the `act` scope.
  - The deck only runs `open` with the two URLs from your own config, so a board can't make it
    open arbitrary URLs.
- **Backend stays standard library + protobuf:** `os/exec`, `time`, nothing new.
- **No personal names, hosts or paths:** the code has none. Tests use a fake app id
  (`dev.example.dictate`) and made-up URLs.
- **Provider-neutral (your rule):** the speech provider is whatever dictation app you configure. The
  code has no Wispr-specific path.
- **New component, no new runtime dependency:** `dictate.go` and one config block. Build tools
  (`protoc`, nanopb) are needed to regenerate, not to run.

Proposed decision (fork-only; recorded here because the repo keeps no decision records):

> **The deck may drive a dictation app on the Mac through URL links from the user's config.** It
> never sends audio anywhere itself in this phase. Which app, and so which speech provider, is a
> config choice.

## Handoff

For the builder, a capable agent working on `feat/voice-dictate`. Stay inside the `AGENTS.md`
rules above. Everything else is your call.

- **Read first:**
  - `docs/harnesses.md`;
  - `backend/internal/daemon/harness.go` and `live.go` (`focusLive`);
  - `backend/internal/link/session.go` (how `Focus` maps to HTTP);
  - `firmware/panel-core/src/layout_big.h` (`big_detail`, the button row) and `deck_cmd.h`
    (`kCanHatch`, the pattern for a new command).
- **Order:**
  1. Backend and tests.
  2. API and `link.proto`.
  3. Regenerate (ask before installing the tools).
  4. Firmware and host tests.
  5. Docs.
- **Checks:**
  - `cd backend && go vet ./... && go test ./...`;
  - the panel-core host tests (build them without sanitizers on this Mac: ASan hangs at startup);
  - the PlatformIO builds of every CI board;
  - the LCD-4B `idf5` build.
- **On hardware:**
  - flash the 4B app only (`agentctl flash <port> firmware.bin -offset 0x10000`);
  - talk to one Rex agent and one iTerm or Terminal agent;
  - check the words land in the right prompt and **send** submits them;
  - check that leaving the card mid-dictation stops Flow.
- **Done when:** the checks pass, the hardware test works, the docs say what it does, and a
  fresh-context reviewer has checked the diff against this plan (agent logic, embedded, over 100 LOC).

## Open questions

- **Does Wispr's own "press enter" voice command work?** If you could end with "press enter", the
  send button would be optional. I haven't tested it; ask before relying on it.
- **Which agents do you dictate to most?** For Codex app threads and the Claude app, **send** can't
  press Return (no key path), so you'd press it on the Mac. Is that acceptable for now?
- **Is 120 s a fine automatic stop?**
