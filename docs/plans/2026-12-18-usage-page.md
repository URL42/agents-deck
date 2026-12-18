# Plan: the 5-hour window and a usage page on the board

Fork only: not for upstream as it stands (it changes what upstream chose to show).

## Goal

On the 4" board (big layout), see how much usage is left now (the 5-hour window) as well as this
week, without opening the Mac:

1. **The corner warns about the 5-hour window.** The home screen's usage corner keeps showing the
   week, but switches to the 5-hour window when that is the one about to stop you ("5h 86%", orange).
2. **Tap the corner for a usage page.** Every account the deck knows, each window as a bar with its
   percent and when it resets. Back, BOOT or a swipe right goes home.

## What's there today (checked in the code)

- **The Mac has both windows.** `backend/internal/limits` reads `five_hour` and `seven_day` from
  Claude Code's status line (and `5 hours` / `week` from Codex rollouts). `Book.State` marks
  `five_hour` `Hidden` (`limits.go:158`): kept in the JSON, left out of the set's `level`, sorted
  last (`order`).
- **Deck Link drops it.** `limitsPB` (`link/convert.go`) skips hidden windows, so boards only ever get
  the week, per-model weeks and spend. `LimitWindow` has no `hidden` field.
- **The board shows the week only.** `usage.h`: `usageWeek` picks the window labelled "week";
  `usageCorner` picks up to two sets (the account in use, then the one nearest its limit). In
  `layout_big.h`, `usageCornerAt` draws the corner at the bottom left of the home screen, beside the
  page bars, and `usageRow` draws "usage · claude" with a 20-segment bar on an agent's page. The
  corner isn't tappable.
- **Room on the wire:** `link.options` already allows 4 sets of 4 windows, so the largest `Limits`
  frame grows only by the new bool (2 bytes a window).

## Approach

### 1. Deck Link: send the 5-hour window, marked (proto, same PR)

- `link.proto`: `LimitWindow` gets `bool hidden = 7; // not one of the windows boards show by
  default (the 5-hour window): for a page that lists them all`.
- `limitsPB`: stop skipping hidden windows; set `Hidden: w.Hidden`. The order stays as `Book.State`
  gives it (week first, hidden last), so when a set has more than 4 windows the clip drops the 5-hour
  one first.
- The web API already returns `hidden` in `/v1/state` `limits`: **no API change**, parity holds
  (the field mirrors JSON `hidden`).
- Regenerate both sides (`protoc` via `go generate`, nanopb via `generate.sh`), and update the
  largest-frame number in `docs/link/protocol.md` if the test says it changed.
- **Older boards** get one more window they don't know is hidden. `usageWeek` finds the week by its
  label, so they keep showing the week. The one difference: a set whose only window is the 5-hour
  one (no week reported yet) would show it in place of the week. That's rare and harmless, and all
  boards on this fork get the new firmware anyway.

### 2. Board model (`model.h`, `deck_model.h`, `usage.h`)

- `LimitWin` gets `bool hidden` (fits in the existing padding); `limitsFromLink` copies it.
- `usageWeek` skips hidden windows (its fallback "first window" too), so nothing that shows the week
  can pick the 5-hour one by mistake.
- New `usageFive(set)`: the window whose label is "5 hours" (hidden), or null.
- New `usageNow(set)`: the window that matters now: the 5-hour one when it is hot (80% or more, not
  stale) **and** above the week's percent, else the week. One rule, used by the corner and the agent
  row.
- `usageCorner` keeps choosing sets the same way, but its "nearest the limit" score uses
  `usageNow`, so an account about to hit its 5-hour window counts as near.

### 3. The corner and the agent row (`layout_big.h`)

- `usageCornerAt` draws `usageNow` for each of its two sets. The 5-hour one reads "5h 86%" (orange,
  as hot values are now); the week reads as today ("61%"), so nothing changes until the 5-hour
  window matters.
- `usageRow` (agent page) does the same: its label becomes "usage · claude · 5h" and the bar shows
  the 5-hour percent when that's the hotter one.
- The corner gets a tap target: `Hit::Usage`, the corner's drawn width plus padding, from under the
  grid to the screen's edge (24 px at 480 × 480: taller would take taps from the last row of tiles),
  stopping short of the first page bar. It's only there when the corner shows something.
- (Built:) a set with only its 5-hour window shows that one ("5h 14%"), and the board keeps each
  set's report time (`LimitSet.asOf`) for the page's "last report" line.

### 4. The usage page (`Screen::Usage`)

- `panel_layout.h`: `Screen::Usage`, `Hit::Usage`. No new state struct: the page draws from
  `Fleet.limits`, which the deck keeps current.
- Tap the corner → `Screen::Usage`. Back button, BOOT, or a swipe right → `Screen::Home`, the same
  way the reading page leaves.
