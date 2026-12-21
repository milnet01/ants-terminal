# CI's sanitizer job stays inside its budget, and says so in red when it does not

**Why this exists.** Measured 2026-08-19 (ANTS-4533): `ci.yml`'s `build-asan`
job was cancelled at its 30-minute cap on 36 of the last 40 runs, going back
at least two days. It went unnoticed because **a job killed by
`timeout-minutes` concludes `cancelled`, not `failure`** — the run does not
read as red, and no notification fires. The pre-push hook's ASan leg is
cost-gated (ANTS-4118) and skips on a cold tree, so local and remote could
both decline the sanitizer suite on the same push with nothing saying the
coverage was zero. That is what happened to the ANTS-4505/4506 push.

Three measurements decided the remedy. Step timings from the last four runs
where `build-asan` completed, against the run that did not:

| run | Build | sanitized ctest |
|---|---|---|
| 32224813130 (success) | 11m38s | 16m17s |
| 32245859518 (success) | 11m29s | 15m22s |
| 32280374403 (cancelled) | 16m42s | >13m16s, killed |
| 32294768761 (after the fix) | 16m40s | 11m44s at `-j2` |

1. **The suite has not outgrown 30 minutes — it sits exactly on it.** A
   completing run spent 27–28 minutes against a 30-minute cap, so cache
   warmth alone decided the outcome. Raising the cap on its own would buy
   one release cycle and hide the next breach just as well.
2. **A cancelled job never saves its ccache.** `actions/cache`'s implicit
   post-step is skipped when the job is cancelled — `Post Restore ccache
   (asan)` reads `skipped` on every timed-out run. So the cache stays frozen
   at the last *completing* run while `main` moves on, every later build
   starts colder, and the timeout becomes more likely. That is a
   self-reinforcing spiral, and it is why the cancelled run's Build took
   16m42s against 11m29s six hours earlier.
3. **The sanitized suite is serial.** `Total Test time (real) = 922.23 sec`
   for 3650 tests on a 4-vCPU runner, dominated by per-process startup under
   ASan rather than by any one test (the two slowest total 195s). The
   pre-push hook has run this suite at `-j2` with a per-test `--timeout 300`
   since ANTS-3761; `ci.yml` never picked either up.

   **What the first green run then measured: 922s -> 704s at `-j2`.** That is
   1.31x, not the 2x a halving predicts — so this suite does NOT parallelise
   cleanly, and raising `-j` further is unproven rather than obviously
   better. The first ctest budget was set from the 2x projection, and
   finished with 16 seconds to spare. Budgets are now set from the measured
   cost, at ~1.4x.

## The invariants

**INV-1 — the sanitized `ctest` runs in parallel and caps each test.** The
`build-asan` job's `ctest` invocation carries `-j` and `--timeout`. Parallelism
is the largest single lever measured so far (1.31x), though not the decisive
one the serial figure suggested; the per-test cap converts "one hung test eats
the whole budget" into one failed test.

**INV-2 — a step that overruns exits non-zero.** The `build-asan` job's Build
and ctest commands are wrapped in `timeout`, so an overrun exits 124 and the
step FAILS. This is the invariant the whole item turns on: a red run is seen,
a cancelled one is not.

**INV-3 — the ASan ccache is saved even when the job does not complete.** A
`ci-cache` call with `mode: save`, guarded by `if: always()`, runs after the build, so a
later overrun cannot rob the next run of its cache and deepen the spiral.

**INV-4 — the per-step budgets sum below the job cap.** If they did not, the
job-level `timeout-minutes` would fire first and the run would read
`cancelled` again, silently undoing INV-2. This is the invariant that keeps
INV-2 true after someone raises a number.

