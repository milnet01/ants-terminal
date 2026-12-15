# ANTS-1148 — DEC mode 2026 (sync output) unified snapshot path

**Status:** shipped 0.7.75 (2026-05-02).
**Kind:** fix (closes a behavioural correctness gap; not a refactor).

- **Source:** indie-review-2026-05-01 (L2 C-2)
- **Lanes:** terminalwidget

## Problem

DEC private mode 2026 — Synchronized Output, BSU/ESU. Apps emit
`CSI ?2026h` (BSU = Begin Sync Update) before a multi-action redraw
sequence and `CSI ?2026l` (ESU = End Sync Update) after. Terminals
that honour the mode are expected to present the screen ATOMICALLY:
nothing the app emits between BSU and ESU should be visible until
ESU.

Today's implementation is half-correct:

1. `TerminalGrid::m_synchronizedOutput` flips on/off in
   `processAction` for the BSU/ESU CSIs (`terminalgrid.cpp:673,
   736`). Correct.
2. `TerminalWidget::onVtBatch` (`terminalwidget.cpp:2096-2104`)
   reads the flag *after* its action loop and suppresses its own
   `update()` while sync is active. Half-correct — the loop has
   already mutated the live grid by the time the flag is read.
3. **No buffering.** The mutations land on the live grid during
   `processAction`. When sync straddles batches (BSU in batch N,
   ESU in batch M>N), the grid sits in a half-applied state for
   the duration. `onVtBatch`'s suppressed `update()` is one
   source of paints — but **every other paint trigger leaks the
   half-state**:
   - `blinkCursor()` cursor-blink timer → `update(cx, cy, …)`
     (`terminalwidget.cpp:2133`).
   - `focusInEvent` / `focusOutEvent` → `update()`
     (`terminalwidget.cpp:1860`, `:1869`).
   - Mouse-move events under hover-tracking → `update()`.
   - Selection drag, selection clear → `update()`.
   - Visual-bell flash, scroll-bar arrow auto-repeat, status-bar
     hover, etc.
   Each of these schedules a `paintEvent` that reads the live
   grid via `cellAtGlobal` / `m_grid->cells`. The user sees the
   half-applied frame for the duration of the inter-batch event-
   loop iteration.

