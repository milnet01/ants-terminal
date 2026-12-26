# themedstylesheet extraction (ANTS-1147)

Companion test for `docs/specs/ANTS-1147-extract-themedstylesheet-mainwindow-cpp.md`. The full
contract — surface-design choice, behavioural-parity statement,
include-hygiene plan, three-call-site chip-helper consolidation,
cache-and-compare optimization shape — lives in the spec; this
file documents only what
`test_themedstylesheet_extraction.cpp` itself asserts.

This test is hybrid: source-grep for INVs 1-7 (mirrors the
`claude_statusbar_extraction` shape), plus unit-level helper
calls for INV-8 (the helpers are pure functions so they can be
exercised without instantiating any QWidget).

## Invariants pinned by this test

- **INV-1** `src/themedstylesheet.h` declares
  `namespace themedstylesheet` with the six public function
  signatures byte-for-byte (`buildAppStylesheet`,
  `buildMenuBarStylesheet`, `buildStatusMessageStylesheet`,
  `buildStatusProcessStylesheet`, `buildGitSeparatorStylesheet`,
  `buildChipStylesheet`).
- **INV-2** `src/themedstylesheet.cpp` contains the migrated QSS
  selectors byte-for-byte (app-level QSS landmarks, chip QSS
  markers). `QProgressBar::chunk` is
  excluded from this list — non-distinctive marker shared with
  `claudestatuswidgets.cpp` (ANTS-1146).
- **INV-3** `mainwindow.cpp` no longer contains the migrated QSS
  body (substring grep for distinctive markers must return zero).
- **INV-4** `mainwindow.cpp::applyTheme` calls each of the six
  helpers (substring grep on each `themedstylesheet::build*(`).
- **INV-5** `MainWindow::showRepoBadges` calls
  `themedstylesheet::buildChipStylesheet` — the chip helper is
  reused across all three pre-1147 chip-style call sites.
- **INV-6** `MainWindow::updateStatusBar` body contains the
  cache-and-compare guard:
  - `mainwindow.h` declares `m_lastBranchChipValid` and
    `m_lastBranchChipQss`. (The original spec authorised four
    members — the latter two were dropped in the post-1147 debt
    sweep as write-only state; the QSS string itself encodes
    (theme × primary × margin) so the string-compare is sufficient.)
  - `updateStatusBar`'s body contains
    `themedstylesheet::buildChipStylesheet(`,
    `newQss != m_lastBranchChipQss`, AND
    `m_lastBranchChipValid = true`.
- **INV-7** One-sided LoC floor: `themedstylesheet.cpp` LoC ≥ 200.
  The shrink of `mainwindow.cpp` is not asserted: it needs git history.
- **INV-8** Unit-level helper tests — direct calls into
  `themedstylesheet::*` from this test, asserting the returned
  `QString` for a fixed theme contains expected substrings:
  - `buildAppStylesheet(...)`: `QMainWindow { background-color:`,
    `QPushButton:hover:enabled`.
  - `buildChipStylesheet(theme, "#00ff00", 4)`: `color: #00ff00`,
    `margin: 2px 6px 2px 4px`, `border-radius: 3px`,
    `font-weight: 600`.
  - `buildChipStylesheet(theme, "#ff0000", 0)`: `margin: 2px 6px 2px 0`.
- **INV-9** (ANTS-7885) In every built-in theme, button text has a contrast
  of at least 4.5:1 with the button's fill when normal, hovered, pressed (by
  mouse or keyboard) or checked, and when checked and hovered or pressed.
  Covers each kind of button `buildAppStylesheet` has rules for: push
  buttons, the Roadmap window's tool buttons and the pulsing model chip. The
  test draws each button and reads both colours off the drawing. A disabled
  button's text needs 3:1. The same floor holds for text on
  a selection or highlight: a menu-bar or menu entry, a selected or hovered
  tab, a selected or hovered list, tree, table or command-palette row, a
  selected combo-box row, and selected text in a line, text or number field.
  It holds too for the program name and the badges on the status bar, and for
  the names of unselected tabs and the status bar's own text, both drawn in
  `mutedText`; `applyTheme` gives the tab bar that same colour.
  The selected tab alone has a line under it, at least 3:1 against the tab.
- **INV-10** (ANTS-7047) A disabled combo box, number box, check box or radio
  button looks different from an enabled one: its text takes the same colour
  as a disabled button's.
