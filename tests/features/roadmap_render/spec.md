# roadmap_render — feature-conformance contract

Locks [ANTS-3758](../../../docs/specs/ANTS-3758-roadmap-render.md), the render
that generates `ROADMAP.md` from the store at full fidelity. That spec's § 6
assigns all fourteen invariants to this one directory.

Behavioural, against a real store in a `QTemporaryDir` — never source-scrape.
The invariants are about what the render *emits* and what it *refuses*, and a
grep over `roadmaprender.cpp` would assert that the implementation looks like
itself.

## What each case locks

| Case | INV | Breaks when |
|---|---|---|
| `Inv1ExportsMatch` | 1 | a non-defaultable field is dropped from the bullet, or an element is emitted out of order |
| `Inv1TableRendersAsGfm` | 1 | a `table` element's canonical JSON payload is emitted verbatim instead of serialised, the separator row is omitted, or a literal `\|` in a cell is left unescaped (ANTS-3832) |
| `Ants6640BackslashCellsRoundTrip` | 1 (ANTS-6640) | a `\` before a `\|` is not doubled, a lone `\` is, or `RoadmapParse::tableRowCells()` does not give back the stored cell |
| `TableRefusesShapelessPayload` | 1 | a payload with no `header` renders a malformed table rather than refusing |
| `Inv2SectionOrder` | 2 | sections are sorted by slug, by `section_id`, or by walking `parent_id` |
| `Inv3ArchiveRouting` | 3 | a rotated archive's sections fold back into `ROADMAP.md` |
| `Inv4Membership` | 4 | the filter reads "open items only", `visibility` is ignored, or an unfiled item is skipped silently |
| `Inv5PublishGate` | 5 | the gate is applied per item rather than per project, or a refusal returns `nullopt` and loses the ids |
| `Inv6AllOrNothing` | 6 | files are written in a loop with no staging |
| `Inv7Idempotent` | 7 | an ordering falls back to an unstable comparison, or a timestamp is emitted |
| `Inv8FormatMarker` | 8 | the marker is emitted on top of the one the root intro already carries (duplicating it), or a markerless store publishes silently |
| `Inv9LevelAgreesWithParent` | 9 | heading depth is derived by walking parents instead of read from `level` |
| `Inv10ElementInterleaving` | 10 | items are emitted first and narration/tables after |
| `Inv11SingleElementReader` | 11 | `roadmapexport.cpp` keeps its own `FROM element` / `FROM project` SQL |
| `Inv12RequiredPiecesPresent` | 12 | `Kind:` is skipped for items whose kind equals § 3.5.3's default |
| `Inv13PathContainment` | 13 | either path is joined to the root without canonicalising, or the check covers `source_path` alone |
| `Inv13RefusesBeforeCreatingAndFollowsLeafLinks` | 13 (ANTS-5087) | an escaping path's directories are created before containment is checked, a dry run creates directories, or a leaf symlinked outside the root is written through |
| `Inv14DryRunWritesNothing` | 14 | dry-run is implemented as write-then-delete |
| `Ants4977DroppedItemRoundTripsAsDropped` | — (ANTS-3820, reversed by ANTS-4977) | `dropped` loses its 🚫 markdown form, so `bulletText()` no longer re-parses to a dropped record. `bulletsFromStore()` does not rely on that parse failing |
| `Ants3818NoUnsortedSectionConsumer` | — (ANTS-3818) | a new consumer calls the unsorted `listSections()` where document order matters. A source scrape, because no behaviour of the render can observe which enumerator a *different* file chose. Exempts `roadmapstore.cpp` (the enumerator's home) `roadmapstore.h`, and `remotecontrol_roadmap_log_batch.cpp`, `roadmapmigrateverb.cpp` and `roadmapmigrateload.cpp` (callers whose result does not depend on order) |

## Verifying RED

Per the project convention every case is shown failing against its *Breaks
when* mutation before the implementation is restored. Where that is scripted,
restore files with `write_text` and never `shutil.copy2`: `copy2` preserves
mtime, ninja then skips the rebuild, and the mutation accumulates silently in a
binary that still links green.

`Inv11SingleElementReader` is the one source-scrape case, and deliberately so —
it asserts a *refit* rather than a behaviour, and the thing it must prove is
that no second reader exists anywhere under `src/`.

## ANTS-5016 — an unchanged file is not rewritten

A render compares each owned file's rendered bytes with the file on disk. A file
that already matches is not staged or committed, keeps its modification time,
and is listed in `Outcome::filesUnchanged` instead of `filesWritten`; the two
lists are disjoint and together name every owned file. A dry run makes the same
comparison, read-only, so it still changes nothing (INV-14). *Test:*
`RoadmapRender.Ants5016UnchangedFilesAreNotRewritten`.

## ANTS-5362 — a headline ending in italics round-trips

A stored headline `Done with *style.*` renders as `**Done with *style.***`.
Parsing that line back gives the same headline, and the body does not start
with a stray `*`. The bold close is the last two stars of a run. *Test:*
`RoadmapRender.Ants5362ItalicTailHeadlineRoundTrips`, red with the parser's
`(?!\*)` removed.

## ANTS-5386 — a ragged table row is located

When a stored table row's cell count differs from its header, the render
refuses with an error naming the section slug, the row number counted from
1, the row's first cell and both counts. *Test:*
`RoadmapRender.Ants5386RaggedRowIsLocated`.

## ANTS-6483 — two publishes do not interleave

A real render holds a per-project lock, kept in the store's folder, from its
first store read to its last file write. A render that starts while another
holds it waits, then publishes the store as it is then. *Test:*
`RoadmapRender.Ants6483ConcurrentPublishKeepsLatest`, red without the lock.
