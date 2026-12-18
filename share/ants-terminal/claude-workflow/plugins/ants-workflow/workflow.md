# The workflow

> **Purpose — the workflow exists so that any project, new or already
> running, can be told what state it is in and what happens next, and so
> the answer is the same for every project.**

Every rule below traces to that sentence. Anything that does not help
someone answer *where am I / what happens next* belongs to a standard or
a review, not here.

**One file, read in place, no copies.** A project does not get its own
workflow — a per-project copy makes "the answer is the same for every
project" false the first time one drifts, which is exactly how the
roadmap formats diverged in the first place. A project that seems to
need a different order of operations is telling you something about this
document, not about itself.

**This is not a quality system.** *"Nothing gets built that nobody
agreed"* is a fine sentence and it is not this one; the standards in
`<pack>/standards/` own quality, and restating them here would be the
generalising that bloated what came before.

## 1. The five states

A project is in exactly one.

| State | It means | What happens next |
|---|---|---|
| **1. Unstated** | Nobody has written what this is for or how we would know it works | Discovery (§ 3) |
| **2. Unshaped** | The what and why are agreed; the how is not | Design (§ 4) |
| **3. Unqueued** | The shape is agreed; no work has been broken out of it | Break it into items (§ 5) |
| **4. Between items** | A queue exists, nothing is in flight | Pick the next item (§ 6) |
| **5. On an item** | One item is being built | Finish it, then back to 4 |

**Diagnosing an existing project uses the same five.** Every running
project *claims* state 4 or 5. The question is whether something exists
that a stranger could read to learn what the project is for and how we
would know it works. If not, it is in state 1 — however much code
exists. That is one question, not an audit, and it is the whole of
adopting a project into this workflow. **It tests the state-1 boundary
only**: a project with discovery but no design takes the state it claims,
and the missing design surfaces at 4 → 5, where no item can be placed in
the design, and re-enters at state 2 (§ 7).

**Release is not a state.** It is something done from state 4. If it
were a state, a project could be stuck "in release", which is not a
thing that happens.

**State 5 has no sub-states.** Where you are inside an item is read off
things that cannot lie — is there a spec, do tests exist and fail, is
there code — never off a recorded step number. A recorded position has
to be updated by hand and starts lying the moment one session forgets,
while still reading as authoritative. So a project records **which item
is in flight**, and nothing else about position — the 🚧 bullet, which
is a record like any other and is confirmed against the signals above
when it matters.

**Exactly one item is in flight per session.** A second waits. Where
several sessions work one project from separate worktrees — which § 4
provides for — each holds one, and the 🚧 bullets are read together.
**The project is still in one state: the earliest any session is in.**
**A session resumes a 🚧 only when it marked that item itself or the user
names it; a session that cannot tell asks.** A 🚧 alone cannot say which
session holds it. Where `roadmap-format.md` § 3.5.4 would pick a 🚧 by
order, this rule decides.
What this forbids is ONE session carrying two, which makes § 1's
question unanswerable: two items drifting differently put that session
in two states at once.

**A 🚧 bullet parked on `Waiting-on:`, or carrying a `Blocked-by:` that names
an item not yet closed (✅ or 🚫), is the exception, and its own trailer is what
distinguishes it.** `roadmap-format.md` § 3.5 keeps such an item at
🚧 because the work is in flight, and § 3.5.4 has the agent skip it and take
the next workable one — so a session can legitimately hold two 🚧 bullets
without being in two states at once. **Only the un-parked one answers *which
item is in flight***, which is the record above; the parked one is waiting on
somebody else and is nobody's position. Where every 🚧 bullet is parked, the
project is between items.

The one thing genuinely at risk when work resumes is a decision made in
conversation and never written down. The fix is to write it where it
belongs — the spec, an ADR, the bullet — not to keep a journal. A
decision that lives only in a journal is lost anyway.

## 2. The five gates

**A gate is real if proceeding past it produces work you have to throw
away.** Anything else is ceremony, and ceremony is what the previous
workflow accumulated.

| Between | The gate | Decided by |
|---|---|---|
| 1 → 2 | The problem and the signs of success are written down and agreed, and each *never* item is confirmed on its own (§ 3) | **You** |
| 2 → 3 | The shape is written down and agreed | **You** |
| 3 → 4 | Every sign of success is claimed by at least one item, no unit names none where the roadmap says every unit names one, every item names what blocks it, and overlapping items are noted | **Half checkable** — § 5, which also says the overlap note cannot fail this gate |
| 4 → 5 | What this item is blocked by has closed; where the item belongs in the design and what it may touch is known (§ 4); whether it needs a spec has been asked (§ 6) | **Not mechanical, and not a sign-off** — no tool decides any of the three; § 5 says why for the first |
| 5 → 4 | Done (§ 6) | **Partly checkable** — § 6 |

**Both human gates are before any code exists, on the way through.**
After that the standards decide — until § 7 sends you back, which
re-arms whichever gate you return past. **No human SIGN-OFF at 4 → 5** —
the gate is real and the table above names its three conditions; what it
does not have is somebody to wait for. The session makes the judgement.

There is deliberately no "approve closing this item" gate either: it
checked nothing that had not already been checked, and it made every
item wait on a human who had no new information.

