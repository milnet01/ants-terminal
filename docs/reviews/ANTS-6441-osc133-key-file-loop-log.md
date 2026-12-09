# ANTS-6441 — keep the OSC 133 key in a file, not in every process's environment — review loop log

Record for [`../specs/ANTS-6441-osc133-key-file.md`](../specs/ANTS-6441-osc133-key-file.md) § 12. Cold-eyes loop log.

## Cold-eyes loop log

| Date | Loop | Result |
|---|---|---|
| 2026-11-07 | none | Not reviewed: the user's 2026-11-06 decision on ANTS-6441 sets no `review-contract` gate unless the spec proves expensive. Its contract is one path, one format and one precedence rule, each cheap to change. |
| 2026-12-08 | impl ANTS-7295 | Amendment, not a review; no reviewer was dispatched. § 4: Installed needs a key of 64 hex digits, as the install reads it. Test written in the same commit, seen red then green. |
| 2026-12-09 | impl ANTS-7257 | Amendment, not a review; no reviewer was dispatched. § 5 INV-7: one 4096-byte key cap; a longer key is refused with a warning and the verifier is off. Test written in the same commit, seen red then green. |
