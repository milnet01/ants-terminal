# version_bump — feature contract (ANTS-1108 phase 2)

`version_check` says whether every file `.claude/bump.json` lists holds the same
version. `version_bump` changes it. The decision is
[ADR-0006](../../../docs/decisions/0006-workflow-window.md).

**Reload.** `ants-mcpd` serves it, so a rebuilt one has it on the next reconnect.
It holds no state and has nothing to stop.

## Invariants

| INV | Statement |
|---|---|
| INV-1 | Each `files[]` entry's `pattern` becomes its `replace`, with `{OLD}`, `{NEW}` and `{TODAY}` filled. Several entries may name one file, by any path or link, and `replace_all` changes each place. Every entry is applied to the file as it was; two that change the same text refuse `bad_recipe`. `files[]` lists only what changed. Every other byte, and the file's permissions, stay. *Tests:* `McpVersionBump.ChangesEveryListedPlace`, `.EntriesWorkOnTheFileAsItWas` |
| INV-2 | All files change or none does. A file that does not hold today's version, a pattern matching no place, and one matching two without `replace_all` refuse `out_of_step` before anything is written. A file that cannot be written refuses `write_failed` and the changed ones are put back; one that cannot be is named in `left_changed`. A kill between two files is not covered. *Tests:* `McpVersionBump.AllOrNothing`, `.PutsBackWhatItChanged` |
| INV-3 | A version that is not three numbers refuses `bad_args`; one that is not newer refuses `not_newer`. An early version, such as `1.2.3-rc.1` or `1.2.3rc1`, is not `1.2.3`; a source holding one refuses `version_unreadable`. *Test:* `McpVersionBump.OnlyForward` |
| INV-4 | `source_not_listed` where the entries leave `version_source` as it was; `no_recipe` without a recipe; `bad_recipe` for an entry with no `replace`, or one that takes `{OLD}` out and puts no `{NEW}` in. *Test:* `McpVersionBump.RefusesWhatItCannotFinish` |
| INV-5 | `dry_run` gives the same reply and writes nothing. `todos` come back with `{NEW}` and `{TODAY}` filled, `post_check` as it stands, and neither is run. *Test:* `McpVersionBump.DryRunAndTodos` |
| INV-6 | Nothing outside the project is changed, by `..` or a link. An entry inside a `.git` folder refuses `bad_recipe`. *Tests:* `McpVersionBump.WritesNothingOutsideRoot`, `.LeavesGitsFolderAlone` |
| INV-7 | The verb is registered and declared, with `caller_cwd` required, and its handler reaches the engine. A `dry_run` that is not true or false refuses `bad_args`. *Test:* `McpVersionBump.VerbIsWired` |
