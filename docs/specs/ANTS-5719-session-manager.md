<!-- ants-spec-format: 1 -->
# ANTS-5719 — Claude Code session manager: see, park and resume sessions by memory

**Status:** accepted (2026-10-16) — amended with § 14 Reload and INV-10; review-contract capped at loop 4; the loop-4 fixes were read by no lane.
**Kind:** feature.
**Source:** ROADMAP ANTS-5719 (user request 2026-10-15).
**Blocker for:** ANTS-5720 (heavy jobs take turns).

**Layman:** One window lists every Claude session in your tabs, what it is
doing and how much memory it uses; idle sessions can be parked to free
memory and brought back in the same tab with the conversation intact.

## 1. Goal

A user running many Claude Code sessions in Ants tabs can see, in one
window, each session's state, how long it has been idle and how much memory
its whole process tree uses. They can park an idle session, which ends its
`claude` process and frees that memory, and resume it later in the same tab
with the same conversation. Ants warns when free memory runs low, naming
what to park. When memory becomes critical, Ants parks the longest-idle
sessions by itself, one at a time, and says which.

## 2. Problem

1. **Memory runs out with many sessions open.** Measured 2026-10-15 on the
   user's 32 GB host with `ps -eo rss,comm` summed per command: 18 `claude`
   processes held 5.4 GB (191–435 MB each), 18 `ants-mcpd` 0.9 GB and 4
   `clangd` 2.3 GB, with about 9 GB available. Sessions also start builds
   and test suites that spike memory.
2. **Nothing in Ants measures memory.** No code under `src/` reads RSS,
   PSS, `smaps_rollup` or `MemAvailable` (search for those names across
   `src/`, 2026-10-15, found none).
3. **An idle session costs memory for nothing, and freeing it by hand is
   risky.** Quitting `claude` and resuming it later works today:
   `MainWindow::openClaudeProjectsDialog` writes
   `cd <path> && claude --resume <id>` into a tab. But the user has to find
   which session is idle and large, remember its id, and must not quit one
   that is mid-task.
4. **The system's last resort is a kill.** `earlyoom` runs with `-m 6 -s 10`
   (read from `/etc/sysconfig/earlyoom`, 2026-10-15): when available memory
   is under 6 % (about 1.9 GB here) and free swap under 10 %, it kills a
   process, which may be a Claude session mid-task.

## 3. Scope decisions (agreed with the user)

All made by the user on 2026-10-15.

- **Parking is the user's click, except at critical memory.** Below the
  warning threshold Ants only suggests. Below the critical threshold it
  parks by itself (§ 4.6).
- **Only sessions in Ants tabs.** Those are the ones Ants can resume in
  place. Sessions in other terminals are not listed.
- **Heavy-job turn-taking is a second step**, ANTS-5720, not this spec.
- **The warning threshold is 4 GB available**, adjustable in Settings.

Set in this spec (not asked): the critical threshold is 2.5 GB available,
above earlyoom's 6 % line (about 1.9 GB here), so parking acts before
earlyoom kills. Adjustable in Settings.

## 4. Surface

### 4.1 Where a session's facts come from

`ClaudeTabTracker` already finds each tab's `claude` process
(`ClaudeIntegration::findClaudeChildPid`), its transcript path, and keeps
`ShellState` with `state`, `awaitingInput` and `idleSinceMs`. The session
id is the transcript's basename without `.jsonl`
(`ClaudeTabTracker::shellForSessionId` maps the other way). A new accessor exposes what the tracker holds
privately:

```cpp
// claudetabtracker.h
struct SessionFacts {
    pid_t shellPid = 0;
    pid_t claudePid = 0;        // 0 when no claude is running
    QString sessionId;          // transcript basename minus .jsonl; may be empty
    QString transcriptPath;
    qulonglong startTicks = 0;   // exact process identity from stat
};
SessionFacts sessionFacts(pid_t shellPid) const;
```

### 4.2 Memory sampling — new module `src/sessionmemory.{h,cpp}`

