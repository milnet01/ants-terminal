# Review Changes — quoted paths and probe rounds (ANTS-6620)

The Review Changes dialog (`src/diffviewer.cpp`) runs six git probes per
refresh round and renders their output.

## Invariants

- **INV-1** — a path `git status --short` prints in C quotes (one holding a
  space) or with octal escapes (a non-ASCII one) is read as the real path. An
  untracked file with such a name shows its content under New files, not
  `(unreadable)`, and a modified tracked one gets its `(N lines)` suffix.
- **INV-2** — a new round cancels the round still running. After the dialog
  opens and Refresh is clicked twice before any probe is reaped, one
  `git status` probe is running, not three.
- **INV-3** (ANTS-6983) — opened in a subfolder of the repository, a modified
  file inside it and one outside it each link from Status to their diff hunk,
  and an untracked file in it still shows its content under New files.
- **INV-4** (ANTS-6983) — a path holding ` b/` (`x b/y.txt`) is keyed by its
  whole name, so it links from Status and the diffstat to its hunk.

## Test

`test_review_changes_probe_rounds.cpp`: a real git repository in a temporary
directory and a real `diffviewer::show()`, headless.
