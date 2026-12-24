# Why a rule in `locate-defect` reads as it does

**What may live in this file, and what may not:
`skills/_shared/rationale-file.md`.** No run reads it. Moved from `SKILL.md`,
2026-12-22.

### First runs

**First runs: `<author-machine>/docs/locate-defect-first-run-2026-08-13.md`** — two
real reports, 0 and 2 files read, half of one closed by an already-shipped fix.
**Both targets were C++, and that is why neither run reached what the third
did.**

**Third run: `<author-machine>/docs/locate-defect-live-run-<project>-2026-08-21.md`** —
one report on a Python and shell project, one file read, and the located answer
corrected a premise in the report itself. It carries the tool envelopes behind
steps 2, 4 and 6.

### § What it must answer: questions 1 and 5

**1 and 5 were added 2026-08-21, and the list previously closed itself** — *"an
answer to all three is a finished run; there is no fourth question."* The
purpose names four jobs and the three questions covered two: step 1 answers the
vague-to-searchable job and § The file budget with § Stop conditions answer
*fast*, and neither keyed to any question on the list. Both plainly trace, so
the defect was the list's length rather than the checks
(`<author-machine>/docs/locate-defect-live-run-<project>-2026-08-21.md`, finding 4).

### § Not its job: the predecessor

This skill has no `Edit`, so a diff it
  proposes is an offer it cannot keep. The predecessor showed one "if it's
  truly a one-liner" with the same tool list; that is the defect this skill was
  rebuilt to remove.

### Step 4: the verb this step used to name

**This step named `find_sources` until 2026-08-21 and that was wrong twice
   over.** That verb maps a topic to files, never a call graph — its own
   description ends *"to list the call-sites of a known symbol, prefer
   find_caller"* — and it ranks C/C++ only, so on a Python or shell project the
   step returned an empty success. `find_definition` resolves a hop *down*, to
   where a symbol is defined; the hop this step describes is *up*, to callers,
   and neither named verb performed it. Both of this skill's 2026-08-13 first
   runs were C++, which is why two runs did not see it
   (`<author-machine>/docs/locate-defect-live-run-<project>-2026-08-21.md`, findings 1 and 2).

### Step 6: when `spec_query` was named

Named here
   2026-08-21: the verb was already in `allowed-tools` and appeared nowhere in
   the procedure, so the step was hand-rolled. It was not wrong, which is why
   nothing downstream ever flagged it.

### § Run housekeeping

## Run housekeeping — useful, and NOT purpose rules

**Named as a group because they do not trace to the Purpose sentence.** Remove
it and a vague bug report still becomes one subsystem and one testable
hypothesis, just as fast. An unlabelled rule that does not trace gets defended
as though it did.

| Rule | What it actually serves |
|---|---|
| § Never chain | Token cost, by its own account. § Not its job already stops the fix, the test and the triage, so the located answer is the same either way |
| § Output's **Next:** field | § Never chain in output form. Remove it and Where, Why and Confirm by are unchanged |
| The routing line, *A bug report comes here before `superpowers:systematic-debugging`* | Routing, which `CLAUDE.md` § 20a owns. No run's output changes for it |
| This section's group label, *A new rule of this kind needs its own justification* and *An absence is not a completeness claim* | How this file is written. They address an editor |

**It stays, because it is worth its cost.** A new rule of this kind needs its
own justification rather than inheriting theirs. **Scope: additions to this
table.**

**An absence is not a completeness claim.** A rule not in this table may trace,
or may never have been assessed — nothing here tells them apart.
