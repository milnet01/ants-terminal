# write-code Phase 1 row: extracted-region

Read this when the edit matches the trigger below. `SKILL.md` § Phase 1 indexes every row.

## The edit just…

added a declaration inside a region another file extracts

## Check

**The deliberate case has no red build at all: adding a declaration *inside* a
region another file extracts. Scope: this edit added a declaration inside a
region carrying an extraction marker** — a fenced `EXTRACTED` block, a
generated-binding comment, a docs-include marker. **Forbidden from firing as a
search**: hunting the repo for an extractor on every edit is the sweep § Scope
excludes. The extraction picks it up automatically; what
the extracting harness then re-exports (a `return {…}` list, an `__all__`) is
hand-written a level up, shares no token with what you added, and does not.
**Open the extractor.** **Where the re-export list already covers the new name
that read has no determinate output — say that you opened it and what it
covers**, or it is indistinguishable from skipping it. 
