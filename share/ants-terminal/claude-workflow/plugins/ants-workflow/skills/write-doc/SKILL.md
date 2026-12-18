---
name: write-doc
description: "Checks that ride along while writing or editing any document, so it stays true, short, and says each fact once; ends with check-doc-facts. Use before editing a document or fixing one after review. Specs and plans: write-spec. Reviewing one: review-contract. Code: write-code. A small addition to one document: read ${CLAUDE_PLUGIN_ROOT}/skills/_shared/small-edit.md instead. Not for a one-line fix adding no claim."
argument-hint: <the document, and what the edit is for>
allowed-tools: [Read, Grep, Glob, Bash, Write, Edit, mcp__ants__workspace_search, mcp__ants__file_outline, mcp__ants__read_region, mcp__ants__read_regions, mcp__ants__cited_by, mcp__ants__git_state, Skill]
---

> Pack root: `${CLAUDE_PLUGIN_ROOT}`. In this pack's other files, `<pack>/` means that folder. `<scratch>/` means a working folder of your choice, outside the project.

# write-doc

> **Purpose — so that an edit leaves a document true, short, and with each
> fact in one home.**

**Promotion record: `<author-machine>/docs/write-doc-promotion-2026-09-27.md`.**

**The writing rules are `skills/_shared/writing-documents.md`'s five**, and
each names its owner. **This skill states no rule of its own**: it is the
procedure that applies them — when each fires, what else an edit owes, and
what records it. A rule restated here would be a second copy
(`documentation.md` § 2.1).

## What it must answer

1. **Does the edit serve the document's purpose, and the design agreed for
   it?** Name both before editing. A change that answers neither is out of
   scope for this document.
2. **Is every claim the edit adds true, and can a reader check it?**
3. **Does each fact the edit touches still have exactly one home?**
4. **Does the document hold only what serves its purpose?** History and
   settled reasoning go to the history file.
5. **Do the mechanical checks pass on what the edit changed?**

Question 1 is asked once, in Phase 0. Questions 2 to 4 are asked per edit, in
Phase 1. Question 5 is asked once the batch lands, in Phase 2.

## Scope

**It fires on what this edit changed**, never on text the edit did not touch.
An edit whose task is to clean existing text — a history sweep, say — makes
that text what it changes.

Out of scope, each with its owner:

- **Drafting, gating and folding back a spec or plan** — `write-spec`. The
  text written there still meets Phase 1's rows, so run them alongside.
  An in-place amendment of a spec needs only this skill and
  `${CLAUDE_PLUGIN_ROOT}/skills/write-spec/references/amending.md`.
- **Reviewing a finished document** — `review-contract` for a contract
  document, `check-doc-facts` for the deterministic half, `review-skill` for
  a skill.
- **Stale text the edit walked past** — `debt-sweep`'s documentation half.
  Report it to the user; do not fix it here (`coding.md` § 1.7 holds for
  prose too).
- **Code, including a comment inside code** — `write-code`.
- **A small addition to one existing document** —
  `skills/_shared/small-edit.md` says which, and holds its checks.
- **A one-line correction that adds no claim** — a typo, a moved id, a
  fixed link. No row fires on it, so loading this skill costs its whole body
  for nothing; a project paid about 20k tokens to move one id.

## Phase 0 — before the first edit

**A short addition that adds claims and no rule takes a short path** — a
few sentences, list items or table cells: Phase 0 steps 0 and 1, then Phase
1's *adds a claim* and *adds a sentence* rows. Steps 2 and 3 fire on a
standard and on a changed rule, and this edit is neither. **So does an
`INV` row added to a test's own contract**, plus the *adds a rule* row,
which its test answers. That contract is the row's home, so step 3
cannot find another. Reported 2026-10-01 to 2026-10-08 by
a project and Ants Terminal.

0. **Read `skills/_shared/writing-documents.md`.**
1. **Read the purpose sentence**, and the design or question list the change
   answers: a skill's `## What it must answer`, a standard's Purpose, the
   roadmap item or ruling behind the edit. **Quote the one the edit serves in
   your plan.** None fits → stop and ask; the edit belongs elsewhere or the
   design must change first. A document that states no purpose: quote the
   item or ruling, and do not invent one (`writing-documents.md` rule 2).

   **An edit adding a rule for a reported case asks first: would a session
   thinking from that purpose have got the case right?** If yes, add no
   rule: reply to whoever reported it, or propose a sharper purpose sentence to
   its owner. The
   user, 2026-10-23: peer notes were turning back into piles of rules.
2. **Is it a mirror?** For a standard in a project, run
   `${CLAUDE_PLUGIN_ROOT}/.githooks/check-copied-standards <project-dir>`. It reports the
   whole project; only what it says of this document matters. Listed under
   *clean — compared* with no `MIRROR BEGIN` marker, it is not a copy. Clean
   with the markers, it is a verified mirror, fixed at its source. Any other verdict on this document —
   a fork, an undeclared copy — is not this step's to fix; report it. Other
   lines are walked-past text (§ Scope).
