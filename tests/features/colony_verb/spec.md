# colony_verb — feature contract

The contract is
[`docs/specs/ANTS-4908-colony-work-queue.md`](../../../docs/specs/ANTS-4908-colony-work-queue.md).
This test covers its INV-6, through `RemoteControl::cmdColony()` under an
`XdgGuard` sandbox with a hand-made linked worktree. The rules behind each op
are `tests/features/colony_queue/`.
