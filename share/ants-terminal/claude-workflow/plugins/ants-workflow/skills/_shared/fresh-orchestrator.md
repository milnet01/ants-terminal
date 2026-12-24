# Fresh orchestrator — run a review in its own small context

> **Purpose — so that a review runs exactly as before, with its many turns
> paid in a fresh context, not re-sent with the whole main chat on each one.**

Built from `docs/specs/CFG-0812-fresh-review-orchestrator.md`. Why it pays:
`review-cost.md` § The unit everyone gets wrong — the bill tracks turns ×
context, and the main chat was the cost of a review.

**Scope: these skills, all but the last dispatching `review-lane`** —
`review-code`, `review-contract`, `review-contract-set`, `review-tests`,
`review-readme`, `review-skill`, `review-readability`, `adopt-project`;
and `verify-delivery`, which dispatches no `review-lane` and often no lane
at all, but takes as many turns (a project, 2026-11-24: 81 tool calls;
CFG-0923).
The list governs: a skill joins by being added here and to the test
(§ What checks this). Each one's `SKILL.md` is a short hand-off that points
here. Its phases are in its `references/procedure.md`, which only the
orchestrator reads, and they run unchanged there.

## The guard

**A run whose prompt opens with `ORCHESTRATOR BRIEF — CFG-0812` is the
orchestrator. It runs the skill's phases itself and never hands off again.**
**So is a helper dispatched with a written brief to run the skill**: it
already runs in a fresh context, which is all the hand-off buys.
Nor does a main chat running the skill itself because nested dispatch
stopped working (§ When it fails). Every other run hands off, whatever the chat's length.

## The main chat's part

1. **Write the brief** (§ The brief) from what it already knows. It reads
   nothing new to do so.
2. **Dispatch once**, and do no review work while it runs:

   ```
   subagent_type: general-purpose
   model:         opus
   description:   "<skill> orchestrator"
   prompt:        the brief
   ```

   `opus`, because the orchestrator verifies and dismisses findings, the
   judgement the main chat used to make. *(The description line is declared
   housekeeping: it names the run in the agent list and decides nothing.)*

   **Where one invocation gates several documents, dispatch one
   orchestrator per document**, one after another. The cost is turns times
   context, and one orchestrator made the second spec pay for the first
   spec's context (a project, 2026-11-02: context 36k to 360k).

   **Where several orchestrators run at once, each brief's Privacy field
   says the run's records stay in its scratch `$R`.** A record written into
   the project is in a sibling's lanes' reach, and a prohibition does not
   stop a search (`cold-reader-contamination.md` § The fourth is the
   caller's fault): a `review-readability` lane cited a `review-code`
   lane's record (a project, 2026-12-04). Nothing checks this. Step 4
   moves them.

3. **Check the return before reading it.** Every path under Lane files
   exists. Every quote the return carries is in the file it cites:
   `skills/_shared/quotation-check.sh`, for every quote, wrapped or not.
   Its second argument is a file holding the quote, not the quote itself;
   for many quotes use `--batch <manifest>`.
   Read its exit status as `quotation-check.md` says: only a MISS fails;
   an ERROR is a check not yet run, so fix the call and re-run.
   A line marked `fixed in <hash>` is checked against the file before
   that fix: pass the script `git:<hash>^:<path>` as the subject.
   A quote citing no file is outside
   the check. A return failing either is *a fabricated return* (§ When it fails).

   **Then read each finding and dismissal** against what it knows and the
   orchestrator did not. To reopen one, `SendMessage` the orchestrator,
   which keeps its context. Cite the ruling or record that reopens it.
4. **Relay the result to the user**, with the lane map, the questions and the skill's own
   surfacing messages, in the skill's order. Push per `CLAUDE.md` rule 6.
   Records held in `$R` move to the project once every orchestrator
   running beside it has returned. Then delete the return's `scratch` directory, and nothing outside it,
   once nothing needs it. *(Declared
   housekeeping: it tidies the disk and decides no finding.)*
5. **Tell the user what the run cost**: the lane costs on the return's Run
   line, plus the orchestrator's own. For that, call `session_cost` with
   `session_id: "agent-<id>"`, the id the Agent result names; it counts
   the orchestrator alone. It gives tokens, not dollars (ANTS-6826), so
   report the two side by side and never add them. Nothing checks the lane costs; say they are the
   orchestrator's report. After a fabricated return, give the
   orchestrator's own cost only. *(Declared housekeeping, with the Run
   line's lane cost: it decides no finding. It lets the user judge whether
   the next review is worth its cost.)*

## The brief

