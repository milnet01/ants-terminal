<!-- ants-spec-format: 1 -->
# Spec- and plan-authoring standard — v1

**Status:** v1 (2026-07-27).

**Rule history: [`docs/history/spec-format.md`](../docs/history/spec-format.md).**

**Purpose: so that an implementer building from this document never has to
invent a required behaviour, and can prove afterwards that they built the
right thing.**

Every rule here traces to that sentence. A spec is the implementation
contract for one roadmap item: what must be true when it ships, and how
each claim is proven. A **plan** is the ordered build steps for that same
item. They are separate files because
they answer different questions and go stale at different rates — a
contract outlives the steps that satisfied it.

This standard is the generalised form of the format the mature projects
converged on independently (`<project>/docs/standards/specs.md`,
`<project>/docs/standards/documentation.md` §4–§7). It exists so authors stop
reverse-engineering the format from old specs, and so specs stay parseable
by the `spec_query` MCP verb (§7).

**There is one copy of THIS file.** It lives at
`<pack>/standards/spec-format.md` and every project on this machine reads it
in place. **A project may still own a spec standard of its own** —
`standards/README.md` § The three cases calls that correct. What is forbidden is a second copy of this
document — **with one sanctioned exception**: a public repository that cannot
cite a path inside a private home directory may carry a verbatim MIRROR,
marked as one, on `standards/README.md` § The public-repo mirror's four
conditions. Ants Terminal carries exactly that, and its own hook refuses a
commit whose mirror has drifted. Nothing scaffolds a copy into
a project; a project that differs in part writes its deltas at
`docs/standards/spec-format-overrides.md`, and one whose deltas outgrow that
is `standards/README.md` case 3. `write-spec` reads the overrides file and applies
its deltas when drafting; `spec_lint` does not, and §3 names the eight paths it
searches instead — four filenames, project-local then under `<pack>/`. So
an override to §3's required-section list changes what gets drafted and not
what gets checked.

Until 2026-08-08 each project carried a full copy that took precedence, with
this file as fallback. The copies were meant to stay verbatim, nothing checked
that they did, and they forked. A full
`docs/standards/spec-format.md` in a project is a pre-change fork, the
sanctioned mirror above, or a spec standard the project owns. **Check before
touching it**: the mirror markers mark the mirror, and `standards/README.md`
case 3's test marks an owned standard. Only a fork has its genuine deltas
extracted into an overrides file; dismantling either of the others is the
error this paragraph would otherwise cause.
`<author-machine>/docs/decisions/ADR-0001-documentation-families.md` carries the
reasoning.

---

## 0. How to use this — you should rarely read past here

**Look this up; do not read it through.** It is long by design, and reading
it end to end before writing a spec is how variance gets in. (*Reference* here
is the reading habit, not `documentation.md` §1's document kind — this file is
a standard.) Three tiers, and most work
only touches the first:

1. **Run `write-spec`.** It resolves the id, copies the skeleton (§9),
   runs the deterministic gate, and drives the review loop. Nothing to
   remember and nothing to choose.
2. **Before you commit, walk the ten-item checklist below.** These are the
   judgment calls no script can make. Ten lines, not the whole file.
3. **Read a numbered section only when a check fires** and you want to know
   why the rule exists. **Where a rule names the defect its absence shipped,
   that provenance is in the section** — §3.7's five rules are the fullest
   case. Many rules carry none, and an absent one is not evidence the rule is
   unearned.

### Before you commit — the ten

The gate catches everything countable. These are the judgement calls it
cannot — **not a complete list of what nothing checks.** § What checks this
owns that, and its `nothing` rows include the trust-boundary invariant (§5.5)
and *Resource cost* (§4), neither of which is an
item below. Read the table when you want the residue; walk the ten when you
want the calls.

1. Does every invariant name **what input breaks it** — honestly? (§3.7)
2. Could any invariant pass on **every possible input**? Then it is a
   tautology, not a contract. (§3.7)
3. Does any test claim to prove **more than it exercises**? (§3.9)
4. Is every fact stated in exactly **one** place? (§5.2)
5. Was every cited symbol, constant and behaviour **actually looked at**,
   not recalled? (§5.1)
6. Are the **preference calls** recorded, with who made them? (§3.5)
7. Does each rejected alternative carry **why** it lost? (§3.10)
8. Does the **What checks this** table say `nothing` where that is the
   truth, rather than naming a catcher that does not really catch it?
   (§3.12)
9. Given `spec_lint`'s `line_count`, **is the split worth it**? (§5.4)
   **Asked before the first review loop, not here** — §5.4 says splitting at
   the cap wastes every loop that ran. This item is the reminder that the
   call was owed, not the moment it is made.
10. Does every plan step have an **observable** verification? (§8)

### The one number that matters

Take the **share** of rows in your **What checks this** table (§3.12) that
say `nothing` **or `Partial:`** — `documentation.md` §2.9 owns the counting
rule and includes both, on the strength of a `Partial:` row's uncovered half.
Counting `nothing` alone lets a row be converted to a `Partial:` by naming
any partial catcher, and the share falls with no coverage gained. That is the
surface where mistakes can still get through — this process's honest error
budget. When a reviewer or a human catches the
same class twice, convert that row into a mechanical check (§5.7) and the
share drops. A process getting genuinely more reproducible is a process
where that share falls over time; nothing else is evidence.

**The share, not the count** — § What checks this owns why, and
`documentation.md` §2.9 owns the budget itself.

---

## 1. When a spec is required

