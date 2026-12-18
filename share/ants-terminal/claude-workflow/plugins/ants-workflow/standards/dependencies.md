<!-- ants-dependency-standards: 1 -->
# Dependency Standards — v1

**Rule history: [`docs/history/dependencies.md`](../docs/history/dependencies.md).**

**Status:** v1 (2026-08-08).

**Purpose: so that every dependency sits at a version somebody chose,
for a reason that is still on record.**

Every rule here traces to that sentence. The failure this prevents is
not "being out of date" — it is **being out of date without knowing
why**, where nobody can tell a deliberate hold from neglect, and so
nobody dares move it.

Governs `Kind: chore` dependency work, and applies to every project.

---

## 1. Latest stable, by default

A dependency tracks its latest stable release unless there is a recorded
reason it cannot. Not the newest pre-release, and not the version that
happened to be current when the project started.

**This is a security rule as much as a feature one.** Most fixed
vulnerabilities are never announced loudly; they ship inside an ordinary
release and are only visible to someone reading the changelog. A project
that upgrades on features alone is choosing which fixes it receives, by
accident.

The default matters more than it looks: **a version nobody chose is a
version nobody can defend.** When something finally forces an upgrade —
an advisory, a platform drop — the project meets years of change at
once, under time pressure.

**Holding is permitted only where the newer version *explicitly* breaks
a feature and there is no other way to keep it.** Not because a bump
looks risky, not because nobody has tried it, and **not because the
migration takes work**: a bump that needs a migration is done. Settled by
the user 2026-10-12.

## 2. What counts as a dependency

Everything the build or the running program relies on and does not own:

- **Libraries and packages** — the obvious case.
- **Language runtimes and toolchains** — the compiler, the interpreter,
  the SDK.
- **CI actions, runner images and container bases.** These go stale
  quietly and are deprecated on somebody else's schedule; a soft warning
  today is a hard failure later.
- **Lockfiles** — a snapshot, not an archive. Committed, so a change in
  what executes shows up in a diff.
- **Developer tooling that shapes output** — formatters, linters,
  generators. A version change here rewrites files.

If a version string exists anywhere in the project, it is in scope.

## 3. A hold is a decision, and it is written down

Holding a dependency below its latest release is legitimate. Holding one
*silently* is not.

**A hold never covers a known vulnerability.** An advisory naming the held
version makes it [security.md](security.md) §9's: fixed now, the hold
re-decided around the patched release.

**Every hold has a ledger entry.** Independently, every project on this
machine that wrote a dependency standard invented this same artefact
under a different name. That unanimity is why it is the centre of this
one.

**The ledger is `docs/dependency-holds.md`**, unless the project's
`CLAUDE.md` names another path. `check-dependencies` reads it there.

A ledger row carries:

| Field | Why |
|---|---|
| **What** is held | the dependency |
| **Held at** which version | what the project actually runs |
| **Broke at** which version | **the retest trigger — see below** |
| **What breaks** | the concrete failure, not "compatibility" |
| **What would release it** | the condition that ends the hold |
| **When** it was decided, and when last retested | so a stale hold is visible |

### The broke-at version is the mechanism

Recording *which version broke* turns a hold from a permanent fact into
a testable claim: **once a release newer than the broke-at version
exists, the hold is due for a retest.** Upstream may well have fixed it,
and nobody would otherwise look — the hold's own existence is what stops
anyone trying.

So a hold is never simply carried forward. Each sweep asks, for every
row: is there anything newer than the version recorded as broken? If
there is, test it. Either the hold is released, or the row's broke-at
version moves up and the record is true again.

**Record what fails, precisely enough to retest it.** "Breaks the export
dialog" can be checked in a minute by someone who was not there.
"Incompatible" cannot be checked at all, and becomes a hold nobody can
ever lift.

**A hold with no release condition is permanent by accident.** Where the
honest answer is "when someone has time to do the migration", it is not
a hold (§1): do the migration.

**A lockstep coupling that holds nothing back today is not a row.** Two
packages that must stay on matching versions get a comment beside the
pin, naming the coupling. It becomes a row the day it holds a version
back.

## 4. A floor is not a hold

A **minimum supported version** — "requires Python 3.10 or newer",
"C++20 or newer" — is the opposite of a hold. It says how far *back* the
project supports, while still tracking forward.

Do not put floors in the hold ledger. Mixing them makes the ledger read
as a list of problems when half of it is deliberate reach, and the real
holds get lost among them.

## 5. Check, don't wait

Waiting until something breaks means every upgrade happens at the worst
moment, in a batch, under pressure.

