# ANTS-1555 — per-project `.audit_cache/` infrastructure for `audit_run`

**Status:** shipped in 0.7.92 (2026-05-20).
**Kind:** implement.
**Source:** ROADMAP.md ANTS-1555 (in-session-2026-05-18, pull-8 dependency
surfaced while sizing ANTS-1504).
**Blocker for:** ANTS-1504 (`since-last-run` mode). Composes with
ANTS-1577 (which was shipped as ANTS-1512 — `audit_run` scoped-check
mode) and ANTS-1580 (test-audit resume-an-audit pattern).
**Pairs with:** ANTS-1254 (`last_audit_summary` — already reads
`<project>/.audit_cache/audit-*.sarif`).

## 1. Problem

`AuditRunner::runAudit` (`src/auditrunner.cpp:418-423`,
`allocSarifPath`) currently writes SARIF to
`/tmp/audit-<sid>-<seq>.sarif` — no per-project cache, no manifest,
no retention. Three consequences:

1. **Cross-session amnesia.** `last_audit_summary` discovers SARIF in
   `<project>/.audit_cache/` (`src/claudeintegration.cpp:2253`),
   but MCP-driven sweeps put their output in `/tmp/`. The two paths
   never see each other. Callers asking
   `last_audit_summary` for the most recent run after an `audit_run`
   sweep silently miss it.
2. **No prior-run anchor.** ANTS-1504 (`since-last-run` mode) and
   ANTS-1513/1580 (test-audit resume) both need a stable
   per-project pointer to the prior sweep's commit + sarif. Today
   there is none.
3. **Tmpfile churn.** `/tmp/audit-<sid>-<seq>.sarif` accumulates over
   the session (no reaper); restart-cleaned only via tmpwatch.

Meanwhile, the AuditDialog GUI **already** writes
`<project>/.audit_cache/audit-<yyyyMMdd-HHmmss>.sarif` +
`audit-*.html` (`src/auditdialog.cpp:3293-3346`) on Export-SARIF.
The directory exists, is gitignored project-wide, and is the
authoritative cache root by convention. ANTS-1555 routes the MCP
runner through the same layout — with a manifest so prior runs are
addressable, and a retention reaper to bound disk use.

## 2. Surface

### 2.1 Directory layout

```
<project>/.audit_cache/
├── audit-<iso-utc>-<git-sha>.sarif    NEW — written by audit_run
├── audit-<iso-utc>-<git-sha>.html     NEW — optional, when formats includes html
├── audit-<yyyyMMdd-HHmmss>.sarif      pre-existing — auditdialog GUI Export-SARIF
├── audit-<yyyyMMdd-HHmmss>.html       pre-existing — auditdialog GUI Export-HTML
├── trend.json                         pre-existing — auditdialog (severity history)
├── baseline.json                      pre-existing — auditdialog (delta marker)
└── index.json                         NEW — manifest tracking audit_run history
```

**ISO timestamp encoding** uses `yyyy-MM-ddTHH-mm-ssZ` (colons
replaced with hyphens — filesystem-safe). Git SHA is the short form
(first 7 chars) when inside a git repo; the literal `nogit` when
not. Examples:
- `audit-2026-05-18T18-32-00Z-acdce78.sarif`
- `audit-2026-05-18T18-32-00Z-nogit.sarif`

The two naming families coexist by construction: the MCP family
always carries a `T<HH>-<MM>-<SS>Z` block + 7-or-`nogit` suffix; the
GUI family is `<8 digit date>-<6 digit time>` with no `T`/`Z`.
The reaper (§ 2.4) keys off **manifest history entries it owns**,
not glob patterns — it only deletes files it previously wrote and
is now dropping from history. AuditDialog-written files are never
touched.

### 2.2 Manifest (`.audit_cache/index.json`)

```json
{
  "version": 1,
  "last_run": {
    "iso_timestamp": "2026-05-18T18:32:00Z",
    "commit": "acdce78",
    "branch": "main",
    "scope": "auto",
    "sarif": "audit-2026-05-18T18-32-00Z-acdce78.sarif",
    "html":  "audit-2026-05-18T18-32-00Z-acdce78.html",
    "elapsed_total_ms": 18450,
    "total_raw": 184,
    "total_actionable": 31,
    "by_tool": {
      "cppcheck": { "elapsed_ms": 1234, "raw_count": 5,  "status": "ok" },
      "ruff":     { "elapsed_ms": 567,  "raw_count": 0,  "status": "ok" }
    }
  },
  "history": [
    { "iso_timestamp": "2026-05-18T18:30:00Z", "commit": "acdce78",
      "sarif": "audit-2026-05-18T18-30-00Z-acdce78.sarif" }
  ]
}
```

`last_run` is the *most* recent entry; `history[]` is the prior
runs in reverse-chronological order (newest first), capped at
**10 entries** (§ 2.4 INV-3). The `last_run` is **not** duplicated
into `history[]`; on the next run it migrates there.