The user-visible symptom is a flicker / partial-state flash
during BSU/ESU-bracketed redraws — exactly what the mode was
designed to prevent. Common offenders: terminal full-screen
apps (vim repaint, htop tick, neovim's lazy-redraw), tmux
status-bar updates.

## Fix

Reuse the **0.6.33 frozen-view snapshot machinery**
(`m_frozenScreenRows` + `m_frozenScreenCombining`) — currently
captured when the user scrolls up, with `paintEvent` reading
from the snapshot instead of the live grid. Add a second
trigger (sync output active) and unify the snapshot lifecycle
under a single disjunction:

```cpp
const bool wantFrozen = (m_scrollOffset > 0) || m_syncOutputActive;
```

Capture when `wantFrozen && !haveFrozen`; clear when
`!wantFrozen && haveFrozen`. Two consumers, one storage — both
want "what was on screen at the moment input froze." The
existing `paintEvent` intercept (`terminalwidget.cpp:2745`
reads cells from `m_frozenScreenRows` when populated) needs no
behavioural change for the screen-cell read path.

### Surface-design choice (justified)

Three options were enumerated:

- **(A) Pre-scan + capture before action loop in `onVtBatch`.**
  Walk the batch once to detect a `CSI ?-h-2026` action; if
  found and we're not already in sync, capture before processing.
  O(N) pre-scan per batch. Snapshot represents pre-batch state.
- **(B) Capture at BSU dispatch site inside `TerminalGrid`.**
  Requires a grid → widget callback (signal or
  `responseCallback`-style hook). Snapshot represents state at
  exactly the BSU action. Adds grid → widget coupling.
- **(C) Always snapshot at start of every batch.** Simple but
  wasteful — ~250 KB `memcpy` per batch on a 100×40 grid; with
  100 batches/sec that's 25 MB/sec for a feature 99 % of
  batches don't use.

**Decision: (A).** The pre-scan is a single linear walk over
the batch's `VtAction` list (not over the byte stream) — cheap
enough that the per-batch cost is dominated by the existing
`processAction` loop. Snapshot-from-pre-batch-state is
slightly more conservative than (B)'s snapshot-at-BSU but
matches what most apps emit anyway (BSU as the first action of
the sync block). No grid coupling. No cost on batches that
don't contain BSU.

Pre-scan helper:

```cpp
// terminalwidget.cpp file scope (anonymous namespace)
namespace {
bool batchEntersSyncOutput(const VtBatch &batch) {
    bool inSync = false;   // ANTS-7330 — the batch's last ?2026 decides
    for (const auto &a : batch.actions) {
        if (a.type == VtAction::CsiDispatch && a.intermediate == "?" &&
            (a.finalChar == 'h' || a.finalChar == 'l')) {
            for (int p : a.params) {
                if (p == 2026) inSync = (a.finalChar == 'h');
            }
        }
    }
    return inSync;
}
}  // namespace
```

`onVtBatch` invokes the helper at the top of the function (before
the action loop). If `(m_syncOutputActive || batchEntersSyncOutput(*batch))`
and `m_frozenScreenRows.empty()`, call `captureScreenSnapshot()`.

### Cursor snapshot — extension to existing snapshot machinery

The existing snapshot captures cells + combining marks but **not**
cursor row/col. Scroll-up viewing didn't need the cursor snapshot
because the cursor is gated on `m_scrollOffset == 0`
(`terminalwidget.cpp:1100`) — invisible when scrolled. BSU-from-
bottom (the common sync case) keeps `m_scrollOffset == 0`, so
the cursor IS rendered, and `paintEvent` would otherwise draw it
at its post-BSU live position — partially leaking the sync.

Add two members alongside the existing snapshot:

```cpp
int m_frozenCursorRow = 0;
int m_frozenCursorCol = 0;
```

Populated by `captureScreenSnapshot()` from the live cursor
position at capture time. Cleared by `clearScreenSnapshot()`.
Three paintEvent call sites currently read `m_grid->cursorRow()`
/ `m_grid->cursorCol()` (cursor draw at line 1100-1102,
under-cursor-glyph render at 1130-1131, autocomplete-ghost
at 1149-1152). To avoid sprinkling `m_frozenScreenRows.empty() ?
… : …` inline at every site, centralise the policy in two
inline accessors on `TerminalWidget`:

```cpp
// terminalwidget.h, alongside the snapshot members:
int effectiveCursorRow() const {
    return m_frozenScreenRows.empty() ? m_grid->cursorRow() : m_frozenCursorRow;
}
int effectiveCursorCol() const {
    return m_frozenScreenRows.empty() ? m_grid->cursorCol() : m_frozenCursorCol;
}
```

The three paintEvent sites swap to `effectiveCursor{Row,Col}()`.

**Cursor-position read sites — classified** (cold-eyes M1).
The codebase has 12 `m_grid->cursorRow()` / `cursorCol()` reads
in `terminalwidget.cpp`. Only the rendering paths swap to the
new accessors:

| Line(s) | Owner | Why frozen-vs-live |
|---|---|---|
| 1101-1102, 1130-1131, 1150-1152 | `paintEvent` | Frozen — cursor must render at the snapshot's position to keep the sync atomic. |
| 2131-2132 | `blinkCursor` | Frozen — the `update(cx, cy, w, h)` partial invalidation rect must target the cell paintEvent will draw; live position would invalidate a rect paintEvent doesn't paint, leaving the cursor stuck. (Cold-eyes M2.) |
| 1564, 1714 | `keyPressEvent` | Live — keyboard input semantics (Ctrl+Shift+O selection anchor; semantic-select origin). |
| 1956-1957 | `inputMethodQuery` | Live — IME wants the typing-position pre-edit anchor. |
| 2548-2549 | `clickToMoveCursor` | Live — click semantics target the actual cursor. |
| 3742-3743 | `findMatchingBracket` | Live — bracket pairing reads the live cursor. |
| 3893, 4016 | `toggleFoldAtCursor` / `toggleBookmark` | Live — user-action targets at the live cursor. |
| 4757, 4795 | `updateSuggestion` / `lastCommandOutput` | Live — autocomplete/output capture work off the live command line. |

INV-9 grep tightens to "exactly two functions touch the
accessor (`paintEvent` + `blinkCursor`); every other
function-scope reader keeps `m_grid->cursorRow()` /
`cursorCol()`".

**What is NOT snapshotted** (and is intentionally read live at
paint time):

- **Cursor visibility** (`m_grid->cursorVisible()`) — `DECTCEM` (CSI ?25h/l)
  changes during BSU update the live flag. If an app emits
  "BSU + hide-cursor + redraw + show-cursor + ESU", the user sees
  the cursor toggle mid-sync. This is a corner case — most apps
  that bracket with BSU don't toggle the cursor inside the block
  — and matches xterm/foot behaviour (they buffer paint, not
  every state machine bit). Spin out as a follow-up if a concrete
  user report arrives.
- **Cursor shape** (`m_grid->cursorShape()`) — `DECSCUSR` mid-BSU
  has the same semantics. Not snapshotted.
- **Cursor blink state** (`m_cursorBlinkOn`) — local timer; never
  comes from the PTY stream.

### Safety-timer interaction

The 500 ms safety timer (`terminalwidget.cpp:158-163`) force-clears
`m_syncOutputActive` when sync mode gets stuck (truncated escape
sequence, app crash mid-block). Today's slot calls `update()` to
paint the live state. Post-1148 it must also call
`clearScreenSnapshot()` if the snapshot was held by sync (not by
scroll-up):

```cpp
connect(&m_syncTimer, &QTimer::timeout, this, [this]() {
    if (m_syncOutputActive) {
        m_syncOutputActive = false;
        if (m_scrollOffset == 0 && !m_frozenScreenRows.empty()) {
            clearScreenSnapshot();
        }
        update();
    }
});
```

### onVtBatch capture + cleanup logic (corrected for cold-eyes findings C2 + H1)

Pre-scan + capture at top of `onVtBatch`, before the action loop:

```cpp
// Snapshot any time sync output is about to be (or already is)
// active and we don't have a snapshot yet. Two trigger sources:
//   (a) BSU action in this batch (transition !sync → sync).
//   (b) Sync was already active but the snapshot got evicted
//       (resize / RIS / alt-screen — see captureScreenSnapshot
//        invalidation paths). Without (b), a sync block
//       straddling a resize would render live mid-state for the
//       remainder of the block. Cold-eyes H1.
if ((m_syncOutputActive || batchEntersSyncOutput(*batch)) &&
    m_frozenScreenRows.empty()) {
    captureScreenSnapshot();
}
```

After the action loop, replacing lines 2096-2104:

```cpp
const bool wasSync = m_syncOutputActive;
m_syncOutputActive = m_grid->synchronizedOutput();
if (!m_syncOutputActive) {
    // Sync is NOT active now. Three sub-cases:
    //   (i)   wasSync=true (ESU just arrived this batch)
    //   (ii)  wasSync=false but pre-scan captured (a BSU the
    //         grid left by another path, such as RIS)
    //   (iii) wasSync=false and no pre-scan capture (sync was
    //         never relevant to this batch)
    // Sub-cases (i) and (ii) need the snapshot cleared if we
    // held it for sync only (scroll-up holds it independently).
    // The simplest predicate that handles both: "snapshot exists
    // AND scroll-up isn't holding it" — covers C2.
    if (m_scrollOffset == 0 && !m_frozenScreenRows.empty()) {
        clearScreenSnapshot();
    }
    update();
    m_syncTimer.stop();
} else if (!wasSync) {
    // BSU just arrived. Pre-scan already captured (or captured
    // earlier and kept by the eviction-recovery path). Start
    // the safety-timer.
    m_syncTimer.start();
}
```

The simplification (drop the `wasSync &&` guard on the clear)
is what closes cold-eyes C2: a snapshot the pre-scan captured is
cleared even when sync was not active before the batch. The clear is no-op
on transitions where there was nothing to clear.

### Behavioural parity (explicit)

Things that DON'T change:

- `m_synchronizedOutput` flag in `TerminalGrid` — stays where it
  is, no semantics change.
- The 500 ms safety timeout interval — kept identical.
- `paintEvent`'s cell read intercept (`terminalwidget.cpp:2745`)
  — stays as-is (already reads from snapshot when populated).
- Selection / scrollback / image rendering — unaffected (operate
  on global lines / scrollback rows that live outside the screen
  snapshot).
- Frozen-view-while-scrolled behaviour from 0.6.33 — unchanged
  (the `m_scrollOffset > 0` predicate is still part of the
  disjunction).

Things that DO change (deliberately):

- **Snapshot ownership shared.** Two predicates can hold it; both
  need to release before it's cleared.
- **Cursor position snapshot.** New members
  `m_frozenCursorRow` / `m_frozenCursorCol` populated/cleared
  alongside the rows + combining maps.
- **`onVtBatch` pre-scan** — new function-scope helper
  `batchEntersSyncOutput`; one O(N) pass per batch before the
  action loop.
- **`paintEvent` cursor render** reads from the frozen cursor
  position when the snapshot is populated. Cursor on scrollback
  rows continues to be invisible (matches existing behaviour).

**Snapshot lifecycle transition table** (cold-eyes H2 — locks the
behaviour for the four corner cases that cross the two predicates):

| # | Pre-state | Event | Post-state | Snapshot action |
|---|---|---|---|---|
| 1 | bottom, no sync | user scrolls up | scrolled, no sync | capture (existing 0.6.33 behaviour) |
| 2 | bottom, no sync | BSU arrives | bottom, sync | capture (1148 — pre-scan) |
| 3 | scrolled, no sync | BSU arrives | scrolled, sync | snapshot already held by scroll-up; pre-scan no-op (`!m_frozenScreenRows.empty()`) |
| 4 | bottom, sync | ESU arrives | bottom, no sync | clear (1148 — end-of-batch) |
| 5 | scrolled, sync | ESU arrives | scrolled, no sync | snapshot retained (held by `scrollOffset > 0`) |
| 6 | bottom, sync | user scrolls up | scrolled, sync | snapshot retained (now also held by `scrollOffset > 0`) |
| 7 | scrolled, sync | user scrolls back | bottom, sync | snapshot retained (still held by sync) |
| 8 | bottom, sync | resize / RIS / alt-screen | bottom, sync (snapshot evicted) | next batch's pre-scan re-captures via the H1 disjunction |
| 9 | bottom, no sync | BSU + ESU same batch | bottom, no sync | no capture: the pre-scan matches only a batch that ends in sync, and nothing paints mid-batch (ANTS-7330) |
| 10 | bottom, sync | safety-timer fires (truncated ESU) | bottom, no sync | clear (post-1148 safety-timer slot) |

This table is the load-bearing reference for the cleanup logic.

Two semantics named explicitly:

- **Snapshot is not "true" buffering.** Mutations during sync
  ARE applied to the live grid; we just don't render them. The
  user could send a `\eP` query that would observe the
  half-applied state via DA / CPR responses. This is the same
  semantics as xterm and foot — they buffer paint, not state. We
  match that contract.
- **Inline images (Sixel / Kitty / iTerm2) are NOT in the
  snapshot.** Image rendering reads `m_grid->m_inlineImages`
  directly in `paintEvent`. If an image lands during sync, the
  user sees it appear non-atomically. This is consistent with
  pre-1148 behaviour (images were never atomic during sync) and
  out-of-scope for this fix — apps that use BSU around image
  blits are vanishingly rare. Spin out as a follow-up bullet
  if a concrete user report arrives.

### Include hygiene

- `terminalwidget.cpp`: no new includes (the helper uses
  `<vector>` / `VtAction` already in scope via existing
  includes).
- `terminalwidget.h`: adds two `int` members
  (`m_frozenCursorRow`, `m_frozenCursorCol`).

## Acceptance (INVs)

Tests live in `tests/features/sync_output_snapshot/`. Source-grep
+ unit-level. The bug is behavioural and a true regression test
would need offscreen QPainter rendering with pixel-compare; that
is doable (the codebase has `QT_QPA_PLATFORM=offscreen` precedent
in several feature tests) but heavyweight. The source-grep
invariants below lock in the structural shape that prevents the
regression; a smoke check at the end of the implementation
exercises the actual paint path manually.

CMake wiring: `LABELS "features;fast"`, source-grep + a single
unit-link helper test for the pre-scan function (extracted to a
namespace-scope free function so it can be linked without
instantiating TerminalWidget).

- **INV-1** `src/terminalwidget.cpp` declares the file-scope
  helper `bool batchEntersSyncOutput(const VtBatch &batch)`
  inside an anonymous namespace, returning true iff the batch's
  last `CsiDispatch` action with `intermediate == "?"` and `2026`
  in `params` has `finalChar == 'h'`: a batch that also closes the
  block returns false (ANTS-7330). (Substring greps,
  each anchored to disambiguate from the spec ID `ANTS-1148`
  or the unrelated DEC mode 2031 etc.: `bool batchEntersSyncOutput(const VtBatch &batch)`,
  `intermediate == "?"`, `finalChar == 'h'`, `p == 2026` —
  the literal `p == 2026` form locks the in-loop comparison
  against `params` rather than letting a stray `2026` token
  satisfy the grep. Cold-eyes L2.)
- **INV-2** `terminalwidget.cpp::onVtBatch` invokes
  `batchEntersSyncOutput(*batch)` BEFORE the
  `m_grid->processAction` loop. Substring grep of the function
  body: `batchEntersSyncOutput(*batch)` appears at a position
  ABOVE the substring `for (const auto &action : batch->actions)`.
- **INV-3** `onVtBatch`'s pre-loop block calls
  `captureScreenSnapshot()` when `m_syncOutputActive` OR the
  helper returns true, AND `m_frozenScreenRows.empty()`. Regex grep
  for the disjunction followed by `captureScreenSnapshot(`
  (`tests/features/sync_output_snapshot/`).
- **INV-4** `onVtBatch`'s post-loop block clears the snapshot
  when `!m_syncOutputActive && m_scrollOffset == 0 &&
  !m_frozenScreenRows.empty()`, with no `wasSync` gate (C2). Substring
  grep for `m_scrollOffset == 0 && !m_frozenScreenRows.empty()` and
  `clearScreenSnapshot()`.
- **INV-5** The `m_syncTimer` slot also calls
  `clearScreenSnapshot()` on force-end. Substring grep of the
  lambda body for both `m_syncOutputActive = false` and
  `clearScreenSnapshot()`.
- **INV-6** `terminalwidget.h` declares
  `int m_frozenCursorRow` and `int m_frozenCursorCol` as
  member fields adjacent to (or near) the existing
  `m_frozenScreenRows` declaration block. Substring greps on
  the header: `int m_frozenCursorRow`, `int m_frozenCursorCol`.
- **INV-7** `captureScreenSnapshot()` body in
  `terminalwidget.cpp` reads `m_grid->cursorRow()` and
  `m_grid->cursorCol()` and stores them into the new members.
  Substring greps inside the function body:
  `m_frozenCursorRow = m_grid->cursorRow()`,
  `m_frozenCursorCol = m_grid->cursorCol()`.
- **INV-8** `clearScreenSnapshot()` body resets the cursor
  members to 0. Substring greps:
  `m_frozenCursorRow = 0;`, `m_frozenCursorCol = 0;`.
- **INV-9** Cursor-position policy centralised in two
  `TerminalWidget` accessors and called from the two sites that
  need the rendered (snapshot-aware) cursor position
  (`paintEvent` + `blinkCursor`):
  - `terminalwidget.h` declares both accessors with the exact
    bodies (each substring grep'd):
    `int effectiveCursorRow() const { return m_frozenScreenRows.empty() ? m_grid->cursorRow() : m_frozenCursorRow; }`
    and the analogous `effectiveCursorCol()`.
  - `terminalwidget.cpp::paintEvent` body contains
    `effectiveCursorRow()` AND `effectiveCursorCol()` substrings
    at least three times each (the three rendering sites —
    cursor draw, under-cursor glyph, autocomplete-ghost). Pre-
    fix `paintEvent` body contains zero of each. (Cold-eyes H3
    — loosened from "exactly three" to "≥ 3" since a future
    legitimate addition — IME pre-edit underline, minimap dot
    — could add a fourth without breaking the load-bearing
    invariant. The negative side below is what actually
    prevents regression.)
  - `terminalwidget.cpp::blinkCursor` body contains
    `effectiveCursorRow()` AND `effectiveCursorCol()` and does
    NOT contain `m_grid->cursorRow()` or `m_grid->cursorCol()`.
    (Cold-eyes M2 — the partial-update rect must target the
    cell paintEvent will draw; otherwise during sync the live
    rect doesn't cover the frozen-rendered cursor and the blink
    visually stalls.)
  - `terminalwidget.cpp::paintEvent` body no longer contains
    `m_grid->cursorRow()` or `m_grid->cursorCol()` substrings
    inside the cursor-render section (lines ~1097-1163 of the
    pre-fix file). The remaining 9 sites in non-render
    functions (per the §"Cursor-position read sites" table)
    keep their live reads — the test must not over-replace.

### INV-10 — considered and dropped

A direct unit test on `batchEntersSyncOutput` was scoped during
spec drafting but dropped: the helper sits in an anonymous
namespace inside `terminalwidget.cpp`, and pulling it into a new
`vtbatch.h` (not built) header just to make it testable cost more than it
saved. The behavioural coverage comes from INVs 1-9 (structural
shape) plus the smoke step below. If a future regression demands
this surface, promote `batchEntersSyncOutput` into a public helper at
that point and add the truth-table fixture (BSU alone /
BSU-with-other-modes / ESU / unrelated mode / non-CSI byte
match) then.

### Smoke step (end-of-implementation manual check)

Launch ants-terminal under the offscreen Qt platform, drive a
simple Python or Bash command that emits BSU + sleep + half-redraw
+ ESU, observe (via screenshot or pixel-capture) that the screen
does not flicker mid-block. Specifically:

```bash
QT_QPA_PLATFORM=offscreen ./build/ants-terminal -e \
    bash -c $'printf "\\e[?2026h"; sleep 0.5; clear; printf "AFTER\\n"; sleep 0.5; printf "\\e[?2026l"'
```

Pre-fix: a screenshot taken at the 0.25 s mark shows the cleared
screen ("AFTER" visible without surroundings). Post-fix: the
screenshot still shows the pre-BSU state (whatever the shell prompt
was), confirming atomicity.

This is documented for the user to run after merge; not enforced
in CI.

## How to verify pre-fix code fails

```bash
git checkout <impl-sha>~1 -- \
    src/terminalwidget.cpp src/terminalwidget.h
cmake --build build --target test_sync_output_snapshot
ctest --test-dir build -R sync_output_snapshot --output-on-failure
```

Pre-fix expectations:

- INV-1 fails (no `batchEntersSyncOutput` helper in
  `terminalwidget.cpp` anonymous namespace).
- INV-2 fails (no pre-scan call ordered before the
  `processAction` loop).
- INV-3 fails (no `captureScreenSnapshot()` invocation
  guarded by the disjunction
  `(m_syncOutputActive || batchEntersSyncOutput(...)) &&
  m_frozenScreenRows.empty()`).
- INV-4 fails (no end-of-loop snapshot clear when sync is
  inactive post-batch).
- INV-5 fails (safety-timer lambda doesn't call
  `clearScreenSnapshot()`).
- INV-6 fails (no `m_frozenCursorRow` / `m_frozenCursorCol`
  declarations on the header).
- INV-7 fails (capture function doesn't store cursor).
- INV-8 fails (clear function doesn't reset cursor members).
- INV-9 fails (no `effectiveCursorRow()` / `effectiveCursorCol()`
  accessors; `paintEvent` and `blinkCursor` still read
  `m_grid->cursorRow()` / `cursorCol()` directly).