3. **Find the home of every rule or fact the edit will change** (`documentation.md`
   § 2.1): search the rule's key terms across the project and `${CLAUDE_PLUGIN_ROOT}/`. A defect is reported
   where it was seen, which is often a copy. Where two documents could each
   be the home and no owner says which, ask.

## Phase 1 — per edit, what the edit changed selects the check

| The edit… | Check | Owner |
|---|---|---|
| adds a claim about code, a tool or the system | Read the source or run the command before writing it; a measured claim carries its date and how to refute it. Nothing shows the read happened; Phase 2 catches a dead symbol or path only | `documentation.md` §§ 2.2, 2.10 |
| adds a census count — one that would change without anyone touching the document — a line number, or "around line N" | Delete it, or name the command that produces it. A structural number or a dated measurement stays | `documentation.md` § 2.3; `skill-method.md` § The method |
| states a rule that exists elsewhere | Edit the home; leave a pointer, not a copy | `documentation.md` § 2.1; `CLAUDE.md` rule 14a |
| adds history, pedigree or "why" prose | Apply `provenance-split.md`'s test: move a clause only when deleting it changes nothing a run would do, to the history file its § Scope names | `documentation.md` § 2.8 item 4; `skills/_shared/provenance-split.md` |
| removes why-prose its history file already holds | Delete it; nothing moves | `skills/_shared/provenance-split.md` |
| moves text | Move it verbatim. Check each moved block with `${CLAUDE_PLUGIN_ROOT}/skills/_shared/quotation-check.sh <file holding git show HEAD:<doc>> <file holding the block>`: 0 is a match, 1 a miss, 2 the check did not run. It ignores line wrapping and `>` markers, so a re-wrapped block still matches. A destination that joins blocks which were apart in the source fails as one block; check each source block on its own. After committing a move out of a `SKILL.md`, run `${CLAUDE_PLUGIN_ROOT}/tools/move-check HEAD`: it lists a missing pointer, position words (*above*, *here*, *this file*) in the destination, and a housekeeping label that went nowhere. It judges none of them. An instruction written afresh after a move meets the *adds a claim* row | `skills/_shared/provenance-split.md` § What a move must preserve |
| corrects a false or over-broad claim | Delete first; write a replacement only if the document needs one. Whether it needs one is judgement, and nothing checks it | `documentation.md` § 2.8, *Delete first, write second* |
| trims a history file's own framing prose | Keep only what the rule does not say; the entry names its rule | `skills/_shared/provenance-split.md` § Scope |
| adds a sentence | Keep it short, one claim per sentence, and every pronoun still has its noun | `skills/_shared/writing-documents.md` rule 4; **nothing checks it**, so re-read each new sentence once for a second claim |
| adds a rule | Say what checks it, or that nothing does | `documentation.md` § 2.9 |
| adds a date | Absolute, never "today" or "last week" | `documentation.md` § 2.6 |

**A project rule that contradicts a row governs** — a project that keeps
counts or dated figures on purpose, say. Follow it and say which you
followed in the commit body (`CLAUDE.md`, opening paragraph). **A dated measurement a document
keeps on purpose is not history**; `provenance-split.md` § The test settles it.

**A row fires on the edit, not on the file.** A count already in the file
that this edit did not write is out of scope (§ Scope, *stale text*). In a
history sweep, the history row decides a clause first; a count in a clause
that moves goes with it.

## Phase 2 — once the batch lands, before the commit

1. **An edit that adds no link, path, symbol, count, version or quotation
   can break none of these checks**: say so in the commit body and skip
   this step.
   **Otherwise run `check-doc-facts`** over every document the batch changed
   (`documentation.md` § 9.0). `--checks` may narrow it to the checks the
   edit can break (`links` covers anchors); name the checks skipped. That
   choice is judgement, and nothing checks it. A project's own docs checker,
   or a script running the same check, may stand in for the checks it runs;
   the rest run here or are named as not run. Name the stand-in in the commit
   body. `python3 ${CLAUDE_PLUGIN_ROOT}/tools/check-doc.py <files>` is one such script,
   and needs no skill loaded: it says on stderr which of its checks did not
   run. A spec or plan still takes `check-doc-facts`, for `spec_lint`. A finding on text this batch wrote is fixed now; one on text it did
   not write is reported to the user.
2. **Re-read the diff against Phase 0's quoted purpose.** A hunk that serves
   neither the purpose nor the agreed design is reverted. Nothing checks this
   re-read.
3. **Name this run's checks in the commit body, on a line opening
   `write-doc:`**, before the commit; a pushed commit should not be amended.
   `hooks/skill-trace.sh` warns when a commit changing a document has no
   such line.

## What it does not do

- It does not check prose quality. Short sentences are the one style rule it
  names, and nothing verifies them.
