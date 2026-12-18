# write-code Phase 1 row: names-string

Read this when the edit matches the trigger below. `SKILL.md` § Phase 1 indexes every row.

## The edit just…

touched a string that *names* something — signal, config key, CLI flag, `:/resource/path`, translation id, JSON key, CI step or job name

## Check

the other end of the string — **however it is cased there**

## Verb → fallback

`workspace_search` the literal `case:"insensitive"`, `files_only:true`. A consumer rarely compares the string as you wrote it. Search a distinctive substring, not the whole phrase, when the other end concatenates. **Only where the literal is distinctive** — a translation id of `"Save"` or a key named `"id"` makes the search unrunnable exactly as a bare small integer does, **the row does not fire there, and the run says so**. Same carve-out four of its neighbours state; it was stated only in `references/triggers.md`, which is read once per project rather than per edit. `references/triggers.md` § String-coupled references holds the twelve shapes