**Why they sit there, and why it matters more here than it would with
people.** Someone who reaches an unspecified case asks. An agent invents
one — confidently, and the result is indistinguishable from a correct
one until something checks. So a gap left open at these two gates does
not surface later as a question; it surfaces as work built on a guess
nobody made deliberately, and by then it is in twenty items rather than
one.

That argues for settling the decisions that are **expensive to
reverse**, not for writing more. Volume is not the variable —
`spec-format.md` § 1 still says most work needs no spec, and a
confident, thorough, *wrong* document is worse than none, because an
agent builds to it.

**No feature is signed off by hand.** Testing each one by hand slows the
cycle badly, and on work whose correctness you cannot assess directly it
is theatre. You use the apps, and what is wrong surfaces that way.

**A gate whose condition can move is a trap.** *"Both reviews return
zero findings"* was the previous definition of done. A review can always
find something, so that condition recedes forever — which is what
produced an endless chain of fix-passes. Every gate above stops being
false once you have dealt with it, and cannot quietly become false
again.

## 3. Discovery — state 1 → 2

> **Discovery exists so that later, anyone can tell whether the thing
> being built is still the thing that was wanted.**

Not a kick-off document. It is what everything is checked against for
the life of the project, which is why it works for adopting an existing
project as well as starting a new one.

Four things earn their place:

1. **The problem.** What hurt. Without it no one can judge whether a
   feature serves anything.
2. **Who it is for.** Written as "a person who…" — concrete, not a
   category. Often that is you, and saying so is useful. **Ask too what
   it should be when finished, and who else it should serve then.** A
   first version is not the whole aim, and an aim recorded too narrow
   steers every milestone built on it.
3. **Signs it is working** — not *shipped*, working. Each carries a
   label the roadmap gate points back at. **The scheme is the project's
   and this document proposes none** — `S<n>` appears below only as a
   worked example, and § 5 records it as proposed and not carried; and
   `check-queue` reads it rather than choosing it. **Measured 2026-08-25:
   no project on this machine had adopted `S<n>`, and every one measured
   labelled its signs some other way or not at all.** The skeleton's
   discovery template ships `S1`/`S2` as placeholders, so a project
   scaffolded and left unedited carries them — re-measure rather than
   reading that figure as current. Corrected 2026-08-25: stated as
   the scheme, it sent a session to insert `S1…Sn` into a discovery
   document before the gate could run. Each written so
   that you could tell, by using the thing, whether it is true yet.
4. **What it deliberately does not do.** Scope creep is the main way a
   project stops being what was wanted, and this is the only line that
   catches it. Mark each item **not yet** or **never**. A *not yet* is
   a later item; a *never* rules work out for the project's life.

**The gate passes when a stranger could read it and say whether a given
feature serves it, and the owner has confirmed each *never* item on its
own.** Read each one back separately; agreeing to the list as a whole
does not confirm it.

**The stack is not here.** Nor is how it is distributed. Both are *how*,
and they sat in discovery to feed a scaffolding tool rather than to
serve the sentence above. They belong to design — unless "other people
can install it" is itself one of your signs of success.

## 4. Design — state 2 → 3

> **Design exists so the shape is decided once — so anyone can tell
> where a new piece of work belongs and what it is allowed to touch.**

Without it every feature invents its own structure, and after twenty
features the project has twenty structures.

Four things earn their place:

1. **The parts, and what each is responsible for — and which FILES each
   one is.** You cannot place work without knowing the parts, and you
   cannot deal work to several sessions without knowing which parts
   share files. `coding.md` § 1.8 owns that rule and its bound; it is
   cheap to decide here and expensive to retrofit.
2. **How they may depend on each other.** The *what it may touch* half,
   and the load-bearing one: it is what stops the shape rotting, and it
   is what the 4 → 5 gate reads.
3. **The things every part does the same way** — errors, state,
   persistence, logging. Decided once here, or every item invents its
   own.
4. **The stack, and what it rules out.**

Close calls get an ADR beside it, so they are not re-litigated later.

**The gate passes when every sign of success from discovery can be placed
in the part that delivers it, and each part says what it may touch.** Where
the design gives a build order, each step must place the same way. The
queue does not exist yet, so the test is run on what does. **A sign that
is an outcome of the whole product places as "the whole"**; the roadmap
item that claims it is what checks it.

**A sign design finds cannot be met as written is § 7's discovery row.**
Change the sign in the discovery document itself. The owner's agreement to
that change is gate 1 re-run; the rest of discovery is not redone. **Where
the sign is narrowed to match the agreed design, gate 2 does not re-run and
no item stops**: the design already says what the sign now says. Any other
change to a sign is § 7 in full.

**A diagram is not required.** It is a rendering of items 1 and 2, and a
useful one — but the dependency rules are what is load-bearing, and the
previous workflow mandated the picture while leaving the rules implicit
in its arrows.

## 5. The queue — state 3 → 4

Breaking the design into implementable items. It is its own state
because a roadmap cannot exist without a design, though a design can
exist without a roadmap — and a project can sit in the gap for a long
time.

**Format is owned by `<pack>/standards/roadmap-format.md`.** The
workflow adds only the gate:

