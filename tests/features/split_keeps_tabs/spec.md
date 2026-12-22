# Feature: splitting or closing a pane keeps every tab and every pane

## Invariants

**INV-1 — the other tabs stay.** `panemove::replaceTabPage` swaps one tab's
page for another and leaves every other tab in place, in both directions: a
terminal into a new `QSplitter` (Split), and a splitter's last pane back into
the tab (Close Pane). The swapped tab keeps its label, tooltip, icon and
colour. No neighbour becomes the current tab on the way, since `MainWindow`
starts a sleeping tab's shell when that tab becomes current.

**INV-2 — the pane that was there stays visible.** After a split, the first
pane and the new one both show. `panemove::insertPane` shows the pane it
moved.

**INV-3 — MainWindow moves panes only this way.** `MainWindow::splitCurrentPane`
and `MainWindow::cleanupEmptySplitters` call `replaceTabPage` and
`insertPane`, and never `removeTab` themselves.

**INV-4 — no stray line beside the tabs (ANTS-8014).** With the app stylesheet
on, `ColoredTabWidget` draws one plain colour to the right of the last tab.

## Rationale

`QTabWidget` removes a tab by itself when its page is reparented. The old code
reparented the page and then called `removeTab` with the same index, which took
out the next tab. Its shell kept running with no way to reach it.

## Test surface

`test_split_keeps_tabs.cpp` drives a real `ColoredTabWidget` and `QSplitter`
offscreen for INV-1, INV-2 and INV-4. INV-3 reads the `MainWindow` sources,
because no `MainWindow` can be built headless here.

## Regression history

- **ANTS-5642:** splitting a tab dropped the tab to its right and hid the first
  pane; closing a pane dropped a tab the same way. Locked by INV-1 to INV-3.
