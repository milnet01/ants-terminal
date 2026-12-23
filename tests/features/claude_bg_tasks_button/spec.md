# Claude Code background-tasks status-bar button

## Problem

Claude Code can spawn long-running tasks via `Bash` or `Task` with
`run_in_background: true`. The TUI shows a sidebar listing them with
their tail output; users dropping into a different tab to keep working
have no way to see those tasks from Ants Terminal — they're forced to
flip back to the TUI and parse the sidebar by hand.

User request 2026-04-25:
> "a button on the status bar when there are background tasks being
> run. We then click the button to view what Claude Code shows for
> the background tasks. The button opens a dialog showing the live
> update info on the background tasks."

## Fix (0.7.38)

Three pieces:

1. **Tracker** — `ClaudeBgTaskTracker` (`src/claudebgtasks.{h,cpp}`).
   Owns a `QFileSystemWatcher` on the active transcript JSONL,
   re-parses on every change, and exposes
   `tasks() → QList<ClaudeBackgroundTask>` plus a `runningCount()`
   convenience. The static `parseTranscript(path)` helper is the pure
   parser — no signals, no watcher — for direct test use. It walks
   the JSONL, recognizes:
   - `assistant` events with a `tool_use` block whose
     `input.run_in_background == true` → start a partial entry keyed
     by tool_use.id.
   - `user` events with a `tool_result` whose
     `toolUseResult.backgroundTaskId` is set → finalize the entry by
     stamping its public id and parsing the output path out of the
     "Output is being written to: …" body.
   - `user` events with `toolUseResult.status` of `completed`,
     `killed`, or `failed` → mark the matching id finished. Match by
     `shellId`/`bash_id` when present, otherwise scan the result text
     for tracked ids.
   - `assistant` events whose `tool_use.name == "KillShell"` →
     finished by `shell_id`.
   - ANTS-5773 § 2.1 adds the records today's Claude Code writes: a
     shell moved to the background on timeout, an async agent, a
     monitor, `<task-notification>` ends, and `TaskStop`.

2. **Status-bar button** — `m_bgTasksBtn` on the
   `ClaudeStatusBarController` (post-ANTS-1146; pre-1146 it was
   `m_claudeBgTasksBtn` on MainWindow), sibling to the Review
   Changes button, hidden by default. Shown only while
   `m_bgTasks->runningCount() > 0` for the active tab's session.
   Label: "Background Tasks (N)" where N is the
   running count. Tooltip discloses running + total. Re-targeted on
   tab switch via `refreshBgTasksButton()` (called from
   `refreshStatusBarForActiveTab`).

3. **Live-tail dialog** — `ClaudeBgTasksDialog`
   (`src/claudebgtasksdialog.{h,cpp}`). Mirrors the Review Changes
   live-update model:
   - `QFileSystemWatcher` on each task's `.output` file plus the
     transcript path (so new starts and completions land
     automatically).
   - 200 ms debounce timer collapses bursts into a single render.
   - Skip-identical-HTML guard via a per-dialog `m_lastHtml`.
   - Capture-vbar/hbar before `setHtml`, restore after with a
     `qMin(value, maximum())` clamp — same scroll-preservation
     pattern that fixed Review Changes in 0.7.37.
   - "Was at bottom" detection: when the user is tailing the bottom
     of the output, keep them pinned to the bottom so live appends
     stay visible without manual scrolling. Otherwise restore their
     absolute position.

## Invariants

Source-grep harness, no Qt link. Each invariant pins one piece of
the wire-up that, if reverted, breaks the user-visible behavior.

- **INV-1** (parser detects starts): `claudebgtasks.cpp` recognises
  ANTS-5773 § 2.1's start records, `run_in_background` among them.
  Without them the tracker is permanently empty. Behavioural:
  `Ants5773TimedOutShellStartsTask`, `Ants5773AgentAndMonitorKinds`.

- **INV-2** (parser correlates by `backgroundTaskId`):
  `claudebgtasks.cpp` references `backgroundTaskId` to finalize
  entries. Without it the tracker has no way to map a launch to its
  output path or to subsequent completion events.

- **INV-3** (tracker emits `tasksChanged`):
  `ClaudeBgTaskTracker` declares a `tasksChanged()` signal and
  emits it from `rescan()` only when the task-list shape changes.
  Without the signal the dialog and button never live-update.

- **INV-4** (tracker watches its transcript):
  `ClaudeBgTaskTracker::setTranscriptPath` subscribes the path to the
  shared `ClaudeTranscriptWatch` (ANTS-1285), and the tracker rescans
  on that hub's `changed` signal for its own path. Polling-only would
  not pick up per-character appends from the in-flight transcript
  writer.

- **INV-5** (status-bar button hidden when no tasks running):
  `ClaudeStatusBarController::refreshBgTasksButton` calls `hide()`
  when `runningCount() <= 0`. (Post-ANTS-1146 — pre-1146 this was
  `MainWindow::refreshBgTasksButton`.) Without this the button
  stays visible after every task finishes, which is the inverse
  of the user's ask.

