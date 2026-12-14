# AskUserQuestion lights the "awaiting input" tab dot (ANTS-1858)

## Problem

The per-tab Claude state dot only turns red ("awaiting input") via
`TerminalWidget::checkForClaudePermissionPrompt`, which anchors on the
tool-PERMISSION footer ("Tab to accept" / "Do you want to proceed").
An `AskUserQuestion` prompt blocks Claude on the user just the same, but
renders a different footer ("Enter to select · ↑/↓ to navigate · Esc to
cancel") and fires no `PermissionRequest` hook (it is auto-allowed, not
a gate). So the dot stayed grey (Idle) during a question — the user
couldn't tell from the tab strip that Claude was waiting on them.

**Follow-up (2026-05-25):** the first fix lit the dot but it never
cleared — it stayed lit after the user answered. The clear relied
solely on the footer-gone N=3 debounce, which runs on the trailing-edge
`m_claudeDetectTimer` (single-shot 300 ms, restarted on every PTY
batch). Claude's spinner repaints faster than 300 ms during active work,
so the scan rarely runs and the debounce never accumulates 3 misses; at
idle it fires once. So `claudeQuestionCleared()` never emitted.

Two-layer fix: (a) the detect timer is made a throttle (fires every
~300 ms *during* output, not only after it settles) so the footer-gone
debounce actually accumulates — this is the load-bearing clear and needs
no hooks; (b) a `toolFinished`/`sessionStopped` belt mirrors the
permission path for an instant clear *when* Ants' Claude hooks are
installed. Hook events reach Ants only via an installed
PreToolUse/PostToolUse/Stop hook POSTing to the UDS hook server, which
is not guaranteed — so (a) is what fixes the common case.

## Invariants

### INV-1 — scanner detects the selection-prompt footer

`checkForClaudePermissionPrompt` recognises the AskUserQuestion /
pure-selection footer by the anchor "enter to select", in any letter case
(`ClaudePromptDetect::containsQuestionAnchor`), and emits a rule-less
`claudeQuestionDetected()` signal when it appears. Claude Code has printed
the footer both capitalised and all lowercase (ANTS-7917).

### INV-2 — permission prompt wins (no double-fire)

The question branch only fires when no tool-permission footer is
present on screen (`questionFooter && !permFooter`), so a genuine
permission prompt that also renders a select menu still takes the
allowlist-rule path, not the question path.

### INV-3 — debounced clear

When the selection footer leaves the screen, `claudeQuestionCleared()`
fires only after the same N=3 consecutive-miss debounce the permission
footer uses, so a transient TUI repaint doesn't drop the dot mid-prompt.

### INV-4 — mainwindow lights the dot + label, NO button

The `claudeQuestionDetected` handler calls
`markShellAwaitingInput(pid, true)` (red dot) and
`setPromptActive(true)` ("Claude: prompting" label) for the owning tab,
and creates NO `claudeAllowBtn` / "Add to allowlist" button (a question
has no allowlist rule). `claudeQuestionCleared` calls
`markShellAwaitingInput(pid, false)`.

### INV-5 — tracker awaiting overlay drives the red glyph

`markShellAwaitingInput(pid, true)` (no rule) sets
`shellState(pid).awaitingInput == true` with an empty `awaitingRule`,
which the glyph provider maps to `Glyph::AwaitingInput` (red).

### INV-6 — best-effort hook-driven clear belt

For an instant clear *when* Ants' Claude hooks are installed,
`connectTerminal` wires both `ClaudeIntegration::toolFinished` and
`ClaudeIntegration::sessionStopped` to
`TerminalWidget::clearClaudeQuestionPrompt()`, mirroring the permission
path's belt. For a mid-turn `AskUserQuestion` tool call `PostToolUse`
fires on answer and `Stop` at end-of-turn, so neither fires while the
question is on screen — the dot never clears prematurely. This is
best-effort: hook events reach Ants only via an installed hook POSTing
to the UDS server, so the throttled scanner (INV-8) is the load-bearing
clear.

