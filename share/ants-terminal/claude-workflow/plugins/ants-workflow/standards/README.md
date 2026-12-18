# Global Standards

**The default set, read in place — not a template to copy.** A new project
starts here and reads these files from `<pack>/standards/`; nothing scaffolds
a copy. A project may still override one of them, or own a standard outright —
see **The three cases** below, which is the binding rule.

**Rule history: [`docs/history/README.md`](../docs/history/README.md).**

| Standard | Covers |
|----------|--------|
| [coding.md](coding.md) | Concepts only — principles, error handling, comments, naming of every code artefact, performance, anti-patterns. Language spellings live in `languages/`, security in its own standard. Governs every change that ships code, whatever its `Kind`. |
| [documentation.md](documentation.md) | What is true of EVERY document — the five kinds and what each is for, one fact one home, verify don’t recall, cite by symbol, where each kind lives, required project files, review discipline. Per-kind formats live with their kind. Governs `Kind: doc / doc-fix` work. |
| [testing.md](testing.md) | Concepts only — test-first and why the order is the point, proving a test can fail, testing the contract rather than the implementation, kinds of test, determinism, coverage. Runner spellings live in `languages/`. Governs every change that ships behaviour, whatever its `Kind`. |
| [commits.md](commits.md) | The record — `<ID>: <description>` subjects, bodies and trailers, one concern per commit, what must never be committed, branches, tags, push cadence. Governs every commit. |
| [local-gate.md](local-gate.md) | Running a repository's CI pipeline on your own machine before a push — executing the pipeline's own definition rather than a copy, which tree the run answers for, jobs that cannot run locally, documentation mode, and the one skip that needs no run at all. Split out of `commits.md` § 4.2 on 2026-08-31 (CFG-0185), which had grown to a third of that document. Governs every push on a repository that has a pipeline. |
| [security.md](security.md) | Trust boundaries, secrets, boundary validation, data at rest and in transit, logging, privilege, supply chain. Governs every project at every stage — not only its code. |
| [dependencies.md](dependencies.md) | Latest stable by default, what counts as a dependency, the hold ledger and its release condition, floors versus holds, sweep posture, and why a bump includes the idiom refresh. Governs `Kind: chore` dependency work. |
| [releases.md](releases.md) | Cutting a version — one version number everywhere, the changelog as the single release description, tags, publishing, and the order the steps must happen in. Governs `Kind: release`. |
| [unchecked-changes.md](unchecked-changes.md) | Changes that break something else with no gate saying so — the reach and checkedness questions that decide whether anything is owed, which languages catch a stale reference at build time and which at runtime, the surfaces no language checks at all (config keys, string literals a test matches, moved file paths, doc citations, a changed default behind an unchanged signature), what a sweep is, and declaring where another session merges. Governs any change that renames or moves something, whatever its `Kind`. |
| [versioning.md](versioning.md) | Which number to pick and when it moves — what makes a change breaking when nothing imports you, `0.x` and its exit condition, pre-release suffixes, who picks the level, the version lines that are not the project's version, and folding a project's own versioning document into this one. Governs the decision, wherever it is made; `releases.md` owns where the number is written. |

Conditional standards, read only when the project uses the thing:

| Where | Read when |
|----------|--------|
| [languages/](languages/) | the project uses that language or framework — version floor, casing, current idioms, and the retired spellings where that language has them |
| [domains/](domains/) | the project works with that kind of thing — currently [database.md](domains/database.md) |

Sub-specs extracted from `documentation.md` for token efficiency:

| Sub-spec | Covers |
|----------|--------|
| [roadmap-format.md](roadmap-format.md) | Detailed `ROADMAP.md` format spec — file-header marker, status / theme emojis, stable IDs (`PROJ-NNNN`), insertion semantics, `Kind:` / `Source:` taxonomy, current-work signaling, fold-in subsections, anti-patterns. Read when authoring either file or any tooling that consumes them. |
| [changelog-format.md](changelog-format.md) | Detailed `CHANGELOG.md` format spec — Keep-a-Changelog structure, the six categories, and the release flow that empties `[Unreleased]` while the roadmap's bullets flip. Split from `roadmap-format.md` 2026-08-12; § 4.x numbering unchanged. |
| [spec-format.md](spec-format.md) | Detailed `docs/specs/` and `docs/plans/` format spec. **§1 is the sole owner of whether a piece of work needs a spec at all** — read it rather than deciding from recall; most work does not need one. §0 is the authoring checklist; the rest is reference. Governs `documentation.md` §3.2’s spec/plan split. |

Fill-in-the-blanks starting points:

| Skeleton | For |
|----------|-----|
| [skeletons/spec-skeleton.md](skeletons/spec-skeleton.md) | a new spec — every section pre-numbered with its authoring prompt inline. Copied by `write-spec`. |
| [skeletons/plan-skeleton.md](skeletons/plan-skeleton.md) | a new build plan. Copied by `write-spec --plan`. |
| [skeletons/standard-skeleton.md](skeletons/standard-skeleton.md) | a new standard. Authored directly. |

Owned elsewhere, and **adopted 2026-08-10** — read in place from
`<pack>/`, never copied into a project. The skills that run them are
live at `<pack>/skills/`; how one is built and promoted is
`<author-machine>/skill-method.md`.

| | |
|---|---|
| [`foundation.md`](../foundation.md) | What the foundation is for, and the three questions any rule must answer to belong in it. These standards derive from it. |
| [`workflow.md`](../workflow.md) | What state a project is in and what happens next — the states, the gates, and what "done" means. One global file, no per-project copies. The standards say *how* work is done; the workflow says *in what order, and where it must stop*. |
| [`skeleton/`](../skeleton/) | What a new project starts with. It instantiates `documentation.md` § 3's tree; it does not decide anything. |

## How they fit together

The standards plus `ROADMAP.md` form a closed loop:

1. **ROADMAP item** declares an `[ID]`, `Kind:`, and `Source:`
   (per [roadmap-format § 3](roadmap-format.md)).
2. **Implementation** follows the standard for that Kind — each standard's
   *Governs* clause in the index above names the Kinds it owns.
3. **Tests** follow [testing.md](testing.md) — TDD by default.
4. **Commit** uses `<ID>: <description>` per
   [commits.md](commits.md) §1.1.
5. **CHANGELOG** entry under `[Unreleased]` cites the ID per
   [changelog-format § 4.2](changelog-format.md).
6. **Release** flips the ROADMAP bullet from 🚧 to ✅, moves the
   `[Unreleased]` entry to a dated section per
   [changelog-format § 4.3](changelog-format.md).

Every step has a single owner and a single source of truth — no rules buried in
commit messages, no conventions inferred from existing code, no "ask the
original author".

## What this set is, and is not

**It is the default.** A new project starts here, and any project that states
nothing of its own is read as following it. **It is not a target every project
should converge on.** Nearly every standards file in the projects that have one
differs from its counterpart here, most of them because they were written
independently rather than because they drifted — the per-file classification is
in `<author-machine>/docs/standards-classification-2026-08-08.md`. A Qt/C++ engine and a web
front-end should not share a coding standard, and a sweep that pushes them
together destroys real work.

## The three cases

**1 — Follows the global set.** The project states nothing. Everything reads
from here. This is the intended shape for a new project.

**One global standard asks a project for an answer rather than for a delta,
and that answer is still written down.** [versioning.md](versioning.md) § 3
requires each project to name its own breaking surfaces — content the global
file deliberately refuses to supply, so it is not a fork of anything — and pins
it to the case-2 file. **§ 4 puts a `0.x` project's `1.0` exit condition in
that same file on the same ground**, so the carve-out covers both. A case-1
project writes that one file and nothing else.

**2 — Overrides one global standard.** The project writes
`docs/standards/<name>-overrides.md` holding **only** what differs, one line of
why each. Readers take the global file plus the override. `<name>` is the global
file's base name, and the override sits flat in `docs/standards/` even where the
global lives in `languages/` or `domains/`.

A delta stays small enough that it cannot silently fork; a full copy does not,
which is why nothing scaffolds one — the skeleton ships `docs/standards/`
holding overrides only. **But a delta that has grown
to hundreds of lines is not a delta** — it is case 3 wearing the wrong filename,
and it should be promoted rather than maintained as an override.

**An override that excludes a class of work from a global rule says what
that class must still meet.** Silence leaves the global rule in force for
it, and a change the work needs to that rule goes to the rule's owner. An
override need not be labelled one: a line in a `CLAUDE.md` exempting work
from a global rule is one.

**3 — The project owns the standard outright.** `mcp-tools.md`, `renderer.md`,
`wording-and-translation.md` — no global counterpart, nothing to delta against.
Also a `docs/standards/coding.md` that shares **zero `##` headings** with the
global `coding.md`: same filename, different document, and the heading overlap
is the test that tells them apart. These live in the project, are read instead
of the global file of that name, and are **correct**.