- **INV-6** (status-bar button click opens the dialog): the
  controller's `m_bgTasksBtn` clicked-signal is relayed via
  `ClaudeStatusBarController::bgTasksClicked`, which MainWindow
  connects to its `showBgTasksDialog` slot. `showBgTasksDialog`
  constructs a `ClaudeBgTasksDialog` and calls `show()`.
  (Post-ANTS-1146 — pre-1146 the click was a direct
  `connect(m_claudeBgTasksBtn, …, MainWindow::showBgTasksDialog)`.)

- **INV-7** (dialog reuses scroll-preservation pattern):
  `ClaudeBgTasksDialog::rebuild()` declares a
  `m_rendered && m_lastHtmlHash == htmlHash` early-return guard (a hash of
  the page since ANTS-5203), captures `verticalScrollBar()` value before
  `setHtml`, and restores after with a `qMin(... , maximum())`
  clamp. Same shape as `MainWindow::showDiffViewer` — diverging
  here would re-open the 0.7.37 scroll-reset bug for the new
  dialog.

- **INV-8** (dialog watches output files):
  `ClaudeBgTasksDialog` adds each task's `outputPath` to its
  `m_watcher` via `rewatch()`. Without this the live-tail pane
  shows a stale snapshot until the user hits Refresh manually.

- **INV-9** (dialog debounces with 200 ms timer):
  `ClaudeBgTasksDialog::m_debounce` is a `QTimer` configured with a
  ≤500 ms interval and `setSingleShot(true)`. A noisy `make -j` can
  emit dozens of fileChanged signals per second; without the
  debounce we'd render that many times.

- **INV-10** (CMake builds the new sources):
  `CMakeLists.txt` lists both `src/claudebgtasks.cpp` and
  `src/claudebgtasksdialog.cpp` in the `ants-terminal` target.

