# mutation_probe — feature contract (ANTS-4398)

The mutate-and-watch-it-go-red loop as a verb. Several projects' `CLAUDE.md`
files mandate mutating an invariant before believing it is held, and nothing
served that loop: `focused_test` is ctest-only and does not mutate,
`invariant_check` reads specs and runs nothing. So every session hand-rolled
the same ~40 lines of bash — one reporting project three times in a single
session, this project six times in one evening.

## Invariants

| INV | Statement |
|---|---|
| INV-1 | The three INERT shapes are detected and reported as `inert`, never as a surviving mutant: `old` absent from the file, `new` equal to `old`, and an empty `old`. An inert mutation runs NO test. *Test:* `MutationProbe.Inv1InertShapes`, `…Inv1InertMutationRunsNoTest` |
| INV-2 | `parseCounts` reads pytest, ctest and gtest summaries, vitest and jest from their `Tests` line (ANTS-5475), and Catch2 v3's console summary, where a test case failing as expected counts as passed (ANTS-4950); unrecognised output leaves both counts at `-1`, which is distinct from `0`. *Test:* `MutationProbe.Inv2CountParsing`, `MutationProbe.Ants4950Catch2SummaryParses` |
| INV-3 | The verb is registered on the WORKER delegate, verifies `restored_clean` rather than assuming it, refuses a red baseline under `require_green_baseline`, and executes `test_command` as argv with no shell path. *Test:* `MutationProbe.Inv3GuaranteesWired` |
| INV-4 | (ANTS-4521) A mutation may carry `expect_occurrences`. When it does not match how many times `old` occurs, THAT mutation is refused with outcome `occurrence_mismatch`, both counts reported, no write and no test run; the rest of the batch still runs. Absent ⟹ unchecked, and it does NOT default to 1 — a mutation meant to hit every site is legitimate. *Test:* `MutationProbe.Ants4521OccurrenceMismatchRefusesBeforeAnyTestRuns`, `…MatchingExpectationRunsNormally`, `…AbsentExpectationIsUnchangedBehaviour` |
| INV-5 | (ANTS-4736) The batch stops before it outlives the transport budget: before each run, if the SLOWEST run observed so far would not fit in what remains of `transport_budget_sec`, the remaining mutations are reported `not_run` and nothing further is written. The estimate is measured, never predicted from `timeout_sec` — that is a worst-case cap almost never reached. The first run is always taken, so a batch of one is unchanged. *Test:* `MutationProbe.Ants4736DeadlineIsMeasuredNotPredicted`, `…DeadlineIsWiredIntoTheMutationLoop` |
| INV-6 | (ANTS-5096) Before each mutant is written, the original bytes, the mutant's SHA-256 and the writer's pid are journaled outside the project; a write the journal could not precede is refused as `write_failed`. Every call first restores any file whose writer has exited and which still holds its recorded mutant, reports each journal it settles in `recovered`, and leaves a file that changed since (`left_edited`) or a journal whose writer is alive untouched. A clean restore removes the journal. (ANTS-6975) Recovery also deletes a temp file a crash left mid-write: only a plain file directly in the journal folder, named as `write()` names it (`<sha256>.json.tmp`), untouched for a minute. *Test:* `MutationProbe.Ants5096JournalRestoresALeftoverMutant`, `…JournalLeavesAnEditedFile`, `…JournalSkipsALiveWriter`, `…ProbeRecoversBeforeReadingItsBaseline`, `MutationProbe.Ants6975RecoverDeletesOnlyItsOwnStaleTemp`, `…Ants5096NoJournalNoMutant` |
| INV-7 | (ANTS-4830) The client's transport timeout names no path, so the verb's description says it instead: the outcome is unknown, `path` is the only file at risk, the probe or the journal restores it, and the caller re-reads it rather than hand-repairing or committing it. *Test:* `MutationProbe.Ants4830DescriptionSaysATimeoutIsUnknown` |
| INV-8 | (ANTS-5512) An optional `build_command`, argv like `test_command`, runs on the unmutated source first, and after each mutant is written. A baseline that does not build refuses `baseline_build_failed` with no write. A mutant that does not build is `broken`, with `build_output_tail`, and its test does not run. Each mutant's build counts toward the deadline's estimate. After the batch the restored source is built again and `rebuilt_clean` reports it; a file the probe did not restore is not built. A value that is not a non-empty array refuses `bad_args`. *Test:* `MutationProbe.Ants5512BuildsEachMutantAndRebuildsTheBaseline`, `…MutantThatDoesNotBuildIsBroken`, `…BaselineThatDoesNotBuildRefusesTheBatch`, `…ShellStringBuildCommandIsRefused`, `…DeadlineCountsTheBuild`, `…UnrestoredFileIsNotRebuilt` |
| INV-9 | (ANTS-6497) Each build and test run's merged output is read while the child runs (`ProcessDrain::run`, `Keep::Tail`), so `QProcess` never holds more than one read; the last 512 KiB is kept, as before. *Test:* `MutationProbe.Ants6497OutputIsDrainedWhileTheChildRuns` |

