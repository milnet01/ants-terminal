# ANTS-7893

Folding a finished command closes the space between its prompt and the next one.

1. INV-1 — `RowsAndLines` maps both ways, skips hidden lines and leaves spare rows at the bottom.
2. INV-2 — `PromptFollowsBar` puts the next prompt and its accessible cells directly under the bar.
3. INV-3 — `ClickAndCopy` selects that prompt and reports its grid row to applications.
4. INV-4 — `SelectionIncludesOutput` copies the hidden lines between drag endpoints. `ClickBelowTheTextClears`: a click on a spare row clears the selection.
5. INV-5 — `WheelCrossesBlock` moves one visible line in either direction.
6. INV-6 — `SearchOpensBlock` reveals a hidden search result.
7. INV-7 — `CursorMovesWithPrompt` draws the cursor beside the moved prompt.
8. INV-8 — `PlainView` keeps the unfolded text and mouse coordinates.
9. INV-9 — `PromptStaysPut` preserves the row of a prompt in scrollback.
10. INV-10 — `BookmarkOpensBlock` reveals a hidden bookmark.
11. INV-11 — `AlternateScreenAndClear` restores main-screen folds and drops evicted ones.
12. INV-12 — `FoldedDamage` repaints the full folded view and resumes partial updates after unfolding.
13. INV-13 — `ScrollBarAndPages` keeps the scroll bar, pages and end keys in step.
14. INV-14 — `CursorInsideOutput` keeps a cursor addressed into hidden output visible to the input method.
15. INV-15 — `NarrowPrompt` keeps the command visible on a narrow pane.
16. INV-16 — `LastHiddenRowReappears` repaints rows displaced when the cursor exposes the only hidden line.
