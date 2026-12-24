# Why a rule in `write-code` reads as it does

**What may live in this file, and what may not:
`skills/_shared/rationale-file.md`.** It carries the run-path rule, its scope,
and what a dated figure keeps by staying here.

**Every rule in this file addresses whoever next EDITS it, not a run doing an
edit — declared housekeeping, as a group.** Remove any of them and a run
selects, performs and reports exactly the same checks. § Run
housekeeping, moved here from `SKILL.md`, labels the renumbering rule that
moved with it; this declaration covers the other copies here.

The dated gate and run records are the fuller story:
`<author-machine>/docs/write-code-*.md`.

## The questions were renumbered once, and must not be again (2026-08-22)

Q4 came from this skill's own derivation pass. Phase 0's lookups answer a job
the Purpose sentence names — *correct* — and were keyed to no question at all.
That is `skill-method.md` § The method's second outcome taking its
second branch: the rule is not the defect, the question list is short. The same
fork had by then fired on every skill that ran the derivation, each time on the
procedure's step 1 (CFG-0200).

Q1–Q3 kept their numbers because Phase 0 cites them, so Q4 went on the end.

The section was headed `## The three questions` until the same day. The method
names `## What it must answer` for a skill's questions about its subject.

## § Scope — the version-pin routing was wrong twice (2026-08-14, 2026-08-17)

The predecessor's rule fired on *"every one already sitting in the file you are
editing"* — a standing sweep with an edit as its trigger. The run that
motivated it found several stale pins and a download URL pointing at the wrong
repository. All real, all found as a sweep, none found by editing a pin.

The first correction (CFG-0115) said `/audit` — now `check-code` — does not
check pin staleness at all. `pinact`'s own row in
`skills/check-code/references/extra-tools.md` contradicts that. The second said
the owner split by surface and that `check-code` runs `pinact`; it does not, on
an ordinary run, because `pinact` sits in step 4's extra tools and no step-2
signal row selects it. Found while gating `CLAUDE.md`, which carried the same
claim.

The lesson is in `CLAUDE.md`'s own account of the same sentence: a fix to the
paragraph that *states* a routing does not reach the rows that *perform* it.

## § Scope — what "building missing tooling" excludes (2026-08-19)

The bullet gave two examples of things too large and no boundary, while the
skill directs the runner to build small apparatus in more than one row. Nothing
said which side a given piece fell on. CFG-0151; the scope sentence and the
outlives-this-edit test were added together.

## § When to run — why the triggers declare their own silence (2026-08-20)

CFG-0158: three sibling declarations already existed — § Red flags' *"nobody
outside the run can check the table was consulted"*, `triggers.md`'s *"Nothing
verifies that the read happened"*, and § When NOT to run's — and the trigger
list had none.

## § When NOT to run — the version and docs exclusions

**The version clause (2026-08-20, CFG-0158).** Two files fire on a version
string that other files mirror, and the exclusion said nothing about which side
that case fell on.

**The scrape-test carve-out (2026-08-20, CFG-0158).** It is exercised at the
one moment a run is being declined, where nothing downstream catches a wrong
answer, and it was the only judgement in the skill carrying no declaration.

**Why the docs routing is labelled in place** rather than in § Run
housekeeping's table: that table's *first bullet* row is scoped to the bullet
above it. Labelled 2026-08-20 (CFG-0160). The stronger half of the argument is
that the skill declines to run on a docs edit at all, so a session that
followed the routing and one that ignored it produce identical output.

**The docs exclusion itself landed 2026-08-18.** § Scope's exclusions do not
reach a docs edit and neither did this list, so a session under a standing
*invoke this skill before the first edit* had to reason it out unaided.

## Phase 0 — the accounts

**Why an acceptance criterion needs a producible artifact (2026-07-31).** A
criterion read *"visible in the pond_reflection capture"* while the fixture
could not frame the reflection at all, so that slice shipped with no gate.

**Ordering is declared, not enforced (2026-08-20, CFG-0160).** It is kept on
the footing Phase 1 and Phase 2 steps 3 and 4 are kept on. The bypass paragraph
declares the silence for the branch where the lookups are absent; the ordering
paragraph declares it for the branch where they are merely late.

**Lookup 1 re-fires on a newly discovered file (2026-08-20, CFG-0160).** *Once
per task* answered the frequency and left a task that grows mid-run
unaddressed.

**Form 4 beats the verb (measured 2026-08-04, confirmed 2026-08-23).** The
2026-08-04 case was a contract spread across four sections of an 831-line spec,
assembled in two round-trips; `invariant_check` would have returned every
matched spec's full invariant bodies to get there. On 2026-08-23 a run claimed
form 4, spent the saved budget on verifying citations, and `spec_query`
returned every invariant in one call.

**Why the bypass never covers lookup 1 (2026-08-17).** A session nearly skipped
it. `invariant_check` surfaced the spec whose invariant turned what looked like
a cosmetic headline bug into latent data loss.

**Why the bypass never reaches the verify-the-claims half (2026-08-24).** A run
claimed form 4 on a fix pass and verified the bullet's claims off its own habit
rather than because the skill said to. On a fix pass those claims *are* the
input, so a bypass swallowing them skips the check that catches a wrong repro.

**The bypass's own silence (2026-08-20, CFG-0158).** This is the skill's
three-silences shape applied to the one decision that removes three of its four
lookups.

**CFG-0102 (2026-08-14).** A session read Phase 0 as promising one call, got
counts back, and read the second call as a cost overrun rather than the design.

**`mode: "full"` can exceed the response cap on its own.** Measured on three
files including `remotecontrol.cpp`: 267,070 characters, and it hands back
every matched spec's invariants when one spec's were wanted.

**What `summary` cannot answer (2026-08-21, Ants Terminal).** Ten matched specs
came back in summary. The invariant that settled where a refusal belonged was
found by reading a subsystem's invariant list by hand.

