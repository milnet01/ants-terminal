# write-code Phase 1 row: duplicate-guard

Read this when the edit matches the trigger below. `SKILL.md` § Phase 1 indexes every row.

## The edit just…

added a **runtime guard for a condition something else already checks** — a verifier, a static analysis, a test assertion

## Check

whether the existing check still **reaches** its assertion, and what the call site does now. Two consequences, neither visible in the diff: the older checker's loop or branch goes partly dead, and a call that used to **return** now **raises**

## Verb → fallback

read the existing checker's control flow with the guard in place — does its assertion still execute, or does your raise pre-empt it? **That read is judgement and has no determinate output**, so where it finds the assertion still reachable, report that the read was done and what it found rather than reporting the row clean. Then check every call site for the new failure mode: a caller written against a return value has no handler for an exception. **That check is judgement too**: name the call sites read and what was concluded.