- **Coverage** — every sign of success from discovery is claimed by at
  least one item. A sign with no item claiming it will never be
  delivered, and nothing will say so. This is the check that catches a
  project that has wandered, which is the purpose sentence.
- **Units that name no sign — only where the roadmap says every unit
  names one.** A unit naming none breaches the project's own stated
  convention. Where the roadmap makes no such claim, this condition does
  not apply. `check-queue` owns the trigger and the unit; its kind filter
  limits what it checks, not what this condition covers.
- **What blocks what** — every item names the items that must close
  before it can start, in `roadmap-format.md`'s `Blocked-by:` field —
  within this project; a blocker in another project goes in the prose,
  per § 3.5.
  Recorded here because this is the only moment anyone knows them.
- **What overlaps with what** — which items are likely to edit the same
  files. **Not a blocker**: sessions working from separate worktrees
  merge, so overlap costs a wait or a redo rather than correctness. It
  is a different relation from `Blocked-by:`, known at the same moment,
  and it is what lets whoever deals the work order two overlapping items
  rather than run them together and redo one. Say so in the item's
  prose; no field carries it. **Nothing checks it and this gate cannot
  be failed on it** — the files an unbuilt item will touch are a
  prediction. Where the same two parts keep overlapping, that is
  `coding.md` § 1.8 pointing at a seam in the wrong place, and the fix
  is the seam rather than the schedule.

**Coverage is half mechanical, and the two halves are worth separating**
— the asymmetry is what a sign LABEL buys, whatever the project spells it. An item has no field naming
which sign it serves (see below), so an id can only appear in an item's
prose. That means:

- **A sign whose id appears nowhere in the roadmap is uncovered.** A
  **whole-word** grep decides it, on whatever label that project's
  roadmap cites its signs by. **The test is the ROADMAP's side, never the
  discovery document's**: an unlabelled numbered list whose signs the roadmap
  cites as `criterion 1` has a scheme, and a sign the roadmap has no way of
  naming is unlabelled however its neighbours are written. **Where NO sign is
  nameable there is no scheme, and then this check cannot run** —
  `check-queue` forbids a coverage claim in either direction, so make none.
  **One unnameable sign does not stop it**: that sign is unlabelled, and the
  check still runs for the rest. The fix is one edit: give the
  signs a label the roadmap uses — `grep -w <label>`, never a bare
  substring grep,
  which also matches `S10` and so reports S1 covered by an item that
  claims a different sign. This is the failure the gate exists to catch —
  a sign nobody built anything for, which nothing would otherwise
  announce.
- **A sign whose id does appear is not thereby covered.** A mention is
  not a claim. Whether the item actually delivers the sign is a
  judgement, and stays one.

So the check finds every miss and proves no hit, which is the useful
direction: it cannot pass a project that has wandered, and it cannot
certify one that has not.

**This gate's other half is not checkable either, and markdown is not
the reason.** `Blocked-by:` is an authored trailer (`roadmap-format.md`
§ 3.5) and **nothing harvests it anywhere** — the importer does not, and
`roadmap_log` has no parameter for it. So it is written by hand and read
by eye on every project. **Present, it decides — absent, it says
nothing**, which is the whole of the asymmetry: `roadmap-format.md`
§ 3.5 calls the trailer the only part of this gate a field can decide,
and it is right about the case where an author wrote one. Added
2026-08-25; *not checkable* flat contradicted the section it cites. Measured 2026-08-15: not one project on this
machine carried the trailer at all. **Re-measured 2026-08-25 and that
has changed — two of sixteen projects now carry one** (a project naming a
real id; a project writing `nothing`, which
`roadmap-format.md` § 3.5 forbids by name — the field is omitted
entirely when there are none), and **nothing harvests them into the store
still**, which makes the point sharper rather than softer: two authors
have written the field and no query reaches it. **`check-queue` counts the
items carrying it, and a session reads it at pick time** — § What checks this
carries both.

**Write it anyway — the obligation above stands, and nothing will tell
you that you skipped it.** § 3.5 also omits the field entirely when an
item has no blockers, so an item with none and an item whose author
never considered them are identical.

**The ids are deliberately the cheap half, and the expensive half stays
unbuilt.** Storing coverage *in the roadmap* was costed and rejected:
two schema columns, a render change, an import change, and entries in a
governed field set with an acceptance test — for a gate that runs at
queue-build and after design drift, and nowhere else. A check that runs
rarely is the one case where reading is affordable. (Ants Terminal
session, 2026-08-10.)

A default label was proposed anyway because it costs one section of one
document, it makes today's reading easier, and it is what any later
check would have needed. **Proposed, not carried** — § 3 above says the
scheme is the project's, and holds the dated measurement of what projects
actually use.
Swept 2026-08-25: this prose still read as though the ids existed, an
hour after the bullet beside it was corrected. **Revisit the store change only if the reading turns
out to be unreliable in practice** — not because the ids now exist. An
id is not a reason to build the thing that would consume it.

**Ordering is not gated, and OVERLAPPING items are the exception that
proves why.** Ordering in general is a judgement call: get it wrong and
you built something else first, which is still useful. Two items that
edit the same files are different — run them together and one gets
redone, which is throwaway work by § 2's own test. That is what the
overlap note buys, and it is still not a gate, because the files an
unbuilt item will touch are a prediction.

