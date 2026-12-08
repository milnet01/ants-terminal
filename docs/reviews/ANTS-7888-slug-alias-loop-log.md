# ANTS-7888 — slug alias — review loop log

Record for [`../specs/ANTS-7888-slug-alias.md`](../specs/ANTS-7888-slug-alias.md) § 13.

## Cold-eyes loop log

| Loop | Date | Lanes | Q1 | Q2 | Q3 | Q4 | Outcome |
|------|------|-------|----|----|----|----|---------|
| 1 | 2026-12-08 | 2 | 2 | 1 | 3 | 1 | 7 findings, 6 verified / 1 dismissed; all 6 fixed. Both lanes held every question. Orchestrator packet pass: [Q1] § 2.2 named `runImportCommand()` among `slug_collision` refusers, but it is a CLI exit-1 message (fixed before dispatch); [Q1] § 2.4's ANTS-5366 § 2.2 should be § 2.3 (dismissed: changes no code). Both lanes: [Q2] § 2.2's verbs lacked the "another project's" limit § 2.2 sets for `setProjectIdentity()`, so `op:"rename"` would refuse a take-back (fixed, INV-3 gains a verb leg); [Q3] no channel for a single send's `alias_of` (fixed: `sendMessage()`/`sendMessageDeduped()` gain `QString *aliasOf`); [Q3] dry-run `would_send_to` entries are strings (fixed: they stay strings). Lane open questions settled by reading the code: [Q4] INV-4's register leg ran from B's registered root, so it never reached a fresh-registration check (fixed: a new root); [Q3] `opOutbox()`'s `to` filter left unstated (fixed: stays exact). Loop 2 dispatched. |
