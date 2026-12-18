# Charters — the skills to build, and what each is for

One charter per skill. **The Purpose sentence is the contract**; everything
written into that skill must trace to it. Charters are agreed before the skill
is written, so there is something to measure the rules against.

Families are `ADR-0001` §2. The governing constraint is `ADR-0001` §5: a
review's questions derive from what its documents are *for*, never borrowed from
another family.

## Naming

`<verb>-<object>`, lower-kebab. A name should answer "when do I reach for this?"
without a description. Sorts together, reads as a sentence at the prompt.

**The verb carries real information — it says what the skill *does to* the
object, which is the thing hardest to guess from the object alone.**

**Some verbs read and some write or act, and the split is the important one.** A reading
verb never *authors* its subject — it may repair a defect it has verified, and
`review-contract` and `review-agent-rules` do, while every other live
`review-` skill reports and stops — but it never adds material of its own.
Named rather than counted: this read *"two of the three live `review-`
skills"* when three existed, seven are live now, and a stale denominator
reads as *repairing is what this verb does*. That is
what lets a review be trusted. A writing verb owns the change and is
accountable for what the change moved.

| Verb | Method | Costs |
|---|---|---|
| `check-` | Mechanical. No LLM lanes, no edits. Same answer every run — a *recorded* calibration (a known false-positive list) is allowed and does not break that; deciding a finding's merit case by case is judgement and is not. | Near nothing — run it first, always |
| `review-` | Read it and judge. Subagents, findings, verification. | A finding, a fix, possibly a loop |
| `verify-` | **Run the thing and watch what happens.** Reading proves nothing here. | Slowest; needs a real environment |
| `write-` | **Author the thing**, and run its `check-` counterpart before handing it on — one exemption, `write-test`, per § The index. | One edit per defect caught here, against a dispatch per defect caught later |
| `close-` | Give findings someone else produced a disposition. Edits, but authors nothing new. | Bounded by the finding list it was handed |
| `locate-` | Narrow a report to one place and one hypothesis. Reads; does not judge quality and does not fix. | Bounded — a stated file budget, past which it is a different job |
| `cut-` | Perform an irreversible sequence in an order that survives failure at any step. | Highest here — it publishes, and publishing does not un-happen |
| `start-` | Instantiate a template into a new tree. Asks the questions the template cannot. | One-off per project |
| `adopt-` | Classify an existing thing into one of a known set of states. One question, never an audit. | Near nothing — and a long one is evidence it has become an audit |
| `align-` | Compare an existing thing against the foundation, then act on each gap only as the user chooses. | A report, plus one edit per gap the user closes |

`check-`, `review-` and `verify-` are ordered by cost, so a name tells you what
it will cost you before you invoke it. Where two verbs could fit, the honest one is the
one describing the method actually used.

**`write-` and `close-` were added 2026-08-12** with charters 7-14, which are
the first to use them. Before that the table listed three verbs and read as
complete, while the names it was written to govern already included
`write-code`.

**The table is not closed, and that is deliberate — but a verb outside it
carries an obligation.** **A new verb is admitted by adding a row** — its
method and its cost — not by using it and leaving the table behind, which is
how the table came to read as complete while being wrong.

**`locate-`, `cut-`, `start-` and `adopt-` got their rows on 2026-08-13**, when
charters 15-20 were written (CFG-0091). They sat in use and out of the table
until then, on the reasoning that the reading/writing split it encodes is about
*reviewing an existing artefact* while those four do something else — which was
true and was still the failure the rule above describes.

Retiring: `cold-eyes` (a metaphor — says nothing about contracts), `doc-lint`
(names a tool, not a job), `claude-tidy` ("tidy" understates it; it is a
review), `app-workflow` / `close-phase` (the phase machinery `workflow.md`
replaced), `start-app` ("app" is narrower than what gets built).

## One skill, an assembled brief — the shared mechanism

Settled in `ADR-0001` §3.4, which owns it. Stated here because more than one
skill below uses it and it was otherwise buried in a single charter.

**A skill that serves several kinds of subject does not become several skills,
and does not ship one brief covering all of them.** It ships a core plus one
file per kind, and assembles:

```
brief = references/brief-core.md + exactly one references/<kind>/<x>.md
```

`review-contract` is the worked case: one large shared core plus a small file
per genre. The genre-specific part is a fraction of what any lane loads, so
four separate skills would duplicate the core four times over, and one combined
brief would send every genre's rules to every lane.

**The binding rule it creates, and the reason it is worth the structure:** a
lesson that applies to one kind goes in that kind's file, **or it does not go
in**. Only something true of *every* kind may touch the core. That is a
structural block on the ratchet that bloated the old skills — a lesson could
always be appended to the one shared file, and always was.

**When this is the answer, and when it is not.** `ADR-0001` §2: *the line
between families is the procedure, not the subject matter.* Same procedure,
different subject → one skill, assembled brief. **Different procedure → a
different skill**, however similar the subjects look. `verify-instructions`
runs its subject, `check-doc-facts` never invokes a model, `review-ledger`
queries git — three different procedures, so three skills, not one skill with
three references.

`check-doc-facts` uses the same mechanism for a different reason: its checks are
selected by subject, so a ledger check cannot fire on a spec.

### The code skills assemble the same way — but the parts are not theirs

Every skill that writes or reads source varies by language, so the same shape
applies: a core, plus exactly the language the project uses. `write-code`,
`check-code`, `review-code` and `review-tests` all want it.

**The difference, and it is not optional.** `review-contract`'s genre files are
*the skill's own* — review lessons about reading a spec, which nothing else
owns. **A language file that already exists is not the skill's own.** Three do
— `<pack>/standards/languages/{cpp,python,qt}.md` — and `coding.md` §§ and
`testing.md` already delegate to them for every spelling.

**Where no standard covers the language, run the test below rather than jumping
to a home.** Shell has no file in `standards/languages/`, and this repo is
shell — so the first branch does not settle it: **one skill needs it → that
skill's `references/`; more than one → `skills/_shared/`**, and this section
opens by naming four that want the language part. Corrected 2026-08-19; this
read *"the skill's own reference is the right home"* flatly, which is the fork
the paragraph above forbids. The gap belongs in `standards/languages/`, so name
it rather than settling in.

So a code skill **selects and loads the standard where one exists**; it never
carries a copy of one that does.

```
write-code    = SKILL.md + <pack>/standards/coding.md
                         + standards/languages/<detected>.md
                         + standards/domains/<applicable>.md
```

**Why a copy is forbidden rather than discouraged:** `spec-format.md` once
existed in two places, the copy carried an instruction to keep it verbatim,
nothing checked, and it forked. That is the failure the whole global-standards
scheme was built to remove (`standards/README.md`, and `ADR-0001` § 6). A skill
shipping `references/languages/cpp.md` would rebuild it exactly, one directory
over.

