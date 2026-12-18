# Amending a spec in place (`write-spec` Step 1 item 4 and Step 8)

An amendment edits a spec that already exists. It needs a few of
`write-spec`'s steps, not all of them. **Read this and load `write-doc`;
`write-spec` itself need not load.** `write-doc` satisfies the edit hook.

Each line names the step that owns it. **Where a line and its owner
differ, the owner governs.** Open the owner when a line does not settle
your case. *(Declared housekeeping, with the paragraph above: reading cost
and this skill's integrity.)* Steps 1 to 7 are in
`references/writing-the-spec.md`, Step 8 in `references/fold-back.md`, and
§ Rules in `SKILL.md`.

## Which route you are on

- **A new item changes what spec A's clauses say, before anything is
  built.** Step 1 item 4. Amend A in place.
- **Implementation proved a clause false.** Step 8 — read
  `references/fold-back.md` too. First settle which is
  wrong.

## The checklist

1. **Invariants.** Add new ones after A's last one. Withdraw or annotate
   the ones this change retires. Never renumber. (`SKILL.md` § Rules)
   **An amendment that adds a clause or a claim reads
   `references/drafting-rules.md` whole, before writing it.** Its rules
   govern any new text: grounding, counts, and clauses you cannot run. A
   correction that adds neither does not read it. Where every new clause
   cites a test already written and passing, or written in this
   commit and seen red then green, read only its § Grounding
   claims and § Writing contracts down to § Clauses with nothing to run. (Step 3) **A few-line
   amendment takes `<pack>/skills/_shared/small-edit.md` instead of this
   file where it adds no invariant or count, and no test contract but ones
   whose tests are already written and passing, or written in this
   commit and seen red then green.**
2. **Link both ways (item 4 only).** The loop-log row below names the
   item as its origin. The item's roadmap body names A's path. (Step 1
   item 4)
3. **Step 4, cut to what an amendment can break:**
   - `check-doc-facts`, as `write-doc` Phase 2 runs it. An edit that adds
     no link, path, symbol, count, version or quotation skips it.
   - The cross-reference pass, only where the edit adds or withdraws an
     invariant or a test. Then every invariant still has its *What checks
     this* row and its tests-section entry, both ways.
   - Re-run the command behind any count the edit writes or changes.
   - The neighbour read, always: does the new text contradict the passage
     beside it? A sentence the change makes false is yours to fix, in any
     document, whether or not the spec's cross-document list names it. Say
     so in the commit body.
   - **Not owed:** the size and split call, and the full §0 walk. Nothing
     splits a spec once its loops have begun (`spec-format.md` § 5.4).
     Walk only the §0 items the new text raises.
4. **No gate.** An amendment gets no automatic review (`CLAUDE.md` rule 14);
   the user can ask for one. (Step 8 item 2)
5. **The loop-log row.** A labelled non-review row, per Step 5: a label a
   reader can tell from a loop (the corpus uses `impl`, `4-merge`,
   `4-tail`), and a statement that
   no reviewer was dispatched. Copy the row shape from A's log. Write it
   with `spec_log op:append_loop`, passing the log's own file as `path`;
   given the spec's `id`, the verb writes into the spec. Rows still inline
   in the spec move to that file first (`documentation.md` § 9.1).
   **A history note in prose is not loop rows: leave it where it is**
   (`skills/_shared/writing-documents.md` rule 1).
   `review-contract` writes its own loop
   rows; do not write those. **A spec with no loop log: say so in the
   commit body, and start none.** Nothing checks this. (Step 5; Step 8
   item 3)
6. **Step 8 only:** where the finding moved a design premise rather than a
   detail, say so in the alternatives section. (Step 8 item 4)
