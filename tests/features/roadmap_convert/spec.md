# ANTS-4491 — convert a github-task-list roadmap to canonical ants-v1

Contract for `tests/features/roadmap_convert/test_convert.cpp`.
Design: [`docs/specs/ANTS-4491-dialect-convert.md`](../../../docs/specs/ANTS-4491-dialect-convert.md).

## Problem

A project still on the `github-task-list` dialect cannot adopt the standard
format without rewriting its whole roadmap by hand, allocating an id for every
bullet that lacks one. The blocked consumer holds a standing decision not to do
that by hand, so the conversion belongs in the tool.

Neither single-step order is safe. `RoadmapSource::migratedProject()` dispatches
on the live file's detected format and refuses a disagreement with the stored
`source_format`, so rewriting the file first and setting the column first each
leave the pair disagreeing — and every read then refuses.

## Fix

`roadmap_log op:"convert"` rides `RoadmapWrite::commitAndRender()`. Its
`mutate()` re-imports the file, allocates ids for the bullets that lack one, and
sets `source_format` to `ants-v1`. `commitAndRender()` reads the dialect from the
store *after* `mutate()` runs, so the validating dry render and the publish both
emit the new dialect inside one sequence.

The load borrows that transaction rather than opening its own —
`RoadmapStore::begin()` refuses to nest, and INV-4 requires the allocation and
the commit to be one transaction.

## Invariants

- **INV-1** — after a successful convert the file's detected format and the
  stored `source_format` agree. *Test:* `formatsAgree`.
- **INV-2** — a convert that fails before commit leaves the store and the file
  exactly as they were. *Test:* `failedConvertIsInert`.
- **INV-3** — converting twice produces the same file as converting once.
  *Test:* `convertIsIdempotent`.
- **INV-4** — no id changes between the allocation that assigns it and the
  commit that persists it. *Test:* `idsStableAcrossCommit`.
- **INV-5** — a bullet already carrying a bracket id keeps that id.
  *Test:* `existingIdsPreserved`.
- **INV-6** — an id present in the file but absent from the store matches its
  existing item rather than creating a second one.
  *Test:* `staleMirrorDoesNotDuplicate`.
- **INV-7** — withdrawn 2026-11-09 by ANTS-6724: `pass-headings` is now
  accepted input, and `thirdDialectRefused` is removed.

- **INV-8** — the render's Layman gate is ADVISORY for `op:"convert"`: an open
  item with no `Layman:` line does not refuse the conversion, and the envelope
  reports what it let through in `layman_missing`. The exemption ends with the
  convert — an ordinary write touching the same item is still refused.
  *Test:* `laymanGateIsAdvisoryForConvert`.
  *Why:* a convert is a migration, not authoring. No new claim enters the
  project; the same bullets change representation. It also cannot satisfy the
  gate in principle — `Layman:` is an ants-v1 rule, and the source dialect is
  one where roadmap-format.md makes it optional, so enforcing it demands the
  DESTINATION dialect's rule of items that exist only in the source dialect, as
  a precondition of the call that would make that rule apply. Measured on
  Vestige 2026-09-21: 460 open items, so the op refused outright on the one
  project it was built for.
  *Breaks when:* `commitAndRender` is called without `LaymanGate::Exempt`, or
  the exemption leaks past the convert to ordinary writes.

- **INV-9** — the envelope reports the id assignment PER BULLET, one row per
  bullet, each carrying `origin`, `in_file` and the source `line`.
  *Test:* `dryRunReportsIdOriginPerBullet`, `reportDistinguishesExistingIdsFromAllocated`.
  *Why:* the op is a one-way bulk rewrite of a version-controlled public file
  that moves a counter other documents cite by id. An aggregate count cannot be
  checked against anything; a per-bullet list can be read against the file. The
  asymmetry is what makes `in_file` the column to scan — a newly assigned id is
  visible and fixable, a CHANGED one is invisible and permanent.
  *Breaks when:* the report samples rather than covers, or `in_file` is
  computed from the store instead of from what the file holds.

- **INV-10** — `origin: "absent"` claims only that the FILE carries no id for
  that bullet. It does not claim an allocation happened: the load may instead
  match the bullet to an existing store item by headline (INV-6).
  `ids.allocated_ids[]` names the ids actually issued.
  *Test:* covered by `reportDistinguishesExistingIdsFromAllocated`, which
  asserts the parsed and absent populations are distinguishable.
  *Why:* the row is built from the plan, BEFORE the load resolves it, so a
  label of "allocated" would assert something the row cannot know — on the one
  field a reviewer is trusting most.
  *Breaks when:* the value is renamed to something that asserts an allocation.

- **INV-11** — a bullet the load MATCHES to an existing store row reports
  `matched: true` and names `matched_id` and `matched_headline`. A summary
  `ids.matched` counts them over every row, not only the capped echo.
  *Test:* `dryRunReportsIdOriginPerBullet`.
  *Why:* this is the arm worth previewing, and the reason inverts the obvious
  reading. A freshly allocated id collides with nothing; a match writes an
  EXISTING id into the file, and if it is the wrong row every prior citation of
  that id resolves to the wrong work. The output is well-formed either way, so
  it cannot be reviewed afterwards.
  *Breaks when:* the load's per-item outcome stops reaching the report, or
  `matched:true` is emitted without naming the id.