**"Correct" is a verdict, and until 2026-08-19 it had nowhere to live.**
`.githooks/check-copied-standards` reports a case-3 file that happens to share
some content as `PARTIAL` — a judgement call it narrows and cannot settle — so
a decision already made was byte-indistinguishable from one nobody had made,
and every sweep re-opened it. Ants Terminal's `roadmap-format.md` was settled
by ROADMAP CFG-0069 and re-reported on every run afterwards. **A case-3 file
now records the verdict in the file itself, with an `OWNED-HERE` marker.
`.githooks/check-copied-standards`' own header owns the form and what it does
and does not cover** — it is that check's machinery, and § 2.1 of
`documentation.md` puts the rule with the machinery rather than restating it
here.
`/debt-sweep` step 2b classifies project standards this way, and adds one
outcome these cases do not name: *some* shared headings is a **fork** — neither
an override nor project-owned.

Promote a case-3 standard to global only when a second project would genuinely
use it unchanged. One project's rules living in one project is the right
outcome, not debt.

**The three cases assume a reader who can open `<pack>/`.** Where that does
not hold — a public repo with outside contributors — see
**§ The public-repo mirror** below, which is the only sanctioned copy.

### The one exception — a project may pick a dialect, not invent one

**`roadmap-format.md`'s bullet grammar is not overridable by any of the three
cases above.** A parser reads it: Ants Terminal detects the dialect from the
file itself, and refuses a project whose recorded `source_format` disagrees with
what it detects. A project that invents its own spelling does not look untidy —
it becomes unreadable to the tooling, and divergent roadmap formats are the
specific failure this whole standards layout was built to end.

**What a project may still choose is a *dialect*, from the supported set.** The
store carries `project.source_format` as a real column with a `CHECK`
constraint, and three ship today: `ants-v1`, `github-task-list`, and
`pass-headings` (`#### Pass N.M`). Per-project variation is designed in, so
declaring the whole standard non-overridable would simply be false.

**What is bound differs by dialect, so read the one you declared rather than a
single list.** `ants-v1` requires a status emoji on every bullet — a bullet
without one produces no record at all — and reads the `Kind:`, `Lanes:`,
`Layman:`, `Evidence:` and `Source:` trailers. `github-task-list` takes status
from the `- [ ]` / `- [x]` checkbox and synthesises an id where the bullet has
none. `pass-headings` keys off the heading and a `- **Status**: <word>` line,
synthesises `PASS-N-M` ids, and **reads no trailers at all** — a `Kind:` line in
a pass block is body prose.

**`Blocked-by:` is not a trailer in any dialect.** It is an authored
relationship, and `roadmap-data-model.md` § 6 forbids the importer to infer one
from prose.

**Renaming a label is not refused — it is silently defaulted**, which is why
this is a rule and not a check. A roadmap whose `Kind:` is renamed imports as
`implement` with a note nobody reads, and the one conformance tool skips every
dialect but `ants-v1`.

**Free, and deliberately so:** section conventions, section ordering, heading
prose, which fold-in subsections a project keeps, how it groups work. Nothing
parses those.

The line is *does a parser bind to it?* Read against Ants Terminal's parser and
store on 2026-08-12, with `roadmap-data-model.md` § 6 and ANTS-3815 § 2.3. The
previous version of this section named `[PROJ-NNNN]` ids, the status emojis and
a `Blocked-by:` label as what the store keys off; ids are optional in two
dialects, emojis are `ants-v1`-only, and `Blocked-by:` is parsed nowhere — which
§ 6, the section it cited, says outright.

## The public-repo mirror

**A public repo may carry a verbatim copy of a global standard — and this is
the only sanctioned copy anywhere in this layout.** The three cases above all
leave the reader following a pointer into `<pack>/`, and **an outside
contributor cannot open that path**. For them the no-copies rule does not say
"read the global standard", it says "you cannot read this project's standards
at all".

Four conditions, all required:

- **It is verbatim, less the owner's first-line version marker.** Not a
  summary, not an adaptation. A copy that has been edited is a fork, which is
  what every other case here exists to prevent. **The marker is the one line
  the mirrored region does not carry** — § Versioning owns it, it names the
  owner's own version rather than the mirror's, and the check excludes it from
  the owner's side when it compares. Copy it down and the mirror is reported
  drifted on the day it is created.
- **It says so in its own header** — that the file is a mirror, that the owner
  is the global standard, that corrections go upstream and are re-copied down,
  and that editing it here achieves nothing. A reader who does not know they
  are holding a mirror will treat it as the source and edit it.
- **The copied body sits between markers naming the owner** —
  `<!-- MIRROR BEGIN <pack>/standards/<name>.md -->` … `<!-- MIRROR END -->`.
  **`<name>.md` is the mirror file's own filename, extension included** — this
  is the one place `<name>` in this document carries it, and the check matches
  the marker against that filename. A marker ending in `security` where the
  file is `security.md` matches nothing, and the mirror is then scored as an
  ordinary copy.
  The header above is for the reader; this pair is what a check can act on, and
  without it a mirror is indistinguishable from a fork to everything but a
  person. Added 2026-08-18 (CFG-0072), when the checker gained the exemption
  below. A mirror predating that date is conformant once the pair is added; the
  check reports it until then, which is the intended prompt rather than a
  breach.
