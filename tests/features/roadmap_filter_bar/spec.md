# roadmap_filter_bar — the collapsed filter chrome

Contract for `tests/features/roadmap_filter_bar/test_roadmap_filter_bar.cpp`.
Owning roadmap item: **ANTS-4412** (user request, 2026-08-15 — *"the top filter
bar is extremely busy"*). Companion to ANTS-3762, which aligned the card rows
on a column grid; this one is the chrome above them.

Before: a tab strip, a full-width search field, a row of five status
checkboxes with the density combo stranded at its right edge, and a second row
of eleven kind checkboxes. Sixteen checkboxes across two rows, ~150 px of
vertical chrome, before one roadmap item is visible.

After: the search row keeps the search field and gains the density combo (a
view preference, not a filter), and one short row carries three controls —
`Status: all ▾`, `Kind: all ▾`, `Reset filters`.

**The checkboxes are the same widgets, re-parented into the buttons' popup
menus.** No signal, objectName, accessibleName or persistence path changed, so
every rule the existing `roadmap_density` and `roadmap_kind_facets` tests lock
still holds and `findChild` still reaches every box. That is what makes this a
chrome change rather than a rewrite, and the first row below is what proves it.

## What each row locks

| Row | Claim |
|---|---|
| `CheckboxesSurviveTheReparent` | All the status boxes and kind boxes are still reachable by their documented objectNames, still carry their accessibleNames, and still hold their pre-existing default states (status all on, kind all off). |
| `StatusBoxesKeepTheirWords` | Each of the six status boxes shows its word ("✅ Shipped", "🚧 In progress", …) and carries its verb-led accessibleName ("Show shipped items", …). The roadmap_dialog_cards INV-22 claim, read off the live widgets (ANTS-6908). |
| `SummariesTrackTheCheckboxes` | The buttons say `Status: all` / `Kind: all` at rest; unchecking a status yields `Status: 5 of 6`; checking two kinds yields `Kind: 2 of N`, N being the number of kind boxes. The status set counts DOWN from all-on and the kind set counts UP from empty, so a summary derived from the other's shape would be wrong. |
| `ResetIsEnabledExactlyWhenNarrowed` | The reset button is disabled at rest and enabled by a status uncheck, by a kind check, and — separately — by search text alone. Search counts because it narrows as hard as any checkbox and reset clears it. |
| `ResetRestoresEveryControl` | Clicking reset re-checks every status, unchecks every kind, clears the search box, and leaves the button disabled again. |
| `EachTabKeepsItsOwnFilters` | Status and Kind filters set on Custom survive a round trip through Far Future, and Far Future shows its own statuses with no Kind carried in. Reported 2026-09-29. |
| `AFilterChangedOnANamedTabStaysOnThatTab` | Changing a filter on a named tab keeps that tab selected, the change is there on return, and no other tab sees it. Reset returns the current tab to its own defaults and is disabled there. Every tab's filters are saved per project. |
| `FiltersAreRememberedPerProject` | Reopening the dialog on a roadmap, with a fresh `Config` as after a relaunch, restores that project's last tab and the tab's Kind filter; another project's roadmap opens at its own defaults. |
| `OpenSectionsAreRememberedPerProject` | A section opened in one project's roadmap is open when that project is reopened with a fresh `Config`, and a same-named section in another project's roadmap stays closed. The open cards and the per-tab scroll anchors are saved with them, per project (ANTS-5214). |
| `ControlsAreKeyboardReachable` | The three buttons take strong focus and the two filter buttons carry a menu, so the collapse costs no keyboard access. |
| `TabWalksTheFilterRowInReadingOrder` | Tab goes search box → density combo → Contents → Status → Kind → Reset filters → contents pane. The checkboxes sit in popup menus, other windows that a tab order cannot reach, so their buttons take their places in it (ANTS-6647). |
| `ButtonsFollowTheThemeNotTheDesktopPalette` | With the app stylesheet on and a light desktop palette, Contents, Status, Kind and Reset filters draw a dark background in the Dark theme, and the title bar's own buttons keep their size (ANTS-8014). |
| `ReArmedResetViewStaysArmedForItsOwnWindow` | Reset View armed, confirmed and armed again is still armed after the first arm's window has passed (the test shortens the button's three-second timer), so a timeout left from an earlier arm cannot turn the confirming click into a first click (ANTS-6647). |

## What is NOT locked

Pixel geometry, and the height actually saved. Both are properties of the
running window rather than of the widget tree, and asserting a layout's
rendered size pins the theme as much as the change. The claim under test is
that the controls behave, not that they measure.