```cpp
namespace sessionmemory {
struct Helpers {
    pid_t pid = 0;
    qulonglong start = 0;
    QSet<QByteArray> commands; // hashes only
};
struct TreeSample {
    qint64 pssKb = 0;        // sum of Pss over the tree
    qint64 cpuTicks = 0;     // sum of utime+stime over the tree
    int processes = 0;
    bool capped = false;     // the walk hit kMaxTreePids
    bool approximate = false; // some process fell back to VmRSS (§ 6)
    bool otherDescendant = false;
    QHash<pid_t, qint64> counters; // latest per-process CPU counters
    Helpers helpers;
};
constexpr int kMaxTreePids = 256;
// One pass per tick for every root: read /proc/<p>/stat once for every
// process to build a ppid map, then collect each root's descendants from
// it, root included (this also finds a child whose forking thread exited,
// which is in no task/<tid>/children file). Read /proc/<p>/smaps_rollup
// (Pss) for the collected processes only.
QHash<pid_t, TreeSample> sampleTrees(const QList<pid_t> &roots,
                                     const QString &procRoot = "/proc",
                                     const QHash<pid_t, pid_t> &claudes = {},
                                     const QHash<pid_t, Helpers> &known = {});
// MemAvailable from <procRoot>/meminfo, in kB; -1 when unreadable.
qint64 memAvailableKb(const QString &procRoot = "/proc");
}
```

- **PSS, not RSS.** RSS counts shared pages once per process, so 18 node
  processes sharing a runtime would be over-counted. PSS divides shared
  pages between their users, so tree sums add up to real use.
- **The tree is rooted at the tab's shell**, so it includes `claude`, its
  MCP servers, `clangd`, and any build or test it started.
- `procRoot` is a test seam: a fixture directory stands in for `/proc` in
  both the monitor's regular sample and the final pre-park walk.
- A process that exits mid-walk is skipped, not an error.

A `SessionMonitor` (`QObject`, in the same module) samples every tracked
shell plus `MemAvailable` every 5 seconds on a `QTimer`, while
`session_manager_enabled` is true. While it is false there is no monitor
(§ 14), and the "Session Manager…" menu item is disabled. It keeps the last 12 CPU intervals per session
(one minute) and the latest counters and emits `sampled()`.

### 4.3 The manager window — new `SessionManagerDialog`

Non-modal. Opened from the Claude menu, "Session Manager…", shortcut key
`session_manager` (no default; Ctrl+Shift+M is the "Center window"
action in `src/mainwindow_menus.cpp`). One row
per tab whose shell has a running or parked Claude session:

| Column | Source |
|---|---|
| Tab | tab title (the full title, as `TabListPanel` shows) |
| Project | `claude`'s cwd basename |
| State | `claudestate::display()` mapped to a `ClaudeTabIndicator::Glyph` as `src/claudestatuswidgets.cpp` does, in words (`TabListPanel::stateLabel`) and its colour; "Parked" for a parked tab |
| Idle | now − `idleSinceMs`, when the state is Idle |
| Memory | tree PSS from § 4.2, in MB |
| Action | **Park**, **Resume** or **Go to tab** |

A header line shows available memory and the total of all listed trees.
Rows update in place. They sort by memory, largest first, except while
the pointer or keyboard focus is inside the list. **Park** is enabled only when the row
passes § 4.4's manual check; its tooltip says why when it is not.

### 4.4 Who may be parked

The window, warning and automatic parking use the same `parkVerdict`.
Use the first failing check in this order.

| Condition | Verdict |
|---|---|
| No Claude process | `NotRunning` |
| No valid transcript id | `NoSession` |
| Awaiting an answer | `WaitingOnUser` |
| State other than Idle | `Busy` |
| Possible draft, or input sent since Idle began and at most five minutes ago | `DraftInComposer` |
| Any pending background work (below), or tree CPU at least `session_manager_busy_cpu_ms` in the last minute, or an incomplete walk | `ChildrenBusy` |
| Automatic only, any child of Claude that is not a helper (below) | `ChildrenBusy` |
| No matching idle record from Claude Code for this PID or no known start time | `Unconfirmed` |
| Too few consecutive CPU readings for this process and conversation | `Measuring` |
| Automatic only, idle less than `minIdleMs` | `TooRecent` |
| Automatic only, selected tab | `Focused` |
| All checks pass | `Ok` |

A pending background shell, agent, monitor, future `ScheduleWakeup`,
`CronCreate` without a matching successful `CronDelete`, or running
background `Workflow` blocks both modes even at zero CPU. Use the same
transcript walk and process-start cutoff as the background task counts.
Keep the timers and workflows out of the visible task list and tab counts.
Read the wake time as an ISO timestamp or a delay in seconds from the
tool call. An unknown wake time stays pending. Match cron deletions to
the job ID returned at creation. A completion or stop ends the matching
workflow.

