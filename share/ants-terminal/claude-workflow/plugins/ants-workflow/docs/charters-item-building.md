# Charters 7-14 — the item-building family

> Part of the charter set. **`docs/charters.md` holds the preamble
> every charter is read under — § Naming, § One skill, an assembled brief — and
> § The index, which says which charter governs which skill. Read it first.**

From a queued item to a closed one: spec, test, code, the checks over it,
and the disposition of what they find.

## The family

**`workflow.md` § 6's six conditions are the spine, and they are what makes
this a set rather than eight separate decisions.** Written 2026-08-12, from a
read of all eight predecessors.

**The mapping is not one charter per condition, and pretending otherwise sends
a builder looking for a condition that is not there.** Charters 8, 9, 10, 11
and 14 own conditions 1, 2+3, 3, 4 and 5, and the seams between *those* are
the conditions' seams. Charters 7 (`write-spec`), 12 (`review-tests`) and 13
(`verify-delivery`) sit alongside the six rather than inside them: § 6 says
outright that whether an item needs a spec is not decided there, and neither
test quality nor does-it-actually-work is one of the six. **Condition 6 — the
record is true — is owned outside this family, by charter 2
(`review-ledger`).** Nothing in 7-14 discharges it, and a builder who assumes
otherwise files it into `close-findings`, which does dispositions rather than
records.

**What that read found, and it is the same finding eight times: every one of
these skills does at least one job that belongs to another.** `/audit` executes
the project's CI scripts. `/code-quality-review` carries a whole remediation
workflow and then concedes it belongs to `/apply-fixes`. `/write-code` runs
`actionlint` and `zizmor`, which `/audit`'s own description claims. `/apply-fixes`
authors tests. `/write-spec` hand-rolls the deterministic doc checks. **So the
*not its job* line is the load-bearing half of every charter here**, and where
one names a job, the skill that owns it is named too — an unowned exclusion is
how the work comes back. **Or, where no skill in the rebuild owns it, the
exclusion says so explicitly and records the drop as a decision** — charters 10
and 16 both do, for the CI-script run and for packaging and comment drift.
Without that branch a builder names whichever skill *sounds* like the owner in
order to satisfy this line, which is the failure § The index records at
`/apply-fixes`.

**Condition 3 versus condition 4 is the seam to get right**, because it is the
one the workflow added deliberately and the one the predecessors blur most. A
tool decides it → `check-code`. Only judgement decides a defect →
`review-code`. A cold read of whether a stranger can follow the code is
charter 24's (`charters-lifecycle.md`), outside the six conditions.
`workflow.md` § 6 makes this self-monitoring: **a finding at condition 4 that a
tool could have decided is not a win — it means condition 3 was skipped or its
check is broken.** Every review charter here inherits that as a reporting duty.

---

## 7. `write-spec` — replaces `/write-spec`

**Purpose: so that the contract exists before the code, on the items where
getting it wrong is expensive to undo.**

Subjects: `docs/specs/<ID>-<topic>.md`, and with `--plan` the build order at
`docs/plans/<ID>-<topic>.md`.

**Must answer:** does this item need a spec at all — `spec-format.md` § 1 is
the sole owner and the answer is usually no? Does the draft state every
required behaviour, so the implementer invents nothing? Does every test clause
it names actually run, and fail for the right reason?

**Explicitly not its job:**

- **Reviewing the spec** — `review-contract`, which this skill hands to and
  loops until it converges or reaches that skill's cap, both being clean exits.
  The gate is never this skill re-reading its own draft.
- **Implementing the deterministic checks** — `check-doc-facts` owns them.
  **Invoking it is required, not excluded**: § The index makes every
  `write-` skill end by running its `check-` counterpart, and this skill's is
  `check-doc-facts`. What is out of scope is hand-rolling those checks, which
  is exactly what the predecessor did.
- **Filing the roadmap item.** The predecessor created a bullet from free text
  and flipped its status on completion. An item exists before it is picked;
  that is `workflow.md` § 5's queue, and a spec writer that files work can file
  work nobody queued. Resolve an existing id; if there is none, say so and stop.
- **Splitting a document at the review's loop cap.** That is `review-contract`'s
  stop path, and the predecessor reaching into it — deleting the other skill's
  `RESUME.md`, opening each part's log — is one skill editing another's run state.

