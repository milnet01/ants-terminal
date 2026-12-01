# Feature: the cursor stays on its own line through a width change

## Invariants

**INV-1 — a narrowing resize puts the cursor on the row its line moved to.** On
a 20×100 grid, twelve 90-character lines (each ended by CR LF) and then
`> prompt` leave the cursor at row 12, column 8. After `resize` to 20×60 each
long line takes two rows, five rows go to scrollback, and `> prompt` sits on
row 19. The cursor is at row 19, column 8.

**INV-2 — a widening resize does the same.** On a 10×20 grid, 25 `a`s (one
line wrapped over two rows), CR LF, then `> p` leave the cursor at row 2,
column 3. After `resize` to 10×40 the `a`s fit on row 0 and `> p` is on
row 1. The cursor is at row 1, column 3.

**INV-3 — a cursor inside a wrapped line keeps its place in the text.** On a
5×10 grid, 15 `a`s leave the cursor at row 1, column 5. After `resize` to
5×20 the cursor is at row 0, column 15.

**INV-4 — an app that redraws from the cursor after a resize leaves no old
rows behind.** On a 20×100 grid, twelve 90-character lines, then `F1`, `F2`,
`F3` on three rows. After `resize` to 20×60 the app erases its three-row
frame the way Claude Code does (CR, erase line, then cursor-up and erase line
twice) and writes `G1`, `G2`, `G3`. No screen row starts with `F`, and
rows 17 to 19 read `G1`, `G2`, `G3`.

**INV-5 — the saved main screen's cursor follows its line too.** The same
narrowing as INV-1, with the alternate screen entered before the resize and
left after it: the cursor is back on the `> prompt` row, at column 8.

**INV-6 — a cursor on an empty line keeps that line.** On a 20×100 grid,
twelve 90-character lines leave the cursor at row 12, column 0, on an empty
line. After `resize` to 20×60 the cursor is at row 19 and row 19 is empty;
row 18 holds the last `x` row. Blank rows below the text give way to the
overflow first, but never the cursor's own.

## Rationale

`TerminalGrid::resize` re-wraps the main screen when the width changes. It
then set the cursor row to the smaller of its old row and the row below the
last text. When the text grew taller, the cursor stayed on its old row number,
which now held older output. An app that redraws by moving up from the cursor
(Claude Code does on every resize) then erased the wrong rows and left its old
frame on screen below the new one: ANTS-1220's report of a reply shown twice.

## Test surface

`test_reflow_cursor_follows_line.cpp` feeds byte strings through `VtParser`
into a `TerminalGrid`, calls `resize`, and reads `cursorRow`, `cursorCol`
and `cellAt`. No GUI.

## Regression history

- **ANTS-1220:** the cursor kept its row number through a width reflow.
  Locked by this spec.
