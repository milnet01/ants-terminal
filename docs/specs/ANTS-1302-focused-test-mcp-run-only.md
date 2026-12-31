# ANTS-1302 — `focused_test` MCP — run only the tests touching the changed files

**Status:** shipped in 0.7.92 (2026-05-20).
**Kind:** implement.
**Source:** indie-review-2026-05-13 (roadmap bundle plan pull 38).
**Extended by:** ANTS-5503 (`ANTS-5503-multi-runner-tests.md`) — pytest,
jest, vitest, cargo and go beside ctest.

`focused_test` runs tests for changed files and returns the ANTS-1300
`test_results` envelope with selection details. ANTS-5503 covers the
commands for pytest, Jest, Vitest, Cargo and Go.

## 1. Problem

A one-file change is verified today by running the entire suite
(`ctest --test-dir build --output-on-failure`, ~40 s wall + a large
output the session must read). For a change that only touches
`src/vtparser.cpp`, only the `Vt*` tests can possibly be affected —
running `test_claude`'s 200 MCP tests is pure waste, in both wall time
and output tokens. `focused_test` runs only the relevant subset, 5×–50×
faster on focused changes, with proportionally smaller output.

The hard part is *which tests are relevant*. This project's tests are
gtest-bundled and ctest-discovered as `Suite.Test` names (e.g.
`McpTaskPriors.WiringAndLogicContract`), so the naive `foo.cpp →
test_foo` heuristic does not hold. The reliable mechanism is a
project-maintained `tests/coverage-map.json`; everything else is a
safety net that degrades to the full suite rather than skip a test that
might cover the change.

## 2. Goal

One tool, `{caller_cwd, changed_files?, runner?, learned_only?, timeout_sec?, build_dir?}` in:

- Resolve `changed_files` (or auto-derive from git) to a set of `ctest
  -R` name patterns via `tests/coverage-map.json`, a heuristic, or
  full-suite fallback.
- Run `ctest --test-dir <build> -R "<regex>" --output-on-failure` (no
  `-R` for the full fallback).
- Parse with `TestResCache::parseCtestOutput` and return the ANTS-1300
  envelope shape plus focused-test metadata (which selection was used,
  the filter, the unmapped files).

By default, an empty selection triggers the full suite. With
`learned_only:true`, the fallback runs only learned tests and refuses
if there are no matches.

## 3. Surface

### 3.1 Resolution library — `src/focusedtest.{h,cpp}` (Qt6::Core only)

`namespace FocusedTest`. No GUI deps; lives in `ants_core_lib` next to
`testrescache.cpp`. Pure — no process spawning, no filesystem writes;
the only I/O is reading the coverage-map file. Public API:

```cpp
enum class Selection { Map, Heuristic, Full };

struct CoverageMap {
    bool        valid = false;        // parsed OK and schema_version == 1
    QString     error;                // ANTS-2119 L4 — "absent" / "read_failed" /
                                      // "bad_json" / "bad_schema" / "bad_pattern" / ""
    int         schemaVersion = 0;
    QHash<QString, QStringList> entries;  // repo-rel src path -> ctest patterns
    QStringList defaultPatterns;          // optional top-level "default"
    QStringList ignoreGlobs;              // optional top-level "ignore"
};

// Read <root>/tests/coverage-map.json. Missing file -> {valid:false,
// error:"absent"}. Malformed -> {valid:false, error:"bad_json"}.
// schema_version != 1 -> {valid:false, error:"bad_schema"}.
CoverageMap loadCoverageMap(const QString &rootCanonical);

struct Resolution {
    Selection   selection = Selection::Full;
    QStringList patterns;        // ctest -R alternatives (empty == run all)
    QStringList mappedFiles;     // changed files that hit a map entry
    QStringList unmappedFiles;   // changed files with no entry, not ignored
    QStringList ignoredFiles;    // changed files matched by an ignore glob
    QString     reason;          // human-readable selection rationale
};

// Resolve changed files to ctest patterns. `changedFiles` are
// repo-relative (leading "./" stripped by the caller). See § 3.3.
Resolution resolve(const QStringList &changedFiles, const CoverageMap &map);

// foo.cpp / foo.h -> a best-effort ctest-name fragment. Best-effort
// only (bundle suites are CamelCase, not basename-derived); the 0-match
// safety net (§ 3.5) covers a heuristic that matches nothing.
QString heuristicPattern(const QString &changedFile);

// OR-join patterns into one ctest -R ERE: "(p1|p2|p3)". Empty -> "".
QString buildCtestRegex(const QStringList &patterns);
```

