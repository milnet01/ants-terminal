# write-test — Routes 2 and 3: reconstructing the broken state

Read at `SKILL.md` Step 3, where Step 1 settled Route 2 or Route 3.

**Route 2 — the fix is uncommitted in the working tree.** Revert it, rebuild,
run red, restore, rebuild, run green:

```bash
git stash push --include-untracked -- <the fixed files>
<build> && <run the new test>          # MUST fail; capture the output
git stash pop
<build> && <run the new test>          # MUST pass again
```

**Keep `--include-untracked`.** Without it, a fix that added a file makes the
stash fail.

**If `git stash push` prints `No local changes to save`, stop and do not
pop.** It saved nothing, and worktrees share one stash list, so the pop
applies someone else's stash. Copy the files to scratch and restore them
instead.

**Before stashing, check the test is not among the files you are about to
stash.** Where the project puts a test inside the file it tests — Rust's inline
`#[cfg(test)]` module is the common case — the stash takes the test away with
the fix, and Step 4's zero-tests row then fires on a test that was never there.
Compare the test paths Step 2's agent reported against the paths you are about
to stash. **They overlap → neither Route 2 nor Route 3 can produce this red
run**: Route 3 copies that file into the old worktree and carries the fix in
with the test. Stop, take Route 4, and report under Step 5 that the
reconstruction was unavailable and which shape made it so.

**Rebuild on both sides.** A stale binary reports the previous build's verdict,
so an unbuilt revert produces a *green* red run — the worst outcome available
here, because it looks like the proof it is the absence of.

**A green revert is not always a stale build, and the second cause is worse.**
The test can be freshly built against genuinely reverted code and still pass,
because its path never reaches the fix — it exercises a caller that short-cuts
the defective function, a cached value, or a branch the defect does not sit
on. **A reconstructed broken state proves red only if the test's path crosses
the change.** So on a green run, before suspecting the build, name the line the
test executes that the reconstruction changed. Cannot name one → the test does
not lock the behaviour, and rewriting it is the work, not re-running it: send
it back to Step 2.
**This covers Route 3's worktree as well as Route 2's revert** — a tree built
at a buggy SHA has the identical exposure, and the rule was written inside
Route 2 only because that is where it was first hit.

**Never `git checkout <sha> -- <files>`.** It silently overwrites unstaged
edits in those files, and the edits it destroys are the user's, not yours.
**Confirmed by running it, 2026-08-22**: against a file holding an uncommitted
edit, `git checkout HEAD -- f.txt` replaced it with the committed content, no
prompt and no message. The rule is exactly as strong as it reads.

**Route 2 is destructive and it is this skill's, not a subagent's.** Between
the stash and the pop the user's fix exists only in the stash. A run that dies
in that window leaves them a tree that looks like they lost their work, and an
orchestrator that dispatched the stash cannot restore what it did not perform.
Restore before doing anything else, and confirm the restore by re-running
green.

**Route 3 — a buggy SHA.** A worktree, so the live tree is never touched. Trap
the cleanup so a failed build does not leak the worktree:

```bash
WT=<scratch>/<repo folder>/pre-fix-<sha>
git worktree add "$WT" <buggy-sha>
trap 'git worktree remove --force "$WT" 2>/dev/null' EXIT
(cd "$WT" && <build>)                                       # baseline, nothing copied
cp -r tests/features/<name>/ "$WT/tests/features/<name>/"   # one example shape
(cd "$WT" && <build> && <run the new test>)
```

**Run every step from inside `$WT`, as above.** `python -c` and `python -m`
put the current folder first on the import path, ahead of `PYTHONPATH`. A
script puts its own folder first. So a run from the live tree imports the live
code, and the red run comes back green. `python -P` drops that entry.

**The baseline build comes first, and nothing is copied in for it.** Today's
build wiring need not build a tree at the buggy SHA at all, and Step 4 then
reads the compile error as row 2 — *Step 2's output is wrong* — and sends a
correct test back to be rewritten. **Baseline fails → the reconstruction is
unavailable, not the test**: take Route 4 and report it. Baseline passes → copy
the test and the wiring in, and a build failure after that is the copy's.

**Copy the paths Step 2's agent reported, whatever their shape.** The
`tests/features/<name>/` line above is one example, not the form. `SKILL.md` § Scope
widened past the feature-directory shape deliberately, so a unit-level
regression test can sit anywhere the project's pattern puts it — and the build
wiring the agent changed has to be copied too. A copy written only for the
feature directory copies nothing on those runs, and a worktree missing the test
produces a green "red" run.

**A lighter Route 3, where the code under test is one interpreted script and
the test reads that script's path from the environment:** write the old
version to scratch with `git show <buggy-sha>:<path>`, and point the test at
it through that variable. No worktree and no build. The live tree is never
touched.