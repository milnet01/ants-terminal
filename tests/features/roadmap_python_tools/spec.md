# Feature: the roadmap Python tools follow the app's rules

The `tools/roadmap-*.py` scripts check, outside the app, what
`roadmap_migrate` reads.

## Invariants under test

- **INV-1** — the slug oracle keeps a letter whose lowercase is two code
  points (U+0130), as `QChar::toLower()` does, so the heading is slugged
  (ANTS-6063).
- **INV-2** — the import check reads a `Kind:` value up to its period
  (ANTS-6064).
- **INV-3** — it reads a bullet whose id prefix starts with a digit and holds a
  letter (ANTS-6065).
- **INV-4** — only `N.M.md` and `P<phase>.md` under `docs/roadmap/` are
  archives, for the import check and the conformance report (ANTS-6068).
- **INV-5** — the default store follows `XDG_DATA_HOME` (ANTS-6069).

## Test plan

`test_roadmap_python_tools.sh` runs the real scripts over throwaway fixtures
and a throwaway store.

Label: `features;fast`.
