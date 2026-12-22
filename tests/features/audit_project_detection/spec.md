# Feature: the Project Audit window recognises Python and shell projects (ANTS-8020)

## Contract

- **INV-1.** A project is Python when it holds `pyproject.toml`, `setup.py`
  or `setup.cfg`, or a package folder (one with `__init__.py`) at most two
  levels down, or a Python file in its top folder, `src/`, `tools/` or
  `scripts/`.
- **INV-2.** It is Shell when one of those four folders holds a shell script.
- **INV-3.** A package under a folder project walks skip
  (`walkrules::skippedDir`) or a symlink counts for nothing.

## Test

`test_audit_project_detection.cpp` opens the window on a scratch project and
reads its "Detected:" line.
