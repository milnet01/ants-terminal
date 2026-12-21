# Feature: `QDataStream::status()` checks inside cell-decoding loops

## Contract

Inside `SessionManager::decode`, `restore`'s parse half (ANTS-7934), the cell-decoding helper
(`readCells`, which reads a line's cells as one raw block) MUST return
false on a short read or stream-status failure, and every
caller MUST short-circuit the surrounding loop on that false. The
combining-character helper MUST check status after each codepoint
read.

## Rationale

Pre-fix, `readCell` was a void lambda:

```cpp
auto readCell = [&in](Cell &c) {
    QRgb fg, bg;
    uint8_t flags;
    in >> c.codepoint >> fg >> bg >> flags;
    c.attrs.fg = QColor::fromRgba(fg);     // populated even if read failed
    ...
};
```

A truncated stream would set `in.status()` to `ReadPastEnd`, but the
default-constructed `QRgb` and `uint8_t` values still flowed through
`QColor::fromRgba(fg)` etc. into the cell — silently writing
uninitialized colors and flags into the grid. Worse, the surrounding
loop didn't check the per-iteration status, so the grid kept
accepting cells from a stream that was already done.

The fix is to make `readCell` return bool and short-circuit at every
caller. The combining-character inner-codepoint loop gets the same
treatment.

## Invariants

**INV-1 — `readCells` returns bool.** Source-grep against
`src/sessionmanager.cpp`: the lambda definition for `readCells` MUST
declare a return type of `-> bool` and contain at least one
`return false` (status check) and a final `return true`.

**INV-2 — Every `readCells` call site checks the result.**
Source-grep: every `readCells(...)` invocation in `decode` MUST be
guarded by `if (!readCells(...))` returning false from the surrounding
function. Bare `readCells(x);` statements (return-value discarded) are
not allowed — they're the pre-fix shape that led to silent corruption.
Every saved line is read through one `readLine` lambda, and each
`readLine(...)` call — at least one for scrollback and one for the
screen — is guarded the same way.

**INV-3 — Combining-codepoint inner loop checks status.** Source-grep:
inside `readCombining`, the inner `for (int k = 0; k < cpCount; ++k)`
loop MUST contain an `in.status() != QDataStream::Ok` check after the
codepoint read. Without it, a stream truncated mid-codepoint pushes
default-constructed `0` codepoints into the combining map.

## Scope

### In scope
- `readCells` lambda return type + status check.
- Every saved-cell category: scrollback cells, screen cells in range,
  screen cells skipped on width shrink, and screen rows skipped on
  height shrink. All four go through `readLine`, and so `readCells`.
- Inner codepoint read in `readCombining`.

### Out of scope
- Per-field status checks inside `readCells`. The one block read
  either delivers every byte of the line's cells or fails.
- The outer `cellCount` / `wrapped` / `combCount` reads. Those
  already had status checks and continue to.

## Regression history

- **V1 – V3:** `readCell` was void; truncated streams silently
  populated cells with uninitialized fg/bg/flags. The grid would
  render those cells as if they were intentional state.
- **0.7.30 (this fix):** `readCell` returns bool, every caller
  short-circuits, `readCombining` inner loop checks status per
  codepoint.
- **ANTS-7323:** the per-cell `readCell` became `readCells`, one raw
  read per line; the on-disk bytes are unchanged.