Write a spec when **getting it wrong is expensive to undo**. Any one of
these is enough:

- **A contract something else binds to** — a file format, an API, a config
  key, a database column, a security boundary, or a CLI flag other tooling
  already scripts against. **The headline governs, not the examples**: a new
  flag nothing yet binds to is the skip case below.
- **Three or more subsystems** are touched. Subsystems, not files: a
  four-file change inside one subsystem is not a spec.
- **A real design choice** — two defensible designs with different
  consequences. The spec is where the choice gets made and recorded.
- **Hard to reverse** — data migrations, a new on-disk shape, anything
  users build habits around.
- **Edge cases nobody can hold in their head** — concurrency, partial
  failure, retries, empty input.

Skip the spec and just build it when the work is **one subsystem, obvious
in shape, and cheap to redo**: a bug fix, a new button, a display change, a
new case in an existing switch, a new flag on an existing command, a typo,
a dependency bump. The roadmap bullet plus `write-code` is the whole
contract, and code review catches what a spec would have.

**If the work has reached a second subsystem and is still spreading, stop and
write the spec.** Subsystems, not files, for the reason the trigger list gives
— a four-file change inside one subsystem is still not a spec. That is the
correction for a trigger call that went the wrong way,
and it is cheaper than finishing it wrong.

**There is deliberately no "when unsure, write the spec" here.** That
instruction stood until 2026-08-08 and biased every judgement call toward a
document *plus its full `review-contract` gate* — and since a spec is written for
a large share of features, that gate is the dominant cost of this whole
system. The escape hatch above replaces it: bias toward building, correct
cheaply when the call was wrong. `<author-machine>/docs/decisions/ADR-0001` in the config
repo carries the reasoning.

A test's own contract, wherever the project's pattern puts it, is the right
home for a single-invariant behaviour. **What belongs in `docs/specs/` is the
trigger list above, not a subsystem count** — a one-subsystem on-disk format
change fires two triggers and is a spec. **The home used to be pinned to
`tests/features/<name>/spec.md` and was widened on 2026-09-06 (CFG-0306)**,
`write-test`'s scope having reached past that directory long before.

## 2. Files and naming

```
docs/specs/<ID>-<topic>.md    the contract
docs/plans/<ID>-<topic>.md    the build steps
```

- `<ID>` is the stable roadmap id, **spelled exactly as its project
  spells it.** `<PREFIX>-NNNN` is the common shape, not the only legal
  one: `roadmap-format.md` §3.5.1 deliberately admits `CL-9`,
  `PASS-3-1`, caller-pinned ids and a prefix containing an underscore,
  and says a checker built from it must not reject them. Copy the id
  rather than transliterating it. **`spec_query` is narrower than that set,
  and its two constraints differ.**
  Its id validator takes three shapes — a letter-led prefix with `-<digits>`,
  a `phase_<NN>_<topic>` id, or a numeric-led one — while its TITLE regex
  takes the letter-led shape alone. So `CL-9` and `PASS-3-1` route and parse;
  a caller-pinned `Ts20-SP6` refuses `bad_id`; and a `phase_22_threading` or
  `17-emission-model` id routes but yields an empty title. On a stable-prefix
  project the spec is still authored with
  the roadmap's id; what it loses is verb routing, and that is the tool's gap
  rather than the author's breach — a filename that reshapes the id no
  longer contains the string anyone would search for. `<topic>` is two to
  four kebab-case words. Both are needed: the id links to the roadmap and
  is what `spec_query` routes on, the topic makes a directory listing
  readable.
- One spec per roadmap item, and cross-cutting work gets one spec per id,
  cross-referenced in the header. **There is no umbrella form**: the filename
  rule, § 3.1's H1 and `spec_query`'s routing all take a single id, and § 3.2's
  header has no slot for a list of them, so an umbrella spec leaves every id
  but one unroutable.
- A plan is optional for small items and mandatory once the build order
  matters (a migration, a change that must land in a specific sequence, or
  anything a second person will execute).

## 3. Required spec structure

In this order. Skip a section only when it would be empty, and **say so**
rather than leaving a bare heading — an omitted section reads as an
oversight, an explicit "none" reads as a decision.

**Sections 1–12 are required, always present, and always carry those
numbers.** § 4's optional sections are appended *after* them, numbered
from 13, in whatever order reads best. That is not tidiness: a required
section's number is part of its identity, so an optional section sitting
inside the numbered run would shift every heading after it and make the
list below unmatchable. An optional section that does not apply is
simply absent — the "say `none`" rule above governs sections 1–12 only.

<!-- required-sections -->
```
## 1. Goal
## 2. Problem
## 3. Scope decisions (agreed with the user)
## 4. Design
## 5. Invariants
## 6. Failure modes
## 7. Tests
## 8. Alternatives considered (and rejected)
## 9. Out of scope
## 10. What checks this
## 11. Cross-doc impact
## 12. Cold-eyes loop log
```

**`Cold-eyes` in that last heading is a retained legacy name, kept on
purpose — do not "tidy" it.** `/cold-eyes` was replaced by
`review-contract` on 2026-08-12 and this name was deliberately not
renamed with it. The reasoning, the measured cost and the conditions
that would reopen the decision are in
`../docs/specs/CFG-0052-cold-eyes-name-retention.md`; the short version
is that the five `cold_eyes_*` MCP verbs are not this repository's to
rename, so a migration would touch 284 documents in 14 repositories — plus a
fifteenth reached only through fold-in headings — and would still leave the
name in the tool surface.

