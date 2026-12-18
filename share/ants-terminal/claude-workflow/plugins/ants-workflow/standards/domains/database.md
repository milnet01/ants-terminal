<!-- ants-domain-database: 1 -->
# Databases — domain notes

**Rule history: [`docs/history/database.md`](../../docs/history/database.md).**

**Purpose: so that a user's data survives every future version of the
code that reads it.**

Read when the project stores data in a database. Everything here traces
to that sentence, and the sentence is what makes databases different
from the rest of the codebase: **code can be rewritten freely, data
cannot.** A bad function is replaced in an afternoon. A schema change
that loses a column is permanent for everyone who already upgraded.

Engine-agnostic. Where an engine's own behaviour matters — and it often
does — that belongs in the project's notes, not here.

---

## 1. The schema is a contract

Treat it like one. Other things bind to it: queries, exports, backups
users have taken, another program reading the same file, the next
version of your own code.

- **Design it before writing the first query**, and record it where a
  reader can find it. A schema that only exists as a sequence of
  migrations has to be reconstructed by replaying history.
- **Changing it is a breaking change** unless nothing outside the
  database can observe the difference. **A schema change anything outside
  the database can observe is spec-worthy work** under `spec-format.md`
  §1, which lists a new on-disk shape under *hard to reverse*; one nothing
  can observe is not, and §1's own skip test governs it like any other
  small change.

## 2. Migrations

- **Forward-only, numbered, and applied in order.** The database records
  which have run.
- **Never edit a migration that has shipped.** Someone has already run
  it; editing changes what *new* installs get and leaves existing ones
  silently different. Fix it with another migration.
- **Every migration is tested against a copy of real data**, not against
  an empty schema. Migrations that work on an empty database and fail on
  a populated one are the normal case, not the exception.
- **Destructive steps get a backup first**, taken by the migration
  itself rather than assumed.
- **Additive changes before destructive ones.** Add the new column,
  backfill it, switch the code over, and only then drop the old one —
  across separate releases where users may skip versions.
- **A migration whose effect cannot be undone by hand says so**, so
  nobody plans a rollback that will not work. This is about a *manual*
  restore, not a runner feature: the runner is forward-only per the first
  bullet, so no migration carries a down-step to be found. Data moved can
  be moved back; data dropped cannot, and that is what the note is for.

## 3. Let the database enforce what it can

Constraints declared in the schema hold no matter which code path writes
— including a future one nobody has written yet, and a human at a
console.

- **Primary key on every table.**
- **Foreign keys declared**, with the deletion behaviour stated rather
  than left to default. On engines where enforcement is opt-in, turn it
  on explicitly at connection time; a declared-but-unenforced foreign
  key is worse than none, because it reads as a guarantee.
- **`NOT NULL` unless absent is genuinely meaningful.** Nullable-by-
  default columns push the question to every reader forever.
- **Unique constraints for things that are unique**, rather than a check
  before insert — which is a race, not a constraint.

## 3a. Naming

`coding.md` §4 governs; the database specifics:

- **Tables** — the thing one row *is*. Pick singular or plural, and hold
  it across the whole schema; mixing them means every query is a guess.
- **Columns** — what the value means, not its type. No type suffixes.
- **Booleans** — a claim (`is_archived`), so a query reads as a
  sentence.
- **Timestamps** — say what happened (`created_at`, `deleted_at`), and
  record the timezone policy once for the whole schema rather than per
  column.
- **Foreign keys** — the referenced table plus its key, so a join is
  obvious without opening the schema.
- **Indexes** — named for the query they serve, so an unused one can be
  identified later.

## 4. Queries

- **Parameterised, always.** Never assembled by string concatenation or
  a formatter, not even for a value you are certain is an integer.
  `security.md` §3 owns the reasoning.
- **Ask for the columns you need**, not everything. Selecting everything
  breaks silently when the schema grows and hides what the query
  actually depends on.
- **One query, not one per row.** A loop issuing a query per item is the
  most common performance defect in data code, and it looks perfectly
  reasonable while the test fixture has three rows.
- **Bound what can grow.** A query with no limit is fine until the table
  is large, and by then it is in production.

## 5. Transactions

- **The atomic unit is the user's action, not the statement.** If one
  thing the user did requires three writes, all three commit or none do.
- **Keep them short, and do no I/O inside one** — no network calls, no
  waiting on a user. A transaction held open across a prompt blocks
  every other writer.
- **Handle the write-conflict case explicitly.** Concurrent writers are
  normal; deciding what a loser does is part of the design, not an
  error path to add later.

## 6. Indexes

- **Added with the query that needs them**, in the same change, so the
  reason is visible.
- **Measured, not assumed.** Ask the engine for its plan rather than
  reasoning about what it ought to do.
- **They are not free** — every index is paid for on every write. An
  index nobody's query uses is pure cost.

## 7. Durability

- **The user's data has a backup path, and it has been restored from
  at least once.** A backup never tested is a belief, not a backup.
- **Corruption is a case to handle**, not an impossibility. Power loss
  mid-write happens; say what the application does when the file will
  not open.
- **Know where the file lives** and that it is somewhere the user's own
  backups will find.

## 8. Anti-patterns

- ❌ Editing a migration that has already shipped.
- ❌ Testing migrations only against an empty database.
- ❌ Dropping a column in the same release that stops using it.
- ❌ Enforcing in application code what a constraint would enforce
  everywhere.
- ❌ Declaring foreign keys on an engine where enforcement is opt-in
  **without turning it on at connection time** — §3 wants both, and the
  declaration alone is what reads as a guarantee it is not.
- ❌ A query per row inside a loop.
- ❌ Selecting every column out of habit.
- ❌ A transaction that waits for the user.
- ❌ Storing a duration, a date or an amount of money without recording
  its unit anywhere.
- ❌ Treating the database file as an implementation detail — it is the
  part users cannot replace.

## What checks this

| Rule | What catches a breach |
|---|---|
| Parameterised queries (§4) | `check-code`'s language sweep (`semgrep`, `bandit`, `ruff`, `cppcheck`), a static-analysis check |
| Migrations run in order, once (§2) | the migration runner itself |
| Constraints hold (§3) | the engine, at write time — if they are declared and enforced |
| Migration works on real data (§2) | a test that runs it against a populated copy |
| Query-per-row (§4) | **nothing mechanical** — found by profiling or review |
| Backup restores (§7) | **nothing mechanical** — an actual restore, deliberately |
| Schema is documented (§1) | **nothing mechanical** |

The last three are this standard's honest error budget, and the backup
row is the one that costs most when it fails.

## Cold-eyes loop log

Rows live in [`docs/reviews/domains-database-loop-log.md`](../../docs/reviews/domains-database-loop-log.md).
`documentation.md` § 9.1 owns the form.
