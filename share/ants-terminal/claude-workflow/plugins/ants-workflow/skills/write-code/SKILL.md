---
name: write-code
description: "Checks that ride along with the edit loop; each edit's change picks the checks, ending at a green gate. Use before writing a source file, changing a signature, renaming, or editing a spec-named file; or on unbuilt edits mid-session. Not for typos, comments, own version bumps or doc-only edits. A small edit to existing code: read ${CLAUDE_PLUGIN_ROOT}/skills/_shared/small-edit.md instead. Finished code: review-code. Findings list: close-findings."
argument-hint: <the task, or --resume for edits already made>
allowed-tools: [Read, Grep, Glob, Bash, Write, Edit, mcp__ants__workspace_search, mcp__ants__file_outline, mcp__ants__read_region, mcp__ants__read_regions, mcp__ants__apply_edits, mcp__ants__cited_by, mcp__ants__find_definition, mcp__ants__trace, mcp__ants__find_caller, mcp__ants__find_sources, mcp__ants__similar_code, mcp__ants__function_sizes, mcp__ants__duplicate_blocks, mcp__ants__comment_claims, mcp__ants__invariant_check, mcp__ants__spec_query, mcp__ants__task_priors, mcp__ants__project_conventions, mcp__ants__codebase_index, mcp__ants__git_state, mcp__ants__verify_changes, mcp__ants__focused_test, mcp__ants__mutation_probe, mcp__ants__recent_errors, mcp__ants__build_target_for]
---

> Pack root: `${CLAUDE_PLUGIN_ROOT}`. In this pack's other files, `<pack>/` means that folder. `<scratch>/` means a working folder of your choice, outside the project.

# write-code

> **Purpose — so that the shortest correct implementation lands mechanically
> clean, and readable to a stranger.**

Every rule below traces to that sentence, or is labelled in
`references/rationale.md` § Run housekeeping as not tracing.

**Rule history: [`docs/history/write-code.md`](../../docs/history/write-code.md).**

**Scope: the admission test (`references/rationale.md`
§ The admission test) governs what is ADMITTED here, not what a run may
skip.** It is the bar a proposed rule clears to be written down at all. Once a
row is in the table and the edit selected it, the run does it — arguing a
selected row away at run time is the first line of the red-flag table, not an
application of this rule. **Forbidden from firing on a row that declines itself
under a carve-out that row states** — the distinctiveness floors, and every
other branch saying outright that it does not fire and that the run says so.
Declining there is the row working, and reporting it is the check.

**Why a rule here reads as it does: `references/rationale.md`.** Loaded on
demand; no rule lives only there.

## What it must answer

**Q1 — Is this the shortest correct implementation?** `coding.md` § 1 owns it,
and this skill does not restate it. Phase 0's reuse lookup is Q1's mechanical
half: half of "new code" already exists one directory over.

**Q2 — Has every check a tool can decide been run on what this edit changed?**
The emphasis is on the last four words. A tool run over the *project* is a
sweep and belongs to `check-code`; a tool run over *what you just wrote* is
this skill's gate. Same tool, different question.

**Q3 — Does the edit's blast radius reach anything that now states something
false?** A call site, a test, a spec, a config key, a README, a string at the
other end of a rename. Q3 is where the trigger table earns its length, because
the blast radius is invisible in the diff.

**Q4 — Is the premise this edit is built on true, and has what governs it been
found?** The spec that binds these files. The roadmap item's technical claims.
The version the project actually pins. **Phase 0 is Q4's whole answer**, and it
is the only question asked before the first line. An implementation built to a
false premise is not correct, however cleanly it lands.

**Q5 — Would a stranger follow what this edit wrote?** `coding.md` §§ 1.3,
1.4, 3 and 4 own the rules; Phase 2 step 4 asks them of the diff.

## Scope — and it is a scope of *changes*, not of files

**Everything here fires on what this edit changed.** That is the boundary, and
it is the one that keeps the skill cheap enough to run every time.

**Out of scope, with an owner each:**

- **Sweeping what this edit did not touch.**  **The pins this edit writes or
  changes are in scope; the ones it merely walked past are not.** The defects
  that motivated the old rule were real, and every one was found *as a sweep* —
  which is where the check belongs. **The owner is `check-dependencies`, on
  every surface** —
  libraries, runtimes, runner images, container bases and `uses:` action pins
  alike, its questions 1 to 3 being that sweep.
- **Static-analysis sweeps.** `actionlint`, `zizmor`, `vulture`, `shfmt`,
  `typos`, and the workflow-security pass. Owner: `check-code`, whose body
  names them, so this is a handoff rather than a deletion. **The distinction is
  scope, never the tool's name:** a shell
  project's *gate* is `shellcheck` on the file you just wrote, and that stays
  here. `shellcheck` over the repo is `check-code`'s.