```
ORCHESTRATOR BRIEF — CFG-0812
Read first:       <pack>/skills/_shared/fresh-orchestrator.md — your limits,
                   scratch path and RETURN shape are there; then
                   <pack>/skills/_shared/review-cost.md, and apply every
                   saving the skill allows, with no correctness traded away;
                   then <pack>/skills/<skill>/SKILL.md and its
                   references/procedure.md, which hold the run.
                   Read each with the Read tool: one `cat` of both overflows
                   to a file you must then read again
Skill:            <skill name> <arguments as the user gave them>
Project:          <absolute path>
Asked for:        <the user's request, in their words>
Roadmap item:     <id, or "none">
Rulings:          <each user ruling that bears on the subject, with its date;
                   same-day ones included; or "none". Only these count>
Do not reopen:    <each settled item, with where it is recorded; or "none">
Privacy:          <what never goes in a packet, a brief or a quote; or "none
                   beyond cold-reader-contamination.md". Always also: where
                   the run's records go, and whether that tree is public>
Prior-loop residue: <findings already logged or fixed by an earlier run, with
                   where; or "none">
Lane cap:         <most lanes this orchestrator may run at once: 19 when it
                   runs alone; when several run at once, their caps and the
                   orchestrators together stay under 20, e.g. four at once:
                   4+5+5+2 lanes + 4 orchestrators = 20 is one too many,
                   so 4+5+4+2>
```

**Every field is present.** "none" is an answer; an absent field is not.
A brief missing a field: the orchestrator returns at once, naming it, and
does no review work.

