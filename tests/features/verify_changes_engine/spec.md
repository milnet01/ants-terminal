# ANTS-1289 — VerifyEngine conformance

Engine-only feature test. Drives `VerifyEngine::loadGateConfig` and
`VerifyEngine::runVerify` against synthetic projects under
`QTemporaryDir`. No QProcess to ants-terminal itself — the gates run
real `/bin/sh -c` commands against synthetic config so the tests
exercise the path that production code walks.

Pairs with docs/specs/ANTS-1289-verify-changes-mcp-tool.md.

## Invariants covered

- **INV-1 (config precedence)** — `.ants/verify.json` wins over
  auto-detect when both are present.
- **INV-2 (timeout)** — gate exceeding `timeoutSec / N` is killed
  and reported `passed:false, exitCode:-1, skippedReason:"timeout
  after Ns"`. Checked with INV-11, on a millisecond budget
  (`VerifyOptions::perGateTimeoutMsForTest`).
- **INV-3 (log capping)** — `logTail` honours `maxLogLines` AND the
  16 KiB byte cap; `logTotalLines` reports the unfiltered count.
- **INV-4 (path-traversal)** — `.ants/verify.json` symlinked outside
  the project root is rejected; engine falls through to auto-detect.
- **INV-5 (ctest parsing)** — captured ctest summary line sets
  `passedCount`/`totalCount`; failing-test names populate
  `failingTests`. Every line the gate prints is parsed as it arrives, not
  only the kept `logTail` (ANTS-6655,
  `VerifyEngine.Ants6655CtestParsedBeyondLogTail`).
- **INV-6 (sequential + skip)** — tests gate auto-skips iff prior
  build ran AND failed; tests gate runs when build passes.
- **INV-7 (additionalProperties schema)** — covered by the MCP-layer
  test bundle (`mcp_verify_changes_tool`), not here.
- **INV-8 (RAM)** — implicit via INV-3 byte cap; no separate test.
- **INV-9 (PATH inheritance)** — documented, not asserted (v1
  carries the same env-inheritance model as the rest of the MCP
  surface).
- **INV-10 (orphaned-source lint, ANTS-3373)** —
  `findUnreferencedSources(root, addedSourcePaths)` returns those
  added source paths whose basename appears in NO CMakeLists.txt /
  *.cmake under `root`. A basename referenced in a nested `*.cmake`
  counts as referenced; one referenced only inside a pruned
  build/vendor dir (`isNoiseDir`) does NOT — so a generated build-tree
  CMakeLists can't mask a real orphan. Empty input short-circuits to
  empty (no tree walk). Input order/duplicates preserved. The MCP
  layer (`cmdVerifyChangesImpl`) parses the added `.cpp/.cc/.cxx/.c++/.c`
  files from the working-tree `git status --porcelain` snapshot and
  surfaces the result as an advisory `orphaned_sources[]` array — it
  does NOT flip `all_passed` (the build passed; the file just isn't in
  it), and is emitted only when non-empty so the default envelope stays
  byte-identical.
- **INV-11 (timeout reaps the whole tree, ANTS-5063)** — a gate whose
  command backgrounds a long-lived child and then `wait`s on it is a
  process the gate shell started but is not itself: on timeout, that
  child does not survive. Runs each gate in its own process group and
  signals the group, not just the `/bin/sh` leader QProcess knows
  about — the same class of gap as the orphaned audit tools
  (INV-10's neighbour in a different engine), here in `runOneGate`.
- **INV-12 (SIGTERM before SIGKILL, ANTS-5063)** — the timeout kill
  gives a tool its chance to shut down cleanly before it is forced:
  a descendant of the gate shell that traps TERM and writes a marker
  before exiting sees that TERM, even though it is two levels below
  the pid QProcess reports. A grace window separates the SIGTERM from
  the eventual SIGKILL.
- **INV-13 (guard: real exit code survives, ANTS-5063)** — a gate that
  finishes inside its budget is unaffected by how the timeout path is
  implemented: its real exit code and passed/failed state are reported
  exactly as before.
- **INV-14 (nothing ran, nothing passed, ANTS-5498)** — `runVerify`
  reports `ranCount` (gates with `ran:true`) and `allPassed` only when
  `ranCount > 0` and every ran gate passed. A root with no config and no
  build system returns `allPassed == false, ranCount == 0`; one passing
  configured gate returns `allPassed == true, ranCount == 1`. The number
  matches ANTS-1289 INV-14; the envelope leg is in
  `verify_changes_build_cache` (`NoneConfigNotCached`).

- **INV-15 (no tests, no pass, ANTS-5981)** — a `format:"ctest"` gate that
  the user configured, exiting 0 having printed `No tests were found`,
  reports `passed:false`,
  `skipped_reason:"no tests were found"`.

- **INV-16 (a filtered gate says so, ANTS-5982)** — a configured gate the
  `gates` filter leaves out reports
  `skipped_reason:"excluded by gates filter"`; an unconfigured one keeps
  `"no command configured"`.

- **INV-17 (a guessed gate with no tests, ANTS-5981)** — the same output
  from an auto-detected gate reports `ran:false` with that
  `skipped_reason`, so it neither fails the run nor counts as a pass.

- **INV-18 (ctest seen without a format, ANTS-5981)** — a configured command
  that runs `ctest` and names no `format` is read as `"ctest"`, and INV-15
  holds when another `ctest` in the same command printed a summary.

## Out of scope

- **Inverse check** (a CMake source-list entry pointing at a
  now-missing path) — the roadmap's "Optionally" half. Deferred: it
  needs real CMake source-list parsing (extracting quoted paths from
  `add_executable` / `target_sources`), a larger surface than the
  basename grep. Filed as a follow-up if it recurs.

- ctest-via-actual-ctest invocation (covered by the project's
  existing `ctest --preset=default` harness).
- pytest / cargo / npm parsing (v1 leaves those at `format:"plain"`).
- Concurrent-call safety: the engine is stateless; per-call only.

## ANTS-4996 — a green ctest summary parses

ctest prints `100% tests passed out of N` when nothing failed, without the
`, M tests failed` clause. That shape parses as N passed and 0 failed, through
the one matcher `TestResCache::parseCtestSummary`, as the failing shape still
does. *Test:* `VerifyEngine.Ants4996GreenCtestSummaryWithoutFailedClause`.