- **Building missing tooling.** *"No in-engine capture path means the check is
  to add one."* *"Building the harness is part of the check"* — the second was
  a hand-built replica of the project's own detector. Both turn an edit check
  into a project. **Report the gap and say the check did not run;
  do not absorb it.** An unrun check named is worth more than a check silently
  skipped, and far more than a day spent building a harness the task never
  asked for. **Scope: a capability the project does not have, which a check
  would need built before it could run at all.** It is **forbidden from firing
  on the scaffolding a check's own steps name** — extracting a script body to
  a temp `.js` (Phase 2 step 5, `references/gate.md`), running the old and new matcher side by side
  over the real population, a two-capture pixel diff. Those are the check, not
  a project. The test is whether the thing you are about to build outlives
  this edit: a temp file does not, a harness does. **Which one it is can be
  judgement** — say which way you called it and why. **Nor does it fire
  where the tooling is the task the user asked for**: then it is the edit,
  not a check's prerequisite.
- **Reviewing finished code** — `review-code`; whether a stranger can
  follow it, `review-readability`.
  **Working someone else's findings list** — `close-findings`, which runs these
  triggers per edit and adds the ledger a list needs. **Fan-out review of any
  kind** — see Cost discipline: never a subagent inside the edit loop.

## When to run

**These triggers are a forecast, and nothing outside the run checks them.**

- Before starting any implementation task that will touch more than one file.
- Before writing a new source file, changing a signature, renaming anything, or
  editing a file a spec names.
- Mid-session, on edits already made but not yet built (`--resume` — start at
  Phase 2). **Say what it does not cover.** Phase 1's table was never consulted
  for those edits, so no row was selected, and Phase 2 step 1's *"if none of
  the three fired"* is a determination this run never made. **Phase 0 is skipped
  too** — its four lookups never ran, so Q4 has no answer on a `--resume` run.
  Say both. A report that does
  not say so is indistinguishable from a full one.
- **Already invoked this session? Do not invoke it again** — that reloads the
  whole file. Carry on from where you are.
  **Scope: the same task.** A new task in the same session still owes Phase 0.

## When NOT to run

- **A small edit to existing code** — `skills/_shared/small-edit.md` says
  which, and holds its checks.
- A one-line typo fix, a comment, a bump of **the project's own** version
  string. **The version clause excludes INVOKING the skill for a bump alone.**
  It does not reach a bump made inside a larger run: there the CMake row in
  `references/triggers.md` and the pair list's version seed both still fire, and
  the other version-bearing files are checked. A dependency pin, an action tag
  or a download URL is the **version pin / tag / download URL** row and does run
  — `references/rows/version-pin.md`'s *Before the first edit* section too. **Unless the file is covered by a
  source-scrape test** — read the position-sensitivity note in
  `references/gate-reds.md`, where a comment is enough. **Establishing that
  coverage has no determinate output**: a scrape test anchors on the first textual mention of a
  symbol, so searching for the file's own name need not find the test that reads
  it. Where `source_scrapes` resolves the layout, it names the tests that
  read the file as text; the record holds for the rest. **Where you cannot settle it, run** — the same cheap direction the spec
  row takes.
- **A documentation-only edit** — markdown, prose, a standalone comment block.
  The reason is Phase 2: **there is no gate to offer.** A prose file does not
  build, and no row in the table fires on one. **Scope: prose nothing builds
  from.** Two documentation-only edits DO have a gate and this exclusion is
  forbidden from firing on them — markdown inside a region something else
  extracts (`references/triggers.md` names *"a docs include"*), and the source
  of a generator, whose gate is `references/gate.md`'s *"a doc or image
  generator"*. **Unless a test scrapes the file** — the same carve-out the bullet above states, and it does not care whether the file
  is code.
- Anything § Scope excludes. Each is routed there except *building missing
  tooling*, which has no owner — it is not work this family does.

## Run path — the shortest correct sequence

Each step names the phase that owns it, and the file it reads when that file
applies; open that phase when a step needs more than its line here. The
phases govern on any difference.

1. **Before the first edit, four lookups** — contract (`invariant_check`, then
   `spec_query` on the spec it names), priors (`task_priors`), reuse (`similar_code`), convention
   (`project_conventions`) (Phase 0). Before them, read
   `references/phase-0-held-contract.md` if you hold a verified contract for
   this task; `references/phase-0-conditional.md` if the edit creates or
   renames a file, works a roadmap item, or writes against an external
   library; and `references/rows/version-pin.md` if it will write a version
   pin, tag or release-download URL. On an empty lookup 1, or a zero count
   from `task_priors`, read `references/phase-0-empty-contract.md`.
2. **Per edit** — scan the trigger table's left column, read only the rows
   your edit matches, and say which fired, or that none did (Phase 1). Before
   a fix, a behaviour-preserving change, a diagnostic edit, or any edit
   routed through a path whose existing output must stay the same, read
   `references/red-first.md`. Before calling `apply_edits`, `find_sources`,
   `build_target_for` or `ctest`, read `references/traps.md`. Before writing
   a scrape-test anchor, or when a test or checker goes red on code this edit
   did not write, read `references/gate-reds.md`.
3. **Once the batch lands** — the three deferred triggers, the pair list,
   orphans, then a diff read of the paths you edited (Phase 2, steps 1–4).
