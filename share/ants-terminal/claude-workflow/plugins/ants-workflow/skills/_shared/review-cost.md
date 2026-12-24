# What a review costs, and what actually reduces it

> **Purpose — so that a review buys its findings at the cheapest price that
> still finds them.**

Every figure here names its evidence; a figure with a *Refute by* line also
says how to attack it, and one without has no refutation route on record. **§ 2.10 requires
the first, not the second** — it asks what the evidence was and what it did not
cover. The refutation line is this file's own stricter habit, because a cost
figure nobody can attack becomes folklore.
**Nothing here licenses skipping a gate a rule mandates** — these change how a
review is bought, never whether it happens. Measured 2026-09-26 across six
sessions on six repositories unless stated otherwise.

## The unit everyone gets wrong

**`subagent_tokens` is the FINAL TURN's context, not a sum over the run.** Real
billed input runs 5–7× it, almost all cache reads. Measured again 2026-11-11:
a six-turn haiku agent reported 31,118; its last turn's usage summed to
31,066, and a sum over its turns would be about 180k. Refute by summing a
lane's per-turn `usage` in its transcript against its reported figure.

- **The lever is FEWER TURNS, not fewer bytes per turn.** Every turn re-sends the
  whole context.
- **Never compare it to a per-turn budget.** A session did that and filed a false
  defect against a sound one. Two sessions quoting "per-lane cost" are usually
  measuring different quantities; ask which.

**Quote a whole run to the user in dollars**, the unit they are billed in
and the one `neutral-lane` reports. Measured 2026-11-06 on a project
(~220k lines), each run from a fresh orchestrator, lanes via `neutral-lane`:

| Skill | Lanes | Bill | Orchestrator's final context |
|---|---|---|---|
| `review-code` | 39 | $90.63 | 257k tokens |
| `review-readability` | 48 | $95.42 | 310k tokens |
| `review-contract-set` (a project, 28 documents) | 6 | about $7 | not recorded |
| `review-code --performance --small` (a project, about 24k LoC, 2026-11-10) | 4 | $5.96, lanes only | 158k tokens |

Refute with another run's `neutral-lane` totals at a similar lane count.

**Give each lane only its own slice of the shared block: 15–34% cheaper,
with no loss seen.** A sliced block is the brief plus only the module-map
bullets and FP-ledger rows naming the lane's files. Measured by
a project on 2026-11-09 (tree `f575db35`, CFG-0892): two lanes that
call across modules, each run once with each block, same brief, files and
model. Whole block 102,748 bytes; sliced 24,601 and 23,090.

| Lane | Sliced | Whole | Findings H/M/L, sliced vs whole |
|---|---|---|---|
| 14 roadmap-store | $3.19 | $3.78 | 1/4/6 vs 1/3/10 |
| 09 mcp-roadmap-query-log | $3.46 | $4.63 | 0/5/9 vs 1/4/11 |

Each arm caught the other's top finding, and each found a similar number
the other missed. **That difference is noise, not a result**: a repeat of
the same sliced lane found three Mediums its first run did not. So the
saving is measured and the yield is not: a yield claim either way needs
three or more runs per arm. Record:
`<scratch>/<project>/reviews/ants-terminal/cfg0892-2026-11-09-recovered/index.md`.
Refute with a repeated pair in which the whole block finds a cross-module
defect the sliced one misses every time.

## 1. The biggest levers, measured

**Run the orchestration in a fresh context, not the main chat**
(`fresh-orchestrator.md`, CFG-0812). Measured 2026-10-16 over ten reviews:
the main chat started at 70–280k and took 9–93 turns, while the lanes were
1–10% of the bill. Refute by comparing one review's main-chat calls and
context with and without the hand-off.

**Tell every lane to plan its reads and keep its turns few.** One line to that
effect took a 3,500-line review from the **15–60 tool calls comparable lanes used
down to 7**, and it still found five real defects a cheaper pass had cleared.
*(`agents/review-lane.md` once carried this as 15–40; the run's own notes are
not on disk, so the upper bound is unconfirmed.)* It
is in `agents/review-lane.md`, so every review skill already gets it. **This is
the best value found anywhere on this list.** Refute by dispatching two lanes on
one subject, with and without, and comparing call counts.

