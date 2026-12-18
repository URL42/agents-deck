# Plan: read an agent's whole reply on the board

Date: 2026-12-17 · Branch: `feat/reply-page` (from `feat/voice-dictate`; fork only until it's ready for upstream)

## Goal

On a 4" board (LCD-4, LCD-4B), tap an agent's **last answer** on its card. A reading page opens with
the whole reply, its paragraphs and bullets kept. Scroll it with your finger and tap **back** to
return to the card.

Today the card shows at most 5 lines of a flattened, 160-character copy.

## Why it's cut short today (checked in the code)

| limit | where | why it's there |
|---|---|---|
| 1,000 characters, all on one line | `model.AnswerText` (`backend/internal/model/answer.go`) | the deck keeps a short summary for every screen (`LastAnswerMax`) |
| 160 bytes | `Agent.last_answer` in `link.options` | every agent update is one Deck Link frame, and it must fit the smallest boards |
| 5 lines (3 beside subagents) | `layout_big.h`, the card's `lastLines` | room on the card |

None of these should change. The card stays a summary, and the full reply comes separately, only
when you ask for it.

## Approach

### 1. Backend: keep the whole reply, with its lines

- **`model/answer.go`:** split `AnswerText` into two steps:
  - `AnswerLines(md) []string`: the same Markdown clean-up, one entry per line. Bullets become `•`,
    table rows become cells joined by ` · `, and blank lines between paragraphs stay as one empty
    entry.
  - `AnswerText` joins those lines into today's one-line summary (no change in behaviour, and the
    existing tests keep passing).
  - New: `ReplyText(md)` joins them with `\n` and stops at `ReplyMax` = 24,000 characters, ending
    in `…` when cut.
- **`store.Entry`:** a new `Reply string` with the `json:"-"` tag.
  - It is never saved: the transcript rebuild on restart sets it again, as it does `LastAnswer`.
  - It is redacted with `redact.String`, like `LastAnswer`.
  - It is not in `model.Agent`, so `/v1/state` and every board update stay the size they are.
- **Set it where `LastAnswer` is set:**
  - `claude.CommitAnswer`: Claude agents, both the deck's own and those in Rex, cmux, herdr and
    Orca, since those attach the Claude session.
  - `codex.go` (around line 308): Codex threads.
  - With no `Reply` (the demo, an older entry), it falls back to `LastAnswer`.
- **Tests:**
  - `AnswerLines` keeps paragraphs, bullets and code lines.
  - `AnswerText` is unchanged: the current tests pass as they are.
  - `ReplyText` cuts at 24,000 characters.
  - The reply is redacted.
  - The demo falls back to `LastAnswer`.

### 2. The web API and Deck Link, at parity (same PR)

- **Web API:** `GET /v1/agents/{id}/reply` returns
  `200 {"text": "...", "at": "2026-12-17T…Z"}`, the whole reply.
  - `404` for an unknown agent.
  - `204` when it has no answer yet.
  - Scope `view`, like reading the state.
- **Deck Link** carries it in pages, because a frame is at most 4,096 bytes:
  - `message GetReply { string agent_id = 1; uint32 offset = 2; }`, board to deck, `Frame` field
    74.
  - `message ReplyPage { string agent_id = 1; uint32 offset = 2; uint32 total = 3; int64 at_ms = 4;
    string text = 5; }`, deck to board, the typed reply to `GetReply`, field 58.
  - `text` holds at most 3,000 bytes (`link.options` and `limits.go`). The deck cuts each page on a
    UTF-8 character boundary, and `offset` and `total` count bytes.
  - **RAM:** nanopb's `Frame` struct is already 3,800 bytes, because the agent message dominates. A
    3,000-byte page fits inside it, so no board, small or big, needs more RAM. The plan checks this
    with `sizeof` after regenerating.
  - Put both messages at the end of `link.proto`, so the regenerated Go code doesn't renumber
    everything.
- **`link/session.go`:**
  - `Routes` entry `"get_reply": "GET /v1/agents/{id}/reply"`.
  - Handle it with `s.typed(...)`, as `Queue` is: one GET, then cut the page at `offset`.
- **Regenerate both sides** (the tools are installed now).
- **Docs:** the API table in `docs/protocol.md`, the message table in `docs/link/protocol.md`, and
  the 160-byte note. The parity tests check them.

### 3. Board (panel-core, the big layout)

- **Fetching:**
  - Opening the page sends `GetReply{offset 0}`. Each page that arrives asks for the next, until
    `offset + len == total`.
  - The text goes into one buffer of up to 24 KB, in PSRAM when the board has it, otherwise
    internal RAM. If the buffer can't be allocated, the page says "too long for this board".
  - If `at_ms` changes partway through, a newer reply has arrived, so the page starts over.
  - The kit (`deck_link.c/h`, `DeckLink.h`) gets `deck_get_reply(ctx, agent_id, offset)`. The
    typed reply comes to the board through `on_frame`, like any frame (`grid_app.h onFrame`), and
    the page keeps it.
