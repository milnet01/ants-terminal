---
name: write-test
description: "Write the test that fails before the fix, and prove it red by running it — regression for a fix, conformance for a feature. Use for \"write a test for this bug\", \"lock this behaviour\", \"add regression coverage\". A test added beside a small fix: read ${CLAUDE_PLUGIN_ROOT}/skills/_shared/small-edit.md instead. Doesn't write the fix or judge existing tests."
argument-hint: <bug or behaviour to lock, optionally including a buggy commit SHA>
allowed-tools: [Read, Grep, Glob, Bash, Write, Edit, Agent, mcp__ants__mutation_probe]
---

> Pack root: `${CLAUDE_PLUGIN_ROOT}`. In this pack's other files, `<pack>/` means that folder. `<scratch>/` means a working folder of your choice, outside the project.

# write-test

> **Purpose — so that a test exists which fails for the right reason.**

Every rule below traces to that sentence, or is labelled as not tracing.
**"For the right reason" is the half
that costs something.** A test that exists is cheap. A test that goes red is
nearly as cheap. A test that goes red *because the behaviour under test is
broken* — rather than because the build failed or a fixture was missing — is
the only one that will still be doing its job in a year.

`workflow.md` § 6 condition 1, and nothing else in the item-building family
owns it.

**First run: `<author-machine>/docs/write-test-first-run-2026-08-14.md`.**

**Why a rule here reads as it does: `references/rationale.md`.** Loaded on
demand; it covers this file and `agents/test-writer.md`. *(Declared
housekeeping: it points a reader at the history, and no run differs without
it.)*

**Live run under the derivation method, with the tool envelopes:
`<author-machine>/docs/write-test-live-run-2026-08-22.md`.** Five mutants against a
real suite, and the run that found Q3 is no longer unverifiable.

## What it must answer

**Q1 — Does it fail before the fix, and for the reason claimed?** Not a compile
error, not an import error, not a missing fixture, not a typo in the path. Every
one of those exits non-zero and reads as red.

**Q2 — Does it assert observable behaviour rather than the current
implementation?** `testing.md` § 3 owns the rule; this is the moment it is
decided, because after the test is written nobody re-opens the question.

**Q3 — Would it fail again if the defect came back?** The red run proves it
catches *this* instance. A test pinned to how this instance happened to
manifest — an exception type, a log string, a specific count — can go green
against the same defect arriving by another route. **A "flag is false"
assertion over JSON or a dict passes on an ABSENT key too**, so assert the
key's type first (Ants Terminal, 2026-09-28).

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

- **Q1:** the red run decides whether the test fails. Whether it fails *for
  the reason claimed* is decided by reading Step 4's table, and no machine
  decides that.
- **Q3:** the probe decides it for the mutations written, and only where a
  green baseline exists. Step 4 carries the probe and both limits.
- **Q2:** nothing mechanical decides it.

## This skill has no `check-` counterpart, and the run is why

Every other `write-` skill pairs with a mechanical half — `write-spec` runs
`check-doc-facts`, and `write-code`'s counterpart is `check-code`, **live since
2026-08-15**. This one is the rule's
single exemption (`charters.md` § Building an item). Stated carefully because
the pairing is charter language, and both halves of it are live today. **Its deliverable
is a run, not an artefact**, and the run *is* the check: a test that does not
go red before the fix has failed the only mechanical test there is.

**The consequence is the one design decision in this file.** A `write-` skill
may delegate the authoring; it may not delegate its own check. So the subagent
writes the contract, the test and the build wiring, and **the red run is
performed here, by this skill, on the real tree** — never accepted from a
report. The predecessor read the red run out of its subagent's summary, which
is the same act as taking a check's word for having run.

**On this machine the author may not BUILD either, and that is a machine fact
rather than a preference.** A compile inside a subagent has crashed `cc1plus`
here, so the dispatch asks for source and wiring only; every compile and every
run happens in this session. Reported 2026-09-26 from a live audit. **Scope: a
project whose tests need compiling.** An interpreted suite has no build step for
the prohibition to fire on, and the red run still belongs here regardless.

## Scope, and what it may not fire on