**A `review-readability` lane takes far more.** Measured 2026-10-23 on
a project' run (recorded on CFG-0858): lanes took 22–61 turns, median about
35, and the 5.5k-line lane took 61. These are turns; the 7 above counts
tool calls, and one turn can carry several. Whether that 7-call lane read
every file in full is not recorded. Refute with another run's per-lane
turn counts.

**Dispatch each lane from outside the project, with
`<author-machine>/tools/neutral-lane <brief-file>`.** Settled by the user 2026-09-28
(CFG-0652). An `Agent` subagent inherits this session's directory, so it
loads the project's `CLAUDE.md` files, its memory index and a git snapshot.
The tool runs the lane as its own `claude -p` session from a neutral
directory, where only `<author-machine>/CLAUDE.md` loads; it reads the project by
absolute path with `review-lane`'s grant. Measured on a project: about 7k
tokens less on every turn of every lane, more where a project's `CLAUDE.md`
is larger. It also removes a contamination channel (§ 6). **It also hides
the project's limits, so the brief quotes any project rule that puts named
files or trees off-limits**, such as code owned upstream (RetroArch,
2026-10-23: lanes asked for edits to upstream files). A limit on editing
changes where a remedy points; the tree stays in the review. This adds
only those rules; it does not bar other project rules a brief already
carries. Nothing checks this. Put the whole
brief in one file per lane, in the session scratchpad, never the project
tree (the tool writes its JSON beside the brief); run lanes in parallel as
the tool's header shows; its stdout is the lane's return. **Fall back to
the `Agent` tool where it exits non-zero, or where its stderr line shows
`denials=` above 0** — a denied lane still exits 0, on fewer reads — and
say so in the report. **Scope: a lane
dispatch.** Not a `claude -p` of anything else, and not a subject that is
`<author-machine>/CLAUDE.md` itself, which loads everywhere. *(Whether a headless
lane judges as well as an in-session one: compared once, on a project
2026-10-19 (CFG-0652). On one brief, both lanes found the same central
finding, and every other finding either raised held on checking. One run
does not settle it. Each lane is a
separately billed session, so its first run after an hour idle pays to
write the cache.)*

**Ask a live project before dispatching anything, on a subject live projects
conform to** — a standard, a skill, a template; not source code, and not a
document no project applies. Two peer sessions walking
their own records through two new rules returned **14 verified findings for two
messages**, on text three cold loops had passed. Two cold lanes on the same
sections then returned 12, for 109,650 and 89,404 final-turn tokens. **The framing
is what does it**: not *"review this rule"* but *"take three to five real files in
YOUR repo, try to make each conform, and tell me where it breaks"*. A rule
survives prose review and dies on contact with a real file.

**Do not read the same bytes in every lane.** One run's shared context was 89 KB
read by 36 lanes — roughly **25k tokens × 36, about 900k spent on identical
bytes**. Shared context carries only what EVERY lane needs; anything one lane
needs goes in that lane's brief. *(The 89 KB is NOT attributed to a named run: the
36-lane sweep's own notes record one shared-context file and no size, so the
session that ran it declined to confirm the figure as theirs, 2026-09-26. Refute
or source it by measuring a shared-context file against its lane count.)*

**The always-loaded instruction files are paid on EVERY TURN of every lane, and
this is probably the largest untried lever.** Measured 2026-09-26 with `wc -c`:
the global `CLAUDE.md`, a project `CLAUDE.md`, `agents/review-lane.md` and a
project's memory index came to roughly 130 KB before any packet (43–55 KB there)
and before tool schemas, which were not measured. Lanes on that machine floored
at about 105k final-turn on 3–6 tool calls, so the always-loaded set looks like
most of the floor. A second point, reported by a project 2026-09-27: two
lanes on a narrow spec amendment, 3 tool calls each, finished at about 84k
final-turn. Which global `CLAUDE.md` revision they held is unsettled: lanes
hold the session-start one (§ 6), and that file changed by ~3 KB that
morning. Its always-loaded set measures about 100 KB with `wc -c` (both
`CLAUDE.md` files, `<author-machine>/CLAUDE.md`, `review-lane.md`, the memory index).
A third, a project 2026-09-27: two lanes on a 724-line spec with a 56 KB
shared context, 4 tool calls each, finished at 102,580 and 101,605.
The smaller set fits the lower floor, but 30 KB is roughly 8k tokens against a
~21k gap, so these files are not the whole floor. **Unmeasured as a saving** — shrinking them is the obvious
move and nobody has yet run the comparison. Refute, or confirm, by running one
lane with a trimmed `CLAUDE.md` and comparing final-turn figures. This is why
*"a shorter brief"* below saves little: the brief is a few KB, the
instruction files about a hundred, and both ride every turn.

