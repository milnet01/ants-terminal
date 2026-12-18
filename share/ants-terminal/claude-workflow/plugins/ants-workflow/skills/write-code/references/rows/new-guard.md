# write-code Phase 1 row: new-guard

Read this when the edit matches the trigger below. `SKILL.md` § Phase 1 indexes every row.

## The edit just…

**added a guard or precondition to a function existing tests already call** — a validation, a refusal, an early return on input it used to accept

## Check

**what the existing fixtures actually feed it**, before running anything. The suite tells you *that* your guard rejected a fixture; it does not tell you your assumption about the input population was wrong, and those are different repairs

## Verb → fallback

Find the function's callers in the test tree (`find_caller`, else `workspace_search` the function name across it) and read **the values they pass**. **That read is judgement with no determinate output** — say what you read and what you concluded. A guard whose refusal is correct for production input can still be wrong about what the fixtures were built to exercise.  **Scope: a guard this edit ADDS in front of code existing tests reach.** It does not fire on a guard in new code nothing calls yet, and it is not licence to read the test tree on every edit
