# write-code: red-first

Read this when the edit is a fix, a behaviour-preserving change or a
diagnostic, at step 2 of `SKILL.md`'s run path, before the fix edit.

**Red-first on a fix you are implementing is owned by `write-code`, inline, and is not
handed off.** `write-test` authors the test and proves it red *before* the fix
exists; its own description says it does not write the fix. So a fix whose
acceptance criteria demand red-first does it in this loop. **Scope: every fix
implemented in this loop, whichever row selected it.** The boundary is against
`write-test` and does not depend on the edit touching a matcher — a null-guard
fix selected by the *branch on new input* row owes the same red run. **Where
nothing can be made to fail, say so and stop** — the same escape the matcher
row states for a matcher that cannot be invoked. `references/triggers.md`
§ Watching an assertion fail once. Where a real log showed the failure and
no harness can reproduce it, `testing.md` § 1's log-count red applies
instead. **The red is `testing.md` § 1's: a
failure on the test's own assertion.** An import, attribute or fixture error
is not one. Stub past it, or break and restore what the assertion checks
once. **Where the uncommitted fix is one function and other edits share
the tree, copy the file to scratch, splice that function's HEAD version
in, run red, restore the copy, and `cmp` the two.** A stash would
revert the other edits too, and the red run would test a different tree.
It does not fire where HEAD already holds the fix. A fix spanning several
functions splices each. Whether the fix is one function is judgement;
say which route you took. Reported by rusty-psn, 2026-10-12. **Two fixes have their own red run.** A
change meant to preserve behaviour, such as a speed-up, proves itself by a
differential test: old and new give byte-identical output on the same
inputs. The inputs are the ones the path's existing tests feed it, plus any
the edit adds. Output that varies run to run (a timestamp, an address) is
masked before the compare; name each masked field. The expected output comes
from the old code run on those inputs, never recomputed with the new code's
method: a shared method hides the regression with every test green. **So does any edit, feature or fix, routed through a path whose
existing output must stay the same.** Whether an edit runs through such a
path is judgement; say which way you called it. A before/after diff caught a
regression five new tests missed (a project GAME-0223). A diagnostic-only edit's gate is the new line printing in the case
you force. Old code run from a scratch copy must import the copy: Python
puts the current directory first on its path, so a run from the project
imports the working tree (a project, 2026-11-26). Run it from the copy's folder
and check which file loaded.

## A stash in a red/green run

- **A `git stash` in a red/green run must have saved something.**
  Worktrees share one stash list, so a pop after `No local changes to save`
  applies an unrelated stash. `write-test` Route 2 (`references/reconstruct.md`) holds the check. Copying
  the file to scratch and restoring it avoids the list altogether.