Automatic parking also checks each direct child of Claude. A helper is
a non-shell executable started within 60 seconds of Claude. A later child
also qualifies if its executable basename and full argument list, including
argument boundaries, match a helper already seen under that Claude PID and
start tick. Keep only a hash for each command. Never learn a new command
from a late child. A shell, unreadable executable or unknown start time
always blocks automatic parking. A helper's own children and siblings of
Claude contribute only to tree CPU and memory.

A manual park needs two readings for one CPU interval. An automatic
park needs a baseline and twelve five-second intervals, one full minute.
A missing Claude counter, incomplete walk or different PID, start tick
or conversation resets the baseline. A fresh walk before parking checks
new CPU use and descendants again.

The composer must have no possible draft. The last input must either
predate `idleSinceMs` or be more than five minutes old. A possible
draft never ages out. Stamp keys that send input, including broadcast
receivers and input methods, and stamp pastes, their submit key and
messages Ants sends. Backslash followed by Enter keeps a draft, including
when Ants submits a paste. While Claude is busy or its state is unknown,
Enter and Ctrl+C cannot clear a draft. A queued message with nothing typed
after it stops being a draft once Claude is idle. Escape or Ctrl+C after an
Enter during that busy turn can restore queued text and marks a possible draft. A plain
shell keeps its ordinary input behaviour.

Claude Code's own session record must identify the same conversation as
the transcript basename and say idle. A command-line match alone never
authorizes a signal. Recheck the tab after preparation, then read Claude's
record again after window approval, immediately before signalling. Refuse
on missing, changed or busy status. The disabled Park button explains
when Claude has not confirmed the conversation is idle.

### 4.5 Parking and resuming

**Park** (manual or automatic), on a session whose verdict is `Ok`:

1. Record `{sessionId, cwd, flags, claudePid, startTicks}` in `SessionMonitor`, keyed by shell
   pid (`parkedRecord(shellPid)` reads it; every consumer reads it there). `cwd` is
   `/proc/<claudePid>/cwd`. `flags` are the arguments of
   `/proc/<claudePid>/cmdline` that are on an allowlist:
   `--model <v>`, `--permission-mode <v>`, `--dangerously-skip-permissions`,
   `--add-dir <v>`. All three options with values also accept `--name=value`.
   Anything else is dropped.
2. Send `SIGTERM` to `claudePid` only, never the shell, through

   ```cpp
   enum class ParkResult { Exited, StillRunning, NoSuchProcess };
   // SIGTERM, then poll until the pid is gone or timeoutMs passes.
   ParkResult sessionmemory::terminateAndWait(pid_t pid, int timeoutMs,
       std::optional<qulonglong> expected = {}, std::stop_token stop = {});
   ```

   with `timeoutMs` 10000 on the worker pool. Open a process handle and
   check its start tick against the tracker before sending TERM through
   that handle. Quitting cancels both the approval wait and the exit wait.
   `SessionMonitor` emits `parkFinished(shellPid, ParkResult)` on the GUI
   thread; the dialog, the status-bar message and the next auto-park step
   all wait for it. The transcript is already on disk: Claude Code
   appends each message as it is written.
3. Once exit is confirmed and the tracker reports `NotRunning`, the
   tab-dot provider in `src/claudestatuswidgets.cpp` shows `Glyph::Idle`
   (grey) for that shell instead of hiding the dot, and the manager row
   reads "Parked".

Drop the record when a new Claude process in the tab is confirmed by
its own session record, the shell is untracked, the tab closes, the
manager is disabled or a signal cannot be sent. On `StillRunning` after
ten seconds, keep the record for up to ten more minutes. Show “Claude
has not exited yet” and allow neither a second park nor Resume. Verify
the original PID and start tick on the worker. If that process exits in
time, make the record available for Resume as soon as the tab is back at
the shell. Losing track of the child alone does not prove exit. Discard
the waiting record on new input, a busy Claude record, a changed
conversation or expiry. Ants never sends `SIGKILL`.

