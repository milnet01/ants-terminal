# Parallel tool runs — orchestration notes

Loaded by `check-code` step 5 when running multiple tools concurrently via
background Bash. Captures the non-obvious gotchas around output capture,
session IDs, completion waits, and runaway-scan detection.

**The whole-file housekeeping label is NARROWED, because it was false for
several rules here.** The wall-clock half of § Runaway scans — the kill itself —
is housekeeping and has a row.

**These are PURPOSE rules and are outside the label**, each saying so at its own
location with what breaks without it: output capture, the completion wait, the
runaway-scan reporting obligation, and **session id minting**. That last one was
inside the label until 2026-09-08, licensed by a matching row in `SKILL.md`.
Each `Bash` call is its own shell, so without one hardcoded id `$$` differs per
call: the file a tool writes is not the file the orchestrator reads, and what
the tool decided reaches nobody — which is this file's own definition of a
purpose failure.

**The whole file stays in scope for Q3 and Q4** — a housekeeping rule can still
fire where it should not, and two below did.

## Output capture — `>` redirection is unreliable

**This is a PURPOSE rule, not housekeeping.** An uncaptured tool's findings
reach nobody, so what the tool decided is found by no one.

`> file 2>&1` redirection does **not** reliably capture output from
background Bash tasks. Files often end up 0 bytes. Use one of:

- Pipe through `tee`: `semgrep ... 2>&1 | tee /tmp/audit-semgrep-<sessionid>.txt`.
- The tool's own output flag (preferred): semgrep `--output`, gitleaks
  `--report-path`, ruff `--output-file`.

Verify file size > 0 after each tool completes; if 0 bytes, re-run
synchronously. **Bounded by stop condition 3, which owns this rule and is not
restated here**: it fires once per tool, the tool's known empty-result form is
checked first because a legitimately clean tool is not a crash, and a second
0-byte result is a crash on that tool's line rather than a third run.

**A per-file tool run in parallel (`xargs -P`, `run-clang-tidy -j`) writes
each file's output to its own file**, concatenated after. Sharing one stdout
interleaves lines mid-finding; Ants Terminal's `clazy` output needed
deduplication (2026-12-03).

## Session IDs — don't use shell `$$`

Each `Bash` tool call runs in its own shell, so `$$` resolves to a
different PID per call. Generate **one** session ID in the orchestrator
(literal string, e.g. `SID=20260420-audit`) and interpolate it as a
hardcoded value into every Bash command.

## Waiting for completion

**This is a PURPOSE rule, not housekeeping.** Reading a background tool's
output file before it finishes yields a non-empty, incomplete report. No
0-byte stop condition catches that, so findings the tool decided never reach
the report.

Don't use `pgrep -f "a\|b\|c"` escaped-pipe wait loops — they race and
exit early. Pick one:

- Submit each tool as a separate `run_in_background: true` Bash and rely
  on the per-task completion notification.
- Poll each tool's output file until a known sentinel line appears.
  **Unavailable for most of step 2's tools, and nothing decides which** — a
  tool that writes JSON in one flush at exit emits no sentinel to poll for.
  Recorded rather than dropped: where you cannot name the sentinel, this option
  is not open and the choice falls to the other two.
- Run serially via `wait` after each `&`.

## Runaway scans

If a background tool's CPU sits at >500% for more than 60 seconds, it's
almost certainly scanning the wrong tree — kill it, narrow scope, restart.
**What to narrow to is a JUDGEMENT and stays one** — nothing checks it. The
`timed out` line below names the narrowed scope, which is what discloses it.

**Forbidden from firing on a tool whose own invocation or the project config
sets its parallelism**, on a scope that was resolved rather than guessed. A
four-way `cppcheck` over a large tree sits above that figure for far longer than
a minute while scanning exactly what step 3 resolved. The kill destroys what the
tool had decided, so an unscoped trigger converts a slow correct run into a
`timed out` line.

**The reporting obligation below is a PURPOSE rule, not housekeeping.** The
kill is the wall-clock half and has a row. This half is what keeps a destroyed
run from reading as a clean tool.

**The killed tool still owes a line, and the narrowing is still a narrowing.**
Report it as `timed out`, which is on the closed list, with the narrowed scope
named on that line. Then declare the narrowing in the report's first line under
§ Not a coverage claim, alongside `--quick` and an explicit tool list. Killing
a tool destroys what it had decided; saying so is what keeps that from reading
as a clean tool.
