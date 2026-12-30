# test_audit_dialog — feature-conformance contract

Tracks `docs/specs/ANTS-1722-testauditdialog-native-app-test-suite.md` (`TestAuditDialog : ReviewDialogBase`).
Exercises the non-GUI partition / brief / synthesis / fold-in / resume
paths — `TestAuditEngine`, `BriefDispatch`, `SessionMemoryEngine`, the
ROADMAP fold-in — not the live Qt event loop, beyond waiting for a
fold-in's write, which runs on a worker. INV-8 is a construction
smoke assertion.

## Asserts

- **INV-1** — `derivePartition()` chunks mirror
  `TestAuditEngine::partition`; `partitionToken()` is the engine token
  and every `brief` request carries it (a successful `briefFor(chunkId)`
  proves the token routed through).
- **INV-2** — `composeBrief(lane)` seeds the user prompt with the full
  `dimensionsActive` list (not just pre-pass hits) and inlines the
  chunk's `sourcePaths` fenced via `BriefDispatch::inlineBodies`.
- **INV-3** — `onAllReportsCollected` writes each verbatim chunk report
  under `.audit_cache/test_audit_<token>/` and calls `synthesize` with
  that reports dir; `lastSynth().reportsCovered` equals the chunk count. The
  writes, prune and synthesis run on a worker thread (ANTS-7320).
- **INV-4** — the composed user prompt is capped at `kPromptCapBytes`
  (200 KiB) with a truncation marker when a chunk's inlined bodies
  exceed it.
- **INV-5** — `performFoldIn()` in `Narrative` mode allocates no IDs
  (`.roadmap-counter` unchanged); in `PerFinding` mode it allocates one
  ID per actionable finding (counter advances by N).
- **INV-6** — a `stale_partition` code from `brief` (post-restart cache
  miss) triggers a `partition` re-run rather than a hard error; collected
  reports are preserved across the re-partition.
- **INV-7** — `loadResume()` reads `{ partition_token,
  collected_chunk_ids }` from `session_memory`; `unreviewedChunkIds()`
  returns only the chunks not already collected.
- **INV-8** — constructing the dialog with an unset/invalid `ai_endpoint`
  leaves dispatch disabled; the dialog constructs without crashing.
- **INV-9** (ANTS-1843) — `prepareDispatch` re-derives the partition
  once up-front, on a worker thread (ANTS-7320), so a stale in-process token
  is refreshed to the deterministic file-set token before the dispatch loop
  enqueues jobs.
- **INV-10** (ANTS-2114) — `prepareDispatch` is the live caller that
  wires resume into the dispatch path: with a persisted collection whose
  `partition_token` matches the freshly-derived token, it re-reads progress
  (no explicit `loadResume()`), enqueues only `unreviewedChunkIds()`, and
  surfaces a "resuming: N of M" status hint.
- **INV-11** (ANTS-2114) — the persisted `partition_token` GATES the
  collected set: a collection stamped with a different token (a changed
  test tree) is ignored, so the run is a full re-audit rather than a
  partial resume against phantom chunk ids. `persistResumeState()` likewise
  unions the prior collection only on a token match, so a second resume of
  an unchanged tree never re-audits the first batch.
- **INV-12** (ANTS-5102) — a collected report survives a re-partition only
  while its chunk still covers the same files. INV-6's same-tree refresh
  keeps every report; when the tree changes, a report whose chunk id now
  names a different file list is dropped, so `performFoldIn()` never files
  findings about files the chunk no longer covers (ANTS-1722 § 4). A token
  change alone cannot tell the two apart, which is why the rule compares the
  chunk's files and not the token.
- **INV-13** (ANTS-5102) — when a round writes its report folder,
  `pruneReportDirs` keeps the newest `kKeepReportDirs` (5) folders under
  `.audit_cache/`, the current round's among them however old it is, and
  deletes the rest. Nothing but a real `test_audit_*` directory is touched.
- **INV-14** (ANTS-5624) — the brief work recovers from a stale token as
  `briefFor` does: it re-partitions and retries once, and the dialog holds
  the new token once the brief is applied.
- **INV-15** (ANTS-6655) — per-finding fold-in reads every chunk's report:
  this session's, and for any other chunk the report file under the
  partition's `.audit_cache/test_audit_<token>/` folder, so a resumed round
  folds in the chunks an earlier session reviewed.
- **INV-16** (ANTS-6655) — a brief that cannot be built fails its lane with
  the engine's code; no request is sent for it.
- **INV-17** (ANTS-7259) — jobs that start on the same stale token
  re-partition once: the first re-partitions, and the rest retry with its
  token and carry no partition of their own to apply.
- **INV-18** (ANTS-7320) — a dimensions edit while the dispatch partition
  runs on its worker wins: the dialog partitions again for the new
  dimensions, then the round goes ahead once.
- **INV-19** (ANTS-7014) — a stopped audit's status counts a chunk as kept when
  its report file is there. Stopped before any answer, it keeps the earlier
  summary, or shows none where no report exists. The next Dispatch sends only
  the chunks it had not reached, also when the stopped audit was a repeat.

Note: the spec names the cache-miss code `stale_token`; the engine
actually returns `stale_partition` — the dialog (and this test) use the
real value.
