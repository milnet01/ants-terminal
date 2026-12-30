<!-- ants-coding-standards: 3 -->
# Coding Standards — Ants Terminal deltas

> **The standard itself is `~/.claude/standards/coding.md`.** This half of the
> file carries only what is specific to *this* project — the C++/Qt spellings
> and the one project-local helper — and must never grow back into a
> restatement of its owner.
>
> **The owner is mirrored verbatim below the divider**, between the
> `MIRROR BEGIN` / `MIRROR END` markers, because this repo is public and an
> outside reader cannot open a path inside a private home directory. **Do not
> edit that half.** A correction goes upstream, then
> `tools/check-standard-mirrors.sh --write` re-copies it down;
> `tools/hooks/pre-commit` refuses a commit whose mirror has drifted from its
> owner (ANTS-4133).

**Why this file is a delta (2026-08-12).** Until today it was a verbatim copy
of the global standard, dropped in by `/start-app` with an instruction to keep
it in sync that nothing checked. It had drifted since 2026-06-02, and by the
time it was reconciled it was instructing three things the current global
standard forbids — most sharply, it told you to add language sections *here*,
which is the exact growth global § 5 exists to prevent. Two copies are two
standards that will disagree; this one lost.

## Where the rules actually live

| You want | Read |
|---|---|
| Principles — shortest correct implementation, no workarounds, reuse before rewriting, the six-month test, latest stable library | global `coding.md` § 1 |
| State an assumption rather than building on it | global `coding.md` § 1.6 |
| Surgical changes — every changed line traces to the reason you are there | global `coding.md` § 1.7 |
| Error handling | global `coding.md` § 2 |
| **When a workaround is permitted** | global `coding.md` § 1.2 — *not* § 2 |
| Comments | global `coding.md` § 3 |
| Naming | global `coding.md` § 4 |
| Performance | global `coding.md` § 6 |
| Anti-patterns | global `coding.md` § 8 |
| Security — validate at the boundary, atomic writes, never log a credential | [`security.md`](security.md) — a verbatim mirror of the global owner, kept in-repo because this repo is public |
| **C++ spellings** — version floor, idioms | global `languages/cpp.md` |
| **Qt spellings** — `tr()`, `QSaveFile`, `Q_OBJECT`, parent-child ownership, new-style `connect` | global `languages/qt.md` |
| **Python spellings** — casing (`snake_case`, *not* the camelCase this file used to mandate), idioms | global `languages/python.md` |

**Adding a language?** Create `~/.claude/standards/languages/<name>.md`. Do
not add a section here, and do not add one to the global `coding.md` either.

## Project-local rules

These are the whole of this project's additions. Everything else is global.

### House style

- **K&R braces.**
- `m_` for member variables, **`s_` for static members**, `PascalCase` types,
  `camelCase` functions. (The `s_` prefix is the project-local part; the rest
  is `languages/qt.md`.)
- **`#pragma once` everywhere; no include guards.**
- **Signals/slots for cross-component communication — never a direct call
  between siblings**, where *sibling* means two components neither of which
  owns the other. A component calling something it owns (`m_grid->…`) is not
  a sibling call and is not a breach — there are 244 such call sites. This is
  the architectural rule behind the module map in
  [`docs/subsystems.md`](../subsystems.md); a direct sibling call couples two
  lanes that are meant to be independently reviewable.

These four were previously stated only in
[`CONTRIBUTING.md`](../../CONTRIBUTING.md) § Code style highlights, which
pointed here "for the full list" — at a file that did not contain them.

### `setOwnerOnlyPerms()` is ours, not Qt's

Global `languages/qt.md` § Idioms lists "`setOwnerOnlyPerms()` on any file
holding config or secrets" beside `tr()` and `QSaveFile`, as though it were a
Qt API. **It is ours**, defined in
[`src/secureio.h`](../../src/secureio.h) — not a Qt built-in, and not
available in any other Qt project. It has two overloads
(`QFileDevice&` and `const QString&`). Reach for it rather than hand-rolling
a `QFile::setPermissions()` call, and do not go looking for it in the Qt
documentation.

