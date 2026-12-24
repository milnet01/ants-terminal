# roadmap_migrate — feature contract

Design contract: [`docs/specs/ANTS-3855-roadmap-migrate-verb.md`](../../../docs/specs/ANTS-3855-roadmap-migrate-verb.md).
That document owns the surface, the refusal table and the reasoning; this file
records what the test binary asserts and how.

## What the feature is

`roadmap_migrate` is the MCP verb that loads one project's markdown roadmap into
the roadmap store. Before it, the store's read half, load half, archives,
render, export, section provenance, consumer cutover and write half had all
shipped and **nothing in production called any of them** — so no project could
be migrated.

## Routing

Every behavioural invariant drives `RoadmapMigrateVerb::run(storePath, req)`
directly, with `storePath` inside a `QTemporaryDir`. The registered handler
`RemoteControl::cmdRoadmapMigrate` is deliberately **not** driven by any test:
its remaining job is to resolve `RoadmapStore::defaultPath()`, which is the
developer's real store, and a test that touched it would corrupt live data —
which is how ANTS-3856's leaked fixture row got there. INV-2(b)'s source grep
covers that line instead.

A clause that inspects rows opens the test's own `Access::Interactive`
`RoadmapStore` at the same `storePath` **after** `run()` returns, because
`run()` owns its connection for the duration of the call and hands back only a
`QJsonObject`.

| Invariant | Route |
|---|---|
| INV-1 | source grep only |
| INV-2 | (a) `run()` against a temp store · (b) source grep |
| INV-3..INV-10 | `run()` against a temp store |

## Invariants

- **INV-1** — A non-test translation unit calls all three migration entry
  points (`RoadmapMigrate::findRoadmaps`, `RoadmapMigrate::planFrom`,
  `RoadmapMigrateLoad::load`), and only `src/roadmapmigrateverb.cpp` does. The
  scan is in-process over `ANTS_SRC_DIR` and skips lines whose first
  **non-whitespace** characters are `//` — the two surviving mentions are
  indented member comments in `src/roadmapstore.h` and `src/roadmapmigrate.h`.
- **INV-2** — `run()` migrates on an `Access::Bulk` connection it opened itself
  and cannot reach the process-owned `Access::Interactive` one. (a) `run()`
  against a fresh temp store returns `ok:true` — an `Interactive` connection is
  refused outright by `load()`'s ANTS-3765 INV-12 check, so the two outcomes
  differ. (b) None of the verb's three files names `roadmapStoreOrNull` on a
  code line, and `run()`'s declared first parameter is a
  `const QString &storePath` rather than a `RoadmapStore &`.

## Why the seam is its own translation unit

`RoadmapMigrateVerb::run()` lives in `src/roadmapmigrateverb.cpp`, apart from
the handler in `src/remotecontrol_roadmap_migrate.cpp`, and that is a
**link-time requirement**. A static archive is pulled in at object granularity,
so a seam sharing an object with `RemoteControl::cmdRoadmapMigrate` drags
`RemoteControl` → `ants::resolveCallerCwdRoot` → `MainWindow` into anything
that links it — and `test_core` links `ants_core_lib` **alone**, with no
`ants_chrome_lib`. Measured 2026-08-06: the one-TU shape failed `test_core`'s
link with ~20 undefined `MainWindow` / `ClaudeIntegration` / `AuditEngine`
symbols. A seam that cannot be linked apart from the thing it exists to be
tested apart from is not a seam.
- **INV-3** — `dry_run:true` commits no row and reports the counts the real run
  produces. `project_id` is `0` on the dry run and non-zero on the real one;
  `sources[].path` is relative on both.
- **INV-4** — No refusal **adds or changes** a row. Stated as *unchanged*, not
  *zero*, because two of the refusals presuppose an existing `project` row.
- **INV-5** — One stamp per call, in the shape `history.changed_at` CHECKs. The
  fixture is a re-run over an **edited** source: `Loader::recordHistory()` is
  reached only from the field-update path, so a first-ever migration appends no
  `history` row at all.
- **INV-6** — An invalid `export_slug` or an empty `project_name` refuses
  `bad_args` with **no store file created** at the path the test named.
- **INV-7** — A second run over an unchanged project is idempotent, with
  `elements_written` 0 and `elements_unchanged` equal to the first run's
  `elements_written` (ANTS-7315).
- **INV-8** — After a successful run the project resolves through ANTS-3793's
  consumer dispatch against the same store.
- **INV-9** — A store this verb creates is mode 0600. The test sets `umask(022)`
  for the duration of the call and restores it, or the leg passes vacuously on a
  machine already running `umask 077`.