**The `scanned_nothing` branch (2026-08-22).** a project is a tended Python project
holding eleven design documents in `docs/`, its layout declared in
`.ants/project.json`. The branches below it name one reason for an empty
result; this is the commoner one.

**The path-form branch (2026-08-24).** Reported from a run that read a zero as
uncontracted on a file its spec governs line by line. In this repo,
`skills/app-workflow/SKILL.md` returned `matched_count: 0` while
`app-workflow/SKILL.md` — the form the spec writes — returned the governing
spec.

**The ADR branch's say-so (2026-08-20, CFG-0158).** The specs branch carried
both the object bound and the say-so, and its scope line excluded this branch
from them by name. The 2026-08-18 case: the governing ADR was found only
because a roadmap bullet happened to name it.

**The non-empty branch (2026-08-19).** A view file returned only the packaging
spec, matched on an unrelated `M_PI` census line, while the spec that actually
governed the change never named the file and was held only from the task brief.

**Lookup 2's object bound (2026-08-20, CFG-0158).** Both neighbouring
verification bullets state their object and this one stated none. The
2026-07-30 measurement: four of one item's five technical claims did not
survive checking.

**`task_priors` empty returns (2026-08-22).** a project returned `specs_count: 0`,
`cards_count: 0`, `adrs_count: 0` and three commits on a project holding all
three. Lookup 1 carried an empty-result rule and this one carried none.

**Lookup 3 on a fix (2026-08-19).** `similar_code` had nothing to offer; the
real finding was a `stop()` abandon dance that needed to become
`abandon_pool`, and it came from reading the sibling function.

**Lookup 4's `sources[].exists` trap.** On this skill's first run every source
was `false` and every convention was another project's. It behaved correctly on
Ants Terminal 2026-08-21 — all three sources true. It fired again on a project
2026-08-22: five confident conventions, all three sources `exists: false`,
every one citing `docs/standards/` in a project whose standards are
`docs/coding-standards.md` and its siblings. Recorded because a trap reported
once and never re-observed reads as always-on.

**The release-pin recipe was wrong until 2026-08-22.** The skill prescribed
`/releases --jq '.[0].tag_name'` — a list ordered by publication date, carrying
prereleases and drafts. Measured on `neovim/neovim`: `.[0]` returned `nightly`
with `prerelease: true`, while `/releases/latest` returned the current release.
A conformer running it pinned to a moving tag, which is the defect the check
exists to prevent.

## The 2026-08-26 external run — five items

Feedback from a session running the skill on a C++ project. One item confirmed
a rule; four became changes.

**Phase 0 lookup 1 paid for itself twice in one run.** It stopped a change that
would have broken `ANTS-1881` INV-2, and surfaced INV-5's requirement for a
combinator-table row. Recorded because § Run housekeeping keeps the lookups'
cost in question, and `review-skill` § Scope makes a rule backed by a dated
measurement immune from being cut unless the measurement is refuted. No change
was wanted, and none was made.

**No row covered declaring an input the code now accepts.** The runner reached
the schema-declaration obligation through the *string that names something*
row, and only because they already knew the precedent. The verb honoured the
argument while its schema did not declare it, so it came back reported as
ignored. The obligation was already written in a comment in the source — which
is exactly the case a trigger row exists to name rather than leave to
recognition.

**An anchor's distinctiveness is the same test a search term's is.** A scrape
anchor on a non-distinctive literal matched something incidental, and the test
could not be made to fail. The constant and rename rows already carve out a
non-distinctive search term; nothing said the same of an anchor, so the rule is
stated once and generally rather than added to a row.

**`apply_edits` on a multi-line C++ payload.** A body of a few kilobytes
carrying escaped quotes failed to parse, and the batch was redone as a script.
The failure is at the JSON boundary the edit payload crosses rather than in the
verb's own logic, so the note names the shape instead of blaming the verb.

**The `ctest -R` zero-count trap fired exactly as documented, and the remedy
did not reach it.** The warning is what let the runner recognise the count. The
fix needed knowing which bundle owned the test, and the step named only the
configure re-run.

## Phase 1 — the accounts

**The index's category-noun limit is a closed set (2026-08-20, CFG-0158).** An
open list left *"read three rows"* and *"read all of them"* both satisfying the
rule — the defect Phase 2 step 1 was corrected for in the same file. The guard
row joined 2026-08-24, reported by a run that nearly skipped it on an
`_ensure_…` helper that fired usefully.

**The index is a shortcut, not where you decide (2026-08-20, CFG-0151 run 1).**
The rule had been labelled pure token cost, and the skill's own dated report
refuted the label.

**Red-first's scope (2026-08-18).** The boundary against `write-test` sat in
both skills and was owned by neither. It is stated in the matcher row because
that is where the red-first mechanics are, and that placement is the whole
reason it needed a scope line: read as row-scoped, a fix touching no matcher is
back in the unowned state the clause was written to close.

**The matcher row's floor (2026-08-19, CFG-0151).** *"Anything that sorts its
input into cases"* read as every conditional this edit wrote, and swallowed the
*branch on new input* row.

**The spec row's object (2026-08-19, CFG-0151).** *"The INV"* named no object,
so the row read as either one invariant or all of them.

**The dependency-bump row (CFG-0112, 2026-08-14).** Filed after a four-questions
pass found `check-dependencies` refusing this half and pointing at a row that
did not exist.

**Non-workflow YAML (2026-08-18, CFG-0132).** Until `check-code` gained a
step-2 signal row for `*.yml` / `*.yaml` outside `.github/workflows/`, such a
file was nobody's and naming `yamllint` at the prompt was the only route.

**The extraction-marker rule (2026-08-20, CFG-0158).** It said outright that
there is no red build and then named no trigger at all, so nothing told a
runner it applied.

**The index saves selection, not tokens (2026-08-25, CFG-0201).** It was
labelled this skill's own token cost in two places — at Phase 1 and in the
housekeeping table — and the rows sit in the same file, which loads whole before
the index is reached. Following the rule never changed what arrived. It changed
what the runner deliberated over, and that is what the 2026-08-12 report
measured.