## What checks this

Nothing mechanical checks the house-style rules; they are read in review.

`setOwnerOnlyPerms()` is **partially** checked. Hand-rolling the bitmask is
caught: `setPermissions_pair_no_helper` is a hardcoded grep check
(`src/auditdialog.cpp`, not `audit_rules.json`) with fixtures at
`tests/audit_fixtures/setPermissions_pair_no_helper/` and a row in
`tests/audit_self_test.sh`. **Nothing** catches the other half — a config
writer that never sets permissions at all compiles and passes.

**The mirrored half is checked.** `tools/hooks/pre-commit` runs
`tools/check-standard-mirrors.sh`, which fails the commit if the text between
the MIRROR markers no longer matches `~/.claude/standards/coding.md`. It skips
on a checkout with no global standards tree — an outside contributor's, or
CI's — since there is then nothing to compare against.

## Review loop log

| Loop | Date | Lanes | Q1/Q2/Q3/Q4 | Outcome |
|---|---|---|---|---|
| 1 | 2026-08-12 | 1 (cold, general-purpose) | Q1 2 · Q2 2 · Q3 1 · Q4 n/a | 5 verified, 5 fixed, 0 dismissed. casing routed to cpp.md where cpp.md itself defers Qt projects to qt.md; `What checks this` claimed nothing covers `setOwnerOnlyPerms()` when `setPermissions_pair_no_helper` is a fixture-backed grep check; the qt.md delta was stated backwards; "sibling" was undefined against 244 owner-to-owned call sites; CONTRIBUTING's workaround pointer landed on § 2 rather than § 1.2 (fixed there). |

---

<!-- MIRROR BEGIN ~/.claude/standards/coding.md -->
# Coding Standards — v1

**Rule history: `docs/history/coding.md`.**

**Purpose: so that code written now is still readable and changeable by
someone who was not there when it was written.**

Every rule here traces to that sentence. A rule that does not is either
a language detail (`languages/`), another standard's job, or nobody's.

**This file holds concepts only.** How a concept is spelled in a given
language — casing, idioms, the API that replaced the one you remember —
lives in `languages/<name>.md`, because spellings go stale and concepts
do not. See the [index](README.md) for the full set of standards.

Governs every change that ships code, whatever its `Kind:`.
`roadmap-format.md` § 3.5.3 owns that enum, and enumerating a subset here
left `feature`, `perf`, `security`, `enhancement` and `optimize` ungoverned —
including § 6's own subject.

## 1. Principles

### 1.1 Shortest correct implementation

50 lines beats 250. No scaffolding for hypothetical futures, no
abstractions where a direct call works, no error paths for
scenarios that can't happen at the call site. Every line pays rent
in legibility or function.

### 1.2 No workarounds without a root-cause fix

Silencing warnings, `try/except: pass`, `--no-verify`, commenting
out broken code, disabling checks — last resort, not default.
Applies to build, test, runtime, and lint failures alike. When a
workaround is genuinely the only option, leave a comment naming
the underlying constraint so it reads as deliberate, not neglect.

**A comment naming a constraint that STANDS is not a deferral, so § 8's
anti-pattern does not reach it. One that defers the fix is, and owes the
roadmap item § 8 asks for.** A disabled test owes one where a defect in the code
under test can trigger its skip; one keyed only on the host — a tool
absent, a platform, an optional dependency — owes nothing, **unless that host
condition stands in for a known failure on that host, which is code-keyed and
owes the item**. `testing.md` §7
owns that test, and this sentence cannot be wider than the rule it hands
over; it read *always, whichever it looks like* until 2026-09-26, which
put a conforming host-keyed skip in breach. The reason is that this workaround is invisible: every other
one leaves something failing, or noisy, or obviously commented out,
while a skipped test leaves a green run that looks exactly like a
passing one. A comment in a file nobody opens is not a reminder.

### 1.3 Reuse before rewriting

