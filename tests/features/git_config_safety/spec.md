# Git config safety — feature spec (ANTS-8008)

## Contract

A repository's own `.git/config` can name programs that git runs while only
reading. The terminal runs git in each directory a tab enters, so entering an
unpacked archive must not run what its config names. `HostExec::start`
guards every git launch through `src/gitsafety.h`.

## Invariants

**INV-1 — A read-only git call runs no program the repository names.** Covered:
`core.fsmonitor`, a filter's `clean` and `process`, `diff.external`, a diff
driver's `command` and `textconv`, `gpg.program` through
`log.showSignature`, and a `post-index-change` hook, from the hooks folder
or from `hook.<name>.command`, and the command that fetches a partial
clone's missing object. Each is planted in a throwaway repository. A plain git call runs it, and the same call through
`HostExec::start` does not.

**INV-2 — Nor does a submodule's config.** The submodule's own monitor and
filter stay unrun when the outer repository is read, and so do its diff
drivers when it sits at another commit. The cost: a submodule with only
uncommitted changes no longer shows as changed.

**INV-3 — A filter in the user's global config still runs.** git-lfs is one.
The cost: a filter set up for one repository only, as `git lfs install
--local` does, is off in the terminal's own views, where its files can show
as changed.

**INV-4 — The arguments keep their meaning.** The added switches go right after
the subcommand, past git's own options, so a caller's switch wins. Other
subcommands are unchanged.

**INV-5 — No source file starts git any other way.** A scrape of `src/` finds
no `QProcess::start` with a bare `"git"`.

**INV-6 — No answer means no git.** The filters and configured hooks come from
a lookup in the launched process. When it fails, git does not run, and the
caller sees a failed git call. No caller waits for the lookup.

**INV-7 — Nor does keeping or restoring a copy of the files (ANTS-5171).** With
each threat of INV-1 planted, taking a copy, listing, going back, putting back
and pruning run none of them.

## Not covered

The user's own git commands in the shell, which are theirs to run. The
programs the terminal's audit starts through `bash`.

## Reload

ants-mcpd: rebuild, then `/mcp`. The terminal's own git calls need a
terminal restart: the code runs in its process.
