# write-code Phase 1 row: source-file

Read this when the edit matches the trigger below. `SKILL.md` § Phase 1 indexes every row.

## The edit just…

created a source file

## Check

it is listed in every manifest that enumerates source files: the build, and any review or ownership partition

`__init__.py` counts only for a public module.

## Verb → fallback

grep `CMakeLists.txt` / `pyproject.toml` / `__init__.py`, and `CODEOWNERS` / `.indie-review/partition.json` where they exist, for the filename. Ants Terminal's push gate failed on a new file its review partition did not list (2026-09-28)