- Layout (480 × 480, the reading page's head and foot):
  - head: "usage", and how old the newest report is ("as of 3 min ago": usage only moves while an
    agent in that account runs, so this says how fresh it is);
  - per set, in the deck's order (Claude accounts first): the account's colour mark and name
    (`usageName`), then one row per window, **week first, 5-hour second**, then the rest
    (per-model weeks, spend):
    `week     ████████████░░░░░░░░  61%  resets thu 09:00`
    `5 hours  ███░░░░░░░░░░░░░░░░░  14%  resets 16:40`
    using the 20-segment bar from `usageRow`, orange when hot, and `usageWhen` for the reset time;
    "out · thu 06:34" and "-" (stale) as `usageValue` already writes them;
  - foot: the back button.
- What fits: 4 sets × 4 windows is at most 20 rows; at 24 px that's tight. Draw what fits and end
  with "+N more" when a set doesn't fit. No scrolling: one or two accounts with two or three windows
  each is the normal case.
- `bigTick` needs nothing new: a `Limits` frame redraws the screen like any fleet change.

### 5. Docs

- `docs/link/protocol.md`: the Usage limits bullet says the 5-hour window comes too, marked `hidden`.
- `docs/features.md`: a short section on the board's usage: the corner (week, or 5 hours when that's
  the nearer limit), the usage page, and that sessions report usage only with the deck's status line
  ("Report usage from every Claude session").

## Design choices (my picks, say if you disagree)

| Question | Pick | Why |
|---|---|---|
| When does the corner show the 5-hour window? | **Hot (80%+) and above the week** | Most of the time the week is what matters. This shows the 5-hour one only when it's the one about to stop you. |
| Send the 5-hour window to every board, or ask? | **Every board, marked `hidden`** | A new field group to ask for it costs more than it saves. Older boards still pick the week by its label. |
| Same rule on the agent page's usage row? | **Yes** | One rule (`usageNow`) in two places: the corner and the row can't disagree. |
| Scroll the usage page? | **No, "+N more"** | One or two accounts fit easily. Scrolling can come later if needed. |
| The browser and menu bar app? | **Not in this plan** | They already get `hidden` windows in the JSON; showing them there is Flutter work, a separate step. |

## Architecture check

There's no `ARCHITECTURE.md`; checked against the rules in `AGENTS.md`:

- **Web API ↔ Deck Link parity:** kept. The JSON already has `hidden`; the new proto field mirrors
  it. Both regenerated sides land in the same commit. No new endpoint.
- **Security model:** unchanged. The same `FIELDS_LIMITS` frames, the same scopes. The 5-hour
  percent is no more sensitive than the week's, which boards already get.
- **Backend stays standard library + protobuf:** yes (a one-line change in `convert.go`).
- **No personal names, hosts or paths:** test fixtures use made-up accounts ("work", "home").
- **No new component or dependency:** one proto field, one board screen.

No decision record is needed: it follows patterns that exist (an optional window field, a new
screen in the big layout like the reading page).

## Handoff

For the builder, a capable agent on a new branch `feat/usage-page` from `feat/reply-page` (it
regenerates the same proto files). Stay inside the `AGENTS.md` rules. Everything else is your call.

- **Read first:**
  - `backend/internal/limits/limits.go` (`State`, `order`) and `link/convert.go` (`limitsPB`);
  - `firmware/panel-core/src/usage.h`, `model.h` (`LimitWin`, `LimitSet`), `deck_model.h`
    (`limitsFromLink`);
  - in `layout_big.h`: `usageCornerAt`, `usageRow`, `bigHit`, `bigTap`, `bigTouch`,
    `bigButton`, and how `Screen::Reply` is entered and left (`bigLeaveReply`);
  - `tests/test_big.cpp` (the usage and reply blocks).
- **Order:**
  1. proto field, `limitsPB`, regenerate, Go tests;
  2. board model and `usageNow`, with host tests;
  3. corner and agent row;
  4. usage page, its hit and leaving;
  5. docs.
- **Checks:**
  - `cd backend && go vet ./... && go test ./...`;
  - the kit's host tests and `generate.sh --check`;
  - the panel-core host tests (without sanitizers on this Mac);
  - every CI PlatformIO build, and the LCD-4B `idf5` build.
- **Tests to add:** `limitsPB` sends the 5-hour window with `hidden`; `usageWeek` never returns a
  hidden window; `usageNow` picks the 5-hour one only when hot and above the week (and not when
  stale); the corner shows "5h 86%"; tapping the corner opens the page and back/BOOT/swipe leave it;
  the page draws a row per window with its reset time, and "+N more" when sets don't fit.
- **On hardware:**
  - flash the 4B (app only);
  - check the corner still shows the week;
  - tap it: the page shows week and 5 hours with reset times;
  - leave by back, BOOT and swipe.
  The corner switching to 5 hours can't be forced on real usage: a host test covers it.
- **Done when:** the checks pass, the hardware test works, the docs say what it does, and a
  fresh-context reviewer has checked the diff against this plan (embedded, over 100 LOC).

## Open questions

- **"Current" might mean something else to you:** today's tokens or cost rather than the 5-hour
  window. The deck has per-agent tokens and cost (`FIELDS_NUMBERS`), not a total for the day. Say if
  that's what you meant; it would be a different plan.
- **Codex:** it reports its own 5-hour and week windows, which get the same treatment. Its rows show
  under "codex".