`commit`, `branch` fields are best-effort. Resolution:
- `commit` = `git -C <root> rev-parse --short HEAD` (7-char) or
  the literal `"nogit"` if the call fails / non-zero exit.
- `branch` = `git -C <root> rev-parse --abbrev-ref HEAD` or empty.

`html` is omitted when no HTML was emitted.

`by_tool` includes every tool that completed (status ∈
{ok, timed_out, crashed, output_too_large}); skipped tools (not_runnable) are not
recorded — they imply nothing was scanned.

### 2.3 API extensions (`auditrunner.h`)

```cpp
struct RunResult {
    // ... existing fields ...

    // ANTS-1555 — per-project .audit_cache/ surface.
    QString    cachePath;   // empty when cache write failed / disabled
    QJsonObject priorRun;   // snapshot of prior manifest.last_run; empty on first run
};
```

`sarifPath` is unchanged in meaning but its **value** now points
into `.audit_cache/` (not `/tmp/`). For backward compatibility,
when the project root is not writeable (rare — e.g. read-only mount),
`runAudit` falls back to the legacy `/tmp/audit-<sid>-<seq>.sarif`
path **AND** sets `cachePath` empty. Callers that depend on
`sarifPath` continue to work; callers that need stable cache
anchoring (ANTS-1504, future test-audit resume) check `cachePath`.

### 2.4 Retention reaper

Runs at the end of each successful `runAudit` (after the manifest
is written). Algorithm:

```
manifest = load_manifest()
keep_files = { manifest.last_run.sarif, manifest.last_run.html (if present) }
for entry in manifest.history[:10]:
    keep_files += { entry.sarif, entry.html (if present) }
to_drop = manifest.history[10:]
for entry in to_drop:
    for f in { entry.sarif, entry.html }:         # if present
        if f in keep_files: continue              # ANTS-2119 M1 — still referenced
        rm <project>/.audit_cache/<f>             # best-effort
manifest.history = manifest.history[:10]
save_manifest(manifest)
```

Reaper deletes **only files it tracks in its own dropped-history
entries** — never globs, never files written by auditdialog GUI or
`trend.json`/`baseline.json`. A failure to delete (file already
gone, permissions) is logged via qWarning but doesn't fail the run.

**ANTS-2119 M1** — the `keep_files` guard is load-bearing, not decorative:
basenames are `audit-<iso-sec>-<sha>.{sarif,html}` with 1-second timestamp
granularity and the *commit* SHA (no per-run nonce), so two sweeps in the same
second on the same commit produce the **same basename**. If one twin ages out
of `history[]` while the other is still kept, dropping the entry must not delete
the shared file. Consulting `keep_files` before every `rm` (restored 2026-07-14 —
the implementation had built the set but never checked it) closes this and a
hand-merged/duplicated-basename manifest.

**ANTS-2119 M2** — the SARIF is written by the runner *before* `recordRun`. If
the `index.json` write/commit then fails, the prior manifest stays intact (INV-10)
and names none of the new files, so the just-written SARIF is an orphan no
manifest references. The failure paths `qWarning` its path so the leak is
debuggable (the file itself is harmless — no manifest points at it).

## 3. Invariants