**The four context fields — Rulings, Do not reopen, Privacy and Prior-loop
residue — are for the orchestrator, never for a lane.** Rulings,
do-not-reopen items and residue are what it dismisses against; Privacy is
what it keeps out of every packet, brief and quote. A
residue item reaches a lane only where the skill's own rules put one, such
as `review-contract`'s already-logged list, and in that rule's words. Each
lane brief is built by the skill's own rules, under
`cold-reader-contamination.md`. Nothing checks this but a manual recipe
(the spec's INV-4).

## What the orchestrator may do

Everything the skill already does, with three limits:

- **It never asks the user anything.** It cannot reach them. Anything that
  needs the user becomes a question in the return. Where a step cannot go
  on without the answer, the run stops there and returns; the main chat
  sends the answer back by `SendMessage`. `adopt-project`'s migration offer
  is one: on a yes, the orchestrator runs the migration as that skill says.
- **It commits locally and never pushes.**
- **It dismisses only with a reason a reader can check**: a ruling the
  brief lists, with its date; a do-not-reopen record; a command and its
  output; or a quote. A ruling inferred from a synthesis or a record is
  none (a project, 2026-12-04). Nothing checks this but the main
  chat's read in step 3.

**Facts of running as a subagent**, from the 2026-10-16 pilot and later runs:

- **It has no session scratchpad.** Put briefs and lane returns in a new
  directory on a real disk (`CLAUDE.md` rule 17a):
  `S=<scratch>/<repo folder name>; mkdir -p "$S" && R=$(mktemp -d "$S/<skill>-<date>-XXXX")`.
  A shared path let one project's run delete another's live lanes, and its
  stale `lanes.done` end the other's wait at once (a project, 2026-10-23).
  Every scratch path the skill names (`<scratch>`, `<scratchpad>`, a
  `/tmp` run directory) goes inside `$R`. Name `$R` on the return's `Run:`
  line. Never delete it yourself: step 3 checks the lane files in it.
- **Write any report or record file with `Bash`, scratch included, or
  return it for the main chat to save.** The harness can refuse a
  subagent's `Write` with "Subagents should return findings as text", in a
  project file (a project, 2026-11-24) and in `$R` (a project, 2026-12-03).
  A brief telling you to save a record to disk means this route.
- **To wait on background lanes, block in `Bash` with an until-loop** on
  a done-marker. `Monitor` does not hold a subagent's turn. Never wait on
  `pgrep -f`: the pattern matches the loop's own command line, so the loop
  never ends (`CLAUDE.md` rule 17b; rusty-psn, 2026-10-23, 46 minutes).
  For `tools/lanes`, start launch number `<n>` with `cc-job`, which returns
  at once (`hooks/cc-job-guard.sh` refuses a background `Bash` call):
  `cc-job start "lanes-${R##*/}-<n>" -- bash -c 'quiet-machine run --light --mem-mb <512 × lanes at once> review lanes -- tools/lanes … > "$R/lanes-<n>.txt"; touch "$R/lanes-<n>.done"'`.
  `--light` waits for memory, not behind builds (`CLAUDE.md` rule 17c), and
  keeps 4 GB free for the desktop. A lane that drives a browser needs about
  2048 MB, not 512 (measured 2026-12-07: 1.3–2.5 GB each).
  **Size each launch to the memory free now, not to the Lane cap**: lanes
  at once = the smallest of the cap, 8, and (MemAvailable MB − 4096) ÷ the
  per-lane MB, at least 1. The 8 is `tools/lanes`' own ceiling: other
  sessions share the machine, and free memory at launch does not foresee
  them. Read MemAvailable from `/proc/meminfo`, as
  `quiet-machine` does. Pass that number to `--max-parallel`, and that number
  times the per-lane MB to `--mem-mb`. A batch sized to the cap can wait for
  memory that never frees (a project, 2026-12-07: 19 × 512 MB waited 9 minutes;
  10 lanes ran). Nothing checks this.
  Run `export R` first: the job sees only exported variables. A new
  `<n>` per launch keeps a loop's second launch from finding the first's
  marker. The `${R##*/}` part keeps two orchestrators running at once
  from sharing a job name (a project, 2026-11-28). **If `cc-job start`
  exits non-zero, nothing started: fix it before waiting**, or the wait
  runs on a marker that never comes. Then wait with
  `timeout 170 bash -c "until [ -e $R/lanes-<n>.done ]; do sleep 15; done"`,
  and repeat it while it exits 124, at most 60 times (about 3 hours; a
  guess, not a measurement). Still waiting then: list the unfinished lanes
  under `what did not run` and return. **170 s, because a subagent's `Bash`
  call moves to the background at about 180 s whatever its `timeout`
  parameter says**: a 600000 parameter did not hold in a project's
  orchestrator (2026-11-16), though it holds in a main session.
- **In Code Mode's REPL, where a script calls `tools.*`**, three things
  differ (Ants Terminal and a project, 2026-12-03):
  - Build the `cc-job` name as a JS string before the command. Inside a JS
    template literal, `${R##*/}` is read as JS, and `cc-job` exits 2.
    Check the command still holds `>`, not `&gt;`; one run's did not.
  - Do the wait above in a `tools.Bash` call. A `sleep` in the script
    itself counts against the script's own time budget. Whether a
    `tools.Bash` wait counts too is unmeasured.
  - `tools.Agent` returns `async_launched` at once. Each result arrives
    as a task notification, and its first line follows a JSON prefix:
    read past the prefix before parsing.
- **Before you return, stop every command of yours still running in the
  background**, and tell each helper you start to do the same. The 180 s
  move above happens to any long `Bash` call, and the command outlives the
  agent that ran it. A helper's `grep` ran on for over an hour after its
  orchestrator returned (a project, 2026-11-30).
- **Every turn re-reads its whole context, so turns are the bill.** Apply
  one loop's fixes in one `apply_edits` call, not an `Edit` per fix, and
  read slices with `read_region` or `read_regions`, not whole files
  (a project, 2026-11-02: 114 `Edit` calls in one run). **That is your own
  reading, not a lane's**: a lane reads its subject whole with `Read`
  (`agents/review-lane.md`), so a lane brief does not tell it to slice.
- **An `Agent` fan-out inside it dispatches at most the brief's Lane cap
  at once.** The harness refuses a 21st concurrent subagent (`review-code`
  § Budget), and each orchestrator is one. Two orchestrators of 19 lanes
  each overran it (a project, 2026-11-06). Whether `tools/neutral-lane` processes count
  toward that cap is unmeasured.

## The return

**The orchestrator writes the whole return below to `$R/return.md`, and its
reply is under 500 words**: the path, the `Run:` line, the questions, and the
gravest findings in a line each. Wherever this file says the return, it means
that file; the main chat reads it from there. Nothing checks the reply's length.

```
RETURN — <skill> on <subject>
Run:        lanes <n>, loops <n>, commits <hashes or "none">, scratch <$R>,
            records written <paths>, what did not run <list or "none">,
            lane cost <per lane: neutral-lane's stderr line, or for an
            Agent lane session_cost on "agent-<id>"; both for a lane
            that fell back>, savings <each review-cost.md measure
            applied; each one not applied, with why>
Lanes:      <one per line: lane — what it covered; or "one lane", or "no map"
            where the skill shows none>
Findings:   <one per line: location — quote — why it holds — fixed in <hash> | open>
Dismissed:  <one per line: location — the finding — the reason, per the limits above>
Questions:  <one per line: recommendation first, then the question>
Resolved:   <one per line: an open question the run settled — what settled it; or "none">
Lane files: <paths of every lane's return on disk>
```

**What did not run** lists every step, gate, lane or check the skill's
procedure requires that this run did not perform. That includes each user
gate the orchestrator could not hold. **An omission from that list cannot be
detected from the return.**

**Every lane finding lands in exactly one of Findings, Dismissed or
Questions.** A lane's open question the run settled is not a finding; it
goes under Resolved. A finding two lanes share may share one line. A finding left
for the user goes under Questions. Questions holds only what still needs
the user. One not fixed is `open`, naming where it was filed if it was.

**Lanes carries the map that `review-code`, `review-tests`,
`review-readability` and `review-contract-set` show the user.** The
orchestrator cannot show it before dispatch; the main chat relays it
(§ The main chat's part, step 4). Nothing waits for the user: a bad split
costs a re-run (user rulings 2026-10-20, CFG-0835, and 2026-10-21 for
`review-contract-set`).

**The return also carries, verbatim, every message the skill's own
surfacing phase addresses to the user**: `review-code`'s and
`review-tests`' and `review-readability`'s Message 1 and synthesis, built
as their Phase 4 says; `review-contract`'s Phase 6 messages;
`verify-delivery`'s step 5 report.

**A Message 1 too large for a return goes on disk**, beside the lane files
where they survive the run (`review-code` § Phase 4), and the return names its
path. The synthesis stays in the return unless it too is too large; then it
goes on disk beside Message 1, and the return names its path (a project,
2026-12-07: a 44 KB synthesis). The main chat names a Message 1 path in
place of the message, reads a synthesis on disk, and relays the rest.
How large is too large is judgement: no limit is measured, and one 28-lane run's message was about 250 KB (a project,
2026-10-31).

**When Message 1 went to disk, Findings lists HIGH and above only**, and
names the file holding every row. Two runs of 530 and 845 findings did this
unprompted (a project, 2026-11-06).

**`review-code`, `review-tests` and `review-readability` report and stop,
so Dismissed stays empty for them** — the *report-only skills* below. In
`review-code`, a calibration "re-ranks. It never removes" (its Message 2).
`review-readability` marks a refuted premise and does not delete the
finding (its Phase 3). Where a brief's ruling, do-not-reopen item or
residue item settles one of their findings, the orchestrator marks its line
settled and cites what settled it. **A brief asking to record false findings
as dismissed is met the same way**: the line's status reads
`dismissed — <reason>`, the reason per the limits above. It stays in
Findings, so Message 1 stays whole.

**For the report-only skills, a Findings line is short:**
`location — severity — <status> — see Message 1`. Message 1 carries each
finding whole, or names the lane file holding it where the skill relays by
severity, so the user does not read each finding twice. The status is
`open` or settled; `review-readability` adds its premise mark. A one-lane
`review-readability` run sends one message, and its lines point at that.

**`verify-delivery` fixes nothing, so it is report-only too.** Its
Findings line is `promise — verdict — see the report`, one per promise;
Lanes reads "no map"; Lane files reads "none" where no lane ran. Each of
its asks to the user (§ Safety, step 1's scope offer, step 4c's lane
gate) becomes a question; the run goes on where the skill says it does.

## When it fails

- **Nested dispatch stops working.** The orchestrator says so in its
  return. The main chat runs the skill itself, as before, and tells the
  user why. *(Telling the user is declared housekeeping: the review runs
  the same without it.)* It means a dispatch still refused after one
  retry. It does not fire on a single refusal, nor on the cap on
  concurrent subagents (§ What the orchestrator may do). It holds for
  this review only; the next review hands off as usual.
- **The orchestrator fails mid-run.** Its commits stay. The main chat
  reports what landed and offers a rerun; it does not finish the run itself.
- **A thin brief.** The orchestrator reports a finding the user already
  settled. The main chat sends it back, citing the ruling; the orchestrator
  dismisses it and reverts any fix it made. For a report-only
  skill (§ The return), which dismisses nothing, the main chat instead
  marks the finding settled when it relays it, citing the ruling.
- **A malformed return.** The main chat asks the orchestrator, by
  `SendMessage`, for the missing section rather than rebuilding it from the
  lane files.
- **A fabricated return** — one failing § The main chat's part, step 3.
  The main chat relays none of it. It does not ask the orchestrator to
  repair it: that agent's later accounts are no more checkable. Its
  commits stay, and the main chat names them to the user. It dispatches a
  fresh orchestrator once. A second failure is the first bullet's case.

## What checks this

`tests/features/fresh-orchestrator/test_pointers.sh` checks that each skill
§ Scope names points here and carries the guard. It does not find a skill
that dispatches `review-lane` but is missing from the list. Nothing checks the rest:
the spec's INV-2 to INV-6 are manual recipes. Its loop log records what
each run observed of them.