**In scope: any change that ships behaviour**, whatever its `Kind` — the scope
line in `testing.md`'s preamble, which is not a numbered section. A bug fix, a
new feature, a fixed audit finding. **Also a request to lock behaviour that
already ships untested.** It usually has no reachable broken state, so it is
Route 4 and is reported unproven.

**Nothing mechanical decides whether a change ships behaviour.** Said plainly,
because this file declares its other judgement calls and silence here would
read as a check.

**Out of scope, and it must refuse rather than oblige:**

- **A refactor.** `testing.md` § 8 — refactors get no new tests; keeping the
  existing ones green is what makes them refactors. A request to add one is a
  sign the refactor uncovered untested behaviour, which is its own item.
  The refusal fires on a test requested as part of the refactor. A separate
  request to lock that pre-existing behaviour is in scope. So is a refactor
  that fixes a review finding: § 8 gives it the finding's test.
- **A documentation-only change.**
- **A description too vague to pin to a contract** — *"there's a bug in the
  UI"*. **The bar, so this is decidable rather than a feeling: you can name
  one input and the observed result it produces, and say what the result
  should be instead.** Nothing else is required — the file or function is
  useful and a guess is fine, a buggy SHA is a bonus. Below that bar, ask
  rather than dispatch: a subagent handed no contract invents one. Where you
  have the input and the two results but nothing else, that is enough; where
  you have a file name and no input, it is not. **Where the behaviour does not
  exist yet, the observed-result half does not fire** — there is no observed
  result. The bar there is one input and the result it should produce.

**The predecessor was narrower than this and the widening is deliberate.**
`/feature-test` scaffolded feature-conformance tests only, in the
`tests/features/<name>/` shape. Condition 1 is not that narrow, and nothing
else in the family covers the rest — so a unit-level regression test for a
one-function fix had no owner and arrived, if at all, as a side effect of
writing the code.

## Explicitly not its job

Each exclusion names the owner. An unowned exclusion is how the work comes
back. (**Named in Run housekeeping.** It binds whoever edits this file, not a
run.)

- **Judging tests that already exist** — `review-tests`, live since
  2026-08-18. Whether the suite is valid and fast is a different
  question from whether this one test goes red.
- **Running the feature end to end** — `verify-delivery`, live since
  2026-08-31. Opposite directions: this produces a test, that produces a
  verdict.
- **Writing the fix** — `write-code`. Where the test fails on a tree that
  holds the fix — the agent's run, or Route 2's run after the restore — say
  so and go to Step 5. Do not reach for the code.
- **Deciding which kind of test this is, on any ground of its own** —
  `testing.md` § 5 for the kinds and § 8 for which one this change owes. Read
  those; do not restate them here. (**Named in Run housekeeping**, with the
  § Rules bullet that states the same prohibition.)
- **Deciding whether the item needed a spec** — `spec-format.md` § 1, via
  `write-spec`. The contract beside a test is not that document.
- **Putting the test's contract through the contract gate.** Global rule 14
  gates only a new spec, so a test's own contract gets none, wherever the
  project's pattern puts it. A self-read is sufficient. An `INV-N` clause appended to a
  full spec is not excluded: say in Step 5's report that the spec was
  amended.
  **This one is here to save a cold read, not to make a test fail for the right
  reason** — it is listed with the exclusions because that is where a reader
  looks for it, and it is named in Run housekeeping as not tracing.

**The grant is for reading the tree, authoring the test, and running it.**
`Write` and `Edit` serve inline authoring (Step 2) and nothing else. They may
never touch the fix. Outside inline authoring they may not touch the test, its
contract or its build wiring either. A change to any of those — an assertion
Step 4 finds pinned, a test Step 3 says to rewrite — goes back to Step 2. **This rests on
the run.** `Bash` can make the same edit, and nothing downstream can tell
whether the prohibition was broken. `Agent` dispatches `test-writer` and
nothing else.

## Arguments

```
write-test <description>                        the common case
write-test <description> --sha <buggy-sha>      the broken state is a commit
```

## Procedure

### Step 1 — Settle what is being tested, and whether anything is

Read the request as written. Check it against § Scope above; refuse there if it
belongs there.

**Then settle the kind against `testing.md` § 8**, which pairs a change with
what it owes. § 5 says what each kind costs and how it is labelled. Read them
there.