The obvious remedy was to keep the index in `SKILL.md` and move the row bodies
to `references/`, making the saving real. **Declined**, against the 2026-08-18
measurement: the matcher row caught a real defect *only* because the runner read
the table body rather than selecting from the index — a path resolver is a
matcher and does not read as one in column 1. Putting the bodies behind a second
read makes that catch less likely, and the catch is this skill's purpose where
the saving is its cost. The category-noun limit exists precisely because column
1 under-selects; the remedy would have made column 1 the only thing most runs
see.

Its Q3 remedy is the record, not a repair: compliance and breach leave the same
artefact, so the unverifiability is stated at Phase 1 rather than closed.

**Reversed by the user, 2026-10-01 (CFG-0695): the row bodies moved to
`references/rows/`.** Seven projects reported the whole-file load as the
skill's main cost. The under-selection risk above is answered by a middle
column saying what goes wrong when a row is skipped, so a runner can recognise
a near miss by its consequence rather than by column 1's wording, and the ‡
rule still sends it to a category row's file before ruling the row out.

## Phase 2 — the accounts

**Step 1's closed list.** *"Any row too broad"* named no row, so the step was
either skipped or it re-ran everything.

**Step 2's say-so (2026-08-20, CFG-0158).** Steps 3, 4 and 5 all declared this
judgement and step 2, where it is largest, did not.

**Step 2's scope (2026-08-20, CFG-0158).** By its plain words it admitted a
coupling noticed anywhere, which is the sweep § Scope excludes. The case behind
it: two byte-identical copies of one hook — one live, one shipped to every new
project by the skeleton — caught by hand on 2026-08-14, with no pair list in
the repo to have caught them.

**Step 4's calibration label (2026-08-20, CFG-0160).** *Small* names no property
of the change, and the only candidate floor in the block — edits *"small enough
that every changed line was already known"* — is a state of the runner's
belief, which is the hazard the sentence beside it names. Kept on § Red flags'
footing, which declares its own rows *"calibration rather than a check"*.

*(**Superseded 2026-09-21, CFG-0389.** § Red flags' blanket label was withdrawn:
unverifiability does not establish non-tracing in this skill, which treats the
Phase 1 index and the once-per-project `triggers.md` read as unverifiable and
tracing both. So the footing this rescue rests on is gone, and step 4's label
needs a warrant of its own or it goes. Filed rather than decided here.)*

*(**Decided 2026-09-21, CFG-0392: the label is removed — the sentence traces.**
No warrant was found. Cold read by an uninvolved session, reached independently
here, and its one caveat checked: this skill holds no settled position making a
rule about how thoroughly a step is performed housekeeping by construction.

The corrective cannot go while the measurement it corrects stays, and that
measurement is load-bearing by this block's own argument. Keep the figure
without the corrective and a run reads *"silent four times out of four"* as
grounds to skim, runs step 4 thinner, and a drive-by survives — a changed line
that does not trace to the request, which is the Purpose sentence reached in
two steps. The label also re-asserted what it denied: *"it excuses none"*
forecloses an excuse, and foreclosing an excuse regulates the run. Step 2's
record is the correct contrast — indicative, reporting how much evidence stands
behind the step, instructing nothing.

**Filed separately rather than bundled (CFG-0397):** the sentence overlaps the
counter-example above it, which makes the size point concretely, so it is a
compression candidate. Redundancy and tracing are different questions with
different remedies, and answering them together is how a true finding gets
fixed by deleting the wrong half.)*

**Step 5's object (2026-08-20, CFG-0158).** The three scoped siblings below it
each carried theirs, and this line records that they should. The YAML gate
carried none either.

**The shellcheck correction (2026-08-14).** `references/triggers.md` § Shell
said the opposite in as many words, so a session reading that section alone
stopped at the wrong place.

**The script-execution scope (2026-08-20, CFG-0158).** The wrote-or-changed
half is the one `references/triggers.md` states and this line did not, so as
written it licensed executing any reversible script in the tree.

**The generator gate's say-so (2026-08-19, CFG-0151).** Steps 3 and 4 declare
the identical judgement and this one was silent.

**Step 6's per-language selector (2026-08-22).** Step 5 names a gate per
language and this step named one verb, so a Python or Go project got a refusal
and no route.

**Step 6's object (2026-08-20, CFG-0158).** Every other step in the list states
its object and this one stated none.

## The two housekeeping labels that went (2026-08-27, CFG-0261)

Both rows conceded that the removal test failed and then named a rescue. Both
rescues were false, and a cold run found each.

**The Phase 1 index.** Its rescue was the category-noun limit. But that limit
fires on a closed set of four entries, and the real failure was wider: two table
rows had no index entry at all — *taught code to accept an input something ELSE
declares*, and *made a document's claim false*. A limit against mis-selecting a
listed row cannot rescue a row that is absent. Both rows had been added after an
earlier run found the gap each closes; neither was added to the index. Found by
two lanes with no contact and confirmed by search. The index now carries every
row, and adding a row to the table adds it here in the same edit.

**Reading `triggers.md` once per project.** Its rescue was *"a row it would have
selected is selected by `SKILL.md`'s own table anyway"*. False: the parent's
*created a source file* row checks only that the file is wired into the build,
while `triggers.md` carries header guards, `set -euo pipefail`, the rule of
five, constructor initialiser lists and CMake's `option()` help string. The
`set -euo pipefail` bullet says outright that no sweep covers it either.

The shape is worth keeping: **a label kept alive by a rescue clause nobody
tested**. Both rows stated their own condition for holding, which is what made
them checkable — and what made them fail.

## The red-first rule, corroborated again (2026-08-28)

A live session reported that red-first is why its run found two live defects
instead of one — the second surfaced only because the assertion was watched
failing rather than read.

