# colony_spawn — feature contract

The contract is
[`docs/specs/ANTS-4909-colony-spawn.md`](../../../docs/specs/ANTS-4909-colony-spawn.md).
This test covers its INV-1 to INV-5, each case named after its invariant. The
folders a running terminal gathers, the refusal of a worker caller and INV-6 are
`tests/features/colony_spawn_tab/`.

Each case calls `ColonySpawn::plan()` against a store file and git worktrees
inside a `QTemporaryDir`, with the tab folders passed in. INV-2 runs the line in a
real `sh`, where a stand-in `claude` prints the arguments it was given.