**Locate the broken state before writing anything, because Step 3 needs it and
it is cheaper to find now.** Four cases, and which one holds decides Step 3's
route:

- **The code does not exist yet, or the defect is still live in the tree.**
  Route 1. Nothing to revert — run the test and watch it fail.
- **The fix is uncommitted in the working tree.** Route 2 — **but only where
  reverting it reverts THIS fix.** A working tree holding many unrelated fixes
  is the common shape late in a session, and stashing the file reverts all of
  them at once: the suite then goes red everywhere and proves nothing about
  this behaviour. Check what else **every file the revert would touch**
  carries before choosing — the stash takes the set, not one file. **Whether
  another hunk belongs to THIS fix is judgement, and nothing decides it.**
  Where they carry more, treat it as Route 4 and reach for `mutation_probe`,
  which changes one source line rather than a file. **Copy each file the probe
  will mutate before it runs, and compare afterwards**: it writes to the same
  working tree, among the user's uncommitted work. On a mismatch, restore from
  the copy and report it. The verb reports `restored_clean` itself; the copy
  covers a probe that dies before it can. A `restored_clean: false` takes the
  same branch as a mismatch. **This fires on every probe run
  against a live tree holding uncommitted work**, not only this downgrade.
  Step 4's probe under Route 2 is one: it mutates the user's uncommitted fix. `write-code` warns against the whole-feature revert for the
  same reason.
- **The fix is committed, and a buggy SHA exists.** Route 3.
- **No reachable broken state.** Route 4, and it has a different honest
  outcome. Two shapes reach it: behaviour that has never been violated, and a
  broken state that is real but cannot be reached with what is in hand — no
  SHA, no revertible edit. Both are unproven, and for the same reason.

**Where two conditions hold at once, take the least destructive route that can
produce the red run.** Route 1 touches nothing; Route 3 works in a throwaway
worktree; Route 2 alone puts uncommitted work at risk. Route 4 is the residual.

**Route 1 is the cheapest and the only non-destructive route.** Which route you
are in is a fact about the tree, not something this skill chooses — **except
the downgrade to Route 4 above**, which is a choice, and Step 5 reports it.
Arriving in
time for it is `testing.md` § 1's order — test, watch it fail, then write the
code — and that order is `write-code`'s to honour. What this skill can do is
say plainly which route it found. Route 1 needs no revert, no stash and no
worktree, so none of Step 3's ways to destroy the user's work are on the table. Routes 2 and 3 are
`testing.md` § 2, *proving a test that arrived late*: the same evidence
reconstructed backwards, at more cost and more risk, because nobody watched it
fail the first time.

Say which route you are in. A run that discovers this at Step 3 has already
written a test it may not be able to prove.

### Step 2 — Author it, by dispatch or inline

**Dispatch is the default. Author inline where a dispatch costs more than it
buys** — one dispatch measured 44–50k tokens (claude-config inbox triage,
2026-10-01). Three cases:

- one test function added to an existing test file;
- an interpreted suite, with the contract already in hand;
- a design not yet made, where the test is how the design gets settled.

**Inline, `agents/test-writer.md` is still the procedure**, and its
deliverable is still owed: contract, test, wiring, lint, and the routes the
defect could return by. Step 3 onward is unchanged. Whether a case fits is
judgement, and nothing checks it; Step 5 says which way was taken.

**To dispatch:** `Agent` with `subagent_type: test-writer`, and the user's description
**verbatim**. It reads original wording for cues — file names, error messages,
version numbers — and compressing them loses signal.

**Verbatim governs the description's wording, not the dispatch's content.** The
dispatch adds what the rules below require — the expected run direction, and
the kind of test Step 1 settled — and adding it is not a breach. The agent's
contract shape and its mocking rules turn on the kind.

**Verbatim is a purpose rule, not housekeeping.** Those cues are what pin the
test to the behaviour actually reported. Compress them and the agent writes a
test for a neighbouring behaviour, which then goes red for the wrong reason.

**Do not pre-specify the framework.** The agent discovers the project's test
pattern from its neighbours in its own first step, and naming CMake or pytest
in the prompt biases it and misleads it outright on a project that uses
neither. **It fires on what the dispatch adds, never on the user's own words**
— a description naming pytest passes through unaltered, under the rule above.

