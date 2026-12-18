# Why a rule in `write-test` reads as it does

**What may live in this file, and what may not:
`skills/_shared/rationale-file.md`.** It carries the run-path rule, its scope,
and what a dated figure keeps by staying here.

This file covers rules in `SKILL.md` and in `agents/test-writer.md`, the
prompt only this skill dispatches.

The dated run records are the fuller story:
`<author-machine>/docs/write-test-first-run-2026-08-14.md`,
`<author-machine>/docs/write-test-live-run-2026-08-22.md`, and
`<author-machine>/docs/review-skill-run-write-test-2026-09-03.md`.

**What stayed behind, and why.** `skills/_shared/provenance-split.md` § The
test decided each move. Three measurements were left in place
under it — the `git checkout HEAD --` confirmation in `references/reconstruct.md`, the pytest
and `ctest` exit codes in Step 4, and the `spec_lint` verifications in the
agent's steps 3 and 7. Each is what makes a surprising claim credible, so a run
that lost it would read the rule as weaker than it is.

## `SKILL.md` § What it must answer — the section's name

> *"Retitled 2026-08-22. This section is `skill-method.md` § The method's
> step 1a — the questions this skill asks of its subject — and that step names
> `check-code`'s `## What it must answer` as the shape. It read
> `## The three questions`. Nothing about the questions changed; a reviewer can
> now find the section by the name the method uses. `cut-release` and
> `review-ledger` still carry theirs under a third spelling — CFG-0204."*

## `SKILL.md` Step 2 — *"the user's description **verbatim**"*

Listed in Run housekeeping until 2026-08-15, where its group claim was false:
removing it does not leave a test that fails for the right reason.

## `SKILL.md` Step 2 — the deliverable list

The lint was omitted from this list until 2026-08-14, so nothing downstream was
told to read it. The routes joined it on 2026-09-04, from the same review's
set-level finding that the agent produced them and nothing carried them to the
probe.

## `SKILL.md` Step 2 — *"where it returns none of that"*

Added 2026-08-21: the return shape was specified and its absence was not, the
same gap found in `adopt-project` the same day.

## `SKILL.md` Step 2 — *"Tell it which way that run is expected to go"*

Found on this skill's own first run, where the omission would have produced a
test asserting the bug.

## `SKILL.md` Step 2 — *"A green-only report proves nothing"*

Reported 2026-07-30, and it is the second case: an invariant asserted behaviour
the author's own fix did not deliver, written from intent rather than from the
built code. The red run is what exposed it; a green-only test would have locked
in the wrong contract and passed.

## `SKILL.md` Step 1 — the Route 2 file check

Reported 2026-09-01 by a run whose Route 2 would have produced dozens of
identical failures.

## `references/reconstruct.md` — *"Keep `--include-untracked`"*

Confirmed by running it, 2026-09-19: `git stash push -- a.txt new.txt`, with
`new.txt` untracked, exits 1 with *"pathspec … did not match any file(s) known
to git"* and stashes nothing. With `--include-untracked` it stashes both, and
the pop restores both. Found by the 2026-09-19 `review-skill` run.

## `references/reconstruct.md` — the two reconstruction pre-checks

Both shapes were raised by lane 2 of the 2026-09-19 `review-skill` run as
outside that run's questions, and filed as CFG-0383. Each was a way for a
reconstruction to fail while Step 4 read the failure as a verdict on the test:
today's build wiring need not build the buggy SHA's tree, and a test written
inside the file being stashed is stashed with it.

**The remedy was a design choice, settled by the user 2026-09-20: check first,
and stop when the check fails.** The alternatives were to stop on sight without
checking, which refuses runs that would have worked, and to prescribe a
workaround per shape, which is a further rule per language pattern. Checking
costs one extra build at the buggy SHA and turns a wrong verdict into a known
gap.

## `references/reconstruct.md` — *"A green revert is not always a stale build"*

Reported 2026-09-01 from a live run where this is what actually bit.

## `SKILL.md` Step 5 — *"That the test is visible to git"*

Found 2026-08-14 on this skill's own first run: an allowlist `.gitignore`
swallowed the whole new test tree, which ran correctly and was invisible to
`git status`.

## `SKILL.md` § Run housekeeping — the table's membership

Passing the description verbatim was in this table until 2026-08-15 and has
moved out. It is a purpose rule and Step 2 now says so. This is the row
§ Run housekeeping's own membership rule refers to.

## `SKILL.md` § Rules — *"Invariant-id discipline is the agent's"*

Two copies of it lived here until 2026-08-14, in the file whose own first rule
forbids exactly that.

## `SKILL.md` § Rules — *"A defect a tool could decide"*

The older form of this rule said *the same class caught twice becomes a rule
here*, which nobody counts across runs and nothing can decide; the half that
survives is the half about tools.

## `SKILL.md` § What this skill is NOT — why it holds one entry

The other three — not a test reviewer, not a feature verifier, not a fixer —
were listed here and in § Explicitly not its job, with their owners, until
2026-08-14. One statement each is enough; that section is the one with the
owners in it.

## `test-writer.md` step 3 — *"Draft the contract, in the shape step 1 found"*

Corrected 2026-08-14, when this step said *"usually"* and the caller's stated
scope had widened past it.

## `test-writer.md` step 3 — what the *useful, not purpose rules* note covers

`Scope` joined the note on 2026-09-04. It had been held out on the ground that
the *Extrapolating* anti-pattern fires against it, and that anti-pattern keys on
the description, so it fires identically whether or not a `Scope` section was
written.
