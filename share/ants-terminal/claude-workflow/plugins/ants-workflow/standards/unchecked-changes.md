# Unchecked Changes Standard — v1

Governs any change that can break something else **without a gate saying
so** — a rename nothing recompiles against, a moved file a document cites,
a config key read from a string, a default altered behind an unchanged
signature. It binds every session that makes one, in every language. It
adds no step to a change whose breakage the compiler or the type-checker
already catches; deciding which kind you have is the whole of it.

## 1. Principles

**A gate you already run is worth more than a rule you must remember.**
Where the compiler or the type-checker catches a stale reference, nothing
here applies. This standard covers the blind spots and nothing else.

**A passing test suite is not one of those gates**, and § 3's runtime rows
are why: a suite catches a stale reference only on a path it executes, so
it prices in test coverage and still says sweep. § 2's Q2 asks about the
language's own checker for the same reason.

**The hazard is per-language, and that is the substance rather than a
caveat.** The same rename is free in Rust and dangerous in Lua. A rule
that ignores the difference either burdens the languages that need no
help or misses the ones that do.

**The kind of thing changed is not the axis.** Variable, constant,
function, class, field, module, macro — a list of kinds goes stale and
invites the reading that a loop counter needs a sweep. Reach and
checkedness decide.

**Declare to make the check cheap; derive so the undeclared change is
still caught.** Anything resting solely on being remembered fails
silently, which is the failure this document exists to prevent.

## 2. The two questions, in order

**Q1 — Reach. Can anything outside this file refer to it by name?** A
local, a private helper used in one file, a lambda's parameter: no.
Nothing else can hold a stale reference, so nothing is owed however many
of them one change renames. Everything below assumes the answer is yes —
**except § 4, whose entries are owed whatever Q1 answers.** A test
matching a string literal, and a caller depending on a default, are
outside references even where nothing outside names the thing at all.

**Q2 — Checkedness. Would this language's own checker catch a stale
reference, in a run you already make?** Yes → the build or the gate
covers the source-language references, and you owe nothing further
**unless what changed is a § 4 entry, which no language checks**. No →
§ 5 applies.

**"In a run you already make" is load-bearing.** A type-checker the
project does not run catches nothing. Answer Q2 against the project's
actual gate, not against what the language can do.

## 3. Checkedness by language

| Language | A stale reference to a renamed public name | So a rename |
|---|---|---|
| C, C++, Rust, Go, Java | fails to **build** | needs no sweep |
| TypeScript | fails to **type-check**, where the project runs `tsc` | needs none if it does |
| Python, Lua, JavaScript, Ruby | fails at **runtime**, and only on a path that executes — so only where a test covers it | **sweep** |
| Shell | fails at **runtime**, silently in many cases | **sweep** |

So a Python or Lua change sweeps nearly every non-local rename and a Rust
change sweeps almost none. That is not an inconsistency to iron out; it is
the checker doing more work in one language than the other.

**The table is a floor, and it is answered per FILE rather than once per
repository.** A project mixing languages answers Q2 per file. A language
absent from the table is placed by asking Q2 of it directly — the two
outcomes are *build-time* and *later*, and *later* means sweep.

**A checker the project actually runs moves a language UP the table, never
down.** The TypeScript row states that shape outright and it is not
special to TypeScript: a Python repository whose gate type-checks the
renamed symbol's callers answers Q2 yes for that rename, per § 2's *in a
run you already make*. The reverse — crediting a checker the project does
not run — is § 7's second anti-pattern.

## 4. Unchecked in every language

Nothing type-checks a string. These are swept whatever the source language
is, and **neither § 2's yes-branch nor § 3's table excuses them** — they
are listed precisely because they cross a boundary a language's checker
does not reach:

- a name reached across a language boundary — a binding, an FFI or
  extension symbol, a tool or verb name and its argument names;
- a **config key**, JSON or YAML field, environment variable, or CLI flag;
- a **name held as data** — a config value naming a class or package, a
  symbol loaded by string, wiring matched by string at run time;
- a **string literal a test matches on**;
- a renamed or **moved file** that documents, tests or build files cite by
  path;
- a **doc citation** or spec id another document quotes;
- a changed **default value or behaviour** behind an unchanged signature.

**Sweep these unscoped** — across source, tests, docs and config. Scoping
them to the language they were written in skips exactly the references the
entry exists to catch: a binding's stale callers live in the host
language, a config key lives in JSON and in prose.

**A source name a document mentions in prose is not an entry.** In a
checked language the build stays the gate (§ 2). The stale mention is a
document defect: `check-doc-facts`' `symbols` check finds it when run over
the documents citing the changed files.

**The last entry renames nothing, and it is the least visible.** There is
no old token to search for, so § 5's sweep cannot reach it. **What it owes
instead — in every case, whether or not anyone else merges — is a list of
the call sites whose behaviour moved, and a named person reading them.**
§ 6 carries that list between sessions where a merge is involved; it is
not what creates the obligation. Putting a value like `false` in a token
search matches everywhere and proves nothing.