4. **The gate**, then the tests covering what changed (Phase 2, steps 5–6).
   Read `references/gate.md` at the gate when the project has no gate command
   of its own, the edit wrote a script, the target exists only in CI, a test
   compares a library's output exactly, or the question is whether a test
   would catch the change. Read it before the first edit when the edit
   changes a script or a generator — a template or a build config counts.
5. **Commit body** — a `write-code:` line naming the checks that ran
   (Phase 2, step 8).

## Phase 0 — before the first edit

Four lookups, once per task — with one exception, stated below. Each replaces
a class of rewrite.

**Nothing records whether they preceded the first edit.**

**Scope, and it splits the way the bypass already splits.** *Once per task*
closes lookups 2, 3 and 4 — priors, reuse and convention are properties of the
task, and a file discovered later does not make them stale. **Lookup 1 re-fires
on the first edit to a file no lookup covered**, because it is scoped to *the
files you are about to touch* and a file nobody queried is a file editing
against no contract — the rewrite this phase exists to replace. 

A long task does not stale its lookups.

**The one thing that DOES stale a held contract is somebody else changing
it** — a spec edited by the user or another session mid-task — and nothing here
detects that; you would have to have seen it. 

**If you already hold a verified contract for this task, read
`references/phase-0-held-contract.md` before the lookups.** It says which
forms count and which lookups the contract replaces. Without one, it does not
apply.

1. **Contract, and it is two calls by design — not one.** `invariant_check`
   over the files you are about to touch answers *which specs govern this
   edit*; `spec_query` then reads the one that does. **Budget for both.**
   

   - **The argument is `files`, an array.** `paths` is an accepted alias.
   - **Leave `mode` alone.** It defaults to `summary`, which returns each
     matched spec's id, title and invariant *count* without the bodies — a few
     hundred bytes, and the whole answer to "is any of this already under
     contract?". **`mode: "full"` is the trap**: on a widely-referenced file it
     can exceed the response cap on its own, and it hands you every matched
     spec's invariants when you needed one spec's (measured;
     `references/rationale.md`).

     **What `summary` cannot answer is which single invariant decides your
     edit.** It returns counts, and a count answers *is this under contract*
     rather than *where does this belong*.  **No clean rule replaces that read**, and this
     records the gap rather than pretending the count closed it — where your
     edit turns on *placement, ownership or routing* rather than on behaviour,
     expect the second call to be the one that answers you.
   - **One file per call, narrowest first.** Start with the file the change
     actually turns on, stop once you have the contract that governs the edit,
     widen only if the first call is empty. **Each file the edit touches still
     gets its own call** — *stop* and *widen* never withhold one.

   **A new file or a rename: read `references/phase-0-conditional.md` at
   this lookup.**

   **Read it now: writing to a contract is free, reconciling to it afterwards
   is a rewrite.**

   **On an empty lookup 1 — a zero, `scanned_nothing`, or no specs
   directory — read `references/phase-0-empty-contract.md` and run it.**
   **`basename_matches` is reported and never
   merged into `matched_count`**, so a non-empty `matched_specs` is still not the
   whole contract.

   **A non-empty result is not "this is what governs it", and that case is
   worse.** The verb matches by content, so an incidental line — a census
   figure, a constant — is a hit. And a spec that assigns future work **by
   subject** rather than by path names no file at all, so the verb cannot see
   it. The wrong spec then comes back looking like an answer, and the lookup
   stops. **Read what came back and ask whether it governs *this change*, not
   whether it matched.** Where it does not, you are on the empty branch:
   read `references/phase-0-empty-contract.md` and run it. **Scope: the specs
   lookup 1 returned, and nothing else** — auditing
   every spec in the project is a sweep. **Whether a match is incidental is
   judgement and no tool decides it**, so name the specs you dismissed and why.
   **That say-so reaches the specs lookup 1 returned and no further.** A spec
   assigning work by subject is outside what any record here can show — a run
   that never considered one files the same report as a run that did.
   
2. **Priors — read as claims, not as context.** `task_priors` surfaces the
   spec, roadmap item and prior art in one call. **The argument is
   `description`, and you must write the task out into it; this skill's own
   arguments do not carry into the verb**, and an empty one refuses with
   `bad_args`. Then **verify
   the item before designing to it — every technical claim this edit builds
   on, not every claim in the bullet**. **Nothing verifies this, and which
   claims the edit rests on is judgement** — name the ones you checked and what
   you found. **The held-contract bypass does not
   reach this half.** The same bound reaches the spec and prior art the one
   call returned, since all three arrive as claims. A roadmap bullet is a past session's recall written down, and it
   ages (measured 2026-07-30; `references/rationale.md`). This is the most
   expensive premise to get wrong, because
   everything downstream is built to it.

   **On a roadmap item, read `references/phase-0-conditional.md` before
   designing to it.**

   **A zero count from `task_priors`: read
   `references/phase-0-empty-contract.md`.**

