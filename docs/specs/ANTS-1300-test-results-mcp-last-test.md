# ANTS-1300 — `test_results` MCP — last test run summary + failure excerpts

**Status:** shipped in 0.7.92 (2026-05-20).
**Kind:** implement.
**Source:** ROADMAP.md ANTS-1300 (mcp-general-claude-code-workflows-2026-05-13,
pull 34 of the post-1308 bundle plan; sibling of ANTS-1299).
**Pairs with:** ANTS-1299 (`build_status` — sibling tool, same
`.audit_cache/` cache directory, same record/read op shape).
ANTS-1310 (`validate_commit`, not built; the roadmap item is dropped)
was to be a wrapper that gates a commit on both caches reading clean.
**Extended by:** ANTS-5503 (`ANTS-5503-multi-runner-tests.md`) — pytest,
jest, vitest, cargo and go beside ctest.

## 1. Problem

Whole-suite ctest output is the biggest single token sink in
multi-step Claude workflows on this project:

- `ctest --output-on-failure 2>&1 | tail -20` collapses to ~600
  bytes when **passing**. When 1 test fails, the tail still only
  shows the last 20 lines — Claude is forced to re-run with a wider
  tail (or no tail) to see what failed. That re-shell is the same
  test run, twice.
- Failing builds re-print the same N lines of failure on every
  iteration. Across context-compacts, a later session re-reads the
  same output.
- The parsed shape — pass count, fail count, names of failing
  tests, last ~20 lines per failure — is small and stable. Caching
  it lets a later read return the compact summary instead of
  re-paging the scrollback or re-running the suite.

The cache shape mirrors ANTS-1299's `build_status` for consistency
— callers learn one op surface and apply it twice.

## 2. Goal

`test_results` returns the most-recent recorded ctest run's
`{passed, failed, skipped, total, failing_tests:[{name, excerpt}]}`
envelope without re-running the suite. Claude records the outcome
via `op=record` after each `ctest` invocation; subsequent reads
return the cached summary. A `detail=<name>` arg on `op=read`
returns the full captured excerpt for one failing test instead of
the default last-20-lines slice.

## 3. Surface

### 3.1 Tool wiring

Tool wiring mirrors ANTS-1299 § 3.1 — same Required contract, same
MCP-only surface, same dispatcher-driven op-agnostic etag injection,
same Cheap rate-limit class. Differences from the sibling:

- **Name:** `test_results`.
- **Cache files:** `tests.json` and `test-history.json` under `<project>/.audit_cache/`.
- **Kind bucket:** `[test]` in `kindForName` (a new bucket branch
  added to the lambda alongside ANTS-1299's `[build]`).
- **Ops:** `read` (default), `record` and `flaky`. `op=read`
  additionally accepts a `detail=<name>` selector that switches the
  return shape (see § 3.3.2).
- **Token-cost ledger:** `{QStringLiteral("test_results"), {800, 3000}}` (matches the `QStringLiteral` style of every existing entry).

The etag note from ANTS-1299 § 3.1 applies here too: the dispatcher
injects an `etag` field on every JSON response from a tool in
`isEtagSupportedTool`. `op=record` and `op=read detail=<name>`
responses also carry an etag. The default read and `op=flaky` can
reuse a prior etag while the underlying result is unchanged.

### 3.2 Cache layout

`<project>/.audit_cache/tests.json` — single-file JSON document.
v1 schema:

```json
{
  "schema_version": 1,
  "recorded_at_ms": 1747681940000,
  "exit_code": 1,
  "passed": 417,
  "failed": 2,
  "skipped": 0,
  "total": 419,
  "failing_tests": [
    {
      "name": "BuildStatusCacheRoundtrip.WiringContract",
      "excerpt": "<last 20 lines of the test's captured output>"
    }
  ],
  "started_at_ms": 1747681900000,
  "finished_at_ms": 1747681938421,
  "duration_ms": 38421,
  "output_byte_size": 12283
}
```

Field guarantees:

- `schema_version` is `1` for this release. Unknown values → cache
  treated as absent (returns `not_cached`).
- `recorded_at_ms` is the Ants-side wall-clock ms when the cache
  was written. Always present.
- `exit_code` is the integer the caller passed in. Required for
  `record` (matches ANTS-1299; the caller already knows it from
  their shell).
- `started_at_ms` / `finished_at_ms` / `duration_ms` echo the
  caller's values when supplied, omitted otherwise. If the caller
  supplies both `duration_ms` AND a ctest `Total Test time (real)
  =` line in the output, the caller-supplied value wins (same
  policy as ANTS-1299).
- `output_byte_size` is the byte length of the caller-supplied
  output the parser was fed (mirrors ANTS-1299 § 3.2).
- `passed`, `failed`, `skipped`, `total` are integers extracted
  from the ctest summary block. When the summary is unparseable
  (e.g. the caller passed a non-ctest blob), all four are `0` and
  `failing_tests[]` is empty — the cache is still written, so a
  later read can branch on `failed=0` knowing the record exists.
  The implementer SHOULD NOT silently overwrite a prior valid
  record with a zero-record from an unparseable blob; instead the
  handler refuses with `bad_args` when neither a summary footer
  NOR any per-test line is recognised in the input (see § 3.3.1).
- `failing_tests[].excerpt` is the **last 20 lines** of the
  test's captured-output block by default. Lines are joined with
  `\n`; trailing whitespace stripped per line. Each line is
  additionally truncated at record time to 1 000 chars; the joined
  `excerpt` field is capped at 4 000 chars total (whichever bound
  hits first wins). Pathological single-line output (e.g. a giant
  JSON dump from a Qt-debug emit) therefore cannot blow the cache
  size.
- `failing_tests[].name` is the ctest test name with trailing
  whitespace and dot-fill stripped (ctest pads names with `....`
  to column ~110 before the status word; the parser strips that
  fill before storing the name).
- `duration_ms` is the caller-supplied value when present; ctest
  emits a total-wall-clock line (`Total Test time (real) = N.NN
  sec`) which the parser also tries to extract. If both are
  present, the caller-supplied value wins.
- `failing_tests[]` is capped at 50 entries (v1). When more than
  50 tests fail, `failing_tests_truncated:true` is set;
  `failed` always reflects the total (not the cap).

### 3.3 Op surface

#### § 3.3.1 — `op=record`

```json
{
  "op": "record",
  "caller_cwd": "/abs/path",
  "output": "<full stdout+stderr of the ctest run>",
  "exit_code": 1,
  "started_at_ms": 1747681900000,    // optional
  "finished_at_ms": 1747681938421,   // optional
  "duration_ms": 38421               // optional (derived if both bounds present)
}
```

Server-side flow:

1. Validate `caller_cwd` (Required contract).
2. Validate `exit_code` (integer) and `output` (non-empty string).
   Missing / wrong-typed → `bad_args`. `op` values outside
   `{record, read, flaky}` refuse with `bad_mode` (ANTS-6771).
3. Parse `output` into `{passed, failed, skipped, total,
   failing_tests, duration_ms}` via the ctest summary regex +
   per-test capture-block extraction. When NEITHER the summary
   footer NOR any per-test status line is recognised, refuse with
   `{ok:false, code:"bad_args", error: "output does not look like
   ctest"}` rather than write a zero-record over a prior valid
   cache. The zero-record path (§ 3.2 field guarantee) applies
   only when the summary parses but yields zeros (e.g. an empty
   suite ran).
4. Build the response envelope per § 3.2.
5. Write `<root>/.audit_cache/tests.json` atomically.
6. Append history and return the envelope with `ok:true` and any matching flags (§ 3.3.3).

#### § 3.3.2 — `op=read` (default)

```json
{
  "op": "read",                      // optional; default
  "caller_cwd": "/abs/path",
  "detail": "BuildStatusCacheRoundtrip.WiringContract",  // optional
  "etag_match": "<optional, ANTS-1499 304 pattern>"
}
```

Server-side flow:

1. Validate `caller_cwd` (Required contract).
2. Load `<root>/.audit_cache/tests.json`. If absent / malformed /
   `schema_version != 1` → `{ok:false, code:"not_cached"}`.
3. If `detail` is present:
   - Look up the matching entry in `failing_tests[]` by exact
     name match. Not found → `{ok:false, code:"detail_not_found"}`
     (the cache exists; the caller's named test was not in the
     failing list).
   - On hit, return `{ok:true, detail:{name, excerpt:<full
     captured block, not truncated>}}` — the full block is
     preserved in the cache for this purpose (see § 3.4).
4. If `detail` is absent, return the cached envelope with
   `ok:true` injected. **Before serialising**, the handler MUST
   strip the on-disk `full_excerpt` field from each
   `failing_tests[i]` so the wire shape carries
   `{name, excerpt}` plus any flags in § 3.3.3. The natural "load JSON → return JSON"
   implementation echoes every field on disk — the strip step is
   load-bearing and lives at this step explicitly (see INV-18).

Etag injection is op-agnostic at the dispatcher level (per § 3.1);
both the default read and `op=flaky` can benefit.

#### § 3.3.3 — Same-code history and `op=flaky` (ANTS-5175)

After a successful record or the final recognised `focused_test` run, append
to `.audit_cache/test-history.json`. Only `record` replaces `tests.json`.
The latter may store a private `fingerprint` for a failure so a later read
checks the code that ran, even after an edit. Neither the key nor the list
of passes appears on the wire. Passing names stay out of `tests.json`.

The history uses version 1, a single names table and runs in append order
with epoch milliseconds, runner, code and arrays of numeric pass and failure
IDs. The optional `extra_failures` array holds failure IDs beyond the
50 detailed failures, up to 20,000 additional names per run. The optional
`links` object records file-to-test associations for `focused_test`
(ANTS-1302 § 3.3). Keep the newest 200 runs within 4 MiB, removing unused names. Writes are
atomic, owner-only and best effort. A busy writer can cost a run. Missing,
invalid, oversized and unknown versions read as empty until the next write.

The code key hashes HEAD, the binary diff against HEAD (including staged
changes), and each untracked, non-ignored path and content digest. Exclude
the entire root `.audit_cache/` directory from the untracked list.
No usable Git root or HEAD, a failed,
truncated or slow command (five seconds per snapshot), unsafe file, more
than 2,000 untracked files or over 64 MiB of their contents leaves the key
empty. Keep such runs but never compare them. Focused tests require equal
snapshots before and after execution, including any full retry.

For `op=record`, keep the result but leave its key empty unless the caller
supplies a valid `finished_at_ms`. Without that time, pasted output could
predate a fix. Check the tree at record time and reject the key for a later
file modification or metadata change, a newer HEAD log or a deletion we
cannot date. File times cannot rule out every transient edit.

Ctest runs existing binaries. Its key also includes the canonical build
folder and a hash of its `.ninja_log` contents. `focused_test` uses the
selected build folder in both snapshots. A log change during the run
invalidates the key. For `op=record`, take the absolute folder from the
first line, either `Test project <folder>` or
`Internal ctest changing into directory: <folder>`. Require a folder
resolving within the project. A missing header on record, a missing,
empty, linked, unreadable or over-64-MiB log, or a log edited after the
reported finish leaves no key. This excludes builds without a Ninja log.
The log identifies build activity but cannot prove that a binary is current.
The other runners load or compile their tests and need no build key.
Neither route verifies the test environment.

For a failing name, require a named pass and a failure in separate kept
runs with the same runner and nonempty key. A repeated name counts once
per run, with failure taking precedence. On record, default read and
focused results only matching failures gain `likely_flaky:true` and
`flaky:{passed,failed,runs_on_same_code}`. The last count includes every
run of that runner on that code. Add `flaky_count` only when positive.
Keep `ok`, totals, excerpts and detail mode unchanged.

`op=flaky` is read-only. It accepts neither `runner` nor `detail`. Return
`ok:true`, `runs_kept`, `runs_checked` (known keys) and `flaky_tests`,
up to 50 rows of `{name,runner,passed,failed,last_seen}`, most recent
observation first. Sum only groups that flipped, per name and runner.
`last_seen` is epoch milliseconds. Report excess rows in `omitted`.
An empty list includes a plain-language hint.

### 3.4 Ctest output parser

The parser targets `ctest --output-on-failure` (the project's
canonical test invocation). All anchors below use `^\s*` because
ctest pads the leading `N/M` count with spaces aligned to the
total test count (e.g. `   1/1221 Test #1: …`). Recognised blocks:

**Per-test status line:** matches
`^\s*\d+/\d+\s+Test\s+#\d+:\s+(\S+)\s+\.+\s+(?:\*\*\*)?\s*(\S+)\s+\d+\.\d+\s+sec\s*$`
where capture 1 is the test name (dot-fill trailing the name is
already excluded by the `\.+` separator) and capture 2 is the
status token (`Passed`, `Failed`, `Subprocess`, `Timeout`,
`Skipped`, etc.). The optional `(?:\*\*\*)?` prefix matches
ctest's `***Failed`, `***Timeout`, `***Exception` markers (no
asterisks on the `Passed` token). Used to count
passed/failed/skipped without relying on the summary footer alone.