- **INV-12** — where several stored rows satisfy the match key, § 2.6.1 pairs
  them BY ORDER and the report carries `ambiguous_rematch` on each affected
  ROW, plus a count.
  *Test:* `ambiguousRematchIsReportedPerBullet`.
  *Why:* the pairing is reproducible but rests on order alone, which the code
  says of itself. An `ambiguous_rematch` NOTE has always fired; a load note
  carries no line and cannot be correlated back to a bullet, so a caller could
  learn that something was paired by order and never which. That is the one arm
  a human should check and it was the least reachable.
  *Breaks when:* the flag is emitted only as a note, or only in the summary.

- **INV-13** — a convert preserves PROSE, not only bullets: narration above
  the first heading, a section intro between a heading and its first bullet,
  and a tail note after the last bullet all survive the rewrite.
  *Test:* `convertPreservesNarration`.
  *Why:* the preamble is where a roadmap explains how to file into it. A
  convert that keeps bullets and drops narration produces a well-formed file
  that has lost its own instructions, and nothing in the id report would say
  so. Three placements rather than one because different machinery carries
  each — keeping one and dropping another would pass a laxer test.
  *Breaks when:* an element kind stops being carried, or the synthetic
  empty-slug section that holds the preamble is dropped.
  *Limit, stated:* the fixture is one bullet and three paragraphs. It proves
  the mechanism carries narration in each placement; it does not prove a large
  real roadmap survives intact, and no fixture here can.

- **INV-14** — prose BETWEEN bullets keeps its POSITION: a bold pseudo-heading
  written between two bullet groups comes back between them, not merely
  present somewhere in the file.
  *Test:* `midSectionProseKeepsItsPosition`.
  *Why:* INV-13 asserts presence, which is not enough for the shape a real
  roadmap is full of. Vestige measured 41 runs of mid-section prose on their
  file, 8 of them bold pseudo-headings — bold lines that FUNCTION as headings
  because the markdown has no heading level left (their innermost are already
  h6). Each labels the bullets below it and its meaning is entirely
  positional. A convert that preserves every such line and re-files it
  anywhere but immediately above its own bullets passes INV-13 and silently
  regroups the roadmap; "long-deferred" versus "needs sign-off" is the
  difference between an item being parked and being scheduled. A clean diff
  hiding a semantic loss.
  *Breaks when:* narration is re-ordered relative to the bullets it sits
  among, or hoisted to a section intro.
  *Not asserted:* the horizontal rule. It is structure with no content, so
  dropping it loses no meaning — the case logs a note rather than failing, so
  a reviewer seeing it in a before/after diff knows it is not a defect.

- **INV-15** — a github-task-list convert refuses `orphans_present` when the
  re-import leaves store items the file no longer carries, and writes nothing.
  The refusal carries `items_orphaned` and the orphaned ids (capped, with
  `orphaned_ids_shown` when cut). Dry run and real run refuse alike.
  *Test:* `orphansRefuseInsteadOfResurrecting`.
  *Why:* ANTS-5326. The load keeps orphans on purpose — for a store-served
  project a row missing from the file is a hand deletion the store must not
  accept silently. The convert then publishes every store row, so on a
  github-task-list source, where the FILE is the truth, a stale snapshot's
  rows came back as live items. Vestige measured 680 of them against 1102
  bullets.
  *Remedy the refusal names:* `roadmap_migrate` with `accept_deletions:true`,
  which deletes them after a snapshot (ANTS-5287), then convert. Convert
  itself deletes nothing: it sets `keepAbsent`, because it takes no snapshot.
  *Breaks when:* a github-task-list convert with orphans succeeds, or a
  refused one changes the file or the stored format.

- **INV-16** — a real convert refuses `text_lost` when text the file holds
  would not survive into the render that replaces it, unless the request
  carries `accept_text_loss:true`. The refusal carries `discarded_text_lines`
  and `discarded_text`, and writes nothing. A dry run never refuses; it
  reports `would_discard_reason:"text_lost"`. The loss is measured against the
  render AFTER the re-import (`DriftBasis::AfterMutation`), because a line the
  file alone holds survives a convert. *Test:*
  `textLossRefusesUnlessAccepted`, which uses
  `RoadmapWrite::setDropFromPostImageForTest`: no fixture tried makes the real
  convert lose text.
  *Why:* ANTS-5286. A warning shipped first, a session followed it through by
  default, and the evidence behind it was too large to read.
  *Breaks when:* a real convert with lost text writes without the opt-in, a
  refused one changes the file or the stored format, or a dry run refuses.