### 3.2 `tests/coverage-map.json` schema (v1)

```json
{
  "schema_version": 1,
  "map": {
    "src/vtparser.cpp":     ["^Vt", "^Decstr", "^Csi"],
    "src/remotecontrol.cpp":["^Mcp", "^Roadmap", "^RemoteControl"]
  },
  "default": [],
  "ignore": ["*.md", "docs/", "CHANGELOG.md", "ROADMAP.md", ".roadmap-counter"]
}
```

- **`schema_version`** (required, integer): must be `1`.
- **`map`** (required, object): repo-relative source path → array of
  `ctest -R` regex fragments (ERE, the CMake regex dialect). The
  fragments are OR-joined and passed as a single `-R`.
- **`default`** (optional, array): patterns applied to a changed file
  that has no `map` entry and is not ignored. When absent (or empty),
  an unmapped non-ignored file forces the **full** fallback (§ 3.3).
- **`ignore`** (optional, array of glob/suffix strings): changed files
  matching any entry contribute nothing and do **not** force the full
  fallback. Match rule: a file matches if it ends with the entry
  (suffix match, so `*.md` is stored as `.md`; a leading `*` is
  stripped) or its path starts with the entry (so `docs/` matches
  `docs/specs/x.md`). Lets a `src/foo.cpp` + `CHANGELOG.md` commit
  resolve to the `foo` patterns instead of the full suite.

### 3.3 Resolution rules (`FocusedTest::resolve`)

Applied in order; the first rule that fully decides wins:

1. `changedFiles` empty → `Selection::Full`, reason `"no changed
   files"`.
2. A build-system change forces Full. Otherwise, `map.valid == false` → **heuristic mode**: for each changed file,
   `heuristicPattern(f)`; collect non-empty results into `patterns`,
   the contributing files into `mappedFiles`. A file yielding nothing
   (not source-like — no usable basename stem) goes into
   `unmappedFiles`, **not** `ignoredFiles` (ANTS-2119 M1 — heuristic mode
   consults no ignore globs, so it never "ignores" a file; labelling an
   unmappable file as ignored both mislabels observability and masks a
   coverage gap). Then, mirroring map mode's conservatism: if
   `unmappedFiles` non-empty → `Selection::Full` (reason `"no coverage
   map; unmappable file <f> (running full suite)"`) — an unmappable file
   could affect any test, so err toward more tests; else if `patterns`
   non-empty → `Selection::Heuristic`; else → `Selection::Full` (reason
   `"no coverage map; heuristic matched no source files"`).
3. `map.valid == true` → **map mode**, per changed file:
   - matches an `ignore` glob → add to `ignoredFiles`, skip.
   - has a `map` entry → union its patterns, add to `mappedFiles`.
   - else if `map.defaultPatterns` non-empty → union those, add to
     `mappedFiles`.
   - else → add to `unmappedFiles`.
   After the loop:
   - `unmappedFiles` non-empty → `Selection::Full` (reason names the
     first unmapped file). **This is the conservative core: an unmapped
     source file means the map can't prove which tests cover it, so run
     everything.**
   - else `patterns` non-empty → `Selection::Map`.
   - else (every changed file was ignored) → `Selection::Full` (reason
     `"only test-irrelevant files changed; running full suite"`).

Pattern unions are de-duplicated, order-preserved.

#### Learning from local runs (ANTS-5183)

Both `test_results op=record` and `focused_test` use the private history
in ANTS-1300 § 3.3.3. On known code, a failure counts as a break if the
last recorded run of that runner containing the name passed it on known
code. A name that passed and failed on any one fingerprint for that
runner is flaky and contributes nothing. Unrelated runs do not interrupt
the comparison. A first failure and a repeated failure teach nothing.

Link every break to each project-relative path differing from HEAD,
including staged edits and non-ignored untracked files outside the root
`.audit_cache/`. The fingerprint's binary diff also supplies file names
via `--numstat -z`. Its untracked list supplies the remaining names.
Learning runs no extra Git commands. More than 40 files or 50 breaks
disqualifies the whole run. If failure names are incomplete, skip learning.