## Why the deadline is measured rather than predicted

The client stops waiting for a reply after its tool timeout while this loop
keeps running. The default budget, `kDefaultTransportBudgetSec` in
`src/mutationprobe.h`, stays under Claude Code's 30-minute stdio idle
timeout (ANTS-5804). A batch that outlives it went on mutating the file
between the caller's later commands — the leaked mutant `restored_clean`
exists to report, reached by the one route where the caller cannot receive
that field.

Refusing up front on `(mutations + 1) * timeout_sec` was considered and is
unsound: `timeout_sec` is a worst-case cap, so its default over a short suite
refuses batches that would finish well inside the budget. Spending the budget
as it is consumed costs nothing when the batch fits, and stopping *before* the
crossing rather than after it is what makes the partial reply arrive — so the
caller reads the arithmetic off its own run instead of inferring it from a
timeout.

## Why `inert` is the field that matters

From outside, an inert mutation and a surviving mutant are indistinguishable
— both end with a green test run. The wrong reading is "my test is weak" when
the truth is "my patch never applied". One session hit three in a row: a
comment-only edit, a `[... for x in []]` no-op, and a half-applied two-part
`sed`. Each initially read as "the suite holds this", and each was false.

So an inert mutation skips the test run entirely rather than running one and
disclaiming it. A run there would pass against unmutated code, which is the
false conclusion the verb exists to prevent.

## Why a mismatch refuses rather than warns (ANTS-4521)

`inert` guards a mutation that changed **less** than the caller believes. The
same defect runs the other way and was unguarded: a LocalWebServerManager
session meant to clear `high_contrast` on ONE palette, the literal occurred
twice, both were cleared, and the result came back `occurrences:2
outcome:killed`.

Nothing wrong followed because it died — and the dangerous direction is subtler
than survival. With N sites mutated, the mutant can be killed by a test
covering a site the caller never meant to touch while the site they DID mean to
probe stays uncovered. The verdict reads `killed`, the label — which is what
gets quoted in a commit message as evidence — describes a narrower mutation
than the one that ran, and the uncovered site is invisible. A false GREEN in a
verb whose whole purpose is refusing false greens.

`occurrences` was already reported, so the information existed; it arrived as
one integer among ten rather than as a check against intent. The refusal lands
before the write and before the run, and therefore before a verdict exists to
be misread — which is why it beats the weaker alternative of warning whenever
`occurrences > 1`.

## `test_command` is argv, and the verb runs a command

`test_command` and `build_command` are argv arrays, run with no shell, so no
argument needs quoting. That does not limit what runs: argv[0] may be any
program, `sh -c` included. This verb executes whatever command the client
sends; a client that can call it can already run commands through Bash.

## What the loop buys

The reporting session found **7 tests that were green and measured nothing**
across 58 mutants: a launcher that ignored SIGTERM, two fixtures already in
sorted order for a sort-order test, a session-global object count, a one-row
fixture against a per-row closure bug, and no fixture reaching two whole enum
states. Reading found none of them.

## Cold-eyes loop log

| Loop | Date | Lanes | Q1 | Q2 | Q3 | Q4 | Outcome |
|------|------|-------|----|----|----|----|---------|
| impl | 2026-08-14 | — | — | — | — | — | Written alongside the implementation; no reviewer dispatched. |