**That block is read by machine, not by you** — `spec_lint`'s
`missing_section` check takes its list from it verbatim. It exists
because the check is skipped entirely when no such block is found
(`sections_checked:false`), and a check against a *guessed* list would
fire on every conforming spec. Edit it in the same commit as any change
to the headings above, or the check starts reporting a structure nobody
uses.

**Where the check reads it from**, in order: `docs/standards/specs.md`,
`docs/standards/spec-format.md`, `standards/specs.md`,
`standards/spec-format.md` — then those same four again under the global
root, whose hits `sections_source` prefixes `~global/`. **A project's OWN
standard is tried before the mirrored global one within each layout**
(ANTS-4895, 2026-09-06); the earlier order put the `spec-format.md` name
first and defeated § 3's intent wherever a project keeps a verbatim mirror
of this standard beside its own — the mirror carries a required-sections
block, resolution stops at the first block found, and the project's own list
was never read.

**The un-prefixed pair is how a repository that *is* a standards set checks
its own specs**, and this repository resolves to `standards/spec-format.md`,
re-verified 2026-09-06 after the reorder by linting a fixture:
`sections_source: "standards/spec-format.md"`. It ships no
`standards/specs.md`, so the new first candidate misses and the outcome is
unchanged. **The global tier is skipped outright where the project root IS
the global root**, which is this repository's case. **A project-local file is
used only if it carries a block**; one without falls through to this file's.

**What it does NOT mean is that this block is enforced on everyone else.**
`check-doc-facts`' `sections` entry tells a caller that a `~global/`
`sections_source` means the project adopted no format standard, so the
findings are dropped — and a project conforming to this file's own one-copy
rule resolves there by construction. The prefix cannot tell *adopted the
global standard* from *never adopted one*. So the block governs what
`write-spec` drafts, and is mechanically checked only where a project-local
file carries a block — the project's own standard, or the public-repo mirror. Filed as CFG-0322.

### 3.1 Title

```
# <ID> — <short imperative title>
```

`<ID>` is §2's — the roadmap id spelled exactly as its project spells it,
which is not always `<PREFIX>-NNNN`. One line; this is what `spec_query`
returns as `title`. Backtick code identifiers.

### 3.2 Header block

Bold key-values immediately under the H1:

```
**Status:** spec draft (YYYY-MM-DD).
**Kind:** implement.
**Source:** ROADMAP <ID> (<provenance>).
```

- **Status** (required, parsed) — `spec draft (DATE)` → `accepted (DATE)` →
  `shipped X.Y.Z (DATE)`. The Status line names the **current state only**.
  Loop history belongs in the loop log (§6), never here — a Status line
  carrying history is a field with two jobs.
- **Kind** (required, parsed) — same taxonomy as the roadmap `Kind:` field.
- **Source** (required) — provenance: the roadmap id plus where the ask came
  from (`user-request-DATE`, `code-quality-review-DATE lane-N`, an incident, a
  dependency surfaced while sizing another item).
- **Relationship lines** where they apply: `**Blocker for:**`,
  `**Blocked by:**`, `**Pairs with:**`, `**Supersedes:** /
  **Superseded by:**`. The dependency graph belongs in the docs, not in
  someone's memory.

### 3.3 Goal

One paragraph: what is true after this ships that is not true now.

### 3.4 Problem

What is broken or missing, and why it matters *now*. Ground every claim
about current behaviour in a **symbol** reference (`src/foo.cpp::bar()`),
verified against live source — never a line number (§5.1). Number the
consequences when there is more than one, so the invariants in §3.7 trace
back to them.

### 3.5 Scope decisions (agreed with the user)

The choices that were preference rather than deduction, and who made them.
The heading is a fixed section name; each entry names who made that choice,
the user or not.
This is the section that stops the same argument being had twice. A design
fork resolved in conversation and recorded nowhere gets re-opened.

### 3.6 Design

The mechanism, broken into `### N.1`, `### N.2`… subsections by concern.
Conventions:

- Show new types, function signatures, schemas and wire formats as fenced
  blocks in the project's current idiom (per `coding.md`) — never as prose
  narrating them.
- Name the **exact** files, functions, libraries and config keys you will
  add or touch. "A helper in the cache layer" is not a contract;
  `src/auditcache.cpp` joining `audit_lib` is.
- Pseudocode is fine for an algorithm prose would obscure.

### 3.7 Invariants

Numbered, independently testable contracts. Bullet form:

```
- **INV-1** — <one testable claim>. *Test:* <test surface> → <expected result>.
  *Breaks when:* <the concrete input or state that makes this fail>.
```

**The arrow is conditional.** Where the test surface is a manual recipe or a
test-file path there is nothing to run, so drop the arrow rather than
inventing an output for it — the rule below asks for an expected result of a
*command*, and the skeleton says the same.

**Any other form parses to no invariants.** Where a line in the section
opens with an `INV-` id, `spec_lint` reports `invariants_unparsed`, and
`invariants_found` is 0. A section that only cites another spec's
invariant reads clean, so there `invariants_found` of zero is the alarm.

Five rules, each of which exists because its absence shipped a defect:

- **Every invariant names its test surface.** An invariant with no test is
  a wish, not a contract. A spec that ships with an untested invariant is
  incomplete — that is the definition, not an opinion.
