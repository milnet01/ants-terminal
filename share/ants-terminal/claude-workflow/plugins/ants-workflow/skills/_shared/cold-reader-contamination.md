# Cold-reader contamination — shared reference

> **Purpose — so that a dispatch claims only the freshness it actually
> bought.**

Every rule below traces to that sentence, or is labelled as not tracing.
**This sentence is itself declared housekeeping**, and what counts as a rule
under it is `review-skill` § The unit's question rather than a definition kept
here — a second copy of that definition is what would go stale.

**Pedigree: [`docs/history/cold-reader-contamination.md`](../../docs/history/cold-reader-contamination.md).**

A cold reader is dispatched to read something without this session's context.
It does not arrive empty. **What a dispatch buys is the absence of THIS
SESSION's context, never the absence of all context.**

**Why this file exists.** The vectors below were measured inside
`adopt-project` and written down there. Vector 3 reproduced on every run
measured across three projects, which makes it a property of the harness
rather than an observation about one skill's run — and a property of the
harness is true of every cold-reader dispatch on this machine. Several skills
dispatch one and only that skill carried the knowledge. Consolidated
2026-08-25 (CFG-0188). **This is not a size fix**: nothing was cut to make
room, and the retired size budget must not be smuggled in behind it
(`skill-method.md` § There is no size budget). **Declared
housekeeping** — it governs a future editor of this file, not a dispatch.

## The four vectors

Measured on two independent readers dispatched an hour apart (2026-08-19),
both contaminated. The second was asked outright as its first instruction and
named all four.

