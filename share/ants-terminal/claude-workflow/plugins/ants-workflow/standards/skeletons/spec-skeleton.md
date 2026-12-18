<!-- ants-spec-format: 1 -->
# <ID> — <short imperative title>

**Status:** spec draft (YYYY-MM-DD).
**Kind:** implement.
**Source:** ROADMAP <ID> (<where the ask came from>).

<!-- Relationship lines, only if they apply. Delete otherwise:
**Blocked by:** <ID>.  **Blocker for:** <ID>.  **Pairs with:** <ID>.
**Supersedes:** <ID>.  **Superseded by:** <ID>. -->

<!-- Layman: one plain-English sentence, ALWAYS required (spec-format.md
     5.6). Work with no user-visible effect says so here -- "no user-visible
     change; this is internal to X" -- rather than deleting the line. -->

## 1. Goal

<One paragraph. What is true after this ships that is not true now.>

## 2. Problem

<What is broken or missing, and why it matters now.
 Ground every claim in a symbol — `src/foo.py::bar()` — that you have
 actually opened. Never a line number. Number the consequences if there
 is more than one.>

## 3. Scope decisions (agreed with the user)

<The choices that were preference, not deduction, and who made them.
 This is what stops the same argument being had twice. If there were
 none, say "none — every choice below follows from §2".>

## 4. Design

### 4.1 <concern>

<The mechanism. Types, signatures, schemas and file layouts as fenced
 blocks — never prose narrating them. Name the exact files, functions,
 libraries and config keys you will add or touch.>

## 5. Invariants

<One per contract. Every one needs all three clauses.
 "Breaks when" is the important one: if nothing can break it, it is a
 tautology, not a contract — delete it and find the real one.

 Where the test is a command, write what it should output after the arrow,
 then RUN IT — now, not at review. A clause with no expected result can
 only be read, and a clause that is only read is one nobody has run.
 Where it is a manual recipe or a test-file path there is nothing to run:
 drop the arrow rather than inventing an output for it.>

- **INV-1** — <one testable claim, stated so it can fail>.
  *Test:* <a command> → <the exact output you just saw>.
  *Breaks when:* <the concrete input or state that makes it fail>.

- **INV-2** — <a claim whose test cannot be executed>.
  *Test:* <the manual recipe or test-file path that locks it — no arrow>.
  *Breaks when:* <the concrete input or state that makes it fail>.

<!-- If this work crosses a trust boundary — network, filesystem, user input,
     model output, IPC — state the boundary and the defence as an invariant
     here, including the existing defences the design must preserve. -->

## 6. Failure modes

<What happens when each assumption in §4 breaks. A design with only a
 happy path has not been designed.>

## 7. Tests

<Which test locks which invariant, where it lives, its label.
 Claim only what the test actually exercises.
 Note the requirement to see each test fail against pre-fix code.>

## 8. Alternatives considered (and rejected)

<Each with the reason it lost. A rejected option with no reason gets
 re-proposed in six months.>

## 9. Out of scope

- <deferred item> — tracked by <PREFIX>-NNNN.
- <deferred item> — deferred; not yet queued.
  <!-- Use this second form where no roadmap item exists yet. Never invent an
       id: a false pointer is worse than a missing one (spec-format.md §3.11). -->

## 10. What checks this

<A row for every rule or contract above whose enforcement a reader would
 otherwise guess at. `documentation.md` §2.9 owns the cell forms; read them
 there rather than from a list here, which went stale when §2.9 gained a
 fourth form on 2026-08-14 (corrected 2026-08-18, CFG-0136). Add a roadmap
 id where a gap is a defect rather than a limit. A row that is wrong is
 worse than a row that is missing.>

| Rule | What catches a breach |
|------|----------------------|
| INV-1 | <test file::test name> |
| INV-2 | **nothing** — <why>; tracked by <PREFIX>-NNNN |

## 11. Cross-doc impact

<Which other docs change in the same release: CLAUDE.md, CHANGELOG,
 README, sibling specs. "none" is a valid answer.>

## 12. Cold-eyes loop log

Rows live in `../reviews/<ID>-<topic>-loop-log.md`.

<Replace that path with this spec's own filename plus `-loop-log`, and
 keep this section to the heading and that one line. `write-spec` creates
 the record; `review-contract` writes its rows.

 Written as the loops happen — never back-filled, and a landed row is
 never edited. The tally must balance: findings recorded must equal
 outcomes recorded. Columns are `review-contract`'s four questions —
 Q1 false claim, Q2 behaviour-changing contradiction, Q3 invention
 other code binds to, Q4 untestable clause. Count every finding,
 verified and dismissed alike; the split goes in the Outcome cell.>

<!-- Optional sections start at 13 and are appended in whatever order
     they read best. Sections 1-12 above are required, always present,
     and always carry those numbers -- that is what lets spec_lint's
     missing_section check run at all (spec-format.md § 3). Delete any
     of the three below that do not apply. -->

## 13. Resource cost

<Required if this holds state or adds a build target: memory budget and
 eviction policy. No unbounded growth without a named cap. New external
 dependencies (prefer none). Delete this section entirely if none apply
 -- unlike sections 1-12, an absent optional section is not an omission.>

## 14. Migration / compatibility

<For a change to an existing on-disk format, schema or public contract:
 how old data and existing callers are handled.>

## 15. Open questions

<Unresolved forks, so a reviewer knows where judgement is still needed.>
