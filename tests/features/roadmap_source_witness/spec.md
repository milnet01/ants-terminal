# roadmap_source_witness — `roadmap_query` says which backend answered

ANTS-4402. Contract for the source witness on `roadmap_query`'s envelope.

## Why

ANTS-3793 made the store primary for roadmap reads. ANTS-4141 found the write
path unsafe and prescribed the workaround this project has followed since —
edit `ROADMAP.md` by hand. Together those two mean **a hand edit lands in a
file no reader reads**, and until this feature nothing in the envelope said so:
`roadmap_query` named `ROADMAP.md` as its `path`, returned `ok:true`, and
served the store.

Measured on this project 2026-08-15: 59 ids present in the file and absent from
the store; a bullet filed by hand returned in `missing_ids`; two bullets that
are `✅` in the file reported as `📋`.

## Invariants

- **INV-1** — On a project with no store, the envelope carries
  `source: "markdown"` and **none** of `file_ahead_of_store`,
  `file_highest_id`, `store_high_water`. The markdown backend cannot be stale
  with respect to itself, so it never warns. *Test:* `Inv1MarkdownSource`.
- **INV-2** — On a migrated project the envelope carries `source: "store"`.
  This is the field whose absence made the defect invisible: it sits beside a
  `path` naming a file the answer did not come from. *Test:* `Inv2StoreSource`.
- **INV-3** — When `ROADMAP.md` holds an id above the store's high-water mark,
  the envelope carries `file_ahead_of_store: true` with both
  `file_highest_id` and `store_high_water`, so the reader can see the gap
  rather than infer it. *Test:* `Inv3FileAheadOfStoreWarns` — migrate, then
  append a bullet by hand exactly as ANTS-4141's workaround instructs.

**One-directional, deliberately.** An id above the store's mark *proves* the
read is stale; the warning's absence proves nothing, because a status flip or a
body edit moves no id. Both of those were measured as live shapes on this
project and neither is detectable this cheaply. Reconciling the two backends is
ANTS-4141's job and needs the render fixed first — this feature makes the
divergence visible, it does not resolve it.

## INV-4 — `check_sync` answers by content

- **INV-4** — `check_sync` compares the render with the file.
  - A hand status flip, which moves no id, gives `file_in_sync:false` with
    `drift_lines`. *Test:* `Inv4CheckSyncSeesAHandFlipTheIdWitnessCannot`.
  - An unedited project gives `file_in_sync:true`, `sync_checked:true` and
    no drift counters. *Test:* `Inv4CheckSyncIsQuietOnAnUneditedProject`.
  - With no store, `sync_checked` is false and `file_in_sync` is absent.
    *Test:* `Inv4CheckSyncSaysNobodyLookedOnMarkdown`.

## ANTS-4818 — `mode:"report"` answers `check_sync`

Report mode carries `sync_checked` when `check_sync` is requested, and not
otherwise. *Test:* `Ants4818ReportModeAnswersCheckSync`.

## ANTS-4710 — an unreadable roadmap is warned about

`mode:"section_index"` on a roadmap with no headings and no bullets carries a
`warning` saying the format is not recognised. *Test:*
`Ants4710SectionIndexWarnsOnAnUnparseableRoadmap`.

## INV-6 — a freshly migrated project is not ahead of its own store

- **INV-6** — Immediately after a migration, with no append in between, the
  envelope carries **no** `file_ahead_of_store`, and `store_high_water` is at
  least `file_highest_id`. The store holds every id the file declares, so the
  warning must not fire. *Test:*
  `Inv6FreshlyMigratedProjectIsNotAheadOfItsStore`.

Added by ANTS-4636. `RoadmapStore::idHighWater()` reads the `id_prefix` row,
and `roadmapstore.h` states that **migration does not write one** — only an
id-allocating append does. So a migrated-but-never-appended project reported a
store high-water of 0 while holding every id in its file, and any
`file_highest_id > 0` pinned the warning on permanently.