**Amending a shipped spec IS its job**, and is the one piece of the predecessor's
Step 8 that survives: implementation discovers things a cold read cannot, and
writing that back into the contract is authoring. The amendment then re-arms
`review-contract` like any other authoring edit.

**Mine:** `/write-spec` — its id/topic resolution, its skeleton drafting rules,
and its record that a spec *"cleared four cold review loops and then failed
three times on contact with an implementation"*, which is the evidence the
amendment path exists at all. Also its trap that `spec_lint` can return `ok`
with `sections_checked: false` — a check that declines to run and reports
success.

---

## 8. `write-test` — replaces `/feature-test`

**Purpose: so that a test exists which fails for the right reason** —
`workflow.md` § 6 condition 1, and nothing else in the family owns it.

**Must answer:** does the test fail *before* the fix, and for the reason
claimed rather than a compile error or a typo? Does it assert observable
behaviour rather than the current implementation? Would it fail again if the
defect came back?

**Explicitly not its job:** judging tests that already exist — `review-tests`.
Running a feature end to end — `verify-delivery`. Writing the fix —
`write-code`. Deciding whether the item needed a spec — `spec-format.md` § 1.

**The red run is the deliverable, not a step toward it.** A green-only report
proves nothing: the test may be a tautology, or may assert what the fix was
meant to do rather than what it does, and both look identical to a passing run.

**So this skill performs the red run itself, on the real tree, and never
accepts one from a report.** The subagent authors — the contract, the test, the
build wiring — and the parent runs it. A `write-` skill may delegate the
authoring; it may not delegate its own check. **The predecessor read the red
run out of its subagent's summary, which is the same act as taking a check's
word for having run.** That is the anti-pattern, not the instinct to copy.

**Mine:** `/feature-test` and its `feature-test-writer` subagent, essentially
whole. Carry its rebuild trap verbatim: rebuild on **both** sides of the fix,
because a stale binary reports the previous build's verdict, which turns the
red run green and proves nothing; and never `git checkout <sha> -- <files>`,
which silently overwrites unstaged edits.

---

## 9. `write-code` — replaces `/write-code`

**Purpose: so that the shortest correct implementation lands mechanically
clean, and readable to a stranger** — conditions 2 and 3 together, condition 3
happening *during* condition 2 rather than after it.

**Must answer:** is this the shortest correct implementation (`coding.md` § 1)?
Has every check a tool can decide been run on what this edit changed? Does the
edit's blast radius reach anything that now states something false? **Would a
stranger follow what this edit wrote?** That last is charter 24's per-subsystem
questions, which hold code against `coding.md` §§ 1.3, 1.4, 3 and 4, asked of
the diff before the gate. Readability added by the user 2026-10-19
(CFG-0830).

**Explicitly not its job:**

- **Sweeping code this edit did not touch.** The predecessor's version-pin rule
  fires on *"every one already sitting in the file you are editing"*, not only
  the pins the edit writes. That is a standing sweep with an
  edit as its trigger, and it belongs to **`check-dependencies` (charter 16),
  which already runs it** — questions 1 to 3 of that charter are the pin sweep.
  **`check-code` HOLDS a `uses:` pin tool and does not select it** —
  `pinact run -check` sits in that skill's step-4 extra tools, which select
  nothing, so no step-2 signal row picks it and an ordinary run never answers
  the pin question. Corrected 2026-08-19: this read *"Not `check-code`, which
  never claims pins"*, and the live `write-code` § Scope had already been
  corrected the other way on 2026-08-17. `CLAUDE.md`'s version of this same
  sentence was wrong five times; **check step 2's table for the tool by name
  rather than reasoning from which skill sounds like the owner.**
  **The pins this edit touches or introduces are in scope; the rest are not.** The stale-pin run that motivated
  the rule found real defects, and it found them as a sweep.