**Resume** uses the same builder from the row and the tab menu.
It builds `cd <cwd> && claude --resume <sessionId> <flags>`, passing every
value through `shellQuote`. Refuse ids outside
`^[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}$`.
Use `TerminalWidget::writeCommand` only when the shell is in the foreground
with no Claude child and the last signed OSC 133 region confirms a fresh
primary prompt in this tab. The cursor must be at the end of the prompt,
with no text or input since then. A continuation or a shell builtin reading
input does not qualify. Without confirmation, copy the command and tell
the user to paste it at a fresh prompt in the same tab and press Enter.
Sending or copying the command leaves the parked record in place.

A parked record lives in memory only. After Ants restarts, a parked tab is
a plain shell; the session is still resumable from Projects & Sessions
(`ClaudeProjectsDialog`).

### 4.6 Warning and automatic parking

A state machine fed one `MemAvailable` sample per tick:

```cpp
enum class MemLevel { Ok, Low, Critical };
// Hysteresis 512 MB: Low starts below warn, ends above warn + 512 MB;
// Critical starts below critical from any level (Ok may go straight to
// Critical), ends above critical + 512 MB, returning to Low or Ok.
MemLevel nextLevel(MemLevel current, qint64 availKb,
                   qint64 warnKb, qint64 criticalKb);
```

- **Entering Low**: one status-bar message naming the three largest
  parkable sessions (verdict `Ok` with `automatic = false`) and a button
  that opens the manager. Not repeated until the level has left Low.
- **While Critical**, and `session_manager_auto_park` is true: every 10 s,
  park the parkable session (verdict `Ok` with `automatic = true`) that has
  been idle longest. One per step. Each park is announced in the status bar
  with the tab's name. It stops when the level leaves Critical or nothing
  is parkable. Announce "nothing parkable" once.
- **After a failure**, including preparation failure or timeout, remember
  the Claude PID and start tick for that conversation. Skip it on later
  automatic steps and try the next longest idle candidate. A new process
  or session, or a change out of idle eligibility in the tracker, clears
  the failure. Continuing memory pressure alone never retries it. A manual
  retry must wait until the exit watch ends and still pass § 4.4.

### 4.7 Configuration and hot reload

| Key | Default | Meaning |
|---|---|---|
| `session_manager_enabled` | `true` | sampling, warning and auto-park on |
| `session_manager_warn_mb` | `4096` | Low below this many MB available |
| `session_manager_critical_mb` | `2560` | Critical below this |
| `session_manager_auto_park` | `true` | park by itself while Critical |
| `session_manager_auto_park_min_idle_min` | `10` | auto-park only after this idle time |
| `session_manager_busy_cpu_ms` | `1000` | tree CPU per minute at or above which a session is `ChildrenBusy` |

The busy default rests on one measurement (2026-10-15, 60 s per Claude
tab tree): eight trees used 380–720 ms, ten used 2560–11400 ms; which
were idle was not recorded. A second (2026-10-16, 60 s, `/proc/<p>/stat`
utime+stime summed over the tree) had no tab in the Idle state: two trees
waiting on the user used 510 and 8120 ms, and a shell with no `claude`
used 0. On 2026-12-31 an idle Claude session with its servers used
140–290 ms of CPU per minute. The default stays at 1000 ms.

Values are read when `MainWindow::onConfigFileChanged` and the Settings
dialog's Apply path run, so a change applies without a relaunch. Both
call `SessionManagerController::applyConfig` (§ 14).

## 5. Invariants

- **INV-1** — `sampleTrees` returns, per root, the PSS sum of the root and every
  descendant, each process once.
  *Test:* `tests/features/session_manager/test_session_manager.cpp`
  `SessionManager.Inv1TreeSumsEveryDescendantOnce`, against a fixture
  `procRoot` with a three-level tree whose `smaps_rollup` files carry known
  Pss values, a second root that is a descendant of the first, and two
  processes whose `stat` ppids point at each other.
  *Breaks when:* the walk skips grandchildren, leaves the nested root's
  processes out of the outer root's sum, counts a process twice within
  one root, or loops on the ppid cycle.

- **INV-2** — `sampleTrees` stops a root's tree at `kMaxTreePids` and sets its `capped`.
  *Test:* same file, `Inv2WalkIsCapped`, fixture tree of 300 processes.
  *Breaks when:* the walk follows a cycle or runs unbounded.

- **INV-3** — `parkVerdict` returns the first failing reason in § 4.4's
  order, and `Ok` only when every check passes. Recent input blocks
  parking for five minutes during the same idle period. Drafts never expire.
  *Test:* same file, `Inv3VerdictTable`, a table with one row per verdict
  and one `Ok` row, for both `automatic` values.
  *Breaks when:* a busy, waiting or drafting session can be parked, or
  `TooRecent`/`Focused` block a manual park.