3. **Reuse — this is Q1's mechanical half.** `similar_code`, phrased like the
   *signature you are about to write* (`class FooDialog : public QDialog`), not
   as English prose. Then `trace` on anything it names: its definition,
   callers and references in one call. Where the reply says `walk_capped`,
   it may have missed some; fall back to `find_definition`.
   **Scope: the hits being considered for reuse.**

   **On a fix, this lookup is usually the READ, not the search.**
   `similar_code` answers *"has something like this been written before"*,
   which is a question about a new artifact — and a fix changes code that
   already exists, so there is no signature to match on. The reuse worth
   finding is nearly always in the sibling the defect lives beside: the
   function above it, the other member of the same class, the path that
   already does the thing correctly. **Read the sibling instead, and say you
   did.** Whether it holds reuse is judgement and no tool decides it.
   **Scope: an edit changing behaviour that already exists.** A new file,
   class, dialog or command is the search's case and fires the verb exactly as
   written above.
4. **Convention.** `project_conventions` with the kind of work. Its argument
   name and value set are traps: § Verb and command traps. Then `file_outline` on one sibling file, so
   the new code reads like its neighbours rather than like you
   (`coding.md` § 1.4 — the six-month test). **The comparison is judgement with
   no determinate output** — the call is on the transcript and the reading is
   not, so name the conventions you took from the sibling. **What makes this trace is Phase
   0's own line — it replaces a class of rewrite**: code written against the
   wrong conventions is rewritten in review, so the shortest correct
   implementation is the one that did not have to be written twice.  **Read `sources[].exists` before believing
   `conventions[]`** — see Verb and command traps. It fires where a project is
   not laid out like this machine's skeleton, which is the common case off this
   machine. **The verb is a fixed table naming standards files**; a project
   with no `docs/standards/` (one `ls` settles it) gets none of its rules, so
   skip the call there and read the sibling alone. Where the call ran and every
   `sources[].exists` came back false, discard its `conventions[]` the same way.

**If this edit writes against an external library, read
`references/phase-0-conditional.md` before the first edit.**

**A test comparing a library's output exactly: `references/gate.md`, at the
gate.**

**If this edit will write a version pin, tag or release-download URL, read
`references/rows/version-pin.md` before the first edit.**

## Phase 1 — per-edit triggers

**What the edit did selects the checks. Not a checklist — a lookup.** Most
edits fire one or two rows; a truly tiny edit fires none. **That is calibration,
not a check: it selects nothing and excuses nothing.**

**The selection is judgement with no determinate output, and nothing verifies
it happened.** *The table fired zero rows* is a legitimate outcome, and from
outside the run it is identical to a table nobody opened. **So say which rows
you selected, and say when none fired** — rather than reporting Phase 1 clean.

**Scan the left column, pick the rows your edit matches, and read only those
rows' files.** The middle column says what goes wrong if you skip a row, so a
near miss can be judged rather than looked up. **A ‡ row names a category
rather than the thing you typed — read its file before ruling it out**: an
edit can be one without looking like one.