- **INV-10** — `notes[]` honours its bounds: 2048 characters of `detail` each,
  and 200 DISTINCT `(code, detail, source_index)` rows BY DEFAULT after
  ANTS-4649 collapses repetition — `max_notes` moves that bound, clamped to
  `[1, 2000]`, and `notes_summary` maps each note `code` to its total count
  across all notes before the cap. A merged row carries `count`, the first
  three non-zero lines as `sample_lines` and the first three non-empty ids as
  `sample_ids` (each left out when empty), and no `line` or `id`; a row of one
  carries `id` when its note has one (ANTS-4656); every row carries `count`, and when
  `notes_truncated` is `false` the counts sum to `notes_count`. Do not assert
  that sum unconditionally: on a truncating run the shown rows sum to less.
  FOUR legs: the collapse fixture, the 2048-character `detail` fixture, a
  fixture of >200 bullets with non-grammatical id tokens, whose
  `quarantined_id` details are unique so nothing collapses — the only leg that
  exercises `max_notes` and `notes_summary` — and a re-run where two items
  lose their `Kind:` line, whose two `field_conflict` notes collapse into one
  row with `sample_ids` and no `sample_lines`.
  `notes_collapsed` (rows MERGED, nothing lost) and `notes_truncated` (rows
  DROPPED, unrecoverable) are two facts and stay two fields.

## Out of scope

The handler's own two refusals — `caller_cwd_required` (the dispatcher's,
before the handler) and `no_project` (step 0a's) — are covered by inspection.
Both refuse before `run()` is entered, so neither can touch a store: the
property holds by construction rather than by fixture.

## ANTS-4617 — `op:"deregister"`, the inverse the catalogue never had

`roadmap_migrate` had no inverse, and the store is **machine-global**. Migrating
a scratch copy to test something destructive in isolation is the careful
instinct, and it left a permanent row that `roadmap_query mode:"report"
scope:"all"` sums into machine-wide figures forever. The incentive ran the wrong
way: the store penalised the safe thing to do.

Distinct from ANTS-4600's `transient_root` guard, which stops a scratchpad under
the **system temp dir** being registered at all. The root that prompted this was
not under the temp dir, so that guard does not fire and the row is legitimate at
write time.

**The guard is the design.** Deregistering a live project is data loss with no
undo — the store is primary and `ROADMAP.md` is its render, so the rows are the
only copy of the history, relationships and citations the file does not carry.
It refuses `confirm_required` while the root still exists, checked against the
**stored** root rather than the caller's argument, so keying by slug cannot skip
it. An absent root is the case the item was filed for and needs no ceremony.

The delete is one transaction over the project's child tables (elements,
history, feedback references, relationships, citations, items, sections and id
prefixes, as `RoadmapStore::DeregisterCounts` names them) in foreign-key order.
The `project` row is kept and stamped as deregistered, and no `message` row is
deleted (ANTS-5366). It runs under
`PRAGMA defer_foreign_keys` — `section.parent_id` self-references, so a single
`DELETE` over a project's sections would otherwise fail the moment it removed a
parent before its child. Deferring moves enforcement to `COMMIT` rather than
removing it, so a mistake still fails loudly and rolls back whole. Relationships
are cleared from **both** ends: a row in another project pointing into this one
would otherwise dangle, which is the one way this delete could corrupt a project
it was not aimed at.

- **`Ants4617DeregisterRemovesEveryTablesRows`** — every table is empty after.
- **`Ants4617DeregisterLeavesSiblingProjectsIntact`** — **the case that
  matters.** Two equal projects, one deregistered; the survivor keeps its
  project row and its items, and exactly half the rows in every table remain. A
  delete that reached past its own project would be far worse than the clutter
  this was written to remove.
- **`Ants4617RefusesWhileTheRootStillExists`** — `confirm_required`, and nothing
  is deleted.
- **`Ants4617AbsentRootNeedsNoConfirmAndSlugIsAKey`** — the filed case: files
  deleted, keyed by the slug, no confirm needed.
- **`Ants4617DryRunDeletesNothing`** — the count comes from a **read**, never
  from a rolled-back delete. This is the one verb whose preview is run precisely
  because the caller fears the real call, so a preview that performed the delete
  to measure it would be the opposite of reassuring. ANTS-4463's tense rule
  holds: no `deregistered` field on a preview.
- **`Ants4617UnknownProjectIsNotFound`** — not a silent success. A prune loop
  reading `ok:true` for a project it never removed would report a clean store it
  had not cleaned.

## ANTS-3857 — `op:"reroot"`, for a project whose tree moved