## 6. Building an item — state 5

Six conditions. They are things you can look at, not steps you have to
remember having done.

| | Condition | Who owns how |
|---|---|---|
| 1 | A test exists that fails for the right reason | `testing.md` |
| 2 | It passes, and the code is the shortest correct one | `coding.md` |
| 3 | **It is mechanically clean** — every check a tool can decide has been run, *while writing* | the `check-` skills |
| 4 | It has been judged — what no tool can decide | the `review-` skills |
| 5 | **Every finding has a disposition** | this document |
| 6 | The record is true — roadmap, changelog, commit, and the README where this item changed a claim `documentation.md` § 5.1 requires | `documentation.md`, `commits.md`, `releases.md` |

### Why 3 and 4 are separate, and 3 is part of writing

They were one condition — *"the item has been checked"* — which hid two
jobs with very different costs behind one word.

**A problem found while writing costs one edit. The same problem found
at review costs a dispatch, a verification, a fix, and possibly another
loop.** Same defect, an order of magnitude apart. So every check that a
tool can decide belongs at condition 3, and condition 3 happens *during*
condition 2 rather than after it.

It stays a separate condition anyway, because a check folded into
"write the code" is a check that gets skipped and nothing notices. As a
condition you can look at it: re-run it, see it clean.

**Condition 4 is then only what no tool can decide** — whether two
passages contradict, whether a required behaviour was left for the
implementer to invent. Those need judgement and always will.

**This makes the reviews self-monitoring.** A finding at condition 4
that a tool *could* have decided is not a win — it means condition 3
was skipped or its check is broken. Which findings arrive at which
condition is the signal that says whether the cheap layer is working.

**Whether the item needs a spec is not decided here.**
`<pack>/standards/spec-format.md` § 1 is the sole owner of that, and
most work does not need one. The workflow says only *when* the question
is asked: at pick-time, the 4 → 5 gate.

### Before it leaves the machine

**Condition 3 is checks run while writing. There is one more, and it fires
per push rather than per item: the project's CI pipeline runs locally, over
the commits being pushed, before they are pushed.**

**`standards/local-gate.md` owns all of it** — what a gate script is, which
hook runs it, how a repository tells that hook where its script is and what
counts as documentation, what a documentation-only push runs, and whether the
run may be skipped at all. Read it there. A mechanic stated in both places is
two rules that will disagree, and this pair is where that happened repeatedly.

**What this document may still name is bounded by a rule, not by a list.**
§ What checks this answers *what does not block*, so it names the hook
behaviour a reader needs to check that: the exit-0 signals, which key is
silent when unset, and which hooks run at all. And the README section names
`ants.gate.docsGlob` to warn a reader off it. **A gate mechanic that is not
part of one of those two answers belongs in `local-gate.md`**, and an editor
of that standard or of `githooks/pre-push` sweeps both places — § 8's sweep
trigger says so.

**What the workflow adds is only the placement.**
The run sits after the item is done, on the boundary a push crosses. **A hook
takes it, never a person** — `local-gate.md` § 2 states that as a compliance
rule, and this document states it as the reason the gate is not a sixth
condition: a step someone has to remember is not a gate. And it answers to the
commits being pushed rather than to the working tree, which is why it belongs
at the boundary rather than at the desk.

**A project can be in breach of that standard while everything here reads
green**, because none of its compliance questions is answerable from this
document. `local-gate.md` § 2 and § 6.2 are where a project checks itself; the
per-push row in § What checks this says what the hook does *not* stop.

### The README is checked on effect, not on a clock

**The README was in none of the six conditions until 2026-09-07, and it is
the one document an outside reader is guaranteed to open.** `documentation.md`
§ 5.1 owns what it must contain and § 1 puts it in the *Instructions* family,
whose bar is that it works when followed literally. Neither says WHEN anyone
looks. This section says only that, and owns nothing else about it.

**Three checks, and they fire on different things. None of them is a clock.**

| When | What is checked | Who runs it |
|---|---|---|
| Every push | Its links, cited paths and version string resolve | nothing today — see below |
| This item changed a claim `documentation.md` § 5.1 requires | That the claim is still true | condition 6 |
| Every release | That its steps still WORK, run start to finish | `verify-instructions` |

**Only the first is per-push, and only because it is free** — a grep with
almost no false positives. **But there is nothing to put there.**
`local-gate.md`'s hook runs the repository's own gate script, and
`check-doc-facts` ships no script-invocable form — it is a `SKILL.md` and a
reference file, so a shell gate script has nothing to call. **Do not
hand-write a gate script copying its procedure**: re-encoding a source of
truth is what `local-gate.md` § 1.1 forbids. A hook check covering part of a
class is different, and `documentation.md` § 9.0 endorses one — the
`pre-commit` below is that.

**So today the first row runs when somebody invokes the skill, and not
otherwise** — with one exception, and it is narrow. A scaffolded project's
`pre-commit` blocks an unresolving markdown link in staged documents,
**which covers some of the README's LINKS and none of its cited paths or
version string**. That hook reads repo-file targets only and skips several shapes besides —
§ What checks this' condition-6 row names them — so it is a floor rather than
the row.

