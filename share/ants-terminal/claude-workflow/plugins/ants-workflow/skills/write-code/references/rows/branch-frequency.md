# write-code Phase 1 row: branch-frequency

Read this when the edit matches the trigger below. `SKILL.md` § Phase 1 indexes every row.

## The edit just…

**flipped how often a branch runs** — killed a fallback, changed a default so one side of a guard can no longer happen, made a rare case the common one

## Check

the expression on the *other* side of the condition, which just became dead or just became load-bearing. Nothing catches this: the symbols are all still referenced, so Phase 2's orphan step is silent, and both readings compile

## Verb → fallback

Name both sides. Say which one runs now. A fallback that can no longer fire (`\|\| 1` where the value is now always set) is dead code wearing defensive clothing. Delete it; do not leave it reading as a live guard. A case that was the exception and is now the norm needs the styling, empty state or error path nobody wrote for it while it was rare — **a second obligation, and it is judgement: no tool lists what nobody wrote.**
