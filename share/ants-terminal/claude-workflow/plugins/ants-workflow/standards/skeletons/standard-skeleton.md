# <Topic> Standard — v1

<One paragraph: what this governs, and who must comply. A standard binds
 an ongoing obligation — there is no implementer, no delivery and no
 "done". If you find yourself writing a deliverable, you are writing a
 spec; stop and use `write-spec`.>

## 1. Principles

<The two to five things every rule below follows from. A reader who
 internalises this should be able to decide the cases the rules never
 name.>

## 2. <First topic>

<Numbered topic sections, normative voice — "must", "never", "default
 to". State each rule's rationale beside it, not in a separate section:
 a rule without its reason cannot be applied to the case it did not
 anticipate, so it gets cargo-culted or ignored.>

## N. Anti-patterns

<Each rule above, restated as the violation that motivated it — the
 section readers actually search, since they arrive holding a defect
 rather than a question.>

## What checks this

<Unnumbered — a standard's trailing sections are, per
 `documentation.md` §2.9, which `spec-format.md` §3.12 delegates the
 numbering to along with the rest of the table's rules. A row for every rule whose enforcement a reader would otherwise
 guess at — not one per heading; `documentation.md` §2.9 owns the test and
 the cell forms. Read them there rather than from a list here, which went
 stale when §2.9 gained a fourth form on 2026-08-14 (corrected 2026-08-18,
 CFG-0136): an unenforceable rule is worth knowing about, and an invented
 catcher is the defect this table exists to prevent.>

| Rule | What catches a breach |
|------|----------------------|
| §2.1 | `tests/...` / a lint rule / a `check-doc-facts` check |
| §3.2 | **nothing** — tracked by `<PREFIX>-NNNN` |

## Cold-eyes loop log

<Delete this section unless the user asks for a review. `review-contract` is
 the only writer of rows. Columns are the skill's four questions.>

| Loop | Date | Lanes | Q1 | Q2 | Q3 | Q4 | Outcome |
|------|------|-------|----|----|----|----|---------|

<!-- ─────────────────────────────────────────────────────────────────
DELETE EVERYTHING BELOW THIS LINE WHEN YOU COPY THIS FILE.

Why this is a skeleton and not a `standard-format.md`
─────────────────────────────────────────────────────
Specs get a 483-line format standard because they have machine
consumers: `spec_query` parses the invariant table, `spec_lint` checks
structure, `spec_log` appends rows, and `check-doc-facts` checks
`INV-N` / `*Test:*` presence and parse counts. A wrong shape there means
a parser silently returns zero and the gate passes on the document that
most needed to fail.

Nothing parses a standard. Verified 2026-07-30: `project_conventions`
is a static curated table that only points at standards files, and
`docs_index` indexes headings generically. So a standards format would
be a style guide, not a parse contract, and it would earn far less.

Worse, it would not be free. `check-doc-facts` finds a project's format
standard by glob and applies its required-section list. Writing one
would start that check firing across whole directories of pre-existing
standards — measured that day: 23 files in one project, 0 with a
"What checks this" table, 22 with no loop log, 16 unnumbered. Those
land in the shared block labelled *settled, do not re-confirm*, where
lanes are forbidden from questioning them. The absence of a standards
format is currently what keeps `review-contract` safe on standards.

Promote this to a real format standard when EITHER trigger fires:
  1. Two standards written after this skeleton exists do not match it
     — the skeleton is not holding.
  2. A machine consumer for standards appears (a conformance linter, a
     `standard_query`) — the parse-contract argument then transfers and
     the weight is earned.
Neither was true on 2026-07-30. The shape `review-contract` reviews a
standard against is one file per genre since 2026-08-12, when the brief
split into `brief-core.md` plus four overlays:
`skills/review-contract/references/genre/standard.md`.
──────────────────────────────────────────────────────────────────── -->
