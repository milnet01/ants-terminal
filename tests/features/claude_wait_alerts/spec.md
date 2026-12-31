# Feature: told when Claude in another tab waits

Contract for ANTS-5181. `src/claudewaitalerts.h` decides; the window supplies
the tabs, shows the notice and counts in its title. What counts as waiting is
the red tab dot's rule (`src/claudestateresolver.h`).

- **INV-1** — A Claude that starts to wait in a tab the user is not looking at
  is told once, by a notice titled with the tab's name. A wait that ends before
  the settling time is not told, and a new wait is told again. Prompts that
  follow each other before the tab's dot clears are one wait. New waits put a
  notice off for three settling times at most.
- **INV-2** — A tab in view is never told: the current tab of the active
  window.
- **INV-3** — Waits that settle together share one notice naming each tab. A
  tab with several panes is named once.
  A notice for one waiting Claude names its pane, for
  `../claude_permission_notice/spec.md`.
  Two notices are at least `Delays::apartMs` apart; what comes between waits,
  and is told if still true.
- **INV-4** — With the setting on "When it waits or finishes", a turn that ends
  is told too. A Claude first seen at rest is not. A turn that leaves
  background work running ends when that work does. Another program's failure
  counts as an end (`../program_status/spec.md` INV-8).
- **INV-5** — The `claude.wait_alerts` setting is `waiting` unless it holds
  `finished` or `off`. "Never" stops the notices at once, and not the count.
- **INV-6** — The window title starts with "(N waiting)" while N tabs wait, the
  current one included, and follows a tab's answer, its closing, and the end of
  its Claude.

Tests: `test_claude_wait_alerts.cpp`. INV-6 uses a real window; the rest a
stand-in list of tabs and short delays.
