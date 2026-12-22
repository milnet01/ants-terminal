# review_corroboration_single_pass — one corroboration walk per round (ANTS-5125)

`IndieReviewEngine::corroboratedFindings` (and `ColdEyesEngine::crossDocDiffFromReports`,
which delegates straight to it) walks the whole project tree to build a
basename index before it can resolve any citation. Each dialog needs both the
corroborated set and the single-lane leftovers from one walk.

At the default `lineSlop` (0) and no stats pointer, `minLanes` only filters
which coverage groups become findings — it changes no other output. So a
`minLanes=1` result, split by lane count, is exactly the `minLanes=2` result
plus the single-lane leftovers.
`IndieReviewEngine::splitByLaneCount` does that split without a second walk.

Full item: ANTS-5125.

## Invariants

- **INV-1** — Split parity (guard, holds today). For a fixed project root
  and reports map, `splitByLaneCount(corroboratedFindings(root, reports, 1))`
  equals, field for field (`file`, `line`, `citingLanes`), the pair formed by
  `corroboratedFindings(root, reports, 2)` (the `.corroborated` half) and the
  `minLanes=1` result's findings that are *not* in that `minLanes=2` result,
  keyed by `(file, line)` (the `.singleLane` half). This is the seam the fix
  rests on, not the wiring itself.

- **INV-2** — One walk per round (wiring). Each dialog's
  `onAllReportsCollected` body calls the corroboration entry point exactly
  once — `IndieReviewEngine::corroboratedFindings(` once in
  `IndieReviewDialog::onAllReportsCollected`, `ColdEyesEngine::
  crossDocDiffFromReports(` once in `ColdEyesDialog::onAllReportsCollected`
  — and both bodies call `splitByLaneCount(` to get the corroborated and
  single-lane halves from that one result.

## Test scope

INV-1 is behavioural: a small on-disk fixture project (two lanes citing one
line, a third lane citing a different line alone), exercised through the
real `corroboratedFindings` / `splitByLaneCount` seam — no dialog, no I/O
beyond the fixture.

INV-2 is a source scrape of `src/indiereviewdialog.cpp` and
`src/coldeyesdialog.cpp`, comments stripped, anchored on the qualified
function signature (`void IndieReviewDialog::onAllReportsCollected(` /
`void ColdEyesDialog::onAllReportsCollected(`) rather than the bare method
name — the bare name can match a `connect()` reference before the
definition. A behavioural test can't observe how many times a dialog
walked the tree internally, so a call-count grep is the only way to hold
"once per round".

## Out of scope

- Moving the walk off the GUI thread. The roadmap item's fix is "corroborate
  once at minimum 1 and split the result by lane count" — it does not ask
  for the call to move to a worker thread, and this spec does not invent
  that requirement. ANTS-7320 moved it.
- `ColdEyesDialog`'s loop-log bookkeeping (`m_loopLog`) that reads
  `m_results.corroborated` / `.uncorroborated` sizes after the corroboration
  call — those fields are unchanged in shape by this fix (still
  `QList<CorroboratedFinding>`), so existing behaviour there is untouched.

## Regression history

Each dialog first called the engine twice per round, at two `minLanes`
values, and diffed the results by key.