- **Sweep on a cadence the project records**, the way §7 has each project
  record where its version strings live — kept in the project, not here,
  because the right interval differs by how fast a project's ecosystem
  moves. **Absent a recorded cadence, the default is every release
  cycle.** And at natural moments besides: adding a dependency to a
  manifest, or touching a CI workflow for any other reason. If you are
  already in the file, look at the pins on the way past.
- **Every sweep walks the hold ledger too**, checking each row's
  broke-at version against what is now released (§3). A sweep that only
  looks at unheld dependencies never revisits the ones most likely to be
  stuck.
- **The cheap version is one command per ecosystem** — each has a way to
  report what is behind. Run it, and report what it found.
- **Surface, then ask.** A sweep reports; it does not bump on its own.
  Which upgrades are safe to take is a judgement about this project.
- **Except a known vulnerability, which does not wait for the ask.**
  Where a sweep turns up an advisory naming a version you ship, it stops
  being a version question and becomes [security.md](security.md) §9's —
  fixed now, ahead of queued work. Being behind is not urgent; being
  exploitable is.

## 6. A bump is not just a version number

Raising a version and leaving the calling code in the previous era's
style means the idiom refresh never happens, and the codebase becomes a
museum of things that work because they compile.

- **The bump and the caller updates ship together.** `coding.md` §1.5
  and `languages/<name>.md` own what "current idiom" means.
- **Where a bump genuinely needs no caller change, say so** in the
  commit rather than leaving it unsaid — otherwise nobody can tell the
  check from the omission.
- **One dependency per commit** where the versions allow it. A batch
  bump that breaks something gives you no way to bisect which.
- **Read the changelog between the versions**, not just the newest
  entry. The break is usually in a version you skipped.

## 7. Where the versions live

Each project records **where its version strings are** — manifests,
lockfiles, CI workflows, container files, packaging metadata, docs that
quote a requirement.

Kept in the project, not here, because it is project-specific. Kept at
all, because a version that lives somewhere nobody enumerated is the one
that gets missed.

## 8. This standard carries no version numbers

Several of the standards this one was drawn from ended with a section
naming the project's current versions, or the candidates for the next
sweep, dated. All of them were stale.

**A standard states policy; it never snapshots state.** Current versions
belong to the tooling that can read them live, and a sweep's findings
belong in its report or a roadmap item. A number written into a standard
is wrong from the first bump and nothing announces it.

## 9. Anti-patterns

- ❌ A pin *below the latest stable release* with no reason next to it.
  A lockfile and a pin at latest stable are not this — §2 requires the
  first and §1 the second, so the unscoped form condemned both.
- ❌ A hold with no condition that would end it.
- ❌ "Compatibility" as the recorded reason.
- ❌ A hold that records no broke-at version, so nothing can trigger a
  retest.
- ❌ Carrying a hold forward across sweeps without retesting it.
- ❌ Holding because a bump looks risky, rather than because a specific
  newer version was tried and broke something.
- ❌ Floors filed as holds.
- ❌ Bumping only when something breaks.
- ❌ Bumping the version and leaving the calling code as it was.
- ❌ Ten dependencies in one commit.
- ❌ A lockfile that is gitignored.
- ❌ Pinning to a moving tag and calling it a pin.
- ❌ A current-versions table inside this or any standard.

## What checks this

| Rule | What catches a breach |
|---|---|
| What is behind (§1, §5) | `check-dependencies`, a version-staleness check — it runs each ecosystem's own outdated command |
| A known vulnerability, held or not (§3, §5) | `security.md` § What checks this owns the answer |
| Lockfile committed (§2) | the repository — a missing one is visible |
| Every version-bearing file found (§7) | **`Partial:`** `cut-release` Phase 1c runs the recipe's `post_check`, a version-drift check. **It reads the recipe**, so a version-bearing file the recipe never names is invisible to it — [versioning.md](versioning.md) § 7's row owns that half |
| Hold has a reason and a release condition (§3) | **nothing mechanical** — the ledger is read |
| Idiom refresh shipped with the bump (§6) | **nothing mechanical** — review, or a linter that knows the retired spellings |
| A newer-than-broke-at version exists (§3) | `check-dependencies`, a hold-expiry check — it walks the ledger against the ecosystem's release list. Mechanical only where the ledger records the version |
| The retest actually happened (§3) | **nothing mechanical** — the last-retested date is the only trace |

The three unchecked rows are this standard's honest error budget. The
last is the one that quietly turns a hold into a permanent fact.

## Cold-eyes loop log

Rows live in [`docs/reviews/dependencies-loop-log.md`](../docs/reviews/dependencies-loop-log.md).
`documentation.md` § 9.1 owns the form.