Recorded here rather than in the rule, because the rule needed no change; this is
a second reporter reaching the same result on a project neither earlier report was
taken on. **The dated measurements behind that row live in this file, not beside
the row** — said because the previous wording put them in the row, where a reader
looking for them finds nothing.

## Phase 1's index bought nothing on one reported run (2026-08-28)

The same session read most of the trigger table anyway. The index tells a run
to rule a row out on column 1, and a paragraph below it named the entries whose
cells must be read regardless — with nothing in the index saying which. Bold
was already doing other work there, so it could not carry the signal.

The fix marks them and points the paragraph at the marker, so the closed set
has one home and the index carries its own exception. What it does not fix
is the reported ratio: on a small change the skill's reading cost dominated the
work. Filed as CFG-0270 rather than acted on — one data point is not a rate,
and § There is no size budget forbids the obvious lever.

## Lookup 1's retry needs a scope (2026-08-31)

Reported by an external session. `invariant_check` returned zero, and the
run followed Phase 0's path-suffix hint into an unscoped `workspace_search`.
On a repository that size the search hard-killed at the verb's wall-clock
budget and returned `rg_failed`.

The failure is not the kill. It is that a kill and a genuine zero read the
same to a run already on the empty branch, so the session took it as an
absence of contracts. The rule prescribed the retry and said nothing about
confining it.

The fix is one clause — scope the retry with a `lane` or a `glob`. It is
cheap because the retry's target is already known: the specs directory the
sentence above it names.

## Two argument-name traps stopped being traps (2026-09-21, CFG-0390)

Found by the `review-skill` run's Phase 4b, reading the verb catalogue — the
only part of that run that could see it, since no lane opens a schema.

`invariant_check` now takes `paths` as a declared alias for `files`, and
`apply_edits` has taken `old_text`/`new_text` alongside `old`/`new` since
ANTS-4936. `SKILL.md` had said in three places that both refuse.

**The label mattered more than the two claims.** § Run housekeeping covered
three name traps on one warrant — each refuses with `bad_args`, *"which is loud
and self-correcting"*. For two of the three the failure mode had inverted: the
call now succeeds, so a run obeying the rule avoided a spelling that works and a
run ignoring it got no signal at all. The warrant now covers the one trap left.

`project_conventions`' `task_type` and its closed enum, and `task_priors`'
`description`, were checked against their schemas the same day and both hold.

**Five cross-references went with it**, all from the same run's out-of-scope
block: a citation to a § Arguments this skill does not have, a pointer to a
table row that the paragraph below that table declares is deliberately not in
it, and three counts that had gone stale. The counts were dropped rather than
corrected — a count in prose goes stale on the next edit, and none of the three
was doing work a reader needs.

## Provenance index

Where a rule in `SKILL.md` arrived from. Moved out of the rules themselves so a
rule and its pedigree stop reading as one instruction (CFG-0265). Each row
names the rule by section and by its opening words; a rule with a fuller
account has a section above. An unprefixed section is `SKILL.md`'s.

**Only unambiguous pedigree moved.** A bare `Reported <date>.` marker stayed in
`SKILL.md`, because it dates the account it sits beside rather than the rule,
and a section-and-opener row cannot say which account it dated.
`skills/_shared/provenance-split.md` holds the test.

| Where | Rule opens | Arrived |
|---|---|---|
| § When to run | the `--resume` bullet's *"Say what it does not cover"* | 2026-08-19 (CFG-0151) |
| § When NOT to run | the version-string bullet's exclusion half, and its carve-outs | 2026-08-19 (CFG-0151), 2026-08-20 (CFG-0158) |
| § When NOT to run | *"A documentation-only edit"* — the generator-source carve-out | 2026-08-20 (CFG-0158) |
| § When NOT to run | *"A documentation-only edit"* — *"it does not care whether the file is code"* | 2026-08-18 |
| Phase 0 | *"Nothing records whether they preceded the first edit"* | 2026-08-20 (CFG-0160) |
| Phase 0 | *"Nothing verifies that the earlier pass verified anything"* | 2026-08-20 (CFG-0158) |
| Phase 0 | *"An empty return is a fact about the parse, not about the project"* | 2026-08-22 |
| Phase 1 | *"The selection is judgement with no determinate output"* | 2026-08-20 (CFG-0158) |
| Phase 1 | the **matcher** row — red-first is owned here rather than handed to `write-test` | 2026-08-18 |
| Phase 1 | the **matcher** row — the verdict floor, and the ordinary-branching exclusion | 2026-08-19 (CFG-0151) |
| Phase 1 | the **spec** row — *"the invariants whose subject this edit touched"* | 2026-08-19 (CFG-0151) |
| Phase 1 | *"The deliberate case has no red build at all"* | 2026-08-20 (CFG-0158) |
| Phase 2 | step 1's closed list, and its say-so obligation | 2026-08-19 (CFG-0151) |
| Phase 2 | step 2's *"Say which pairs you read and which fired"* | 2026-08-20 (CFG-0158) |
| Phase 2 | step 2's *"a coupling this edit merely walked past"* | 2026-08-20 (CFG-0158) |
| Phase 2 | the gate's findings scoped to what this edit changed | 2026-08-20 (CFG-0158) |
| Phase 2 | *"A whole-tree build is not one of those"* | 2026-08-24 (CFG-0202) |
| Phase 2 | *"`shellcheck` is not a script's whole gate — running it is"* | 2026-08-14 |
| Phase 2 | the script row's *"Scope: a script this edit wrote or changed"* | 2026-08-20 (CFG-0158) |
| Phase 2 | the generator row's say-what-you-read obligation | 2026-08-19 (CFG-0151) |
| Phase 2 | the C++ sanitizer row's category floor | 2026-08-20 (CFG-0158) |
| Phase 2 | *"Then tests"* — scoped to what this edit changed | 2026-08-22 |
| Phase 2 | *"tests this edit's changes cannot reach"* are reported and handed on | 2026-08-20 (CFG-0158) |
| § Verb and command traps | `project_conventions` — *"Forbidden from firing where every source exists"* | 2026-08-20 (CFG-0158) |
| § Run housekeeping | *"That removal test is judgement with no determinate output"* | 2026-08-20 (CFG-0158) |
| § Verb and command traps | `find_sources` is C/C++ only, and is not a call-site verb | 2026-08-22 |
| Phase 1 | the index's ‡ marker, and the legend for it | 2026-08-28 (CFG-0270) |
| Phase 1 | *"added a guard or precondition"* joining the category-noun set | 2026-08-24 |
| Phase 1 | the category-noun limit itself | 2026-08-20 (CFG-0158) |
| Phase 0 | *"A contract can sit beside its test"* | 2026-08-28 (CFG-0270) |
| `triggers.md`'s preamble, on the once-per-project read | *"Nothing verifies that the read happened, or that it happened whole"* | 2026-08-19 (CFG-0151) |
| `triggers.md` § C++ / Qt | the enum row's `default:` carve-out | 2026-08-20 (CFG-0158) |
| `triggers.md` § Python | the default-argument row's say-what-you-concluded obligation | 2026-08-20 (CFG-0158) |
| `triggers.md` § Shell | the quoted-expansion row's *"`shellcheck` is the exactly parallel tool"* | 2026-08-19 (CFG-0151) |
| `triggers.md` § CI workflows | the `yamllint` row's boundary against the neighbouring row | 2026-08-20 (CFG-0158) |
| `triggers.md` § The target is not your machine | *"Ask the repository, not a container"* | 2026-08-19 (CFG-0151) |
| `triggers.md` § Source-scrape tests | *"The message should name what the test actually searched for"* | 2026-08-19 (CFG-0151) |
| `triggers.md` § Watching an assertion fail once | *"Look for the project's own switch first"* | 2026-08-20 (CFG-0158) |
| `code-pairs.md` § The growth rule | *"Nothing records the first occurrence, so the trigger rests on recall"* | 2026-08-19 (CFG-0151) |
| Phase 0 lookup 1 | the retry's *"Scope the retry with a `lane` or a `glob`"* | 2026-08-31 (CFG-0273) |

