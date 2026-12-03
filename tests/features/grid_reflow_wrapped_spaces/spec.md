# Feature: re-wrapping keeps the spaces inside a wrapped line

## Invariants

**INV-1 — a space at the end of a soft-wrapped row survives a resize.** On a
10-column grid, `abcdefghi jklm` fills row 0 with `abcdefghi ` and wraps `jklm`
onto row 1. After `resize` to 20 columns, row 0 reads `abcdefghi jklm`: the
space stays between `i` and `j`.

**INV-2 — trailing blanks at the end of a logical line are still dropped.** On
a 10-column grid, `ab` then CR LF then `cd`. After `resize` to 5 columns,
row 1 starts with `c`: the blank tail of row 0 does not wrap onto a new row.

**INV-3 — a coloured blank tail keeps its colour up to the end of its row.** On
a 10-column grid, a row erased in blue (`ESC[44m ESC[2K`) keeps a blue
background in all 5 columns after `resize` to 5 columns, and the next line
stays on row 1. `ab` followed by a blue erase to the end of the line keeps
`ab` and blue columns 2–4 on row 0; `cd` stays on row 1.

## Rationale

`TerminalGrid::resize` joins soft-wrapped rows into logical lines
(`joinLogical`) and re-wraps them. It trimmed trailing spaces from every row
before joining, so a space that happened to fall in a wrapped row's last
column was lost and the words either side were glued together. Trimming now
applies only to the row that ends a logical line, and only to plain blanks: a
blank with a background colour, underline or inverse is kept, but never starts
a row of its own, so a narrowed full-width bar stays one row.

## Test surface

`test_grid_reflow_wrapped_spaces.cpp` feeds byte strings through `VtParser`
into a `TerminalGrid`, calls `resize`, and reads cells with `cellAt`. No GUI.

## Regression history

- **ANTS-5076:** `joinLogical` trimmed trailing spaces from wrapped rows, so
  re-wrapping joined words. Locked by this spec.
- **ANTS-7235:** `joinLogical` trimmed coloured trailing blanks too, so a
  resize turned a coloured bar back to the default background. Locked by
  INV-3.
