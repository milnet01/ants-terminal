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

## Moved from `SKILL.md`, 2026-12-22

Read by whoever edits the skill; no run needs it.

### Header: first run, rationale pointer, live run

**First run: `<author-machine>/docs/write-test-first-run-2026-08-14.md`.**

**Why a rule here reads as it does: `references/rationale.md`.** Loaded on
demand; it covers this file and `agents/test-writer.md`. *(Declared
housekeeping: it points a reader at the history, and no run differs without
it.)*

**Live run under the derivation method, with the tool envelopes:
`<author-machine>/docs/write-test-live-run-2026-08-22.md`.** Five mutants against a
real suite, and the run that found Q3 is no longer unverifiable.

### § What it must answer: the Q2 paragraph and Q3's history

**Q2 is judgement and nothing mechanical decides it.** Said plainly rather
than left implied. `testing.md`'s own *What checks this* table records the
hole — § 3 has a row reading *nothing mechanical*. A rule nobody can be caught
breaking has to be understood to survive.

**Q3 has a machine behind it, and this paragraph said the opposite until
2026-08-22.** It read *"Q2 and Q3 are judgement, and nothing mechanical decides
either"*, and called Q3 **the less guarded of the two** because `testing.md`
has no row for it. `mcp__ants__mutation_probe` decides it: change the source
the test covers, run the test, and read whether the test noticed. Its own
description names this skill's question — *"`focused_test` answers 'do the
tests pass?'; this answers the other half, 'would they CATCH the defect?'"* —
and adds *"it is deferred, so nothing surfaces it at session start"*, which is
why a skill that never named it never found it.

Measured the same day against a real suite (36 tests, green baseline): four
mutations killed, one survived, each with its own verdict, the file restored
and `restored_clean` verified. **The surviving one is the point** — changing a
warning string changed nothing the suite measures, which is Q3's *desired*
answer and the exact case Step 4 asks a human to spot by reading.

So the standing claim is now the narrower one:

### § This skill has no `check-` counterpart: the charter account

Every other `write-` skill pairs with a mechanical half — `write-spec` runs
`check-doc-facts`, and `write-code`'s counterpart is `check-code`, **live since
2026-08-15**. This one is the rule's
single exemption (`charters.md` § Building an item). Stated carefully because
the pairing is charter language, and both halves of it are live today. **Its deliverable
is a run, not an artefact**, and the run *is* the check: a test that does not
go red before the fix has failed the only mechanical test there is.

### § No counterpart: the predecessor

The predecessor read the red run out of its subagent's summary, which
is the same act as taking a check's word for having run.

### § Scope: the predecessor was narrower

**The predecessor was narrower than this and the widening is deliberate.**
`/feature-test` scaffolded feature-conformance tests only, in the
`tests/features/<name>/` shape. Condition 1 is not that narrow, and nothing
else in the family covers the rest — so a unit-level regression test for a
one-function fix had no owner and arrived, if at all, as a side effect of
writing the code.

### Step 5: the late-test note

Recorded
because this file claimed there was.

### § Run housekeeping and § Rules (address whoever edits `SKILL.md`)

## Run housekeeping — useful, and NOT purpose rules

Named as a group so they are not defended as though they traced. Remove any of
these and a test still exists that fails for the right reason.

**Membership is judgement and nothing decides it.** A row is re-tested against
that sentence whenever its rule is edited — one sat here wrongly, and
`references/rationale.md` records which. Nothing shows the re-test happened.

| Rule | What it actually serves |
|---|---|
| Not re-summarising the agent's report | Token cost, and not laundering its claims through your voice |
| Trapping the worktree cleanup | Not leaking pre-fix worktrees in the scratch folder |
| Copying each file a probe will mutate, and comparing afterwards (Step 1) | The user's uncommitted work. The red run is the same either way |
| Not gating the test's contract | A cold read this skill would otherwise buy on a page of invariants |
| Committing the test with the fix (Step 5) | Commit discipline. The red run has already happened |
| Naming an owner on every exclusion (§ Explicitly not its job) | The next edit of this file, not a run |
| Never restating a rule this skill does not own — the § Rules bullet, and the *do not restate them here* clause in § Explicitly not its job | The next edit of this file, not a run |
| Invariant-id discipline being the agent's (§ Rules) | The next edit of this file, not a run |
| Keeping tool-decidable defects out of this file's prose (§ Rules) | The next edit of this file, not a run |

## Rules

- **Never restate a rule this skill does not own.** Which kind of test, what
  each costs, the anti-patterns and the test-first order are `testing.md`'s.
  The per-language spelling is `languages/<name>.md`'s. **Two copies of a rule
  become two different rules** (`documentation.md` § 2.1) — point at the owner.
  **It fires on reproducing the content as instruction, not on citing the
  owner or naming which section applies** — a run has to be told where to
  look.
  (**Named in Run housekeeping.** It fires on whoever edits this file, not on
  a run.)
- **Invariant-id discipline is the agent's, and is not restated here.**
  `testing.md` § 4 owns the rule; `agents/test-writer.md` owns carrying it out,
  because this skill never writes a `spec.md`.
  (**Named in Run housekeeping.** It governs future edits of this file, not a
  run.)
- **A defect a tool could decide does not belong in this file's prose** —
  it belongs in the tool. **It fires against tools that exist and are reachable
  from this skill's grant**, checked at the time rather than recalled: the
  answer moves, and `mutation_probe` moving Q3 out of *unverifiable* on
  2026-08-22 is this file's own record of it. Nothing records the check; it
  rests on the editor.
  (**Named in Run housekeeping.** It governs future edits of this file, not a
  run.)

### Labels removed from their rules

- `SKILL.md`, after “… the owner. An unowned exclusion is how the work comes back.”: **Named in Run housekeeping.** It binds whoever edits this file, not a run.
- `SKILL.md`, after “… one this change owes. Read those; do not restate them here.”: **Named in Run housekeeping**, with the § Rules bullet that states the same prohibition.
- `SKILL.md`, after “…. None covers a late test, so there is no note owed for one.”: **Named in Run housekeeping**, this paragraph and its note clause both: commit pairing is workflow discipline, and the red run has already happened either way.