## 5. What a sweep is

**Search the whole tree for the old name, and resolve every hit.** One
search per changed name, across source, tests, docs and config. A
surviving reference is the defect; a hit you decide is unrelated is
resolved by saying why, not by narrowing the search until it disappears.

**Search with the loosest rule any consumer uses.** One name often has
several consumers — a file system, an engine, a script — with different
matching rules. Where one ignores case or treats `-` and `_` alike, the
search does too, or it misses references that consumer still resolves.

**Where the change is itself only case or separators, search exactly.** A
loose search cannot tell the old name from the new one there, and a loose
consumer resolves both anyway. The references that can break belong to the
exact consumers, and only an exact search finds them.

**A hit in a dated record is left alone** — a changelog entry, a loop-log
row, an alias ledger, a history note. It was true when written. Report it as
a record, not as a stale reference.

**Do it before the change is claimed done**, not after — the point is to
stop a stale reference reaching a reviewer or another session.

**`workspace_search` is the instrument here**, being indexed and
dedup-aware where a raw recursive grep dumps every matching line. That is
a cost preference, not a correctness one; any search that covers the same
trees satisfies this section.

**Where the old name is a common word, the sweep is weaker and you say
so.** Renaming `get` to `fetch` returns noise no search can separate from
signal. Report the sweep as inconclusive rather than reporting it clean —
an unreliable check announced is worth more than a reassuring one.

**A sweep is not a substitute for the gate.** Run both where both apply.

## 6. Declaring, where another session will merge your work

**Where a change owes § 5 or § 4, AND the work is partitioned across
sessions or branches that merge, it is declared as well as swept** — the
sweeper is then whoever merges, over a tree you cannot see. Your own sweep
covers your worktree; it cannot cover a sibling's.

**Both halves of that condition are required. A change owing no sweep owes
no declaration**: the merge's own build is the gate, exactly as § 2's
yes-branch says. Without this, a Rust rename across two merging branches
reads as owing nothing under § 2 and a declaration under § 6, and the
merging side cannot tell an absent declaration from a forgotten one.

**The declaration takes one of two shapes, and `kind` says which.** It is
carried by whatever record that workflow already reads.

- **`{kind: "name", old, new, language}`** — something was renamed. `old`
  is the token the merging side sweeps for.
- **`{kind: "behaviour", sites, reader, language}`** — nothing was
  renamed, so there is no `old` and no `new`. `sites` are the call sites
  whose behaviour moved; `reader` is the person § 4's last paragraph
  requires be named. **The merging side blocks on that named reader rather
  than assigning one of its own** — otherwise § 4's reader never reads it
  and the merge waits on somebody who does not know they are owed it.

**The set of `kind` values is closed at those two, because the merging
side branches on it.** A third value invented at either end breaks that
branch silently. *(This is not § 2's "kind of thing changed", which
decides nothing. It is which SHAPE of declaration this is.)*

**`language` records the source language of a `name` entry. It may order
the search; it never narrows it below what § 5 defines** — a stale
reference to a renamed Python symbol sits in a document or a test fixture
as readily as in a `.py` file. For every § 4 entry it is `null`, which
reads as *sweep everything* rather than as a missing field.

**The merging side verifies rather than trusts** — it sweeps the merged
tree for each declared `old` token, and a survivor blocks the merge. **A
`behaviour` entry has no `old` and is never swept**: it blocks on the
person's read instead, so an unread one is an unmerged one. Without that,
the entry passes the sweep by having nothing to find.

**And it derives what it can.** A token sweep over the names a branch
*removed* catches the common undeclared rename with nobody remembering to
say anything. The declaration makes that check precise and cheap; it is
never the only line of defence.

**This section is conditional, and its condition covers the declaration
only.** A single session working a single checkout owes § 5, plus § 4's
call-site list and its reader for a changed default, and nothing here.

## 7. Anti-patterns

**Sorting by the kind of thing renamed.** "It's only a constant." What was
renamed decides nothing; § 2 does. *(§ 6's `kind` field is a different
thing — it says which shape of declaration you are writing, not what sort
of artefact moved.)*

**Answering Q2 from the language's reputation rather than the project's
gate.** A TypeScript project that never runs `tsc` is in the sweep column.

**Treating a green build as a passed sweep in a runtime-checked
language.** Python imports fine and fails on the path nobody ran.

**Scoping a § 4 sweep to the source language.** The stale reference is in
the other language by definition — that is why the entry is listed.

**Narrowing a noisy search until it comes back clean** and reporting that
as a clean sweep. § 5 requires the inconclusive verdict instead.

**Declaring instead of sweeping, where no one else merges.** § 6 is
conditional and does not replace § 5.

**Renaming a spec id or a doc citation as though it were prose.** Another
document quotes it, and nothing recompiles a quotation.

## What checks this

