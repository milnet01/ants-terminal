# Feature: check-line-citations — a commit adds no new `path:line` citation

Test contract for ANTS-3647. `tools/check-line-citations.sh` refuses a
staged change to `docs/specs/` or `docs/standards/` that adds a
`path:line` citation the committed copy does not already hold. It runs from
`tools/hooks/pre-commit`. Existing citations stay until the spec is next
edited, when they move to symbol references
(`docs/standards/documentation.md` § 1.7).

## Invariants under test

- **INV-1** — a new `path:line` citation staged in a spec exits 1 and names
  the file and the citation.
- **INV-2** — a citation the committed copy already holds passes, even when
  the edit moves it to another line.
- **INV-3** — changing an existing citation's line number counts as new and
  exits 1.
- **INV-4** — a `path::symbol` citation passes.
- **INV-5** — citations inside a `doc-examples` region or a `MIRROR`
  region pass; one after those regions still fails.
- **INV-6** — a file outside `docs/specs/` and `docs/standards/` is not
  checked.
- **INV-7** — a newly added spec is checked in full.

## Test plan

`test_check_line_citations.sh` builds a throwaway git repository, commits a
spec holding one citation, stages each case and runs the real script there.
Each run is capped at 10 s. Red before ANTS-3647: the script did not exist.

The suite exits 77 (skipped) when git is missing.

Label: `features;fast`.