The optional `links` key in version 1 of `.audit_cache/test-history.json`
maps file → `runner:name` → `{times, last_ms}`. Increment once per break
and record the observation time in epoch milliseconds. Ignore links
older than 180 days and remove them on write. Keep the newest 20 per
file and 500 files by newest link, within the history's 4 MiB limit.
The same lock, private permissions and best-effort write cover both.
Drop oldest links first if the newest run and the links exceed the byte
limit. Remove links when the runner shows the name is flaky. A focused
full run that names all its tests also removes missing names for that
runner. Partial output and caller-supplied results cannot establish absence.

For selection, ignore files with explicit coverage entries and files
matching an ignore rule. A default pattern still allows learning.
Add the runner's learned names as anchored, escaped alternatives to map
and heuristic patterns. Preserve all existing patterns. Full stays full
unless `learned_only:true` selects the learned names instead. The same
choice applies when the original map, basename or pytest file selection
matched nothing, even if learned names matched. Add at most 200 distinct
names, newest first. The reason mentions any limit and retains the original
selection reason. See ANTS-5503 § 2.4 for other runners.

### 3.4 MCP orchestration (`RemoteControl::cmdFocusedTest`)

1. `resolveRootCanonical(m_roots, req)`; empty → `no_project`.
2. Re-entrancy gate: `m_focusedTestInFlight` (member bool +
   `qScopeGuard` reset, mirrors `m_verifyInFlight`); busy →
   `focused_test_in_flight`. The refusal cannot fire while the run is
   synchronous. The worker waits for the runner without
   spinning an event loop, so no second request reaches the verb
   mid-run. Each `ants-mcpd` process holds its own flag. The gate stays
   as a guard for an asynchronous run (ANTS-5096).
3. Build dir: `build_dir` arg if present (path-validated under root via
   `PathValidation::validatePath`), else `<root>/build`. Must be an
   existing directory containing `CMakeCache.txt`; else →
   `no_build_dir`. (This is a deliberately tighter gate than
   `verifyengine.cpp`'s `CMakeLists.txt`-exists check: `verify_changes`
   *configures + builds*, whereas `focused_test` only runs `ctest`,
   which requires an already-*configured* build dir — `CMakeCache.txt`
   is that signal. The QProcess mechanics in step 7 still mirror
   verifyengine; only this gate differs, by design.)
4. An explicit `changed_files` array steers selection only. Trim entries,
   strip leading `./` and remove duplicates. Otherwise reuse the paths
   from the initial fingerprint, falling back to `cmdGitState` status
   when it is unavailable. A non-array refuses `bad_args`.
5. Load the coverage map, resolve the base selection, then apply § 3.3.
6. Run `ctest --test-dir <buildRel> --output-on-failure` with up to four
   jobs. Include `-R <buildCtestRegex(patterns)>` for a filtered run.
7. Run via `QProcess` (workingDir = root, `MergedChannels`,
   `waitForFinished(timeoutMs)` with a 2 s kill grace — mirrors
   `verifyengine.cpp`). `timeout_sec` default 300, clamp [10, 1800].
   Capture stdout, capped at 2 MiB (keep the tail on overflow).
   Process failed to start → `ctest_missing`; timed out or crashed →
   `ctest_failed` (with the captured tail).
8. `TestResCache::parseCtestOutput(output)` → `ParsedTests`.
9. An empty narrowed selection retries once. A full retry sets
   `downgraded_to_full:true` and `downgrade_reason:"selection matched 0 tests"`.
   A learned-only fallback with no names or no passes or failures refuses `no_tests_found`.
10. If the (final) parse has `recognised == false` → `unrecognised_output`.
11. Envelope: start from `TestResCache::toJsonWire(parsed)` (which
    gives `passed, failed, skipped, total, failing_tests[]`,
    `exit_code`, `schema_version`, … but **not** `ok` — `toJsonWire`
    does not set it). `cmdFocusedTest` adds `ok:true` and the § 3.5
    focused-test fields.

### 3.5 Envelope

On success, `ok:true` (set by `cmdFocusedTest`, not `toJsonWire`) plus
the ANTS-1300 wire fields plus the focused-test fields:

```json
{ "ok": true,
  "passed": 12, "failed": 0, "skipped": 0, "total": 12,
  "failing_tests": [],
  "selection": "map",
  "ctest_filter": "(^Vt|^Decstr|^Csi)",
  "changed_files": ["src/vtparser.cpp"],
  "mapped_files": ["src/vtparser.cpp"],
  "unmapped_files": [],
  "ignored_files": [],
  "selection_reason": "1 file mapped to 3 patterns",
  "downgraded_to_full": false,
  "duration_ms": 1840,
  "build_dir": "build" }
```

