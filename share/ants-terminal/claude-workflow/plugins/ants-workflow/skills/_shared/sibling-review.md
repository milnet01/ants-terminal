# Sibling review — a review that knows the field

> **Purpose — so that a review gets the experience of a project in the same
> field, without paying for that project's conversation.**

A running session re-reads its whole conversation on every step, so asking it
to review costs several times a fresh helper and interrupts its work. Most of
a project's experience is on disk anyway: its `CLAUDE.md`, its specs and
standards, and its memory notes. This file says how to hand that experience to
a fresh reviewer. Asked for by the user on 2026-12-07.

## 1. Find the sibling

Pick one sibling from the same field (§ 4). For a code-quality question —
speed, memory, duplicate or dead code — a project on the same toolkit is the
better sibling. One sibling, not a group: each adds reading to every lane.

## 2. Build the sibling block, once

Read-only. Never edit, commit or run anything in the sibling's tree.

1. **Name the change's topics** in a few words each: the subsystems, file
   types and techniques it touches.
2. **Search the sibling for them**, never read it whole:
   `workspace_search` with `caller_cwd` at the sibling's root, over its
   `CLAUDE.md`, `docs/` and specs.
3. **Read its memory index**:
   `<author-machine>/projects/<sibling root, every / as ->/memory/MEMORY.md`. Open
   only the notes whose line matches a topic.
4. **Write the block**: each excerpt with its file path, under about 150
   lines in all. Leave out anything personal or secret.

No match on any topic means the sibling has no experience to give: skip the
sibling and say so in the report.

## 3. Use the block

- **In a review skill with a shared block** (`review-code`,
  `review-readability`, `review-tests`): append the sibling block to the
  shared block. It costs no extra lane, and the prompt cache serves it to
  every lane.
- **On the fly, when code has just been completed**: § 3a.
- **Anywhere else** (a spec, a document, a change with no review run): one
  fresh helper, `review-lane` on `sonnet` at medium effort, given the
  subject and the block. `review-contract` keeps its own evidence boundary;
  the sibling read runs beside it, not inside it.

Each lane answers these questions as well as its own:

- **S1.** Does the change repeat a mistake the sibling's notes record?
- **S2.** Does the sibling solve the same problem more simply or more
  cheaply — less code, less work per frame or per call, less memory?
- **S3.** Does the change add code that duplicates code elsewhere in this
  project, or leave code nothing calls? Code shared by both projects is a
  candidate for a shared tool: report it to `claude-config`.

A finding cites the sibling's excerpt and the changed line. The sibling's
notes are evidence of its own project, not rules for this one.

## 3a. On the fly

Asked for by the user on 2026-12-07: when code has just been completed, a
sibling reviewer reads it before the commit. `write-code` Phase 2 step 7
runs it.

1. **Build the sibling block** (§§ 1–2) from the change's topics.
2. **Dispatch one `review-lane`** on `sonnet` at medium effort. Give it:
   the task in one line, `git diff` of the change, the changed functions
   whole with their file paths, the gate's output, the test list before and
   after the change, and the sibling block. The lane runs nothing, so it
   judges from this evidence.
3. **Its questions:** S1–S3, then three more.
   - **S4.** Does the change do what the task says, including on empty,
     zero, missing and failing input?
   - **S5.** Would a stranger follow it? `coding.md` §§ 1.3, 1.4, 3 and 4
     are the rules.
   - **S6.** What can you not settle from what you were given? Name the
     smallest probe that would settle it. The author runs each probe before
     deciding the finding.
4. **Fix each finding on code the change wrote**, back through
   `write-code`'s rows and gate. Report a finding on older code; do not fix it.
   **A finding a test or tool could have caught gets that test or check in the
   same change**, so no review has to catch it again. Nothing checks this.
5. **A change made for speed, memory or GPU time is proven by numbers, not
   by the lane.** Its commit carries before-and-after figures, taken as
   `write-code`'s measurement row says, and a check that its output is
   unchanged, byte for byte where the output allows. The lane then reads it
   for S4 and S5 only.

**Review cold instead** — the same lane with no sibling block — where no
sibling note matches a topic. **Run `review-code` instead** where the change
touches security, money, credentials or data deletion, or spans several
subsystems. A project may set its own line in its `CLAUDE.md`; that line
governs.

## 4. Siblings

List your own projects here, by field and by toolkit, so a review can find a sibling that uses the same tools.

## 5. Asking the sibling session itself

Only for a question its notes cannot answer, such as "what does this break or miss for
you?". One message of three lines or fewer, by `CLAUDE.md` rule 18c's
channel. Never ask it to review: that is the cost this file exists to avoid.

Nothing checks that a review used this file.