**INV-5 — the sanitized `ctest` skips the `perf` label (ANTS-5014).** The
`build-asan` job's `ctest` invocation excludes `perf`, as the pre-push hook's
sanitized leg already does. A benchmark under a sanitizer measures the
sanitizer. Measured 2026-09-11: the perf-labelled tests cost 285 s of a
1121 s serial sanitized run. Two of them are correctness tests labelled
`perf` for their multi-megabyte fixtures; they still run in CI's Release job
and under `ctest --preset=perf`.

**INV-6 — every sanitized suite run detects leaks (ANTS-3847).** The
`build-asan` job's `ctest` step runs with `detect_leaks=1` and loads
`tests/lsan-suppressions.txt` through `LSAN_OPTIONS`, as the `debug` preset
does. `tools/ci-parity.sh --asan` and the pre-push hook both run that step
itself through `tools/ci_workflow.py` (ANTS-5322), so ci.yml is the only
carrier. With leaks
off everywhere, four leaking tests went unseen for weeks.
Measured 2026-09-11: the whole sanitized suite passed with leaks on. The
`--version`/`--help` smoke steps keep `detect_leaks=0` and are out of scope.

**INV-7 to INV-10 — the Release job, `build-test` (ANTS-5188).** Measured
2026-09-14 from runs 34850334204 and 34852607287: `build-test` was cancelled at
its 25-minute cap during cppcheck on three consecutive pushes, after its build
and tests had passed, and `Post Restore ccache (release)` read `skipped` — the
same spiral as `build-asan`. Build took 17m12s and 17m54s, against 5m37s on the
last completing run (34840052353); tests 3m42s; cppcheck 3m17s.

**INV-7 — `build-test`'s Build and `ctest` are wrapped in `timeout`.**

**INV-8 — `build-test`'s ccache is saved by a `ci-cache` call with
`mode: save`, guarded by `if: always()`.**

**INV-9 — `build-test`'s step budgets sum below its job cap.**

**INV-10 — cppcheck runs in its own `cppcheck` job, not in `build-test`.** That
job runs it multi-threaded (`-j`) with a `--cppcheck-build-dir` saved by
a `ci-cache` call with `mode: save`, wrapped in `timeout`, and its step budgets sum below its
cap.

## What this check does NOT cover, stated so it is not mistaken for coverage

- **It does not verify the budgets are big enough.** INV-4 checks ordering,
  not sufficiency. A build that legitimately grows past its `timeout` will go
  red — which is the designed outcome, and the signal to re-measure and raise
  both numbers together.
- **It does not verify `-j2` is the right width, or that it is safe.** The
  number is inherited from the pre-push hook and from the `workstation`
  preset's caution, not derived here. The measured 1.31x says the suite has
  contention `-j` alone will not remove; finding it is separate work, and
  guessing a bigger `-j` is not a substitute for measuring one.
- **It does not parse YAML.** It slices each job by its heading and scrapes
  that slice. A restructuring that renames a job defeats it — which surfaces
  as this test failing, not as a silent pass.
- **It asserts nothing about `qt62-baseline`.** It completes inside its cap
  today and is not in scope.

## Build

Compiled into the **`test_claude`** bundle, which already carries the
`SRC_CI_WORKFLOW_PATH` compile definition for `ci_workflow_deps`. Label
`features;fast`.

**INV-11 — the sanitized job runs nightly, not on every push (ANTS-5343).**
`build-asan` carries the job condition `if: github.event_name != 'push'`, and
ci.yml has a `schedule:` trigger. `build-test` carries no job condition, so it
runs on every push. Decided by the user 2026-09-25: a push waited about half an
hour on this job. The pre-push hook still runs it locally when `build-asan/` is
warm, and an ASan-only failure can surface up to a day late.

**INV-12 — the Qt 6.2 floor build goes red on an overrun (ANTS-7296).**
`qt62-baseline`'s `cmake --build build-qt62` is wrapped in `timeout`, and the
job's step guards sum below its `timeout-minutes`.
*Test:* `CiAsanBudget.Ants7296Qt62BuildOverrunFailsRatherThanCancels`.
