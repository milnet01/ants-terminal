# roadmap_fold_in — RoadmapFoldIn helpers (ANTS-1111)

Locks RoadmapFoldIn::allocateIds, insertBlock, findActiveReleaseHeading,
and AuditEngine::templateRoadmapFoldInBlock.

## INVs

- INV-5: `templateRoadmapFoldInBlock` emits `### 🔍 Audit fold-in (DATE)`
  as the first line; first bullet starts with `- 📋 [ANTS-<id>]`.
- INV-5b (ANTS-6982): a line break in a finding's message becomes a
  space in its bullet's headline, so it cannot start a line of its own.
- INV-5c (ANTS-7414): text set in a code span goes through
  `RoadmapFoldIn::mdCodeSpanText`, which turns a backtick into an
  apostrophe and a line break into a space. The audit fold-in's path and
  rule, and the indie-review fold-in's path, use it. `renderFoldInBullet`
  writes a lane taken from a path on one line.
- INV-6: `RoadmapFoldIn::allocateIds(path, n)` returns N consecutive
  ints starting from current+1; bumps `.roadmap-counter` atomically.
  Concurrent calls under flock get disjoint ranges (single-process
  serialised here; flock-collision tested separately).
- INV-6b (ANTS-3450): `RoadmapFoldIn::corpusHighWater(path[, prefix])`
  returns the highest `<prefix>-NNNN` id across the committed corpus —
  ROADMAP.md + CHANGELOG.md + `docs/roadmap/*.md` — sniffing the project's
  dominant prefix when none is given; `0` for a bad root or a prefix with
  no ids. `allocateIds` (and `peekIds`) **floor** their starting point to
  this value, so the now-untracked `.roadmap-counter` cache — stale, wiped,
  or fresh-clone absent (→ 0) — can never make the fold-in path reissue a
  live or migrated id. Verified by `CorpusHighWaterAcrossSources`: a
  stale counter (100) below ids seeded into each of the three files
  allocates above the true max (250), not the counter+1.
- INV-6c (ANTS-4631): the corpus scan counts an id only where a line
  **declares** one — a top-level list item (`- `/`* `/`+ ` with up to three
  leading spaces) outside a fenced block, per `RoadmapFoldIn::maxDeclaredId`.
  A fence opened in an item's body ends with that item, the roadmap reader's
  rule (`RoadmapIndex::bulletScopedFenceMask`, ANTS-7265), so an unclosed
  fence cannot hide the items after it
  (`Ants7265UnclosedFenceEndsWithItsItem`).
  An id in prose, in an indented example, or inside a fence is text and does
  not raise the floor. INV-6b's safety property is unchanged: a committed
  bullet above the counter still floors allocation. Verified by
  `CorpusHighWaterCountsOnlyDeclaringLines`, whose fixture puts a sample id
  in all three excluded positions beside one real bullet. It adds a bullet
  indented four spaces, which pins the three-space cap.
  A bullet inside an item's body is text too, unless it opens with an id as an
  item does (`Ants4747NestedBulletCitesItsIds`).

  This is the **un-migrated** path only. A migrated project allocates from
  the store's own id columns with no text scan at all
  (`rcdetail::rlStoreIdHighWater`) — the file it would otherwise scan is a
  rendered output of those rows, and scraping it read a documented sample id
  as an allocation, burning ~5,370 ids on this project.
- INV-6d (ANTS-7026): `inspectCounter(path, n)` reports `IdsExhausted`
  where `allocateIds(path, n)` refused because the floor leaves no room for
  `n` ids under 2147483647. Without `n` it reports the counter file's own
  state.
  *Test:* `Ants7026InspectNamesIdsPastIntMax`.
- INV-7: `insertBlock` is atomic — temp-file pattern preserved by
  QSaveFile. Verified by reading the file post-write and checking
  the block lands on the line after the named heading.
- INV-8: `insertBlock(path, heading, block)`:
  (a) heading found → block inserted on the line after.
  (b) heading not found → return false, file unchanged byte-for-byte.
  (c) (ANTS-6648) the file is the `.ants/project.json` `roadmap`
  override where that names a file, else `ROADMAP.md`.
  *Test:* `Ants6648InsertHonoursTheRoadmapOverride`.
- INV-8b (amended by ANTS-6353): `findActiveReleaseHeading` returns
  roadmap-format.md § 3.5.4's active release. That is the lowest version
  `##` block, compared as integers, holding a workable 📋 or 🚧 item. A
  workable item has no `Blocked-by:` naming an open item. A heading
  reading shipped, released or archived is never chosen. With no such
  block, the lowest unfinished version block is chosen, so a fresh,
  empty release still receives a fold-in. With no version block, the
  same two steps run over `## P<NN>` blocks. Otherwise it returns "".
  A `(target: …)` date alone selects nothing.
- INV-9 (ANTS-5102): `allocateIds` and `insertBlock` take a `LockWait`.
  `Interactive`, for a caller on the GUI thread, gives up on a held
  counter lock in about 1 s rather than `Standard`'s 5 s, and sets `busy`
  so the dialog can say "roadmap busy, try again". Released, the call
  succeeds and clears `busy`.