Before writing new code, look for existing code that does the same
or similar thing, in order of preference:

1. Call it directly.
2. Refactor it to cover the new case, then call it — existing
   call-sites benefit.
3. Only if neither fits, write new code and justify the
   duplication in the commit body.

**Rule of Three:** where nothing suitable exists and the choice is
whether to *extract* a helper, extract on the third call-site, not
the first or second. Premature DRY costs more than duplication.

**Two copies count as three where a past fix had to touch both** — as a
comment, a ticket or the history shows. The pattern Rule of Three waits
for is already visible, and the next fix will be needed twice too.
Extract when your change touches either copy. **A pair you merely found
is §1.7's — surface it.**

Breach: a copy your change touches, left as one of two that a recorded
past fix had to patch both of.

**Touches** means your change edits that code's own lines. Editing only
a caller does not.

**Exception — a copy YOUR CHANGE touches whose twin has diverged is
reconciled now.** Rule of Three guards against inventing a shared thing
before the pattern is visible. Copies that were once the same and are no
longer do not raise that question: one is already wrong and nobody knows
which. Reconciling them is how you find out; waiting for a third fixes
the bug once and leaves it live in the other copy. **A diverged pair you
merely found is §1.7's — surface it.**

**Unless a compatibility promise pins the difference** — recorded demos, a
file format, a wire protocol. Then the difference stays; the copies may
still merge if each keeps its exact behaviour. A comment on each copy the
promise pins names the promise and the input on which the copies differ.
**Disagree means behave differently**; a stale comment is §3's.

Breach: two implementations of one behaviour that disagree, one of which
your change touches, left disagreeing with no comment naming such a
promise and input.

**A PRIVATE helper with one call site is duplication in the other
direction.** It adds a layer to read through and a name promising
generality nothing uses. Inline it. **Rule of Three decides whether to
create an abstraction; this decides one that already exists**, so the two
never rule on the same case and a helper that has reached two call sites
is neither's business. **One you merely found is §1.7's — surface it.**

**Private** means nothing outside this project is meant to call it — not
exported, not documented as an interface, not required by a framework or
the language. **Reachability is not the test**: in several languages
every module-level name is importable, which would make nothing private.

Breach: a private helper your change touches, reached from one place
after your change.

**Each repair above is part of the request that reached the code** — so
each is §1.7's *refactoring to satisfy the request*, not its *adjacent*
branch.

### 1.4 Six-month test

If someone opens this file six months from now, can they read the
change and understand *why* the code looks this way without the
author? If not, it's too clever or too long.

### 1.5 Use latest stable library + current idioms

Prefer the latest stable release of an external library. When
calling into it, use the idiom current for *that* version — not the
one you remember. `dependencies.md` §1 owns when a project may hold
one back.

***That version* is the oldest release your project still requires, not the
newest it happens to build against.** Where the two differ — a declared minimum
and a newer local build — an idiom the minimum lacks will not compile for
everyone who can build you. Declaring no minimum makes them the same and the
question does not arise. Reported 2026-09-26 by a project requiring Qt 6.2,
building against 6.11, and guarding the floor in its pre-push hook: nothing here
said which version the idiom should be current for.

**Check before writing, rather than recalling.** A stale idiom
still compiles, which is exactly why it survives: nothing fails,
and the codebase ages a little. Where a language has aged visibly,
`languages/<name>.md` lists its retired spellings; the library's own
current documentation covers the rest.

**A bump and the idiom refresh ship together, and the refresh is part of
the bump's request** — so it is §1.7's *refactoring to satisfy the request*,
not its *adjacent* branch. Upgrading a
dependency and leaving the calling code in the previous era's
style means the refresh never happens. Where a bump genuinely
needs no caller change, say so in the commit rather than leaving
it unsaid.

### 1.6 State an assumption; do not build on it

When the code could reasonably go two ways and the answer is not on disk,
**say so before writing** — in the conversation, not in a comment inside the
diff.