**Do not reach for `ants.gate.docsGlob` to get the README checked.** It is
not that kind of control, and `local-gate.md` § 6.2 — which owns the key —
points the other way for a repository whose pipeline reads markdown. Read the
key's meaning there before setting it; the mistake this warns against is
adding `README.md` to the glob and getting the opposite of what was
intended.

**Reviewing the whole README on every push was considered and refused.** Most
pushes change nothing it claims, so the check would find nothing almost every
time — and a gate that cries wolf is one people learn to skip, which is the
same failure `local-gate.md` § 7 refuses a hand-taken skip for. Worse, the
question worth asking — *do these steps still work?* — is answered by running
them on a clean machine, which costs minutes and cannot go on a push at all.

**So condition 6 carries the middle row, and it is scoped by EFFECT.** It
fires where the item changed anything **`documentation.md` § 5.1 requires the
README to state. Open § 5.1 for that list; it is not restated here** — a
reminder that drifts from the contract decides the trigger the wrong way, and
this one did. It does not fire on an item that changed none of them, and most
items change none.

**A README's real review is to RUN its steps**, which is
`verify-instructions`.

### The disposition rule

**A disposition is one of three: fixed now, queued as its own item, or
dismissed with the reason recorded.** Done is *no finding without a
disposition*. **Recorded means written where the next session will find
it** — the bullet, the spec, or the commit that closed the item. A
reason given only in conversation is not recorded, and a dismissed
finding is then indistinguishable from one nobody handled.

This is the one rule here that is genuinely the workflow's own, and it
is what replaced *"zero findings"*. A finding queued as an ordinary
roadmap item is not deferred and not lost — it is work, in the place
work goes. There is no separate class of rework item and no separate ID
scheme for one; the previous workflow had four, and they existed to make
rework visible, which the queue already does.

## 7. Drift

**Drift is realising you are not in the state you thought you were in.**
It is normal, and it is not a special procedure.

**The rule, and it is the strongest thing carried over:** either the
document was wrong or the code was wrong. **Never both, never silently.**
Papering over both sides is how a project ends up with documents nobody
trusts.

**The question:** *which written thing is now false?* That has a
checkable answer, where "how big is this change?" was a guess — which is
what the previous workflow asked, with a table of size buckets.

| What is false | Re-enter at | Re-gate |
|---|---|---|
| This item's spec or bullet | Pick-time (4 → 5) | the 4 → 5 gate re-runs, for this item only |
| The queue — an item is wrong, missing, or misplaced | State 3 | the 3 → 4 check re-runs |
| The design | State 2 | **yes, human** |
| The discovery | State 1 | **yes, human** |

**The human gate re-arms.** A design found false is not quietly patched
and carried on from; it goes back through its gate. That is the price of
having only two, and it is what makes them gates.

**For the last three rows, every in-flight item the redone document
governs stops** — the finding session's included — and its bullet returns
to planned. An item it does not touch carries on, while the project's state
is the earlier one (§ 1). Which items it touches is a judgement, made by the
session that found the drift. Only the first row keeps the item in flight:
its spec or bullet was wrong, the pick-time gate re-runs for that same item,
and the project never leaves state 5. **If that re-run finds the item
blocked, the item parks as § 1 describes.** If it cannot place the item
in the design, the design is what is false: the third row applies.

**A new idea is not drift.** An item is *missing* only when a sign of
success or a part of the design needs it and no item claims it; anything
else is a new idea. Nothing became false — you thought of
something. It goes on the queue as a considered item and interrupts
nothing.

## 8. Which skill runs each gate

**A pointer table, not a second copy of anything.** Each skill's own
`description` owns when to reach for it. This says only which one stands
at which gate, because that is § 1's *what happens next*.

| Where you are | Run |
|---|---|
| Starting something new | `start-project` |
| Picking up a project nobody has touched | `adopt-project` |
| 1 → 2, discovery | **You.** Written to `docs/discovery.md` |
| 2 → 3, design | **You.** Written to `docs/design.md`; close calls get an ADR |
| Reviewing that design, or any ADR, when the user asks | `review-contract --genre adr` |
| 3 → 4, coverage | `check-queue` |
| 4 → 5, does this item need a spec | `spec-format.md` § 1 decides; `write-spec` writes one |
| Reviewing a new spec expensive to build wrong, before anyone builds | `review-contract` |
| § 6 condition 1, the failing test | `write-test` |
| § 6 condition 2, the code | `write-code` |
| § 6 condition 3, mechanically clean | `check-code`; `check-doc-facts` for the documents |
| § 6 condition 4, judged — code | `review-code` |
| § 6 condition 4, judged — tests | `review-tests` |
| § 6 condition 4, judged — delivery | `verify-delivery` |
| § 6 condition 5, dispositions | `close-findings` |
| § 6 condition 6, the record is true | `review-ledger`, then `/debt-sweep` |
| § 6 condition 6, the README where the item changed a claim `documentation.md` § 5.1 requires | **You** — whether the claim is still true is a reading, and § What checks this says nothing runs it. `check-doc-facts` covers the per-push row only, not this one. **Not `verify-instructions`** — running the steps is a release check, one row down |
| Releasing from state 4 | `cut-release`, and `cut-release --check` to ask first; `verify-instructions` for whether the README's steps still work |