- **Static-analysis sweeps.** `actionlint`, `zizmor`, `vulture`, `shfmt`,
  `typos` and the workflow-security pass are `check-code`'s. **Only the first
  two are named in `/audit`'s description; the rest appear in its body, so
  charter 10 has to pick them up deliberately or they fall out of the
  rebuild** — which is the shape of overlap this whole family is being redrawn
  to end. **Two tools split by SCOPE rather than by name, and neither belongs
  on that list.** `shellcheck`: the file this edit just wrote is `write-code`'s
  gate, and `shellcheck` over the repo is the sweep. **`yamllint` the same
  way** — the YAML file this edit wrote is `write-code`'s gate, and the
  tree-wide lint is `check-code`'s, which selects it on
  `.github/workflows/*.yml` **and** on `*.yml` / `*.yaml` outside that
  directory, so a project's own `config.yaml` has a routine owner. It did not
  until 2026-08-18. `yamllint` was absent here entirely until 2026-08-19, and
  the first repair put it in the flat list *and* called it a scope split —
  contradicting the shipped `write-code`, whose gate runs `yamllint` **on the
  YAML file this edit wrote**.
- **Building missing tooling.** *"No in-engine capture path means the check is
  to add one"* makes an edit check into a project. Report the gap; do not
  absorb it.
- **Reviewing finished code** — `review-code`; whether a stranger can follow
  it, `review-readability` (charter 24), live 2026-10-20. **Working a findings
  list** — `close-findings`. **Fan-out review** — never a subagent inside the
  edit loop.

**Mine:** `/write-code`, which is the richest evidence base of the eight and
should be mined hardest for traps rather than structure. Non-negotiable
carries, each measured: a custom allocator makes ASAN blind, so the clean run
proves nothing; `ctest -R` filters test *names*, not build targets, so a
filtered run can report 100% passed having matched almost nothing; `find_sources`
is C/C++ only and returns zero files on Python; and the three-silences trap —
a tool that is not installed, a tool that crashed, and a tool that found
nothing are indistinguishable unless you `command -v` first.

**Its trigger table is the mechanism to keep, and so is the index over it** —
the predecessor already carries both, having measured the failure the index
exists to stop: *"Reading all twenty rows to select two"*. Carry the shape;
there is nothing to fix here.

---

## 10. `check-code` — **live 2026-08-15**; replaced `/audit`

**Purpose: so that every defect a tool can decide is found by the tool, not by
a reviewer.** Condition 3's instrument — invoked during writing, and
re-runnable after.

**Must answer:** which tools apply to this project, is each installed, and did
each actually run to completion? What did they find, and which of it matches a
**recorded** calibration — a known false-positive list applied mechanically, so
the run is reproducible? **Deciding a finding's merit case by case is judgement
and is `review-code`'s**, per this file's own verb table, which admits the
recorded list and refuses the case-by-case call.

**It takes two scopes, and must say which it is running.** The files an edit
changed, when `write-code` hands off; the whole tree when run on its own.
Charter 9 forbids `write-code` the sweep, so the whole-tree run is this
skill's or nobody's.

**Explicitly not its job:**

- **Running the project's own scripts.** The predecessor enumerates scripts
  referenced from CI workflows and *executes* them, treating any output as a
  finding. That is running someone's gates, not analysing their code. **It has
  no owner in the rebuild and is dropped, not rehomed** — `verify-instructions`
  shares its *shape* but not its subject, which is `README`, `INSTALL`,
  `CONTRIBUTING` and runbooks, not CI-referenced scripts. Naming a shape is not
  naming an owner, and this file's own rule says an unowned exclusion is how
  the work comes back. Recorded here so the drop is a decision rather than an
  oversight; widening `verify-instructions` to cover CI scripts is the change
  to make if it is wanted.
- **Judgement findings** — `review-code`. **Test-suite quality** —
  `review-tests`.
- **Writing to the roadmap.** Findings leave this skill as findings;
  `close-findings` owns what happens to them. **Same for the false-positive
  *ledger*, and the distinction from the calibration above is the whole of
  it:** a calibration is a standing list this skill applies to raw tool output
  before anyone sees it, and it stays here; a ledger records what happened to
  findings that reached a human, which is finding-management and is
  `close-findings`'.

**A crashed tool is not a clean tool, and that must be checkable.** The
predecessor states it as an anti-pattern; here it is a reporting obligation —
name every tool that was skipped and why, because an unreported skip reads as
coverage.

