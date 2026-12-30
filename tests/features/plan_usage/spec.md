# Feature: Claude plan use on the status bar

Contract for ANTS-5182. Claude Code tells Ants's add-on how much of the plan's
limits is used (its `session.measure` event). `limits.js` writes that to
`plan-usage.json` beside the add-on's folder; `src/planusage.h` reads and words
it; a pill shows it.

- **INV-1** — The add-on writes the limits whenever they move, and passes the
  event on. A session without limits, such as one on an API key, writes
  nothing, and a failed write stops nothing. *Test:* `test_limits.mjs`.
- **INV-2** — `PlanUsage::path()` is the file the installed add-on writes.
- **INV-3** — The pill reads `Plan: 5 h 45% · week 6%`, and `spend` where a
  gateway sets a spending limit. A share is rounded down. A kind Ants does not
  know shows nothing.
- **INV-4** — A window that has started again since the reading is left out, and a
  reading more than a day old is not used at all. With none left the pill hides.
- **INV-5** — The hover text names each limit, its share, when it starts again
  and when a figure last moved. It says "Nearly used up" from 80% and "Used
  up" from 100%.
- **INV-6** — The pill shows in every tab, since the limits are the account's,
  and follows the file within a status tick, which stops while the window is in
  the background. A file caught part-written keeps
  the last reading. With two accounts in use, the pill shows the one whose
  figures moved last.
- **INV-7** — The pill shows only where the bar keeps room to spare beside it, so
  it never sets the window's least width.

Its place in the bar is `tests/features/status_bar_fixed_slots/` INV-6.

**Reload.** The add-on reaches a running chat when Ants installs it, at a
terminal start. The pill needs a relaunch. Neither has a process or thread of
its own, so there is nothing to stop or start.

Tests: `test_plan_usage.cpp`, with INV-6 and INV-7 on a real status bar, and
`test_limits.mjs` under Node.