It returns: the contract, the test, the build wiring, a run, the contract's
lint result, and **the routes by which the defect could return**. That is its
whole deliverable — **the lint included**, and **the routes**, which Step 4
needs for the probe and which only the agent's code reading produces.

**And where it returns none of that — the dispatch fails, or comes back with
no test — re-dispatch once with the same prompt, then stop and say no test was
authored.** Never proceed to the red run, and never author one here to cover
the gap: this skill's whole purpose is that a test exists which fails for the
right reason, and a run reporting one when the authoring failed is that
purpose inverted. Inline authoring is chosen before a dispatch, never as a
fallback for a failed one. **Scope: an absent or unusable deliverable.** It does not
fire on a COMPLETE return that reports the test could not be made to fail —
that is a real answer about the code, and Step 5 reports it as what did
not run. **A return missing the test, the contract or the build wiring is
inside the firing set.** Outside it:

- one missing only the lint result, the run or the routes — ask for what is
  missing. On a project whose tests need compiling, the run is not part of the
  deliverable (§ This skill has no `check-` counterpart), and this does not
  fire on its absence;
- one that asks a question instead of writing — answer it and re-dispatch.

**Unusable is judgement and nothing decides it**, which is worth knowing
about half the scope of a rule that stops the run.

**A test sent back from Step 3 or Step 4 is re-dispatched with what the run
printed.** At most twice. Then stop, and report the last run under *what did
not run*.

**Tell it which way that run is expected to go, because Route 1 inverts it.**
The agent's own procedure ends by proving the test green, which is right for
Routes 2, 3 and 4 — the fix is already in the tree there. **Under Route 1 the
defect is live, so a conforming test cannot go green**, and an agent holding
"make it pass" as its exit condition will edit the assertion until it does.
Say in the dispatch that the test is expected to fail and that what it must
confirm is that the test *executes* — reaches its assertions and prints a
diagnosable failure. **Name any interface stubs already in the tree**, or
the agent will expect a build failure where the test compiles and fails on
its assertion.

**A reference build may be handed to the agent**: the path to binaries this
session built, so it can run its test without compiling. It proves the test
executes and nothing more. The red run is still Step 3's, on a fresh build.

**A green-only report proves nothing, and this is the reason the next step is
not optional.** The test may be a tautology. It may assert what the fix was
*meant* to do rather than what it does. Both look identical to a passing run.

### Step 3 — Run it red yourself

This is the deliverable. Pick the route Step 1 settled.

**Route 1 — the defect is live, or the code does not exist yet.** Build, run
the test, capture the output. That is the whole of it: no revert, no stash, no
worktree, and nothing that can destroy an edit the user has not committed.
A *green* run here is the surprise, and it means the test is not reaching the
defect — go back to Step 1 before touching the assertion. **Where the
defect needs a condition the run lacks — load, timing — an idle run
goes green.** Then the red run is a reconstruction: inject the condition,
and say in Step 5 how. **Where the code
does not exist yet, a compiled test reaches red only once the code's
interface exists.** Until then it fails to build, which Step 4 does not count
as red. **Where the code does not exist yet, read `references/stand-in.md`
before the red run.** It holds the stand-in and what a stand-in cannot prove.

**Routes 2 and 3 — the fix is already in the tree, uncommitted (Route 2) or
committed with a buggy SHA (Route 3).** Before reverting anything or adding a
worktree, read `references/reconstruct.md`. It holds both routes: the revert
or the worktree, the rebuild on both sides, and the restore.

**Python's bytecode cache can serve stale code too.** It keys on the source's mtime to the
second and its size. A same-size change written in the same second as the
cached one is served from the stale cache. Measured 2026-10-01: a module
mutated, then restored within one second, ran as the mutant; with
`PYTHONDONTWRITEBYTECODE=1` it ran as written. Set it on every run that follows
a source change — Route 2, Route 3, and Step 4's probe.

**Route 4 — no reachable broken state.** Then say exactly that: **this test has
never been observed to fail, so it is unproven, not verified.** Do not describe
it as regression-locked, and do not offer the green run as a substitute. An
unproven test honestly labelled is worth having; one labelled as proven is
worse than none, because it stops anyone else from checking.

### Step 4 — Read the failure output, and decide whether it is the right red