**The names with a slash are un-rebuilt predecessors.** They are live and
they are what runs today; `docs/charters.md` records what each
becomes. **Every SKILL in the table without a slash is a promoted one** —
`close-findings` landed 2026-08-31, last of them. Not every unslashed name is
a skill: the table routes one gate to a standard.

Corrected 2026-08-25 by all three lanes of `CLAUDE.md`'s own gate. This
read *"`review-code` is drafted and not promoted, so `review-code` is
condition 4's code owner until it lands"* — a sentence naming one skill
on both sides, and false since `review-code` went live on 2026-08-18. A
session at condition 4 read it, took the table's row as not yet live,
and reached for `/code-quality-review`, deleted in the same commit that
promoted its replacement. The counts went with it and are not restated: `/debt-sweep` is the one
slashed name in the table.

**`/app-workflow` and `/close-phase` were retired 2026-09-28 (CFG-0645)**,
once the last three projects carrying a per-project `.claude/workflow.md`
had moved onto this document. `tools/align-report` reports a project still
holding that file as a predecessor gap.

**A row here going stale is the failure this section was added for.**
**A change to `<pack>/skeleton/files/` sweeps this document too**,
and that trigger was missing: two of this document's claims about the
scaffolded hooks went stale when the skeleton gained a `pre-push`, and
no rule obliged anyone to look. **So does a change to
`<author-machine>/githooks/pre-push` or to `local-gate.md`** — § What checks this
quotes that hook's exit-0 signals verbatim, and nothing else would send an
editor of either file here. Added 2026-08-25 by a lane's open
question rather than by a finding.
When a predecessor is retired, its promoting commit sweeps this table —
`skill-method.md` § Promotion, criterion 5 already requires that
of every live reference.

## What this document does not own

Named so that a gap here is not mistaken for silence.

| Not here | Owned by |
|---|---|
| How to write code, tests, commits, documents, releases | the standards in `<pack>/standards/` |
| Whether an item needs a spec | `spec-format.md` § 1 |
| Where discovery and design are written — the files §§ 3–4 and § 5's coverage grep read | `documentation.md`, and `<pack>/skeleton/` ships both |
| What a roadmap looks like | `roadmap-format.md` |
| What a changelog looks like | `changelog-format.md` |
| What counts as a finding | the reviews that produce them |
| How to run any of this — commands, agents, parallelism | the skills. Every gate and condition below has a live owner; § 8 is the routing table |
| Whether a feature actually delivers what was promised | `verify-delivery` |
| How the push gate works — the hook, its configuration, documentation-only pushes, and whether a run may be skipped | `local-gate.md`. § 6 here says only where the gate sits in the cycle |

**Both rows were false until 2026-08-15, and in the direction that
stops a project.** The skills row said *"none is promoted, so no session
can invoke one"*, written before any promotion and never swept. The
delivery row named `verify-delivery`, which was then chartered and
unwritten, while `/feature-review` was live and doing that job. A
session reading either hand-rolled the gate.

**The delivery row names `verify-delivery` again from 2026-08-31**, when
charter 13's skill was promoted and `/feature-review` retired with it.
The row is right for the opposite reason it was wrong: the skill exists.

## What was dropped, and why

The previous workflow lived inside the skill meant to run it. It was
read for what could be borrowed rather than edited.

- **Phases A–D.** "Phase" meant both a project stage and a roadmap item,
  and A–D already recurred whenever drift was large — so they were never
  a stage. Replaced by the five states.
- **The nine numbered steps.** The sequence was real; the numbering made
  it something to track rather than something to observe, and forced its
  orchestrator to refer to "steps 5–9".
- **The journal.** Decisions belong in the spec, the ADR, or the bullet.
- **`FP##`, `DOC##`, `DS##`, `R##`.** Rework is work.
- **`ideas.md`.** A new idea is a queue item.
- **The size table for drift** — tiny, medium, big. Replaced by *which
  written thing is false?*
- **Four of the seven "hard rules"**, which restated the standards —
  one source of truth per fact, TDD, commits cite the ID, push policy.
  A fifth, *"documentation drives code"*, went for a different reason:
  it is what § 2's two human gates now say, and saying it twice made it
  a rule rather than a gate. The two that survive are here: never
  silently drift, and every finding gets a disposition.

## What checks this

A workflow's rules are gates, so the honest question per row is *what
stops someone walking past this one*.

