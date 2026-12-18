# write-code Phase 1 row: yaml

Read this when the edit matches the trigger below. `SKILL.md` § Phase 1 indexes every row.

## The edit just…

edited a CI workflow or any YAML

## Check

**what this edit wrote**: it parses, the `run:` blocks you touched are clean, the `needs:`/artifact/secret/matrix names you wrote resolve to something defined

## Verb → fallback

`yamllint` **necessarily runs whole-file**, so only its findings on lines this edit wrote are acted on here. The rest of a *workflow* file is `check-code`'s (§ Scope); the rest of a **non-workflow** YAML file is `check-code`'s too, since 2026-08-18 (CFG-0132) gave it a step-2 signal row for `*.yml` / `*.yaml` outside `.github/workflows/`. `shellcheck` each `run:` block you wrote — `command -v` each first (`SKILL.md` § Verb and command traps, the three silences). Absent: `python -c 'import yaml,sys;yaml.safe_load(open(sys.argv[1]))'` parses it at least. Say in the report which checks ran. **Duplicate keys are the one exception to that boundary**, and the quiet one: seeing the collision means seeing a key this edit did not write, so act on it anyway, where one colliding key is this edit's. YAML keeps the last, so a second `env:` or `with:` silently discards the first. **The workflow-security pass and the whole-file lint are `check-code`'s** (§ Scope) — `actionlint` and `zizmor` are not run here
