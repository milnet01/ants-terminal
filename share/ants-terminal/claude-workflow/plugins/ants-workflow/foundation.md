# The foundation

> **Purpose — so that the same question gets the same answer in every
> project, and nobody has to remember what the answer was.**

Everything in `<pack>/` serves that sentence: the standards, the
workflow, the project skeleton, the skills. A thing that does not serve
it belongs to a project, not here.

## The admission test

Three questions, and **they do not all fail the same way** — question 1
either commits or relocates a candidate, questions 2 and 3 are fixed in
place. Each says
so below, because "failing any one names where it should go" was true
only of the first and left the other two ambiguous between rejecting a
rule, holding it, and pushing it into a project.

**1. Is the answer the same in every project?** *(Fails by committing
the hedge away, or by relocating.)*
If it differs by project, it is the project's to decide. The foundation
states what does not vary. A standard that hedges — *"projects may
prefer…"* — has admitted it is not foundational and should either commit
or move.

**2. Does something check it — and if not, does it say so?**
A rule nobody can be caught breaking is a wish, and wishes cost
attention without changing outcomes. The check may be a tool, a gate, or
a named human step; *"we'll be careful"* is not one of the three.

**An uncheckable rule may still enter, recorded as a bolded `nothing`
plus its reason** in the document's `## What checks this` table.
`documentation.md` §2.9 owns that form and calls those rows the
document's honest error budget.

**Where a foundation document has no such table, the record goes in the
one that owns the rule** — `documentation.md` §2.9 requires the table of
every standard and reference, and `docs/charters.md` carries none.
`skeleton/README.md` was named here too until 2026-09-06 and has carried
its own table for some time. So an
uncheckable rule added to one of those is recorded here, in this
document's table, until the owning document grows its own. **Recorded
rather than resolved**: the alternative is three more tables, which is a
decision about those documents and not one this section may make. **So question 2 fails on silence, not on
absence** — an unchecked rule written as though it were covered, rather
than one honestly marked uncovered.

Read strictly, this question once rejected every unchecked rule, which
would have barred rules that are deliberately in the foundation right
now — measured 2026-08-10, `spec-format.md` and `documentation.md` each
carried six `nothing` rows on purpose. Fixed in place rather than
relocated: name a check, or name the gap.

**3. Will it still be answerable in a year?** *(Fails in place — re-cite
it, do not evict it.)*
The foundation is read by sessions that were not present when it was
written. A rule resting on today's file count, today's line numbers or
today's library spelling stops being answerable the moment those move,
and the failure is silent — the sentence still reads fine.
`documentation.md` §2.3 owns the citation form.

## What the three questions are protecting against

Each answers a way the previous setup actually failed, and they are worth
naming because the failures do not look alike from inside.

| Question | The failure it prevents | How it showed up |
|---|---|---|
| 1 — same everywhere | The same decision made differently in each project | Standards copied into every project, then drifting; `spec-format.md` existing twice with different wording |
| 2 — something checks it | Rules that are true, agreed, and quietly not followed | The instruction to keep copies verbatim, honoured by discipline, checked by nothing |
| 3 — still answerable | Documents that rot into unreadable noise | Reviews spending themselves on stale counts and line numbers instead of on claims that would mislead an implementer |

## Why this is one sentence and not a list of principles

**A foundation is used under pressure, mid-task, by someone deciding
whether one more rule is worth adding.** A list of principles loses that
argument every time, because any given addition is defensible against a
list — there is always a principle it serves. A single question is
harder to talk past: *does this make the answer the same everywhere, and
can it be checked, and will it survive?*

That is also why the question is about **answers**, not about quality.
"Is this good practice?" admits everything, because everything proposed
is proposed as good practice. "Is the answer the same in every project?"
rejects most of it, which is the job.

## What this does not decide

- **Whether a rule is correct.** The question is about belonging, not
  truth. A wrong rule can pass all three; that is what review is for.
- **How a project works internally.** Anything downstream of the
  workflow's gates is the project's own business.
- **Which of two foundational rules wins when they conflict.** **No
  standard currently states an ordering** — checked 2026-08-10 — so
  every conflict is a defect to fix, not a judgement to make at read
  time. If an ordering is ever written, the standard that states it owns
  it and this line changes.

