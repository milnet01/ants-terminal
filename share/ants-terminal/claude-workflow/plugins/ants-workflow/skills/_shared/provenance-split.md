# Provenance split — shared reference

> **Purpose — so that a rule's history can leave the rule without taking its
> scope with it.**

Every rule below traces to that sentence, or is labelled as not tracing.

## The problem

A skill's rules accumulate dated clauses — *Added*, *Scoped*, *Corrected*,
*Measured*, *Reported*. Several skills name a `references/rationale.md` as the
home for that material and still carry it inline.

Moving it is safe for some clauses and destructive for others, because a dated
clause splits two ways and only one of them is history.

## The test

**Delete the clause and re-read the rule.**

- A run would now do something different — fire where it must not, stop short,
  read less far, or read the rule as optional. **That is scope, and it stays.**
  A reason that stays is one short, present-tense clause. The story of how it
  was found moves.
- The rule instructs exactly the same thing and only its pedigree is gone.
  **That is history, and it moves.**

Ask it of each clause on its own. One sentence in a paragraph can be history
while the sentence beside it is scope, and one clause in a sentence can be
history while the rest is scope. **History moves whether dated or not** —
an argument that settled a rule, where the test classes it as history, goes to
the history file too.

## Two shapes that settle without the test

- **A bare arrival stamp — `Added <date> (<id>)` and its rewordings — is
  always history.** It records when the rule arrived and what filed it.
  Nothing fires on it. A stamp carrying a measurement or a scope clause meets
  the test like any other clause.
- **A dated measurement is scope wherever the rule's strength rests on it.**
  A figure that says how far to read, how much to distrust a proxy, or why a
  cheap direction was chosen is calibration. A figure that only shows the rule
  was earned is history.

## What a move must preserve

`review-skill` § Scope exempts a rule backed by a dated measurement from being
cut, and § The subject counts a skill's `references/` inside the subject. So a
figure moved to `references/rationale.md` keeps that exemption. A figure moved
anywhere else loses it. **A history file outside any skill's `references/` —
a standard's, a shared file's — is outside every skill's subject, so the
exemption does not travel with it** — `review-contract` has no
equivalent, and a figure whose rule still needs protecting stays in the
document as scope.

**The receiving file must name the rule the entry belongs to**, by section and
by its opening words as read, markup and line breaks stripped. An entry that names only a date and an id cannot be read
back against the rule it explains.

## Scope — and what it must not fire on

- **The subject is one document, and the sweep is one document per commit.**
  A skill and a standard both qualify: `standards/documentation.md` § 2.8 names
  this test, so the rules it governs are not only a skill's.
- **It does not fire on a dated record.** A `ROADMAP.md` note, a `CHANGELOG.md`
  entry and a review loop-log row describe a past state by design.
- **A document with no history file gets one before any clause moves.** For
  a skill that is `references/rationale.md`; for any other document,
  `docs/history/<doc>.md` unless its own text names another. Link it from the
  document.
- **It does not reword.** A clause moves verbatim. Where it leaves part of a
  sentence behind, only the punctuation joining what stays, and the capital
  of a sentence it opened, may change. Where what stays would not be a
  sentence, move the whole sentence and write the instruction afresh; the
  commit says so. The history entry may frame a moved fragment by naming the
  rule it came from, never by restating it; the fragment itself stays
  verbatim. A relative link the move breaks is re-based, so it still reaches
  the same file. A count moves with its clause, since in the history file it
  is a dated record (`documentation.md` § 2.3). A project ban on counts
  governs there only if it names records. Where one does govern, cut the count and say so in
  the commit. Rewriting it while moving it makes the diff unreadable and puts
  the change beyond checking.

## What it cannot do

**Nothing checks that the test, or either shape that settles without it, was
applied.** A clause moved correctly and one
moved wrongly produce the same diff shape. The check rests on whoever swept.

**A wrong move is not self-correcting.** Deleting scope from a rule leaves a
rule that still reads as complete, so the next reader has no signal that
anything is missing. Prefer leaving a clause in place where the test, or a
shape, will not settle.

Caller list: `workspace_search` with `caller_cwd` at `<pack>/`,
`pattern` `provenance-split`, `files_only:true` (verified 2026-09-21).
**Declared housekeeping** — it tells an editor who is affected, and no split
differs without it.