| Rule | What catches a breach |
|------|----------------------|
| § 2 Q1, Q2 | **nothing** — a judgement made before the change, leaving no artefact either way, and nothing tracks it. `CFG-0334` authored this standard and closes when it ships, so it is not that tracker |
| § 3 | **nothing** — the table informs the judgement above; no run reads it, so there is nothing to breach |
| § 4 moved file paths | **`Partial:`** `check-doc-facts` `paths`, a path-resolution check over paths a document asserts are in the repo. It does **not** reach a path cited from a build file or a test fixture, and it runs over documents rather than at the edit |
| § 4 doc citations and spec ids | **`Partial:`** `check-doc-facts` `links`, a link-and-anchor check, and `quotes`, a quoted-fragment check. Neither reaches a citation in a **non**-document — a comment, a fixture, a config file |
| § 4 language-boundary names, config keys, test string literals | **nothing** — no checker in any language reaches them, which is the reason the list exists |
| § 4 changed default | **nothing mechanical** — the `reader` § 4 requires be named, reading the call-site list. No search can reach it: there is no token to search for |
| § 5 the sweep | **nothing** — a sweep never run and one that came back clean leave the same trace |
| § 5 inconclusive verdict | **nothing mechanical** — self-reported, and read by whoever reviews the change |
| § 6 declaration | **`Partial:`** two mechanical catchers, both on the merging side: a post-merge token search for each declared `old` verifies a `name` declaration, and a sweep over the tokens the branch REMOVED catches the common **undeclared** rename. Neither reaches a `behaviour` entry, which carries no token — that rests on the named `reader`, who is a person and not a check; and nothing at all reaches an **undeclared** `behaviour` change. **Scope: these catchers exist only where the merging workflow implements them. The obligation in § 6 does not depend on them** |

**Much of this table says `nothing`, and that is the honest report rather
than a gap to be filled with an invented catcher** (`documentation.md`
§ 2.9). The obligations here are judgements made before an edit and
searches that leave no artefact. What makes the standard worth having is
that the § 3 table and the § 4 list are hard to derive under time
pressure and easy to read.

**The documentation checks named above are backstops, not enforcement.**
They run over documents after the fact, where § 5 asks for a search before
the change is claimed done. A clean `check-doc-facts` run is not evidence
that a sweep happened.

## Cold-eyes loop log

| Loop | Date | Lanes | Q1 | Q2 | Q3 | Q4 | Outcome |
|------|------|-------|----|----|----|----|---------|
| 1 | 2026-09-21 | 3 | 1 | 3 | 1 | n/a | 5 verified, 5 fixed, 0 dismissed. Q4 not asked (standard). Three of the five were reported independently by all three lanes: § 2's Q2 yes-branch terminating before § 4 is reached, § 4's changed-default owing a declaration that § 6 then makes conditional, and `kind`'s value set being unpinned while the merging side branches on it. One collateral created and fixed in the same pass — § 7's "the kind decides nothing" collided with the new `kind` field. Lanes dispatched BEFORE the first commit of the subject, per `skills/_shared/cold-reader-contamination.md`; all three still disclosed arriving with the working-tree status naming the untracked file |
| 2 | 2026-09-21 | 3 | 0 | 3 | 1 | n/a | 4 verified, 4 fixed, 0 dismissed. **Every one landed on text loop 1 wrote** — the loop working as intended rather than a fresh draft defect. All three lanes independently found the same one: the `What checks this` § 6 row named only the declared-`old` sweep, which provably cannot reach a `behaviour` entry, so anyone building the merge gate from the table would have passed every behaviour change unread. Two lanes found § 6's condition contradicting § 2's yes-branch. Singly found: `behaviour`'s field set had no `reader`, so the merging side could not tell who owed the read; and § 3's "follows the language, not the repository" contradicted § 2's "answer against the project's actual gate" for a type-checked Python repo. One collateral self-caught at step 4 — a rule restated in three places, trimmed to a pointer. Lane E's report did not arrive on first hand-back and was re-requested verbatim rather than the loop running at two; all three lanes disclosed arriving with loop 1's commit subject |
| 3 | 2026-09-21 | 3 | 0 | 4 | 0 | n/a | 4 verified, 4 fixed, 0 dismissed. **Cap reached (3, standard); shipped rather than looped again.** All four were contradictions. All three lanes again found one defect independently: the coverage table's § 6 row asserted the section "does not fire" absent a merge workflow, adding a third condition § 6 never states — the table could switch off an obligation it only reports on. Singly found and both real: § 2's *"everything below assumes the answer is yes"* gated § 4 behind the reach test, so a private helper's error string was owed nothing while a test matched it; and § 1 admitted a passing test suite as an exempting gate, which § 3's runtime rows exist to refuse. **Calm cap, and the numbers so a reader can disagree: 2 of 4 landed on text this run wrote, 2 were original-draft defects two prior loops never reached — still finding new ground rather than repairing its own repairs.** The second share is vacuous here: the document is new, so 1c's gated span is the whole file and all 4 fall inside it by construction. Deferred tail filed, not fixed |