- **A `*Test:*` that is a command states what it should output.** The
  command is the test surface; the expected result is what turns running it
  into a comparison rather than a judgement — and a clause with nothing to
  compare against is one that can only be read. The result sits on the
  *Test:* clause itself, after the arrow: `spec_lint` reads the whole
  paragraph as the test surface, so a missing result there takes the
  *Breaks when:* line as its result and draws no finding (reproduced by Ants
  Terminal 2026-10-16; ANTS-5758 will fix the read). Three of the eight
  invariants in the first spec to adopt this standard shipped with clauses
  that failed or could not run: one cited a section that did not exist, one
  returned six files where it claimed five, one was a tautology over a
  gitignored path. All three die in seconds when the clause is executed;
  reading them caught none. `write-spec` Step 3 (its
  `references/writing-the-spec.md`) owns *when* to run it.
- **Every invariant names what breaks it.** State the concrete input or
  state that makes the assertion fail. If the honest answer is *nothing
  can*, the invariant is not a contract — it is a tautology, and you have
  just found a defect for free. This rule exists because a financial-import
  checksum of the form `opening + Σ(deltas) == closing` shipped into a spec
  and reached cold review: it is a telescoping identity, true for any
  input, and could never have failed. Asking "what breaks this?" catches
  that class at authoring time; asking "is it testable?" does not, because
  a tautology is trivially testable.
- **State it so it can fail.** "Handles errors gracefully" cannot fail a
  test. "A failed step is recorded, emits a plain-English hint, and the run
  continues to the next step" can.
- **Never renumber.** `INV-N` ids are stable handles cited from CHANGELOG,
  CLAUDE.md and sibling specs. If an invariant dies, mark it withdrawn
  **in place, with the version it went and why** — `- **INV-4** —
  *withdrawn — 1.4.0: the grid no longer caches rows.* <original claim>` —
  keeping the id and its text so a citation elsewhere still resolves. If
  it changes, add a new one or annotate the old (`INV-7 amended by
  <ID>`). Never reflow the list. **The dash after
  `withdrawn` must be an EM DASH (U+2014), and that is what is
  load-bearing** — the exemption is a literal match on that character, so a
  hyphen draws the same false finding the wrong spelling does. `spec_lint`
  exempts a tombstone spelled `*withdrawn — …*` and reports
  `*withdrawn 1.4.0: …*` as
  `invariant_no_test`, in the bucket a caller acts on without re-verifying.
  Measured 2026-08-17 against a six-form fixture. CFG-0108 added the version
  slot in the spelling the linter rejects, so every correctly withdrawn
  invariant drew a false finding for three days.

The GFM table form (`| INV-1 | claim | test surface |`) also parses, **but it
has no column for *Breaks when:*, so an invariant written in it does not
satisfy the third rule above.** The bullet form is the default — it is what
`spec_log op:append_inv` writes, less the *Breaks when:* clause, which is added
by hand,
so a table guarantees mixed formatting the first time anything appends
programmatically.

### 3.8 Failure modes

What happens when each assumption breaks. A design that only describes the
happy path has not been designed.

### 3.9 Tests

Which test locks which invariant, and where it lives: the test directory,
the label, and — per the project's test convention — the requirement to
**verify each test fails against pre-fix code** before the fix is restored.
Give the manual recipe as a subsection where a leg cannot be automated.

Do not claim a test proves more than it exercises. A build-smoke leg that
never loads an icon does not prove icon loading, and a Definition of Done
saying it does is a false contract.

### 3.10 Alternatives considered (and rejected)

Each with the reason it lost. A rejected option with no recorded reason
gets re-proposed in six months.

### 3.11 Out of scope

Deliberately, each line pointing at the follow-up roadmap id that carries
it — so absence reads as a decision rather than an oversight.

**Where no such item exists yet, say so on the line rather than inventing an
id.** `write-spec` is forbidden from filing roadmap items and is not granted
the verb, so a genuinely new deferral has nothing to point at during a run. A
line reading *"deferred; not yet queued"* still distinguishes a decision from
an oversight, which is the whole point; a placeholder id is a false pointer,
and a wrong pointer is worse than a missing one.

### 3.12 What checks this

One table: each rule or contract this spec sets, and what catches a breach.
**`documentation.md` §2.9 owns the table's rules** — the cell forms, which
rules are owed a row, and why a wrong row is worse than a missing one. Read
it there; restating them here is the copy §2.1 forbids.

| Rule | What catches a breach |
|------|----------------------|
| INV-1 | `tests/features/foo/test_foo.py::test_bar` |
| INV-4 | **nothing** — needs a GUI harness; tracked by `<PREFIX>-NNNN` |

One spec-side specific, and it is the only rule this section states:
rows are keyed by `INV-N`, or by a section number for a non-invariant rule.
§2.9 owns everything else, the numbering included.

### 3.13 Cross-doc impact

Which other documents change in the same release — CLAUDE.md module map,
CHANGELOG, README, sibling specs.

## 4. Recommended sections

**Appended after § 3's twelve, numbered from 13**, in whatever order
reads best — never interleaved, for the reason § 3 gives. One that does
not apply is deleted outright rather than carrying a `none`, **and the
survivors close the gap** — the appended run is contiguous from 13. The
skeleton ships all three pre-numbered, so deleting one means renumbering
what follows it.

Add when they carry weight — **except *Resource cost*, which is conditionally
required rather than recommended, and says so in its own bullet:**

- **Resource cost** — required for any feature that holds state or adds a
  build target. State the memory budget and eviction policy at design
  time: no unbounded growth ships without a named cap. Note new external
  dependencies (prefer none).
- **Migration / compatibility** — for changes to an existing on-disk
  format, schema, or public contract: how old data and callers are handled.