## Where it is applied

| Layer | The question, applied |
|---|---|
| `standards/` | Read in place, never copied — a copy is how one answer becomes several |
| `workflow.md` | One global file, no per-project copy, for the same reason |
| `skeleton/` | The starting shape a project gets, so the answer is the same on day one |
| `skills/` | One purpose each, with an explicit *not its job* line — a skill answering questions outside its charter gives answers the foundation never promised |

`docs/charters.md` derives each skill's Purpose from this one —
staged there until each skill is adopted, and the citation moves up with
it. The chain is meant to be walkable in both directions: from any rule
up to this sentence, and from this sentence down to what enforces it.

**The `skills/` row states the target shape, not today's.** The rebuilt
skills are staged in `draft/skills/`; `<pack>/skills/` still holds the
set they replace, and those do not yet each carry one purpose and a *not
its job* line. The row becomes a statement of fact as each skill is
adopted.

## What checks this

Added 2026-08-10, after a cold review found the document that makes
*"does something check it?"* an admission requirement had no such table
of its own. Every row was reached by asking question 2 of this
document's own rules.

| Rule | What catches a breach |
|------|----------------------|
| Question 1 — a rule that varies by project does not belong here | **nothing** — nobody re-asks it once a rule has landed. It is caught, if at all, by a project needing to override, which is a symptom rather than a check |
| Question 2 — an unchecked rule must say it is unchecked | **nothing** — corrected 2026-08-10, having first named a check that does not exist. The mechanical `what-checks-this` check fires only on documents that already *carry* a table, so it cannot catch the document that omits one, and no check reads a rule's honesty. Only table *integrity* is mechanical |
| Question 3 — no rule rests on a value that goes stale | A census-count check, and a citation check over `path:line` form. **Nothing catches the prose form** — "around line 786" — which `documentation.md` §2.3 says outright |
| `skeleton/` is the shape every project starts from | **nothing** — nothing compares a project's tree against the skeleton after day one, and divergence is the expected result of building |
| Standards are read in place, never copied | `.githooks/check-copied-standards`, which compares content rather than filenames — a project may own a standard whose name collides, and an override never counts. **It reports a similarity, not a verdict**: only its top band is a copy, and the middle band — "own standard, or a drifted copy?" — is a candidate a person rules on. **One copy is sanctioned and is verified rather than scored** — a public repo's marked mirror; `standards/README.md` § The public-repo mirror owns it, and reading this row alone would have a public project believe every copy is forbidden. Built 2026-08-10 after four documents independently recorded it as their most expensive gap; its first run found four outright copies and seven partials across this machine's projects. Run by `check-doc-facts`' `copied-standard` check |
| The workflow is one global file with no per-project copy | The same scan, which treats `workflow.md` as a global file like any standard |
| Each skill has one purpose and a *not its job* line | Use, and a cold review of the skill against its charter when someone asks for one. Not mechanical, and the charter is the thing it is read against |
| Every rule in `<pack>/` traces to the Purpose sentence | **nothing** — a judgement made when a rule is written, which nothing re-asks later. `skill-method.md`'s four questions do the analogous job inside a skill and are likewise asked by an author, not a tool. **They are not the same questions** — its question 3 overlaps this document's question 2 and is narrower |

**Count the `nothing` rows rather than reading a number here** — the
tally in this paragraph was itself wrong within a day of being written,
which is the census-count failure `documentation.md` §2.3 describes,
committed inside the table meant to catch it.

**Two of them are the same gap.** Standards and the workflow are both
"read in place, never copied", both breachable by a copy nobody notices,
and both checkable by one scan that does not exist. That is the single
highest-value check this foundation is missing.

**One row was wrong before it was `nothing`**, and that is worth keeping
visible: question 2's row first named a mechanical pass that cannot
catch the breach it governs. §2.9 rates a wrong row worse than a missing
one precisely because it reads as covered — and the table meant to
enforce that rule broke it on its first draft.

## Cold-eyes loop log

The rows are in [`docs/reviews/foundation-loop-log.md`](docs/reviews/foundation-loop-log.md)
— a loop log is a record, and this document is read in full whenever it is
consulted. Do not put rows back here.