| The edit just… | What goes wrong unchecked | Read |
|---|---|---|
| **wrote or changed** a constant, default or limit, added to a counted set, or moved an item between sets — *a brand-new one counts, and its check is the magnitude* | a test, config or doc still holds the old value, count or membership; a magnitude is wrong for the scale it runs at | `references/rows/constant.md` |
| created a source file | a build or review manifest does not list it | `references/rows/source-file.md` |
| **added code to a file for a reason it did not already change for, or split one file into two** | the new code lands in a file it does not belong in | `references/rows/second-reason.md` |
| **added a file a scanner reads once tracked** | the secret scan never sees it until after the edit loop | `references/rows/scanner-reads.md` |
| changed a signature | a call site still uses the old shape | `references/rows/signature.md` |
| renamed or deleted a symbol | a dangling reference, or the new name collides | `references/rows/rename.md` |
| moved or reordered a call | something depended on the old position | `references/rows/moved-call.md` |
| touched a string that *names* something | the other end of the string no longer matches | `references/rows/names-string.md` |
| **taught code to accept an input something ELSE declares** | the declaration omits it, so the input is silently dropped | `references/rows/declared-input.md` |
| edited text inside a size cap — *a tool or API description counts* | counted in the wrong unit, so the cap breaks later | `references/rows/size-cap.md` |
| ‡ edited a value a test elsewhere pins | a test that never names the value breaks | `references/rows/pinned-value.md` |
| ‡ produced a value for a consumer | it fits your format, not the consumer's | `references/rows/consumer-value.md` |
| ‡ wrote a matcher, detector or assertion — **anything sorting input into cases, a path resolver choosing between candidates included** | false positives on the real population; an assertion that cannot fail | `references/rows/matcher.md` |
| wrote a stub, fake or fixture | the double cannot express the failure, so the test is green by construction | `references/rows/stub.md` |
| made something observable to a test | an implementation detail becomes a contract | `references/rows/test-access.md` |
| ‡ **added a guard or precondition to a function existing tests already call** | you misjudged what the fixtures feed it | `references/rows/new-guard.md` |
| **a fix turned an existing test red** | the test is edited until it passes when the fix is wrong | `references/rows/red-existing-test.md` |
| added a guard for something already checked | the older check goes dead, or a return becomes a raise | `references/rows/duplicate-guard.md` |
| flipped how often a branch runs | the other side is now dead or newly load-bearing | `references/rows/branch-frequency.md` |
| added an enum value | a `switch` with a `default:` misses it silently | `references/rows/enum.md` |
| added alloc / open / lock | an early return leaks it | `references/rows/acquire.md` |
| added a thread, queue or pool — *any language* | one side stops or raises, and the other blocks forever | `references/rows/concurrency.md` |
| added a branch on new input | null, empty, zero or max breaks it | `references/rows/new-branch.md` |
| **made a document's claim false** | a document now states something untrue | `references/rows/doc-claim.md` |
| edited a file a spec names | an invariant or its test clause no longer holds | `references/rows/spec-file.md` |
| edited CI or any YAML | it does not parse, or a name it uses resolves to nothing | `references/rows/yaml.md` |
| wrote a version pin or download URL or tag | the tag does not exist, is stale, or is the wrong kind | `references/rows/version-pin.md` |
| bumped a dependency's version | a call means something different under the new version | `references/rows/dependency-bump.md` |
| rendered text a client script changes in place | it is right in one state and wrong in the other | `references/rows/rendered-state.md` |
| edited a file other sessions run in place | a session runs it half-written | `references/rows/shared-in-place.md` |
| changed something purely visual | it changed no pixels, or the wrong ones | `references/rows/visual.md` |
| produced a measurement — performance, size or count | wrong unit, or a busy machine, so the number means nothing | `references/rows/measurement.md` |
| **needs perturbing something live and shared** | it was not really perturbed, or was not put back | `references/rows/live-shared.md` |
| targeted another environment | your machine's assumptions do not hold there | `references/rows/other-environment.md` |
| implemented a fix, a behaviour-preserving change or a diagnostic, or routed any edit through a path whose existing output must stay the same | the fix is never seen to fail first, or the change is never seen to preserve output | `references/red-first.md` — **read it before the fix edit** |
| added a declaration inside a region another file extracts | the hand-written re-export a level up never sees it | `references/rows/extracted-region.md` |

**Red-first on a fix is owned here, inline: read `references/red-first.md`
before the fix edit.** It also holds the red runs for a behaviour-preserving
change and a diagnostic.

**A red on rows or code this edit did not write, or a scrape-test anchor
this edit writes: read `references/gate-reds.md`.**

**A declaration inside an extracted region: `references/rows/extracted-region.md`.**

**Three call sites to update? Use `apply_edits`** — one atomic batch beats N
`Edit` calls, and a partial sweep is worse than none.
Its keys and its JSON fallback: `references/traps.md`, read before the call.

Detail per language and file type, plus the classes no checker sees:
`references/triggers.md`. It is organised by language and is not addressed by
row. **Reading it once per project decides which checks a run reaches, so it is
coverage rather than cost**; `triggers.md`'s own
preamble carries the frequency.

Where `SKILL.md` and a file under `references/` (`triggers.md`, `rows/`,
`gate-reds.md`) disagree, the file whose trigger the edit matched governs.

## Phase 2 — once the batch lands, before the gate

**`command -v` every tool this phase names before you trust its silence** —
§ Verb and command traps' three silences.
 **Report which checks actually ran**, not
which you invoked.

1. **Deferred triggers — and only these three are deferrable.** The
   **constant's old value** row, the **renamed-or-deleted symbol's old name**
   row and the **naming string's other end** row each search the *whole repo*
   for one token, so running
   them per-edit re-searches the same tree N times. Batch those three; every
   other row is per-edit and is not deferred. Only each row's whole-repo
   search is deferred; the rest of each of the three rows is per-edit.
   **If none of the three fired,
   this step is empty — say so rather than re-running the table.** The list is
   closed.
2. **Pair list.** Walk `.claude/code-pairs.json` **whole** — the things that
   must change together where nothing leads from one side to the other
   (`references/code-pairs.md` defines it). **Absent → skip the
   step**; most projects have no pair list, and building one mid-task is its
   own piece of work. **Say the list was absent** — a skipped step and an
   unopened one are otherwise the same report. **The whole walk and the match are a read with no determinate output, and
   nothing verifies either happened.** A pair's two sites often encode the same
   decision in different words, so recognising your edit in one of them is
   judgement rather than a search. Say which pairs you read and which fired,
   rather than reporting the step clean.

   **Read the list whole — that is what finds a pair with no
   shared token — but fire only on a pair one of whose sites this edit
   touched.** Acting on a pair this edit never went near is the sweep § Scope
   excludes. **`references/code-pairs.md` holds the list and what qualifies as a
   pair; read it when this step runs, not per edit.** **A pair caught by hand is
   still a pair, under the same scope as a listed one** — one of its sites is a
   site this edit touched, and it is forbidden from firing on a coupling this
   edit merely walked past.