Every terminal hears both signals, so each clears only when its shell
owns the hook's session: `shellForSessionId(lastHookSessionId())`
equals its `shellPid()`, or, for an untracked session, it is the
focused terminal. Otherwise the focused tab's next `PostToolUse` cleared
a background tab's question dot, which could not re-light it
(ANTS-6636).

### INV-7 — clear resets the sticky flag (no desync)

`clearClaudeQuestionPrompt()` no-ops unless `m_claudeQuestionActive`,
then resets `m_claudeQuestionActive` + `m_claudeQuestionMissedCount` and
emits `claudeQuestionCleared()`. Resetting the sticky flag is required:
the detect signal only fires on the `!m_claudeQuestionActive` rising
edge, so an external clear that dropped the dot without resetting the
flag would leave the *next* question's dot dark.

### INV-8 — detect timer is a throttle, not a trailing-edge debounce

The PTY-output path starts `m_claudeDetectTimer` only when it is not
already active (`if (!m_claudeDetectTimer.isActive())`), never a bare
`.start()`. A bare start restarts the single-shot timer on every batch,
so during Claude Code's continuous spinner output (frames < the 300 ms
interval) the timer never fires and `checkForClaudePermissionPrompt`
never runs — the footer-gone debounce can't accumulate. The throttle
fires every ~300 ms *during* output, so the question/permission dot
clears within ~3 scans of the footer leaving the screen with no hooks
required. This is the load-bearing clear; INV-6 is the hook fast-path.

### INV-9 — a background tab's question lights its own dot

The `claudeQuestionDetected` handler marks the emitting terminal's shell
whether or not that tab is focused. The scanner emits only when a question
first appears, so a dropped signal would leave the dot dark for the whole
question, even after the user switches to the tab.

### INV-10 — the hooks open and close a question for its own tab (ANTS-7917)

`ClaudeIntegration::questionPending(sessionId, pending)` (spec
`claude_status_bar_per_tab` I12) reaches every terminal. Only the one whose
shell owns `sessionId` (`shellForSessionId`) acts:
`markClaudeQuestionPending()` lights the question state as the scan does,
and `clearClaudeQuestionPrompt()` ends it. A question asked from a script
shows only the tool name REPL in the transcript, so the hooks are the sign
that does not depend on screen wording or tab focus.

A question a hook lit is not cleared by the footer-gone debounce until the
scan has seen its footer; until then only a hook or
`clearClaudeQuestionPrompt()` ends it. A footer the scan cannot read never
switches it off. The tab's Claude no longer running ends it too: a question
a hook lit gets no closing hook when Claude is killed. One cut short by an
interrupt that sends no hook stays lit until that session's next `Stop`.

### INV-11 — Claude Code's own status opens and closes a question (ANTS-7918)

Claude Code writes `"status"` (`busy`, `idle` or `waiting`) to
`~/.claude/sessions/<pid>.json`. The field is undocumented, so
`ClaudeIntegration::sessionWaiting(pid, dir)` gives true for `waiting`,
false for `busy` or `idle`, and nothing for any other case: no file, no
field, another value, or a `procStart` that is not the start time in
`/proc/<pid>/stat` (a reused PID). A file with no `procStart` is taken on
its PID. `ClaudeTabTracker` reads it for each
tracked shell on its poll and emits `claudeWaitingChanged(shellPid, waiting)`
only when the value changes; nothing changes nothing. The terminal whose
shell it is lights the question state on `true`, unless the tab already
awaits input (a permission prompt keeps its rule), and clears it on `false`.
This also ends a question cut short by an interrupt that sends no hook. The
file is read once per poll, so it can trail the hooks by one poll; the next
poll puts the tab right.

## Test plan

INV-1 and INV-10 are also exercised behaviourally on a shell-less
`TerminalWidget` fed through a `VtParser` (`scanClaudePromptForTest`), and
INV-10's routing by source-scrape. INV-1..4 and INV-6..9 lock the scanner
branch + GUI wiring + clear method + throttle by source-scrape (the scanner needs a PTY-backed
grid; the handler needs a live QStatusBar) — same approach as
`claude_prompt_lifecycle`. INV-5 is exercised behaviourally through the
real `ClaudeTabTracker` API.
