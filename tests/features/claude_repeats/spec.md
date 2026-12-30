# ANTS-5164 — a warning when Claude goes round in circles

Claude sometimes makes the same call over and over and gets the same answer. It
costs time and tokens. The add-on (`packaging/claude-mod/hooks/repeats.js`)
notices, and says so to Claude and to the user.

**INV-1 — what counts.** Three calls of one tool with the same input and the
same answer. Claude then reads a line after the answer, and Ants is told the
tool's name. Three more are needed before it is said again. The answer itself is unchanged.
Claude's own description of a command is not compared. Its time limit is, and so
are the pictures in an answer. In an error, what differs at every run does not
count: a time taken, a time of day, a memory address.

**INV-2 — how near.** A call that fails or is refused counts over the last
fifty calls: the edits between changed nothing. One that works counts over the
last ten, and only until another call that may have changed something works:
tests that pass after each edit are no circle. Claude Code says which calls only
read.

**INV-3 — what does not count.** What Claude did before the user last spoke, or
before a check they set up came due; a tool that waits (`WAITS` in
`repeats.js`); and another agent's calls, since each subagent has its own count.
In Code Mode, where Claude calls its tools from scripts, a script that asks
again and again counts once.

**INV-4 — the switch.** `claude.warn_repeats` (default on; Settings → General,
"Warn when Claude goes round in circles"). Running sessions follow it.

**INV-5 — it costs no answer.** Where the add-on cannot compare a call or cannot
tell Ants, Claude reads the answer as it came.

**INV-6 — the notice.** On the status bar for the tab in view, by a desktop
notice for another. It names the tool, never what was asked or answered. Each
report is told once, and one older than two minutes is not told. A warning of a
full chat at the same moment is shown beside it.

**Known limits:** a circle whose answers differ each time is not noticed. Nor is
one of failing tests whose command hides the failure, such as a pipe into
`tail`, once Claude edits between the runs.

**Reaches a running terminal:** the add-on's files reach open sessions when a
new Ants writes them, and Claude is told from then on. The user's notice runs in
the terminal's process and needs that new build. The setting stops both.

## Method

`test_repeats.mjs` (INV-1 to INV-5), `test_claude_repeats.cpp` (INV-4's
setting, INV-6's report) and `../claude_context_report` (INV-6 in a window).
