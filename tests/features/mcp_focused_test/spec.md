# mcp_focused_test — feature-conformance contract

**Theme:** `focused_test` MCP — `FocusedTest` resolution lib (behavioural)
+ `cmdFocusedTest` wiring (source-grep). Full spec:
`docs/specs/ANTS-1302-focused-test-mcp-run-only.md`.

The pure `FocusedTest` lib is exercised GUI-free against
`QTemporaryDir` fixtures (these tests fail on broken resolution
logic). `cmdFocusedTest` itself shells out to `ctest` against a live
build + `MainWindow`, so its wiring is locked by source-grep (same
constraint as `verify_changes` / the other run-a-subprocess tools).

## Invariants (lib — behavioural)

- **INV-1**: `resolve([], map)` → `Selection::Full`. (ANTS-1302 INV-3.)
- **INV-2**: map mode — a mapped file yields `Selection::Map` with the
  de-duplicated pattern union. (INV-5.)
- **INV-3**: map mode — an unmapped, non-ignored, non-defaulted file
  forces `Selection::Full` (conservative core). (INV-4.)
- **INV-4**: map mode — an `ignore`-matched file is skipped and does
  not force full; mixed with a mapped file → `Selection::Map`. (§3.2/§3.3.)
- **INV-5**: map mode — every changed file ignored → `Selection::Full`.
  (INV-6.)
- **INV-6**: map mode — an unmapped file with non-empty `default`
  patterns → `Selection::Map` using the default. (§3.3.)
- **INV-7**: `loadCoverageMap` returns `valid=false` with
  `error ∈ {absent, bad_json, bad_schema}` for missing / malformed /
  wrong-`schema_version` files; `valid=true` for a good v1 map. (INV-2.)
- **INV-8**: `map.valid==false` selects heuristic mode; a source file
  yields a pattern, a non-source file does not; no patterns →
  `Selection::Full`. (INV-7.)
- **INV-9**: `buildCtestRegex(["a","b"])` == `"(a|b)"`;
  `buildCtestRegex([])` == `""`. (INV-8.)

## Invariants (MCP wiring — source-grep)

- **INV-10**: `cmdFocusedTest` declared in `remotecontrol.h`, defined in
  `remotecontrol.cpp` with an `ANTS-1302` anchor; `m_focusedTestInFlight`
  member exists. (INV-9/10.)
- **INV-11**: registered in `mainwindow.cpp` via `registerToolProvider`
  with `CallerCwdContract::Required`. (INV-18.)
- **INV-12**: `callerCwdContractFor` → `Required`; `rateLimitClassFor`
  → `Expensive`; `kindForName` → `"test"`; `kCosts` carries
  `{focused_test,{800,4000}}`; tools/list schema entry +
  `selection_hint`. (INV-19/20/21.)
- **INV-13**: the shipped `tests/coverage-map.json` is valid
  `schema_version:1` and `loadCoverageMap` accepts it. (drift guard.)
- **INV-14** (ANTS-3449): `cmdFocusedTest`'s ctest invocation runs in
  parallel (`-j`, capped at 4 and the host core count via
  `QThread::idealThreadCount`) so a broad change whose selection downgrades
  to the full suite finishes within the MCP transport read-timeout instead
  of surfacing as a spurious `-32000`; source-scraped in `remotecontrol.cpp`
  (`ANTS-3449` anchor + `idealThreadCount`).

## ANTS-5503 — runners beyond ctest

From `docs/specs/ANTS-5503-multi-runner-tests.md`:

- **INV-9**: `TestRunners::buildCommand` returns § 2.4's command for each
  runner, narrowed and full.
- **INV-10**: a changed entry reaches the argument list only as a `./`
  path under the root; one outside it goes to `ignored_files`.
- **INV-11**: a narrowed run reporting no test re-runs full, for jest too
  (a stub `npx` on PATH).
- **INV-12**: `no_runner`, `runner_missing` and `runner_failed` fire as
  named; ctest keeps `no_build_dir`.
- **INV-13**: on a ctest project (a stub `ctest` on PATH) the envelope is
  ANTS-1302's fields plus `runner`, `runner_evidence`, `selector` and
  `nothing_ran`.
- **INV-14** (ANTS-6795): the runner's output is read as it arrives and
  its last 2 MiB kept, so 64 MiB of output raises peak memory by under
  32 MiB and the summary at its end is still parsed.

INV-11 to INV-14 call `cmdFocusedTest` itself, with a stub runner first on
PATH.

## Learned tests (ANTS-5183)

INV-15. A known run links the runner's last pass to a failure, skipping first failures, repeat failures and same-code flips. Version 1 history without links still works.
INV-16. More than 40 changed files or 50 breaks teaches nothing.
INV-17. Keep the newest 500 files and 20 tests per file for 180 days. Show up to 10 files and 5 tests each.
INV-18. Learned names join heuristics and map defaults. Explicit map entries and ignored files contribute none.
INV-19. Full runs and empty heuristics stay full by default. learned_only selects exact names on fallback or refuses if none exist.
INV-20. Pytest adds node IDs and Go filters by name. Runners never share links.
INV-21. Both recorded and focused runs learn from tracked and untracked edits. Explicit selection paths do not change what is learned.
INV-22. Failure names past the excerpt limit count toward transitions. Unknown fingerprints cannot establish a pass.

INV-23. Learned hits cannot mask an empty base selection. A learned-only run needs a pass or failure and reports uncovered files alongside the original reason.
INV-24. Use verbose output and runner-specific selectors. Skip missing pytest files and retry the base selection on usage error.
INV-25. Remove flaky names and names absent from a completely named full run. Drop oldest links under byte pressure and select at most the newest 200 names.
INV-26. A Git snapshot with paths hashes the same patch and learns tracked changes, rename destinations and untracked files.

## Out of scope

Running a real ctest end-to-end (needs a live build).