A project is keyed on its canonical root (ANTS-3756 INV-8), so a moved tree
presents as a new project and a migrate refuses `slug_collision`. `op:"reroot"`
points the row `export_slug` names at caller_cwd's root. Only `project.root`
changes: section, relationship and citation paths are project-relative.

- **`Ants3857RerootMovesTheRowAndKeepsEverythingElse`** — every table's row
  count is unchanged, and a migrate from the new root is then a re-run.
- **`Ants3857SlugCollisionNamesTheReroot`** — a migrate from the moved tree
  refuses `slug_collision`, names `op:"reroot"` and carries `moved_from`.
- **`Ants3857RefusesWhileTheOldRootStillExists`** — `confirm_required`: a tree
  still at the old root makes this a copy. `confirm:true` overrides.
- **`Ants3857RefusesARootAnotherProjectHolds`** — `bad_args`.
- **`Ants3857DryRunChangesNothing`** — no `rerooted` field, and the row is not
  moved.
- **`Ants3857UnknownOrMissingSlugRefuses`** — `not_found` and `missing_field`.

## ANTS-7886 — `op:"rename"`, for a project whose name changed

A reroot keeps `export_slug` and `project.name`. `op:"rename"` gives the
project at caller_cwd's root the `export_slug` and/or `project_name` passed.
Mail and roadmap rows key on `project_id`, so they stay; the id prefix is not
touched. The old slug stops naming the project.

- **`Ants7886RenameChangesSlugAndNameAndKeepsRowsAndMail`** — every table's
  row count and the mailbox are unchanged, the old slug finds nothing, and a
  migrate under the new identity is a re-run.
- **`Ants7886OneFieldKeepsTheOther`** — a name alone keeps the slug, trimmed;
  the same values again answer `unchanged` with no `renamed` field.
- **`Ants7886RefusesASlugAnotherProjectHolds`** — `slug_collision`, naming
  `holder_root`.
- **`Ants7886DryRunChangesNothing`** — `would_rename`, no `renamed`, and the
  old slug still resolves.
- **`Ants7886Refusals`** — `missing_field` for neither value, `bad_args` for
  an invalid slug or a blank name, `not_found` for an unregistered root.
- **`Ants7886SchemaOffersRename`** — the `op` enum offers `"rename"`.

## ANTS-4621 — the schema has to declare what the handler reads

ANTS-4617 shipped `op` and `confirm` documented at length in the verb's
**description** and declared in neither the schema's `properties` nor any enum.
The schema sets `additionalProperties: false`, so a strictly validating MCP
client refuses the call before the handler is ever entered.

The permissive path is the worse one, and it is the one that was measured.
ANTS-2175 builds its `ignored_args` advisory from `inputSchema.properties`, so a
live deregister after the 2026-08-22 relaunch answered:

```
"ignored_args":["op"], "code":"confirm_required"
```

— the envelope telling the caller its argument was ignored, on the very call
that argument had just steered. A caller who believes that advisory concludes
deregister never ran.

**Why ANTS-4617's own tests could not catch it.** Every one of them drives
`RoadmapMigrateVerb::deregister()` directly. That is correct for the engine —
the seam exists so a test can link it without dragging `MainWindow` — but it
means no test crossed the dispatcher, and the schema is the dispatcher's half of
the contract. The gap is structural rather than an oversight, so the guard is
written against the **source**, which is the only place both halves are visible.

- **INV-11** — every argument `cmdRoadmapMigrate` reads via `req.value()` is
  declared in the verb's `inputSchema.properties`, `caller_cwd` excepted as a
  universal dispatch-layer arg (ANTS-2175 INV-2). Asserted by scraping the
  handler for its `req.value()` keys rather than from a hardcoded list, so an
  op added later and left undeclared fails without anyone remembering to extend
  the test.

- **INV-12** — (ANTS-4740) `op:"init"` writes a conforming ants-v1 skeleton for
  a project that has none, then falls through to the ordinary migrate so
  registration takes one code path. The skeleton parses with zero bullets and
  carries exactly one section, whose slug is what `roadmap_log`'s `section`
  argument takes. It refuses `roadmap_exists` rather than overwriting.

- **`Ants4740InitSkeletonIsParseableAndEmpty`** — INV-12's skeleton, asserted
  through `RoadmapParse::parseBullets` rather than by eye: a file that only
  looks right migrates cleanly and drops fields silently.
- **`Ants4621SchemaDeclaresDeregisterArgs`** — `op` and `confirm` are declared,
  and `op`'s enum carries `deregister`; without the enum value a client offering
  completions never surfaces the op at all.
- **`Ants4621HandlerReadsOnlyDeclaredArgs`** — INV-11 in general form. Both
  assertions fail against the pre-fix tree.

