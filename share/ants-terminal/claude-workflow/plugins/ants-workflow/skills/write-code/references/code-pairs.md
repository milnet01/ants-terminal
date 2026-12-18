# The coupled-pair list

`.claude/code-pairs.json`, in the project. The things that must change together
where **nothing points from one side to the other.**

Everything in `triggers.md` is findable: you changed a name, you search the
name. A pair is the other case, and it arrives in two shapes. Usually the two
places encode the *same decision* in different words, so there is no shared
token to search. Sometimes the token is shared but **too common to be worth
grepping** — a version number, a `default:` branch you would have to read every
`switch` to find. Both leave you with no route from the side you changed to the
side you did not, which is the property that matters. **Whether a coupling
qualifies is judgement with no determinate output.**

**Corrected 2026-08-14:** this said *"share no searchable token"*, and three of
the ten seeds below failed that test while plainly belonging on the list. The
definition was narrower than the practice, and the practice was right.

## Why it lives in the repo, not in `/tmp`

`review-contract` seeds a pair list per run (Phase 4b) and throws it away at
convergence — correct there, because a document's coupled passages are a
property of that draft.

Code pairs are properties of the **project**. The constant and the test that
asserts it stay coupled across every task, for years. So the list persists, and
it grows: a pair earns its row the second time something breaks across it, and
every task afterwards checks it for free. That's the compounding bit — caught
once at debugging prices, checked forever at grep prices.

## Shape

```json
{
  "pairs": [
    {
      "name": "retry limit",
      "sites": ["src/net/client.cpp:kMaxRetries", "tests/test_client.cpp (expects 3)"],
      "why": "test asserts the literal 3, not the constant",
      "added": "2026-07-28 — bumped to 5, test failed with no clue why"
    }
  ]
}
```

**The `sites` key and the JSON container trace; `name`, `why` and `added` are
upkeep.** The container is what groups sites into a pair, and Phase 2 step 2
fires only on a pair one of whose sites this edit touched — without it there is
no other side to find. `SKILL.md`
Phase 2 step 2 fires *"only on a pair one of whose sites this edit touched"*, so
`sites` is what decides whether a pair reaches this edit at all — coverage, not
format. `name` and `added` serve the list's future readers. `why` traces: it
tells a later run what the other site needs. Split 2026-08-20 (CFG-0160); the block sat between two upkeep
labels carrying neither, and a flat label would have covered the one key that
changes what this edit sees.

**A row whose
site this edit renamed, moved or deleted is in scope** — repairing it is not a
sweep. Added 2026-08-20
(CFG-0158).

`why` is the load-bearing field. A pair with no `why` decays into a line nobody
trusts; the reason it was added is what tells a future reader whether it still
holds.

## Seeds — start a new project with these

**Scope: this fires at project start, or as its own piece of work — never
inside an edit loop.** A run arriving from `SKILL.md` Phase 2 step 2 and finding
no list skips the step and moves on; building the list there is the "own piece
of work" that step already names. **This section TRACES, and was mislabelled
upkeep until 2026-09-26.** It is the only rule in the skill that tells anyone
to create a pair list at all — without it a new project's list is empty and Phase 2 step 2
takes its skip branch forever. The coverage it buys lands on later edits rather
than this one.

Ordinary couplings, present in almost any codebase:

- **A constant ↔ a test that hardcodes its value** rather than importing it.
- **A CLI flag ↔ its `usage()`/`--help` text ↔ the README ↔ the shell completion.**
- **A default in code ↔ the same default in a shipped config file.**
- **A DB schema ↔ its migration ↔ the model class ↔ the fixture.**
- **An enum ↔ every `switch` with a `default:` branch** (no warning, no error).
- **A public API shape ↔ the README example that calls it.**
- **A build option ↔ the CI job that passes it ↔ the doc that claims it exists.**
- **A rate/interval/timeout ↔ the prose that describes the behaviour it causes.**
- **An error message string ↔ the test that greps stderr for it.**
- **A version ↔ every other version-bearing file** (usually a drift script's job
  — if the project has one, name the script here instead of the files).

Seed generously; a wrong row costs one grep, a missing row costs a debugging
session. **That is a disposition, not a check** — nothing decides whether a list
was seeded generously enough, and nobody is caught breaking it.

## The growth rule

**Caught twice → it becomes a row.** The first time a pair bites is a bug. The
second time is a process failure, and the fix is a row here, not more care.
**This traces**: when this run catches the second instance, adding the row
is how this run closes the class, as its twin `triggers.md` § Growing this
file says for its own rows.

**Nothing records the first occurrence, so the trigger rests on recall nothing
captures.** The rule below anchors the *second* occurrence to a change; the
first is written down nowhere, and nobody outside the run can check the count.
Kept on that footing.

**When the row is added is `triggers.md` § Growing this file's rule**: never
inside the edit loop, but as its own change once the fix lands. The list is
the project's, so that project's session adds it. Where the project has no
list yet, file the pair on its roadmap; creating the list is its own piece of
work.

## What it cannot do

Same limit as the cold review fix ledger: it checks the project against **itself**.
It finds "the constant and the test now disagree." It never finds "the constant
and the test agree with each other and are both wrong about what the user
needs." Internal consistency is not correctness, and a well-kept pair list makes
a project *more* internally consistent — which makes that failure quieter.

**That limit is this file's, and it is where the file stops.** *(Upkeep: the
whole of § What it cannot do — this sentence and the internal-consistency limit
above it — instructs whoever next extends the file, not a run.)* Two general
rules used to sit here — that a coverage claim needs grepping either way, and
that a cited precedent needs opening — and both were removed 2026-08-14 for
firing outside the pair list's scope. The first is a row in `SKILL.md`'s
red-flag table, which is its home; the second is nobody's, and stating it in
a file about coupled pairs was how it came to be stated at all.