**Summary footer:** matches
`^\d+% tests passed,\s+(\d+) tests failed out of\s+(\d+)\s*$`.
Used to confirm the per-test count and to source `total` when
per-test parsing missed entries.

**Total time footer:** `^Total Test time \(real\) =\s+(\d+\.\d+)\s*sec\s*$`
— parsed into `duration_ms` (ms = sec × 1000) when the caller did
not supply one.

**Per-failure capture block:** spans from a per-test status line
whose capture-2 token matches `Failed|Subprocess|Timeout|Exception`
(`^\s*` prefixed as above) through to the next per-test status
line (or the summary footer, whichever comes first). The parser
keeps the FULL block in memory while parsing; § 3.2 stores the
last 20 lines per failure as `excerpt` (with the per-line and
per-excerpt caps in § 3.2). The detail-mode return path (§ 3.3)
preserves the full block in the cache as `full_excerpt` so
`detail` can return it without re-parsing — this is the one
place v1 spends extra bytes for ergonomics.

Specifically: when `op=record` writes the cache, each
`failing_tests[i]` carries `excerpt` (last 20 lines, with the
per-line + per-excerpt caps from § 3.2) AND `full_excerpt`
(whole block, capped at 8 000 chars per failure to bound disk
use). `op=read` without `detail` returns `name + excerpt` and any flags in § 3.3.3 —
the handler strips `full_excerpt` from each entry before
serialising the wire envelope (§ 3.3.2 step 4). `op=read` with
`detail` returns `{name, excerpt: <full_excerpt body>}` — the
field on the wire is always named `excerpt`, never
`full_excerpt`, because the detail-mode shape replaces the
truncated value rather than carrying both.