Album_Builder hit it with 357 items and read the envelope as "the migration
silently wrote nothing", which is the natural reading of
`file_ahead_of_store: true` beside `store_high_water: 0`. This suite's own
fixture hit it with one item; that is the baseline firing ANTS-4633 filed and
could not account for, and it is why INV-4's case had to assert the witness was
*unchanged* across a hand flip rather than absent.

**Both reports proposed a prefix mismatch, and the prefix was never at fault.**
`RoadmapFoldIn::maxDeclaredId()` filters strictly by prefix, so a wrong prefix
would have zeroed `file_highest_id` as well and fired nothing at all. The two
numbers disagreeing is itself the proof that the prefix resolved correctly.

The high-water mark is now the **higher** of the allocator's counter
(`idHighWater`) and the ids the items actually hold (`maxAllocatedId`, added by
ANTS-4631 for this class of problem). Either alone is wrong in a different
direction: the counter is absent until the first append, and the item-derived
figure sits below the counter once an allocated id is deleted. A staleness
warning whose whole value is being rare must not fire on a healthy project.

## ANTS-5350 — a render-only line is counted as `drift_gained`

`drift_lines` counts lines on either side, but the kind counts (`restyled`,
`repunctuated`, `restructured`, `lost`) classify only lines the FILE holds. A
line only the render carries — the generated-file banner, say — counted in
`drift_lines` and in no kind, so a caller could not tell whether rendering was
safe (AI_Prompts: `drift_lines:1`, every kind 0).

- **`Ants5350RenderOnlyLineIsCountedAsGained`** — migrate, render, then
  remove only the banner line from the file: `check_sync` reports
  `drift_lines:1`, `drift_gained:1` and `drift_lost:0`. Fails against the
  pre-fix tree, which emitted no `drift_gained`.

Note that `drift_lines` counts BOTH sides, so a restyled line is one file line
plus one render line there and one `drift_restyled`; the kinds do not sum to
`drift_lines`, and `drift_lost == 0` is the render-is-safe test.

## ANTS-5382 — `check_sync` samples the differing lines

On the drifted arm, `check_sync` also returns `drift_sample`: up to ten
`{file, render}` rows. A restyled line carries both sides, a lost line only
`file`, and a line only the render has only `render`. Rows are in a stable
order, so the same drift samples the same lines. `drift_header_only:true`
appears when everything from the first `## ` heading on matches, so only the
title, preamble or banner differ.

- *Test:* `Ants5382HeaderOnlyDriftIsFlaggedAndSampled` — remove only the
  banner: the flag is set and the one row is the banner, render side only.
- *Test:* `Ants5382BodyDriftSamplesBothSides` — append text to a bullet line:
  no flag, and the edited line appears as a row's `file` side.

Both fail against the tree before ANTS-5382, which emitted neither field.

## ANTS-5381 — `check_sync` says which side moved

Every committed render of a roadmap file writes a publish stamp outside the
project: the SHA-256 of the live file it published and
`RoadmapStore::contentDigest()` of the project. On the drifted arm,
`check_sync` compares the file and the store against that stamp and reports
`drift_cause`:

- `file` — the file changed since the publish; the store did not.
- `store` — the store changed since the publish and was never published.
- `file_and_store` — both changed.
- `renderer` — neither changed, so the render itself now differs: a renderer
  upgrade. Re-render; do not re-migrate.
- `unknown` — no stamp (nothing published this file since stamps existed).

A dry render writes no stamp (ANTS-3809 INV-7).

- *Test:* `Ants5381DriftCauseNamesTheSideThatMoved` — migrate and render,
  then in turn: hand-edit the file (`file`); restore it and change a store
  headline without rendering (`store`); render, then rewrite the file and its
  stamp to stand for an older renderer's output (`renderer`); delete the stamp
  (`unknown`). Fails against the tree before ANTS-5381, which emitted no
  `drift_cause`.

## ANTS-7273 — check_sync without caller_cwd

A list-path query with `check_sync` and no `caller_cwd` reads the host's
fallback roadmap and still answers `sync_checked`. *Test:*
`Ants7273CheckSyncWithoutCallerCwdIsAnswered`.