**Mine:** `/audit` for its per-tool invocations and their measured
calibrations, which are worth more than its procedure: `p/cpp` is a 404 on the
semgrep registry and `p/c` errors on every C++ header, yielding zero findings
and N errors; `gitleaks` has no exclude flag and must never be pointed at a
media tree; `ruff` with no config returned 162 findings of which 6 were bugs.
Also its async trap — a full-tree sweep can outlast the MCP request timer and
report a transport failure for a run that completed server-side.

---

## 11. `review-code` — **live 2026-08-18**; replaced `/code-quality-review`

**Purpose: so that the defects no tool can decide are found before release.**
Condition 4, and only condition 4.

**Must answer:** bugs, contract violations and security defects — by judgement,
read cold, one subsystem per lane, against the contracts that subsystem is
bound by.

**Explicitly not its job:**

- **Anything a tool decides.** And when a finding here *could* have been
  decided by a tool, that is a defect in condition 3 and is reported as one
  (`workflow.md` § 6). This is the only place in the family where a finding is
  also a measurement of another skill.
- **Fixing.** The predecessor's Phase 5 is a full red/green remediation
  workflow which then concedes *"Do this under `/apply-fixes`"*. Both halves of
  that sentence cannot be right; the concession is.
- **Prescribing process change.** *"Adopt spec-first workflow for new
  features"* is not a code finding.
- **Whether a feature works end to end** — `verify-delivery`. **Writing to the
  roadmap** — `close-findings`.

**Mine:** `/code-quality-review`'s partition-and-dispatch machinery and its cost
discipline, which is the only measured cost model in the family. Carry its
pre-biasing lesson — an overstated trap in a brief manufactures findings, *"a
float anywhere in a money path is CRITICAL"* producing a HIGH against the one
documented display-only float — and its rule that a memoized partition must be
checked for coverage, because the envelope will not tell you.

**Settled by the shipped skill, 2026-08-18.** The two-tier breadth/depth
dispatch survives as `--two-tier`, **off by default** — so the doc-side refusal
did not transfer wholesale and neither did the code-side measurement. This read
*"Open question, and it should be settled before writing"* until the skill that
answers it had been live for a day.

---

## 12. `review-tests` — **live 2026-08-18**; replaced `/test-audit`

**Purpose: so that the tests actually verify what they claim, and do it fast.**

**Must answer:** does each test verify the thing it says it verifies? Does it
run at all? Is it flaky, order-dependent, leaky, or slow enough to change
behaviour?

**Explicitly not its job:**

- **Test style** — naming, structure, splitting a long test, parametrising
  similar cases. These were dimensions until 2026-07-30 and were cut.
- **Duplicate-test hunting** — retired 2026-08-12, and named here because this
  is where it would come back.
- **Secrets and unsafe deserialisation in test files** — `check-code`.
- **Scaffolding a missing test** — `write-test`. **Citation conventions in its
  own output** — `check-doc-facts`.

**It runs the suite, and that is a side-effecting act inside a read-only job.**
It must be declared, and **a baseline run that was skipped must never read as a
clean one** — the predecessor records exactly that failure mode.

**The name stays `review-`, settled 2026-08-14 (CFG-0119).** § Naming reserves
*run the thing and watch what happens* for `verify-`, and charter 3 records a
rename forced by exactly that mismatch. The question that separates them is
**whether the run is the deliverable or evidence for a judgement.**
`verify-instructions` runs a README's steps and the run *is* the answer; there
is nothing left to judge. Here the answer is a judgement about the tests — does
each verify what it claims, is it a tautology, is it flaky — and the suite run
is one input to it. `write-test` sits on the other side of the same line, which
is why its own charter says its deliverable is a run.

**Mine:** `/test-audit`'s dimension list, minus everything already cut.

**Re-read `test_audit_partition`'s descriptor before carrying any trap from
the predecessor.** Both of the ones it records are now false: `quick` is not a
field at all, and the schema is `additionalProperties: false`, so passing it
is a refusal rather than a silent no-op; and `dimensions: auto` already omits
the five style dimensions rather than seeding them. What still holds is that
`pre_pass_dimensions[]` is a prioritisation hint and not a coverage list. The
predecessor's text is dated 2026-08-03 and the verb moved under it.

---

## 13. `verify-delivery` — replaces `/feature-review`