- **Open questions** — unresolved forks, so a reviewer knows where
  judgment is still needed.

## 5. Conventions

### 5.1 Grounding

Two rules apply and they have different homes. `documentation.md` §2.3 owns
citing by symbol rather than by line number; **§2.2 owns backing a claim with
a read against current source**, along with the four authoring rules that
follow from it — a quotation names its source in the same sentence, a pointer
you write is one you just opened, a negative claim is a search you ran, and a
new value lists what already constrains its set.

The spec-side stakes, which is why it leads this section: a spec built on
an unverified assumption is found wrong on a later pass and forces a
rewrite of everything downstream. Two real examples from this corpus — a
function documented as returning one token, in a section headed *"Verified
API basis"*, that returned another; and a test seam described across
several paragraphs that did not exist at all. Both were written from
memory. Both cost a review pass that a symbol lookup would have saved.

### 5.2 One thing, one name

`documentation.md` §2.1 owns this rule. It is the single largest driver of
review cost, so it is restated here as a pointer and nothing more — a
second copy of the one-copy rule would be its own counterexample.

Spec-side application: when a review's findings are mostly "§A and §B
disagree", delete N−1 and leave a pointer rather than reconciling the
copies. `review-contract` Phase 4 (`references/fix.md`) explains why that shortens the whole run.

### 5.3 Brevity

`documentation.md` §2.8 owns this: length is a symptom worth investigating,
not a defect in itself. It applies to a spec unchanged — the spec is
subject to the same shortest-correct-form discipline as the code it
specifies. **An authoring obligation, never a review question**
(`documentation.md` §9.4).

### 5.4 Size gate — split before reviewing

Before the first review pass, size the spec honestly. The review is
designed to converge in a handful of loops and carries a hard cap —
`review-contract` owns both numbers, so read them there rather than from a
figure copied into here. **Split before the first loop, never at the cap.**
A spec you can already see needing more loops than the cap allows is larger
than the review's design point. Reaching the cap is a different event and a
normal one: the skill files the tail and the spec ships, because the build
is a better next reviewer than another cold read — `review-contract` routes a
spec to implementation at the cap and never to a split, so **nothing splits a
spec after the loops begin.**

**`write-spec` Step 4 (its `references/writing-the-spec.md`) makes the
pre-loop call.** It is the only actor holding
the spec before dispatch. And `review-contract` § At the cap routes an
oversized spec to implementation rather than to a split, so the gate has said
in writing that it will not make this call.

**Scope: the call before dispatch, and nothing at the cap.** What a capped run
does with its tail is `review-contract` § At the cap's.

Settled 2026-09-08 (CFG-0323). Until then this section recorded the ownership
as unsettled, and an oversized spec could reach the loops with nobody having
owned the decision.

**`spec_lint` reports it as `line_count`; no check judges it.** The `size`
check that did was dropped on 2026-08-10 and nothing replaced it.

The evidence for splitting is real, and it lives in that check's drop
record — `skills/check-doc-facts/references/checks.md` § What was dropped,
and why.
Two specs over 1000 lines took nine and eleven loops. A large share of the
later ones went on defects that earlier fixes had introduced. If your spec
is in that territory, split it along the seams in §3.6 and give each part
its own id — splitting before the first review is cheap; splitting at loop
eight means eight loops were wasted.

### 5.5 Security boundaries

If the work crosses a trust boundary (network, filesystem, user input,
model output, IPC), the spec states the boundary and the defence as an
invariant. Re-state the existing defences the design must preserve — path
validation, secret redaction, scheme allowlists — rather than silently
relying on them.

### 5.6 Layman line

**Required — always, not only where the work is user-visible.** One sentence
in plain language saying what this changes for someone using the software.
Same requirement and same reasoning as the roadmap bullet's `Layman:`
(`roadmap-format.md` §3.5).

**It goes after the §3.2 header block, as prose, with a blank line before
it.** Never as a bold key-value — a `**Layman:**` line inside the header block
is harvested as a header field rather than read as prose. **The blank line is
the load-bearing part**: the parser accumulates continuation lines into the
preceding field's value until a blank line, a new `**Name:**` marker or a
heading, so a prose layman line written straight under `**Source:**` is
silently absorbed into it. `spec_lint`'s `header_layman_absorbed` reports a
line starting with *Layman* in that position.

Two reasons, and the second is the one that earns it. A non-technical
reader needs a way in — but more usefully, **a change that cannot be
described in one plain sentence is usually two changes, or one nobody has
thought through yet.** Struggling to write the line is a finding about the
spec, arriving before the review rather than during it.

A spec with no user-visible effect at all says so in that line, rather
than omitting it — "no user-visible change; this is internal to X" is
information, and its absence is indistinguishable from an oversight.

### 5.7 Escalation — the same class twice becomes a check

When a reviewer or a human catches the same *class* of defect twice, it
stops being a review finding and becomes a mechanical check, added to
`check-doc-facts`'s `references/checks.md`. **That file can only be edited
from a `<pack>/` session** — the config lock blocks a write to `skills/`
from anywhere else, and this escalation is triggered while reviewing a
project's spec. So from a project session the deliverable is a filed item
naming the class, not the edit.

The general rule, and the cheapest-first table of catchers it rests on,
live in `documentation.md` §9.3 — this section is the spec-side pointer at
it, not a second copy.

### 5.8 Do not state the table's count — compute it

