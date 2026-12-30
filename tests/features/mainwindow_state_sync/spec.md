# Feature: the window's state follows what changed (ANTS-6636)

A change in one place reaches every part of the window that shows it, and
only that part.

## Invariants

**INV-1 — a background tab stays in the background.** In
`MainWindow::cleanupEmptySplitters`, promoting a tab root's last pane records
`m_tabWidget->currentWidget()` before `replaceTabPage` and restores it afterwards
with `setCurrentWidget`. It never calls `setCurrentIndex(tabIdx)`, which
switched the user to the tab whose shell had exited.

**INV-2 — Reload User Themes refreshes the command palette.** `showReloadedThemes()`
calls `rebuildCommandPalette()` after `addThemeActions()`, so the
palette loses its proxies for the old theme actions and gains the new ones.

**INV-3 — the auto-profile regex cache is per window.**
`MainWindow::checkAutoProfileRules` compares `m_config`'s rules generation
with the member `m_autoProfileRulesGenSeen`, not a function-local static.
Each window has its own `Config`, so a shared last-seen generation made two
windows clear the shared caches on every tick.

**INV-4 — the system light/dark signal is always connected.** The
constructor connects `QStyleHints::colorSchemeChanged` whatever
`autoColorScheme()` reads; `onSystemColorSchemeChanged` checks the setting.
Turning the setting on later then takes effect without a restart.

**INV-5 — while the setting is on, the system's scheme decides the theme
(ANTS-6989, ANTS-7047).** The slot records `autoThemes()`, the Dark and Light
themes while the setting is on, before it checks the setting. `reapplyConfig`,
which both Settings and a config.json reload run, calls the slot when
`autoThemes()` differs from that record, so turning the setting on or changing
either theme takes effect without waiting for the next system change. Apply in
Settings always calls it. A config.json edit of another setting does not, so an
auto-profile's unsaved theme stays on screen. A switch retires a cached
Settings window, whose picker would name the old theme.

**INV-6 — Zoom uses Config's font bounds (ANTS-7258).** `changeFontSize`
clamps to `Config::kMinFontSize` and `Config::kMaxFontSize`, the range
Settings offers, and Reset Zoom sets `Config::kDefaultFontSize`.

**INV-7 — the update dialog takes the theme on screen (ANTS-7258).** Both
`UpdateDialog` constructions in `handleUpdateClicked` take
`m_currentTheme`, which an auto-profile may have changed without saving.

**INV-8 — an auto-profile is remembered per terminal (ANTS-7258).**
`checkAutoProfileRules` keeps the profile it applied on the terminal itself,
so a second tab that matches gets its font, opacity and badge. The first
matching rule wins, and when none matches the record is cleared, so the
profile applies again on the next match.

## Test surface

`test_mainwindow_state_sync.cpp` reads the MainWindow sources
(`ants_test::slurpMainWindow()`), comments stripped, and checks the function
bodies as text. No `MainWindow` is constructed: each needs a window with
tabs, a palette, two windows, or a system colour-scheme change.

## Regression history

- **ANTS-6636:** the four defects above, found by the 2026-11-06 reviews.
  Locked by this spec.
- **ANTS-6989:** turning the setting on waited for the next system change.
  Locked by INV-5.
- **ANTS-7047:** a new Dark or Light theme waited for it too. Locked by INV-5.
- **ANTS-7258:** Zoom clamped to 8–32, Reset Zoom hard-coded 11, the update
  dialog took the saved theme, and one window-wide auto-profile record kept
  other tabs unchanged. Locked by INV-6 to INV-8.
