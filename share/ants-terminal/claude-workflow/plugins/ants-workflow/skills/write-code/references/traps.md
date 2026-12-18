# write-code: verb and command traps, on demand

Read this before calling `apply_edits`, `find_sources`, `build_target_for` or
`ctest`, at step 2 or step 4 of `SKILL.md`'s run path. It continues
`SKILL.md` § Verb and command traps, whose labels cover it.

## `apply_edits`

**Its keys are `old`/`new`, with
`path` on each edit or once at the top level.** `old_string`/`new_string` and
`old_text`/`new_text` are accepted aliases.
**The payload crosses a JSON boundary, so a large multi-line literal carrying
embedded quotes is the shape that breaks.** Writing that file from a short
script instead is a fine fallback, not a failure of the batch rule. **That
reassurance is a cost rule and `references/rationale.md` § Run housekeeping
declares it** — the fallback
lands the same file either way. 

  **`InputValidationError` / unparseable JSON from `apply_edits` is a
  DIFFERENT failure and has a different answer.** The payload crosses a JSON
  boundary, so a large multi-line literal carrying embedded quotes breaks the
  call however the keys are spelled — do not go looking for a wrong argument
  name. **Write that file from a short script instead**; the `apply_edits` section earlier in this file, reached from `SKILL.md` Phase 1's *Three call sites to update?* line, owns the rule and calls the fallback fine rather than a failure.
  Repeated in the trap list because that is where a run lands when it happens. **This
  paragraph and that `apply_edits` section are a cost rule**: the call has already refused
  loudly, and what they buy is the cycle otherwise spent hunting a wrong
  argument name.  

## `find_sources`, `ctest` and `build_target_for`

- **`find_sources` is C/C++ only, and it is not a call-site verb.** It ranks
  free-text *topics* to source files. On Python, JS or Go it returns
  `files_count: 0` with `files_scanned: 0` — verified 2026-08-22 on a project,
  where it also returned a `hint` naming the limit and the remedy, so the
  silence announces itself now and did not in 2026-08-14. Use
  `workspace_search` or `codebase_index` for a topic there. **It says nothing
  about call sites in any language, and no conclusion about them may be drawn
  from it** — `find_caller` is the call-site verb and it covers C++, Python,
  Lua and shell (`files_scanned: 161` on that same Python project).
- **`ctest -R` filters test *names*, not build targets — so check the matched
  *count* against the number you expected.** **State both numbers** — a compared
  count and an unread one are otherwise the same report. A pattern that misses your tests
  still runs every other test whose name it happens to match and reports "100%
  tests passed": a green run of nothing you wrote. **The count is the tell, and
  it is almost never zero** — a plausible-looking small number is the usual
  shape, which is why "did it run at all?" reads as answered. 
  `ctest -N -R <pattern>` lists what a pattern would run without running it.
- **Zero matched is a different bug: it usually means your test was never
  compiled in.**  **`Edit` succeeding says the file
  changed, not that the build learnt about it.** Re-run the configure step
  before believing a count of zero, and treat the same gap as live for any
  manifest a generator reads. **And settle which target owns the file before
  rebuilding** — `build_target_for`, because the mapping is not guessable from
  the path. `found: false` on a test source you just added *is* the
  never-compiled-in case, so read that field after adding one; for a gtest
  source the same call returns the `ctest -R` filter its suites imply, which is
  the pattern the count trap above turns on. Rebuilding the wrong bundle leaves
  the count at zero and reads as the same defect. 
