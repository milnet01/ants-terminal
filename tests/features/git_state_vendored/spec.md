# git_state_vendored — ANTS-7160 conformance

`git_state op:"rename_sweep"` over the whole tree skips the files the
repository's `.gitattributes` marks `linguist-vendored`, and says it did.
Most of this repository's tracked bytes are vendored parsers under
`third_party/`, so a whole-tree sweep spent most of its time there.

## Invariants covered

- **VEN-1 (skipped by default)** — with no `path`, `paths` or
  `include_vendored`, a sweep returns no hit in a vendored file. The reply
  carries `vendored_skipped:true` and a `vendored_hint` naming
  `include_vendored`.
- **VEN-2 (asked for)** — `include_vendored:true` searches vendored files
  too, and the reply carries no `vendored_skipped`.
- **VEN-3 (named paths)** — a sweep given `path` or `paths` searches what
  it names, vendored or not, and carries no `vendored_skipped`.
- **VEN-4 (nothing vendored)** — in a repository whose `.gitattributes`
  marks nothing `linguist-vendored`, the reply carries no
  `vendored_skipped`.

Each case builds a throwaway repository and calls `RemoteControl::cmdGitState`.
