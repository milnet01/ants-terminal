# git_state_truncation — a capped git read says so

Feature contract for the ANTS-5098 finding that `git_state`'s `status` and
`diff` (numstat) branches ignore `GitWrap::Result::stdoutTruncated`.

`GitWrap::run` caps git's stdout at `GitWrap::kStdoutCapBytes`. Past it, a
large repository's file list and totals came back incomplete and unmarked,
and the last line could be a path cut mid-name. The `diff` hunks branch
already set `truncated` (ANTS-1839).

## What this locks

- **INV-1** — `op:"status"` on output past the cap sets `truncated:true`, and
  every `files[].path` is a whole path git reported. The cut last line is
  dropped, never emitted as a path.
- **INV-2** — `op:"diff"` with numstat (no `hunks`) does the same, and its
  `totals.files` counts only the whole lines kept.
- **INV-3** (ANTS-6167) — `op:"log"` cut off at the wall budget refuses
  `git_failed` with a `hint` string naming `path`, the argument that narrows
  the walk.
- **INV-4** (ANTS-6835) — `op:"rename_sweep"` cut off at the wall budget
  answers `ok:true` with `timed_out:true`, `truncated:true` and a `hint`
  naming `path`. Its `hits` are the whole hits git printed before it was
  stopped; a hit cut mid-line is dropped.
- **INV-5** (ANTS-7202) — `op:"log"` takes `limit` as another name for `n`;
  the two sent together refuse `bad_op_combo`, naming both in `supplied`.
- **INV-6** (ANTS-8092) — `diff` and `log` with `stat` give a renamed file's new
  path, with `old_path` beside it, and a name with accents or quotes as it is on
  disk.
- **INV-7** (ANTS-8092) — `op:"log"` without `stat` cut at the cap sets
  `truncated:true` and leaves out the commit it was cut in.
- **INV-8** (ANTS-8094) — `op:"status"` names the branch of a repository with no
  commits, counts `ahead` and `behind` whatever `status.aheadBehind` says, and
  sets `upstream_gone:true` when the branch's upstream no longer exists.
- **INV-9** (ANTS-8094) — a `path` that is not text, a `paths` that is not an
  array, or an entry of it that is empty or not text refuses `bad_args`.

## Test

`test_git_state_truncation.cpp` builds one temporary repository with enough
long-named files that both reads pass the cap: `status` while they are
untracked, then `diff` with `staged:true` after `git add`. INV-3 and INV-4
put a stand-in `git` first on `PATH` that stalls on `log` or `grep` and
passes every other call to the real git. For INV-4 it first prints one whole
hit and half of a second. The stall always outlasts the budget, so neither
case depends on how fast the machine is.