1. **The `CLAUDE.md` files** — the project's, any drive-level one, and the
   global `<author-machine>/CLAUDE.md`. Measured 2026-08-21: one carried a
   module-by-module map of the source tree plus around thirty measured defect
   notes, so a reader declining to open `src/` and `tests/` — as instructed,
   and it did — *"removed less contamination than it looks like it did"*.
   **This bites hardest on the best-tended projects**, since a rich
   `CLAUDE.md` is what those have — an inference from the mechanism, not a
   measured comparison. The figure above is about one project.

   **Worst where the subject IS a `CLAUDE.md`.** Probed 2026-09-07: the file
   arrives in full, its `## Cold-eyes loop log` included — every dated row
   naming what an earlier loop found, which loop broke what, and what each fix
   changed. A lane gating that document arrives briefed on prior-loop findings
   and fixes, which is what the cold re-brief rule forbids, and no dispatch-side
   instruction removes it.

   **And the injected copy can be STALE, which is worse than a fresh one.**
   Measured 2026-09-21, three lanes gating `<author-machine>/CLAUDE.md`: all three
   disclosed the whole subject sitting in context before they opened anything,
   and two identified the injected copy as a revision BEHIND the file on disk,
   naming the passages it lacked. A lane holding yesterday's text and today's
   can diff them — which hands it the change under review exactly, even though
   the brief never named a diff and the scrubbed-copy mechanism withheld one.
   **Moving the loop log out of the document does not touch this**: the log is
   review history, and this is the subject itself. Both lanes said they worked
   from the disk read; neither could claim the prior copy left no trace.

   **For a `CLAUDE.md` subject the scrubbed copy and the `exclude_glob` are
   inert by construction, and a caller must stop claiming otherwise.** Phase 2
   of `review-contract` defends the PATH to the bytes — write a scrubbed
   duplicate, point the lane at it, exclude the log from search. The harness
   delivers the bytes directly, before any brief, because the subject IS an
   instruction file. Measured 2026-09-21 across two projects and nine lanes:
   **9 of 9 arrived holding the document under review in full, unscrubbed**,
   and every one disclosed it unprompted. One passed the exclusion correctly,
   said so, and bought nothing by it. **This is not a lane failing to comply.**

   **So a `CLAUDE.md` gate cannot be run cold by an in-harness subagent inside
   the project that file governs, and no amount of scrubbing changes it.** Two
   honest options, and a caller takes one rather than reporting a cold read it
   did not get: state the limit in the run's report, or dispatch the lanes from
   a session outside that project, where the file is not injected —
   `<author-machine>/tools/neutral-lane` does this per lane. **The second
   option does NOT exist for `<author-machine>/CLAUDE.md`, or for any file loaded above
   a whole tree.** Every session on this machine loads the global file, and a
   drive-level one reaches every project beneath it, so there is no outside to
   dispatch from and only the first option is available. **What the
   withholding still buys is real and should not be discarded with the rest**:
   in the same nine lanes, nothing in any lane's context named a previous
   review of the document or its findings. That half held 9 of 9.

   **The steer COSTS A READ, and that is measured rather than feared.**
   2026-09-21, a lane on a third consecutive loop said plainly that it checked
   a disputed paragraph against its neighbours but did NOT open the two sibling
   documents to re-derive the rule from source, *"partly because I had been
   told it was settled."* **The mechanism is not bias in what a lane
   concludes — it is a narrowed evidence set**, and that lane's conclusion was
   still correct, which is exactly what makes it invisible. Another lane in the
   same loop supplied the other half: *"had I obeyed, this report would look
   identical."*

   **So require a LINE LIST, not only a disclosure. Scope: every cold-reader
   dispatch whose report could come back clean, not only a `CLAUDE.md`
   subject.** It does not fire where a reader was handed a packet and has
   nothing to open: there the packet IS the list.
   A disclosure makes
   contamination visible; only a list of what a lane actually opened makes a
   CLEAN result checkable, because an honest clean report and an obedient one
   are otherwise the same artefact. Nine of nine lanes disclosed unprompted, so
   the disclosure requirement works — the line list is what turns honesty into
   evidence. Both cost nothing measurable.

   **A correct, useful rule can steer too, and that one is not fixable by
   moving history out of the file.** Same run: a project's review-cadence
   paragraph says a spec reaching its cap is a normal exit. True, and it primes
   a reader to treat a `CONVERGED` status field as settled — which was the
   surface of a real finding in that loop, where a header announced a converged
   run while a later run was open and unconverged. The rule belongs where it
   is. **What is owed is checkable: a correct rule that steers is one more
   input to the population you predict, so name it there.**

   **The project's own always-loaded file carries settled VERDICTS, and that
   remedy belongs to the project.** Reported 2026-09-21 from a `review-contract`
   run on a spec: the project `CLAUDE.md` named the document under review and
   carried a settled ruling on its most contested invariant, closing *"Do not
   go looking for a divergence that was fixed"*. One of three lanes recorded
   being steered away from that area by name. All three read it anyway and
   found it sound, so that run was not damaged — but the steer is permanent,
   the harness loads it before any brief, and a lane cannot decline it.
   **Distinct from the harness routes in what fixes it**: those are the
   harness's and no caller can close them, while this one the project closes
   by moving settled history into a file that is not loaded at session start.
2. **The auto-memory index** — seventeen project-specific facts on the run
   that was measured.
