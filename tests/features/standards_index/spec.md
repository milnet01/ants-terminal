# Feature: the standards index names every standard

Test contract for ANTS-6060. `tools/check-standards-index.sh` fails when a
file under `docs/standards/` has no link in `docs/standards/README.md`.

## Invariants under test

- **INV-1** — a standard counts as indexed only when the index links to its
  path relative to `docs/standards/`. A name that is part of another linked
  name (`errors.md` in `mcp-errors.md`, `python.md` in
  `languages/python.md`) does not count.
- **INV-2** — only the top `README.md` is left out; a nested one is a standard.

## Test plan

`test_standards_index.sh` runs the real script in a throwaway git repo.

Label: `features;fast`.