3. **Orphans.** Imports, variables, helpers that *this change* left unused.
   Yours to clean; pre-existing dead code is not (`coding.md` § 1.7 — surface
   it instead). **Python: `ruff check --select F401,F841`** over the touched
   paths. **Where `ruff.toml`, `.ruff.toml` or `[tool.ruff]` exists, also run
   plain `ruff check <paths>`**: the selected rules passed where the
   project's own config then failed on B023. Act only on its findings on
   lines this edit wrote. **Outside Python this step names no linter: it is a read of your own
   diff, and nothing verifies it happened.** Say so rather than reporting the
   step clean. A module-level function this edit orphaned is still yours:
   `find_caller` on any function whose call you removed. Only dead code
   that was already there is `check-code`'s.
4. **Diff read — over the paths this session edited, not the whole tree.**
   `git diff -- <the paths you touched>`, hunk by hunk: every changed line
   traces to the request. A line you cannot trace is either a drive-by or a
   bug. **Scope it explicitly**: an unqualified `git_state` diff is
   repo-scoped, so on a tree with any pre-existing uncommitted change — the
   normal case — it fires on lines this edit never touched. **The trace test
   itself is judgement**; `coding.md` § 1.7 owns the rule and its own
   What-checks-this table records that nothing automates it.
   **The trace test covers hunks this edit wrote.** It is forbidden on
   pre-existing uncommitted changes in a touched path.

   **Do not skim a small diff.**

   **First run `function_sizes`, `duplicate_blocks` and `comment_claims`
   with `paths:` set to the source files the edit touched.** Keep only rows
   inside lines this edit wrote. A `comment_claims` finding is decided by
   lookup: fix it. The other rows are leads for the read below. A row on
   code the edit did not write was walked past (§ Scope). Name any language
   a verb's `not_covered` says it skipped. Nothing checks that they ran.

   **In the same read, ask Q5 of each hunk you wrote**: a third copy, or a
   copy that differs from its twin (`coding.md` § 1.3); a function now too
   long to follow (§ 1.4); a name that misleads (§ 4); a comment that is
   false, or missing where the reason is not in the code (§ 3); a special
   case whose reason is written nowhere (§ 1.4). Fix what you find before
   the gate. **Nothing checks this read**, and it is not a review: an author
   cannot see what a stranger would miss. Say which of the five fired.

5. **Then the gate.** The project's own command, as this step's rule below says;
   `verify_changes` runs it where `.ants/verify.json` or a build file it
   detects names it. On
   failure, `recent_errors` beats scrolling. **A red gate stops the run** — fix and
   re-enter Phase 1 for the rows the fix selects, or report and stop. The run
   ends green or it stops. **Read the gate's own exit code, not
   its last twenty lines** — piping it through `tail`, `head` or `grep` replaces
   its status with the pipe's, and § Verb and command traps holds that shape.

   **And read the output, not only the exit code.** The two are one pair, not
   two rules in tension: the sentence above stops a pipe replacing the status,
   this one stops a zero status standing in for the run. A runner can exit zero
   with a crash inside it, and a suite that collected nothing exits zero too.

   **Nothing outside the run tells a gate whose output was read from one where
   only the status was — so say what it showed**: that the runner terminated
   normally, and how many tests it collected. A collected count is a number the
   output prints; abnormal termination is a read with no determinate output.
   Report both rather than reporting the gate green.

   **Scope: the gate invocation this step just ran, and one question — whether
   a zero status reflects a run that actually executed.** Forbidden from firing
   as a read of the gate's FINDINGS about code this edit did not touch; the
   paragraph below owns that, and a repo-wide lint or a whole-tree build would
   otherwise pull this into the sweep § Scope excludes.

   **Where a test was ADDED, presence is the signal, not the pass rate.** List
   the runner's tests before and after the change. The new one appears in the
   second list, or it was never wired in — and a green run over a suite that
   does not contain it means nothing about the behaviour it was written to
   lock. **This is the registration half**, against the rebuild half the
   matcher row states (*rebuild the TEST target before the break*): the two
   catch different false greens.

   On pytest, `pytest --collect-only -q -k <name>` shows it.
   **Name the test and say it appeared** — or say no listing could be produced.
   A listing performed and a listing assumed are otherwise the same report.

   **Scope: a test the runner enumerates under a NEW NAME.** A new assertion
   inside an existing case, a new row of a table-driven test, a parametrised
   case folded into an existing id add nothing to either list, and this rule
   is silent on them rather than covering them. **It does not fire where the
   runner enumerates nothing** — say so and stop, as the matcher row does.
   **Nor where no before-listing exists**: on `--resume`, the change is already
   on disk and the first list names a state that has gone. Take the listing
   before the edit where you can, and where you cannot, say which half you had.

   **Whatever the gate's shape, this step acts on its findings about what THIS
   edit changed.** A pre-existing failure elsewhere is reported and handed on,
   not absorbed here — the boundary the YAML trigger row already states for
   `yamllint`. It matters because the two whole-project forms carry no object:
   *the project's own command* may be a repo-wide lint, and a CMake build is
   whole-tree by construction.

   **That scopes the gate's FINDINGS. Its INPUT needs scoping too: check what
   the gate's unit is before reading its silence as a pass, and say what unit you
   found.** A project gate
   may take the commits about to be pushed rather than the working tree, so it
   returns clean having examined none of what this edit wrote — the shape
   `check-code` names as a tool exiting 0 having analysed nothing.  **Scope: the project's OWN command.**
   Forbidden from firing on a command invoked over the paths this edit wrote,
   which carries its unit in the invocation. **A whole-tree build is not one of
   those** — check its unit like any other.

   **The project's own command IS the gate; the list in `references/gate.md`
   is the fallback.**
   A recalled rule set is not the project's rule set.  **Scope: run the project's
   command first; the list stands in only where there is none.**

   **No project command: read `references/gate.md`** for the per-language
   fallback gates.

   **A script or a generator: `references/gate.md`**, before the first edit.

   **C++ touching memory or threading — build the gate with sanitizers.**
   **Scope: the edit changes what is allocated, who owns it, how long it
   lives, or what runs concurrently**; not where that is incidental. Then read
   `references/sanitizers.md` for which build, and what a custom allocator
   hides. Say which build you took and why.

   **The target only exists in CI: `references/gate.md`.**