The *What checks this* count (§3.12) was wrong in three consecutive review
loops — in this standard, and in the first spec to adopt it. Not bad luck: a
hand-maintained number nobody recomputes is a number that drifts, and the
failure is invisible because a wrong count reads exactly like a right one.

**So a stated count is itself the finding.** `check-doc-facts`'
`what-checks-this` flags a written-down number rather than verifying it, and
`documentation.md` §2.3 bans a census count outright. Carry the command
instead, as § What checks this does. Two sibling sub-checks run with it: every
cell takes one of `documentation.md` §2.9's cell forms
without blurring them, and every cell naming a thing that exists — a skill,
a hook, a command, a verb — resolves.

**Nothing checks a sub-check name inside `check-doc-facts` against the
catalogue.** That requirement was written and removed on 2026-08-11, for
flagging nearly every live cell in `coding.md` and `commits.md`. Check those
names by eye; an invented catcher is the defect the table exists to prevent.

The general lesson, which is §5.7's: a compliance artifact that is itself
unverifiable is a wish wearing a table's clothes.

## 6. Review gate

A new spec that would be expensive to build wrong runs through
`review-contract` before implementation, looped until it converges **or reaches
the skill's cap — both are clean exits** (§5.4). **`CLAUDE.md` rule 14 owns when
that fires.** This section states what a run must produce, never when one is
owed.
**A test's own contract is excluded**, by that same rule, which owns the
gate's scope: it is a single-behaviour contract beside its test rather than a
multi-file design document, and a self-read is sufficient.
The skill owns the procedure — the four questions its lanes
answer, the per-loop Q tally, the definition of convergence, and the
post-fix blast-radius check.
**This standard does not restate those rules** (§5.2); read the skill.

`documentation.md` §9.1 owns the loop-log requirements and they apply to a
spec unchanged. **Read them there rather than from a list here** — one that
enumerated them went stale the moment §9.1 gained a third, and the missing
one was *a landed row is never edited*, which this standard's own skeleton
already carries.

Two spec-side specifics.

**The rows live outside the spec**, in
`docs/reviews/<ID>-<topic>-loop-log.md` — §2's spec filename plus `-loop-log`.
§12 keeps its heading and a one-line pointer; §9.1 owns that arrangement,
and what is spec-side is that it is not optional here. `spec_lint`'s
`missing_section` is what still requires the heading.

**The record is a `## Cold-eyes loop log` heading above a table headed
`Loop | Date | Lanes | Q1 | Q2 | Q3 | Q4 | Outcome`.** `write-spec` creates it
with the document — the spec's record, and the plan's under `--plan` — so the
pointer is a live link from the start. Both halves bind:
`spec_log op:append_loop` locates the table by that heading. **Without it the
verb refuses rather than degrading**: `unrecognised_format` where the file
holds a markdown table, `bad_args` where `cells` was supplied with no log to
infer columns from. Only a file with neither takes the bullet path, and that
branch writes the heading itself. It then compares the NUMBER of `cells`
against the header's column count. Pass the record's
`path`.

## 7. Machine-readability

`spec_query` parses a spec into
`{id, title, status, kind, invariants:[{id, body, test_surface?}]}`. To stay
parseable, keep the H1 as `# <ID> — title` and put `**Status:**` and
`**Kind:**` in the header block — everything above the first `## ` heading.
**Order within that block does not matter**: the parser scans every line of it
for `**<name>:**` in any order. What does matter is the blank-line field
boundary §5.6 owns.

**The `<PREFIX>-NNNN` shape is not a parse requirement.** A spec headed
`# CL-9 — id shape probe` returns its title, status, kind and invariants
intact; verified 2026-08-17 by running `spec_query` against one.

**The invariant list's shape is a convention, not a parse requirement.**
`spec_query` reads the bullet form `- **INV-N** — body` and the GFM table
form alike; §3.7 owns why the bullet form is nonetheless the default.

Where `spec_query` is available (it is an Ants MCP verb, so not every
project has it), `check-doc-facts`'s `structure` check runs it against the draft and reports a spec
whose invariants fail to parse. Nothing checks the title, Status or Kind on
its own. Without the MCP this
rule has no mechanical catcher — the format still applies, but nothing
enforces it.

## 8. Plan format

A plan is deliberately thin: ordered steps, each with its verification.
Skeleton at [`skeletons/plan-skeleton.md`](skeletons/plan-skeleton.md).

A plan gets no automatic review. One the user asks for keeps its loop log as
§6 says. Its record is
`docs/reviews/<ID>-<topic>-plan-loop-log.md`, since §2 gives a plan and its
spec the same stem; the skeleton carries the heading and the pointer.

Rules:

- **Every step has a verification.** A step whose completion cannot be
  observed is a step nobody can tell you finished.
- **No design rationale** — it lives in the spec. `documentation.md` §3.2
  owns this rule and says why.
- **Steps cite the invariants they satisfy** where the mapping is not
  obvious.
- **Status** uses the plan's own vocabulary — `not started` / `in progress` /
  `done (DATE)` — not the spec lifecycle in §3.2. A plan is disposable: once
  the work ships it is history, while the spec stays.
- The whole-item check goes under **Definition of done**, the same term §3.9
  uses. One name per concept.

## 9. Skeletons

`write-spec` copies the spec and plan skeletons from `skeletons/`; there is
no second copy embedded here, because a skeleton in two places is two
skeletons (§5.2). That directory also holds the standard skeleton, which
`CLAUDE.md` 14a routes a new standard through and which this document does
not own.