- `selection` is `map`, `heuristic`, `related`, `learned` or `full`.
- When available, `learned` lists up to 10 files with up to 5 tests each,
  for example `[{"file":"src/a.cpp","tests":[{"name":"A.X","times":2}]}]`.
  These limits apply to the reply only. `selection_reason` says whether
  the tests were added, selected alone or listed only.
- On a learned-only run, `learned_missing` lists up to ten changed files
  without a usable learned test. Omit this field when empty.
- `ctest_filter` is the `-R` regex actually passed (`""` for full).
- `downgraded_to_full` / `downgrade_reason` present only when the
  0-match net fired.
- `failing_tests[]` is the `toJsonWire` form (no `full_excerpt`),
  capped at 50 by `TestResCache`.
- The `toJsonWire` base also carries `exit_code`, `schema_version`,
  `recorded_at_ms`, `output_byte_size`, and `failing_tests_truncated`
  (elided from the example above for brevity).

### 3.6 Refusal codes

| code | when |
|------|------|
| `no_tests_found` | No learned tests for a requested fallback or the names matched nothing. Omit `learned_only` to allow a full run. |
| `no_project` | root unresolved. (`mcp-error-codes.md` § 2.) |
| `no_build_dir` | no `build/` (or `build_dir`) directory with `CMakeCache.txt`. (§ 2 resource state.) |
| `focused_test_in_flight` | a previous `focused_test` is still running. Unreachable while the run is synchronous (§ 3.4 step 2). (§ 2 resource state — mirrors `verify_in_flight`.) |
| `bad_args` | `learned_only` is not boolean, `changed_files` present but not an array, or `timeout_sec`/`build_dir` malformed. (§ 1.) |
| `bad_path` | `build_dir` escapes the project root (from `PathValidation`). (§ 3 caller-cwd.) |
| `ctest_missing` | the `ctest` binary failed to start. (§ 4 I/O.) |
| `ctest_failed` | ctest crashed or exceeded `timeout_sec`. (§ 4 I/O.) |
| `unrecognised_output` | the (final) ctest output matched neither a summary footer nor any per-test line. (§ 4 I/O.) |

(`caller_cwd_required` is emitted upstream by the dispatcher per
ANTS-1404 when `caller_cwd` is absent.)

A run where tests *failed* (`failed > 0`, ctest exit non-zero) is a
**success** envelope (`ok:true`, `failed:N`), not a refusal — same as
`test_results`.

### 3.7 Edge cases

| Input | Behaviour |
|-------|-----------|
| `changed_files: []` (explicit empty) | no selected paths, so Full by default. |
| auto-derive finds no changes (clean tree) | `resolve([])` → Full; runs the whole suite (reason `"no changed files"`). |
| coverage-map.json absent | heuristic mode; near-certain 0-match on this bundled project → 0-match net → full. |
| coverage-map.json malformed / wrong schema | `map.valid=false` → heuristic mode (not a refusal — a stale map must not break testing). |
| changed file not in map, not ignored | full fallback (conservative). |
| only `*.md` / ignored files changed | Full (reason `"only test-irrelevant files changed"`). |
| selected regex matches 0 tests | retry full by default or use the learned fallback. |
| ctest exits non-zero due to test failures | `ok:true`, `failed > 0` (not a refusal). |
| `timeout_sec` out of range | clamped to [10, 1800]. |

## 4. Invariants