- **INV-4** — Parking checks the tracked start tick and signals only the
  confirmed Claude process through its process handle, using `SIGTERM`.
  It never escalates to `SIGKILL`.
  *Test:* same file, `Inv4ParkSignalsClaudeOnly`, calling
  `terminateAndWait`: a fake shell with a child `sleep 300` returns
  `Exited`, the child gone and the shell alive; a child that ignores
  `SIGTERM` (`trap '' TERM`) with a 500 ms timeout returns `StillRunning`
  and is still alive afterwards. The park path, driven with a fake
  `SessionFacts` and a recording terminate function, passes `claudePid`
  and never `shellPid`.
  *Breaks when:* the shell or a sibling is signalled, or a stubborn child
  is killed.

- **INV-5** — The resume command is
  `cd <cwd> && claude --resume <id> <flags>` with every value shell-quoted,
  flags limited to § 4.5's allowlist, and a malformed id refused.
  *Test:* same file, `Inv5ResumeCommand`: a cwd holding a space and a
  quote, a cmdline holding an allowlisted flag and `--print`, and an id
  of `x; rm -rf ~`.
  *Breaks when:* a value is unquoted, a non-allowlisted flag survives, or
  the bad id produces a command.

- **INV-6** — `nextLevel` applies § 4.6's thresholds with 512 MB
  hysteresis.
  *Test:* same file, `Inv6LevelHysteresis`, a sample series crossing each
  threshold down, wobbling inside the band, then rising above it.
  *Breaks when:* the level flaps inside the band, or a single sample below
  critical taken from Ok does not return Critical.

- **INV-7** — While Critical with auto-park on, each free 10 s step picks
  one session if eligible, the longest idle with an `Ok` automatic verdict
  and no outstanding failure. With auto-park off it picks none.
  *Test:* same file, `Inv7AutoParkPicksLongestIdle`, with the monitor's
  park action replaced by a recorder.
  *Breaks when:* two sessions park in one step, the focused tab parks, or
  the config key is ignored.

- **INV-8** — The six config keys exist with § 4.7's defaults and are
  applied on both reload paths.
  *Test:* same file, `Inv8ConfigKeysAndReload`: round-trip through
  `Config`, and a source check that `onConfigFileChanged` and the Settings
  apply path both call `SessionManagerController::applyConfig`.
  *Breaks when:* a key is misspelt, a default differs, or one reload path
  is missed.

- **INV-9** — Trust boundary: the values in a parked session's resume
  command come only from `/proc` and the transcript basename, and reach
  the shell only through INV-5's builder.
  *Test:* same file, `Inv9OnlyTheBuilderResumesParked`: a source check
  that the park and resume code calls `writeCommand` only with the
  builder's result.
  *Breaks when:* the parked-session resume formats its own command.

- **INV-10** — `SessionManagerController::setEnabled(false)` destroys the
  monitor, with its timer, samples and parked records, and closes the
  manager window; `setEnabled(true)` builds a fresh one from the current
  config. No relaunch is involved.
  *Test:* same file, `Inv10EnabledStopsAndStarts`: enable, park a fake
  session through a recording terminate function, disable — `monitor()`
  is null and an open `SessionManagerDialog` has been destroyed; enable —
  `monitor()` is non-null, a different object, holding no parked record,
  its timer active.
  *Breaks when:* the monitor, its parked records or the window survive a
  disable, or an enable reuses the old monitor.

- **INV-11** — Any pending background task blocks both modes. A child of Claude that is not a helper blocks automatic parking.
  *Test:* `SessionManager.Inv11QuietWorkStaysRunning`.

- **INV-12** — A failed session yields to the next eligible session until its state or identity changes.
  *Test:* `SessionManager.Inv12FailedSessionYields`.

- **INV-13** — After approval, re-read Claude’s own idle status and conversation id before TERM.
  *Test:* `SessionManager.Inv13CheckAgainAfterApproval`.

- **INV-14** — Resume types only at a confirmed empty primary prompt with the shell in the foreground. Copy otherwise and retain the record until Claude runs.
  *Test:* `SessionManager.Inv14ResumeNeedsPrimaryPrompt`.

