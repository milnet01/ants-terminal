# Feature: roadmap_log keeps one copy of each shared rule

## Invariants

**INV-1 — one batch cap.** Every roadmap_log batch limit reads
`rcdetail::kRlBatchCap`. Neither `remotecontrol_roadmap_log.cpp` nor
`remotecontrol_roadmap_log_batch.cpp` compares a size with a literal `500`.

**INV-2 — one counter path.** `RoadmapFoldIn::counterPathIn()` is the only
place `.roadmap-counter` is joined to a directory. The two roadmap_log files
hold no `QStringLiteral(".roadmap-counter")`.

**INV-3 — one write-target block.** The two roadmap_log files reach the store
write target only through `writeTargetOrRefusal()`. Neither calls
`roadmapWriteTarget(callerCanonical` or `rcRoadmapSourceRefused(` itself.

**INV-4 — flip's ants-v1 suggestions come from the shared helper.**
`rlFlipMarkdown` passes its ants-v1 matches to `rlFileSuggestions`.

**INV-5 — one list of trailer names.** `RoadmapParse::trailerFields()` holds
them. op:"amend_field" and `lineBeginsTrailerDecl` read it, and
`roadmapparse.cpp` does not spell `"Evidence:"` by hand.

**INV-6 — one taken-id floor.** op:"append" and op:"append_batch" both call
`rlTakenIdFloor()`. The two roadmap_log files call `->allocationFloor(`
and `::corpusHighWater(` once each, inside it.
`RoadmapAllocStoreFloor.Inv7AppendFloorsToTheHighestStoredId` and its
`Inv7AppendBatch…` twin show that both ops pick the same next id when the
store floor is ahead of the file.

## Rationale

A rule copied across the two roadmap_log files let a fix reach one copy and
miss another.

## Test surface

`test_roadmap_log_shared_rules.cpp` reads the source files named above,
located from the test's own path.

## Regression history

- **ANTS-7400:** each copy folded into one. Locked by this spec.