- **The project is genuinely public.** A private repo has no reader who cannot
  follow the pointer, so it takes case 1 or 2 and this case does not apply.

**A mirror is still a copy, and copies drift** —
`.githooks/check-copied-standards` is what catches it. Given the marker pair it
does not score the file at all: it extracts the marked region and **compares it
against the owner**, passing silently on a match and reporting `MIRROR-DRIFTED`
otherwise. So the exemption is earned by the content, never by the marker — a
file may not claim to be a mirror and then diverge. Re-copy on change rather
than editing in place, and it stays quiet by construction.

**Decided 2026-08-12 by the user**, after Ants Terminal — a public repo —
found the no-copies rule unusable for `security.md` and adopted a marked
mirror on its own. The alternative considered was keeping the rule absolute and
letting a public project link to the standard's published location; there is no
published location today, so that option was a pointer to nothing.

**Any two checks over the same files that disagree mean one is defective**
— not only a mirror's. Report the disagreement and change nothing on
either's say-so until it is settled. This does not fire on two checks that
ask different questions, nor on two whose difference is a declared
threshold or severity.

## Portability

These live in `<pack>/`, which is itself a git repo
(`milnet01/claude-config`). A project repo cloned to a machine without it has no
standards — the accepted answer is to clone the config repo too. Chosen
deliberately over snapshotting copies into each project, because a snapshot is a
copy and copies are what this layout removes.

## Versioning

Each standard carries a version marker in its first-line HTML comment:

```html
<!-- ants-coding-standards: 1 -->
```

The version is `<major>` or `<major>.<minor>` — `roadmap-format.md` runs at
`1.1`. Backwards-incompatible changes (renaming a section, removing a Kind
value, adding a required field) require a major bump; additive changes stay on
the current major. **This file carries no marker** — it is the index, not a
standard anything conforms to.

## What checks this

| Rule | What catches a breach |
|------|----------------------|
| A project reads these in place and does not copy them | **Partial:** `.githooks/check-copied-standards`, which compares content rather than filenames — a project may own a standard whose name collides, and an override never counts. § The three cases is the rule it enforces. **It reports a similarity, not a verdict**: only its top band is a copy, and the middle band is a candidate a person rules on — the checker's own message says *"own standard, or a drifted copy? a person decides"*, and that is the whole of what the band means. **Do not read it as § The three cases' fork outcome**, which is decided by shared `##` headings where the band is decided by line overlap: a case-3 project-owned standard scores in the band, and that section calls such a file correct. It does **not** score a § The public-repo mirror copy at all — it verifies the marked region against the owner instead, so intent is read from the markers rather than guessed from a number. **Its third band is not about content**: a `docs/standards/` file wearing a global standard's name, overlapping it barely and declaring nothing is reported `UNDECLARED`, because a case-2 delta and a case-3 owned standard both score near zero and no score separates them (CFG-0216). Run by `check-doc-facts`' `copied-standard` check |
| A public-repo mirror is verbatim | **`.githooks/check-copied-standards`**, since 2026-08-18 (CFG-0072): it extracts the `MIRROR BEGIN`/`MIRROR END` region and diffs it against the owner, reporting `MIRROR-DRIFTED` on any difference. An edited mirror is the failure this layout exists to prevent, and it no longer rests on a person noticing. **Its do-not-edit HEADER is still checked by nothing** — the header is prose for the reader, and a mirror carrying the markers but no header passes |
| An override names the standard it overrides and what it changes | **nothing** — an override is a project file, and no pass reads project overrides against this set |
| A project picks a dialect rather than inventing one | The parser that binds to it: a roadmap in an unrecognised dialect fails to import, which is the check § The one exception rests on |
| Every standard in the index table exists | A path-resolution check over this file's links |
| The index table accounts for every standard present — **per file at the top level, per directory for `languages/` and `domains/`** — except this file and dated records, which carry a `no-what-checks-this` header comment | A closed-set check that enumerates **from the directory** and diffs both directions — the doc's list is the thing under test, never the query. It must apply the same split: `standards/languages/cpp.md`, `python.md` and `qt.md` are covered by their directory's row and are not individually listed. This row read *"lists every standard present — every `standards/**/*.md`"* until 2026-08-18 (CFG-0072), which those three files made false, and which would have had the check report three breaches on its first run |

## Cold-eyes loop log

Rows live in [`docs/reviews/README-loop-log.md`](../docs/reviews/README-loop-log.md).
`documentation.md` § 9.1 owns the form.