**The asymmetry is the whole reason.** Someone who reaches an unspecified
case asks. An agent invents one, confidently, and the result is
indistinguishable from a correct one until something checks — so the gap does
not surface as a question, it surfaces as work built on a guess nobody made
deliberately. By then it is in several files rather than one.

The trigger is noticing yourself write *"I'll assume"*, *"presumably"*,
*"this is probably how it works"*. Each is the signal to verify or to ask —
never to continue. `~/.claude/workflow.md` § 2 states the same asymmetry for the design
gates; this is it at the moment of writing a line.

Skip for the obvious: a typo, a one-liner, a case where either reading
produces the same code.

### 1.7 Surgical changes — every changed line traces to the reason you are here

A diff should contain the change that was asked for and nothing else.

- **No drive-by reformatting** while fixing something unrelated — quote
  style, whitespace, import order, added type hints.
- **No rewriting working code into your preferred idiom.** Match the file's
  existing style even where you would write it differently. (Refactoring *to
  satisfy* the request is the request; refactoring *adjacent* to it is not.)
- **Do clean up orphans your own change creates** — a now-unused import,
  variable or helper.
- **Do not delete pre-existing dead code without being asked.** Surface it
  instead: *"`legacy_foo()` is unreferenced — leave or remove?"*
  Commented-out code already in the file counts as dead code here; § 1.2
  governs only what you add.

**The cost is not tidiness, it is review.** An unrelated line in a diff has to
be read, understood and cleared by whoever reviews it, and it dilutes the
change that mattered. On a fix pass it is worse: a repair that also reformats
is a repair nobody can verify at a glance, and unverifiable repairs are how a
review loop stops converging.

### 1.8 One file, one reason to change

**A file that changes for several unrelated reasons is harder to review, riskier
to edit, and slower to work on concurrently.** So a file should hold **one
reason to change**.

**This is not a mandate to split, and the same test is what stops it.** Two
functions that always change together are ONE reason to change and belong
together. Splitting them gives every later task two files to open and buys
nothing. **A file per function is the failure, not the goal.**

**Where new code brings a second reason to change, its own file is the
default.** That is the moment this rule decides something — not whether
to split what exists, but where to put what you are adding. It stays a
default rather than a breach, because a shared file is not forbidden.

- **The test is co-change, not size.** A long file that only ever changes for
  one reason is fine. A short file that changes for three is not.
- **Read the history rather than guessing.** `git log --follow -- <file>`
  says what a file has actually changed for. Where the reasons are one story,
  leave it alone.
- **A split is a change, so § 1.7 governs it.** Refactor because the seam is
  wrong, not because you were passing through.
- **Do not split what the language binds.** A type and its methods, a struct
  and its serialiser: separating those trades one wait for an import cycle and
  two files that must still change together.

**Concurrent sessions are why this now has a price, and the price is
throughput rather than correctness.** Where several sessions work one project from
separate worktrees, two of them on one file are two branches, and the merge
reconciles them — cleanly where the regions differ, with a visible conflict
where they do not. **A shared file is not forbidden and this is not a
correctness rule.** What it buys is throughput: ordering two overlapping tasks
costs one wait; running them concurrently costs a reconciliation, or that
task's work twice where the rebase will not resolve mechanically.

### 1.9 Generated output is not hand-edited

Change a generated file by changing the generator's input. A hand edit
survives until the next run and is then reverted, silently and by a
tool nobody was watching. The edit is not rejected; it disappears.

Where the edit is right, the generator is wrong. Fix it there, and the
correction holds for every later run.

A conformer can only obey this where the file says what it is, **so a
generator marks its output**: a "generated — do not edit" line in the
opening lines, wherever the format can hold a comment. Where it cannot —
binary, JSON, minified output, a verbatim copy — a README or `CLAUDE.md`
beside the output says so; the generator's own header is not beside it. A
copy published elsewhere is declared at its destination. A lockfile named
by its ecosystem declares itself. A dated measurement snapshot is a record,
not generated output. This binds from 2026-09-27 (user ruling, CFG-0591):
existing unmarked output is marked when its generator is next changed.

