# ANTS-5067 — Run the in-process drift lanes off the calling thread, under a deadline — review loop log

Record for [`../specs/ANTS-5067-drift-lanes-off-thread.md`](../specs/ANTS-5067-drift-lanes-off-thread.md) § Cold-eyes loop log.

## Cold-eyes loop log

| Loop | Date | Lanes | Q1 | Q2 | Q3 | Q4 | Outcome |
|---|---|---|---|---|---|---|---|
| 1 | 2026-09-14 | 1 (user decision: one reviewer, one pass) | 0 | 0 | 0 | 0 | Converged: verified 0, fixed 0, dismissed 0. Two open questions resolved clean, none a finding: the INV-7 fresh-process precondition is already stated in its clause; an abandoned lane reaches only static const data (featurecoverage.cpp, AuditEngine::excludedDirNames, markdownscan.cpp). Mechanical pre-pass: spec_lint and check-doc-facts clean apart from the forward-referenced test directory. |
| impl | 2026-12-11 | 0 (no reviewer dispatched) | — | — | — | — | Correction, no review loop. ANTS-7313: the in-process branch moved from runNextCheck to startCheck; § 2.2 and INV-1 now name startCheck. No clause changed. |
| impl | 2026-12-11 | 0 (no reviewer dispatched) | — | — | — | — | Amendment, no review loop. ANTS-7314: runAudit starts the lanes while the external tools run and collects them after the tool loop (startInProcessLanes / collectInProcessLanes); § 2.3 and § 5 say so. No invariant changed. |
| impl | 2026-12-19 | 0 (no reviewer dispatched) | — | — | — | — | Correction, no review loop. ANTS-7414: INV-8 names `ToolRecorder::record`, which replaced the `finish` lambda when runAudit was split into named steps. No invariant changed. |