**Make the mechanical half a script and run it.** `tools/align-report` refuted a
figure in a charter that had passed three cold loops. A script costs once and
answers forever; a lane costs every loop. **Anything a grep, a `git config` read
or a directory listing settles before dispatch should never reach a lane.**

**Run a script, an installer or a runbook once on its real target instead of
reviewing its text**, where a run there is safe or reversible. One Windows run of a launcher found two defects three cold
review loops had passed — a `^` inside a quoted string reaching Python, and a `)`
in an `echo` closing an `if` block. **Minutes of execution beat a multi-agent
pass**, and this is the same lesson as asking a live project: a contract survives
prose review and dies on contact with the thing it describes. `verify-instructions`
is the skill for the runbook case.

**Hand lanes a precomputed table rather than letting them look claims up.** One
`awk` over every `SKILL.md` frontmatter checked every *"skill X may call verbs
A, B, C"* claim in a 1,500-line library at once. **This also closes a coverage
gap: a `review-lane` lane cannot read verb schemas at all**, so every verb claim
comes back unchecked. The orchestrator can check them; the lane cannot.

**Put the FACT that settled a lane's self-dismissed question into the next
loop's packet** — never the question or the lane's reasoning, since loop 2+
runs cold. A question a lane
raises and then dismisses itself costs a lane's reasoning every loop and resolves
nothing. a project measured four lanes across two loops each raising and
dropping the same date question; adding that one date to the packet ended it.
Cheap extension of the precomputed-table lever. Refute by finding a
self-dismissed question a packet fact did not stop.

**After one full audit, review only what changed.** Scope: a partitioned
source-code audit; a contract-document gate re-reads the whole document. A 36-lane run over ~194k
lines re-reads unchanged code at full price on every repeat. **Locate the last run
with a moved local tag, or a commit id the run recorded, not from roadmap
provenance** — prefixes differ per
project, some runs write no roadmap at all, and a date is not a ref. Prefer one
run restricted to the lanes holding a changed file over N separate invocations,
which each redo the partition and the synthesis.

## 2. Two-tier: measured, and a cheap MODEL pass does not save

**Scope — a cheap first pass by a WEAKER MODEL. Not a deterministic pre-pass**,
which § 1 recommends and which is measured to pay: a packet of facts executed on
disk before any lane runs settled Q1 claims no lane could settle by reading
(a project, 2026-09-26). Read flat, this section and § 1 contradict each other
for anyone who calls that a first pass. No counter-case exists for a
cheaper-model first pass. **One PARTIAL counter-case, reported 2026-09-26:** on a
36-lane sweep the cheap pass found a real bug the depth pass missed — because the
depth lanes split a file by line range and never saw the function head. That is
not a cost saving, and it is evidence about the depth pass's SIZING rather than
about the cheap pass's value. **Its own lesson is in § 3: never cut a
source-code lane mid-function.**

Two independent runs measured the model version:

- 10 lanes over ~32k lines: the cheap pass cost **91–130k per lane, 1.08M total,
  and escalated 7 of 10**. The fixed read dominates, so a cheaper model barely
  cuts volume. Its suspects barely predicted the strong pass's findings — 1 versus
  1 HIGH plus 5 MEDIUM on one lane, and one of its suspects was a false positive.