## ANTS-4996 — a green ctest summary parses

ctest prints `100% tests passed out of N` when nothing failed, without the
`, M tests failed` clause. That shape parses as N passed and 0 failed, through
the one matcher `TestResCache::parseCtestSummary`, as the failing shape still
does. *Test:* `MutationProbe.Ants4996GreenCtestSummaryParses`.

## ANTS-4852 — a baseline that collected nothing

`judgeBaseline` returns `DidNotRun` for a run that did not time out, exited 4
or 5 (pytest's usage-error and no-tests-collected codes) and parsed no counts.
`require_green_baseline` then refuses `baseline_did_not_run`, naming the exit
code and echoing `test_command`, instead of `baseline_not_green`. An exit of 4
or 5 with parsed counts, any other non-zero exit, and a timeout keep their
existing verdicts. *Test:* `MutationProbe.Ants4852CollectionFailureIsDidNotRun`.

## ANTS-5360 — a mutant that measured nothing is `broken`

`judgeMutant` decides an applied mutant whose run finished in time. Exit 0 is
`survived`. A non-zero exit that counts at least one failed test is `killed`.
Any other non-zero exit is `broken`: no test is known to have caught the
mutant. That covers unreadable counts (`-1`), as when the mutant breaks the
file's syntax and pytest fails at collection, and counts with no failure, as
pytest's `5 passed, 1 error` (ANTS-6655).
A `broken` result carries `exit_code` and a `summary` saying it is not a kill.
*Test:* `MutationProbe.Ants5360UnreadableNonZeroExitIsBroken`,
`MutationProbe.Ants5360CollectionErrorReportsBrokenEndToEnd`,
`MutationProbe.Ants6655NoFailedTestIsBroken`.

## ANTS-6655 — `occurrences` counts what is replaced

`occurrences` counts non-overlapping matches, the ones the replacement
rewrites: `aa` in `aaa` is one site. *Test:*
`MutationProbe.Ants6655OccurrencesAreNonOverlapping`.

## ANTS-4974 — a killed mutant says what killed it

A `killed` result carries `failed_tests`, `killed_by` and `killed_by_counts`
(`assertion`, `error`, `unknown`). `readKill` takes the names from
`TestRunners::parse`, or from a bare gtest binary's `[ RUN ]` to
`[  FAILED  ] X (N ms)` blocks. `classifyFailure` sorts each failure's block:

- **error**: ctest's `***Exception:`, `Subprocess aborted`, `***Timeout`
  or `***Not Run` status (a missing test program; `(Disabled)` is no failure); gtest's `C++ exception` lines; a pytest `ERROR` line; a pytest
  message naming any exception but `AssertionError`, or `Failed: Timeout`.
- **assertion**: gtest's `file:N: Failure`; a pytest message starting
  `assert`, `AssertionError` or `Failed:`.
- **unknown**: anything else, such as a bare ctest `(Failed)`.

An error outranks an assertion in the same block. `killed_by` is the kind
every failure shares, `unknown` when none was named, and `mixed` otherwise.
An `error` or `mixed` result's `summary` says a crash is not evidence about
the suite. *Test:* `MutationProbe.Ants4974KilledByNamesTheCause`,
`…PythonMessageShapes`, `…KilledResultCarriesTheCauseEndToEnd`,
`…Ants7043CtestNotRunIsAnError`.

## ANTS-4975 — a mutation may name its own file

A mutation may carry `path`; without one it edits the top-level `path`. Every
path is validated before anything is written: a value that is not a non-empty
string refuses `bad_args`, a missing file `not_found`, and an escaping path
the shared path refusal. Each distinct file keeps its own baseline, journal
and restore, and each result echoes its `path`. A batch over more than one
file also returns `paths`. A concurrent edit to any file stops the batch, and
the restore hint names every file not put back. *Test:*
`MutationProbe.Ants4975OneBatchProbesTwoFiles`,
`…BadMutationPathRefusesTheBatch`.

## ANTS-6359 — exit code as the baseline's evidence, by opt-in

A suite whose only signal is its exit code, such as a bash script or a bare
binary, prints no summary `parseCounts` reads. Under `require_green_baseline`
its exit-0 run is `Unreadable`, refused as `baseline_unreadable`.

`allow_exit_code_baseline:true` lets that one verdict pass. The reply then
carries `baseline_gate:"exit_code_only"` and `baseline_exit_code`. The default
stays a refusal, because an exit code is weaker evidence than counts
(ANTS-4401). A red exit and an empty run (`0`/`0`) are still refused. A
non-boolean value, or the flag without `require_green_baseline`, refuses
`bad_args`. *Test:* `MutationProbe.Ants6359ExitCodeBaselineIsOptIn`,
`…ExitCodeOptInRescuesOnlyUnreadable`, `…MalformedOrOrphanedFlagRefuses`.

## ANTS-7402 — one reader per runner

`parseCounts` reads pytest, jest and vitest output through
`TestRunners::sniff` and `TestRunners::parse`, so it counts a summary as the
test-result verbs do. It leaves out pytest errors (`ParsedTests::errored`),
which ANTS-6655 scores `broken`. A run naming no test stays `-1`, so
ANTS-4852's did-not-run case holds. *Test:*
`MutationProbe.Ants7402CountsMatchTestRunners`.

## ANTS-4768 — skipped tests, and the suite's environment

`parseCounts` reads skipped tests into `Counts::skipped`: pytest's `N skipped`,
gtest's `[  SKIPPED ] N test`, the jest or vitest `Tests` line, and Catch2's
`skipped` column. A pytest run that only skipped is read from a line shaped
like its summary (`1 skipped in 0.01s`); `skipped` in other prose is not a
count. Skips are neither passed nor failed, so a run that only skipped is
`Empty`. `require_green_baseline` refuses it as `baseline_empty`, with
`baseline_skipped`, even under `allow_exit_code_baseline`.

`env` is an object of string values merged over the inherited environment
for every command the call runs, build included. A non-object, a non-string
value, or an empty key or one holding `=` refuses `bad_args`. *Test:*
`MutationProbe.Ants4768SkipsAreReadFromEachRunner`,
`…SkippedOnlyBaselineRefusesEvenWithExitCodeOptIn`,
`…EnvReachesTheTestCommand`, `…MalformedEnvRefuses`.

## ANTS-6820 — an empty baseline has its own code

Under `require_green_baseline`, an `Empty` baseline (exit 0, parsed as `0`
passed and `0` failed) refuses `baseline_empty`, and its message points at the
filter in `test_command`. An `Unreadable` one (counts `-1`) keeps
`baseline_unreadable`. *Test:* `MutationProbe.Ants6820EmptyBaselineHasItsOwnCode`.

## ANTS-6642 — a target that is not a regular file

A target that is not a regular file, such as a FIFO, refuses `bad_path`
before it is opened, as `read_log` does (ANTS-5110). *Test:*
`MutationProbe.Ants6642FifoTargetRefusesWithoutOpening`.

## ANTS-8095 — the restore holds under interruption and overlap

- A probe claims each target with a lock file until it ends; a second probe of
  that file refuses `file_busy`. A journal left after recovery refuses
  `file_busy`, or `write_failed` when its restore failed; nothing is written.
  Recovery settles this process's own unclaimed journal.
- A file changed since its baseline was read is not written over
  (`concurrent_edit`). After a failed restore no further mutant of that file is
  written.
- A `.py` target's cached bytecode in `__pycache__` is deleted after each write
  and restore.
- A timed-out command's whole process group is killed before the restore.
- Cargo's result lines are summed. Exit 0 with `0` passed and `0` failed is
  `broken`, not `survived`.
- A target that is not valid UTF-8 refuses `not_utf8`; a leading BOM is kept.

## ANTS-8097 — bad input, crashes and the final build

- A mutation whose `new` is missing or not text refuses `bad_args` before
  anything is written; `""` deletes the match.
- A target over `kReadToolMaxBytesCeiling` refuses `too_large`.
- A command ended by a signal reports `crashed:true` and the exit code
  `128 + signal`.
- A target that is there but cannot be read back is not written over, and its
  journal is kept. A deleted target is written again.
- The deadline keeps the slowest mutant build's time for the build after the
  batch; a stopped batch reports it as `final_build_ms_kept`.

*Test:* the `MutationProbe.Ants8097*` cases.
