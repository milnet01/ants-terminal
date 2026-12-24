# roadmap_migrate_load — the migration load half

Feature contract for **ANTS-3765** INV-1, 2, 3, 4, 5, 6, 11, 12, 13, 14 and 15.
Parent spec: [`docs/specs/ANTS-3765-roadmap-migration-load.md`](../../../docs/specs/ANTS-3765-roadmap-migration-load.md)

That spec's other four invariants — INV-7, 8, 9 and 10 — constrain **store
methods**, not loader behaviour, and are filed with the rest of ANTS-3756's
write-path invariants in
[`roadmap_store_schema`](../roadmap_store_schema/spec.md), where they are
numbered INV-22–25.

**The plans are constructed, never parsed.** ANTS-3757 already owns the
markdown; a fixture-driven test here would exercise its parser again and could
not build the one input INV-1 needs — an off-enum `status`, which the read half's
status vocabulary is total over and therefore cannot emit.

## What this locks

**INV-1 / INV-11 — one project is one transaction, and the project row exists
exactly when the plan committed.** A plan whose *second* of three items violates
a CHECK leaves **no row in any table**: not the project, not the sections, not
the first item, not `id_prefix`. The first item is the point — the shipped
self-committing `putItem()` would have left it behind, along with everything
written before it. Byte-identity of the file is deliberately not asserted: WAL
frames and freelist pages move under a rolled-back transaction.

**INV-2 — a re-run over unchanged source changes no item and writes no
history.** Two legs, and the second is the one that matters. Leg (a) is a plan
whose items all carry ids. Leg (b) carries **none**, which is ~40% of the real
corpus: id-less items cannot be matched by id, and § 2.8 allocates their ids
inside the store while § 5 forbids writing them back to source, so the second
run sees the same bullets id-less again. Matched by id alone every one of them
is re-inserted with a fresh id and its predecessor orphaned — the corpus
duplicated on every pass. Leg (a) passes against a loader with no id-less rule
at all, which is why it cannot be the only leg.

**INV-2, the ambiguous id-less group.** Two plan items sharing a headline in
one section, loaded **three** times: the store must hold three items throughout.
Three loads and not two, because the failure this locks is *unbounded growth* —
two runs show a difference, only a third shows a trend. § 2.6.1 originally
refused to match an ambiguous group at all, which made every re-run insert a
fresh copy and orphan its predecessor, for ever. The `ambiguous_rematch` note
must still fire: the pairing rests on order alone and the reader should know.

**INV-3 — a re-run never clears a field the plan does not carry.** `milestone`
and not `priority`: a source file can carry a priority.

**INV-4 — an item absent from source is deleted and reported (ANTS-5287).**
Four items load; an intervening run edits the fourth's headline so it has a
history row; a run without it deletes its item, element and history rows,
reports `itemsDeleted == 1`, `itemsStored == 4`, one `deleted_item` note and
no orphan, and leaves the other three filed exactly once. Four, because one of
two would trip INV-17.

**INV-17 — a load deleting more than a quarter of the stored items refuses
unless `acceptDeletions` is set (ANTS-5287).** Two of four: the dry run and the
real run both refuse with `mass_deletion` and `project_refused`, the refused
`Outcome` carries `itemsDeleted == 2`, `itemsStored == 4` and two
`deleted_item` notes, and nothing is written. With the flag both go. One of
four passes without it: the boundary.

**INV-18 — an absent item that a relationship references is kept, and so is
any absent item under `keepAbsent` (ANTS-5287).** Both are counted as orphans,
noted `orphaned_item`, and stay filed once.

**INV-19 — a synthesised row the source starts declaring becomes `parsed`,
and no other origin moves (ANTS-4343).** A stored `synthesised` row re-loaded
under a `parsed` plan origin ends `parsed` with `provenance.id` `asserted`, one
`id_origin` history row, and `itemsUpdated == 1` but `itemsUpdatedGoverned ==
0`; a third load writes nothing. The § 2.6.1 fallback path ends the same way
under the hand-written id. `quarantined` is not upgraded, `parsed` is not
downgraded, and an id-less re-match stays `synthesised` / `migrated`, because
the plan-side check is the loader's, not the store method's.