**What a code skill's own references *are* for:** the part that is genuinely
the skill's and not the standard's — how to *detect* which language applies,
which tools to invoke for it (`check-code` runs cppcheck and clazy for C++,
ruff and bandit for Python), and lessons about running them. Those have no
owner in `standards/`, and that is the test: **if a standard already says it,
point at the standard; if nothing does, the reference is the right home** —
**and if nothing does but more than one skill needs it, it goes in
`skills/_shared/` and every skill points at it — except a shared LANE PROMPT,
which goes in `<author-machine>/agents/`.** `agents/review-lane.md` is a lane prompt
shared by several skills, and nothing in `skills/_shared/` is an agent prompt.
The third branch was missing until 2026-08-19, and without it the test returns
*each skill's own `references/`* for shared material, which is the fork the
paragraph above forbids.

### Where the boundary actually falls

The mechanism above invites over-application — everything looks like it could
be one skill with references. Four rules keep it honest.

**1. The test is how much they share, not whether they feel similar.** One
skill with swappable notes is right when the shared part is *large*:
`review-contract`'s four genres share nearly the whole brief, so it is one
skill and four small notes. When two jobs share almost nothing, merging them bolts two manuals
together and every run carries both. `ADR-0001` §2's *procedure, not subject
matter* is the cheap way to predict a large shared part — it is not a separate
rule.

**2. Moving work into Ants MCP verbs makes merging save LESS, not more.**
Counterintuitive and load-bearing. The mechanical half is the half two skills
could have shared. Offload it to verbs and what remains written in each skill is
its **judgement** — which `ADR-0001` §5 forbids sharing across families
outright. So the further the MCP offload goes, the weaker every merge argument
gets.

**3. A verb is a dependency, not shared context.** Two skills calling
`roadmap_query` share nothing at run time — a verb's schema is not in context
until it is called. So *"they use the same verbs"* is never a reason to merge
two skills. It is evidence the verbs are well factored.

**4. A verb must read the standard, never encode it.** The same forbidden copy
as `references/languages/cpp.md`, and worse in code: a rule forked into
TypeScript is invisible to every check that reads Markdown. **`spec_lint` is the
worked example to copy** — its `missing_section` check runs *only* when the
project's format standard carries a `<!-- required-sections -->` block, and is
skipped otherwise, because "a check against a guessed list would fire on every
conforming spec". It also reports size as `line_count` and **never as a
finding**: it refuses the judgement call and hands it up.

**Where this leads for `check-doc-facts`, and it is worth saying now.** Its
charter takes the `check-` verb at its strictest — no judgement at all, and no
LLM lane. The verb table's *recorded calibration* is still open to it: that is
mechanical by the table's own words, and charter 4 neither claims it nor
refuses it. This said *"not even the recorded calibration the verb table
allows"* until 2026-08-19, which is a restriction charter 4 does not carry —
so one builder shipped a known-false-positive list and another refused one.
If the offload succeeds it may correctly stop being a skill and become a
thin dispatcher over `doc_integrity`, `doc_citations`, `doc_symbols` and
`spec_lint` — or nothing at all, with each review calling those directly.
Better to name that endpoint now than to discover it after writing a `SKILL.md`.

**On the non-Ants fallback: name it, never duplicate it.** A skill that spells
out the verb path *and* the full raw-tool procedure holds two procedures that
will disagree — the fork again, inside one file. One clause per step is enough
(`workspace_search`, else `rg`). `CLAUDE.md` rule 18 already carries the two
carve-outs where a verb is *worse* than the raw path, not merely different;
those are about what a verb does, and they survive.

---

## Where the charters live

**This file holds the preamble and the index. The charters themselves are in
three family files**, split 2026-08-28 (CFG-0268) after two consecutive
oscillating caps on a body of 1747 lines, against a per-lane range of roughly
800. Nothing was reworded; the text moved.

| Charters | File |
|---|---|
| 1-6, the documentation family | `charters-documentation.md` |
| 7-14, the item-building family | `charters-item-building.md` |
| 15-24, around the item and the project lifecycle | `charters-lifecycle.md` |

**Cite a charter by its family file and its number** — `charters-item-building.md`
§ 11. A citation naming *this* file plus a charter number no longer resolves,
and every one in the tree was updated in the splitting commit.

**§ Naming, § One skill an assembled brief, and § The index stay here** because
every charter is read under them; a copy in each family file is three copies
that will disagree.

**The loop log below is this file's own review history and did not move.** The
three family files start without one.

# The index — every skill, and the charter that governs it

**Everything below is chartered. Nothing here is name-only any more**, and the
tables point at charters rather than standing in for them: the item-building
family got 7-14 on 2026-08-12, and the last six got 15-20 on 2026-08-13
(CFG-0091).

**This section was `Names for the rest` and opened by saying these were not
charters and must not be treated as agreed.** That disclaimer is retired with
the condition it described. It is recorded here rather than deleted because
`skill-method.md`'s promotion criteria assume the distinction, and because the
rule behind it still stands for anything added later: **a name says what a
skill would be *for*; a charter says what it must answer and what is explicitly
not its job, and nothing gets written until it has one.**

**The `write-`/`check-` pairing rule below is agreed** and charter 7 cites it
as settled.

The names were fixed early because renaming after the standards sweep means
paying that sweep twice. **The evidence is the rename that already happened**: when
`/doc-lint` became `check-doc-facts`, `spec-format.md` alone carried most of
the references that had to move with it, in the same commit, per
`skill-method.md`'s promotion criterion 5.

**Derived from `<pack>/workflow.md`, not from the old skill list.** Each row is a
job the workflow actually produces. Where an old skill maps onto one it is
named as the evidence base, per this file's *mine, don't start blank* method.

### The documentation family — **chartered, see 1-6 and 22**

| Name | The job | Charter | Built? |
|---|---|---|---|
| `review-contract` | Cold review of one contract document | 1 | live |
| `review-ledger` | Is the project's record of what it has done true | 2 | live |
| `verify-instructions` | Do these steps work on a clean machine | 3 | live |
| `check-doc-facts` | The deterministic layer under every review | 4 | live |
| `review-agent-rules` | Are the rules an agent works under followable | 5 | live |
| `review-contract-set` | Do a project's documents agree with each other | 6 | **live 2026-08-14** |
| `review-readme` | Can a stranger follow the entry documents | 22 | **live 2026-09-28** |
| `write-doc` | The checks that ride along while any document is edited | none — agreed with the user (CFG-0633) | **live 2026-09-27** |

**All have shipped.** `review-readme`'s promotion record is
`review-readme-first-run-2026-09-28.md`. `write-doc` has no charter: the
user agreed it on 2026-09-27, and its promotion record is
`write-doc-promotion-2026-09-27.md`. Five went together on 2026-08-12 and
charter 6 followed on 2026-08-14; both its siblings already name it as the
owner of the cross-document half (§ 6).

**This section read *"The family is complete"* until 2026-08-15**, and charter
22 is why it no longer does. The completeness claim was about the *jobs then
known*, and one had been missing the whole time — the followability of an entry
document, which `review-contract` puts outside its own gate by choice and hands
to a skill that did not exist. **A family is complete until somebody names the
job it does not cover.**

