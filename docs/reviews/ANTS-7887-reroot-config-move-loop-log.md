# ANTS-7887 — reroot config move — review loop log

Record for [`../specs/ANTS-7887-reroot-config-move.md`](../specs/ANTS-7887-reroot-config-move.md) § 12.

## Cold-eyes loop log

| Loop | Date | Lanes | Q1 | Q2 | Q3 | Q4 | Outcome |
|------|------|-------|----|----|----|----|---------|
| 1 | 2026-12-08 | 2 (neutral-lane; every lane held every question) | 1 | 4 | 0 | 1 | Verified 6, fixed 6, dismissed 0. Q1: startup order — moves now apply after the startup peer fold (§ 2.2, INV-8, § 5). Q2: a failed save keeps the claim instead of renaming it back, as ANTS-5311 does (§ 2.2 step 5, INV-6, § 5; also found in 1b); token buckets move by path like view state, since they key on canonical `caller_cwd` (§ 1, § 2.3, INV-4); a terminal that did not claim a request joins § 5's accepted old-root remnant (§ 5, § 7); step 4 re-keys `m_projectTouchSeq` too (from both lanes' open questions). Q4: INV-9 now runs at the `Config` level. Open questions: two, both became findings above; one more (view state pruned before the move) resolved clean, § 1 already states it. 1b: every citation windowed, one defect (counted above). |