- **INV-11** (project-scoped lookup, added 0.7.44 — user feedback
  2026-04-27 "ensure that it only references the background tasks
  for that project, not all projects"):
  `ClaudeIntegration::activeSessionPath` accepts a
  `const QString &projectCwd` argument. Its body walks up
  `projectCwd` via `cdUp`, encoding each ancestor with
  `encodeProjectPath` to Claude Code's `<dashed-cwd>` directory
  name, and returns the newest `*.jsonl` from the deepest matching
  `~/.claude/projects/<encoded>/`. `ClaudeStatusBarController::refreshBgTasksButton`
  resolves its transcript with `focusedSessionPath()` (ANTS-6227).
  That helper returns the tab tracker's transcript for the focused
  shell first, and falls back to `activeSessionPath` on the focused
  terminal's `shellCwd()`, except for a tab the tracker reports
  `NotRunning`, which gets no transcript (ANTS-6627). Nothing else in `claudestatuswidgets.cpp`
  calls `activeSessionPath`. Without all three pieces, the dialog
  shows the system-wide newest `.jsonl` regardless of the active
  tab's project — visible to the user as "background tasks from
  another window's project leaking into this window's button". The
  source-grep checks the header signature, implementation walk-up,
  the helper's order, and the call site.

- **INV-12** (liveness sweep, added 0.7.49 — user feedback
  2026-04-27 "Background Tasks are showing 12 tasks but there
  shouldn't be any"):
  Transcript-only completion detection misses tasks whose
  completion events Claude Code never recorded (the assistant
  moved on without polling `BashOutput`). Those linger as
  `finished == false` indefinitely, producing a phantom
  running-count chip on the status bar. The fix adds a liveness
  sweep at the end of `parseTranscript`: for each unfinished task
  with a non-empty `outputPath`, mark it finished if (a) the
  output file no longer exists. Condition (b), a 60 s staleness
  window, is withdrawn (ANTS-5773 § 2.6): a quiet shell is still
  running. The process-start rule (ANTS-5773 § 2.2) retires the
  phantoms instead. Pieces:
  1. `claudebgtasks.cpp::parseTranscript` references
     `QFileInfo::exists()` (or `fi.exists()`).
  2. `ClaudeBgTaskTracker::rescan` is exposed in `public slots:`
     so the periodic-tick path can call it directly.
     `setTranscriptPath` short-circuits when the path is
     unchanged, so it can't be the entry point for the periodic
     sweep on a quiet transcript.
  3. `ClaudeStatusBarController::refreshBgTasksButton` (moved
     from MainWindow by ANTS-1146) calls `m_bgTasks->sweepLiveness()`
     whenever the resolved transcript path is the same as the
     previous one (forcing the liveness check to re-run). The 2 s
     status timer drives `refreshBgTasksButton` directly on the
     controller (post-1146 connect target), so the sweep keeps
     firing while the transcript itself is silent.


- **INV-13** (liveness un-latch, ANTS-1840 — indie-review #6
  2026-05-22): the INV-12 sweep flips `finished` to `true` from a
  *heuristic* (output file gone), but `sweepLiveness`
  used to `continue` past any finished task and so never reconsidered
  it. A long build that goes quiet > 60 s (CMake configure, slow link)
  was flagged finished and stayed finished even after it resumed
  printing — `poll()` skips `rescan()` while the transcript mtime is
  unchanged, so the sweep was the only thing watching, and it never
  un-latched. Fix: a `finishedByLiveness` flag on
  `ClaudeBackgroundTask` distinguishes a heuristic finish from a
  transcript-authoritative one (BashOutput `completed`/`killed`/
  `failed`, `KillShell`). `sweepLiveness` now re-derives liveness for
  finished tasks too: a `finishedByLiveness` task whose output file
  exists again flips back to running (ANTS-5773: only a missing file
  finishes one now); a
  transcript-authoritative finish is permanent and never reconsidered.
  Behavioral (link-based): `SweepLivenessUnlatchesResumedTask` and
  `SweepLivenessKeepsTranscriptFinish`.

- **INV-16** (dialog does not outlive its tracker, ANTS-5049): closing
  the tab that owns a `ClaudeBgTaskTracker` calls
  `ClaudeStatusBarController::untrackBgShell`, which does `delete
  tracker;` with no signal and no pointer anywhere cleared. `ClaudeBgTasksDialog` holds that
  tracker as a raw `ClaudeBgTaskTracker *m_tracker`, so a dialog left
  open across the delete keeps a dangling pointer; its null checks
  (`if (!m_viewer || !m_tracker) return;`) never catch this because
  the pointer is never set to null. Bug report: "open Background
  Tasks, then close that tab while the dialog is open. Not
  reproduced" — a dangling-pointer read is undefined behavior and does
  not reliably crash in a Release build, which is why the reporter
  could not reproduce it by eye. The intended fix holds a `QPointer`
  (or equivalent) and closes the dialog once its tracker is destroyed.
  Behavioral (link-based): `DialogClosesWhenTrackerDestroyed` —
  constructs a real `ClaudeBgTasksDialog` against a real
  `ClaudeBgTaskTracker`, offscreen, deletes the tracker the way
  `untrackBgShell` does, and checks the dialog is no longer open
  (deleted or hidden).

- **INV-17** (refresh path does not dereference a dead tracker,
  ANTS-5049): the dialog's Refresh button (`bgTasksRefreshBtn`) is
  wired straight to `rebuild()`, which reads `m_tracker->tasks()`.
  Once the tracker behind it is destroyed, a Refresh click walks into
  the same dangling pointer as INV-16. In a Release build this may or
  may not crash depending on what the allocator has done with the
  freed memory — a build with sanitizers turned on is what catches it
  reliably, by aborting on the use-after-free. The behavioral check
  therefore leans on INV-16: once the dialog has closed for INV-16,
  the Refresh button is unreachable and the invariant holds trivially;
  while the dialog is still open (the live defect), finding the button
  still wired to a dead tracker is itself the failure this invariant
  reports. The test does not click it: a use-after-free in the shared
  bundle process can corrupt later tests.
  Behavioral (link-based): `RefreshAfterTrackerDestroyedDoesNotCrash`.

- **INV-18** (a partial helper line is not a move, ANTS-6627):
  `walkHelperTranscripts` returns true only when it folds in an event
  or a helper's meta flag changes. A helper whose last line is still
  being written leaves the file longer than the cursor on every poll;
  that alone MUST NOT read as a move, or `poll()` rescans every 2 s.
  Behavioral: `Ants6627PartialHelperLineIsNotAMove`.

- **INV-19** (a foreground helper's result ends no task, ANTS-6627):
  the completion fallback that scans a result's text for running ids
  MUST skip the result of an `Agent` or `Task` call. Such a result has
  status `completed` and its text can name a running background id.
  A completion result of any other call still ends the task it names.
  Behavioral: `Ants6627ForegroundAgentResultEndsNothing`.

- **INV-20** (a re-read helper counts once, ANTS-6986): a helper file
  that cannot be resumed (replaced, truncated, rewritten) is read again
  from the top into the shared accumulator. A background launch it
  repeats MUST keep its one task, not start a second.
  Behavioral: `Ants6986ReplacedHelperCountsOnce`.

- **INV-21** (a background skill counts, ANTS-6293): a `Skill` result with
  status `forked`, `background` true and an `agentId` MUST start an agent
  task named after the skill, ended by its notice like any other. A skill
  that ran in the foreground starts none.
  Behavioral: `Ants6293BackgroundSkillCountsAsAgent`.

## How to verify pre-fix code fails

```bash
git checkout fc1201c -- src/ CMakeLists.txt
cmake --build build --target test_claude_bg_tasks_button
ctest --test-dir build -R claude_bg_tasks_button
# Expect: every invariant fails — pre-0.7.38 source has no
# claudebgtasks.{cpp,h}, no button, no dialog.
```
