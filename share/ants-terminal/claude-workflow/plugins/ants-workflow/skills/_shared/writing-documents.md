# Writing and editing documents — shared reference

> **Purpose — so that an edit leaves a document as true, as checkable, and as
> faithful to its own design as it was.**

Every rule below traces to that sentence, or is labelled as not tracing.
*(Declared housekeeping: it addresses whoever edits this file, and no edit
differs without it.)*

**Scope: a file read as a document** — a standard, a skill, a `CLAUDE.md`, a
README, a spec, a record. Not a comment inside code (`write-code`'s) and not a
commit message (`commits.md`'s).

**Read this before editing a document, not after.** *(Declared housekeeping:
it buys the cost of obeying, not the outcome. Retrofitting these rules reaches
the same document, more expensively. It leaves no trace, so nothing can check
it.)*

**Where a rule names an owner, the owner governs.** What is stated here is the
headline a run needs at the moment of the edit; the owner holds the reasoning
and the carve-outs. On any difference the owner wins. Same device
`CLAUDE.md` rule 14b uses for `spec-format.md` § 1, and for the same reason —
a run reads this file and does not open every standard it points at.

**Most of these five leave no trace when obeyed.** An edit whose author ran
the check and one whose author skipped it produce the same diff — which
`documentation.md` § 2.2 names as the reason recall is the expensive mistake.
So they rest on whoever edits, not on anything that catches them. Recorded
rather than dropped. **Two exceptions:** `check-doc-facts`' `counts` check
catches much of what rule 3 bans, and rule 5's is under § What this file does
not decide.

## The five

**1. Move a document's history to its own file.**
A dated clause left inline reads as part of the instruction.
`skills/_shared/provenance-split.md` owns the test — delete the clause and
re-read the rule — and what a move must preserve.

**Scope: the history THIS edit writes, dated or not.** Where it goes is
`provenance-split.md` § Scope's. Pre-existing history is a separate sweep — one document per
commit — and `provenance-split.md` owns it.

**It never fires on two things**: a dated
measurement the rule's strength rests on, which is scope and stays with its
rule; or a **dated record** — a `ROADMAP.md` note, a `CHANGELOG.md` entry, a
row in a review loop log's own file. **A loop log never sits inside the
document it reviews**: `documentation.md` § 9.1 sends its rows to a record
under `docs/reviews/`, and moves inline rows there whole.

**2. Test every change against the document's own questions and design.**
Read the edit back against the Purpose sentence, the stated questions, and the
scope the document sets for itself. An edit that serves none of them is a
change to what the document is for, which is a bigger decision than the edit
looked like. Stop and put that decision to the user before making the edit.

**Scope: a document that states them.** Where it states no purpose and no
questions there is nothing to test against and this rule is silent. It is not
a licence to invent a purpose for the document so the test can be run.

**3. No counts, line numbers, or sizes.** They go stale the moment anything
changes. Name the thing instead — the section, the heading, the filename, the
symbol. `standards/documentation.md` § 2.3 owns it.

**Scope — § 2.3's own test, which settles every class the rule names:
*would this number change under the document, without anyone touching it?***
Silently yes, and the rule fires. No, and it does not. A **structural** number
states a design; a **dated historical measurement** records what was observed.
Neither moves on its own, so both stay.

**A line number cited as a locator has no exemption** — § 2.3 gives the symbol
form instead. That is why stripping a dated figure is the failure mode of
applying this rule too widely: that figure is what rule 1 protects and what `review-skill`
§ Scope exempts from review.

**4. Keep prose short.** One claim per sentence. Cut throat-clearing and
hedging. Long prose hides contradictions; short prose gives them fewer places
to hide.

**Scope: an authoring obligation, and never a review finding.**
`documentation.md` § 9.4 puts wording and length outside every review here, and
`skill-method.md` § There is no size budget bans every proxy for a ceiling —
a line count, a byte count, a displacement quota. **So this rule may not be
cited to cut a document for being long**, and a run that reaches for it that
way is reinventing the budget that was retired. It applies to the sentence
being written, not to the document being measured.

**5. Every statement must be checkable.** If you cannot point at the file,
command, or output that backs it, do not write it — say it is unverified
rather than guessing. `documentation.md` § 2.2 owns it.

**Scope: a claim of fact.** It does not fire on a rule, a decision, or a
statement of intent, none of which is checkable in this sense and all of which
belong in these documents. Marking a claim unverified is a compliant outcome,
not a failure — the failure is the confident sentence nobody can settle.

## What this file does not decide

- **Whether a document needs a review gate.** `CLAUDE.md` rule 14 owns that.
- **Whether a rule belongs in its skill.** `review-skill`'s questions do.
- **What a fix must not break.** `review-contract` Phase 4a-min (`references/fix.md`) owns it —
  delete first, write second. The claims a fix ADDS are Phase 4a step 3, which
  runs each one against the tree; that is rule 5 at a finer grain.
- **Where history goes once it moves.** `skills/_shared/rationale-file.md`
  owns what a rationale file may and may not hold.

## Callers

Caller list: `workspace_search` with `caller_cwd` at `<pack>/`,
`pattern` `writing-documents`, `files_only:true` (verified 2026-09-21).

**Declared housekeeping.** It answers who is affected when this file changes,
not what an edit may claim.