## Where this skill sits

From `SKILL.md`'s opening, beside *"Why a rule here reads as it does"*.

`workflow.md` § 6 conditions 2 and 3, together — **condition 3 happening
*during* condition 2 rather than after it.** That is the whole design. The
compiler finds much of what a change breaks, minutes later. This skill finds
what it cannot see at all, in seconds, and most of what it can before the
build starts.

**Live run under the derivation method, with the tool envelopes:
`<author-machine>/docs/write-code-live-run-<project>-2026-08-22.md`.**

## The admission test

From `SKILL.md`'s opening, *"Every rule below traces to that sentence"*.

**A check that would not change a line of this edit, and would
not catch this edit breaking something else, has not earned a place in the
loop.** **Nothing decides whether that test was applied** — it is a
counterfactual about an implementation nobody wrote.

**That admission test is declared housekeeping.** It addresses whoever next
proposes a rule for this skill, not a run doing an edit: remove it and every run
selects, performs and reports exactly the same checks.

## The questions — calibration

From `SKILL.md` § What it must answer, after Q4.

**Q1 is judgement; Q2 and Q3 are mechanical; Q4 is a lookup with a judgement at
the end.** Almost every rule in `SKILL.md` serves Q2 or Q3, because those are the ones a
rule can actually decide. **That second sentence is calibration, not a check**
— it tells a reader what to expect of the rules in `SKILL.md` and selects none of them.

**Do not renumber Q1–Q4.** They are cited by number in `SKILL.md` and at Phase 0. 
The same holds for every question cited by number, Q5 included.

## Scope — `check-code`'s `uses:` pin tool

From `SKILL.md` § Scope, the sweeping bullet, after *"The owner is
`check-dependencies`, on every surface"*.

**`check-code` holds a `uses:`
pin tool and does not select it.** `pinact run -check` reports every `uses:`
pinned to a mutable tag *or behind its latest release*, but it sits in step
4's extra tools, which that file says "selects nothing", and no step-2 signal
row picks it. So it runs only when named at the prompt. Check step 2's
table for the tool by name rather than reasoning from which skill sounds like
the owner.

## When to run — the forecast

From `SKILL.md` § When to run, *"These triggers are a forecast"*.

*Will touch more than one file* is settled only once the task is over, and a
skill that was never invoked leaves no trace — so a missed invocation is
indistinguishable from a task with no trigger. 

## When NOT to run — the label and the docs routing

On `SKILL.md` § When NOT to run's first bullet, whose exclusion half
§ Run housekeeping labels a cost rule:

**The version
limb rests on its own carve-out in that bullet, not on this label** — inside a larger
run a bump still fires rows. **The carve-outs are not part of that label**; they
change coverage.

From its second bullet, *"A documentation-only edit"*:

Mechanical checks are `check-doc-facts`; a
contract document's cold read is `review-contract`; a `SKILL.md` with its
`references/` is machinery, so `review-contract` is not its reviewer
(`CLAUDE.md` rule 14). **That rule excludes it from the contract GATE and says
nothing about the deterministic checks**, which reach any document. **That
routing is declared housekeeping, and nothing outside the run checks it**: it
sends a different genre of work to other owners and changes no line of this
edit.

## Phase 0 — ordering, span, and the read-it-now clause

From `SKILL.md` Phase 0, *"Nothing records whether they preceded the first
edit"*:

The four are verb
calls, so *that* they happened is on the transcript; their position relative to
the first edit is not, and a run that edited first and looked up afterwards
reports the same four lookups and the same contract. The ordering is what buys
the saving — writing to a contract is free, reconciling to it afterwards is a
rewrite.

From Phase 0, before *"The one thing that DOES stale a held contract"*:

**A task is not a batch, and the span does not stale it.** One Phase 0 covering
many edit batches over hours is the rule working, not a gap in it: lookup 1
re-fires per new file group, which is the only part scoped to files, and
priors, reuse and convention are properties of the task whatever its duration.
**That reassurance is a cost rule and § Run housekeeping declares it** — it
decides only whether a long run re-fetches, and a run that re-fetched would hold
the same contract. The sentence after it is not in the label.

From lookup 1, *"Read it now"*:

The second clause restates Phase 0's ordering argument
above, at the point where it fires.

## Phase 1 — upkeep

From `SKILL.md` § Phase 1, *"Scan the left column"*:

**A row added to `SKILL.md`'s table gets its file in
the same edit**, or no run can reach it.

From `references/gate-reds.md`, the scrape-test note:

Stated in `references/gate-reds.md` as well as in `references/triggers.md` because a rule
firing per edit states its scope and its say-so in `SKILL.md`'s own files too — a second
session may never have opened that reference. 

From § Phase 1, after *"Detail per language and file type"*:

**A rule that fires per edit states its scope and its say-so in `SKILL.md`, even where
`references/triggers.md` states them too.** The two files are read on different
schedules — `SKILL.md` per edit, `triggers.md` once per project — so a limit living
only there is a limit a run need never meet. **The duplication is deliberate and
is already the house practice**: `triggers.md`'s enum row carries `SKILL.md`'s
own carve-out and records that it *"was missing here"*. Which governs where the
two disagree: `SKILL.md` § Phase 1.

## Phase 2 — the order and two records

From `SKILL.md` § Phase 2's opening:

Ordered so the cheap checks run before the expensive one. **That ordering is a
cost rule, not a purpose rule** — see § Run housekeeping. Every step runs either
way; the order changes only what a failing run costs.

From step 2, *"Pair list"*:

This step has still
never run against a real pair list. **That is a record, not a rule — declared
housekeeping**: it says how much evidence stands behind the step, and
instructs no run.

From step 4, *"Diff read"*:

   **Measured 2026-08-17: silent four times out of four**, on a run whose edits
   were each small enough that every changed line was already known. Kept
   anyway — a drive-by is invisible precisely when you believe you know the
   diff. **The streak broke on the fifth, and the counter-measurement is why
   the step's expect-silence line was hedged.** Reported 2026-08-25: a
   NaN guard zeroed two of the three fields it had to and left the third, so a
   non-finite input still propagated through a multiply. The edit was small,
   every changed line was known, and no test would have caught it. So **do not
   read the 2026-08-17 figure as a licence to skim a small diff** — what it
   measures is the yield's rarity, never its size. **That sentence addresses a
   run and traces**; the file-wide housekeeping declaration does not cover it.

## Cost discipline

On `SKILL.md` § Cost discipline, which is cost and not purpose:

What it protects is that the skill stays cheap enough to actually run every
time — which is why the skill gets run at all, and not what it is for.

- The lookup-budget bullet stays on `SKILL.md` § Cost discipline: its limits bind a run.

From its third bullet, *"Ants MCP verbs are the default path"*:

Some rows name no verb at all —
  **a file a scanner reads once tracked**, **branch on new input**, **live and
  shared**, **visual-only change**, **measurement** and **another
  environment** — because none applies: staging a path, reading a branch,
  querying a service manager, capturing a frame, checking the process table,
  querying a distro. `CLAUDE.md` § 18.

## Verb and command traps — placement

From `SKILL.md` § Verb and command traps' opening:

Each costs a full cycle when hit. **That warrant is declared housekeeping** — a
wasted cycle is cost, and every trap in that section fires identically without it.
**`SKILL.md` § Verb and command traps is the home for the argument
traps.** Where Phase 0 or Phase 1 names one at its point of use, that is a
pointer, and that section is the text to correct. **That placement rule is declared
housekeeping** — it addresses whoever next edits this skill, and no run behaves
differently for it.

## Red flags — what the table is

From `SKILL.md` § Red flags, *"Every row fires on a thought the runner had"*:

**That records an unverifiability; it does not
make the red-flag table calibration.** This skill treats the Phase 1 table and the
once-per-project `triggers.md` read as coverage on exactly that footing —
unverifiable and tracing both.

**The rows deciding whether a check runs trace.** *"No test covers this"* is
one: `references/code-pairs.md` § What it cannot do names the red-flag table as its
home, and a run that skips checks on a wrong belief about coverage leaves this
edit's blast radius unexamined. **A row that is calibration rather than a check
owes that label in its own cell**, as several already carry their own firing
boundary there. **That sentence is declared housekeeping** — it addresses
whoever writes a row, and no run behaves differently for it.

## Run housekeeping — useful, and NOT purpose rules

Moved whole from `SKILL.md` § Run housekeeping (2026-10-15, CFG-0773).
The table's rows are the labels: since 2026-11-19 (CFG-0913) no rule in
`SKILL.md` carries one in place.

Named as a group so they are not defended as though they traced. Remove any of
these and the implementation is exactly as short, as correct and as clean.

**That removal test is judgement with no determinate output.** It is a
counterfactual about an implementation nobody wrote, nothing records that it was
applied to a row before that row was admitted, and nobody outside the run can
check the answer. Kept on that footing — it is the only test the housekeeping table has. The
Phase 1 index is the demonstration: it was answered wrongly, and the
skill's own dated report is what refuted it.

**Safety is not in the housekeeping table, and is not tradeable against coverage.**

**Scope, and it is one obligation, not a category.** It covers the
live-and-shared row's restore — put the daemon back, and verify it came back —
and nothing else. That does not trace to the Purpose sentence: the
implementation is exactly as clean either way. It is kept because leaving a
user's machine broken to check your own work is not a trade this skill gets to
make. **A future rule does not become safety by being called safety, and
inherits none of this standing** — same bar the cost table sets in
§ Run housekeeping's last paragraph. **That sentence is declared housekeeping** — it addresses a future editor,
and no run behaves differently for it. `verify-instructions` § Safety puts its own safety rules on the same
footing — not tradeable against coverage — **but not in the same shape**: this
skill calls Safety one obligation rather than a category, where that skill names
it a category on purpose and gives it an isolation table. Narrowed 2026-09-26;
the claim of a shared shape was false.