**Purpose: so that a feature claimed as shipped actually works for a user.**

**Must answer:** for each user-visible promise, does the feature deliver it
*when run*? Where does the path first stop delivering?

**Explicitly not its job:**

- **Reading code and inferring.** The method is running the thing; a lane that
  read the path and concluded it works has not performed this skill.
- **Code quality past the first break.** Once the path stops delivering, the
  rest of it is `review-code`'s.
- **Grading the promise's prose.** Whether a promise is *well written* is
  nobody's, by choice. Whether it is unfalsifiable or contradicts another is
  charter 2's, and charter 2 states that question.
  **A promise this skill cannot turn into a sentence a run would falsify is
  still reported here** — as a promise that was not verified, and why. Writing
  that sentence is a step of this skill (see *Mine*), so the failure surfaces
  here whatever owns the prose.
  **You may defer to the shipped `review-ledger` for it — it ships the question
  as Q5 (2026-08-25, CFG-0148).** That does not lift the sentence above: a
  promise reaching a run of THIS skill and failing to become falsifiable is
  reported here, by the run that could not use it, whoever owns the general
  question. Deferring is for the promises this skill never sees.

  Checked 2026-08-19 (CFG-0147), and true until Q5 shipped: that skill's four
  live questions were recorded-not-shipped, shipped-not-recorded, a citation
  that does not resolve, and a status that is not true, so charter 2's question
  had no implementation to route to. This bullet previously said its
  Must-answer list "now carries the question".
- **Changing the record.** The predecessor flips a falsified ✅ bullet back to
  🚧. Flipping is a disposition, and dispositions are `close-findings`'.
- **Fixing.**

**Running the app is not reaching the feature**, and that distinction is the
skill's core measured lesson: on one project five of ten features were
unreachable in a running app, so a launch proves nothing. Repros go in a
temporary directory, never the project's test tree — three of four lanes once
wrote test files into `tests/` and broke the project's gate mid-run.

**Mine:** `/feature-review` Phase 1 whole — the enumeration from records,
**and** the two steps that turn a record into something runnable: the filter to
what a user can trigger, and the sentence a run can falsify.

**Two skills enumerate from the same records, and that is correct rather than
the duplication an earlier draft feared.** They build different lists for
different purposes, and neither list is the other's input. `review-ledger`
takes *every* claim, to check it against git, and refuses the user-visible
filter by name — *"This skill spends a query per claim, so the filter would only
hide false records."* This one takes only what a user can reach, because it is
about to spend a lane running each. Neither can hand the other a list at run
time.

**So charter 2's Mine is the record-reading act alone.** It owns neither of the
two steps: `review-ledger` shipped writing no falsifiable sentence at all — its
sources table takes a bullet, an entry, a README claim and a spec Status line
verbatim — and both steps are decided by what the RUN needs, which is this
skill's subject.

**Corrected 2026-08-19 (CFG-0147), twice in one gate.** It first read
*"`review-ledger` (charter 2) owns the enumeration outright; this skill consumes
it"*, which is false against the live `skills/review-ledger/SKILL.md` — so
charter 13 specified a skill whose only input does not exist, and drafting it on
that premise would have produced a front end reading a list nobody makes. The
repair then said *"minus the raw enumeration of records"* and contradicted its
own body four lines below; a cold lane found it the same day. The defect the
original sentence was fixing was real: both charters claimed the front end and
settled it with "the two must be read together so the work is done once", which
named no owner. **Two enumerators was the right answer all along, and what was
missing was the reason.**

**Swept on promotion, 2026-08-31.** The lines in
`skills/review-ledger/SKILL.md` routing the running half to `/feature-review`
by name — its `description` and the body's — became `verify-delivery`'s in the
promoting commit, per `<author-machine>/docs/draft-area-record.md` § Adopting's reference-sweep clause.
The clause reached further than this note predicted: `workflow.md`,
`CLAUDE.md`, `verify-instructions`, `write-test` and `charters.md` each named
the predecessor too, and `skills/_shared/roadmap-fold-in.md` lost its only
caller. Re-run the grep rather than trusting any figure.

---

## 14. `close-findings` — replaces `/apply-fixes`

