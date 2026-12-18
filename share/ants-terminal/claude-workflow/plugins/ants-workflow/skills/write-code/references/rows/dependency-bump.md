# write-code Phase 1 row: dependency-bump

Read this when the edit matches the trigger below. `SKILL.md` § Phase 1 indexes every row.

## The edit just…

**bumped a dependency's version** — a library, a runtime, an action, a base image

## Check

**the call sites of the thing you bumped.** `dependencies.md` § 6 requires the bump and the caller-side refresh to ship together. Nothing else checks the second half. **That sentence is upkeep, not a purpose rule** — it defends the row to a future editor and selects no step. `check-dependencies` reports versions and explicitly refuses it. A green build only proves the old calls still *compile*, not that they still mean the same thing

## Verb → fallback

Read the release notes or changelog **for the version range you crossed**, not just the newest entry. Then `find_caller` / `workspace_search` each symbol of that dependency your code actually uses. Check each one against what you read. **Scope, and it is the whole of it: the dependency this edit bumped, and the call sites of the API it names.** Not every dependency in the manifest. Not every call site in the project. A pin you merely walked past is `check-dependencies`'s (§ Scope). **What is mechanical is the reading**: did you open the notes for that range, and did you visit each call site. **Whether the code is still correct under the new version is judgement.** No tool decides it — a renamed argument and a changed default look identical from the call site. **Where the range has no notes, say so.** That is a real answer, and better than implying you checked.  `references/triggers.md` § CI workflows carries the GitHub-Actions case, which is this row applied to `uses:`