### Building an item — `workflow.md` § 6 — **chartered, see 7-14**, plus 24

| Name | The job | Charter | Built? |
|---|---|---|---|
| `write-spec` | The contract, when § 1 of `spec-format.md` says one is needed | 7 | **live 2026-08-14** |
| `write-test` | The failing test that condition 1 requires | 8 | **live 2026-08-14** |
| `write-code` | Conditions 2 **and 3** — the shortest correct implementation, mechanically clean and readable as it lands | 9 | **live 2026-08-14** |
| `check-code` | Static analysis. Condition 3's tool, invoked *during* writing and re-runnable after | 10 | **live 2026-08-15** |
| `review-code` | Condition 4, by judgement — bugs, contract violations, security | 11 | **live 2026-08-18** |
| `review-tests` | Whether the tests are valid and fast, not whether they exist | 12 | **live 2026-08-18** |
| `verify-delivery` | **Runs the feature** and checks it against what was promised | 13 | **live 2026-08-31** |
| `close-findings` | Condition 5 — give every finding a disposition | 14 | **live 2026-08-31** |
| `review-readability` | Can a stranger follow and safely change the code — `coding.md`'s reader-only rules, read cold. No § 6 condition; its charter sits in `charters-lifecycle.md` | 24 | **live 2026-10-20** |

**Every `write-` skill ends by running its `check-` counterpart** —
`write-code` → `check-code`, `write-spec` → `check-doc-facts`. **`write-test`
has none, and that is the rule's one exemption rather than an omission**: its
deliverable is a run, not an artefact, and the run *is* the check — a test that
does not go red before the fix has failed the only mechanical test there is
(charter 8). Nothing else is exempt.

**Any live skill that names an unwritten charter ANYWHERE A READER IS ROUTED BY
IT — its `description`, its exclusion list, or its body — names the live
interim owner too, and that charter inherits it.** `write-code` and `write-test`
both recorded `/audit` holding `check-code`'s job until charter 10, and both
were swept to name `check-code` when it went live on 2026-08-15. Without this
each builder invents an interim, and the unwritten charter inherits work nobody
owns. **The sweep is the other half of the rule** — an interim owner named and
never retired is the same defect pointing the other way.

**It is not only the `write-`/`check-` pairs, and the sweep is outstanding
right now.** Measured 2026-08-19: `review-code` names `verify-delivery` in its
`description` and again in its *not its job* list, and `review-tests` names it
once — **none of the three names the interim owner**, so a reader is routed to
a skill nobody can invoke. `write-test` names it and names `/feature-review`
beside it, which is the rule working. For `close-findings` the rule holds
everywhere: `review-code`, `review-tests`, `check-code` and `write-code` each
name `/apply-fixes` alongside it. **No interim is standing.** `/code-quality-review` and `/test-audit` were
retired on 2026-08-18 with charters 11 and 12, and `/feature-review` and
`/apply-fixes` on 2026-08-31 with charters 13 and 14. `check-dependencies`
routes code and test drift to `review-code` and `review-tests` by name. Re-run
`grep -rn 'verify-delivery\|close-findings' skills/*/SKILL.md` rather than
trusting this list. **This paragraph named `cut-release` at `close-findings`
until 2026-08-19 and that skill names neither** — the claim was written from
which skill sounded likely, not from a grep.

**`check-code` came off this list on 2026-08-15.** `locate-defect` and
`cut-release` pointed at it through `/audit`, and both were swept in the
promoting commit — which is the rule above working, and the first time it was
exercised on a charter going live rather than on one being written.

That is
`workflow.md` § 6's condition 3, and it is the whole of *get it right the
first time*: a defect caught here costs one edit, the same defect at condition
4 costs a dispatch, a verification, a fix and possibly another loop. A `write-`
skill that hands unchecked work to a `review-` skill has moved a cheap finding
into the expensive tier.

### Around the item — **chartered, see 15-17**

| Name | The job | Charter | Built? |
|---|---|---|---|
| `locate-defect` | Turn "the X doesn't work" into a subsystem and one testable hypothesis | 15 | live |
| `check-dependencies` | Are we behind, and does each pin carry a reason — the safe/breaking call is handed up | 16 | live |
| `cut-release` | Version, changelog, tag, publish — in the order that survives failure | 17 | live |

### Project lifecycle — `workflow.md` §§ 1–5 — **all live, see 18-20**, plus 21; 23 is not written

| Name | The job | Charter |
|---|---|---|
| `start-project` | Instantiate `skeleton/files/` into a new project — **live 2026-08-14**, `/start-app` deleted | 18 |
| `adopt-project` | Answer `workflow.md` § 1's one question. It does not separate states 2, 3 and 4, and the answer is often "state 1, however much code exists" — **live 2026-08-14**; on the first run it was the answer for both projects tried | 19 |
| `check-queue` | **Live 2026-08-14.** The 3 → 4 gate. Coverage is one-directional — a sign's label appearing nowhere proves the sign uncovered, a mention does not prove it covered — and `Blocked-by:` is **not** the mechanical half it looks like, since § 3.5 omits the field when there are none | 20 |
| `review-skill` | **Live 2026-08-14.** Runs `skill-method.md` § The method's questions 2-4 over one skill, per rule rather than per skill — Q1, what the skill is for, is an input and not a question, and **reports without editing** — deciding a rule does not belong is a judgement about the whole family, which the orchestrator holds and a lane does not. **Two triggers**: a change of direction, and promotion. It **enumerates the rules before judging them**, because a per-skill verdict and a per-rule pass look identical from outside. **It stops on a skill with no `> **Purpose —` blockquote** — 7 of 22 on the first run, and all seven were predecessors awaiting a charter | 21 |
| `align-project` | Compare one project against the foundation — standards, hooks, skills — and act on each gap only as the user chooses. **Live 2026-09-26**, with the mechanical half as `tools/align-report` | 23 |

## What is deliberately not named

- **Discovery and design have no skill.** Both gates are human and both are
  conversations; `skeleton/files/docs/{discovery,design}.md` already carry
  the prompts. A skill here would be ceremony around a discussion.
- **`/cold-eyes-tree`** — **retired outright 2026-08-11, and already deleted;
  only prose references remain.** The audit first landed on "a
  `--tree` mode", and checking what the new set actually covers gave a
  different answer: **the one valuable thing in it is not about scale at all**,
  so it becomes charter 6 rather than a mode. Running `review-contract` N times
  is what a loop does, not what a skill is for.

  Three mechanisms die with it, and they are the three that made it large.
  Two-tier model routing — its cost model is borrowed from a *code* review and
  the only doc-side measurement points the other way: *"three cheap lanes
  returned zero suspects and confident soundness paragraphs; the depth pass on
  the same lanes and the same brief returned 3 CRITICAL, each falsifying one of
  those paragraphs"* (2026-07-28). The skip gate, whose premise (*"same bytes
  in, same cold read out"*) is contradicted four lines later by its own
  concession that an unchanged clean lane forgoes its nondeterministic re-roll.
  And lane hashing. `review-contract` Phase 2 already refuses the first and
  third by name.

