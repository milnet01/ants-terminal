# colony_queue — feature contract

The contract is
[`docs/specs/ANTS-4908-colony-work-queue.md`](../../../docs/specs/ANTS-4908-colony-work-queue.md).
This test covers its INV-1 to INV-5 and INV-7 to INV-11, each case named after
its invariant, plus the claim order and the state moves of its § 2.3. INV-6 is
`tests/features/colony_verb/`.

Each case drives `ColonyQueue` and `RoadmapStore` against a store file inside a
`QTemporaryDir`, with the time passed in.
