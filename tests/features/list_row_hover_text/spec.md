# A selected list row keeps its text under the pointer (ANTS-7301)

The app stylesheet colours list, tree and table rows. A row that is both
selected and under the pointer must still show its text.

## Invariants

- **INV-1 — selected and hovered text shows.** With the app stylesheet
  installed, a selected `QListWidget` row under the pointer draws its text
  in a colour that differs from the row's background.

## Test

`test_list_row_hover_text.cpp`, suite `ListRowHoverText`, in the
`test_chrome` bundle, on an offscreen widget.