**A non-zero exit is not a red run.** Open the output and name what failed.

| What the output shows | Verdict |
|---|---|
| The assertion, with expected and actual | **Red.** This is the one. |
| A compile or import error | Not red — the test never executed |
| A missing fixture, file or path | Not red — the harness failed, not the code |
| The test binary not found, or zero tests matched | Not red, and the loudest false positive — see below |
| An assertion, but not the one the invariant names | Not red *for the right reason* — the test is catching something else that is also broken |
| An earlier gate refused the call — a dispatcher rejection, a missing required argument, a permission denial | Not red — nothing under test ever ran. Reported 2026-09-26, where a `caller_cwd_required` refusal made a new MCP test look red. Reads like the code failing, and a test locking a REFUSAL is the case to watch: the refusal you want and the refusal you got are both non-zero exits |

**Output matching no row is not red.** A crash, a hang or a signal is the
harness or the code dying before an assertion was reached. It is not red, and
like rows 3 and 4 it is diagnosed here first: find the cause before deciding
whose it is.

**Read the count of tests that actually ran; do not read the exit code.**
Row 4 said *"a name filter that matches nothing reports success at both ends"*.
That is true of some runners and false of others, and stating it absolutely
sends a session looking for the wrong signal. Measured 2026-08-22 on a real
suite: `pytest -k <no-such-name>` exits **5**, and a named file that does not
exist exits **4** — neither is success, and pytest prints `36 deselected`.
`ctest -R` with no match is the runner the original sentence was drawn from,
and `focused_test`'s own description confirms the hazard is real there:
it *"never reports green from a run that matched no tests"*, which a wrapper
only needs to promise about a runner that does. **On a collecting runner that
reports a count, the count is the signal and the exit code is not.** A
standalone test program — a shell script or a compiled binary invoked directly,
which is one of the two shapes this skill's own agent authors — reports no
count, and there the exit code plus the printed case is all there is.

**Rows 2 and 5 mean Step 2's output is wrong and go back**, with what the run
actually printed. It does not mean the test is nearly right. **Row 2's
send-back does not fire under Route 1 while the code under test does not yet
exist.** There a compile or import error is expected (Step 3, Route 1), and it is still
not red. **That decides the
test's correctness and nothing else** — row 5 is also evidence of a second live
defect, which is a finding to report rather than something this step disposes
of. **Row 5 does not fire on the same defect's earlier symptom**: an
assertion before the named one, tripped by the same cause. That is red.
Name the assertion that fired, and why it shares the cause. Which case
holds is judgement, and nothing checks it.

**Rows 3 and 4 are diagnosed here first. They are as often yours.** A missing
fixture or a binary that is not there can come from the agent's wiring — or
from your own build invocation, your filter, or a stale tree. Under Route 2 a
stale binary is *definitionally* yours (`references/reconstruct.md`). Re-dispatching
cannot fix a cause that is not in what the agent wrote. Find the cause, then
send it back only if it is.

**Then Q3, by measuring.** Does the assertion name the behaviour, or an
artefact of how this instance surfaced? A pinned exception type, a matched log
line, a count that happens to be four today. Reading for that is what this step
used to do; `mcp__ants__mutation_probe` decides it:

```
mutation_probe  path: <the source the test covers, or the test's own fixture where the defect is there>
                test_command: ["<runner>", "<the new test>"]   # ARGV, not a shell string
                require_green_baseline: true
                mutations: [ … the ways the defect could come back … ]
```

**Where the test is compiled, `test_command` must rebuild first.** The probe
runs the command as given and does not build, so a stale binary survives
every mutation. Wrap both in one argv:
`["sh", "-c", "<build> && <run the new test>"]`. For Python, prefix
`["env", "PYTHONDONTWRITEBYTECODE=1", …]` (Step 3). On pytest, pass no `-q`
and add `"-o", "addopts="`: a project `addopts` holding `-q` doubles yours,
and `-qq` prints no pass count, so the probe refuses `baseline_unreadable`.

**Where the test's only signal is its exit code** — a plain binary or a shell
script — the probe cannot read a count and refuses the baseline
(`baseline_unreadable`). Until Ants ANTS-4835 ships, wrap the run so it prints
a count the probe parses:

```
["sh", "-c", "out=$(<run> 2>&1); rc=$?; printf '%s\n' \"$out\";
  if [ $rc -eq 0 ]; then echo '1 passed';
  elif printf '%s' \"$out\" | grep -qF '<the assertion's failure text>'; then echo '1 failed'; fi;
  exit $rc"]
```

The third element is one string; its line breaks are for reading. **Key the
failure count to the assertion's own text, never to the exit code.** A crash then prints no count and the probe reports it `broken`, not
`killed`.

**Write one mutation per route the defect could return by**, not one per line
of the file. **A route gated by a setting needs a control**: a case where the
setting visibly changes the reply, or its mutant survives a green suite (two
did on Ants Terminal, 2026-09-28). **Where a rebuild outlasts the verb's
`transport_budget_sec`, or the verb's calls cost more tokens than the run is
worth**, run the same procedure out of band, and report it the same way.
**Prefer mutating a COPY of the tree**: copy it to scratch on a real disk
(`CLAUDE.md` rule 17a), mutate there,
rebuild, run, and delete the copy. The live tree is never written, so there
is nothing to restore. **Mutating the live tree in place** — copy the file,
mutate, rebuild, run, restore, byte-compare — is the fallback. **There the
restore must give the file a new mtime** (plain `cp` or `touch`, never
`cp -p`): the source is then byte-identical while the build keeps the
mutant's object, and byte-compare cannot see that. **The agent's report names those routes** — it did the code
reading that finds them. Step 2 asks for them where the report has none. **The probe decides whether the mutations you wrote were caught,
never whether you wrote the right ones** — the set's completeness is judgement
and nothing measures it. A mutation `killed` says the test catches that route. A mutation
`survived` says it does not, and the verb says so in words — **but first ask
whether that mutant changed behaviour at all**: one half of a two-part change
can be neutral on its own. `inert` means the
mutation changed no bytes and **no test was run** — never read an inert
mutation as coverage.

**Set `require_green_baseline: true`.** A mutant "dying" against a suite that
was already red proves nothing.

**So this step fires only where a green baseline exists, and under Route 1 none
does.** The defect is live and the new test is red — that is Step 3's
deliverable — so the probe refuses the batch. **Q3 is then undecided until the
fix lands**, which is a fact about the route rather than a gap in the run.
Step 5 reports it under *what did not run* as the route's, not as a gap.
Routes 2, 3 and 4 all reach this step with the fix in the tree.

**A defect that reproduces only on another platform is decided there.** The
local baseline is green whatever the mutation, so a local probe proves
nothing and is not run. Q3 rests on the red/green pair on the target
platform, and the report says so.

**A refuse-before-writing invariant needs an unchanged-state assertion.** A
mutant that moves the refusal later still raises, so only a check that
nothing was written or removed kills it. Measured on Deedbox, 2026-09-28.

**Scope, and what this probe may not fire on.** It probes *this test's* Q3, on
the source *this test covers*. It is not a coverage survey of the project, not
a verdict on tests that already exist — that is `review-tests` — and it is not
a substitute for Step 3. **A surviving mutant is not automatically a defect
either**: the measured case was a warning string whose wording nothing asserts,
which is the *right* answer. What it decides is whether the assertion is pinned
to this instance; you still say which routes mattered.

**Under Route 4 it is the only evidence available**, and it does not change
Route 4's verdict. A test that has never been observed to fail is still
unproven; a probe tells you it would notice *that* mutation, not that the
behaviour was ever violated.

**Do not reach for `focused_test` here.** It is ctest-only, it runs against the
existing build without rebuilding, and Step 3 turns on rebuilding both sides —
a stale binary is the failure mode that step is written against.

If the defect could return by another route and leave the assertion green, say
so and send it back to Step 2 with that route now — this is the last moment
anyone looks. **Then Step 3 runs again**: the captured red run was produced by
the old assertion, and Step 5 reports that run.

### Step 5 — Report, and say what did not run

Pass the subagent's summary through **verbatim**; do not re-summarise it.
**Scope: the record a caller or a later session reads.** Where the reader is
the user, lead with a plain-language summary (`CLAUDE.md` rule 0), and keep
the agent's summary below it, verbatim and marked as the agent's. Add, in
your own words:

- **Whether the test was authored inline or by dispatch**, and under inline,
  which of Step 2's cases applied.
- **A Route 1 stand-in, where one was built**, and where a stand-in was unsafe,
  that the red run proves absence only.
- **A spec this run amended**, where an `INV-N` clause went into a full spec
  (§ Scope's contract-gate bullet): say so.
- **The red run**: the command, the route, and the failure output. Not a claim
  that it failed. Where Step 3 injected a condition, name it and how. **Under Route 4 there is no red run** — report the route
  and say so; the bullet does not fire beyond that.
- **Whether the route was reached by Step 1's downgrade.** Wherever a probe
  ran against a live tree holding uncommitted work, that the probe's files
  matched their copies afterwards.
- **The restore**, if Route 2: the exact files stashed, and that green was
  re-confirmed after the pop. **And on any green run from a reconstructed
  broken state, Route 3 included: the line `references/reconstruct.md` asked you to name.** Without
  it that rule leaves no trace and nothing can tell it was applied.
- **What did not run.** Route 4's unproven state. A build system whose wiring
  the agent could not infer. A red run you could not get. **Those three are
  examples, not the closed set**, and completeness is the operative half of
  this bullet: **an unstated gap reads as coverage** — here, as the one thing
  this skill exists to produce. **Nothing detects an omitted gap**, so this
  rests on you.
- **The Q3 probe**, if Step 4 ran one: the mutations, and each verdict. A
  `survived` mutant is reported whether or not you judged it a defect —
  the verdict is evidence; state your judgement beside it.
  Where no probe ran, that is a gap and belongs in the *what did not run*
  bullet above — except under Route 1, which Step 4 settles.
- **That the test is visible to git.** **A test the repository cannot see is
  not a test that exists**, and every other line of this report would still be
  true. Both checks read the failing case as success unless you know what you
  are looking for, so the pass condition is stated rather than implied:
  - `git status --short <the test paths>` **must print a line for each path**
    — any status: `??` untracked, staged, or modified. Empty output is the
    failure, and it exits 0 either way.
  - `git check-ignore -v <a test path>` **must print nothing and exit 1.** A
    printed rule with exit 0 means the path **is** ignored.

**The commit body names this run's checks on a line opening `write-test:`**
— the route and the red run, say. Without it, `hooks/skill-trace.sh`
denies a commit of source files once and warns on a document.

**Where a fix exists uncommitted, commit the test with it** — `testing.md` § 1
step 6. Under Route 1 there is no fix yet, so the test is committed on its own
and the fix follows; that is the order working, not an exception to it.
**Two cases commit the test with the fix instead:** where the red run
happens only on another platform, so a test-only commit is a knowingly red
CI commit; and where the project's commit subjects have no form for a
test-only commit. Say which in the report. **It
does not fire where the fix is already committed or does not exist** —
Route 3, a Route 4 not reached by Step 1's downgrade, and Route 1, which the
sentence above governs. There is nothing to pair with. **A test that
arrived late is § 2, not § 1** — § 1's exceptions are *no test at all* cases
(generated code, a marked spike), as are the two it places outside itself
rather than excepting (a pure refactor, a docs-only change, neither owing a
commit-body line). None covers a late test, so there is no note owed for one. Recorded
because this file claimed there was. (**Named in Run housekeeping**, this
paragraph and its note clause both: commit pairing is workflow discipline, and
the red run has already happened either way.)

## Run housekeeping — useful, and NOT purpose rules

Named as a group so they are not defended as though they traced. Remove any of
these and a test still exists that fails for the right reason.

**Membership is judgement and nothing decides it.** A row is re-tested against
that sentence whenever its rule is edited — one sat here wrongly, and
`references/rationale.md` records which. Nothing shows the re-test happened.

| Rule | What it actually serves |
|---|---|
| Not re-summarising the agent's report | Token cost, and not laundering its claims through your voice |
| Trapping the worktree cleanup | Not leaking `/tmp/pre-fix-*` directories |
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

## What this skill is NOT

**Not a proof by assertion.** *"I am confident it would have failed"* costs
nothing to write and carries no evidence. That sentence is the substitution
Step 3 exists to block.

The other three — not a test reviewer, not a feature verifier, not a fixer —
are in § Explicitly not its job, with their owners.