| Rule | What catches a breach |
|------|----------------------|
| § 1 a project is in exactly one of five states | **nothing** validates it, and nothing records states 1–3. The 4/5 distinction is readable off the 🚧 bullet (§ 1), which is a record and can be stale. Otherwise re-derived by asking § 1's question, which is the design: a recorded position starts lying the moment one session forgets |
| § 2, gate 1 → 2 and 2 → 3 — the human gates | **nothing**, deliberately, for the AGREEING. Both are a person agreeing, and a check on a human gate is either theatre or a second gate. |
| § 2, gate 3 → 4 — coverage | Half. A sign's label appearing nowhere in the roadmap proves the sign uncovered, and a whole-word grep on the project's own label decides it. **Where the roadmap can name NO sign there is no scheme, and then the check cannot run at all** — `check-queue` says no coverage claim of any kind may be made, either way; § 5 states the rule and the ROADMAP-side test it turns on. **One unnameable sign only makes that sign unlabelled**, and the check still runs for the rest. The fix is one edit: give the signs a label the roadmap uses. Corrected 2026-08-25 by two lanes; loop 8 wrote *uncovered, not exempt*, which is a verdict the gate's own skill is forbidden to reach. **Nothing** proves the other direction: a mention is not delivery (§ 5) |
| § 2, gate 3 → 4 — units that name no sign, where the roadmap says every unit names one | **`Partial:` `check-queue` Phase 3b.** It finds the claim with a stated grep, and where the claim is there it greps every unit in scope for a sign label. That visits them all, so a clean result is reportable. Its scope reads only bullets of `Kind:` implement, feature or enhancement, so a unit of another kind naming no sign is caught by **nothing**. Nor is a claim worded so the trigger grep misses it, or one the check finds ambiguous: there the question does not run, and **nothing** else looks. It never says whether the unit delivers the sign. Off where the roadmap makes no such claim |
| § 2, gate 3 → 4 — every item names what blocks it | **nothing**, twice over. Nothing harvests `Blocked-by:` into the store, so there is nothing to query — two projects carried the trailer as of 2026-08-25. **`check-queue` Phase 4 greps and reports a COUNT of items carrying it**, which its own rules forbid reading as a pass, and that count is the one available signal — *0 of 40 items carry the field* shows the field is unused, not that nobody considered blockers; and `roadmap-format.md` § 3.5 omits the field when an item has no blockers, so even by eye an unblocked item and one whose author never considered blockers are identical |
| § 2, gate 3 → 4 — what overlaps with what | **Nothing, and it cannot be.** No field carries it and `check-queue` § Scope refuses to read prose for it, on Phase 4's rule that a count of guesses looks like the same kind of fact as a count of fields. The files an unbuilt item will touch are a prediction, so § 5 has the gate surface the overlaps someone can already name rather than fail on the ones nobody can. Added 2026-09-07 with the condition |
| § 2, gate 4 → 5 — what blocks this item has closed | **`Partial:` no TOOL, but a prescribed step.** Nothing harvests the trailer into the store, so there is nothing to query — but `roadmap-format.md` § 3.5.4 — its agent execution contract, not § 3.5, which defines the trailer and prescribes nothing — says outright to skip a bullet whose `Blocked-by:` names an item that is not closed (✅ or 🚫), and to exclude it from step 2's activeness test on the same terms. So it is read at pick time, by a session following that rule rather than by a query. A blocker in another project sits in prose (§ 5), and **nothing** reads it at pick time. **Nothing** covers the gate's other two parts either — placing the item in the design, and asking whether it needs a spec |
| § 2, gate 5 → 4 — done | The six conditions below; each row here is that gate, decomposed |
| § 6 condition 1 — a test exists that fails for the right reason | **Nothing forces it.** `write-test` performs the red run itself and refuses to accept one from a report, which is exactly the half that makes this meaningful; nothing compels it. Outside that skill, nothing confirms the test was watched failing *before* the fix |
| § 6 condition 2 — shortest correct implementation | **nothing** — `coding.md` § 1.1's row says why: it is a judgement about code nobody wrote |
| § 6 condition 3 — mechanically clean, while writing | **Nothing.** `check-code` and `check-doc-facts` are live and invokable; neither is compelled. **The skeleton's pre-commit hook is not this condition and must not be read as it** — it scans staged markdown only, and the scaffolded copy blocks on `survivor` and a `link` class — **`link` is not `path`**, and that copy never extracts a `<pack>/…` path at all, so those citations stay `check-doc-facts`' job. Corrected 2026-08-25 by all three lanes: `documentation.md` § 9.0 was itself corrected from `path` to `link` and this copy was never swept, so a green commit read as covering a class that does not run here. `documentation.md` § 9.0 owns that scope and says outright that passing the hook is not that rule satisfied. No code check is behind any of the five gates **at write time** — but one is compelled per push, and the per-push row below is where that is answered. `documentation.md` § 9.0 states the write-time obligation on the *act*, which is what holds meanwhile. Qualified 2026-08-25 by two lanes: stated flat, this told a session every code check was uncompelled while a blocking hook was running per push. Measured 2026-08-10, a standard reached a cold review with six mechanically decidable defects because nothing had required the checks |
| § 6 condition 4 — it has been judged | **Nothing forces a review.** § 8 routes all three — code, tests, delivery — and none is compelled |
| § 6 condition 5 — every finding has a disposition | **Nothing, and less than it looks.** `close-findings` keeps its ledger in a scratchpad file, which is **not** *recorded* by § The disposition rule's own definition — written where the next session will find it, meaning the bullet, the spec, or the closing commit. So a complete ledger does not discharge this condition; the reasons still have to be transcribed. Added 2026-08-25 by a lane. And **nothing** checks the ledger is complete against what was reported |
| § 6 condition 6 — the record is true | **Partly, and only the shape.** `commit-msg` blocks a malformed commit subject on a scaffolded project. The rest is `review-ledger`, which reads every ✅ bullet, changelog entry and status claim against git and the tree — live, and **nothing forces it**. A shipped bullet on unshipped work parses perfectly |
| § 6 condition 6 — the README, where the item changed a claim `documentation.md` § 5.1 requires | **Only the cheapest third, and only where a project opted in.** `check-doc-facts` decides whether its links, cited paths and version string resolve — but no hook invokes it, and there is nothing script-invocable to put in a gate script, which § 6 above says outright. So the common case is a README whose cited paths and version string no check ever sees. **Some of its markdown LINKS are the exception on a scaffolded project** — the pre-commit hook's `link` class blocks an unresolving link target in a staged document, and exempts no README. **The class reads repo-file targets only**, so an external URL and a bare `#` anchor are never examined; it also skips a placeholder target, one ending in a dash, and any target that also appears on a dated line in the same file. A README's changelog and roadmap links sit beside version dates, so that last exemption reaches exactly the links § 5.1 asks for. **Read the exemptions off the hook rather than from here** — this list is a reminder. **`ants.gate.docsGlob` is not the lever** — § 6 above says why not to reach for it, and `local-gate.md` § 6.2 owns what it means. **Nothing** decides whether a claim is still TRUE: that is a reading, and the item's author is the person least able to make it. **Nothing** compels `verify-instructions` at a release either, and it is the only thing that answers whether the steps still work. Added 2026-09-07 with the condition |
| § 6 the per-push local CI run | **A hook, and the only one that reads code. It has holes.** It announces most of them: no discoverable gate script (printing `NO LOCAL GATE, BUT THIS REPO HAS A PIPELINE`), `SKIP_LOCAL_CI=1`, and no machine-wide hook for a delegator to reach. **Three routes past it announce nothing.** A project that sets `core.hooksPath` locally without delegating stops seeing the hook silently — the failure worth knowing about, because nobody chose it. A project whose `core.hooksPath` is unset where the machine's global key is unset too runs no hook either (the paragraphs below this table). And `git push --no-verify` runs no hook at all, so it prints nothing either; that one is deliberate, and `commits.md` § 2.3 governs when it may be taken. **An unset gate key is named where its absence bites.** The hook NAMES an unset `ants.gate.command` where no script is discoverable, and an unset `ants.gate.docsMode` on a documentation-only push — the branches where each absence bites. An unset `ants.gate.docsGlob`, with no `ants.gate.docsCommand` either, is named on every push that reaches a gate script: no push counts as documentation-only, so the whole gate runs, which costs time and never coverage (`local-gate.md` § 6.2) |
| § 8 the sweep triggers — a predecessor retired, `skeleton/files/` changed, or `githooks/pre-push` or `local-gate.md` changed | **nothing**, for all three. A stale row parses perfectly, and no check compares § 8's skill names against `skills/` or this document's hook claims against the hook. `skill-method.md` § Promotion criterion 5 states the predecessor half as an obligation; the skeleton half is this document's own and rests on the person editing the skeleton remembering. Both were breached: § 8 named `review-code` unpromoted for a week, and two hook claims went stale when the skeleton gained a `pre-push` |
| § 7 either the document was wrong or the code was wrong — never both, never silently | **nothing** — drift is noticed by a person mid-task, and nothing observes whether they reconciled one side or quietly patched both |

