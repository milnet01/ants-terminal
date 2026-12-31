# Feature spec: ANTS-1351 v1 — `audit_run` MCP verb

v1 ships the infrastructure (engine module, MCP verb, env scrub,
PathValidation, cap pipeline, in-flight gate). Rich AuditDialog
config-table integration + per-tool SARIF result extraction land
in v2 (roadmap follow-up).

## Invariants exercised by this test set

- **INV-1 / Aggregate cap constant.** `AuditRunner::kAggregateCapMs =
  900'000` (ANTS-3585 raised it 240'000 → 900'000). ANTS-3611 promoted it
  from an `auditrunner.cpp`-local constant to `auditrunner.h` so the MCP
  layer can derive from it; the test asserts the value, not a source byte
  pattern.
- **INV-2 / PathValidation on caller_cwd.** `canonicalFilePath` +
  `isDir` check before tool dispatch.
- **INV-3 / Required contract.** `audit_run ∈ Required` in
  `ClaudeIntegration::callerCwdContractFor`.
- **INV-5 / Per-tool cap pattern.** SIGTERM at cap, `kKillGraceMs`
  SIGKILL grace.
- **INV-9 / Inline in-flight gate.** `verbInFlightTryAcquire` /
  `verbInFlightRelease` on ClaudeIntegration.
- **INV-9c / Reapers compare a monotonic clock (ANTS-5090).**
  `verbInFlightTryAcquire` and `auditJobRegister` reap on `startedMonoMs`
  against `monotonicNowMs()`, and a running job's `elapsed_ms` uses the same
  clock. Source scrape: a wall-clock step cannot be staged from a test.
- **INV-9b / Reap windows track the aggregate cap (ANTS-3611).**
  `kVerbInFlightReapMs` is `AuditRunner::kAggregateCapMs + 30'000` and
  `kAuditJobReapMs` is an alias of it — never a hardcoded literal. Before
  ANTS-3611 both were a stale `270'000` (240 s + 30 s slack) left behind
  when ANTS-3585 raised the cap to 900 s, so an audit legitimately running
  between 270 s and 900 s had its slot reaped as "worker death" and a
  second `audit_run` on the same root could start concurrently.
- **INV-10 / Env scrub.** Allowlist + blocklist + AWS_* prefix +
  LC_* prefix.
- **INV-10b / Absolute-path tool resolution.** Via
  `QStandardPaths::findExecutable` with TTL cache.
- **INV-13 / Sample-message cap + cascade.** 256 B cap;
  bottom-up cascade 10 → 5 → 3.
- **INV-15 / since-tag argv-safe.** Regex sanitiser
  `^[A-Za-z0-9._/+-]{1,128}$` + leading-`-` reject.
- **INV-16 / Range checks.** `cap_per_tool_seconds` [5, 300] (ANTS-3585
  raised the ceiling from 60); `top_findings_count` [0, 100].
- **INV-17 / Secret redaction of raw tool output (ANTS-2188).** Each
  tool's raw output is run through `SecretRedact::scrub` in the `finish`
  lambda *before* it is stored into `rawByTool` (→ the on-disk SARIF
  notification text) or handed to `parseToolOutput` (→ `samples` /
  `top_findings`). trivy runs `--scanners vuln,secret` and surfaces the
  literal secret value; gitleaks already runs `--redact`, but trivy did
  not, so an unredacted secret would otherwise reach both the
  `.audit_cache/*.sarif` artifact and the MCP envelope returned to the
  LLM (OWASP LLM06). One scrub at the single capture point covers both
  sinks; the scrubbed value (not the raw) must feed `rawByTool` and
  `parseToolOutput`.
- **INV-18 / Scoped-positional argv-injection guard (ANTS-2185).** A
  scoped positional path that begins with `-` (a file named e.g.
  `-rf.cpp` in a hostile-clone tree) would be parsed as a flag by the
  child tool. `toolArgv` normalises every scoped path through
  `flagSafeScopedPathImpl`, which prefixes `./` to relative paths that
  begin with `-` or `@` (a response file, ANTS-6447) so they are
  unambiguously paths; absolute and ordinary relative
  paths pass through byte-identical (so the since-last-run delta keeps
  matching them). No tool branch may append the raw `scopedPaths`. A
  `--` end-of-options separator is *not* used: ruff/bandit/shellcheck/
  mypy append flags *after* the path list, which `--` would swallow.
