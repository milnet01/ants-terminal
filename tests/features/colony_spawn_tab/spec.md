# colony_spawn_tab — feature contract

The contract is
[`docs/specs/ANTS-4909-colony-spawn.md`](../../../docs/specs/ANTS-4909-colony-spawn.md).
This test covers what needs a real window: the folders INV-4 counts, INV-5's
refusal of a worker caller, and INV-6. The rules themselves are
`tests/features/colony_spawn/`.

It builds an offscreen `MainWindow` with its home, configuration, data and
runtime folders in a `QTemporaryDir`, and calls
`RemoteControl::cmdColonySpawn()`. A stand-in `claude` on the shell's path
records what it was started with.
