# Small edits — the short path

> **Purpose — so that a small edit gets the checks that fit it, without paying
> to load a whole skill.**

**It fits an edit to existing text of about 30 lines or fewer, in one file,
in one source file and its tests, or in a header and its source file.** The
figure is a guess. **A fix may add one new test file for itself**; check that
the build or test list names it. **It does not fit:** any other new file,
a rename, a changed signature, a new or changed rule, or a spec, plan or
standard. **One exception: a spec amendment of a few lines fits where it adds no
invariant or count, and no test contract but ones whose tests are already
written and passing, or written in this commit and seen red then green**. In doubt, or once the edit outgrows this, load the skill. Nothing
checks this choice.

## Code

1. **Read the code beside it**, and what else uses the same value, key or path.
2. **`invariant_check` on the file.** The change alters or adds something a
   spec states: load `write-code`. It keeps every hit true: name them and go
   on.
3. **A fix: see it fail first**, then see it pass. Say what proved each.
4. **Search for any old name or value you changed.**
5. **Read your diff, then run the project's gate and the covering tests.** Read
   the real exit status and the output. Where the push hook runs the gate, run
   it as `<author-machine>/githooks/pre-push --run-gate`, so the push reuses the pass
   (`local-gate.md` § 7.1). Run a build or suite gate as
   `cc-job start <project>-<name> -- quiet-machine run <reason> -- <cmd>`, then
   `cc-job wait <project>-<name>`. Every project shares the job names: if
   `start` says the name is already running, nothing of yours started, so pick
   another and do not wait on it. No project gate: read
   `<pack>/skills/write-code/references/gate.md`.
6. **Put a body line in the commit**: `write-code: short path; <what ran>`.

## Document

1. **Read the source or run the command before writing a claim.** Give a
   measured claim its date. Before committing, name for each new sentence the
   file or output that backs it.
2. **Write no count or line number that would go stale.** One claim per
   sentence. Where the fact has a home elsewhere, edit the home.
3. **Added a link, path or symbol: run
   `python3 <pack>/tools/check-doc.py <file>`** and read what it says did not
   run.
4. **A spec amendment: read the passage beside the new text**, and fix any
   contradiction. Give an added test contract the entries its invariant's
   other tests have. Write the loop-log row that
   `<pack>/skills/write-spec/references/amending.md` item 5 describes.
5. **Put a body line in the commit**: `write-doc: short path; <what ran>`.
