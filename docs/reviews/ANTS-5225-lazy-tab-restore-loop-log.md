# ANTS-5225 — cold-eyes loop log

## Cold-eyes loop log

| Loop | Date | Model | Lanes | Q1 | Q2 | Q3 | Q4 | Verified | Fixed | Outcome |
|---|---|---|---|---|---|---|---|---|---|---|
| impl | 2026-11-26 | — | none (no reviewer dispatched) | — | — | — | — | — | § 4.1 adds peek(data); § 4.2 refused peeks and when tabs enter m_sleepingTabs; § 4.3 loadSession takes no out-params; § 11 adds two session scrape specs | Spec corrected to the build |
| impl-7934 | 2026-12-21 | — | none (no reviewer dispatched) | — | — | — | — | — | § 4.3 wakes through beginTabWake (decode on a worker) or wakeRestoredTab (now); INV-3 and INV-4 test clauses follow; INV-8 added; § 7, § 10, § 14 updated | Spec amended for ANTS-7934 |
