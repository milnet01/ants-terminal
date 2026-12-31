# Turn snapshot — feature spec (ANTS-5171)

Contract: [`docs/specs/ANTS-5171-undo-claude-step.md`](../../../docs/specs/ANTS-5171-undo-claude-step.md).
These tests cover its INV-1 to INV-7 and INV-10 to INV-14 on throwaway
projects with real git. Each project's folder name holds a space, a colon and a
quote, which git reads specially in the paths it is given.

Beyond the invariants:

- a project that runs out of time three times in a row is left alone for an hour;
- a folder outside a work tree, a bare repository, a sparse checkout and a
  helper's prompt give no snapshot;
- a file and a folder have the bits they had, also where the umask makes every file 664;
- a file that was never copied, or that has grown too big since, is listed with the reason;
- git settings that hide a change, and a copy of the index cut short, lose nothing;
- a folder that became a link comes back;
- a file that is ignored since a restore does not stop putting that restore back;
- a store with nothing newer than a week is deleted.

INV-8 is in `tests/features/hook_pack`, INV-9 in
`tests/features/git_config_safety`.