**Purpose: so that every finding ends with a disposition, and the fixes do not
become the next round of findings.** Condition 5, whose rule `workflow.md`
owns: fixed now, queued as its own item, or dismissed with the reason
**recorded where the next session will find it**.

**Must answer:** is each finding real, checked against current source before
anything is edited? What is its disposition? What else did the batch of fixes
move? **And where does the disposition get written down** — three sibling
charters route roadmap writes here, so a falsified ✅ flipped back to 🚧 is
this skill's `roadmap_log op:"flip"` and nobody else's. Other skills annotate;
none of them flips.

**Explicitly not its job:** finding defects — every review skill in this family
feeds it. Owning the edit — each edit fires `write-code`'s checks, which this
skill calls rather than restates. Authoring tests — `write-test`.

**Its premise is the thing to preserve, and it is not obvious.** At any volume
the dominant source of new defects stops being the original code and becomes
**the previous fixes** — measured, of nine high findings in one loop, five had
been introduced by earlier loops' own fixes. The mechanism that catches them is
a sweep by subject over the union of changes, and the reason it is needed is
sharp: **the referencing side's bytes did not change, so nothing draws a
re-read to it.**

**Mine:** `/apply-fixes` almost whole — it is the least scope-crept of the
eight, and its ledger is the only place the review families' findings meet.
Carry its measured degradations: at volume a JSON ledger decays into a
checklist with `was`/`now` never updated, and the sweep's fields are run-level
rather than per-row, because reporting them per-row leaves them empty on every
row and reads as *the sweep found nothing*.

**Its own blind spot is stated in the predecessor and must survive the
rewrite:** it checks a system against itself, so *"four wrong figures and a
false cost model went straight past it, because every passage agreed about
them."*

---


## Cold-eyes loop log

| Loop | Date | Lanes | Q1 | Q2 | Q3 | Q4 | Outcome |
|------|------|-------|----|----|----|----|---------|
| 1 | 2026-10-19 | 2, cold, via `neutral-lane` — genre pinned `standard`; each lane held every question; packet carried charter 24, `coding.md`'s Purpose, § 1 and What checks this, `workflow.md` § 6, the `charters.md` building-an-item index, and the heads of `write-code` and `review-code` | 0 | 2 | 1 | n/a | **Three verified, three fixed, none dismissed.** First gate on this file since the split, armed by charter 9's readability Purpose and question (100ba19). Two landed on the change: "charter 24's questions" included a once-per-run coverage question a diff cannot answer, now the per-subsystem ones; and charter 9's not-its-job list routed every review of finished code to `review-code`, now naming `review-readability` with no interim owner. One on the family seam, which the change made wrong: "only judgement decides it → `review-code`" now says a defect, with readability charter 24's. Both lanes found the seam and the coverage question. 4b sweep found no collateral. Loop 2 owed. |
| 2 | 2026-10-19 | 2, cold — identical brief; packet rebuilt from disk, adding `charters.md`'s interim-owner rule | 0 | 2 | 0 | n/a | **Two verified, two fixed, none dismissed. 2 of 2 landed on loop 1's text.** "No interim owner" breached `charters.md`'s rule that a live skill naming an unwritten charter names its interim owner; charter 9 now has `write-code` name `review-readability` only once it ships. And the seam line put readability outside the six conditions while charter 9's Purpose puts it under conditions 2 and 3; the seam now scopes that to charter 24's cold read. Both lanes found the first. 4b sweep found no collateral. Loop 3 owed; it is this run's cap. |
| 3 | 2026-10-19 | 2, cold — identical brief; packet rebuilt from disk | 0 | 1 | 1 | n/a | **CAP REACHED (3 for a standard). One verified and fixed, one dismissed. Calm cap: one finding, on the armed sentence.** Charter 9 named charter 24, unwritten, as the source of `write-code`'s questions, so citing it would breach `charters.md`'s interim-owner rule; it now names the `coding.md` sections those questions hold code against. Dismissed: whether the question reaches a long function the edit only appended to, which charter 9's "sweeping code this edit did not touch" and `coding.md` § 1.7 already settle. **Second share: 2 of the run's 6 verified findings fell inside the armed span**; the rest were consequences of it elsewhere in the file. This fix is read by no lane; implementation is the next reviewer. 4b sweep found no collateral. |