- **INV-19 / Compile-DB resolution for the C/C++ tools (ANTS-2182).**
  `AuditEngine::resolveCompileCommands(projectRoot)` probes the canonical
  build-dir variants (`build`, `build-fast`, `build-asan`,
  `build-workstation`, `build-release`, `build-debug`, `build-test`) and
  returns the first `<dir>/compile_commands.json` that exists, else an
  empty string. The MCP `toolArgv` path uses it so cppcheck/clazy/
  clang-tidy resolve Qt system headers + per-TU compile flags from the
  build DB instead of flooding `missingIncludeSystem` / mis-parsing
  `namespace X {` as invalid C (cppcheck) or returning 0 findings (clazy
  when the DB lives in a non-`build/` tree). cppcheck gets `--project=<db>`
  when a DB is found (with the missing-include suppressions as a
  belt-and-suspenders / no-DB fallback); clazy and clang-tidy resolve
  their `-p` argument through the same helper rather than a hardcoded
  `build/` path.
- **INV-20 / `audit_run` transport-cap guidance (ANTS-2183).** The
  `audit_run` verb description documents that a full-tree sweep can exceed
  the MCP client's ~60 s request timer (Claude Code's), surfacing
  `transport: timed out` *outside* the response even though the run
  completes server-side and writes its SARIF — and that the result is read
  back via `last_audit_summary` (or the envelope's `cache_path`). Mirrors
  the two-tier-timeout note `verify_changes` already carries.
- **INV-21 / in-process drift lanes dispatched headless (ANTS-3605).**
  A default auto-detect sweep (`tools:[]`) at full scope runs the GUI-free
  `FeatureCoverage` lanes — `spec_code_drift`, `contract_doc_drift`,
  `changelog_test_coverage` — inside `runAudit`, after the external
  QProcess tools and before the tally, feeding each through the same
  `ToolRecorder::record` seam so they land in `by_tool[<lane-id>]`. An explicit
  `tools:[…]` request or a narrowed file-diff scope skips them (whole-
  project checks). Relaxes INV-14: an empty-`tools` sweep with no external
  tool on PATH no longer refuses `no_tools_runnable` — it proceeds so the
  lanes (which need no external binary) still run, matching the GUI dialog.
  Test: `Ants3605InProcessLanesDispatchedHeadless` — a hermetic
  QTemporaryDir project whose `tests/features/*/spec.md` cites a
  back-ticked token absent from the tree; asserts `spec_code_drift` lands
  in `by_tool` with `rawCount ≥ 1`. See docs/specs/ANTS-1351-audit-run-mcp-verb-server.md INV-21.
- **INV-22 / shellcheck reads files, never a folder (ANTS-7984).**
  shellcheck reads only files: handed a folder it prints
  `openBinaryFile: inappropriate type (is a directory)` and an empty list.
  Each folder in its list, or the whole project when the list is empty,
  becomes the shell scripts under it, leaving out the folders a whole-tree
  run skips and the caller's `exclude_paths`. With no script left, it is
  skipped with reason `no_shell_scripts`. Tests:
  `Ants7984ShellcheckReadsTheProjectsScripts` and
  `Ants7984ShellcheckWithNoScriptsIsSkipped`, each skipped when shellcheck
  is not installed.
- **INV-23 / the project's own ESLint (ANTS-7860).** `tools:["eslint"]` runs
  `<root>/node_modules/.bin/eslint`, else the one on PATH, with the project's
  config untouched and `--format json`.
  - Each message becomes a finding with its file, line, rule and severity. A
    file ESLint could not parse is a finding and a `parse_failures[]` entry.
    A "File ignored" message is no finding.
  - Lines a config or plugin prints round the report do not hide it. ESLint
    that prints no report is `crashed`, never a clean run.
  - With no ESLint config in the root or above it, nor beside a scoped path
    (INV-25), it is skipped with a `no_eslint_config` reason.
  - A default sweep never runs it: its config is the project's own code. Where
    a config exists, `tools_skipped` says so.
  Tests: the `Ants7860*` cases, with a stand-in `eslint` script; the output it
  prints was captured from ESLint 8.57.1 and 9.39.5.
- **INV-24 (ANTS-8076) — a file ESLint ignored is named** in
  `parse_failures[]`, with ESLint's message as its reason.
  `Ants8076IgnoredFileIsNamed`.
- **INV-25 (ANTS-8076) — a config kept in a subfolder counts.** A named run
  starts when a scoped path's folder, or one above it, has a config; with
  configs only in subfolders and no such path, the skip reason says so.
  `Ants8076EslintConfigInASubfolder`.
- **INV-26 (ANTS-8076) — the wire text for `tools` names every tool** and each
  one a default run leaves out. `Ants8076WireToolListMatchesTheRunner`.
- **INV-27 (ANTS-8085) — the wire text for `tools` says that naming `eslint`
  or `mypy` runs project code.** `Ants8076WireToolListMatchesTheRunner`.
- **INV-28 (ANTS-8085) — ruff is told not to fix, and trivy to load no config
  file.** `Ants8085ProjectConfigCannotMakeAToolWrite`.
- **INV-29 (ANTS-8085) — a `package.json` that is no regular file is not
  read.** `Ants8085DevicePackageJsonIsNotRead`.
- **INV-30 (ANTS-8086) — `clazy` runs `clazy-standalone`.**
  `Ants8086ClazyRunsTheStandaloneBinaryAndSaysItHadNoFiles`.
- **INV-31 (ANTS-8086) — clazy or clang-tidy handed no file reports
  `no_files`, not the whole project.** Same test.
- **INV-32 (ANTS-8086) — a failing exit code is `crashed`**: any code but 0,
  except the tool’s findings exit with findings (3 for Vulture, 2 for typos,
  0 for offline zizmor and 1 for the others). `Ants8086FailingExitCodeIsNotClean`.
- **INV-33 (ANTS-8086) — a finding's fingerprint is the same whether the tool
  printed an absolute or a relative path.**
  `Ants8086FingerprintIsTheSameForBothPathForms`.
- **INV-34 (ANTS-8098) — the reply names the project's own ignore files that a
  tool of this run reads** (`project_ignore_files`). They stay in force: a
  project may use them properly. `Ants8098NamesTheProjectsIgnoreFiles`.
- **INV-35 (ANTS-8094) — mypy and trivy honour an `exclude_paths` entry that
  names a file.** `Ants8094AnExcludedFileIsPassedToMypyAndTrivy`.
- **INV-36 (ANTS-8094) — the sweep of week-old fallback reports deletes only
  names audit_run makes.** `Ants8094OnlyItsOwnOldReportsAreSwept`.
- **trivy's nested findings are flattened (2026-09-26 audit).** trivy's
  `Results[]` are per-target containers; `AuditEngine::flattenTrivyResults`
  turns each vulnerability, secret and misconfiguration into one entry with
  file, rule, message and severity, and passes a finding-less target through
  so ANTS-3590 still drops it. Test: `TrivyNestedFindingsAreFlattened`.
- **INV-37** The six external reports retain file, line, rule and message through suppression and fingerprinting. Ignored zizmor entries and non-typos are omitted.
- **INV-38** Only workflow files reach the workflow tools. Vulture reads Python. Deptry and pip-audit are project-wide. Only named runs may use deptry, typos or pip-audit. Zizmor stays offline and pip-audit cannot install packages.
- **INV-39** A fake project selects only applicable default tools, explains opt-ins and missing tools, and accepts documented findings exits.
- **INV-40** All six checkers receive exact arguments for the tree, named files and exclusions. Workflow lists omit excluded files. Vulture matches directory segments inside the project. Deptry gets one regex per flag. Unchecked packages appear in a bounded preview with their total count.
- **INV-41** Missing binaries are listed when the run can proceed. Vulture syntax errors on stderr are parse failures, including alongside findings.
- **INV-42** Vulture reads unchanged callers on a diff and reports only changed files. A tool absent from the prior run contributes no additions.