6. **Then tests — the tests covering what this edit changed.** **Where neither
   `focused_test` nor `trace` reaches, which tests those are is judgement
   with no determinate output** — name the ones you ran. `focused_test`
   runs ctest, pytest, jest, vitest, cargo test or go test, detected or
   named by `runner`. Under ctest, **build first, it does not rebuild**;
   cargo and go compile what they test. It refuses `no_runner` when it finds
   no marker file. **Read `nothing_ran` in its reply.** No runner, or
   nothing ran → **run the project's own selector instead**, scoped to what
   this edit changed.

   **Whether a test would CATCH the change: `references/gate.md`**
   (`mutation_probe`).
   **Forbidden from firing on failures
   in tests this edit's changes cannot reach**: those are reported and handed
   on, like the gate's. A
   green `focused_test` over a stale binary is the most convincing false pass
   there is. **Where `write-test` deferred its mutation check to the build**
   (its Route 1, code not yet written), it runs here, or the report says it
   did not run.
7. **Finished code gets one review lane before its commit: the on-the-fly
   sibling review**, `${CLAUDE_PLUGIN_ROOT}/skills/_shared/sibling-review.md` § 3a. It
   fires on work that adds behaviour, and on a fix beyond a small edit. A
   refactor or a small edit does not fire it. § 3a says when the lane runs
   cold or `review-code` runs instead. Step 4's self-read cannot see what a
   stranger would miss; this lane can. Nothing checks that the review ran;
   the commit line below names it or says why not. It also counts the lane's
   findings as fixed and rejected, so `git log` shows what reviews catch.
8. **Name this run's checks in the commit body, on a line opening
   `write-code:`** — the gate and tests that ran, and any step said not to
   run. Write it before the commit, since a pushed commit should not be amended.
   `hooks/skill-trace.sh` stops a commit changing code, once, when it has no
   such line; nothing checks that the line names what ran. **A run that
   ends without a commit** puts the same line in its
   closing reply to the user.

## Cost discipline

- **≤3 lookups per edit**, typical. **A check needing more still runs.** The
  budget is a feel, not a gate — *typical* makes it unfalsifiable and it is
  kept that way. **It grants no deferral**: Phase 2 step 1's three rows are the
  only deferrable checks, and that list is closed. **It does not count Phase
  0's lookups**, which are per task.
- **Never a subagent inside the loop.** A skill costing an agent per edit gets
  skipped by edit three, and a skipped skill catches nothing. Fan-out review is
  `review-code`'s. Phase 2 step 7's one lane runs once per finished change,
  after the loop.
- **Ants MCP verbs are the default path** where a row names one; drop to
  `grep`/`Read` only when no verb fits.

## Verb and command traps

**Most do not announce themselves.** The
exceptions: the argument-name traps and the `task_type` value trap refuse with
`bad_args`; `apply_edits`' JSON failure refuses loudly; and `find_sources`
returns a `hint` naming its limit.

**Before calling `find_sources`, `ctest`, `build_target_for` or
`apply_edits`, read `references/traps.md`.**

- **A build piped into `tail`, `head` or `grep` reports the *pipe's* exit status,
  not the build's.** **Those three are examples, not a closed set** — a
  pipeline's status is its LAST command's, whatever that command is. `make 2>&1 | tail -20` succeeds whenever `tail` succeeds,
  which is always. So a failed build prints its errors and still reads as **BUILD
  OK**, and the test run after it exercises the **previous** binary — green,
  plausible, and about code that is not on disk. This is the three-silences shape
  inverted: the command did not go quiet, it answered wrongly. `set -o pipefail`
  before the pipe, or capture the real status — `make …; rc=$?` with no pipe at
  all, or `${PIPESTATUS[0]}` immediately after one. Send a suite's or build's
  output to a file, or filter it to the summary and FAIL lines, and keep the
  real status; read it whole only on first contact with an unfamiliar
  command. **The filter does not fire on Phase 2 step 5's read of the gate's
  output**, which needs the whole output to see an abnormal termination.