**The perturbation half DOES trace**, and stays a purpose rule: reading a
reconnect path is not checking it.

| Rule | What it actually serves |
|---|---|
| ≤3 lookups per edit | This skill's own token cost |
| Preferring MCP verbs to raw tools | The same |
| `apply_edits` over N `Edit` calls — the **token-cost** half | This skill's own token cost. Its *atomicity* half does trace and stays in `SKILL.md` Phase 1: *"a partial sweep is worse than none"*, and a half-applied rename is an implementation that did not land clean.  |
| "Never a subagent inside the loop", including its *"Fan-out review is `review-code`'s"* | The same. Its ground is cost and is stated where it sits: *"a skill costing an agent per edit gets skipped by edit three"*. § Scope's bullet points to § Cost discipline rather than stating a second bar, and § What this skill is NOT's *"Not a reviewer"* is a restatement that section already labels. **No copy is rescued by another** |
| *"Loaded on demand"* on the `references/rationale.md` pointer | This skill's own token cost. By that sentence's own second half no rule lives there, so a run that read it anyway lands the same code |
| **Any clause naming the substitute route beside a trap's prohibition**, wherever it sits in § Verb and command traps | This skill's own token cost, and a pointer. Each trap's prohibition traces; naming the replacement does not. **This is the class, not a list**: a clause of this shape written later is covered without being added to the housekeeping table. *"Use `workspace_search` or `codebase_index` for a topic there"*, *"The real answer is `file_outline` on a sibling"* and `find_caller`'s coverage note are instances. Phase 0 lookup 4 already makes the `file_outline` call unconditionally |
| The verb-argument name trap — `task_type`, not `kind` | A wasted cycle. It refuses with `bad_args`, which is loud and self-correcting. Which other traps announce themselves is that section's opening paragraph |
| `invariant_check`'s `mode` default, and one file per call | The same, plus response size. *"Stop once you have the contract"* and *"widen only if the first call is empty"* are in this row too: every file the edit touches gets its own call regardless (Phase 0 lookup 1), so they set the order and nothing else. **That every touched file gets a call is NOT in this row and traces** — it decides whether a spec governing one of them is seen |
| Phase 2's cheap-before-expensive ordering | What a failing run costs. Every step runs either way |
| § When NOT to run's first bullet — the **exclusion** half, on its typo and comment limbs only | The run's own cost: the Phase 1 table fires zero rows on either. **The version limb is outside this label** — a bump made inside a larger run still fires the CMake row and the pair list's version seed, so excluding it would change coverage, and the bullet says so itself. Its carve-outs trace and stay |
| Phase 0's held-contract bypass — the **do-not-re-fetch** half only | This skill's own token cost. *"Never covers lookup 1"*, *"never reaches lookup 2's verify-the-claims half"* and the verification bullets trace and stay |
| `task_priors`' `description` argument | A wasted cycle, same as the name-trap row |
| `project_conventions`' `task_type` **value** set — `"fix"` is not one | The same. A loud `bad_args` refusal, self-correcting like the name traps |
| Phase 2 step 1's **deferral** — not its closed list, and not its say-so | Re-searching the tree N times. Coverage is identical either way |
| `argument-hint` | a display string at the prompt. § When to run is the authority on `--resume` |
| *"Do not renumber these"* | this document's own citation integrity |
| **Any clause naming which other skill owns work this skill excludes**, wherever it sits — `SKILL.md` or a `references/` file | another skill's coverage. The exclusion or boundary beside it does the coverage work and traces; naming the owner does not. **This is the class, not a list**: a clause of this shape written later is covered without being added to the housekeeping table, which is why the row is not a set of instances. § Scope's routing sentences, § When NOT to run's docs routing (§ When NOT to run — the label and the docs routing) and `references/rows/version-pin.md`'s *"an ordinary `check-code` run does not answer the pin question at all"* are instances of it. **Scope: the CLAUSE, never the paragraph it sits in** — § Scope's *"The distinction is scope, never the tool's name"* sits in one of those paragraphs, is not routing, and traces |
| § When NOT to run's **second** bullet — the **exclusion** half only | the run's own cost, on the first bullet's own argument: no row fires on a prose file. Its carve-outs trace and stay |
| § When NOT to run's **third** bullet | a restatement of § Scope, on the footing § What this skill is NOT already uses |
| Phase 0 form 4's route preference | this skill's own token cost. Both routes return the contract **where form 4's stated condition holds** — the briefing names every governing spec. Outside it the run is on lookup 1, which the housekeeping table does not reach |
| Phase 1's rule-14 gate obligation | a different genre of work, routed elsewhere. The rule disclaims the outcome itself |
| § When to run's *Already invoked this session? Do not invoke it again* | This skill's own token cost: it saves reloading the file |
| Phase 0's *The argument is `files`, an array* | This skill's own token cost. Both spellings now succeed (§ Two argument-name traps stopped being traps) |
| `red-first.md`'s *Copying the file to scratch and restoring it avoids the list altogether* | A substitute route beside a trap's prohibition, outside § Verb and command traps. Same ground as that row |
| § Scope's *it is the one that keeps the skill cheap enough to run every time* | A cost argument, not part of the boundary. The boundary traces; why it is affordable does not |
| Phase 2 step 3's *surface it instead* | Code this edit did not write: on the same footing as the acquisition row's surfacing half |
| Phase 2 step 5's *This is the registration half*, its pointer to the matcher row | Upkeep: it defends the rule to a future editor and selects no step |
| § Verb and command traps' *Send a suite's or build's output to a file, or filter it* | This skill's own token cost, on the filtering sentence only. Reading the real exit status traces |
| `gate.md`'s *It does not fire on a script that publishes, pushes a tag, installs, uploads or deletes* | Not the Purpose: removing it adds coverage and changes no line. It stays because it carries a `CLAUDE.md` hard line — nothing that takes other sessions down, nothing with no other copy thrown away. It is not Safety, whose scope above is unchanged |