- **The page (`Screen::Reply`):**
  - At the top: the agent's name, and "last answer · 3m ago".
  - Below it, the text in `FONT_M13` at `kLineM` line height, wrapped to the screen width.
  - Wrap once when the text arrives. Keep each line's start in an array (in PSRAM), and draw only
    the lines on screen, so a frame costs the same for a long reply as for a short one.
  - Scrolling:
    - drag with a finger;
    - a flick keeps going and slows down (the same physics the list homes use: `scroll`,
      `velocity`, `animStart`);
    - a thin position bar on the right edge.
  - **back** at the bottom left returns to the card. BOOT and a swipe right do the same, as
    everywhere.
  - While pages arrive, show what has arrived, then "loading…" at the end.
- **Opening it:**
  - On the card, the **last answer** block (label and text) becomes a tap target, `Hit::Reply`,
    when `lastIsAnswer` is set.
  - A **last prompt** block doesn't open anything.
- **Host tests:**
  - Requests follow the pages until `total`.
  - A changed `at_ms` restarts the fetch.
  - The wrap keeps the line breaks and never splits a UTF-8 character.
  - The scroll can't pass the top or the bottom.
  - The card's block opens the page; back returns to the card.
  - Drawing a 24 KB reply touches only the lines on screen.
- Other layouts ignore it for now.

### 4. Docs

- `docs/features.md`, under the board's agent cards: "Tap the last answer to read all of it."
- `README.md`: nothing beyond that features link.

## Design choices (my picks, say if you disagree)

| question | pick | why |
|---|---|---|
| Send the whole reply in every update, or fetch on demand? | **On demand** | An update goes to every board for every change. The full text only matters when you're reading. |
| Keep the reply's line breaks? | **Yes** | A long reply without paragraphs or bullets is hard to read on a small screen. The card's one-line summary stays as it is. |
| How long? | **24,000 characters** (about 8 pages over the link) | It covers nearly every reply, keeps a full fetch under a second over USB or Wi-Fi, and fits easily in the 4B's memory. Longer replies end in "…". |
| Rich text (bold, code blocks in a box)? | **Not now** | Plain text with line breaks is most of the value. Styling needs a small Markdown renderer on the board: a later step if you miss it. |
| The web dashboard too? | **Not in this plan** | It already shows 1,000 characters. It could use the new endpoint later. |

## Architecture check

There's no `ARCHITECTURE.md`; checked against the rules in `AGENTS.md`:

- **Web API ↔ Deck Link parity:** kept. The endpoint, `GetReply`, `ReplyPage` and both regenerated
  sides land in one PR.
- **Security model:** unchanged. A new read endpoint on the existing listeners, under the `view`
  scope. The text is redacted the same way `LastAnswer` already is, so no new data leaves the Mac:
  boards with `view` can already read the first 1,000 characters.
- **Backend stays standard library + protobuf:** yes.
- **No personal names, hosts or paths:** fixtures use made-up replies.
- **New component, no new dependency.** It adds one store field, one endpoint, two link messages
  and one board screen.

No decision record is needed: it follows patterns that already exist (`Queue` / `QueueList` for a
typed reply, a new screen in the big layout).

## Handoff

For the builder, a capable agent on `feat/reply-page`. Stay inside the `AGENTS.md` rules. Everything
else is your call.

- **Read first:**
  - `backend/internal/model/answer.go` and `claude/transcript.go` (`followAnswer`,
    `CommitAnswer`);
  - `codex/codex.go` near `LastAnswer`;
  - `link/session.go` (`typed`, and how `Queue` builds `QueueList`);
  - in `firmware/panel-core/src`: `layout_big.h` (the card's last-answer block, `bigHit`,
    `bigTap`, `bigTouch`), `panel_layout.h` (`PanelUi`, the list scroll fields) and `grid_app.h`
    (`onFrame`).
- **Order:**
  1. backend and tests;
  2. API and `link.proto`;
  3. regenerate, and check the `Frame` size didn't grow;
  4. board and host tests;
  5. docs.
- **Checks:**
  - `cd backend && go vet ./... && go test ./...`;
  - the kit's host tests and `generate.sh --check`;
  - the panel-core host tests (without sanitizers on this Mac);
  - every CI PlatformIO build, and the LCD-4B `idf5` build.
- **On hardware:**
  - flash the 4B (app only);
  - get an agent to write a long reply (over 3,000 characters, so it takes several pages);
  - open it from the card, scroll to the end and back, check the paragraphs and bullets;
  - check a new reply arriving while the page is open.
- **Done when:** the checks pass, the hardware test works, the docs say what it does, and a
  fresh-context reviewer has checked the diff against this plan (embedded, over 100 LOC).

## Open questions

- **Is 24,000 characters enough?** Raising it costs only board memory and fetch time.
- **Should the page also offer talk or send?** That would mean answering from the reading page. I'd
  leave it out at first.
- **Do the board's fonts have every character replies use?** Arrows, em dashes, box drawing in
  code. Check how `textWrapped` draws a character the font lacks, and map the common ones.
