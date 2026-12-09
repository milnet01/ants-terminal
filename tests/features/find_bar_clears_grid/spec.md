# The find bar keeps every row in view (ANTS-7300)

While the find bar (Ctrl+Shift+F) shows, the grid is drawn below it, so
no row sits under the bar and a match on the top row can be seen.

## Invariants

- **INV-1 — drawn below the bar.** With the find bar open, a match on the
  top screen row is drawn in the band just below the bar's bottom edge.
- **INV-2 — the mouse agrees.** A double-click on that drawn match selects
  it: turning a pixel into a cell uses the same top edge as drawing.

## Test

`test_find_bar_clears_grid.cpp`, suite `FindBarClearsGrid`, in the
`test_chrome` bundle, on an offscreen widget.
