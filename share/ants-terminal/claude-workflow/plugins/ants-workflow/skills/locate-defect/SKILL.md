---
name: locate-defect
description: "Turn a vague bug report into one subsystem, one file:line and one testable hypothesis. Use for \"X doesn't work\", \"clicking Y does nothing\", \"where does this live?\". Locates only. Fix: write-code. Test: write-test. Static-analysis output: check-code."
argument-hint: <bug description / user report>
allowed-tools: [Read, Grep, Glob, Bash, mcp__ants__workspace_search, mcp__ants__codebase_index, mcp__ants__find_definition, mcp__ants__find_caller, mcp__ants__find_sources, mcp__ants__trace, mcp__ants__file_outline, mcp__ants__read_region, mcp__ants__spec_query, mcp__ants__git_state]
---

> Pack root: `${CLAUDE_PLUGIN_ROOT}`. In this pack's other files, `<pack>/` means that folder. `<scratch>/` means a working folder of your choice, outside the project.

# locate-defect

> **Purpose — so that a vague bug report becomes one subsystem and one
> testable hypothesis, fast.**

Every rule below traces to that sentence, except those § Run housekeeping
names.

**First runs: `<author-machine>/docs/locate-defect-first-run-2026-08-13.md`** — two
real reports, 0 and 2 files read, half of one closed by an already-shipped fix.
**Both targets were C++, and that is why neither run reached what the third
did.**

**Third run: `<author-machine>/docs/locate-defect-live-run-<project>-2026-08-21.md`** —
one report on a Python and shell project, one file read, and the located answer
corrected a premise in the report itself. It carries the tool envelopes behind
steps 2, 4 and 6.

**A bug report comes here before `superpowers:systematic-debugging`** —
`CLAUDE.md` § 20a owns that routing. Take that skill's hypothesis *inside*
this one: step 7 and the `Confirm by:` field. Reproducing and bisecting
confirm a cause; this skill stops at a testable one. Proving the bug is
`write-test`'s.

## What it must answer

1. **What in this report can be searched for?** Quoted labels, symbols, paths,
   error text, the verb of the bad behaviour.
2. **Where does this behaviour live?** A file and a line.
3. **What is the smallest change that would confirm the cause?**
4. **Does a contract already name the invariant this breaks?**
5. **Is this still locating, or has it become investigating?**

An answer to 1 through 4 is a finished run. 5 is asked throughout and may end a
run before the others are answered.

**1 and 5 were added 2026-08-21, and the list previously closed itself** — *"an
answer to all three is a finished run; there is no fourth question."* The
purpose names four jobs and the three questions covered two: step 1 answers the
vague-to-searchable job and § The file budget with § Stop conditions answer
*fast*, and neither keyed to any question on the list. Both plainly trace, so
the defect was the list's length rather than the checks
(`<author-machine>/docs/locate-defect-live-run-<project>-2026-08-21.md`, finding 4).

## Not its job

- **Writing the fix — `write-code`.** This skill has no `Edit`, so a diff it
  proposes is an offer it cannot keep. The predecessor showed one "if it's
  truly a one-liner" with the same tool list; that is the defect this skill was
  rebuilt to remove. **Name the `file:line` and stop.**
- **Writing the test — `write-test`.**
- **Static-analysis output — `check-code`.** A user-reported bug and a tool's
  finding are different shapes and must not share a path.
- **Investigating.** See § The file budget. Past it, this is a different job
  and says so rather than continuing.

## Procedure

1. **Pull the keywords out of the report.** Quoted UI labels (these appear
   verbatim in source), function or class names, paths, error text, and the
   verb of the bad behaviour — *hangs*, *elides*, *ignores*, *fires twice*.

   **A report whose evidence is a count from a log: re-count it by episode
   before searching.** A retry writes one failure many times, so a count of
   lines can overstate the failures. Group the lines by episode or state
   first; the new count may change what the report is about. Measured on
   a project, 2026-09-30: 464 failed bot relocations were 118 episodes.

2. **Search narrow, then wide.** Start with the most specific keyword; a UI
   label usually hits one to three files. `codebase_index` or
   `workspace_search` with `files_only`; widen only when narrow returns
   nothing.

   **`find_sources` is the topic-to-files ranker and is C/C++ ONLY.** It takes
   free text rather than a symbol, so it is the right first call when the
   report names no identifier — on a C/C++ project. On any other it returns
   `ok:true` with `files:[]` and `files_scanned:0`, which reads as *nothing
   matches* rather than *this tool does not apply here*. Measured 2026-08-21 on
   a project; the envelope's own `hint` says so and names the two verbs above as
   the replacement.

3. **Read the region, not the file.** `read_region` around each hit. You are
   looking for what owns the behaviour, and what triggers it — a timer, an
   event, a hook, a signal.

   **Where the evidence names the party acted on but not the actor — a
   group, a broadcast, a callback — name the initiator as a separate
   unknown.** The subject may be a bystander. Make the initiator step 4's
   hop. Still unknown at step 7, the hypothesis says so in `Confirm by:`.
   It does not fire where the evidence already names the actor. On
   a project (2026-10-12, GAME-0191) the error named the group
   members acted on, the initiator never logged, and the first hypothesis
   named a true but secondary cause.