**Not one condition is compelled AT WRITE TIME, and conditions 3 and 4 are
the expensive ones.** The skills exist and can be invoked — § 8 routes every
one — so this is *not compelled*, never *cannot*. Those are different
failures and only the second is left.

**What a scaffolded project gets that CAN block is its hook files, and they
answer different questions.** `commit-msg` reads the commit subject against
`commits.md` §§ 1.1–1.3 — shape only, never meaning. `pre-commit` reads
staged markdown, which is not condition 3 discharged. `pre-push` delegates to
the machine-wide hook and runs the project's own gate over the pushed
commits, and the per-push row above says where it does not block. **So a
green COMMIT is evidence about the subject line and the documents, and about
nothing else.**

**The commit-time pair runs only once the project points `core.hooksPath` at
`.githooks`** — `start-project` does it and a hand-scaffolded project must do
it itself; the skeleton's README calls it the one manual step and records
that an unset key looks identical to a set one until a bad commit lands.
**The push gate survives an unset PROJECT key wherever the machine's GLOBAL
`core.hooksPath` points at `<author-machine>/githooks`** — that is a one-off this
machine's hook header prescribes, and nothing in this document requires or
checks it. Where it is unset too, git runs an absent `.git/hooks/pre-push`,
nothing happens and nothing prints. That asymmetry is why hand-installing a
push gate is how a project loses the machine-wide one, which `local-gate.md`
§ 2 owns.

**So the workflow cannot compel its most valuable steps, and relies on
the person driving it.** Worth knowing plainly. It is why
`documentation.md` § 9.0 states the write-time rule as an obligation on
the *act* rather than on a skill being invoked.

## Cold-eyes loop log

The rows are in [`docs/reviews/workflow-loop-log.md`](docs/reviews/workflow-loop-log.md)
— a loop log is a record, and this document is read in full whenever it is
consulted. Do not put rows back here.
