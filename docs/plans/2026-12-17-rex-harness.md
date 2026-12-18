# Plan: Rex as an agents deck harness

Date: 2026-12-17 · Branch: `feat/rex-harness` (from `main`; fork only until it's ready for upstream)

## Goal

Claude Code sessions running in Rex panes show up on the deck (web, menu bar, the LCD-4B) by
themselves, with their real state, and you can **answer** a permission or question, **interrupt**, and
**open in Rex** from any screen, the board included. Today they only appear if added by hand, and
can't be answered from the deck.

## What Rex gives us (checked on this Mac, Rex 0.1.0-preview.25, API revision 24)

Each harness needs, per [docs/harnesses.md](../harnesses.md): a list of agents with stable ids, their
state, the Claude session, the screen as text, typing and keys, and focus. Rex has all of them, in
documented commands:

| need | Rex |
|---|---|
| agents with stable ids | `rex ls --json` → sessions; `rex block ls -s S --json` → panes (`block:…` ids stay the same when a tab moves) |
| which panes run Claude | block method `process`: the foreground process's `pid`, `argv0` (`claude`), `cwd` |
| state | block method `program_status`: Claude Code reports itself (`app: "claude-code"`) with `state` `idle` / `working` / `done` / `blocked`, and for blocked a `kind`: `permission` / `question` |
| the Claude session | the pane's Claude `pid`, matched against the deck's own live list (`claude.Live`), as the herdr watcher already does |
| screen | `rex capture -b BLOCK --trim` |
| typing, keys | `rex send -b BLOCK TEXT`, `rex send-key -b BLOCK KEY` (`escape` to interrupt) |
| focus | `rex focus` the pane's tab, plus a client action to show the session in the Rex app |

State mapping: `working` → running; `blocked` → waiting (the prompt read from the screen by the deck's
existing `screenPrompt`); `done` → idle and unseen (the "hungry" tile); `idle` / unknown → idle.

## Approach

Follow `docs/harnesses.md`, modelled on the cmux and herdr harnesses:

1. **`backend/internal/rex/`**: the client. It runs the `rex` CLI with short timeouts (Go stdlib
   `os/exec`, no new modules). `Panes()` returns every local pane running Claude with its block id,
   session id and label, pid, cwd and status. Plus `Capture`, `Send`, `SendKey`, `Focus`.
2. **`backend/internal/daemon/rexwatch.go`**: polls every 2 s, puts each Claude pane on the board as an
   external agent, `App: "rex"`, id `r` + hash of the block id. Maps state, attaches the Claude session
   by pid (`claude.Tail` for model, context, cost; subagents). `"rex": false` in `config.json` turns it
   off.
3. **`harnessOf` case `"rex"`** in `harness.go`: send, interrupt, focus, hide, prompt.
4. **Docs**: README harness table, `docs/features.md` section, `app` field comments in `link.proto`
   and `docs/protocol.md` (comment only).
5. **Tests**: a fake `rex` on `PATH` in a temp dir, as the guide says. Mapping, a question and its answer,
   a stale answer refused, interrupt, hide and come back, the tile leaving when the pane closes.

### The one real design choice: how to read Rex every 2 s

| option | calls per poll | notes |
|---|---|---|
| **A. a Lua script, `rex do -`** (recommended) | 1 process | One script walks sessions → blocks → `process` + `program_status` and prints JSON. Rex documents Lua scripting, and its API has `session`, `block` and `call`. To check first: that a script can call block methods. |
| B. plain CLI calls | 2 + sessions + 2 × panes (about 30 now) | Simplest, documented. About 15 process starts a second, all the time: too heavy as the only way. Kept as the fallback if A can't call block methods. |
| C. `rex events --json` stream | 1 long-lived process | Cheapest, instant updates. But needs a snapshot at start, reconnects, and parsing a stream. Worth it later if polling shows lag. |
| D. Rex's socket directly | none | Undocumented protocol; Rex's own guide says not to. No. |

Only panes on this Mac are read (`host_id` of the local server): a Claude in a pane over `ssh` or on a
`rex -S` host has its transcript on another machine.

## Steps

1. **Go toolchain**: `brew install go` (the backend needs Go; a tool on your Mac, not a new dependency
   of the project).
2. **Spike**: the Lua script on your real sessions. Confirm block methods from Lua, the status states
   Claude reports while working and while blocked on a permission, and `capture` of a pending prompt.
3. **Client, watcher, harness case, tests**, as above. `go vet ./... && go test ./...` clean.
4. **Run it for real**: build `agentctl`. Stop the app's bundled service, run ours (`agentctl serve`),
   and check from the web dashboard and the LCD-4B: a Rex Claude tile appears and shows working; a
   permission shows its options and an answer from the board reaches Claude; interrupt; open in Rex;
   hide; closing the pane removes the tile. Then decide how to keep running our build (open question
   below).
5. **Docs**, then a **fresh-context review** (agent logic: required) and one simplification pass.
6. **Commit** after you confirm.

## Open questions

- **Running your own `agentctl` day to day.** The app starts the `agentctl` inside its bundle. To use
  the Rex build all the time: `./install.sh --source` (the repo's documented way; check what it
  replaces), or keep it on the fork until upstream takes the harness and ships it in a release.
- **Answering a question form** (several tabs) relies on the deck's shared `screenPrompt`, tested on
  cmux and herdr. Rex shows the same Claude Code screen, so it should work unchanged; step 4 checks.

## Architecture check

Rules from `AGENTS.md` (no `ARCHITECTURE.md` in this repo):

- Backend stays Go stdlib plus protobuf: yes, `os/exec` and `encoding/json` only.
- Web API and Deck Link parity: no new endpoint or Agent field; `app` is an existing string. Only the
  `link.proto` comment changes, then both sides regenerate (needs `protoc` and nanopb's generator; if
  they're missing, that comment waits for the upstream PR).
- Security model unchanged: the deck reads and types into Rex panes on this Mac only, through Rex's
  own CLI, the same trust the deck already takes with cmux, herdr and Orca. It changes no Rex setting.
- No personal paths, host names or user names in code, tests or docs (tests use made-up ids and
  `/tmp`-style paths).

## Handoff

For the builder: add a harness exactly as `docs/harnesses.md` says, using `internal/cmux` and
`internal/daemon/cmuxwatch.go` as the shape and `herdrSession` for matching a pane's pid to a live
Claude session. Call Rex only through the `rex` CLI. Keep every call under a few seconds and turn Rex
errors into ones a person can act on ("Rex isn't running", "rex not found"). Use the letter `r` for
ids. Stay inside `AGENTS.md`'s rules. Done means step 3's tests pass and step 4's checks pass on real Rex
sessions with the board attached.