4. **Walk the call graph one hop.** `trace`, once per symbol a step-3 hit
   names. Do not recurse. A fallback below replaces that call; it is the
   same hop, not a second one.

   **One call gives both directions**: it returns the symbol's definition,
   with its end line, beside every caller and its calling line. It lists
   other references by kind, and tests and docs apart. Its `not_covered`
   list names what it could not follow. On a short generic name, give the
   scope (`Foo::update`) to narrow the definitions — a bare `update` matches
   every class that has one.

   **If its reply says `walk_capped`, it stopped before the whole tree** and
   may have missed the definition (seen on `${CLAUDE_PLUGIN_ROOT}/`, 2026-10-16). Then
   use `find_caller`, or `workspace_search` on the name.

   **On a language `trace` does not parse, search the symbol's name with
   `workspace_search`.** Its reply lists the languages it scanned.
   UnrealScript (`.uc`) is one it does not (a project, 2026-09-30).
   `read_region` still works there.

   **This step named `find_sources` until 2026-08-21 and that was wrong twice
   over.** That verb maps a topic to files, never a call graph — its own
   description ends *"to list the call-sites of a known symbol, prefer
   find_caller"* — and it ranks C/C++ only, so on a Python or shell project the
   step returned an empty success. `find_definition` resolves a hop *down*, to
   where a symbol is defined; the hop this step describes is *up*, to callers,
   and neither named verb performed it. Both of this skill's 2026-08-13 first
   runs were C++, which is why two runs did not see it
   (`<author-machine>/docs/locate-defect-live-run-<project>-2026-08-21.md`, findings 1 and 2).

5. **Check the history.** `git log --oneline -5 -- <file>` says whether this
   area moved recently. `git blame -L <range> <file>` says why the line is
   there.
   `Bash` is granted for these git reads only.

6. **Read the contract, if there is one.** A matching spec or
   `tests/features/<name>/spec.md` usually names the invariant being broken.
   That is question 4, and it is the one most often skipped.

   **Ask `spec_query` rather than hunting the directory.** With no `id` and no
   `path` it lists every spec the project has — id, title, status, path — and
   with an `id` it returns `invariants:[{id, body, test_surface}]`, which is
   this question's answer in the form the question asks for. Named here
   2026-08-21: the verb was already in `allowed-tools` and appeared nowhere in
   the procedure, so the step was hand-rolled. It was not wrong, which is why
   nothing downstream ever flagged it.

7. **State the hypothesis** — where, why in one sentence, and the smallest
   thing that would prove it.

   **Where the evidence in hand cannot show the answer, Confirm by names the
   tool that can.** A Python `faulthandler` dump shows no native frames. So a
   wait inside C++ is confirmed by a native stack capture (`gdb`,
   `eu-stack`), not by a test.

## Output

```markdown
## Located: <one line>

**Where:** `<file>:<line>` — `<function>`
**Why:** <one sentence>
**Confirm by:** <smallest test or command that would fail>
**Contract:** <spec path and the invariant, or "none — undocumented">
**History:** <last commit touching this, or "stable">

**Next:** <one suggestion — the user invokes it>
```

This template is for a finished run. A stopped run returns what its stop
condition names instead — § Stop conditions, or § The file budget's *say that
and stop*.

## The file budget

**Roughly three to eight files. Past about ten you are investigating, not
locating.** Say that and stop, naming the specific question left open.

The number is the point — it is checkable, where "be fast" is not.
The bound is a judgement, and the count is not reported.

**What it counts: files whose contents were read.** A region read counts as
its file, and a file read twice counts once. **It does not fire on the search
step's hit list** — step 2's `files_only` can return dozens of names, and
naming a file is not reading it. **It does not fire on the contract read**
either: step 6 opens a spec that was never part of the search, and the budget
is about how far the code search spread. **Nor on a tool's reply**: the
source lines in a `trace` reply and step 5's `git blame -L` output are not
a read of their file.

## Stop conditions

- **No hits on any keyword.** List what you tried and ask for a stack trace,
  an error string, or a starting file. Do not widen forever.
- **Several plausible locations, nothing to choose between them.** List each
  with one line of why, and ask.
- **The cause is obvious.** Still stop at the `file:line`. Obviousness is not
  a licence to write the fix.
  This is § Not its job's first bullet, applied.

## Never chain

This skill suggests the next step; the user invokes it. Auto-chaining spends
tokens on work nobody asked for yet. (Not a purpose rule — see § Run
housekeeping.)

## Run housekeeping — useful, and NOT purpose rules

**Named as a group because they do not trace to the Purpose sentence.** Remove
it and a vague bug report still becomes one subsystem and one testable
hypothesis, just as fast. An unlabelled rule that does not trace gets defended
as though it did.

| Rule | What it actually serves |
|---|---|
| § Never chain | Token cost, by its own account. § Not its job already stops the fix, the test and the triage, so the located answer is the same either way |
| § Output's **Next:** field | § Never chain in output form. Remove it and Where, Why and Confirm by are unchanged |
| The routing line, *A bug report comes here before `superpowers:systematic-debugging`* | Routing, which `CLAUDE.md` § 20a owns. No run's output changes for it |
| This section's group label, *A new rule of this kind needs its own justification* and *An absence is not a completeness claim* | How this file is written. They address an editor |

**It stays, because it is worth its cost.** A new rule of this kind needs its
own justification rather than inheriting theirs. **Scope: additions to this
table.**

**An absence is not a completeness claim.** A rule not in this table may trace,
or may never have been assessed — nothing here tells them apart.