- **INV-15** — Each broadcast receiver tracks its own draft.
  *Test:* `SessionManager.Inv15BroadcastTracksDraft`.

- **INV-16** — A matching idle session record is required even when the command line looks like Claude.
  *Test:* `SessionManager.Inv16ClaudeRecordRequired`.

- **INV-17** — Keys that send nothing leave the input timestamp unchanged.
  *Test:* `SessionManager.Inv17OnlySentKeysStamp`.

- **INV-18** — Refresh preserves controls and holds row order while the pointer or keyboard focus is inside.
  *Test:* `SessionManager.Inv18RefreshKeepsControls`.

- **INV-19** — Manual parking needs two samples and automatic parking needs a full minute of intervals.
  *Test:* `SessionManager.Inv19MeasureBeforeParking`.

- **INV-20** — Backslash then Enter keeps a draft.
  *Test:* `SessionManager.Inv20ContinuationKeepsDraft`.

- **INV-21** — Resume accepts separate and equals-form option values.
  *Test:* `SessionManager.Inv21EqualsFlags`.

- **INV-22** — Quitting cancels pending approval and process exit waits.
  *Test:* `SessionManager.Inv22QuitCancelsWait`.

- **INV-23** — Both the regular walk and the final walk check direct children and CPU before automatic parking.
  *Test:* `SessionManager.Inv23FreshWalkProtectsWork`.

- **INV-24** — A restarted helper must match the early executable and full command under the same Claude PID and start tick.
  *Test:* `SessionManager.Inv24RestartedHelper`.

- **INV-25** — Watch a slow exit for ten minutes. Enable Resume only on exit. Cancel the watch on input or activity.
  *Test:* `SessionManager.Inv25LateExit`.

- **INV-26** — Pending wake-ups, cron jobs and background workflows block both modes without adding visible tasks.
  *Test:* `SessionManager.Inv26ScheduledWork`.

- **INV-27** — Pastes, submit and direct input from Ants stamp the last input time. A submitted continuation stays a draft.
  *Test:* `SessionManager.Inv27SentInput`.

- **INV-28** — Busy Enter and Ctrl+C preserve drafts. A queued message is no draft once Claude is idle. Escape can restore it before then.
  *Test:* `SessionManager.Inv28BusyComposer`.

## 6. Failure modes

- **`smaps_rollup` unreadable** (older kernel, permission): fall back to
  `VmRSS` from `/proc/<p>/status` and mark the figure "approx." in the
  window.
- **The tracker has no session id yet** (transcript not created): the
  verdict is `NoSession`; the tooltip reads "No conversation to resume yet".
- **`claude` has not exited after 10 s** — report the delay, watch for
  ten minutes, and never escalate (§ 4.5).
- **A child outlives `claude`** (an MCP server or `clangd` that does not
  exit with it; unverified on this host): Ants does not kill it.
- **The user types into a parked tab** before resuming: that is a normal
  shell; the Resume button stays until a drop condition in § 4.5 fires.
- **A parked session misses peer messages.** `session_message` mail waits
  in the store and is read on resume; a `SendMessage` to a parked session
  finds no live session.
- **Auto-park cannot free enough** (every session busy): the warning stays
  and "nothing parkable" is announced once; earlyoom remains the backstop.
- **Many tabs**: each 5 s tick reads one `stat` file per process on the
  system, once, plus one `smaps_rollup` per process in a tracked tree.

## 7. Tests

All in `tests/features/session_manager/` with a `spec.md` pointing here,
compiled into the bundle `build_target_for` names, label `features`. Each
test is seen failing against a build without the feature before it is
counted. INV-1 through INV-28 have the tests named in § 5.
`RetainUntilClaudeRuns`, `ScheduledWorkReachesTab` and
`ListKeepsButtonAndFocus` additionally check record lifetime, task tracking
and keyboard focus.

## 8. Alternatives considered (and rejected)

- **Freeze idle sessions with `SIGSTOP`.** Frees no memory: a stopped
  process keeps its pages until the kernel swaps them, which is the
  slowness the user wants to avoid.
- **Quit by typing `/exit` into Claude.** Depends on the composer being
  empty and the UI accepting it; `SIGTERM` does not depend on screen state.
- **Extend the Tab List Panel instead of a window.** The panel is a narrow
  tab switcher; memory figures and actions would crowd it.
- **RSS instead of PSS.** Over-counts shared pages (§ 4.2).
- **Auto-park on idle time alone.** The user chose click-only except at
  critical memory (§ 3).