## ANTS-5354 — a served migration names the call that publishes the file

`markdown_rewritten:false` said the file was not rewritten but not what
rewrites it, and until the first render the file carries no generated-file
header, so it looks hand-editable.

- **`Ants5354ServedMigrationPointsAtRender`** — a store-served migration's
  envelope carries a `next_call_hint` naming `roadmap_log op:"render"`; a dry
  run and a migration of a dialect the store does not serve carry none. Fails
  against the pre-fix tree, which emitted no hint.

## ANTS-5355 — the preamble is not counted as a section

`sections_written` counted the level-0 section that carries the title and
preamble, so a roadmap with one heading reported 2 against one section in
`roadmap_query mode:"section_index"` (Groundwork).

- **`Ants5355PreambleIsNotCountedAsASection`** — a title, a preamble and one
  `##` heading: the first run reports `sections_written:1` and
  `preamble_written:true`; an unchanged re-run reports `sections_written:0`,
  `sections_unchanged:1` and `preamble_written:false`. Fails against the
  pre-fix tree, which reported 2 and had no `preamble_written`.

## ANTS-5374 — a folder-derived id prefix is announced

When the load allocates ids and the prefix came from the project folder's
name, because nothing declared one, no stored prefix existed and no parsed
id carried one, the reply's `warnings` gains `id_prefix_guessed` with the
`prefix` and advice naming `project_settings`, as `roadmap_log` gives it
(ANTS-5353). A prefix taken from a declaration, the store or the file's own
ids is not announced. It is a reply field, not a note code, so
ANTS-3757 § 2.10's closed set is unchanged. *Test:*
`RoadmapMigrateVerb.Ants5374FolderPrefixIsAnnounced`.

## ANTS-4992 — `only_ids` scopes the report

`updated_items[]` is capped at 200, so on a large project one item's
answer could be past the cap. `only_ids` collects entries for the named
ids only (case-insensitive) before the cap; the migration still runs
whole and `items_updated` stays the full count. The reply echoes
`only_ids` and lists in `only_ids_not_updated` each asked-for id the
report does not carry.

- **`Ants4992OnlyIdsScopesUpdatedItems`** — an id past the cap is
  reported alone, `items_updated` is the whole run's, and an unknown id
  is named in `only_ids_not_updated`.

## ANTS-5671 — `op:"init"` points at a release block and renders

The skeleton's one section is `## Backlog`, which roadmap-format.md
§ 3.5.4 never selects. `next_step` comes from
`RoadmapMigrateVerb::initNextStep()`: it names `op:"create_section"` for
a release block and `id_prefix`, as § 3.1 does. After a successful
migrate the handler calls `cmdRoadmapLogRender`, so the file carries the
generated-file notice from its first commit. The reply carries
`rendered`, and `render_error` when the render failed.

- **`Ants5671InitNextStepNamesAReleaseBlock`** — the text, through the
  seam: it names `op:"create_section"` and `id_prefix`, and not
  `section:"backlog"`.
- **`Ants5671InitHandlerRendersAndUsesTheSeam`** — the wiring, a source
  grep after `if (initialised)`, as `Inv14HandlerWiresTheGuard` does it.
  Both fail against the pre-fix tree.

## ANTS-7456 — names say what the matcher and drift check do

- **`Ants7456NamesSayWhatTheyDo`** — a source scrape: the weak-key search,
  which also notes `ambiguous_rematch`, is no longer named like a pure
  lookup, and source-drift detection calls `RoadmapRender::withoutStop()`
  rather than the Layman helper.

## ANTS-7415 — each migrate step has one owner

- **`Ants7415PipelineAndBusyRefusalHaveOneOwner`** — a source scrape:
  discovery, the id-format read and the path check each appear once in
  `roadmapmigrateverb.cpp` (`discoverAndPlan()`); `roadmap_busy` is built
  only by `mcp::roadmapBusy()`; `walkSource()` writes no item body itself.

## ANTS-7429 — the handler reads each request field once

- **`Ants7429EachRequestFieldReadOnce`** — a source scrape:
  `cmdRoadmapMigrate` reads `op`, `dry_run`, `project_name` and
  `export_slug` from the request once each.

ANTS-8072: absent items are kept when the stored project is store-served,
whatever the file's dialect. `op:"init"` refuses a root the store holds and a
symlinked `ROADMAP.md`. The reroot refusal names a remedy that works.

ANTS-8083: a refused `op:"init"` removes the skeleton it wrote, and
`roadmap_exists` names `project_settings` for a file outside the root.
`/tmp` is a transient root whatever `TMPDIR` says, and `rename` reads the
project row again once it holds the root.
