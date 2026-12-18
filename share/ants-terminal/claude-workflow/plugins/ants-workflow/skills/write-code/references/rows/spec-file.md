# write-code Phase 1 row: spec-file

Read this when the edit matches the trigger below. `SKILL.md` § Phase 1 indexes every row.

## The edit just…

edited a file a spec names

## Check

**the invariants this change bears on** still hold, and their `*Test:*` clauses still describe reality

## Verb → fallback

`spec_query` → grep the spec. **Scope: the invariants whose subject this edit touched, not every `INV-N` the spec carries** — auditing a whole spec is a sweep, the same line Phase 0 draws three times. Where you cannot tell whether one bears on the change, treat it as in scope; that is the cheap direction. **The row is two halves: fetching the invariant and re-reading its `*Test:*` clause against the tree is mechanical; whether the invariant still HOLDS is judgement, and the verb decides nothing about it.** Report them separately, so a fetched-but-unjudged invariant is not read as a checked one