3. **A git snapshot with commit subjects**, reaching a reader told it may not
   read the history. **Reproduced on every run measured, across three
   projects, 2026-08-19 to 2026-08-21**, each time disclosed unprompted and
   specifically. **Assume every reader arrives holding recent commit
   subjects**, and let the disclosure confirm it rather than discover it.

   **The source is the HARNESS, not a hook, and the difference decides whether
   a caller can act on it.** Probed directly against a dispatched `review-lane`
   (2026-09-07): what the lane holds is the harness's own `gitStatus` block,
   taken at conversation start, carrying the branch, the working-tree status
   and the most recent commit subjects with their hashes. A `UserPromptSubmit`
   hook's output is a separate block and is not what reaches the lane. So
   switching off a project's git-context hook removes nothing here.

   **The aggravated case is a fix-then-verify pass, and that is the normal
   shape.** Where the calling session has just committed fixes to the subject
   it is now dispatching against, those commit subjects name the *defect
   classes* the run is about to look for. Measured 2026-09-21 (CFG-0393): both
   lanes of a `review-skill` pass disclosed it unprompted, and **they
   disagreed on which way it cut** — one said it was primed against filing a
   class of finding, the other toward it. The bias is real and its sign is not
   predictable from the commits.

   **Confirmed unsuppressible 2026-09-21.** The installed CLI carries no
   per-agent, per-session or hook-side control that withholds the git block.
   `--exclude-dynamic-system-prompt-sections` relocates it into the first user
   message rather than removing it, and `includeGitInstructions` governs git
   *instructions*, not the status block. **Two routes remove this vector;
   every other is disclosure.** Ordering the dispatch before the commit, which
   removes the commit subjects and not the working-tree status. And
   dispatching to a session in ANOTHER repository, which removes it outright —
   that reader's git block names its own project's commits, not yours.

   **The second substitutes rather than subtracts, and a caller says so.** A
   cross-repository reader arrives holding that project's `CLAUDE.md` files
   and memory index in place of yours, so vector 1's population is DIFFERENT
   rather than smaller. Measured 2026-09-21: such a reader confirmed holding
   nothing naming its subject, alongside three unrelated `CLAUDE.md` files.

   **Scope: this vector assumes the reader runs in the CALLER'S repository.**
   A subagent does; a peer session does not. Derived 2026-09-21 by a
   cross-repository reader of this file, from § The four vectors' own
   instruction to derive the rest — the text said *the only remedy*, which its
   own reading disproved.

   **A peer session brings a vector no scrub reaches: its OWN transcript.** It
   arrives holding whatever it has read and done today, which may include the
   subject, a document that quotes the subject, or the very edits under review.
   That substitutes for none of your vectors and cannot be excluded, because it
   is not on disk. **The disclosure is the only control, so ask a peer what it
   has already done that touches the subject**, and weigh its verdicts on those
   parts accordingly.
4. **Search leakage** — one project-wide regex search returned context lines
   from trees the dispatch had forbidden.

**The first three arrive before the reader acts, and no instruction it is
given can stop them. So a prohibition can be perfectly obeyed and the read
still is not a stranger's.**

**These four are a FLOOR, not a closed set.** The same discipline § The fourth
is the caller's fault applies to an exclusion list, and for the same reason:
presented as a ceiling, a list leaks through every vector it does not name.
**Derive the rest** — anything the harness injects before the reader acts, and
anything the caller's own dispatch machinery carries.

**A fifth was found that way on 2026-08-28: the `agents/` prompt the reader
runs under, where that prompt cites or restates the subject.** Both lanes
reviewing this file disclosed it unprompted — each was judging rules it had
arrived holding a downstream copy of. A caller whose readers share one prompt
should expect it whenever the subject is a document that prompt quotes.

**A sixth reaches every reader and is a privacy leak, not a freshness one: the
signed-in user's email, in a `userEmail` context block.** Measured 2026-12-04
(CFG-0932) on Claude Code 2.1.336: a `neutral-lane`-style run still listed the
block with `--exclude-dynamic-system-prompt-sections`. `--bare` would drop it
but refuses the normal sign-in. So no dispatch removes it. `neutral-lane` masks
it in the return. An in-session `Agent` lane's return is not masked, so
`agents/review-lane.md` tells the lane never to quote it.

## The fourth is the caller's fault, and it is the fixable one

A prohibition the reader obeys does not stop a *search* handing it the
forbidden text anyway — it obeyed, and the lines arrived.

**Where a dispatch forbids a path, exclude that path mechanically rather than
trusting the prohibition.** `workspace_search`'s `exclude_glob` takes a string
or an array, so name the forbidden trees there and require every
`workspace_search` the reader runs to carry them. The prohibition is a hope;
the argument is a control.

**Scope: that verb, and the mechanical control goes no further.** A reader's
other search routes — `Grep`, `Glob` — take no such argument, so on those the
prohibition is all there is. A dispatch relying on them has bought less than it
looks like, and should say so.

**Any such list is a FLOOR, not a closed set, and it is derived rather than
memorised** — presented as a ceiling it leaks through every tree it does not
name. **Derive it: exclude every tree whose CONTENTS fall under the
prohibition, plus every tree the project keeps private.** A session-log tree is
excluded because history is prohibited, not because it was listed. A
gitignored or author-private tree is excluded because its contents were never
published to any stranger.

