# write-code Phase 1 row: doc-claim

Read this when the edit matches the trigger below. `SKILL.md` § Phase 1 indexes every row.

## The edit just…

**made a document's claim false** — you changed a name, default, flag, path, return shape or step order that some document states

## Check

**the documents that state it**, not the ones near it. **Fetching them is mechanical; whether each claim is now false is judgement — report the two separately, so a fetched-but-unjudged document is not read as a checked one.** A doc this edit falsifies is this edit's blast radius, exactly as a call site is

## Verb → fallback

`cited_by {anchors:[the names this edit changed], scope:[docs dir, README.md, CLAUDE.md]}` — one call for the whole set, and `anchors_unmatched` is the cheap half: *nothing cites this* is an answer. **The anchor route reaches name changes only**: for a changed value or order, say how documents were found, or that they were not. Where the change has a spec, read its own affected-documents list first. **Scope: a document this edit MAKES false. Forbidden on one that was already stale** — that is `/debt-sweep`, and a rule firing on what was already there is a sweep with an edit as its trigger (§ Scope).