- **`/debt-sweep`'s documentation half** — its record part is `review-ledger`;
  packaging and comment drift stays with `/debt-sweep`, unowned. Charter 16
  owns that split. The old skill did two unrelated jobs because both were
  called "debt".
- **`/app-workflow`, `/close-phase`** — the phase machinery `workflow.md`
  replaced. Retired 2026-09-28 (CFG-0645).
- **`/autonomous`** — a harness technique for bounded context, not a job in the
  workflow. It survives or dies on its own merits, unchanged by this.

## The count is not the point

**The rebuild names about as many skills as it replaces.** That is not a
failure to simplify. The complaint that started this rebuild was never the
number of skills — it was that each had grown past its own job and produced findings
outside it. A skill with one purpose and an explicit *not its job* line is the
fix; merging two of them would recreate the disease.

**There is no number to watch.** `skill-method.md` § There is no size budget
settles it: no tally of findings per run exists, nothing accumulates one, and
the instrument is question 2 — does this rule serve the skill's purpose.

---

## Cold-eyes loop log

| Loop | Date | Lanes | Q1 | Q2 | Q3 | Q4 | Outcome |
|------|------|-------|----|----|----|----|---------|
| 1 | 2026-08-13 | 3, cold — packet carried `workflow.md` § 6, `skill-method.md`, the shipped text of all five built skills, and the frontmatter and section map of all eight live predecessors | 8 | 6 | 3 | 0 | **Seventeen verified, seventeen fixed, none dismissed.** First independent read of this document; charters 7-14 had never had one. **The dominant class was drift against skills that got built after their charter was written** — charters 2 and 5 stated Purposes their shipped skills no longer have, and since line 3 makes the Purpose "the contract; everything written into that skill must trace to it", a tracing pass would have deleted `review-agent-rules`' premise-truth check and `review-ledger`'s unrecorded-work half as untraceable. Charter 3 still carried "unproven until run against a real project README" for a skill whose promotion required, and recorded, that run. **Every stated measurement in the document was false** — the assembled-brief figures were off by roughly a third on the core and by 2-3× on the genre files, and "`spec-format.md` names `/doc-lint` about twenty times" is now zero, the rename having happened. Both were repaired the way § Deferred already prescribes: state the direction, drop the number. **Three findings were about ownership rather than content, which is what this document exists to settle** — `check-code`'s CI-script exclusion named a *shape* (`verify-instructions`') and not an owner, so the job was unowned by the file's own rule; promise-*prose* grading was routed to a charter that did not accept it; and promise-*enumeration* was claimed by two charters at once, resolved with "read them together", which enforces nothing and would have built two enumerators. All three now name one owner. **Two structural claims were simply wrong:** "a reading verb never edits its subject" is false of both live `review-` skills, which fix what they verify; and "each charter owns one condition or part of one" holds for five of the eight, with condition 6 owned outside the family by charter 2. Loop 2 owed — seventeen findings is not convergence. |
| 2 | 2026-08-13 | 3, cold — same packet shape as loop 1, plus a **verified-quotations block**: every fragment this document quotes from another file, grepped verbatim and handed to the lanes as HIT/MISS evidence rather than as a verdict | 8 | 0 | 0 | 0 | **Eight verified, eight fixed; five filed unfixed (below).** All eight were Q1, and **all eight were quotation drift against files that changed after this document cited them** — the class loop 1 named but only chased inside charters 2, 3 and 5. Two were found by the orchestrator while building the packet, which is where that block paid for itself: *"pins you merely walked past"* and *"where the reading cost more than the checks did"* are rendered as quotations of `/write-code` and one of them appears nowhere in it. The sharpest: § What is deliberately not named claimed `/code-quality-review`'s `BREADTH PASS` marker *"occurs zero times in any file that would read it"* — it occurs, its rule is explicitly conditional on it, and the mechanism is measured at 3 of 14 lanes, so a builder mining that skill for charter 11 would have deleted a live control. Also corrected: `enumeration-parity` and `documentation.md` §2.1 both now name `review-contract-set` as owner, so charter 6's *"each defers to the other"* argument was false — the gap is unimplemented, not unassigned. **Stopped at loop 2 by decision, not convergence.** Of the fixes, one changed what a builder would build; seven corrected claims about sibling documents that left every charter's Must-answer and *not its job* lines unchanged — which is the evidence behind the materiality question now open against `review-contract` itself. **Filed unfixed, all Q2, none blocking:** the `check-` verb row permits a recorded false-positive calibration while charter 10 rehomes the FP ledger to `close-findings` and still asks *"which of it is real?"*; charters 1 and 5 both claim project `CLAUDE.md` with neither excluding the other; the `write-`/`check-` pairing rule is stated inside § Names for the rest, which opens by saying nothing in it is agreed, yet charter 7 cites it as settled; charter 6's *"neither is `review-contract`'s"* against `brief-core.md` scoping Q2 to *"this doc against a cross-referenced one"*; and charter 12's *"five style dimensions"* against `dimensions.md`, unverified. |
| 3 | 2026-08-13 | **0 — no dispatch.** A disposition pass over loop 2's filed tail, run under the materiality gate that landed the same day (CFG-0092) | 4 | 0 | 0 | 0 | **Four fixed, one dismissed as inert — the first application of the new bar, and the reason loop 2's "filed unfixed" was the wrong call.** Re-asked of each: *would the implementer build something different?* **Four yes, and all four were ownership defects, which is what this document exists to settle.** Charter 10's *"which of it is real?"* asked `check-code` for the case-by-case merit judgement the verb table forbids a `check-` skill — split now into a **recorded calibration** (mechanical, stays here) and the **false-positive ledger** (finding-management, `close-findings`'), with per-finding judgement named as `review-code`'s. Charters 1 and 5 both claimed a project `CLAUDE.md`; the live skills already split it — as a *config set* it is charter 5's, as a **coding contract** charter 1's — and charter 5 now says so. The `write-`/`check-` pairing rule sat inside § Names for the rest under a blanket *"must not be treated as agreed"* while charter 7 cited it as settled; the disclaimer is now scoped to the two name-only subsections. Charter 6's *"neither is `review-contract`'s"* was false against `brief-core.md`, which scopes Q2 to *"this doc against a cross-referenced one"* — the real seam is **the pairs no packet ever holds together**, which is sharper than the claim it replaced. **One no:** charter 12's *"five style dimensions"* is four (`dimensions.md` retires 2, 3, 10 and 13, one of them a style reintroduction) — true, and inert, because the instruction it decorates is *"do not seed from `dimensions_active[]`, read `dimensions.md`"*, and a builder following that gets the right set whatever the count says. Recorded, not fixed. **This row is not a cold loop and does not count toward convergence** — no lane was dispatched, and the findings were loop 2's. |
| 4 | 2026-08-13 | 3, cold — **first loop under the materiality gate** (CFG-0092). Packet carried `workflow.md` §§ 1 and 5, `skeleton/README.md`, and a multiline-aware verified-quotations block (`rg -U`, after a single-line grep produced a false negative earlier the same day) | 2 | 4 | 1 | 0 | **Seven verified, seven fixed, none dismissed by the orchestrator — and every one of the seven sat in text written that day.** 4a-min's measured pattern reproduced exactly: the whole blast radius was new assertive text, none of it in what the edits deleted or left alone. **Three were unanimous.** The sharpest is the one I should have been least capable of writing: charter 15 named `/triage`'s 4,507 bytes as *"the size target"*, which contradicts `skill-method.md` § There is no size budget **and** charter 5's own exclusion — written within an hour of reading the section whose last line is *"Watch for a fourth."* Charter 19 carried a second costume (*"a `SKILL.md` that runs long"*), now restated as scope. The byte figure was also false: `/feature-test` is smaller. **Q1 pair, both self-inflicted by the same edit:** § Naming still said *"Three verbs read; two write"* over a table I had just widened to nine rows — the exact failure the paragraph twenty lines below it describes — and § The index claimed to cover *every* skill while its tables ran 7-20, hiding the fact that charter 6 is the family's only unbuilt skill. **Two charters promised what their own verb forbids:** `check-dependencies` asked which gaps are *safe*, and `check-queue` asked whether every item names what blocks it, each contradicted by its own exclusion list a few lines later; both now report the fact and hand the judgement up, `spec_lint`-style. `adopt-project`'s Purpose claimed a five-way placement its one question cannot make. **The gate itself worked and can be seen working:** every lane framed findings as *a builder would build X*, and one lane declined to report a real count error in the open-questions section — *"Count only; I did not report it because it changes nothing built."* That is the bar firing inside the lane rather than at the orchestrator, which is where it is cheapest. |
| 5 | 2026-08-14 | 3, cold — packet carried a verified-quotations block, every charter's Purpose diffed against its shipped skill's, and the liveness of all 21 skills read from `skills/` that morning | 2 | 8 | 2 | 0 | **Twelve verified, twelve fixed; four dismissed as inert.** First read since charters 7, 8 and 9 were promoted, and **the dominant class is the index falling out of step with the charters it points at** — five of the twelve are index rows contradicting their own charter bodies a thousand lines above. The item-building table recorded no liveness at all while three of its eight had shipped that day, so a builder picking the next skill would have re-authored a live one; it now carries a `Built?` column like its two siblings. Four rows summarised their charter into its opposite: `adopt-project` "into one of the five states" against a charter whose whole text is *"this skill deliberately does not do one"*; `check-dependencies` "what does bumping break" against *"handed up rather than decided here"*; `locate-defect` "and a fix plan" against *"That is `write-code`'s"*; `start-project` "instantiate `<pack>/skeleton/`" against *"the source is `<pack>/skeleton/files/`, and nothing else"* — the whole-directory reading also copies the meta-README the skeleton refuses to ship, and the path did not resolve. **The sharpest finding was found by two lanes independently:** charter 21 said it runs *"charter 1's four questions"*, which are `review-contract`'s — a builder would have asked a `SKILL.md` whether its claims about code are false, which is the cross-family borrowing line 8 forbids by name. **Two Q3 gaps, both about a rule with no route through it:** the pairing rule said every `write-` skill ends by running its `check-` counterpart with `check-code` unwritten, so `write-code` and `write-test` each invented the same interim (`/audit` until charter 10) and the document recorded neither; and charter 10 never said what scope it takes when `write-code` hands off. **One structural contradiction was live rather than hypothetical:** language files are never the skill's own, yet the reference is the right home when no standard covers the language — and shell, this repo's own language, has no file in `standards/languages/`. **Dismissed and recorded, all true and all inert:** charter 9's quotation of a `/write-code` sentence whose count was removed the day before (two lanes dismissed it independently before the orchestrator did); *"two of the three live `review-` skills"*, now four of which two edit; and charter 16's two mining sources, consumed when `check-dependencies` shipped. One lane's open question — `roadmap-format.md` § 3.5 omitting `Blocked-by:` — was resolved clean by another lane and is not in the tally. Loop 2 owed. |
| 6 | 2026-08-14 | 3, cold — same packet shape as loop 5, rebuilt from disk, plus a **deliberately-left block**: the three true-but-inert statements loop 5 dismissed, handed to the lanes as decisions rather than as oversights | 2 | 5 | 1 | 0 | **Eight verified, eight fixed, none dismissed — and two of the eight were loop 5's own collateral**, which is 4a-min's measured pattern reproducing again: both landed in text that fix pass *added*. The index row for `review-skill` was rewritten to say it runs *"§ The method's four questions"* when charter 21 four lines of its own down says Q1 is an input and not a question; and charter 6's discharge cited *"promotion criterion 3"* for a design decision, where criterion 3 is a recorded run — the dated run file exists, so the citation was reaching for the wrong thing rather than claiming a false one. **The other six are genuine, and three are the same shape as loop 5's:** a charter carrying an open decision that was settled when its skill shipped. Charter 17 item 4 asked whether `cut-release` should claim the roadmap side; `changelog-format.md` § 4.3 had recorded the answer — it *checks* and never edits — so a builder amending the skill would have written the ✅ flip into it, a bullet edit charter 14 owns. All four of that charter's stranded items turned out settled, so the preamble saying each *"needs a decision before writing"* went with it. **The sharpest is a claim about a live verb, and only opening the schema settles it:** charter 12 carries two `test_audit_partition` traps *"both of which return success while doing nothing"* — the verb has no `quick` field at all and is `additionalProperties: false`, so passing it is a refusal; and `dimensions: auto` already omits the five style dimensions rather than seeding them. The predecessor's text is dated 2026-08-03 and the verb moved under it. This also retires loop 3's dismissal of the *"five style dimensions"* count, which was inert only while the sentence around it was true. **The remaining two are ownership, which is what this document is for:** charter 16 routed *"the documentation half"* wholesale to `review-ledger`, whose entire subject list is three record files — packaging metadata and stale code comments are in neither, and are now recorded as unowned rather than silently rehomed; and charter 14 was routed roadmap writes by three siblings while never claiming the job, so a falsified ✅ had nowhere to go. Loop 3 is the cap. |
| 7 | 2026-08-14 | 3, cold — same packet, rebuilt from disk; lane C briefed to load an `mcp__ants__*` schema rather than reason from the verb's name | 1 | 4 | 2 | 0 | **Seven verified, seven fixed, none dismissed. Cap reached; the run files its tail and exits.** **The sharpest is charter 8, and it is the one defect a cold reader was always going to find before I did.** The charter says the predecessor's judgement — checking that its subagent's *report* contains a red run — *"is the right instinct"*. The shipped skill calls that exact act the thing it must not do, in the paragraph it labels *"the one design decision in this file"*, and the `test-writer` agent's own description is written around the parent performing the run. So the charter endorsed what the skill forbids, and a builder working from it cold would have rebuilt the predecessor. **Two ownership defects, both found by opening the sibling rather than the charter.** Charter 9 hands the standing version-pin sweep to `check-code` — but `/audit` does not check pin staleness at all, and `check-dependencies` has owned and implemented it since 2026-08-13, so one job had two chartered owners and the live `write-code` named the wrong interim; corrected here and, as a sentence, in that skill too. And charter 2 mines *"`/debt-sweep` step 3's stuck-item detection"*, which does not exist: step 3 spawns the sub-agent, and its category 3 is 📋-versus-commit *drift*, which charter 2 already asks separately — so both status halves have to be built, not one. **Two were loop 6's own collateral**, the pattern now reproducing in every loop of this run: the interim-owner rule I had just added was scoped to `write-`/`check-` pairs, while three *live* skills point at unwritten charters with no interim named; and *"this skill's `roadmap_log` call and nobody else's"* was true only of the flip, `review-contract` annotating the roadmap under the same verb. **One is drift against a fix made yesterday in the sibling this file defers to:** `skill-method.md` § There is no size budget was corrected on 2026-08-14 to say no findings-per-run tally exists and nothing accumulates one — and this document still carried *"the number to watch is findings per run"* in two places, which would have had a builder add the tally. **Charter 21's *"four things the first run already taught"* named a run that does not exist** — it was the method run by hand over two skills, and promotion criterion 3 is still outstanding. **Cap read as done rather than as unsettled:** three of the seven were collateral or a sibling's drift, and the genuine three all landed on charters whose skills are not yet written, which is where implementation is the better next reviewer. |
| 8 | 2026-08-19 | 3, cold — genre pinned `standard`, packet rebuilt from disk: live inventory of 21 skills / 4 agents / 2 commands, every live skill's Purpose sentence, `review-ledger`'s four questions and its five `/feature-review` lines verbatim, and a **verified-quotations block** (32 fragments, 19 HIT / 13 MISS) handed over as evidence rather than as a verdict | 7 | 5 | 0 | n/a | **Twelve verified, twelve fixed; none dismissed. First loop of a NEW run, trigger CFG-0147.** **All three lanes independently found the same two defects, and both are the same class — this document describing a skill that had already shipped.** Charters 11 and 12 read `not written` in their `Built?` rows, in their headings and in charter 22's queue sentence, a day after `review-code` and `review-tests` went live — so a builder picking the next charter starts writing a second copy of a live skill and mines two predecessors deleted in their promoting commits. And § The index still named `/code-quality-review` and `/test-audit` as live interim owners, which is the sweep the paragraph four lines above it mandates, left undone. **The best finding came from Phase 4a step 3, not from a lane.** Fixing that interim list, I wrote *"`cut-release` at `close-findings`"* from which skill sounded likely; the grep says `cut-release` names neither, and the real outstanding sweep is `review-code` and `review-tests` naming `verify-delivery` three times between them with no interim beside it. The paragraph now carries the measurement and the command that produced it. **Three of the twelve were this session's own authoring edit**, which is 4a-min's pattern arriving before the fix pass rather than after it: the CFG-0147 correction reached charter 13's body and not its `Mine` line, so the two contradicted each other four lines apart; it left charter 2's `Mine` claiming the same half; and the packet build caught its quotation of `review-ledger` beginning with a lower-case *this* where the source has *This*. **Two enumerators was the right answer all along and the missing thing was the reason** — the two skills build different lists for different purposes, and neither can hand the other one at run time. **One fix imported a false citation and step 3 caught that too**: `documentation.md` § 2.8 is *Length is a symptom, not a verdict* and says nothing about prose criticism, while charter 22, `review-contract` and `review-skill` all cite it for exactly that. Filed as CFG-0149 rather than fixed here — three documents is `review-contract-set`'s subject. **The quietest finding was a sixth wrong version of a sentence this machine has now got wrong six times**: charter 9 said *"Not `check-code`, which never claims pins"*, and that skill holds `pinact` in step 4's extra tools, which select nothing. `CLAUDE.md` carried five wrong versions of the same claim and `write-code` § Scope had already been corrected the other way two days earlier. **Also fixed:** charter 1 scoped `CLAUDE.md` to *project*, leaving the global file in neither charter 1 nor charter 5, which is the gap CFG-0115 closed in the shipped skill; charter 21 stated one trigger where its own index row and the live skill state two, so a promotion would skip `review-skill` entirely; charter 5's subject list omitted the shared `agents/` prompts, which `CLAUDE.md` assigns to that skill by name; and § Naming's *"two of the three live `review-` skills"* repair — seven are live and two repair, so the stale denominator read as *repairing is what this verb does*. That one is now named rather than counted. **One lane open question settled as a non-finding:** `/run` is a live skill, so charter 3's mine resolves. |
| 9 | 2026-08-19 | 3, cold — identical brief, packet rebuilt from disk: quotations block re-run (36 fragments, 20 HIT / 16 MISS) with the four self-quotations of loop 8's deleted text labelled as correct-by-design, an `Edit`-grant inventory of the seven live `review-` skills, and every live site naming `verify-delivery` or `close-findings` | 1 | 4 | 4 | n/a | **Nine verified, nine fixed; one dismissed as inert. Loop 2 of this run; the cap is 3 for a standard, so one loop is still owed.** **One of the nine landed on text this run wrote**, checked against loop 8's fix list rather than recall — a low share, so the run is not oscillating. **That one is the run's sharpest lesson about half-fixes.** Loop 8 rewrote charter 21's trigger paragraph to open *"Two triggers, and only two"* and never wrote the second — two lanes found it independently, and a builder would have shipped a one-trigger gate leaving `skill-method.md` § Promotion criterion 2 with nothing that runs it. **Not one lane duplicated another this loop**, which is the opposite of loop 8's pattern and is what a partitioned-by-nobody cold read looks like when the easy defects are gone. **The most consequential is drift against a skill this same session edited**: charter 17 said `cut-release` keeps *"one prompt covering push, tag and publish together"*, while `CLAUDE.md` § 6 exempts a release push from asking **on every repository** and the shipped skill had been corrected the other way days earlier under CFG-0144 — so a builder would have reintroduced the private-repo prompt and produced the half-cut release the exemption exists to prevent. **Three Q3s were rules stated with a branch missing.** Charter 1 named six subjects against four overlays and mapped neither the design doc nor the `CLAUDE.md`, where the `standard` overlay does not ask Q4 and the `spec` overlay does; it also never stated the tightly-coupled pair, which ships in the skill and which charter 6 defines its own scope by excluding — so that rule traced to no charter at all. § The item-building family said *"where one names a job, the skill that owns it is named too"* absolutely, while charters 10 and 16 both deliberately record an unowned drop, so a builder names whichever skill sounds like the owner to satisfy the line. And § The code skills assemble the same way offered two homes for shared material and no third, returning *each skill's own `references/`* — the exact fork the next paragraph forbids, with `skills/_shared/`'s three files as the live answer. **The one Q1 was a list that named five tools and stopped:** charter 9's shed list omitted `yamllint`, which `check-code` selects on `*.yml` / `*.yaml` outside `.github/workflows/` as well as inside — the coverage hole CFG-0132 closed on 2026-08-18, reappearing in the charter that sheds it. **Also fixed:** § Where the boundary actually falls asserted charter 4 refuses *"even the recorded calibration the verb table allows"*, a restriction charter 4 does not carry and which the verb table calls mechanical, so one builder ships a false-positive list and another refuses one; and charter 22 routed prose-vs-code drift to `/debt-sweep` *"until charter 16's sibling picks it up"* when no such charter is planned and two other passages record that half as permanently unowned. **Three lane open questions settled by the orchestrator, none a finding.** Charter 12's three claims about `test_audit_partition` are all true against the live descriptor — `quick` is not a field, the schema is `additionalProperties: false`, and `dimensions: auto` omits the five style dimensions — which no lane could check, having no MCP verb and no `Bash`. Charter 18's `id_prefix` fallback is real, though the live schema sniffs existing ids first and derives from the directory only when there are none, which is exactly `start-project`'s case. And `/run` is a live skill, so charter 3's mine resolves. **One dismissed as inert:** charter 14's *"three sibling charters route roadmap writes here"* is four if charter 17 counts, and `close-findings` is built identically either way. |
| 10 | 2026-08-19 | 3, cold — identical brief, packet rebuilt from disk and extended with `check-code`'s step-2 signal table in full, `review-contract`'s subject rule and overlay list, `skills/_shared/`, and the six lane questions loops 8 and 9 had settled with tools no lane holds | 1 | 6 | 3 | n/a | **Ten verified, ten fixed; none dismissed. Cap reached (3 for a standard); the run files its tail and exits.** **A VIOLENT cap, and the run is oscillating: SIX of the ten landed on text this run wrote** — each anchor checked against loops 8 and 9's fix lists rather than recall. Nothing in loop 10 suggests loop 11 would stop, and **size is part of the diagnosis rather than only oscillation**: the document is 1652 lines against this review's ~800-line design point, so two cold reads never reach every part of it and each loop's repairs land in text the next loop is reading for the first time. **The dominant shape is one fix solving half of a two-half defect, five times.** Loop 9 added `yamllint` to charter 9's shed list *and* called it a scope split — the shipped `write-code` gate runs `yamllint` **on the YAML file this edit wrote**, so the flat clause contradicted it; the tool now sits beside `shellcheck` as the second scope split and is off the flat list. Loop 9 added `skills/_shared/` as the third home for shared material and did not carve out a shared LANE PROMPT, which lives in `<author-machine>/agents/` — `agents/review-lane.md` opens *"Shared by four skills"* and none of `_shared/`'s three files is an agent prompt. That same third branch made the section's own shell sentence false four paragraphs above it, since *"the skill's own reference is the right home"* is branch one applied to material the section opens by saying four skills want. Loop 9 keyed charter 21's new promotion trigger to the `draft/` → `skills/` **move**, and `skill-method.md` records nine of fifteen promotions as written straight into `skills/` — so the majority route stayed ungated by the very trigger added to close it. And loop 9's own measurement of the interim-owner sweep counted a `description` against a rule that fires on *exclusions*; the rule is now scoped to anywhere a reader is routed. **The one Q1 was a correction note asserting a consequence that never happened** — loop 9 wrote that a builder *"shipped a one-trigger gate"*, and the shipped `review-skill` carries both triggers; what was ungated was anything built from the charter rather than from the skill. **Four were pre-existing, and the sharpest is a rule the shipped skill had to invent for itself.** Charter 2's exclusion list never said `review-ledger` may not repair a record it finds untrue, while § Naming licenses a reading verb to repair and charter 14 claims the flip exclusively — so the live skill wrote the exclusion itself and recorded why: *"a rule nobody wrote down is one a run will talk itself into."* Charter 18 excluded *"running any tool"* while its own Must-answer asks whether the hooks are installed and its body requires `git config core.hooksPath`. Charter 16's Must-answer never named CI-action `uses:` pins while charter 9 sheds them to it by name — the routing `CLAUDE.md` records getting wrong five times, arriving from the other end. And charter 1 listed eight exclusions and assigned seven, leaving *register* to be bracketed with the mechanical three, which would hand `check-doc-facts` a judgement call charter 4 forbids. **One mechanical finding filed rather than fixed:** `skill-method.md` has no `There is no size budget` heading — the rule is a bold sentence inside § The method — and seven documents cite it as a section, including that README itself. ROADMAP CFG-0150; the repair is structural and belongs to a run whose subject that file is. **The tail:** CFG-0148, CFG-0149 and CFG-0150 are filed and unfixed by design. **This document should be split before its next gate.** |
| 11 | 2026-08-28 | 3, cold — genre pinned `standard`; new run, trigger CFG-0252. Packet carried the live inventory of `skills/`, `commands/`, `agents/` and `draft/` measured that day, `ADR-0001` §§ 2 and 5, `README.md` § The method and § Promotion, `roadmap-format.md` § 3.5, three windows of the shipped `check-queue`, and `workflow.md` § 5 whole | 5 | 4 | 1 | n/a | **Ten verified, ten fixed; none dismissed.** Gate owed because charter 20's Purpose sentence was widened that morning to admit CFG-0190's second check. **All three lanes independently found four defects**, and the sharpest is that charter 20 hard-coded the `S<n>` sign scheme — in its Must-answer, its one-directional bullet, its whole-word trap, its store-change note and its index row — while `workflow.md` § 5, the section this charter says it was reasoned from, records that scheme as *"Proposed, not carried"* and that no project here uses it. A builder shipping that matcher reports every sign uncovered on every project on this machine, which is the live-run defect `check-queue`'s own Purpose section already records. **The second unanimous finding is the widening's own collateral**: the new Must-answer requires exactly what the shipped skill's § Scope refuses by name — *"Filed as CFG-0190; do not bolt it on here"* — so one builder adds the reverse pass and the next deletes it as out of scope. The charter now says the widening retires that bullet and the skill's Purpose sentence, in the commit that adds the question. **The third is a false state in the index**: `verify-delivery` read *"not written"* while `draft/skills/verify-delivery/SKILL.md` exists, and the row beside it spells the correct state. **The fourth is the widening's own Q3**: *"only on units whose kind is delivery"* names a `Kind:` value `roadmap-format.md` does not define, so two builders scope the check differently and the charter's own *"unscoped it does not ship"* fires on itself. Now named as `implement`, `feature` and `enhancement`, with the § 3.5 default stated because it puts an undeclared bullet in scope. **Two Q1s were misquotes of documents corrected elsewhere on 2026-08-25 and never swept here**: charter 17 quoted `CLAUDE.md` § 6's release exemption as *"on every repository"* where it reads *"that has a remote"* — the unguarded push that item was filed for — and charter 18 said the hook probe proves *"both hooks"* against a skeleton shipping three, leaving `pre-push` unproved. **One Q2 was created by the gated edit itself**: adding a fourth exclusion left the heading reading *"both exclusions"*, and only two of the four are about undecidability. **The orchestrator's own 4b sweep found a third instance of a defect the lanes found twice** — charter 2 headed *"NEW; nothing does this today"* while `review-ledger` has been live since 2026-08-12. Collateral corrected outside the subject, each a sentence: `CLAUDE.md`'s `check-queue` paragraph carried the same `S<n>` claim, and the shipped skill still named charter 20 as the stale half of a narrowing the charter had since taken. Three lane open questions resolved clean — the three language standards exist as claimed, `roadmap-format.md`'s `Kind:` enum is where the fix cites it, and the shipped Purpose sentence differing from the widened charter is step 3 of CFG-0252 rather than a defect. Two lanes disclosed a preloaded `CLAUDE.md` in their context; every finding of theirs was found independently by another lane or verified against disk here. |
| 12 | 2026-08-28 | 3, cold — identical brief, packet rebuilt from disk | 2 | 3 | 3 | n/a | **Eight verified, eight fixed; one dismissed.** **Roughly five of the eight landed on text loop 11 wrote**, which is the measured pattern, and every one in text a fix ADDED. **All three lanes found the same Q1**: loop 11's *"retires two passages in the shipped skill"* undercounts — the frontmatter `description`, § What it must answer's *"Two, because `workflow.md` § 5's gate has two halves"* opener and its *"Not which items"* rule are all falsified by the widening too, and `description` is a surface § The index names as routing a reader. A promoter obeying the count ships a three-question skill still advertising two. Now stated as *every passage that states the check count*, enumerated. **All three also found the trigger unpinned**: *"where the project's record makes the claim"* named no document and no form, so one builder requires a convention sentence and fires on nothing while another infers the convention and fires on everything — the *"correct in principle and unusable in practice"* outcome the same paragraph exists to prevent. Pinned to a sentence in the project's own roadmap, with the run quoting it, and the recognition named as the one judgement a `check-` verb makes here — which is what reconciles it with § Naming's *"same answer every run"*. **Two lanes found *unit* undefined**, and it is the load-bearing gap: CFG-0190's measured case was PHASE HEADINGS, `Kind:` is a bullet trailer, and loop 11's *"an undeclared `Kind:` is in scope"* decides bullets and says nothing about phases. A unit is now whatever the project's own sentence enumerates, with the filter stated as reaching bullets only. **One lane refuted loop 11's own justification**: *"every other kind legitimately names no sign"* is false — `perf`, `security`, `accessibility`, `ux` and `fix` deliver signs routinely — so the exclusion is now stated as an accepted cost with an obligation to say what it dropped, rather than as a fact about the kinds. **One pre-existing Q2 reached the `Blocked-by:` half**: the charter carried *"this half is not checkable"* flat, which `workflow.md` § 5 qualified on 2026-08-25 to *"present, it decides — absent, nothing can be"*, recording that the flat form contradicted the section it cites. **One lane found charter 20 now states three questions while § 5 states two halves and says the workflow adds only the gate**, with the charter still claiming to be reasoned from it; the charter now says the skill is ahead of § 5 and that § 5 owes the same edit. **Resolving a lane's open question found the last one**: charter 5 takes only the SHARED `agents/` prompts, charter 21 never mentioned `agents/` at all, and the three single-dispatcher prompts were therefore enumerated by no charter — though the shipped `review-skill` claims them. Charter 21 gained the subject sentence. **Dismissed as true and inert**: *"nine of fifteen promotions"* misquotes `README.md`, which now says *"most skills never sat here"* and explains it says *most* rather than a fraction that goes stale — a stale figure that changes nothing a builder builds. Collateral corrected outside the subject: the shipped skill carried the same flat *not checkable* claim. Not corrected, deliberately: `workflow.md` § 5 opens that paragraph with the flat form and qualifies it three sentences later, which its own gate settled on 2026-08-25 — the reading is defensible and re-arming a capped document's gate is not this run's call. |
| 13 | 2026-08-28 | 3, cold — identical brief, packet rebuilt from disk | 1 | 3 | 2 | n/a | **Six verified, six fixed. Cap reached (3 for a standard), and it is a VIOLENT cap: four of the six landed on text loops 11 and 12 wrote.** **All three lanes found the same Q2, and it is one repair contradicting another inside one paragraph**: loop 12's retirement list ordered the shipped skill's *"Not which items"* rule retired, and loop 12's own next paragraph said that rule still stands and explained why. A promoter obeying the list deletes it, and the `Blocked-by:` half may then name items — the per-item survey the skill has no lanes for. The rule is now named as explicitly NOT retired, since it is the one a widening reaches for first. **All three also found loop 12's other repair breaching this document's own verb contract**: pinning the trigger introduced *"the one judgement this `check-` verb makes"* against § Naming's `check-` row — *"Mechanical … Same answer every run"* — which admits one exception and is amended only by adding a row, and against charter 16, which reads that row strictly for itself. Two lanes proposed amending the row; **that was declined**, because a row admitting one charter's exception weakens every `check-` skill. The trigger is now a stated grep whose output is quoted, with `spec_lint`'s pattern for the ambiguous case — report the sentence, name the call you are not making. **The recipe was executed rather than asserted** (4a step 3): it returns a project's `ROADMAP.md:47`, the sentence CFG-0190 was filed on, and returns nothing on a roadmap making no such claim. **One lane found loop 12's phase-unit answer half-stated** — a phase is in scope and no extent was given, so one builder greps the heading line and another the whole block, opposite reports on one roadmap. Now the heading through the line before the next same-level heading. **One lane found the widened Purpose left the never-a-pass rule undecided**: question 2's clean result IS provable, because the grep visits every unit, which question 1 can never say. Stated, with both bounds. **One pre-existing Q2 reached charter 21**: it gives Q2 in the bare form `README.md` § Promotion criterion 2 names and rejects, and that README records the split having already sent two promoters different ways. **One Q1 overturns loop 12's own dismissal** — the *"nine of fifteen promotions"* figure, which `README.md` deleted on the stated ground that a fraction goes stale. Loop 12 dismissed it as inert on the materiality gate and loop 13's third lane filed it again; the deciding argument is not size but that a builder checking the cited evidence finds it absent, and the charter models a form the cited document bans. Recorded here rather than by editing loop 12's row. Three lane open questions resolved clean: § 3.5.3 is a subsection of § 3.5 so the `Kind:` default citation is shorthand rather than a mis-citation, `feature` and `enhancement` are in the recognised-values table as claimed, and the shipped skill's *"charter 20 still says which items"* remark was already corrected in loop 11. All three lanes disclosed a preloaded `CLAUDE.md`; every finding was corroborated by another lane or verified against disk here. **Routing at the cap:** the tail is empty, every finding fixed. A violent cap ends this document's review as it stands — do not open a fourth loop, and do not re-gate this text. The size signal is real and this is the document's SECOND capped run: 1747 lines of body measured today, excluding this log, against `review-contract` § Budget's ~800-line per-lane range, so two cold reads never reach parts of it. Split filed as CFG-0268; a split is a design decision this review may not make alone. |