### 3.5 Refusal codes

All codes below are in
[`docs/standards/mcp-error-codes.md`](../standards/mcp-error-codes.md).
ANTS-1299 + ANTS-1300 add `not_cached` and `detail_not_found` to
Category 2 (Resource state) in the same commit that ships the
implementations.

- `caller_cwd_required` — Required-contract gate (dispatcher).
- `bad_args` — `op=record` without `exit_code`/`output`, wrong
  type, empty `output`, `runner` or `detail` on `flaky`, `detail`
  set on `op=record`, or `output` that contains no recognised
  ctest summary or per-test line.
- `bad_mode` — unknown operation.
- `not_cached` — `op=read` with no cache file (or it failed
  schema check).
- `detail_not_found` — `op=read` with `detail=<name>` where
  `name` is not in `failing_tests[]` (cache exists but the test
  was not in the failing list).
- `no_project` — `resolveRootCanonical` returned empty.
- `write_failed` — `op=record` and atomic write failed.

## 4. Invariants

| # | Statement |
|---|-----------|
| 1 | `TestResCache` namespace in `src/testrescache.{h,cpp}` exposes `cachePath(rootCanonical)`, `recordTests(rootCanonical, ParsedTests)`, `loadTests(rootCanonical) → optional<ParsedTests>`, and `parseCtestOutput(output) → ParsedTests`. No GUI deps. |
| 2 | Latest result is `<root>/.audit_cache/tests.json`. Same `.audit_cache/` layout as `AuditCache` writes, but the directory path is computed by a one-line inline helper in `testrescache.cpp` (mirroring `buildcache.cpp` per ANTS-1299 INV-2) — keeps `testrescache` off the `ants_audit_lib` link path. |
| 3 | `recordTests` writes via `PrivateJsonCache` (atomic) with 0600 perms via `setOwnerOnlyPerms`. Returns false on write failure; caller surfaces `code:"write_failed"`. |
| 4 | `loadTests` returns empty on missing file, parse failure, OR `schema_version != 1`. |
| 5 | `parseCtestOutput` extracts per-test status lines + summary footer + total-time footer using the `^\s*`-prefixed regexes from § 3.4. Failing-test capture blocks bounded by the next `Test #N:` line OR the summary footer. Per-failure full body capped at 8 000 chars; per-failure default excerpt is the last 20 lines with each line truncated at 1 000 chars and the joined value capped at 4 000 chars. Names have trailing dot-fill and whitespace stripped. |
| 6 | `failing_tests[]` is capped at 50 entries; `failing_tests_truncated:true` set when truncated; `failed` always reflects the total parsed failures (not the cap). |
| 7 | `cmdTestResults(const QJsonObject &req) -> QJsonDocument` declared public on `RemoteControl` in `remotecontrol.h` next to `cmdBuildStatus`. Return type matches sibling tools. |
| 8 | `cmdTestResults` defined in `remotecontrol_coldeyes.cpp` with an `ANTS-1300` anchor comment. Dispatches on `op` ∈ `{read, record, flaky}` (default `read`). |
| 9 | `op=record` validates `exit_code` (integer) and `output` (non-empty string) before parsing. Missing / wrong-typed / empty `output` → `{ok:false, code:"bad_args"}`. `detail` rejected on `op=record`. `op` values outside `{record, read, flaky}` refuse with `bad_mode`. Parser additionally refuses with `bad_args` when neither summary footer nor any per-test line is recognised (avoids overwriting a valid prior record with zeros). |
| 10 | `op=read` with `detail=<name>` returns the named failing test's full excerpt (not the truncated default). `detail_not_found` refusal when the named test is not in `failing_tests[]`. |
| 11 | `op=read` without `detail` returns `failing_tests[].excerpt` only (last 20 lines, capped per § 3.2); the on-disk `full_excerpt` field is NOT echoed on the default path. |
| 12 | `MainWindow::setupClaudeMcpProviders` registers `"test_results"` via `registerToolProvider` and delegates to `m_remoteControl->cmdTestResults`. Falls back to the mainwindow-local `kRcUnavailable` constant when `m_remoteControl` is null. |
| 13 | `claudeintegration_orientation.cpp` tools/list block registers `"test_results"` with `caller_cwd` (required at JSON-schema level), `op` (optional), `output` (optional), `runner` (optional), `exit_code` (optional), `started_at_ms` (optional), `finished_at_ms` (optional), `duration_ms` (optional), `detail` (optional), `etag_match` (optional). Record-mode args are schema-optional but conditionally required at runtime when `op=record`; missing them surfaces `bad_args` from the handler, not a schema error. No other input properties. |
| 14 | `callerCwdContractFor` classifies `"test_results"` as `Required` (explicit branch). |
| 15 | `kindForName` classifies `"test_results"` as `"test"` — a new bucket branch added to the lambda, before the fall-through default. |
| 16 | `isEtagSupportedTool` returns true for `"test_results"`. Etag injection is op-agnostic at the dispatcher (matches ANTS-1299 INV-14); it also applies to `op=flaky`. |
| 17 | Token-cost ledger in `claudeintegration.cpp` carries `{QStringLiteral("test_results"), {800, 3000}}` (typical, cap). |
| 18 | The `op=read` (no detail) handler strips `full_excerpt` from each `failing_tests[i]` before returning. The wire envelope's `failing_tests[i]` key set is `{name, excerpt}` unless § 3.3.3 adds a verdict; `full_excerpt` lives on disk only. |

