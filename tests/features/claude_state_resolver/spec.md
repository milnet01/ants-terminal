# Feature: Single-source-of-truth Claude state resolver (ANTS-1873)

Bug fixed (2026-05-26): the per-tab dot (`ColoredTabBar` indicator
provider in `claudestatuswidgets.cpp`) and the bottom status-bar label
(`ClaudeStatusBarController::apply`) read state from two different
sources — the tracker's `ShellState` vs. cached scalars updated from
integration signals. They drifted in both directions: tab dot showed
"idle" while the bar said "thinking", and vice versa for "prompting".

Fix: extract `claudestate::{Resolved, Display, fromShell, forPid,
forFocused, display}` in `src/claudestateresolver.{h,cpp}` and route
both surfaces (plus the autonomous switcher gate, ANTS-1735 INV-2)
through it. By construction the two surfaces cannot disagree.

See `docs/specs/ANTS-1873-single-source-truth-claude-state.md` for the full contract.

## Coverage

- INV-1..INV-7 — behavioural tests of the pure helper.
- ANTS-5718 / ANTS-6666 — an `AskUserQuestion` or `ExitPlanMode` call
  in flight is `AwaitingInput`; both names match without case, like the
  Bash check (`Inv5bChoiceToolsAwaitInput`).
- ANTS-7840 — `stateName()`, `tab_list`'s `claude_state` word, is
  `prompting` wherever `display()` is `AwaitingInput`, else the base state
  (`Ants7840StateNameFollowsTheTab`).
- INV-8, INV-9, INV-10 — source-grep against
  `src/claudestatuswidgets.cpp`.
- INV-11 — regression-locked by the existing claude-status test
  suites continuing to pass.
- ANTS-5773 INV-1 — `display()` returns `Background` iff the base is
  Idle, `backgroundPending > 0` and no overlay is set
  (`Ants5773BackgroundOnlyOverIdle`). ANTS-5773 INV-12 — `ClaudeState`
  gains no value (`Ants5773ClaudeStateUnchanged`). Contract:
  [`docs/specs/ANTS-5773-idle-means-nothing-pending.md`](../../../docs/specs/ANTS-5773-idle-means-nothing-pending.md).