**INV-20 — a `field_conflict` note carries the item in `Note::id` and only the
column in `detail` (ANTS-4656).** Two items whose asserted `kind` survives a
defaulted re-load raise two notes with `detail == "kind"` and the two ids, in
order; every other note leaves `id` empty.

**INV-5 — ordering is rebuilt, not shifted.** A three-item section re-loaded
**reversed** must succeed, and afterwards the positions are exactly `0..n-1`.
`element` carries `UNIQUE (section_id, position)` and SQLite enforces it per row
as each is written, so an in-place shift fails at the first row whose new
position is still held by one that has not moved. The order assertion puts its
`ORDER BY` **inside a subquery**: a bare `ORDER BY` applies after aggregation
and would not order what `group_concat()` concatenates.

**INV-6 — a rolled-back load allocates no id.** Two legs, each stating its
expected value, because "asserts the high-water" is satisfiable by a test that
asserts nothing: on a first run `id_prefix` holds **no row**; on a re-run seeded
to 41 it still holds **41**.

**INV-12 — a load against an `Interactive` store is refused**, rather than run
against a 5 s deadline that fails only sometimes — which would pass locally and
fail on a loaded machine.

**INV-13 — `dryRun` writes nothing and reports what a real run would have
done.** Compared count by count **excluding `projectId`**, which is a rowid the
dry run rolled back, so any equality there would pass or fail on SQLite's rowid
reuse. The plan carries an id-less item and a narration element so the dry run
has allocation and element writes to report.

**INV-14 — a re-run's `history` rows never collide.** Three loads sharing **one**
`changedAt`, two of them changing the headline, produce `seq` 0 and 1 rather
than a `UNIQUE (item_pk, changed_at, seq)` violation. The trigger is a caller
stamping two runs identically, which is not a misuse.

**INV-15 — a history write refused at the cap does not abort the project.** The
only exception to INV-1, asserted rather than merely written down: with an
injected 8-byte cap the item's new headline still commits, `ok` is `true`, and a
`history_capped` note carries the loss.

## Must fail first

Every invariant was shown RED against the mutation its *Breaks when* clause
names, in two rounds, before the implementation was restored:

- `load()` opening no transaction — the shipped `putItem()` shape → INV-1/11:
  the failed load leaves the project, its section and item A-1 behind.
- the field comparison rewriting every field on every run → INV-2 leg (a):
  `itemsUpdated == 2` and two `history` rows on a run that changed nothing.
- § 2.6.1's id-less natural key removed → INV-2 leg (b): `itemsInserted == 2` on
  the second run, two ids burnt, the first run's rows orphaned.
- `milestone` added to the plan's authoritative set with the "empty does not
  overwrite" exception widened to every field → INV-3: the human edit is gone.
- the rebuild re-filing only the plan's items → INV-4: the orphan ends the
  transaction unfiled and ANTS-3756 INV-20 is false at a commit boundary.
- positions updated in place with `UPDATE element SET position` instead of the
  per-section clear → INV-5: `UNIQUE (section_id, position)` fires on the
  reversed order.
- allocation run before the transaction → INV-6: leg 1 finds an `id_prefix` row
  after a failed load, leg 2 finds 44 where 41 was seeded.
- the `Access` check removed → INV-12 loads happily into an Interactive store.
- the dry run short-circuiting before the writes → INV-13: every count is 0
  against the real run's.
- `seq` restarting at 0 per run → INV-14: the third load aborts on the UNIQUE.
- every `appendHistory()` failure treated alike → INV-15: the whole project is
  rolled back because its audit trail is full.
- the null-slug normalisation removed → the root-section test fails on
  `NOT NULL constraint failed: section.slug`.
- the ambiguous group refused rather than paired by order (§ 2.6.1 as first
  written) → the store holds 3 items, then 5, then 7 across three identical
  loads.

## ANTS-3796 INV-4 — document-order positions (2026-08-03)

Also filed here, because it is a claim about what **the loader writes**, not
about a store method. Parent spec:
[`docs/specs/ANTS-3796-section-record-completeness.md`](../../../docs/specs/ANTS-3796-section-record-completeness.md).

