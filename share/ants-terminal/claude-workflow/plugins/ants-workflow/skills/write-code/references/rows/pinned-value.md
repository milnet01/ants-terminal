# write-code Phase 1 row: pinned-value

Read this when the edit matches the trigger below. `SKILL.md` § Phase 1 indexes every row.

## The edit just…

**edited a value whose content something OUTSIDE the files you edited asserts** — a test in another suite, a validator, a schema. **The tell is that the assertion never names the value**: it pins a length, a prefix, a format, or membership of a whitelist of literals

## Check

that every such assertion still holds. **The value's own row will not find it.** The constant row searches the *old value*, which a whitelist of literals or a `len(s) <= 240` never contains; the size-cap row checks the unit and stops. So the check reads as done, and the breach surfaces at someone else's test run

**Two shapes the field found**: an import allowlist, where a test lists the
modules code may import; and a module whose public names a test pins, where
adding a public name breaks it.

## Verb → fallback

`workspace_search` **the identifier — the constant's name, the field's key, the symbol — across the test tree**, never the value. Then open each hit and read what it asserts. **That read is judgement and has no determinate output**, so where no assertion breaks, report that the hits were read and found clean rather than reporting the row clean. **Phase 0 will not have seen it**: `invariant_check` answers which *specs* govern the files you are editing, and this is a test in a feature directory you are not touching. **Scope: a value that crosses out of this edit's files under a name you can search for.** It does not fire on a value only the code this edit wrote consumes, and it is not licence to grep the test tree on every edit. **Where the value crosses out under a name too common to search, the row does not fire — and the run says so.** Same carve-out four of its neighbours state.