| File | For |
|------|-----|
| [`spec-skeleton.md`](skeletons/spec-skeleton.md) | a new spec — every section pre-numbered, with the authoring prompt inline as a comment |
| [`plan-skeleton.md`](skeletons/plan-skeleton.md) | a new plan |

The prompts live **in** the skeleton so an author never needs this standard
open. That is deliberate: a rule you must remember to look up is a rule that
gets applied inconsistently.

**Numbering differs on purpose.** The skeleton numbers its sections from 1
(`## 1. Goal`); this standard describes them as §3.3, §3.4… because they are
nested inside §3 *Required spec structure*. A finished spec uses the
skeleton's numbering. When citing a rule *about* specs, cite this file's
§3.N; when citing a section *of* a spec, use that spec's own number.

**The mapping is a fixed offset of two: skeleton §N ↔ §3.(N+2), for N =
1 through 11.** §3.1 *Title* and §3.2 *Header block* have no numbered
skeleton section because neither is a `##` heading. The skeleton's §12
*Cold-eyes loop log* has no §3.N *subsection* either — its rules are §6's.
**§3's required list still requires the heading**, and the
`<!-- required-sections -->` block carries it.

It was **not** a fixed offset until 2026-08-10, because the skeleton
inserted *Resource cost* — a §4 recommended section — at its §10, so
everything after shifted by one more. That mismatch was documented here
rather than fixed, which made the required-section list unmatchable by
machine and left `spec_lint`'s `missing_section` check with nothing to
read. Resource cost is now §13, the first of the appended optional
sections, and §3's list is contiguous.

## What checks this

Unnumbered because this is a standard — see `documentation.md` §2.9.

| Rule | What catches a breach |
|------|----------------------|
| §3.1–3.2 title / Status / Kind shape, where the Ants MCP is present | **`Partial:`** `spec_lint` `header_field_empty` reports a header field with no value, `header_status_unknown` a Status outside the union of the spec and plan vocabularies, and `header_kind_unknown` a Kind outside the roadmap's. **Nothing** checks an empty title, a plan's word on a spec, or §3.2's current-state-only rule: `**Status:** accepted since loop 2` passes on its first word |
| §3.1–3.2 the same, where it is not | **nothing** — the format still applies, but no verb enforces it |
| §3.7 `INV-N` ids contiguous, no gaps | `spec_lint` `invariant_id_gap`, an id-sequence check that also runs on a spec carrying a tombstone, **as a candidate** — it cannot tell a withdrawn id from a lost one. In a spec conforming to §3.7 every candidate is a real defect, because §3.7 withdraws an invariant *in place* and so leaves no legitimate gap |
| §3.7 no `INV-N` id reused | **`Partial:`** `spec_log op:append_inv` refuses an id already present as a bullet, and `spec_lint` `duplicate_invariant` reports one written by hand in the invariants section. **Nothing** catches a duplicate elsewhere, such as a withdrawn id reused from a past revision |
| §3.7 every INV names a test surface | `check-doc-facts` `contract`, an invariant test-clause check |
| §3.7 a command `*Test:*` states its expected output | **`Partial:`** `check-doc-facts` `contract`, an invariant test-clause check, which produces a short list as a *candidate* — "is this clause a command?" is a heuristic. **A lane makes the call**, so the check narrows and decides nothing |
| §3.7 every INV names its breaking input — the clause is present | `check-doc-facts` `contract`, the same invariant test-clause check |
| §3.7 that clause being honest rather than decorative | **nothing mechanical** — a cold reader |
| §5.1 no `path:line` citations | see [documentation.md](documentation.md) § What checks this, which owns this rule and records its coverage as **`Partial:`** — a `path:line` whose file half resolves passes, and the prose form is caught by nothing. The check is `check-doc-facts` `paths`, a path-resolution check; this row named `links` until 2026-08-14, and `links` is the URL-and-link-target check (ROADMAP CFG-0098, CFG-0107) |
| §5.1 cited symbols exist | **`Partial:`** `check-doc-facts` `symbols`, a symbol-resolution check, produces the unresolved list; **defect-vs-forward-reference is a lane's judgement**, not the check's |
| §5.2 one fact, one place | **`Partial:`** [documentation.md](documentation.md) § What checks this owns this rule's coverage — §2.1 is its home — and records two mechanical catchers this cell used to deny: the `pre-commit` hook's survivor class for text deleted from one copy and surviving in another, and `check-doc-facts` `enumeration-parity` for two lists of one set inside a single document. **Nothing** catches two copies that never diverge, or a fact restated in different words |
| §5.4 size gate | **`Partial:`** `spec_lint` reports `line_count`, a size measurement. **Nothing** judges it — `size` was dropped 2026-08-10, and whether the split is worth it is a judgement |
| §6 every loop-log row has an outcome, and the tally balances | **`Partial:`** `check-doc-facts` `loop-log`, a loop-log integrity check. For a spec it reads the record under `docs/reviews/`, not the spec, whose §12 carries no table. **Pass that record explicitly** — the check defaults to `docs/`, but the same procedure says to exclude review run-state directories, and `docs/reviews/` holds both the records and a run's `RESUME.md`, so a runner obeying both skips it. **Nothing** compares a row written into the spec's own §12 against the record, which `documentation.md` § What checks this names as its uncovered half. **It does not check presence** — that is `spec_lint` `missing_section`, via §3's block |
| §6 the record carries the `## Cold-eyes loop log` heading and the eight-column header | **`Partial:`** `spec_log op:append_loop`, a row-shape check. It refuses `column_mismatch` when the number of `cells` differs from the header's column count — a count, not a match, so eight differently-named columns pass — `format_mismatch` when a table log is given no `cells`, and `unrecognised_format` when the heading is missing and the file holds a table. So a hand-made record in the shape §6 prescribes cannot silently accrue rows. **Nothing** catches the header's column NAMES, which the count check does not read |
| §3.12 every spec carries a What-checks-this table | **`Partial:`** `spec_lint` `missing_section`, the row below's check, catches a missing §10 heading — §3's block lists it, **and the row below says those findings are dropped for a project reading this standard in place, so for most projects this catcher does not fire at all**. **Nothing** checks that the section carries a table rather than prose |
| §3 all twelve required sections present, correctly numbered | **`Partial:`** `spec_lint` `missing_section`, a required-section presence check reading §3's `<!-- required-sections -->` block verbatim. `check-doc-facts` catalogues it as `sections`; they are one check, not two. **Its findings are DROPPED for a project that reads this standard in place** — that catalogue tells a caller a `~global/` `sections_source` means the project adopted no format standard, and a conforming project resolves there by construction, since this file allows no local copy but the sanctioned public-repo mirror. So the check covers only a project whose own standard or mirror carries a block. Filed as CFG-0322 |
| §3 that block still matching §3's own headings | **`Partial:`** `check-doc-facts` `enumeration-parity`, a two-list parity check added 2026-08-10, takes the in-document pair and returns a **candidate** — deciding two lists are the same set is judgement, which is its own stated bucket. The block against `skeletons/spec-skeleton.md` is `check-doc-facts` `sections`, whose second half diffs the block against §3's own headings and makes a skeleton-versus-standard disagreement its own finding, reported against the pair. This row said the check was not built, until 2026-08-17, and then handed that pair to `review-contract-set`, which does not own it |
| §3.9 a test claims no more than it exercises | **nothing mechanical** — a cold reader, and §0's checklist item 3 |
| §3.5 the preference calls are recorded, with who made them | **nothing** — an unrecorded call reads exactly like a call nobody had to make |
| §3.10 each rejected alternative carries why it lost | **nothing** — a rejected option listed without its reason parses as well as one with it |
| §1 the trigger call — spec or no spec | **nothing.** The call is a judgement, the escape hatch is the correction for a wrong one, and `write-spec` § When NOT to run says outright that nothing observes whether it was taken |
| §2 filename is `<ID>-<topic>.md`, and the id matches the roadmap's | **`Partial:`** `spec_lint` `filename_id_mismatch` reports a file whose id differs from its title's. **Nothing** compares either with the roadmap; `write-spec` reports siblings whose filename differs from the standard's, so a person reading that run notices |
| §5.5 a trust boundary is stated as an invariant | **nothing** — whether a change crosses one is a judgement, and a spec that never mentions a boundary reads exactly like one with none to mention |
| §5.6 layman line present, as prose after the header block | **`Partial:`** `spec_lint` `header_layman_missing` reports a header block where the word *layman* appears on no line, and `header_layman_absorbed` reports a line starting with *Layman* absorbed into the preceding header field when the blank line before it is missing, which §5.6 names as the real hazard. **Nothing** checks the bold form: a `**Layman:**` line passes |
| §4 *Resource cost* present where the feature holds state or adds a build target | **nothing** — it sits outside §3's required list, so `missing_section` cannot see it, and whether a feature holds state is a judgement |
| §8 every plan step has a verification | **nothing mechanical** — a cold reader |