- **A `git stash` in a red/green run:** `references/red-first.md`.
- **The three silences.** A tool that is not installed, a tool that crashed,
  and a tool that found nothing are indistinguishable. `command -v` first.
  **Scope: every external tool a run invokes, in any phase** — not only the
  ones Phase 2 names. Phase 0's `gh api` and `curl`
  (`references/rows/version-pin.md`), and the Phase 1 rows'
  `nvidia-smi`, `radeontop`, `compare` and `podman`, are all inside it. **The
  performance row is the live case**: an absent `nvidia-smi` prints nothing and
  reads as *"no other GPU consumer"*, which is the exact failure that row
  exists to stop. 
- **`project_conventions` answers even when it has nothing to read, and the
  answer is another project's.** It returns `conventions[]` beside a
  `sources[]` array carrying an `exists` flag per file, and **the conventions
  are stated with no hedge whatever the flags say**. 
  **Read `sources[].exists` first; where they are all false you have a
  default, not a convention. Where SOME exist, take only the conventions the
  existing sources support and say which you dropped** — a partial result is the
  common case and the verb hedges it no more than the all-false one. **Forbidden
  from firing where every source exists.** **Deciding which conventions the
  existing sources support is judgement with no determinate output**, so the
  say-so above is what stands in for a check. The real
  answer is `file_outline` on a sibling. This is the three-silences shape one
  layer up: the verb did not fail, it answered.
- **`project_conventions`' `task_type` takes a closed set, and the word this
  machine uses for the work is not in it.** The accepted values are exactly
  `feature`, `bugfix`, `refactor`, `docs`, `test`. **`"fix"` refuses with
  `bad_args`** — and *fix* is what this skill's own trigger table, `CLAUDE.md`
  and a roadmap bullet's `Kind:` field all call that work, so the natural
  argument is the wrong one. `documentation` and `tests` fail the same way;
  the accepted spellings are `docs` and `test`. **This is a *value* trap, not
  a *name* trap**, and it is listed first because the name traps are the ones
  a reader is scanning for: the name traps below refuse an argument's spelling,
  this one refuses its content, and both cost the same cycle. 
- **Some verbs take an argument name other than the obvious one**, and each
  refuses with `bad_args` rather than guessing: `project_conventions` wants
  `task_type`, not `kind`; `task_priors` wants `description`, and this skill's
  own arguments do not carry into it.
- **`apply_edits` failing on its JSON:** `references/traps.md`.

## Red flags — the check is being skipped

**Every row fires on a thought the runner had, so nobody outside the run can
check the table was consulted.**

| Thought | Reality |
|---|---|
| "This change is tiny" | Tiny changes are where renames hide. The table fires zero rows on a genuinely tiny edit — let *it* decide. |
| "The build will catch it" | It catches some of column 1, none of column 2, and all of it minutes later. |
| "I'll check everything at the end" | At the end there are N edits and no memory of which one moved what. Checking at edit time is the entire mechanism. **Does not fire on Phase 2 step 1's three deferred rows, or on a `--resume` run — both are deliberate.** |
| "I already know the call sites" | You know the ones you wrote. `find_caller` knows the ones you did not. |
| "grep found nothing, so nothing uses it" | Confirm the tool can see that language at all — see Verb and command traps and `references/traps.md`. |
| "No test covers this" | Same evidence bar as "a test covers this". Grep the test. |
| "I'll add the check after it compiles" | Then the compile was the check, and this skill did nothing. |
| "There's no build step, so Phase 2 doesn't apply" | Every language has a gate; only its command differs. |
| "The linter passed" | Three silences look identical, and only the third is a pass. |
| "There's no way to run this locally, so it's fine" | Then it is unverified, and **saying so is the check.** |
| "I'll just build the harness first" | That is a project, not a check (§ Scope). Report the gap and move on. **Fires on a harness that outlives this edit** — not on a temp file, a one-off command, or any check this skill itself prescribes building. |

Four more rows sit in the row files they belong to: `references/rows/`
`version-pin.md`, `measurement.md`, `visual.md` and `matcher.md`.

## Run housekeeping — useful, and NOT purpose rules

The rules that are useful and NOT purpose rules, and Safety's standing, are in
`references/rationale.md` § Run housekeeping.

## What this skill is NOT — declared boundaries, and NOT purpose rules

- **Not a reviewer** — `review-code`.
- **Not a sweep** — `check-code`. The line is § Scope's: this edit
  changed it, or it is not here.
- **Not a findings-list worker** — `close-findings`.
- **Not a tooling project.** Where the check needs a harness that does not
  exist, the deliverable is the sentence saying so. **Scope: a harness that
  outlives this edit** — never the scaffolding a check's own steps name.