- **Worse, its clean verdicts were wrong.** Every lane it cleared carried
  *"verified sound"* text despite a no-certification rule and a breadth-pass
  marker. A cold strong read of one cleared lane — an untrusted-file parser it had
  called *"comprehensive bounds checking"* — found **4 MEDIUM resource-exhaustion
  bugs**. A second run, over 36 lanes, had Pass A mark **10 clean and escalate
  26**, at ~80–135k per cheap lane. **Three of its ten clean lanes were sampled
  and all three held real findings** — 2 HIGH and 1 latent MEDIUM. *(Evidence: a project's `cc-jobs/scratch/audit-20260926/
  cheap-review-findings.md`.)*

**So a cheap pass's "clean" must not count as reviewed.** If two-tier is ever
used, the escalation bar is *a quoted line plus a concrete failure path*, never
*any medium-or-above suspect*. Single-tier with few turns is the better lever.

## 2a. A cheaper model: what it costs and what it finds

**Measured on one subject, same brief shape, 2026-09-26.** Two Opus lanes cost
109,650 and 89,404 final-turn tokens over 15 and 14 tool calls. A Sonnet lane on
the same sections cost **100,728 over 17 calls** — no saving at all. The haiku runs
in § 2 say the same from the other end: 91–130k per lane for the cheap pass.

**Why: the fixed read dominates.** A lane's cost is mostly reading its subject and
its cross-references, which every model pays identically. The model changes what is
FOUND, not what is spent. The 2026-12-21 run below measured otherwise, so this holds
for the 2026-09-26 subject only.

**A note claiming the 36-lane saving came almost entirely from the DEPTH MODEL is
withdrawn as unmeasured** — that run had no strong-model baseline to compare
against, so the claim had nothing behind it (withdrawn 2026-09-26 by its own
author). Its depth lanes ran ~175–340k final-turn. It neither supports nor
refutes this section.

**Yield and price, measured on an unrepaired subject, 2026-12-21 (CFG-1011).**
Two Opus and two Sonnet `review-lane` lanes ran one brief on
`tools/ci-gate-time.py` through `neutral-lane`. `finding-checker` settled every
finding without knowing which model wrote it. All four lanes found both
medium-severity defects. Opus lanes found 11 and 10 distinct confirmed defects;
Sonnet lanes found 10 and 8, and one Sonnet finding was false. Opus alone found
four low-severity defects; Sonnet alone found two. Opus cost $0.46 and $0.32 at
about 94k tokens each; Sonnet cost $0.23 and $0.11 at about 59k. So on this
subject Sonnet found what mattered at under half the price, and the fixed read
was not the whole cost.

**The second subject, 2026-12-21: a project's `services/media_cleanup.py`**, which
deletes files. Same brief shape, same blind check. All four lanes found one
medium-severity defect. The other medium one was found by one Opus lane only.
Opus lanes found 9 and 6 distinct confirmed defects; Sonnet lanes found 7 and 6,
each with one false finding. Opus cost $0.79 and $0.74 at about 495k tokens each;
Sonnet $0.28 and $0.18 at 216k and 250k.

**The third subject, 2026-12-22: a new a project spec** (MAME-CURATOR-1292),
`review-contract`, two loops, one Opus and one Sonnet lane in each. The
orchestrator knew the models, so this check was not blind. Every finding held.
Opus found 7 and Sonnet 5; 3 were the same, 4 came from Opus alone and 2 from
Sonnet alone. Opus cost $1.50 and Sonnet $0.68.

**The default, decided 2026-12-21 (CFG-1011).** `review-lane` pins Sonnet. A
run of two or more lanes dispatches one of them on Opus: `neutral-lane --model
opus`, or the `Agent` tool's `model: opus`. A one-lane run stays on Sonnet.
Nothing checks it.

**Across the three subjects:** Sonnet costs a third to a half as much and finds most
of what Opus finds. Each model found real defects the other missed on the first
and third, which supports mixing them. A defect only one lane finds is found by chance, whatever the
model, so lane count and lane variety matter as much as the model.

## 3. Sizing and structure

**Where a second lane is worth it, aim the two at DIFFERENT evidence sets.** One run read two sections
against their own document and against the records on disk: **12 findings, overlap
of one.** The saving is never paying two lanes to read the same evidence.

**On IDENTICAL lanes a third's unique yield cannot be measured, because the lanes
are interchangeable** — only *a* lane's unique yield can be. So the *"drop lane
3"* rule is unsupported where every lane holds the same brief, and aiming them at
different evidence is the real fix. a project walked sixteen loops of identical
three-lane runs (2026-09-26): a single lane's findings were the run's best in
several of them, and in one a lane returned nothing at all. Cutting the count
blind buys corroboration down; splitting the evidence does not.

**For a subject that is a rule list, `review-skill` Phase 2 owns the lane
rate**, and it is not restated here. 60 rules went to one lane with every rule
judged, for ~80k final-turn tokens. **Scope: a
subject that IS a rule list** — a skill, a `skills/_shared/` file or a shared
agent prompt. A standard has no lane rate on record: its gate,
`review-contract`, enumerates no rules. **Unmeasured:** a prose spec does not
size this way; what scales the work there is how many of its claims can be checked by
running them, and that is the packet's job rather than a lane's. **Source code has
no analogue of this number and none is offered** — a 36-lane sweep sized its lanes
by subsystem, and the session that ran it has no measurement to propose.

**Never cut a source-code lane mid-function. Whole files by default.** A depth pass
split one file by line range, so no lane saw the function head, and it missed a bug
the cheap pass caught. A file too big for one lane splits only on function or class
boundaries, as `review-code` step 1c says. That is the only sizing rule source code
has earned so far. Refute by finding a defect a whole-file lane missed that a
boundary-cut lane caught.

**Check `.ants/project.json`'s `source_roots` before a partitioned review.** One
project named only `src/`, so three more directories got no lane at all and the
unassigned count stayed misleadingly low.

**Verify the lanes' open questions before adding lanes.** A lane's *"I could not
settle X"* usually settles with one grep; on one gate 6 of 16 verified findings
came from that.

## 4. Not paying twice

**Batch a day's amendments into ONE gate.** Own-fix share — the share of a loop's
findings that land in fixes made hours earlier — ran **40–71%**, counted by
a project across sixteen loops of three of its own logs (2026-09-26). Batching still clearly
pays. Refute by recounting those rows.

**But a re-arm's cost scales with the DOCUMENT, not with the change.** On a long
always-loaded document a small amendment mostly buys old debt: a project
re-armed its `CLAUDE.md` gate with single-rule additions three times, and on one
of them 4 of 5 findings were in pre-existing text and 1 in the rule that armed
it. Pre-existing yield did not fall to zero within a run either, and every run
hit its cap with defects left. It means batching does not make a re-run cheap.

**Do not verify one finding three times.** A caller verifies, `close-findings`
verifies again, `write-code` asks for a third look. Trust a verification recorded
against the SAME commit in the same session; re-verify when HEAD has moved.

**But trust it only where it EXERCISED the case.** Reported 2026-09-26 against
this very rule: a session's own record said a fix was delivered for two shells,
and a second reader found one of them broken — the run had exercised the first
under `set -u` and only syntax-checked the second. A recorded verification that
did not run the case is a claim, and the same-commit rule would have had the next
session trust it.

**Check a deferred finding list against today's code before fixing anything.** Of
13 findings filed at a cap seven weeks earlier, 2 were already fixed and an
owner's-call item was already done. One targeted grep per finding costs almost
nothing.

**Write a capped run's unfixed tail into the roadmap item in full**, marked *do not
re-review, fold in directly*, where the project keeps a roadmap — never a
security finding in a public one — otherwise the next session re-derives it at lane
price.

**A scoped re-check of fixes should not re-run the whole test suite.** Reuse a
baseline taken at the current HEAD, or say that no run was made. Unmeasured.

**Rewrite rather than patch when findings cluster** — fourteen findings on two
rules meant *over-specified*. That is the one instance; no threshold is
measured. **Budget a loop for the rewrite**: that one then
needed twelve more fixes, six in text written an hour before.

## 5. Triage, cheaply

**Sort static-analysis findings by rule id first, and spot-check a few per LARGE
rule** — the 60–770-hit rules were tool misreads. Record one line per class in the
suppressions doc, never one ledger entry per finding.

**The other half of that — that the real defects sit in the 1–3-hit rules — is
REFUTED on a second tree.** There the small high-signal classes were read at every
site and every one was a false positive (2026-09-26, a project: analyzer Move,
CallAndMessage, return-const-ref, command-processor, random seed). So the
large-classes-are-noise half holds on both trees and the small-classes-hold-the-
defects half does not travel. Read the small classes because they are cheap, not
because they are where the bugs are.

**Read the project's language standard before dismissing a security hit.** One
dismissal was a real breach, because that project's Python standard forbids
`shell=True` outright, constant included.

**Record what the code DOES, not what the reviewer suggested**, when a
finding's disposition is written into a gated document. One finding
proposed a rule the code does not follow. Writing the proposal sets a new
direction; writing what the build settled records it.

**Time a performance, hang or complexity claim before fixing it — across three
orders of magnitude on a crafted input.** Measured 2026-09-26: a depth lane rated
a regex separator CRITICAL for catastrophic backtracking on the textbook `(a+)*`
shape, a second reader confirmed it REAL on the mechanism, and the red run passed
on the unfixed code. A 20-line harness then showed a flat ~37 ms from N=28 to
N=200,000 across three input shapes, because the engine's auto-possessification
defuses that shape. It was dismissed; the fix would have been churn and its test
could never have failed. **Shape alone proves nothing, and a second reader
agreeing about the same mechanism is not a second check** — which is the other
lesson: a verification that re-reads what the first reader read has verified
nothing independently.

**Prove a restored or "lock" test can fail, with one temporary mutation.** A
regression lock that passes on day one proves nothing. One line broken, one red
run, revert — one command, and it replaces a reviewer asking whether the test
tests anything.

## 6. Limits no instruction removes

**The harness injects recent commit SUBJECTS into a lane before its first turn.**
Both lanes of one gate disclosed it independently; two of five subjects named the
section under review. **So *"do not read the commits"* cannot be complied with**,
and a lane cannot be made cold to same-day work by instructing it. Coldness on
fresh work needs a reader outside this repository, or a subject not yet committed.
*(Claude Code 2.1.283, 2026-09-26. Refute by asking a lane whether it holds
commit subjects before its first read.)*

**A lane reviewing its own project's `CLAUDE.md` already holds it — at the
SESSION-START revision.** The harness injects it as project instructions, so from
loop 2 the lane also holds the run's own pre-fix text and can name the regions the
last loop changed. Bigger than the commit-subject leak: it carries the whole old
document, not a subject line. a project measured this across three loops of one
gate and nine lanes of another, every lane disclosing it. a project measured
the other side: a project `CLAUDE.md` created mid-session reached neither lane of
its own gate, and a `MEMORY.md` line rewritten mid-session reached lanes as
its session-start text. **The only remedy is a
live session in ANOTHER project**, which never loads the file. Refute by asking
one lane whether it held the file before its first read, and which revision.
*(Claude Code version not recorded at measurement; `claude --version` reported
2.1.283 on 2026-09-26, when this was re-stated. So a later harness can visibly
retire it — which is what "no instruction removes it" must not be allowed to
outlive.)*

**`exclude_glob` protects verb calls only — a lane's raw `Grep` still reaches the
loop log.** Measured by a project: every lane passed the exclusion to
`workspace_search` and none opened the log, yet one lane's unguarded `Grep`
matched the record. The rows came back as omitted long lines, so no row text
arrived — the lane still learned the record existed and saw the cap. Withholding
therefore depends on rows being long, which is luck. Refute by grepping for a word
that appears in a SHORT loop-log line.

**A `review-lane` lane can never read `agents/review-lane.md` cold** — it is its
own system prompt. That one subject needs a non-`review-lane` reader with the
no-edit rule carried in the brief.

## What does NOT reduce cost

- **A shorter brief.** It is a small share of what every turn re-sends (§ 1).
- **Dropping to a single lane where being wrong is expensive.** Coverage without corroboration; on the measured
  run each lane found six findings the other did not.
- **Reviewing your own document.** Not a weak gate — none. What a lane buys is the
  absence of the author's context, which the author cannot supply at any price
  (`CLAUDE.md` rule 14).

---

*Declared housekeeping, for whoever edits this file:* history is in
[`docs/history/review-cost.md`](../../docs/history/review-cost.md). It is
shared and belongs to no one skill, so `review-skill` reviews it on its own;
first run 2026-09-27, [`<author-machine>/docs/review-skill-review-cost-2026-09-27.md`](<author-machine>/docs/review-skill-review-cost-2026-09-27.md).