**A derived list may never exclude the subject itself, nor any tree the
dispatch requires the reader to open.** An over-derived list narrows the read
with no signal in the report — vector 4's own invisibility, pointed the other
way.

**Nothing checks that a derived list is COMPLETE — either derivation.** An
exclusion list can be applied perfectly and still name three trees where five
fall under the prohibition. A derived VECTOR list is the same and matters more,
since it decides which injected inputs a caller believes it is exposed to: the
fifth vector was found days after the four were written down, which is that
derivation being incomplete in practice. Recorded rather than fixed:
completeness is a judgement about the project's own tree and its harness, and
no run settles it.

**Where a dispatch bounds the reader to an ALLOWLIST instead — these
documents and no others — the control is `glob`, not `exclude_glob`.** Same
argument, inverted: name what may be read rather than what may not.
`review-contract-set`'s reading list is the live case. Added 2026-08-25
(CFG-0236).

**The two compose, and *instead* names the usual case rather than an
exclusion.** A dispatch that both bounds by allowlist and forbids trees passes
both: `glob` selects what may be searched and `exclude_glob` removes from that
selection, applied after it.

**Which trees a given dispatch forbids, which it bounds by allowlist, and
which forbidden ones it deliberately leaves to the prohibition, is the calling
skill's decision.** This file settles the mechanism, never the list. **A
prohibition with no path shape — a bound on reading DEPTH, say — has no
mechanical form here, and saying so is the right answer rather than inventing
one.** `review-tests` is that case. Added 2026-08-25 (CFG-0236).

**Nothing checks that either argument — `exclude_glob`, or an allowlist's
`glob` — was applied.** Each binds a search only where the reader passes it.
The rules stay: they remove vector 4's *accidental* leakage, which a
prohibition cannot, and that is worth having unverified.

**What is missing is ATTRIBUTION, not observation — and only where more than
one reader is out.** `mcp_trace` returns `arg_keys` per call, so a
`workspace_search` carrying `exclude_glob` is visible. The ring holds one
session's calls. A subagent's calls land in it beside the parent's with no
reader field, so across a parallel dispatch a caller cannot tell which reader
made the call. Reported by Ants Terminal 2026-11-12 (ANTS-4937); the
per-session half re-checked that day: a fresh session's `mcp_trace` starts at
its own first call. **Lanes sent one at a time can be attributed**: note the
newest record id before each lane, then read `mcp_trace` with `since` set to
it once the lane returns. **With a
single reader out there is nothing to attribute and the check IS available** —
one reader, one caller, so an `arg_keys` hit is that reader's. Stated
2026-09-21: the paragraph had told a one-lane caller a check was unavailable
when it was not.

## Vector 1 is predictable, and no re-run removes it

**Measured across five `review-skill` runs, 2026-09-02 and 2026-09-03
(CFG-0295): contaminated verdicts land on exactly the sections the global
`CLAUDE.md` describes by name.** Lanes reading `references/` files that file
never mentions reported none at all, and said so unprompted. The affected
population is therefore knowable BEFORE dispatch — read what the always-loaded
inputs say about this subject, and expect those verdicts back unjudged.
**Which inputs: every `CLAUDE.md` that will reach the reader — the project's,
any drive-level one, and the global — plus the auto-memory index. The measured
case was a PROJECT file, not the global one.** A caller that read one of them
has predicted part of the population and should say which part.

**A re-run does not fix it.** Every lane on this machine arrives holding that
file and no dispatch-side suppression exists. Two things change it, and
neither is another lane: a subject the file does not discuss, or cutting what
it says about this one. The cut was made once (CFG-0297) and narrows the
population rather than emptying it.

**It is a permanent limit on coverage, not a task.** A caller that files the
population as dischargeable work is claiming a future dispatch can buy
freshness the paragraph above says it cannot.

**So a caller records it once and stops refiling it.** *(Declared housekeeping:
this half is about a caller's own tracker. Remove it and no dispatch claims any
more freshness than it bought.)* Four items were filed as though it were work —
CFG-0291, CFG-0292, CFG-0293 and CFG-0296, each carrying a second population no
lane could ever discharge.

