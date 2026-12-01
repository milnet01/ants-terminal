# ANTS-1625 — `last_audit_summary` foreign-format picker preference

**Status:** shipped in 0.7.92
**Kind:** enhancement
**Source:** cross-session-report-2026-05-18 (RetroArch Bundle 69 — narrow
single-file cppcheck-XML rerun misread as project-wide clean)
**Pull:** 25 (MCP test-audit framework + last_audit_summary picker fold-in)
**Composes with:** [[ANTS-1576]] — scope classifier already lands the
*warning* shape; this spec lands the *re-pick* atop. Spec § 5 ("preferring
broader file on recency tie") explicitly deferred to a follow-up — this is
that follow-up.

## 1. Problem

`cmdLastAuditSummary`'s foreign-format picker in `remotecontrol_state.cpp`
walks the cache dir with `QDir::entryList(glob, QDir::Files,
QDir::Name | QDir::Reversed)` and picks the first match. For `audit-*.sarif`
files written by `audit_run` this is correct because the ANTS-1555 naming
convention (`audit-<iso-utc>-<sha>.sarif`) sorts lexicographically by
timestamp. For **foreign-format** files (`cppcheck-*.xml`,
`clang-tidy-*.txt`, `semgrep-*.json`) the user names them however they
like; `cppcheck-b68-ozone-postfix.xml` outranks `cppcheck-broad-2026-05-
17.xml` in lex order even though the latter is the actually-broad project
sweep.

RetroArch Bundle 69 hit this exact case:

- `.audit_cache/cppcheck-b68-ozone-postfix.xml` — single-file rerun, 0
  warnings, 0 errors, 68 notes. Picker chose it (lex-max).
- 25 other broader `cppcheck-*.xml` siblings in the same dir, the most
  recent of which had 56 errors + 105 warnings (the real project state).

Caller read `counts: {error: 0, warning: 0, note: 68}` and assumed the
audit was clean. The follow-up was a manual broad cppcheck run that
surfaced the real next-bundle list.

[[ANTS-1576]] already lands a `scope:` tag + `narrow_run_warning` on the
envelope. That tells the caller "this looks narrow" but doesn't re-pick.
The Bundle-69 report explicitly asks for the re-pick: *"Prefer broadest-
scope cache file when multiple exist."*

## 2. Fix

Add a `pickForeignReport` helper next to the
`pickForeign` lambda in `cmdLastAuditSummary`, which calls it. The SARIF picker keeps lex-max behaviour (audit-
cache naming already sorts correctly); the foreign-format paths route
through the new helper.

### 2.1 Helper signature

```c++
struct ForeignPick {
    QString name;       // basename of the chosen file (empty when none)
    QString pickBasis;  // "sole" | "newest" | "broadest_in_recency_window"
};

ForeignPick pickForeignReport(const QDir &cacheDir, const QString &glob);
```

### 2.2 Algorithm

1. List files in `cacheDir` matching `glob` via `QDir::entryList`.
2. If empty: return `{"", ""}`.
3. If one entry: return `{name, "sole"}`.
4. Otherwise:
   - Build a `Cand { name, mtimeMs, size, narrow }` row for each entry,
     where `narrow == true` iff the lowercase basename contains one of
     `-postfix`, `-single`, `-narrow` (mirrors ANTS-1576's narrow-hint
     suffix set).
   - Compute `newestMs = max(mtimeMs)` across all candidates.
   - Define the recency window as `[newestMs - 24h, newestMs]`.
   - Among files inside the window: pick the **largest non-narrow** if
     any exists; else the **largest narrow** (tiebreak by lex-max name
     when sizes equal). The size tiebreaker is bounded by the SARIF/XML
     payloads being proportional to finding count — broader runs are
     larger.
   - If chosen entry's mtime == `newestMs` AND the chosen entry is the
     unique newest by lex-name AND no broader candidate was skipped:
     `pickBasis = "newest"`. Else `pickBasis = "broadest_in_recency_window"`.
5. Return `{name, pickBasis}`.

### 2.3 Envelope wiring

`buildLasEnvelope` is unchanged — it doesn't see the picker. The
envelope gains `pick_basis` at the `cmdLastAuditSummary` site, alongside
the existing `scope` / `narrow_run_*` fields:

```c++
env["pick_basis"] = pickBasis;  // always emitted
```

For SARIF the picker stays as-is; `pickBasis = "newest"` (the audit-cache
naming convention guarantees this).

The 24-hour window matches the typical multi-bundle workday: a narrow
rerun two hours after a broad sweep should not displace the broad sweep
as the "latest summary". A narrow rerun a week later should — the broad
sweep is stale.

### 2.4 Why `pick_basis` is always emitted

The caller's mental model needs a single field that names *how* the
file was chosen. Three values cover the cases:

- `"sole"` — only one matching file in `.audit_cache/`. Caller treats
  the summary at face value.
- `"newest"` — multiple files; the newest also happens to be the best
  candidate (no narrower-but-newer file displaced a broader one).
- `"broadest_in_recency_window"` — multiple files; the picker chose a
  non-newest file because a narrower file (smaller, narrow-name suffix)
  was lex-max but the broader candidate sits within the 24-hour window.

A caller seeing `"broadest_in_recency_window"` knows the choice was
deliberately not lex-max; they can re-issue against an explicit path
if they actually wanted the most-recent narrow rerun.

### 2.5 Composes with ANTS-1576 scope classifier

The scope classifier (`scope: "broad" | "narrow" | "single_file"`) runs
**after** the picker on the chosen file's `topFindings`. The two
surfaces are independent:

- Picker prevents the obvious wrong file from being chosen.
- Classifier warns when the chosen file still looks narrow (e.g. a
  project where all cached audits happen to be single-file reruns).

A caller seeing `pick_basis: "broadest_in_recency_window"` **AND**
`scope: "broad"` has high confidence the summary is project-wide. A
caller seeing `pick_basis: "sole"` **AND** `scope: "narrow"` has the
honest answer that this project only has a narrow audit cached.

## 3. Invariants

- **INV-1** (helper exists). `pickForeignReport(QDir, QString)` is
  declared at namespace scope inside `remotecontrol.cpp` near
  `cmdLastAuditSummary`. Source-grep for the symbol.
- **INV-2** (`pick_basis` always present on success). Every
  `{ok:true, ...}` response from `last_audit_summary` carries a
  `pick_basis` field whose value is one of `"sole"` / `"newest"` /
  `"broadest_in_recency_window"`. Runtime test against the four
  fixture cases.
- **INV-3** (sole match → `"sole"`). When `.audit_cache/` has exactly
  one file matching the chosen format glob, `pick_basis == "sole"`.
  Runtime test against `fixture_min.sarif` (single sarif file in temp
  cache).
- **INV-4** (newest-is-broadest → `"newest"`). When two foreign-format
  files exist, both within the 24-hour window, and the newest is also
  the largest non-narrow: `pick_basis == "newest"`. Runtime test.
- **INV-5** (broader-in-window beats lex-max narrow). Two
  `cppcheck-*.xml` files in `.audit_cache/`: `cppcheck-broad.xml`
  (older but larger, no narrow suffix) and
  `cppcheck-b68-ozone-postfix.xml` (newer, smaller, `-postfix`
  suffix). Both within 24 hours of each other. Picker returns
  `cppcheck-broad.xml` with `pick_basis ==
  "broadest_in_recency_window"`. Runtime test against synthetic
  cppcheck XMLs.
- **INV-6** (out-of-window narrow stays as newest). When the broader
  candidate is more than 24 hours older than the narrow one, picker
  returns the narrow (newest) file with `pick_basis == "newest"`.
  Asserts the recency window is honoured.
- **INV-7** (SARIF path unchanged). When the cache holds two
  `audit-*.sarif` files with the canonical timestamp naming, the SARIF
  picker still returns the lex-max (newest-by-timestamp) entry with
  `pick_basis == "newest"`. Backwards-compat guard against accidentally
  routing SARIF through the foreign-pick path.
- **INV-8** (narrow-suffix detection). The narrow-suffix set is
  `{-postfix, -single, -narrow}`, case-insensitive (matches the
  ANTS-1576 `classifyAuditScope` set verbatim). Source-grep for the
  literals to prevent drift.

## 4. Test

Extend `tests/features/mcp_last_audit_summary/test_mcp_last_audit_summary.cpp`:

- `Ants1625.HelperDeclaredInRemoteControl` (INV-1) — source-grep
  the remote-control sources for `pickForeignReport` (in
  `src/remotecontrol_state.cpp`).
- `Ants1625.PickBasisWiredInHandler` (INV-2) — source-grep for
  `env["pick_basis"]` in the `cmdLastAuditSummary` handler.
- `Ants1625.SoleCase` (INV-3) — runtime; only one cppcheck XML → `"sole"`.
- `Ants1625.NewestIsBroadest` (INV-4) — runtime; two cppcheck XMLs in
  temp cache, newest is also largest non-narrow → `"newest"`.
- `Ants1625.BroadestInWindowBeatsLexMaxNarrow` (INV-5) — runtime; the
  load-bearing case. Two cppcheck XMLs: `cppcheck-aaa-broad.xml` (older
  by 30 min, larger, no narrow suffix) and
  `cppcheck-zzz-ozone-postfix.xml` (newer, smaller, `-postfix`). Both
  inside 24h window. Picker returns the broad one,
  `pick_basis == "broadest_in_recency_window"`.
- `Ants1625.OutOfWindowNarrowStaysAsNewest` (INV-6) — same shape but
  cppcheck-aaa-broad mtime is set 48h before cppcheck-zzz-postfix:
  picker returns the narrow newest, `pick_basis == "newest"`.
- `Ants1625.SarifPathUnchanged` (INV-7) — source-grep; the SARIF branch
  sets `pick_basis` itself (`"sole"` or `"newest"`) and runs before the
  `pickForeign` call.
- `Ants1625.NarrowSuffixLiteralsConsistent` (INV-8) — source-grep for
  `-postfix`, `-single`, `-narrow` in `hasNarrowReportSuffix`, which
  `pickForeignReport` and `classifyAuditScope` both call.

All tests GUI-free; link `remotecontrol.cpp` + `auditengine.cpp` +
existing helpers. Label `features;fast`.

Fixtures: the existing `fixture_min.sarif` covers INV-3 and INV-7
(when paired with a second sarif). The cppcheck-XML cases use the
existing `fixture_cppcheck.xml` content twice with different mtime via
`QFile::setFileTime`; no new on-disk fixtures.

## 5. Out of scope (deferred)

- **Per-tool scope re-pick.** A SARIF that bundles two tools (one
  broad, one narrow) still gets a single envelope. The SARIF picker
  doesn't try to identify intra-tool narrowness — that's the scope
  classifier's job. Acceptable for v1.
- **Manifest-driven picks.** [[ANTS-1555]] writes an audit-cache
  manifest at `.audit_cache/index.json` (v1). The manifest only tracks
  SARIF history today, not foreign formats. A v2 manifest with a
  per-file `scope_hint` would let the picker route on metadata rather
  than file-size heuristic; punt until a cross-session report shows
  the heuristic mis-picking.
- **User-configurable recency window.** 24h is hard-coded. A project
  with sub-hourly audits + project-wide weekly sweeps would want a
  longer window; add a `recency_window_hours` arg only when a real
  caller asks.
- **CLI `last_audit_summary --reason` flag.** The MCP envelope's
  `pick_basis` is the primary surface. The CLI doesn't currently
  surface a comparable diagnostic; out-of-scope here.

## 6. RAM / build budget

- Helper: bounded by `QDir::entryList` returning the file count in
  `.audit_cache/`. Typical project: ≤ 30 entries. Per-entry overhead:
  one `QFileInfo` for mtime + size (already paid for the cache-key
  computation at line 4475). Net new allocation: a `QList<Cand>` of
  the same length. Bounded.
- No new on-disk state. No new fields on `AuditSummary`. No new
  cache slots — the existing `m_auditSummaryPath` / `Mtime` cache key
  already invalidates correctly when the picker chooses a different
  file (the path differs).
- Envelope size: + ~32 bytes for the `pick_basis` field. Bounded.

## 7. Sources

- RetroArch cross-session-report 2026-05-18 — Bundle 69 (narrow
  single-file rerun misread, item §2 of the bundle).
- [[ANTS-1576]] — scope classifier + write-side git provenance (this
  spec lands the deferred § 5 item from 1576's "out of scope").
- [[ANTS-1254]] — `last_audit_summary` v1.
- [[ANTS-1459]] — foreign-format discovery widening (host for the
  picker).
- [[ANTS-1555]] — audit-cache manifest (v2 manifest would let the
  picker move off the file-size heuristic).
