# Claude permission-prompt lifecycle — per-shell dedup + tab-switch re-show (ANTS-1850/1851/1852)

Two follow-ups to ANTS-1835 (per-tab permission-prompt routing). The
`permissionRequested` slot and the tab-switch refresh share one anchor
widget (`objectName "claudeAllowBtn"`) that owns the retraction
connections which clear a shell's tab-bar "awaiting input" dot.

## Background

Before this change the slot's dedup deleted **every** `claudeAllowBtn`
anchor on each new prompt (`findChildren -> deleteLater`). Deleting an
anchor severs the `claudePermissionCleared` / `toolFinished` /
`sessionStopped` connections wired to it (they use the widget as context
object). So when two Claude prompts landed in **different** tabs close
together, the second prompt's slot run deleted the first prompt's anchor —
orphaning the connection that would later clear the first tab's dot. The
first tab's "needs attention" dot then stayed lit until a restart even
after its prompt was resolved (ANTS-1850).

ANTS-1835 also suppresses a background tab's bottom-bar message and
buttons on the focused tab (routing the prompt to the owning tab's
glyph only). The missing half: switching **to** the tab that owns a
still-pending prompt did not re-paint its buttons — only the dot and the
in-terminal prompt remained (ANTS-1851).

The wiring lives in signal/slot lambdas needing a live `QStatusBar`,
PTY-backed `TerminalWidget`s and a focused window, so the GUI structure is
locked by source-scrape (same approach as `claude_statusbar_focus_routing`).
The tracker's rule-retention contract is exercised behaviourally.

## Invariants

- **INV-1 (ANTS-1850 — per-shell dedup)** — `showPermissionPrompt`'s dedup
  loop deletes an existing anchor only when it belongs to the **same**
  owning shell (`claudeAwaitingPid` property == `awaitingPid`) or is a
  property-less scroll-scan button. A **different** shell's pending anchor
  is left intact so its retraction wiring survives to clear its own glyph.
- **INV-2 (ANTS-1850 — pid-tagged anchor)** — every anchor created by
  `showPermissionPrompt` carries
  `setProperty("claudeAwaitingPid", <awaitingPid>)`, so the dedup above can
  attribute it to a shell.
- **INV-3 (ANTS-1850 — owning-terminal scoping)** — the
  `claudePermissionCleared` retraction is wired to the **owning** terminal
  (`term->shellPid() == awaitingPid`), not unconditionally to every
  terminal; the `toolFinished` / `sessionStopped` proxies are guarded by a
  `focusedMatches()` check so the focused tab's tool finishing cannot clear
  a background tab's pending prompt.
- **INV-4 (ANTS-1851 — rule retention)** —
  `ClaudeTabTracker::markShellAwaitingInput(pid, true, rule)` stores `rule`
  in `ShellState::awaitingRule`; `markShellAwaitingInput(pid, false)` clears
  it. The underlying transcript-derived state and the awaitingInput flag's
  emit behaviour are unchanged (rule changes never emit `shellStateChanged`).
- **INV-5 (ANTS-1851 — rebuild on tab switch)** —
  `maybeShowPromptForActiveTab(pid)` re-paints the prompt UI (calls
  `showPermissionPrompt(pid, /*belongsToFocused=*/true, rule)`) iff the
  focused shell's tracker entry has `awaitingInput && !awaitingRule.empty()`;
  `MainWindow::refreshStatusBarForActiveTab` calls it after its Category-C
  anchor teardown.
- **INV-6 (ANTS-1852 — background anchor survives switch-away)** — the
  Category-C teardown is `ClaudeStatusBarController::clearPromptAnchorsForTabSwitch(newlyFocusedPid)`,
  which `hide()`s (rather than `deleteLater()`s) any `claudeAllowBtn` anchor
  whose `claudeAwaitingPid` is a **background** shell (`!= newlyFocusedPid`)
  still flagged `awaitingInput` in the tracker. Keeping that anchor alive
  preserves its owning-terminal `claudePermissionCleared` connection (INV-3)
  so a prompt resolving **while another tab is focused** still clears the
  owning tab's dot. The focused tab's own anchor, scroll-scan bare buttons
  (no pid property), and resolved/dead-shell anchors are still
  `deleteLater()`d; `newlyFocusedPid <= 0` (teardown) deletes everything.
  Closes the gap formerly listed under "Out of scope".

- **INV-7 (ANTS-7843 — the scroll scan lights a background tab)** —
  `MainWindow::showScrollScanPermissionButton` flags the scanned
  terminal's shell as awaiting input, with its rule, before it returns for
  a tab that is not in front. The status-bar button stays with the tab in
  front; INV-5 paints the prompt when the user switches to the tab.
  `connectTerminal` clears the flag on that terminal's
  `claudePermissionCleared`, unless a question is now active there. Without
  Ants' hooks this scan is what lights the tab.

- **INV-8 (ANTS-5836 — a retraction clears only its own message)** — the
  scroll scan's retraction clears the status slot only while it still shows
  that prompt's message.
- **INV-9 (ANTS-5906 — one Dismiss button)** — the bar shows `Dismiss` and
  `Add to allowlist`, and no button named for an answer, because nothing on
  the bar answers Claude Code. `Dismiss` hides the bar, clears its message
  and ends the tab's awaiting-input state. Test:
  `ClaudePromptLifecycle.Ants5906DismissOnlyHidesTheNotice`.

## Acceptance

`ctest -L features -R ClaudePromptLifecycle` exits zero. Reverting the
per-shell dedup (deleting all anchors), the pid property, the
owning-terminal scoping, the rule retention, the tab-switch rebuild, the
hide-not-delete of still-pending background anchors (INV-6), or the
background tab's light (INV-7) each fails the matching invariant.