**The input of record may live outside the repository** — a store, a
database, a remote API. So output changing without it in the same commit
is not evidence of anything. What shows a hand edit is output that no
longer matches what the generator produces.

Breach: a hand edit to generated output that declares itself, or that
the project lists; or a generator changed since 2026-09-27 that still
writes output it could mark and does not.

## 2. Error handling

- **Validate at boundaries, trust inside them — except a path, which is
  re-resolved and re-confirmed inside every open.** Which points are
  boundaries, and what validating one means, is `security.md` §1
  and §3 — stated there rather than twice.
- **Catch the failure you can name, not everything.** A handler
  that catches every failure catches the ones you did not predict
  and hides them. Catch the specific one you can actually do
  something about.
- **Surface what you did not expect.** A swallowed error is a
  defect that will be reported later as something else entirely,
  by a user, with no trace of where it began.
- **Handle where you can act; propagate where you cannot.** Code
  that catches an error it has no answer for is deciding on behalf
  of a caller that knew better.
- **Do not write paths that cannot happen.** A guard against a
  state the call site makes impossible reads as though that state
  is possible, and the next person preserves it forever.
- **An error a user sees names what failed and what they can do.**
  A message that only names the internal operation is a message
  they cannot act on.

## 3. Comments

Default to **no comments**. Only add one when the WHY is
non-obvious:

- A hidden constraint (`// gpg is single-threaded; serialise here`).
- A subtle invariant (`// must run before m_grid is freed`).
- A workaround for a specific bug (`// QTBUG-79126: frameless +
  modal drops clicks on Wayland — fall back to event filter`).
- Behaviour that would surprise a reader.
- A cost that is not obvious from the code (`// O(n²) — fine to a
  thousand rows, hopeless past a million`), which §6 requires.

Don't:

- Explain WHAT the code does — well-named identifiers do that.
- Reference the current task / fix / callers ("used by X", "added
  for Y") — those belong in the commit body. An item ID may label a
  why-comment; it may not be the comment.
- Point at a line (`see r_segs.c:530`). Lines move and nothing says so; name
  the symbol.
- Write multi-line block comments or paragraph docstrings. Banners already
  in a file stay (§ 1.7); a comment you add follows this section.

**A documentation comment is not a comment, and this section is not
about it.** A docstring or `///` block that a tool extracts is part of
the published interface: one line saying what a caller gets is right,
because that line is the contract, not an explanation of the body. The
prohibition above is on narrating a body. Anything past that one line is
the paragraph form, which is still the anti-pattern. Whether the
language has such a comment, and how it is written, is
`languages/<name>.md`.

Document a new option, field or exported function where its neighbours
are documented. Nothing checks this but a reader of the diff.

## 4. Naming

A name's job is to tell the next reader what a thing **is**, or what it
**does**, without opening it. That job is identical in every language.

**Casing is not.** `snake_case`, `camelCase`, `PascalCase` and the rest
are settled by each language's own ecosystem — or, where a language has
no single one, by the project, recorded once and held. Code that fights
its ecosystem reads as foreign in its own community. So this section says
*what a name must communicate*; `languages/<name>.md` says *how to spell
it*. The examples here are written as words rather than in a casing,
deliberately.

| Thing | Name it as | Test |
|---|---|---|
| **Function / method** | an action — a verb phrase (*parse colour*, *apply theme*) | Does it read as an instruction? |
| **Class / type** | a thing or a role, never an action (*colour parser*, *retry policy* — not *parse colour*) | Can you put "a" or "the" in front of it? |
| **Variable** | what it holds — a noun phrase (*current tab*, *grid size*) | Would the name still fit if you printed the value? |
| **Boolean** | a claim that is true or false (*is ready*, *has focus*, *can retry*) | Does it answer a yes/no question? |
| **Constant** | its meaning, never its value (*max retries*, not *three*) | Would the name still be right if the value changed? |
| **File** | its main export — a file holding one class takes that class's name | |
| **Directory / module** | the subject it groups | Singular, unless it holds a collection of peers |

Rules that hold in every language:

- **Avoid abbreviations** except universally-known ones (`url`, `id`,
  `db`). Prefer *temperature* over *temp* anywhere *temp* could be read
  as *temporary*.
- **No type prefixes.** `strName`, `iCount` and their kin encode what
  the type system already knows, and start lying the moment the type
  changes. A member-field marker like `m_` is a *scope* marker, not a
  type prefix — fine where a project uses one, provided it uses it
  everywhere.
- **Filler words are a design smell, not a style one.** `Helper`,
  `Util`, `Data`, `Info`, `Object`, and often `Manager`, usually mean
  the thing has no single responsibility yet. Rename the concept, not
  the identifier.
- **Match the file you are in.** A file that has used one convention for
  400 lines keeps it, even where this section would have chosen
  otherwise. Consistency within a file beats correctness across the
  repo; raise the mismatch separately rather than fixing it inside an
  unrelated change. **Except a database schema, which is read as one
  object and not file by file** — `domains/database.md` §3a owns it and
  requires one choice held across the whole schema. Without the
  exception a schema split over several files can end up half singular
  and half plural with both halves compliant, which is exactly the
  confusion that rule exists to stop.
- **Name for someone who has never seen the file.** The test is not "is
  this name accurate" — it is "could a stranger guess what this does
  from the name alone".

## 5. Language and framework notes

**They are not in this file.** Each language has its own:

```
languages/asm.md      languages/cpp.md      languages/python.md      languages/qt.md
```

Read `coding.md` always; read a language file only when the project uses
that language. A Python project has no reason to load C++ rules.

**A C project reads `languages/cpp.md`.** There is no `c.md`, and that is
deliberate rather than a gap: the rules the two share — the range-guard
class in particular — would become two copies that drift, which
`documentation.md` § 2.1 forbids. It gives the C spelling where the two
share a rule and differ in how it is written; the rest of that file is
C++ and says so. **Named here
because a C project looking for its own file finds none and would
otherwise read nothing.**

A language file carries the version floor, the casing convention, the
current idioms, the spellings of this file's, `testing.md`'s and
`security.md`'s general rules — §7 owns where a security one goes — and
— where the language has aged
visibly — its retired spellings. That last part matters: an idiom that no
longer errors is how a codebase quietly becomes a museum. Write a
retirement as *this over that* in the idiom list; give it a section of
its own where there are enough to list, and split those that still
compile from those the build now rejects — the build catches the second
group, so only the first costs review time (`qt.md`).

A framework with its own conventions gets a file too (`qt.md`). It
carries only what differs from its language's file, and wins over that
file for code written in the framework.

**Adding a language:** a project writing in a language with no file here
authors one before it starts, because §4's recorded casing choice and §7's
safe-API spelling both delegate to it. Copy the shape of `cpp.md` or
`python.md`. Do not add a section here.

## 6. Performance

- **Profile before optimising.** Make it work, make it right, make
  it fast — in that order. An optimisation with no measurement
  behind it is a guess that costs legibility either way.
- **Algorithmic shape beats micro-optimisation.** A nested scan
  over the same collection will outgrow every constant-factor
  saving; look there first.
- **No cache without a measured hit rate.** A cache adds a second
  source of truth and a class of staleness bug, and pays for
  neither unless it is actually being hit.
- **Do not pessimise, either.** Where the cheaper form is equally
  clear — avoiding a needless copy, reserving a known size,
  batching I/O instead of looping it — take it. That is not
  premature optimisation; it is not being wasteful for no reason.
  How each is spelled is in `languages/<name>.md`.
- **State the cost where it is not obvious.** An operation that is
  fine for a hundred items and hopeless for a million should say
  so, next to the code, not in someone's memory.
- **Share the machine.** Many sessions, test runs and the desktop
  share one machine. Code that sizes itself to the whole machine
  takes it from all of them. Helper scripts, tools and test setups
  follow four rules:
  - **Cap the workers at 4.** Never start one worker per core by
    default: not a pool, not a test runner, not `make -j`. A run that
    holds the machine alone may go higher (`CLAUDE.md` rule 17c).
  - **Stream large data.** Read a large input in pieces. Keep only the
    results you need, not every row on the way to a count.
  - **A long-lived helper waits, it does not poll.** A tray, watcher or
    server blocks on an event or sleeps between checks. It holds no
    cache that grows without bound.
  - **Use the GPU only when the task needs it**, and take the shared
    GPU lock for a timed run (`know_how` topic
    `shared-gpu-timed-run-lock`).

  How to run heavy work at low priority is `CLAUDE.md` rule 17c.
  Nothing checks these rules. `rg -n 'cpu_count|-n auto'` finds the
  commonest breach.

## 7. Security

**Not in this file — see `security.md`.**

Security is not a coding topic. Most of it happens outside a source
file: in the repository, the release, the config, the dependency
manifest, the log stream. A handful of code-level bullets here could
never cover it, and projects that needed more wrote their own.

The code-level rules that used to sit here — validate at the boundary,
argument lists never shell strings, atomic writes, owner-only
permissions on secret-bearing files, resolve paths inside every open,
never log a credential — are in `security.md`, stated once and in
context. **`security.md` states them in a way that usually needs no per-language
spelling.** Where a language genuinely needs one — an API that is the safe
one, a flag that must be set — it goes in that language file, in its idiom
list and its What-checks-this table. **This section does not enumerate those spellings**: a second copy of a list the language files already hold is one more
thing to keep true, and it was wrong within a day of being written.

## 8. Anti-patterns

Each of these is something that looks like care and is not.

- ❌ **"Just in case" handlers that swallow every failure.** Not
  caution — a way to be told about a bug months later, by a user.
- ❌ **Dead branches and compatibility shims kept for callers that
  no longer exist.** The next reader cannot tell them from live
  code and will maintain them. Delete the one your own change
  orphaned; one you merely found is §1.7's — surface it.
- ❌ **Half-finished work behind a flag.** Two code paths, one of
  which nobody exercises, and no record of which is real.
- ❌ **Renaming an unused variable your own change orphaned instead
  of deleting it.**
- ❌ **A deferral comment with nothing tracking it.** If it matters
  it is a roadmap item; if it does not, delete the line.
- ❌ **Hardcoded paths and unexplained numbers.** A literal with no
  name cannot be searched for, and nobody dares change it.
- ❌ **Explaining what the code does** where a better name would.
- ❌ **Wildcard imports and namespace-wide inclusions**, which make
  it impossible to see where a name came from. Each language's
  spelling of this is in `languages/<name>.md`.

## What checks this

| Rule | What catches a breach |
|------|----------------------|
| §1.1 shortest correct implementation | **nothing mechanical** — a code review, the only reader that can raise "shorter would have worked" about an alternative nobody wrote |
| §1.2 no workarounds without a root-cause fix | **`Partial:`** `check-code`'s language sweep, a static-analysis check. Measured unconfigured on `ruff` 0.16.8: `E722` and `S110` fire, `S110` being §1.2's own `try/except: pass`, and `ERA001` finds a commented-out branch once selected. **Nothing** catches a silently loosened condition, or a skipped test naming no tracked cause |
| §1.3 reuse before rewriting | **nothing mechanical** for the general case — a reviewer who knows the codebase, or `review-readability`'s cold read. A near-duplicate detector finds copied *text*, which is the weakest form of the rule and the one least worth catching. A pair a past fix patched twice shows in each copy's comments and `git log -L`; nothing raises it unprompted |
| §1.4 six-month test | **nothing** — by construction. It asks whether a stranger will understand this later, which nobody present can answer. `review-readability` is the reader who was not there |
| §1.5 latest stable library, current idioms | `dependencies.md` § What checks this owns the answer for both halves — a version-staleness check for what is behind, and a person for the idiom refresh |
| §1.6 an assumption is stated, not built on | **nothing mechanical** — a reviewer asking "how was this decided?", or the user recognising a choice they never made. The assumption is invisible once the code exists, which is the failure |
| §1.7 every changed line traces to the request | **nothing mechanical** — the diff, read by whoever commits it. The cheapest reader in this table and the one most often skipped, and no tool separates a reformat from a fix |
| §1.8 one file, one reason to change | **nothing mechanical** — `write-code`'s per-edit row asks the question at the seam, and nothing compels it. `git log --follow -- <file>` shows what a file HAS changed for; no tool decides whether those are one reason or three |
| §1.9 generated output is not hand-edited | **`Partial:`** re-running the generator and comparing its output to the committed file, wherever the run is reproducible — for a store-backed `ROADMAP.md`, `roadmap_query` `check_sync:true` read-only, or `roadmap_log` `op:"render"` under `dry_run`. **Nothing** catches it where the generator cannot be re-run from the repository alone |
| §2 error handling | **`Partial:`** `check-code`'s language sweep flags swallowed exceptions and ignored return values where the language supports it, and `security.md` § What checks this owns the boundary half. **Nothing** catches an error message that fails to say what the user can do, a guard against an impossible state, or a handler deciding for a caller that knew better |
| §3 comments explain why, not what | **`Partial:`** the Ants MCP verb `comment_claims` decides three kinds by lookup (`missing_quotation`, `dead_reference`, and `unknown_ticket`, a ticket id not on the roadmap). **Nothing mechanical** decides the rest — a reader, such as `review-readability`. The failure mode is a comment that was true when written and now describes code that changed underneath it |
| §4 naming — what a name COMMUNICATES | **nothing mechanical** — a reader applying the stranger test, such as `review-readability`. Abbreviations, type prefixes (`strName`) and filler words (`Helper`, `Util`, `Data`) are judgements no checker makes. This is §4's own subject |
| Casing — `languages/<name>.md`'s subject, not §4's | **`Partial:`** each language file states its own answer, with its own codes. **Nothing** catches that the choice is recorded and held |
| §5 language notes stay in `languages/`, and a new language gets a file first | **nothing** — a language-specific section added to this file reads exactly like the rest of it, and nothing notices a project writing in a language with no file at all |
| §6 performance | **`Partial:`** `check-code`'s language sweep catches some allocation-in-loop and copy-by-value cases, and `cpp.md` records `-Wpessimizing-move` arriving with `-Wall`. `review-code --performance` asks algorithmic shape, reporting candidates with how to measure each; `ci-gate --trend` reports a gate step that got slower. **Nothing** catches a cache nobody measured, checks that a profile came first, or that a non-obvious cost is stated in the code |
| §7 security | **`Partial:`** `security.md` § What checks this owns the answer and states its own error budget. **Nothing** catches this section's OWN rule — a code-level security bullet re-added here, or a language spelling filed outside that language file |
| §8 anti-patterns | **`Partial:`** per item, each checked by whichever analyser covers it — `python.md` answers the wildcard-import bullet with `ruff` `F403`, selected. **Nothing** catches half-finished work behind a flag, a deferral comment with nothing tracking it, a hardcoded path or unexplained number, or a renamed orphan that should have been deleted |

**An analyser row is usually conditional on the project selecting the
rule family, and not always** — some rules arrive on by default, as the
§1.2 and §6 rows record. So a project configuring nothing is not wholly
unenforced, and one configuring a family is not wholly covered. Check
your own toolchain rather than assuming either.

**The pattern is worth naming: what is checked is what a tool can decide
without judgement.** Every rule about *relationships* — is this the shortest form,
does this duplicate something elsewhere, will this read in six months —
is uncheckable, and those are the rules this standard exists for. That
is an argument for spending review attention there. **It is not an
argument for saving it on the rest**: every `Partial:` row above names
what it misses, and `security.md` states an error budget of its own.

## Cold-eyes loop log

Rows live in `docs/reviews/coding-loop-log.md`.
`documentation.md` § 9.1 owns the form.
<!-- MIRROR END -->