`Ants3796Inv4PositionsAreADocumentOrderPermutation` loads the `baseline`
archive fixture and asserts three things about `section.position`: that the
values are a permutation of `0 … n-1` (dense), that every live-roadmap section
precedes every archive one, and that the archives do not interleave.

Two of those are easy to state vacuously and are not:

- **Dense, not merely distinct.** Asserted here because § 2.1 of the parent
  declines a `UNIQUE (project_id, position)` constraint — a re-run swapping two
  sections would collide mid-update, and SQLite defers only foreign keys. So the
  reachable bug is a loader that numbers per source and restarts at 0 for each
  archive, which produces duplicates that the `(position, slug)` tie-break then
  hides behind a plausible-looking order. Density is what catches it.
- **Live-before-archive, not "earlier index first."** Index 0 *is* the live
  roadmap (`roadmapmigrate.h`), so this is a real ordering claim; phrased as
  "an earlier-indexed source sorts first" it would be true by construction.

Scoped to the **plan's** sections, not the whole table: § 2.3.1 keeps a heading
deleted from a re-run's source, stale position and all, so a whole-table
permutation assertion would be false on any re-run that dropped a heading —
an ordinary re-run, not an error. This fixture is a first load, so the two sets
coincide; the scoping is stated so a later re-run leg cannot be added against a
claim that was never made.

**Must fail first:** the loader numbering per source, restarting at 0 for each
archive → RED, and nothing else in the roadmap suites reddens with it.

## The ones this suite did not catch

**Both were found by running the ten real project roadmaps, not by any
invariant above**, and their regression tests are here because of that.

**The synthetic root section.** A section holding content above the first
heading has an empty slug *and* title, and the read half leaves both
default-constructed — which `QSqlQuery` binds as SQL **NULL** against two
`NOT NULL` columns. Every invariant test names its sections, and a named slug
is never null, so the whole suite was green against a loader that refused any
project with a preamble. Had the insert succeeded it would have been worse:
`slug = NULL` is never true, so `findSection()` could not match it on a re-run,
and SQLite's `UNIQUE` treats NULLs as distinct, so nothing would have stopped a
second root section accumulating per run.

**The ambiguous id-less group.** Same shape of blind spot: every test above
writes distinct headlines, so none built the input — a repeated headline in one
section — that made a re-run grow the store by 15 items and 15 orphans on every
pass of a real project.

**The pattern is worth naming, because it is what a hand-written fixture cannot
do.** These tests each construct the minimal input for one invariant, so they
test the shapes their author thought of; real files carry shapes nobody chose —
a null slug, a repeated headline, a bold label that looks like an id. Sixteen
green tests coexisted with a loader that could not migrate three of ten real
projects. The corpus run in ANTS-3765 § 4 is the check that would have caught
all of them, and it is now part of the spec rather than a one-off.

## ANTS-5662 — a new item with no headline is refused by name (2026-10-12)

The reader keeps an id-bearing bullet whose headline is not in bold, with an
empty headline. Inserted, it died on `NOT NULL constraint failed:
item.headline`, naming no bullet. The load now refuses it, dry run included,
with the bullet's id and `path:line`, and writes nothing. A matched item may
still arrive empty: its stored headline stands, as the ANTS-4522 tests lock.

**Must fail first:** with the check absent, the test fails on the bare SQL
message. With the matched-item exemption absent, the three tests that send an
empty headline for a stored item fail.

## ANTS-5865, ANTS-5867, ANTS-5862 — a failed store read is reported

A read that SQLite refuses is not an answer. A field write reports SQLite's
text rather than "no such item"; `syncConvertedLinks()` returns false rather
than dropping a relates-to row; and a load refuses `project_refused` rather
than filing the id under `unresolved_links`. An id several projects hold is
still unresolved, not a failure.
*Tests:* `Ants5865FailedReadIsNotAMissingItem`,
`Ants5867FailedLookupFailsTheSync`,
`Ants5867FailedEndpointReadKeepsTheRow`,
`Ants5862FailedLinkLookupRefusesTheLoad`.

## ANTS-8083 — a re-run loses nothing it cannot carry

A re-run keeps the stored `source_kind` and `source_status`, and files an orphan
after the rows of a section the plan does not carry.
