# write-code Phase 1 row: scanner-reads

Read this when the edit matches the trigger below. `SKILL.md` § Phase 1 indexes every row.

## The edit just…

**added a file a secret or privacy scanner will read once it is TRACKED** — a config, a fixture, a sample `.env`, a capture, a log, a data file. **That list is the class, not a closed set: a file whose CONTENT could carry a secret or personal data.** An ordinary source file is the *created a source file* row, not this one

## Check

**that the scanner can see it, which means staging it first.** `gitleaks` and everything built on `git ls-files` take the *tracked* set, so a brand-new file is invisible to a working-tree run and the first thing that reads it is the pre-push hook or CI — after the edit loop has ended

## Verb → fallback

`git add -N <path>`, then the project's scanner over `git ls-files` (`check-code`'s `gitleaks-pattern.md` has the form). **The check is not "run the scanner" — it is "make the file visible to it, then run it."** Where the project has no scanner, the row does not fire, and the run says so.
