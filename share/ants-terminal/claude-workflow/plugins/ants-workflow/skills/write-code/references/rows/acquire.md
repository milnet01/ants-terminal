# write-code Phase 1 row: acquire

Read this when the edit matches the trigger below. `SKILL.md` § Phase 1 indexes every row.

## The edit just…

added alloc / open / lock

## Check

released on **every** return path, early returns included. **The fetch is mechanical and the release check is judgement with no determinate output**: say the function was read and what was concluded, because a leaked early return and a clean row look identical

## Verb → fallback

`read_region` the whole function