## 9. Out of scope

- Heavy jobs taking turns under load — tracked by ANTS-5720.
- Sessions outside Ants tabs (§ 3).
- Keeping parked records across an Ants restart — deferred; not yet queued.

## 10. What checks this

| Rule | What catches a breach |
|------|----------------------|
| INV-1 | `SessionManager.Inv1TreeSumsEveryDescendantOnce` |
| INV-2 | `SessionManager.Inv2WalkIsCapped` |
| INV-3 | `SessionManager.Inv3VerdictTable` |
| INV-4 | `SessionManager.Inv4ParkSignalsClaudeOnly` |
| INV-5 | `SessionManager.Inv5ResumeCommand` |
| INV-6 | `SessionManager.Inv6LevelHysteresis` |
| INV-7 | `SessionManager.Inv7AutoParkPicksLongestIdle` |
| INV-8 | `SessionManager.Inv8ConfigKeysAndReload` |
| INV-9 | `SessionManager.Inv9OnlyTheBuilderResumesParked` |
| INV-10 | `SessionManager.Inv10EnabledStopsAndStarts` |
| INV-11 | `SessionManager.Inv11QuietWorkStaysRunning` |
| INV-12 | `SessionManager.Inv12FailedSessionYields` |
| INV-13 | `SessionManager.Inv13CheckAgainAfterApproval` |
| INV-14 | `SessionManager.Inv14ResumeNeedsPrimaryPrompt` |
| INV-15 | `SessionManager.Inv15BroadcastTracksDraft` |
| INV-16 | `SessionManager.Inv16ClaudeRecordRequired` |
| INV-17 | `SessionManager.Inv17OnlySentKeysStamp` |
| INV-18 | `SessionManager.Inv18RefreshKeepsControls` |
| INV-19 | `SessionManager.Inv19MeasureBeforeParking` |
| INV-20 | `SessionManager.Inv20ContinuationKeepsDraft` |
| INV-21 | `SessionManager.Inv21EqualsFlags` |
| INV-22 | `SessionManager.Inv22QuitCancelsWait` |
| INV-23 | `SessionManager.Inv23FreshWalkProtectsWork` |
| INV-24 | `SessionManager.Inv24RestartedHelper` |
| INV-25 | `SessionManager.Inv25LateExit` |
| INV-26 | `SessionManager.Inv26ScheduledWork` |
| INV-27 | `SessionManager.Inv27SentInput` |
| INV-28 | `SessionManager.Inv28BusyComposer` |
| § 4.3 window layout | **nothing** — visual; checked by hand when built |

## 11. Cross-doc impact

- `docs/subsystems.md`: add `sessionmemory` and `SessionManagerDialog`.
- `docs/standards/mcp-config-keys.md` is for MCP keys only; the six keys
  go in the user-facing config documentation.
- CHANGELOG under `[Unreleased]` when it ships.

## 12. Cold-eyes loop log

Rows live in `../reviews/ANTS-5719-session-manager-loop-log.md`.

## 13. Resource cost

Per tracked shell, keep up to 256 helper command hashes, 12 interval summaries and the latest counters for up to 256 processes. One `QTimer` at 5 s.
No new dependencies.

## 14. Reload

- **Settings** reach a running terminal on a config re-read or the
  Settings dialog's Apply (§ 4.7).
- **A code change** needs a terminal relaunch. The feature reads tab state
  (`ClaudeTabTracker`) and writes into tabs (`writeCommand`, the tab-dot
  provider), and both live in the terminal process.
- **Own process: no**, for the same reason. Sampling `/proc` could run
  outside, but every verdict needs the tracker and every park or resume
  needs a tab, so the terminal-side half would still need a relaunch.
- **Stop/start control: `session_manager_enabled`.** One owner holds the
  feature's state, so turning the key off tears it all down and turning
  it on rebuilds it (INV-10). A stuck monitor is restarted by turning the
  key off and on. Disabling drops parked records; those sessions stay
  resumable from Projects & Sessions (§ 4.5).

```cpp
// sessionmemory.h — owned by MainWindow
class SessionManagerController : public QObject {
public:
    void applyConfig(const Config &cfg); // setEnabled, then the monitor's own keys
    void setEnabled(bool on);            // false: delete monitor, close window
    SessionMonitor *monitor() const;     // null while disabled
};
```