**The share of rows reading `nothing` or `Partial:` is this standard's honest
error budget** — the metric §0 defines, `documentation.md` §2.9 owns, and
§5.7 is how it falls. Count it when you need it rather than reading a number
here. **Split on `|` and test the catcher cell alone**: a whole-line match
counts a row whose rule text happens to contain the word.

```sh
awk -F'|' '/^## What checks this/{h=1;next} h&&/^\|/{t=1} t&&!/^\|/{exit}
     t{if(++i>2){d++; c=tolower($3)
       if(c ~ /\*\*nothing/ || c ~ /`partial:`/)n++}}
     END{printf "%d of %d rows have an uncovered half\n", n, d}' spec-format.md
```

It anchors on the heading, not on the table's own header row — this file
carries an *illustrative* What-checks-this table in §3 as well, and a
command matching the header pattern finds that one first and reports a
number that looks plausible and is wrong.

**Cell forms are `documentation.md` §2.9's**, and a catcher paired with the
part it does *not* cover is that section's **`Partial:`** form rather than a
blur. §3.12 delegates this.

Splitting a genuinely two-part row raises the row count without moving the
budget, which is why the number to watch is the **share**. It should fall
over time, not monotonically: a newly-found uncaught rule raises it, and
raises it honestly — the paragraph below shows the budget moving both ways
on 2026-08-10.

**The budget then moved, on 2026-08-10, and both directions are worth
seeing.** §3's required-section list gained a real catcher — `spec_lint`
`missing_section` — which had been skipped everywhere for want of a
machine-readable list. Adding that list created a *new* uncaught rule: the
block and §3's headings are now two lists that must agree by hand. Net: one
rule gained a catcher, one arrived without. A check that only ever removed
`nothing` rows would be a check nobody was being honest about.

This count has been wrong in three consecutive review loops, in this file
and in the spec that adopts it. See §5.8.

## Cold-eyes loop log

Rows live in [`docs/reviews/spec-format-loop-log.md`](../docs/reviews/spec-format-loop-log.md).
`documentation.md` § 9.1 owns the form.