| # | Statement |
|---|-----------|
| 1 | `FocusedTest` namespace in `src/focusedtest.{h,cpp}` exposes `loadCoverageMap`, `resolve`, `heuristicPattern`, `buildCtestRegex`, the `CoverageMap`/`Resolution` structs, and the `Selection` enum. Qt6::Core only; added to `ants_core_lib` in `CMakeLists.txt`. |
| 2 | `loadCoverageMap` returns `valid=false` with `error` ∈ {`absent`, `bad_json`, `bad_schema`} for missing / malformed / wrong-`schema_version` files, and never throws or crashes on bad input. |
| 3 | `resolve` with empty `changedFiles` returns `Selection::Full`. |
| 4 | In map mode, any changed file that is neither in `map`, nor covered by `default`, nor matched by `ignore`, forces `Selection::Full` (the conservative core). |
| 5 | In map mode, when all changed files are mapped/ignored and at least one produced patterns, `resolve` returns `Selection::Map` with the de-duplicated, order-preserved pattern union. |
| 6 | In map mode, when every changed file is ignored (none mapped, none unmapped), `resolve` returns `Selection::Full`. |
| 7 | `map.valid == false` selects heuristic mode; if the heuristic yields no patterns, `resolve` returns `Selection::Full`. |
| 8 | `buildCtestRegex` OR-joins patterns into `(a\|b\|c)` and returns `""` for an empty list. |
| 9 | `cmdFocusedTest` declared in `remotecontrol.h`, defined in `remotecontrol_state.cpp` with an `ANTS-1302` anchor. Resolves root via `resolveRootCanonical` (empty → `no_project`). |
| 10 | `cmdFocusedTest` sets an in-flight flag that refuses `focused_test_in_flight`, and the flag resets via `qScopeGuard` on every return path. While the run is synchronous no second call can observe the flag set (§ 3.4 step 2). |
| 11 | Absent `changed_files`, the changed set is derived from the fingerprint or Git status. A present-but-non-array `changed_files` refuses `bad_args`. |
| 12 | The build dir is `<root>/build` (or the path-validated `build_dir` arg) and must contain `CMakeCache.txt`, else `no_build_dir`. |
| 13 | The ctest invocation is `ctest --test-dir <build> --output-on-failure`, with `-R <buildCtestRegex>` appended iff `selection != Full`. |
| 14 | `timeout_sec` defaults to 300 and clamps to [10, 1800]; a process that fails to start refuses `ctest_missing`; a timeout/crash refuses `ctest_failed`. |
| 15 | Output is parsed with `TestResCache::parseCtestOutput`; the envelope's count/`failing_tests` fields come from `TestResCache::toJsonWire`; `cmdFocusedTest` sets `ok:true` itself (`toJsonWire` does not emit `ok`). |
| 16 | Default 0-match safety net: when `selection != Full` and the parsed `total == 0`, the full suite is re-run and `downgraded_to_full:true` (with `downgrade_reason`) is set. A 0-match selection never returns a green result. |
| 17 | In addition to the `toJsonWire` base fields (`passed`, `failed`, `skipped`, `total`, `failing_tests[]`, `exit_code`, …), the envelope carries `selection`, `ctest_filter`, `changed_files`, `mapped_files`, `unmapped_files`, `ignored_files`, `selection_reason`, `duration_ms`, `build_dir`; `downgraded_to_full`/`downgrade_reason` only when the net fired. |
| 18 | `mcptoolregistry.cpp` registers `focused_test` with `CallerCwdContract::Required`. The Bulk worker handles file access and processes. |
| 19 | `callerCwdContractFor` classifies `focused_test` as `Required`; `rateLimitClassFor` returns `RateLimitClass::Expensive` for it (shells out to ctest). |
| 20 | `kindForName` gains a new branch mapping `focused_test` to the existing `"test"` bucket (`test_results` matches by exact name, so a fresh branch is required — without it `focused_test` falls into `"other"` and the `mcp_tool_prefix_tags` INV-3 test fails); the `kCosts` token-cost ledger carries `{focused_test,{800,4000}}`. |
| 21 | The tools/list schema registers `focused_test` with `caller_cwd` (required) + optional `learned_only` (boolean), `runner` (string), `changed_files` (array), `timeout_sec` (integer), `build_dir` (string), `additionalProperties:false`, and a `selection_hint`. |

## 5. Memory & cost budget

- `FocusedTest` lib: O(changed_files × patterns) string work; reads one
  JSON file (`coverage-map.json`, ≤ tens of KiB). No process, no cache.
- `cmdFocusedTest`: one (occasionally two — the 0-match net) `ctest`
  subprocess. Captured stdout capped at 2 MiB (tail kept on overflow);
  `TestResCache` caps `failing_tests[]` at 50, per-failure excerpt at
  8000 chars, joined wire excerpt at 4000. Wall bounded by `timeout_sec`
  (default 300 s, max 1800 s) with a 2 s kill grace. Re-entrancy gate
  bounds it to one run at a time.
- The worker reads and updates private history (§ 3.3). Only
  `test_results op=record` replaces `.audit_cache/tests.json`.

## 6. Scope

CTest uses an existing build. Build it first. Both coverage and local
failure history are approximate. A caller can pass `changed_files` for
a different comparison base without changing which files teach links.

## 7. Reload

`ants-mcpd` serves this verb. Reconnect the MCP client after rebuilding
the daemon. The terminal window can stay open.
