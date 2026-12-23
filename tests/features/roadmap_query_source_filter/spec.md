# Feature: `roadmap_query` filters by `Source:` provenance

Test contract for ANTS-4985.

## Problem

`Kind:` was selectable; `Source:` was not, so the field every item fills in
was unreadable by every query surface.

So "how many review fixes remain?" had no answer. The only clean count was by
`kind`, and `kind` under-reports it.

## Why provenance is not a `kind`

Measured 2026-09-09 against the live store, this project's active items: **36
are review-derived by `Source:`, and only 6 carry `review-fix` or
`audit-fix`.** The other 30 are `perf`, `doc`, `refactor`, `marketing`,
`implement`, `enhancement`. That is not misfiling — a review legitimately
produces work of any kind. `kind` answers *what sort of work*; `Source:`
answers *where it came from*; the two are orthogonal and one field cannot
carry both. Adding more provenance-shaped `kind` values deepens the overload
that produced the under-count.

## Why prefix, and why an array

The recognised values are DATED (`indie-review-2026-05-13`), so equality
answers nothing anyone asks. The column is free text — 2599 distinct values
over 6706 items, measured the same day — so there is no `accepted` list to
refuse against the way `kind` has one.

The array is not convenience. Stored items keep the spelling they were filed
under (`roadmap-format.md` § 3.5.3), so one origin has several live prefixes.
"From any review" is `from_review`'s question (INV-12).

## Invariants under test

- **INV-1** — `source` narrows the list by case-insensitive PREFIX, and
  composes with `status`.
- **INV-2** — an ARRAY matches if ANY prefix hits, which is what the two live
  review spellings require.
- **INV-3** — `source` composes with `kind`. The two filters are independent
  axes; applying both narrows to their intersection.
- **INV-4** — a present-but-empty `source` REFUSES with `bad_args`. An empty
  prefix matches everything, so returning the full set reads as "everything
  came from there" and cannot be told from no filter at all. This is the
  `bad_kind` reasoning applied to a filter that has no enum to check.
- **INV-5** — the envelope echoes the applied prefixes as `source` and reports
  `source_filtered_out`, so a zero-row answer is distinguishable from a filter
  that did nothing.
- **INV-6** — each bullet carries `source` as a field, beside `kind` and
  `lanes`. It was the only trailer column with a stored value and no field of
  its own.
- **INV-8** (ANTS-5094) — `source` takes at most 32 prefixes; more REFUSES
  with `bad_args`. Each prefix is tested against every bullet, and a
  truncated filter would return a result that looks complete.

## `mode:"sources"` — ANTS-4119 / ANTS-4993

The prefix filter needs a prefix, and the column has no closed set, so a
caller had to guess one. `mode:"sources"` lists the vocabulary.

- **INV-9** — it returns `sources[]` of `{source, active_count,
  shipped_count, total_count}`, busiest first, and no `bullets`. The
  default `group` is `"stem"`: a value with its first date and everything
  after it removed, so `indie-review-2026-05-13` and
  `indie-review-2026-06-04` count as `indie-review`.
- **INV-10** — `source_group:"exact"` keeps each distinct value, and the
  `source` prefix filter narrows which items are counted.
- **INV-11** — `section`, `id` and `ids` refuse `bad_mode_combo`; a
  `source_group` other than `stem` or `exact` refuses `bad_args`.
- **ANTS-7273** — in sources mode a `limit` above 500 is capped at 500, as
  on the list path. *Test:* `Ants7273SourcesLimitIsCappedAt500`.

## `from_review` — ANTS-8038

`tests/features/roadmap_source_origin/` holds which names are reviews.

- **INV-12** — `from_review:true` keeps the items whose `Source:` names a
  review, in any spelling, and `false` keeps the rest. It composes with
  `status`, `kind`, `source` and paging, in `bullets` and `headline_only`
  modes, on a file-backed and a store-backed project. The reply echoes
  `from_review` and `from_review_filtered_out`.
- **INV-13** — a full row carries `from_review: true` where it holds and no
  such key where it does not. A compact list row never carries it.
- **INV-14** — a value that is not a boolean refuses `bad_args`.
- **INV-15** — `from_review` and `priority` refuse `bad_mode_combo` beside `id`,
  `ids`, `mode:"section_index"` and `mode:"ledger"`, none of which filters.
  A `null` is no filter.

## Test shape

Drives `RemoteControl::cmdRoadmapQuery` against a seeded temp roadmap, the
same harness `roadmap_query_kind_filter` uses (the null `m_main` is never
dereferenced on this path). Behavioural throughout — the verb is pure enough
to call directly, so nothing here is a scrape.

Label: `features;fast`.