| ID | Invariant | Test surface |
|---|---|---|
| INV-1 | Successful `runAudit` with a writeable project root writes the SARIF to `<root>/.audit_cache/audit-<iso>-<sha>.sarif`, not `/tmp/`. | feature test: stub project root + git repo, run, assert sarif resolves under `.audit_cache/`. |
| INV-2 | `RunResult.cachePath` is the sarif path under `.audit_cache/` on success; empty when the directory could not be created. | feature test: read-only root → empty cachePath, sarifPath falls back to /tmp. |
| INV-3 | Manifest `history[]` is capped at 10 entries after a successful run that triggered the reaper. | feature test: write 12 sarif sentinels into history, run once, assert history.length == 10. |
| INV-4 | The reaper deletes only sarif/html files referenced by manifest entries it is dropping; foreign files in `.audit_cache/` survive. | feature test: pre-seed `audit-foreign.sarif` and `trend.json` next to a 12-deep history; assert both survive after reap. |
| INV-5 | Cache write failure (mkdir denied, QSaveFile commit failed) is non-fatal — RunResult is still returned with `cachePath` empty, `sarifPath` carrying the /tmp fallback. | feature test: chmod 0500 the project root, run, assert ok=true and cachePath empty. |
| INV-6 | `.audit_cache/` is created with mkdir-as-needed; QSaveFile + setOwnerOnlyPerms gives 0600 perms on the SARIF (matches AuditDialog's existing behaviour at `src/auditdialog.cpp:3306`). | feature test: stat the written sarif → 0600. |
| INV-7 | Manifest schema is v1. Older / unrecognised versions are treated as empty (treat as first run); new run rewrites with v1. | feature test: pre-write `index.json` with `version:99` → run succeeds + manifest emerges as v1. |
| INV-8 | `RunResult.priorRun` is the manifest's `last_run` object as it stood at the **start** of the run (so the new manifest's last_run doesn't appear in its own priorRun). Empty object on first run. | feature test: two consecutive runs — assert second's priorRun.iso_timestamp == first's last_run.iso_timestamp. |
| INV-9 | The reaper never touches files outside `.audit_cache/` and never deletes `trend.json`, `baseline.json`, or any file not named in the dropped manifest entries. | feature test: pre-seed `trend.json` + `baseline.json` + a foreign `audit-20260101-000000.sarif` (auditdialog naming). After reap of a 12-deep history, all three survive. |
| INV-10 | Atomic writes: index.json is written via QSaveFile + commit; a crashed mid-write leaves the prior index.json intact. | source-scrape test: `auditcache.cpp` uses QSaveFile + commit() for both sarif and index.json writes. |
| INV-11 (ANTS-2119 M1) | The reaper never deletes a sarif/html/findings_file basename still referenced by the kept manifest (new `last_run` + surviving `history[]`), even when a dropped entry shares that basename (same-second/same-SHA collision). | feature test: seed a dropped entry and a kept entry sharing one sarif basename; after reap, assert the shared file survives (`AuditRunCache.Ants2119ReaperKeepsFileSharedWithSurvivingEntry`). |

## 4. Out of scope (deferred to follow-up roadmap items)

- **ANTS-1504** — `since-last-run` scope mode (consumes `priorRun`
  + computes `git diff` for narrow re-scan). Tracked separately.
- **ANTS-1513/1580** — Test-audit resume-an-audit pattern (would
  layer additional `.audit_cache/test_audit_<token>/` siblings).
- **SARIF result-entry merging** — ANTS-1504 needs to merge
  carry-forward findings into a new SARIF document. Out of scope
  here; re-scoped by `ANTS-1504-audit-run-since-last-run.md` § 5 to a follow-up gated on the
  v2 per-finding SARIF parser (the v1 blob SARIF blocks it).
  **Shipped: ANTS-1870 (2026-06-17)** — `recordRun` gained a
  `mergedFindings` param that writes a `findings-<iso>-<sha>.json`
  sidecar (reaped in lockstep with the SARIF/HTML), and the runner
  emits a carry-forward SARIF + precise delta from it.
- **Cache-by-content key.** Some callers might want to cache by
  `(commit, tool set)` and short-circuit identical sweeps. v1
  doesn't dedupe; every `audit_run` writes a new file. ANTS-1504's
  delta envelope (deferred — `ANTS-1504-audit-run-since-last-run.md` § 5) would be the cheaper
  substitute.

## 5. Module split

New files:
- `src/auditcache.h` — `Manifest`, `ManifestEntry` (not built; the run history is a JSON array read from `raw["history"]`), `recordRun(...)`,
  `loadManifest(...)`, `cacheDirFor(...)`, `cachePathFor(...)`.
- `src/auditcache.cpp` — implementation.

Wired into `auditrunner.cpp`:
- `runAudit` calls `loadManifest(canonProject)` near the top (after
  PathValidation) and copies `manifest.last_run` into `r.priorRun`.
- After the SARIF write succeeds, replace the legacy `allocFallbackPath`
  call with `cachePathFor(canonProject, iso, sha)` + the cache write.
  Fall back to `allocFallbackPath` if the cache write failed.
- Final step: `recordRun(canonProject, r, req.scope, rawByTool)`
  which appends to history + reaps.

CMake: `auditcache.cpp` joins `ants_audit_lib` (alongside
auditengine/auditrunner). No new external deps.

Sized at ~250 lines C++ (manifest helpers + reaper + auditrunner
integration) + ~120 lines tests.

## 6. Test plan

Feature test directory: `tests/features/audit_run_cache/`.
- `test_audit_run_cache.cpp` covering INV-1 through INV-10 against
  a temporary project root.
- Stub `git init` + an initial commit when testing INV-1's sha
  resolution path; also a non-git-root variant for the `"nogit"`
  branch.
- Label `features;fast` per the project test convention.

The existing `audit_run_*` feature tests (`audit_run_inflight_gate` (not built;
the gate is checked by `Inv9InFlightGateInline` in
`tests/features/mcp_audit_run/test_mcp_audit_run.cpp`),
`audit_run_scoped_check`, etc.) keep working — they ignore
`cachePath`/`priorRun`. Add an assertion to one of them that the
new fields are present on the envelope.

## 7. Cold-eyes notes

- **Theme:** the directory `.audit_cache/` is already owned by
  AuditDialog GUI; this spec joins the existing layout rather than
  creating a sibling. Discoverability win for callers who already
  know to look there.
- **RAM budget:** manifest is bounded — 11 entries × ~200 B each
  + last_run ≈ 3-5 KiB on disk, parsed transiently into a
  `QJsonObject`. No persistent in-process state.
- **Cross-doc impact:** `CLAUDE.md § Module map` gets a new bullet
  for `auditcache`. `last_audit_summary` description already names
  `.audit_cache/audit-*.sarif`; no change needed there. `CHANGELOG`
  entry under 0.7.92.
- **No new external libraries**; QSaveFile + QFile + QDir.