## Two disclosures, and neither removes anything

**The reader's FIRST instruction is: state what was already in your context
before you started.** Not a reporting requirement at the end — the first thing
asked, before the work. Measured 2026-08-19: asked that way, both readers
answered honestly and specifically, the second naming all four vectors without
being handed the list.

**Its COMPLETENESS is self-reported and unchecked.** A reader who names two
vectors and says nothing of the other two produces a report indistinguishable
from a full one. The measurement above is about the rule's yield, not about
whether a thin answer can be spotted.

**It removes no contamination. It turns an invisible leak into a disclosed
one**, which is the difference between a read you can weigh and one you
cannot. On the run before it existed the disclosure came anyway, and that was
luck.

**Then a second: what it was tempted to open and did not.** It is the only
signal a caller gets on how close the read came to the prohibition, which is
why it bears on freshness rather than only on the packet. It also makes an
under-specified candidate set visible: without it a wrong answer caused by the
wrong file list is indistinguishable from one caused by the subject.

**Compliance cannot be confirmed; breach sometimes can.** The reader's own
account is self-reported, and asking what it was tempted to open is another
self-report. But a quotation check runs in one direction: it never proves the
reader stayed out of a forbidden file. **So run it** — the confirmation is
unavailable, the refutation sometimes is not.

**Scope: it does not fire on text the reader could reach without opening
anything.** An always-loaded file, the prompt the reader runs under, and a
search result are all routes the vectors above establish, so a quotation
reachable through one of them is UNATTRIBUTED rather than a breach — the same
gap § The fourth is the caller's fault records on the tooling side. What the
check refutes is a quotation reachable only by opening the file.
**The prohibition stays**: a reader that
peeked answers as an insider, which is the failure the dispatch exists to
prevent. And obedience is not the whole question — vector 4 is the
prohibition being held and the forbidden text arriving regardless.

## What a caller owes its report

**Say what the dispatch did not remove.** A skill that names its vectors and
then reports a clean read is claiming the freshness it just documented losing.
Counting a refusal to open the source as cleanliness is the specific error
measured in 2026-08-21's run.

**Scope: a claim made in a REPORT about a read that has happened, never a
dispatch's own shorthand.** *"You have no context on this project's history"*
in a brief is an instruction to the reader and is not this rule's subject. The
rule fires where a caller states, after the fact, that a read was cold.

**Name the fix-then-verify case whenever it applies.** A run that dispatched
against a subject it had recently committed to says so in its report, and says
what those commit subjects named. Vector 3 establishes that the lane arrived
holding them; what this adds is that the caller knows *which* defect classes
were on offer and the reader does not. **Without the line, a primed read and a
clean one are the same artefact.**

**It fires on fix-commits to the SUBJECT that appear in the snapshot the reader
receives, whoever made them.** The harm is what the reader holds, not who
authored it: a commit by the user or another session primes a lane identically,
and the caller can read the snapshot just as well. It does not fire on unrelated
commits in the same repository — vector 3's standing disclosure covers those.

**What a disclosure changes, since it removes nothing.** A verdict resting on
something the reader arrived holding is no verdict: report that one as
unjudged rather than as passed. A finding is different **where the caller
checks it against the subject before anyone acts on it** — injected text
cannot survive that as a false finding. **So contamination degrades COVERAGE,
not accuracy**, and what a caller loses is its clean verdicts rather than its
findings.

**That accuracy half is conditional, and nothing here verifies the
condition.** A caller reading a reader's answer straight into a verdict has not
run the check the sentence assumes, and for that caller injected text does
survive. Recorded rather than fixed: whether a given dispatch re-checks is the
caller's own procedure, not this file's.

## Callers

Caller list: `workspace_search` with `caller_cwd` at `<pack>/`,
`pattern` `cold-reader-contamination`, `files_only:true` (verified
2026-09-21) is the
caller list — **both directories**, since `agents/review-lane.md` is a caller
and lives outside `skills/`. A count here would go stale, and
`quotation-check.md` records one that did.

**Declared housekeeping.** It answers who is affected when this file changes,
not what a dispatch may claim.
