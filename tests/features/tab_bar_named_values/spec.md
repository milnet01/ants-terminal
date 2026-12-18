# Feature: the tab bar's hand-kept values are named and tied to their sources

## Problem

`ColoredTabBar::setCloseGlyphColors` said it tinted the close glyph, but
its first two colours also cap the strength of every tab's colour wash.
The Claude dot sat at a bare `11` px: half the stylesheet's 22 px left tab
padding, with nothing linking the two. The colour-family count, 6, was kept
by hand in three places. `TabListPanel::sortModeFromKey` listed every sort
mode but one, without saying why.

## Contract

**INV-1 — the family count covers the palette.** Every
`ColoredTabBar::palette()` entry's family is below
`ColoredTabBar::kFamilyCount`, every family has an entry, and
`distinctColors(palette().size())` returns each palette colour once.
`distinctColors`' family order holds exactly `kFamilyCount` entries
(a `static_assert`).

**INV-2 — the dot padding is the stylesheet's.** The left padding of
`QTabBar::tab` in `themedstylesheet.cpp` equals
`ColoredTabBar::kTabLeftPadding`.

**INV-3 — the text-colour setter says what it sets.** The setter is
`setTabTextColors`; `coloredtabbar.h` declares no `setCloseGlyphColors`.

`sortModeFromKey`'s fallback is covered by `tab_list_panel`'s round-trip
test.

## Test

`test_tab_bar_named_values.cpp`, in `test_chrome`.
