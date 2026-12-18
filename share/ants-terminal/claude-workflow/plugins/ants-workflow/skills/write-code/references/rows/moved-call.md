# write-code Phase 1 row: moved-call

Read this when the edit matches the trigger below. `SKILL.md` § Phase 1 indexes every row.

## The edit just…

moved or reordered a call — an initialisation, a registration, a hook install

## Check

what depended on the old position

## Verb → fallback

`workspace_search` the callee name **if it is distinctive**; a common one (`init`, `run`, `setup`) returns noise, and there the check is to read the callee's own file for order dependence instead — **that read is judgement and has no determinate output, so where it finds no order dependence, report that the read was done and found none** rather than reporting the row clean; check for source-scrape tests naming the **enclosing** function. **Only where that name is distinctive** — a common one makes the search unrunnable exactly as the callee's does, **the row's scrape half does not fire there, and the run says so**. **The scrape half also fires when the moved call is a hand-written path-containment check**, and only then: a project with a shared path validator usually has a scrape test forbidding the inline form