- **INV-17** — the top-level `layman_missing.count` and the per-row
  `layman_missing` flags count one population: OPEN items with no Layman
  after the convert, whether or not the convert rewrote them. A closed item is
  owed no Layman and is not flagged. *Test:*
  `laymanMissingCountAgreesWithRows`.
  *Why:* ANTS-5330. The count took only items the convert wrote, and a
  re-matched item is not rewritten, so Vestige saw count 0 beside 164 flagged
  rows, some of them shipped.
  *Breaks when:* the two disagree on a convert that re-matches its items, or a
  closed item is flagged.

- **INV-18** — a bullet the load pairs BY ORDER (INV-12) carries
  `candidate_ids`: every stored id that satisfied the key, the claimed one
  first. A real convert with any such bullet refuses `ambiguous_rematch`,
  listing each with its candidates, and writes nothing, unless the request
  carries `accept_ambiguous_rematch:true`. A dry run never refuses.
  `ids.ambiguous_rematch` counts every plan item, not the capped rows.
  `roadmap_migrate` still pairs by order without refusing. *Test:*
  `ambiguousRematchNamesCandidatesAndRefuses`.
  *Why:* ANTS-5329. The convert writes the chosen id into the file for good,
  and Vestige had seven bullets on one bare headline with no way to see what
  the order chose from.
  *Breaks when:* a flagged row lacks its candidates, a real convert with an
  order-only pairing writes without the opt-in, or a refused one changes the
  file or the stored format.

- **INV-19** — `max_planned` caps `ids.planned[]` (default 200 on a dry
  run and 0 on a real convert, whose dry run showed the rows; clamped to
  0..5000; 0 omits the rows) and `planned_filter:"needs_decision"` keeps only
  rows with origin `absent`, `id_inferred` or `ambiguous_rematch`. The
  envelope echoes `planned_filter`, `planned_max` and `planned_total`, the
  uncapped count after the filter, with `planned_truncated` and
  `planned_shown` when the cap cut it. An unknown filter refuses `bad_args`.
  The rows are collected uncapped, so the filter sees every bullet. *Test:*
  `plannedTableIsFilteredAndCapped`.
  *Why:* ANTS-5328. Vestige's dry run was too large to read, and the table
  was cut at 200 of 1,102 rows.
  *Breaks when:* the filter keeps a row needing no decision or drops one that
  needs it, the cap is not applied, or the total counts only shown rows.

### ANTS-6724 — a pass-headings source

Design: [`docs/specs/ANTS-6724-convert-pass-headings.md`](../../../docs/specs/ANTS-6724-convert-pass-headings.md),
whose INV-1 to INV-8 these cases test. Every real convert in this file passes
`backup_to` inside its temp root.

| ANTS-6724 | Case |
|---|---|
| INV-1 — formats agree after a pass-headings convert | `passHeadingsFormatsAgree` |
| INV-2 — id, status, headline and body kept | `passIdsKept` |
| INV-3 — `id_format_required` until a prefix and a matching pattern | `idFormatRequired` |
| INV-4 — idempotent | `passConvertIsIdempotent` |
| INV-5 — a real convert snapshots the store before its transaction | `convertSnapshotsFirst` |
| INV-6 — a failed snapshot refuses `backup_failed` | `snapshotFailureRefuses` |
| INV-7 — restoring the file and migrating undoes it | `convertIsReversible` |
| INV-8 — a Pass heading is not lost text | `passHeadingsFormatsAgree` |

Note on a field that is deliberately absent: the report does NOT carry the
matched row's id origin. Both match passes require `idFromMigration` on the
candidate, so every matched row is migration-allocated by construction — a
field for it could hold only one value, and a constant dressed as data invites
a reader to believe it was checked.

## Notes

The forced failure INV-2 and INV-4 use is `RoadmapWrite::setForcePostMutateFail
ForTest()`, a seam that aborts in the window after `mutate()` has run and before
the store commits — which is the property both invariants are about.

It was the render's Layman gate until ANTS-5256, which exempted this op from
that gate. Both cases would then have gone green by LOSING their trigger rather
than by holding, leaving the two invariants that guard the irreversible half of
this op unguarded by a passing suite. A test that forces its failure through
whichever business rule is handy is coupled to a rule that was never its
subject; a seam named for the window cannot be invalidated by a rule change.

The pass-headings fixture carries at least two `Pass` headings and two
`Status` markers and no emoji bullets. With fewer, `detectRoadmapFormat()` classifies it `ants-v1` and
the case exercises the accepted path instead.

## ANTS-5095 — a store error is not "unregistered"

`op:"convert"` over a store whose project lookup fails refuses
`store_failed`, not `project_not_registered`. *Test:*
`Ants5095StoreErrorIsNotReportedAsUnregistered`.

## ANTS-7429 — one mark for a shortened list

Every capped list the convert reply returns carries `<list>_truncated`
and `<list>_shown` together, set by `rcMarkShortList`. *Test:*
`Ants7429ShortListsMarkedOneWay` (source scrape of
`remotecontrol_roadmap_publish.cpp`).

Label: `features`. Bundle: `test_claude`.
