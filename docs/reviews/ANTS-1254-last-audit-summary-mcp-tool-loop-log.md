# ANTS-1254 — `last_audit_summary` MCP tool — review loop log

Record for [`../specs/ANTS-1254-last-audit-summary-mcp-tool.md`](../specs/ANTS-1254-last-audit-summary-mcp-tool.md) § 11. Cold-eyes loops (audit trail).

## Cold-eyes loop log

| Loop | Verified findings → fixes applied |
|----:|-----------------------------------|
| 1 | 1 critical (`projectRoot()` doesn't exist → `resolveRootCanonical(m_main)`) + 2 high (`parse_failed` family annotation; INV-6 same-second collision wording) + 4 medium (ordinal table § 2.0; example missing severity; build matrix transitives; confidence -1 phrasing). |
| 2 | 1 high (build matrix listed wrong includers — fixed to `auditengine.cpp`/`settingsdialog.cpp`/`auditdialog.h`) + 2 medium (INV count 8→10; confidence -1 reworded). |
| 3 | 3 high (severity field source via rule lookup; severity casing UPPERCASE per `severityLabel`; `html_path` lex-max fallback for separate SARIF/HTML buttons) + 3 medium (INV-3 absent-level; runs[0..] passthrough; local-FS assumption). |
| 4 | 1 high (step-1 verify tightened to `mainwindow.cpp` registry-call count ≥ 12) + 3 medium (INV-2 vs INV-6 reconciled; `m_auditSummary` grep restricted to mutable decls; html_path fallback bounded ±60 s). |
| 5 | 2 high (§ 9 OoS row 3 contradicted § 3.1 step 3 — fixed; `Finding` struct lacked `level`/`severity` strings — split to new `AuditSummaryFinding` struct) + 3 medium (`severityLabel` is static — engine carries own copy; `severity_floor` case-sensitivity documented; "emit cached envelope" wording clarified) + 3 low (token math double-count; foreign-SARIF can't surface BLOCKER/MINOR; step-6 INV count adjusted to ≥ 5/10). |
| impl-6547 (2026-11-25) — correction; no reviewer dispatched | § 3.1's summariseSarif comment said "no I/O outside the read", which its own step 8 (the htmlPath probe) contradicts. It now names that probe as the one other I/O. Found by ANTS-6547's sweep. |
| impl-6920 (2026-11-29) — correction; no reviewer dispatched | Nine `auditdialog.cpp` / `auditengine.h` line citations had moved or ran past the file's end. Each now names its function (`AuditDialog::saveReportPrivately`, `AuditDialog::exportSarif`, `auditdialogdetail::severityLabel`, `Finding::confidence`). INV-7's "as-is" now says the path goes through `AuditEngine::sarifArtifactLocation`. |
| impl-7098 (2026-12-02) — correction; no reviewer dispatched | § 3.1 no longer says the engine keeps its own severity map (it reads the rule's string). INV-7 says how the path is decoded (`sarifLocationPath`), not that it passes through. The `remotecontrol.cpp:1038` citations and the `m_main` root rule now name `rcdetail::resolveRootCanonical(roots, req)` and `remotecontrol_state.cpp`. No invariant's test changed. |

Stopped at loop 5 (the cold-eyes default cap). Loop-5 fixes
addressed the last two implementer-blockers (struct gap + spec
contradiction); subsequent loops would target precision-level
improvements that don't gate the implementer.
