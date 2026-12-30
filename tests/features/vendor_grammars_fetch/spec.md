# Feature: vendor-grammars — a failed fetch changes nothing

Test contract for ANTS-6631. `tools/vendor-grammars.sh` runs `fetch` inside
`$(...)`, where `set -e` is off.

## Invariants under test

- **INV-1** — when the runtime's download fails under `--pin` with an empty
  `sha256`, the script exits non-zero, `third_party/tree-sitter/` is left as
  it was, and no hash is pinned. Before, `fetch` carried on past the failed
  `curl`, `sha256sum` and `tar` and printed a directory, and the script then
  deleted the vendored runtime before the copy failed.
- **INV-2** (control) — a good download replaces the runtime and pins the
  tarball's hash.
- **INV-3 (ANTS-6987)** — when the `jq` rewrite that pins the hash fails
  under `--pin`, the script exits non-zero, names the failure, and leaves
  `third_party/tree-sitter/` as it was. Red before ANTS-6987, which went on
  to replace the runtime. The case puts a stub `jq` on `PATH` that fails
  only that rewrite.
- **INV-4 (ANTS-7051)** — an entry with no `sha256` key, run without
  `--pin`, exits non-zero with "has no sha256; rerun with --pin" and leaves
  `third_party/tree-sitter/` as it was. Red before ANTS-7051, which read the
  missing key as the text `null` and reported a mismatch.
- **INV-5 (ANTS-7326)** — the runtime's and the grammars' tarballs download
  at the same time, before any is checked or copied; the run still pins
  each hash and copies each grammar. The stub `curl` takes half a second
  per download and records an overlap. Red before ANTS-7326, which
  downloaded each in turn.
- **INV-6 (ANTS-5751)** — an entry with `keep_layout` is copied to its
  repository paths under `<lang>/`, its `extra` files included, so its
  scanner includes its own repository's header and the header another grammar
  put beside the grammars is untouched.
- **INV-7 (ANTS-5794)** — an entry with `asset` downloads that file of its
  `tag`'s release, not the commit's tarball, and an archive with no top
  directory is unpacked too.

## Test plan

`test_vendor_grammars_fetch.sh` runs a copy of the real script in a
throwaway tree, with a stub `curl` first on `PATH`: it fails as a 404 does,
or copies a tarball the test built. Nothing is fetched and the repo's own
`third_party/` is never touched. Red before ANTS-6631 on INV-1's
runtime-kept check. The no-hash check does not tell old from new code: the
old script pinned an empty hash over an empty one.

Not covered: a failure in the grammar loop, whose `parser.c` check already
stops before it deletes anything.

The suite exits 77 (skipped) when jq, sha256sum or tar is missing.

Label: `features;fast`.