## 5. Memory & cost budget

- In addition to the bounded history in § 3.3.3, the latest result file is ≤ ~500 KiB in the worst case: 50 failures × (8 000-char `full_excerpt` cap + ~500 bytes of envelope per entry — `name`, the 4 000-char-capped `excerpt`, JSON structural keys). The `full_excerpt` is the load-bearing constant; halving it would halve the cache.
- Wire envelope on `op=read` (no detail) is much smaller — strip the on-disk `full_excerpt` and the worst-case shrinks to 50 × 4 000 ≈ 200 KiB.
- Parser is single-pass over the input string; bounded by `output_byte_size`. On the project's 1 219-test suite with 0 failures, parsing time is < 10 ms.
- Each file is replaced atomically through `PrivateJsonCache`; no risk of partial files on crash.
- No new in-process state. Cache is read-on-demand.

## 6. Out of scope

- Running ctest server-side. v1 is record-after-test only.
- An `op=clear` op. Re-recording replaces the latest summary and appends to history.
- Per-label / per-test-target caches. `tests.json` is per-project, one slot. A `--label-regex=fast` run overwrites a full-suite record. v2 may key by label-filter.
- Streaming per-test progress events. v1 is post-hoc record only.
- `detail` returning context lines beyond the captured `full_excerpt` block. The 8 000-char per-failure cap is a hard bound; longer failures are tail-truncated at record time, not at read time.
- A `stale:true` field on `op=read` (the sibling ANTS-1299 surfaces this for build_status). Test status doesn't have a clean per-file invalidation signal — a passing suite stays passing across most source edits, and a stale-mtime probe would flag every edit as suspect. Implementer SHOULD NOT add a stale-walk by analogy with ANTS-1299; the asymmetry is deliberate.

## 7. Doc-drift fold-in (apply in the same commit)

- Flip `ROADMAP.md` ANTS-1300 to ✅ and update its envelope sketch (currently `{pass, fail, failing_tests, duration_ms}`) to match the shipped shape (`{passed, failed, skipped, total, failing_tests, …}`).
- The taxonomy amendment to `docs/standards/mcp-error-codes.md` § 2 is shared with ANTS-1299 (one entry covers both new codes).
- Add a CHANGELOG entry to the unreleased section.