**The Phase 1 index and the once-per-project `triggers.md` read are NOT in the
housekeeping table.** Both decide which checks a run reaches, so both are coverage.
§ The two housekeeping labels that went holds why each was labelled and why the label went.

**§ Cost discipline's three — the lookup budget, the no-subagent rule and the
MCP-verb preference — are why the skill gets run at all.** That is a real
argument and it is not the Purpose sentence; a future cost rule does not inherit
their standing. **That clause is declared housekeeping** — it addresses a
future editor, and no run behaves differently for it.

## What this skill is NOT

From `SKILL.md` § What this skill is NOT's opening:

 Each restates a line § Scope
already draws, so removing any of them leaves this edit's implementation exactly
as clean — a run that also swept, also reviewed, or also built the harness would
land the same code. They are kept because a boundary a reader meets at the end
of the file is where a run actually checks itself, and § Scope's own defence of
them is a cost argument (*"it is the one that keeps the skill cheap enough to run
every time"*), which `SKILL.md` is explicit is not the Purpose sentence.

## Moved from `SKILL.md` on 2026-12-22

Moved verbatim. Each entry names the rule it came from. The
judgement disclaimers below became one rule at the top of `SKILL.md`,
*Most steps below are judgement no tool decides*; each step still says
what to name.

**Top of `SKILL.md`, the admission-test scope note (moved whole; *Why a rule here reads as it does* is its pointer):**

**Scope: the admission test (`references/rationale.md`
§ The admission test) governs what is ADMITTED here, not what a run may
skip.** It is the bar a proposed rule clears to be written down at all. Once a
row is in the table and the edit selected it, the run does it — arguing a
selected row away at run time is the first line of the red-flag table, not an
application of this rule. **Forbidden from firing on a row that declines itself
under a carve-out that row states** — the distinctiveness floors, and every
other branch saying outright that it does not fire and that the run says so.
Declining there is the row working, and reporting it is the check.

**§ When to run, its opening:**

**These triggers are a forecast, and nothing outside the run checks them.**

**§ When to run, the `--resume` bullet, after *Say both*:**

A report that does
  not say so is indistinguishable from a full one.

**Phase 0, its opening:**

**Nothing records whether they preceded the first edit.**

**Phase 0 lookup 1, before *name the specs you dismissed*:**

**Whether a match is incidental is
   judgement and no tool decides it**

**Phase 0 lookup 2, before *name the ones you checked*:**

**Nothing verifies this, and which
   claims the edit rests on is judgement**

**Phase 0 lookup 3, after *Read the sibling instead, and say you did*:**

Whether it holds reuse is judgement and no tool decides it.

**Phase 0 lookup 4, after the `file_outline` call:**

**The comparison is judgement with
   no determinate output** — the call is on the transcript and the reading is
   not

**Phase 0 lookup 4, why the lookup traces:**

**What makes this trace is Phase
   0's own line — it replaces a class of rewrite**: code written against the
   wrong conventions is rewritten in review, so the shortest correct
   implementation is the one that did not have to be written twice.

**Phase 0 lookup 4, the `sources[].exists` pointer:**

It fires where a project is
   not laid out like this machine's skeleton, which is the common case off this
   machine.

**Phase 1, its second paragraph (moved whole; the say-so stays in `SKILL.md`, shortened):**

**The selection is judgement with no determinate output, and nothing verifies
it happened.** *The table fired zero rows* is a legitimate outcome, and from
outside the run it is identical to a table nobody opened. **So say which rows
you selected, and say when none fired** — rather than reporting Phase 1 clean.

**Phase 2 step 2, after *Say the list was absent*:**

— a skipped step and an
   unopened one are otherwise the same report.

**Phase 2 step 2, the pair walk:**

**The whole walk and the match are a read with no determinate output, and
   nothing verifies either happened.**

**Phase 2 step 3, *Outside Python this step names no linter*:**

and nothing verifies it happened.

**Phase 2 step 4, the trace test:**

**The trace test
   itself is judgement**

**Phase 2 step 4, the trace test:**

and its own
   What-checks-this table records that nothing automates it.

**Phase 2 step 4, its verbs paragraph, last sentence:**

Nothing checks that they ran.

**Phase 2 step 4, the Q5 read:**

**Nothing checks this read**

**Phase 2 step 5, *Say what it showed*:**

**Nothing outside the run tells a gate whose output was read from one where
   only the status was — so

**Phase 2 step 5, *Say what it showed*:**

A collected count is a number the
   output prints; abnormal termination is a read with no determinate output.

**Phase 2 step 5, *Name the test and say it appeared*:**

A listing performed and a listing assumed are otherwise the same report.

**Phase 2 step 6, *name the tests you ran*:**

which tests those are is judgement
   with no determinate output

**Phase 2 step 7:**

Nothing checks that the review ran;

**Phase 2 step 8:**

nothing checks that the line names what ran.

**§ Verb and command traps, `project_conventions`' `sources[]` bullet:**

**Deciding which conventions the
  existing sources support is judgement with no determinate output**, so the
  say-so above is what stands in for a check.

**§ Verb and command traps, `project_conventions`' `sources[]` bullet:**

This is the three-silences shape one
  layer up: the verb did not fail, it answered.

**§ Verb and command traps, the `task_type` value bullet:**

— and *fix* is what this skill's own trigger table, `CLAUDE.md`
  and a roadmap bullet's `Kind:` field all call that work, so the natural
  argument is the wrong one.

**§ Verb and command traps, the `task_type` value bullet:**

**This is a *value* trap, not
  a *name* trap**, and it is listed first because the name traps are the ones
  a reader is scanning for: the name traps below refuse an argument's spelling,
  this one refuses its content, and both cost the same cycle. 

**§ Red flags, its opening:**

**Every row fires on a thought the runner had, so nobody outside the run can
check the table was consulted.**
