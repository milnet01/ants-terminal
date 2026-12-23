# Feature: background tasks dialog reads what it checked, and reads output only when it changed

## Invariants

**INV-1 — the output tail opens the validated path.** `tailPathSafe` in
`src/claudebgtasksdialog.cpp` returns the canonical path it checked, and
`tailFile` opens that path rather than the one it was given.

**INV-2 — finished output is read once.** `ClaudeBgTasksDialog::rebuild`
keeps a finished task's output in `m_outputTails` and, once it has checked
the file after the task finished, does not call `tailFile` for it again; `rewatch` watches only running tasks' output files.

**INV-3 — one copy of each output.** `rebuild` drops `m_outputTails`
entries for tasks the tracker no longer lists. The skip-identical check
keeps a hash of the page (`m_lastHtmlHash`), not the page HTML.
Checked by `KeepsOneCopyOfOutput`.

**INV-4 — running output is read only when it changed.** `rebuild` compares
the output file's size and modification time with those of its last read, and
calls `tailFile` only when one differs. A finished task that runs again is
checked again. Checked by `RereadsOnlyChangedOutput`.

**INV-5 — an agent's output is readable.** An agent's output file is a link
to its transcript. `tailPathSafe` also accepts a canonical path to a regular
`.jsonl` file of this session's agents (INV-6),
and the dialog shows the agent's text and tool names from it. Checked by
`AgentOutputLinkShowsItsTranscript`.

**INV-6 — only this session's agents.** The transcript must sit under
`subagents` in the folder named for the tracker's transcript, so a record
cannot show another session's agent. Checked by
`AnotherSessionsAgentIsNotShown`.

**INV-7 — a long record hides nothing.** A window holding no text is widened,
up to 8 MiB, and a cut is always noted. Checked by
`LongNewestRecordStillShowsText`.

**INV-8 — a monitor promises no output.** A monitor has no output file, so
the dialog says it keeps no output here. A running task that can still write
some shows "(no output yet)". Checked by `MonitorPromisesNoOutput`.

## Rationale

The ANTS-5092 performance pass found both. The check canonicalised the path
but the open used the original, so a symlink swapped in between pointed the
read elsewhere. Each rebuild re-read every task's output, finished ones
included.

## Test surface

`test_claude_bg_tasks_dialog_reads.cpp` reads `src/claudebgtasksdialog.cpp`
(located from the test's own path) and checks the three function bodies
and the dialog header. INV-5 to INV-8 run the dialog against a scratch projects folder
and, for an agent, a link under `/tmp/claude-$UID/`.

## Regression history

- **ANTS-5092:** the two defects above. Locked by this spec.
- **ANTS-5203:** the cache kept output of tasks long gone, and the page HTML
  was held whole beside the viewer's own document. Locked by INV-3.
- **ANTS-7345:** each refresh re-read, stripped and escaped every running
  task's output, changed or not. Locked by INV-4.
