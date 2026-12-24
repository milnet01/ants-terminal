# ANTS-1436 — `roadmap_query` pagination + auto-truncate for large active payloads

**Status:** shipped 2026-05-16 (commit f9647bc; `src/paginationengine.{h,cpp}`
+ `cmdRoadmapQuery` offset/limit; tests `tests/features/roadmap_query_pagination/`).
**Amendment (2026-10-12, ANTS-5651):** INV-9 makes an explicit `limit` a
cap, cut by bytes. Built (ANTS-5651).
**Kind:** perf.
**Lanes:** `remotecontrol` (`cmdRoadmapQuery`), MCP tool descriptor.
**Source:** vestige-cc-feedback-2026-05-16.
**Pairs with:** ANTS-1437 (section_index — primary discovery surface,
removes ~80% of the need for full-active queries), ANTS-1287
(section mode — the targeted-bullet primitive), ANTS-1398 (rollup
filter — same-direction trim, small-payload end).

## Problem

Vestige CC session 2026-05-16: `roadmap_query{status:"active"}` on
Vestige's Phase 10.9 roadmap returned ~100 KB of JSON on a single
line, exceeding the MCP client's 25k-token response cap. The CC
client spilled the response to a tmpfile, forcing Vestige to walk
the file via Python slices instead of consuming the JSON directly.

First-hand reproduction during the ANTS-1437 live test: a
no-arg `roadmap_query{}` on this repo's own ROADMAP.md returned
74,636 chars on one line. Same spillover. Confirmed.

The spillover is a real workflow break:
- The assistant pays the cost twice — once on the spill-file write,
  once on the slicing-back-into-context steps.
- The structured `bullets[]` array is broken into raw text slices
  the consumer has to re-parse.
- Caching layers (ANTS-1357 idempotent-read) can't help — the
  response is too large to cache by design (cap exists for a
  reason).

ANTS-1437 (section_index) addresses **discovery**. ANTS-1287
(section mode) addresses **targeted drill-in**. But the "show me
everything active across the project" use case — common during
planning sweeps, bundle composition, cross-version inventory — still
hits the cap.

## Goal

The full-active payload comes back in size-bounded chunks the
caller can consume directly:

- **Pagination args** (`offset`, `limit`) — caller-controlled paging
  through the bullets array.
- **Auto-truncate fallback** — when no `limit` is supplied AND the
  response would exceed a server-side soft cap (~20 KB JSON
  envelope), emit a truncated response with `truncated:true` and
  `next_offset` so the caller knows there's more without having to
  pre-guess the page size.

Both mechanisms cooperate. The default unfiltered call stays
"works for small roadmaps, degrades gracefully on large ones."

## Design

### Args

```jsonc
{
  // Existing args (status, section, mode, include_section_headers,
  // caller_cwd) unchanged.

  "offset": 0,         // optional, default 0; first bullet index to emit
  "limit": null        // optional; cap on bullets[] length. null → server default
}
```

`offset` clamped to `[0, totalAfterFilter]`. `offset` past end → empty
`bullets[]` with `count:0`, `total:N`, no `next_offset`.

`limit` clamped to `[1, 500]`. Default when unspecified: server picks
based on auto-truncate (see below).

Unknown arg types (e.g. `offset:"foo"`) → bad_args envelope per the
existing hygiene pattern. Negative offset, or limit < 1 → bad_args.

### Auto-truncate path

When caller does NOT supply `limit` and the response would exceed
the soft cap, server picks a smaller page size (`effective_limit`, not built as a
field; the envelope's `limit` carries it) to keep the
response under cap. Algorithm (measure-then-cut, not estimate):

1. After filtering (status + rollup-removal), serialize the
   `bullets` array to Compact JSON: `arr_bytes =
   QJsonDocument(filtered).toJson(Compact).size()`. **Microseconds
   on 100 KB**, far cheaper than the imprecision cost of an estimate.
2. If `arr_bytes <= softCapBytes() - kEnvelopeOverheadBytes`, emit
   all (no truncation).
3. Otherwise, find the largest `n` such that serializing
   `filtered.mid(offset, n)` fits under that budget (the envelope has
   its own ~512 B of `ok`/`path`/`count`/`filter`/`total`/etc.),
   keeping at least one row (ANTS-5103). Emit `filtered.mid(offset, n)`
   with `truncated:true`, `next_offset: offset + n`.

Constants:
- `kSoftCapBytes = 20480` (~20 KB; the soft cap before MCP response
  truncation triggers a tmpfile spill)
- `kEnvelopeOverheadBytes = 512` (conservative for the wrapper
  fields; fits all known envelope shapes including the wrap header
  from ANTS-1294)
- ANTS-5571: the cap in force is `softCapBytes()`, which lowers
  `kSoftCapBytes` to the live offload threshold less
  `kOffloadMarginBytes`, so an auto-sized page fits under it.
  Contract: `tests/features/roadmap_query_pagination/spec.md` INV-12.
- ANTS-8011: `kWidePageBytes` replaces that cap when the caller passes
  `limit` and `offload:false`. Contract: INV-13 there.

**Why measure-then-cut over multiplier-estimate.** Cold-eyes review
2026-05-16 H3: actual bullet sizes on this repo's `ROADMAP.md` are
median 106 B / p99 172 B (measured live), not the 150-220 B initial
estimate. A 180 B/bullet multiplier would auto-truncate at ~113
bullets when the real payload could fit ~190. Measure-then-cut
costs ~1 ms on a 75 KB payload and is exact.

`effective_limit` (not built; the envelope's `limit` carries the value)
is the auto-picked `n` OR the caller's explicit `limit`. Auto-pick only fires when the caller omitted `limit`. An
explicit `limit` (clamped to [1, 500]) is a cap, not a promise: the
page holds at most `limit` rows, cut further by INV-9.

### Envelope additions

```jsonc
{
  "ok": true,
  "bullets": [...],
  "path": "...",
  "count": 113,           // bullets.length (post-truncation)
  "filter": "active",
  // ANTS-1436 — pagination fields. Always emitted when offset/limit
  // were involved (caller passed OR server truncated).
  "offset": 0,            // echo of offset (default 0)
  "limit": 113,           // effective limit (caller's, or auto-picked)
  "total": 491,           // post-filter total before pagination
  "truncated": true,      // bullets.length < total - offset
  "next_offset": 113      // ONLY emitted when truncated; absent otherwise
}
```

`total` always present when pagination applies — caller knows how
many pages to walk. `truncated` is informational; `next_offset` is
the actionable handle.

When pagination doesn't apply (small roadmap, no caller args, full
fit under cap), the envelope omits `offset`/`limit`/`total`/`truncated`/
`next_offset` entirely (back-compat with pre-1436 callers).

### Interaction with existing modes

- **section_index mode (ANTS-1437)** — pages its `sections[]` array
  through the same helper (ANTS-1729; INV-6).
- **section mode (ANTS-1287)** — pagination args ACTIVE. A single
  section can have hundreds of bullets too; caller pages through
  that section's slice. Truncation logic identical.
- **status filter** — runs BEFORE pagination (existing order). `total`
  is the post-status-filter count.
- **include_section_headers** — runs BEFORE pagination (existing
  order). Rollup bullets are removed before counting.

### Dispatch forwarding

The dispatch forwards `offset` and `limit` verbatim (NOT type-gated) so the
handler can emit `bad_args` on non-numeric input. Since ANTS-3422,
`roadmap_query` is registered through `rcDelegate` in
`src/mcptoolregistry.cpp`, which passes the whole `args` object to the
handler, as it does for every verb registered that way.

Handler-side check in `cmdRoadmapQuery`:

```cpp
const QJsonValue offsetVal = req.value("offset");
if (!offsetVal.isUndefined() && !offsetVal.isDouble()) {
    return /* bad_args envelope per INV-8 */;
}
```

## Invariants

- **INV-1 / default unchanged for small roadmaps.** A roadmap whose
  full-active payload fits under the soft cap returns the same
  envelope as pre-1436 (no `offset`/`limit`/`total`/`truncated`/
  `next_offset` fields). Detection: no caller `offset`/`limit` and
  the measured page was not truncated (`shouldEmitPaginationFields`).
- **INV-2 / explicit pagination args echo back.** When caller passes
  `offset` and/or `limit`, those values appear in the envelope
  (clamped if out of range; echoed pre-clamp via a separate field?
  no — echo post-clamp, the clamped value is what the server actually
  used).
- **INV-3 / auto-truncate fires above soft cap.** When the
  **measured** serialized size of `filtered` exceeds
  `softCapBytes() - kEnvelopeOverheadBytes` and caller didn't
  supply `limit`, the server finds the largest `n` such that
  `filtered.mid(offset, n)` fits, keeping at least one row (ANTS-5103).
  Envelope carries `truncated:true` and `next_offset: offset + n`.
  Measure-then-cut (not multiplier-estimate) per cold-eyes H3.
- **INV-4 / next_offset advances by the rows returned.**
  `next_offset == offset + bullets.length` whenever `truncated` is
  true. A caller paging with `offset := response.next_offset`
  receives the next chunk; final page has `truncated:false` and
  omits `next_offset`.
- **INV-5 / offset past end returns empty.**
  `offset >= total` returns `{bullets:[], count:0, offset:total,
  total:N, truncated:false}`. No `next_offset` (nothing more to
  fetch).
- **INV-6 / section_index paginates (ANTS-1729).** With
  `mode:"section_index"`, offset/limit page the `sections[]` array
  through `PaginationEngine::pageBullets`, as for bullets. The
  original refusal is withdrawn.
- **INV-7 / status + rollup filters run first.** A bullet that
  status-filters out OR is rollup-filtered out (per ANTS-1398) is
  NOT in `total`. Pagination operates on the post-filter set.
- **INV-8 / bad_args on negative / non-numeric.** `offset:-1`,
  `limit:0`, `offset:"foo"`, `limit:"bar"` all return
  `{ok:false, code:"bad_args"}`. Caller-side gating, not silent clamp.
- **INV-9 / explicit limit is a cap (amended by ANTS-5651).** An
  explicit `limit`, clamped to [1, 500], bounds the page at `limit`
  rows from `offset`. Those rows are then cut by the same
  measure-then-cut as INV-3, against `softCapBytes() - kEnvelopeOverheadBytes`, keeping
  at least one row. A cut page carries `truncated:true` and
  `next_offset`, per INV-4. Where an envelope echoes `limit`, it is
  still the caller's clamped value (INV-2), so it can exceed the rows
  returned. No downshift to lean rows: that stays on the auto path.
  This applies to every caller of `PaginationEngine::pageBullets`,
  so `changelog_query` pages the same way. Before ANTS-5651 the
  explicit `limit` was honoured whole, and a large page offloaded.
- **INV-10 / mtime invalidation breaks paging contract.** If
  `ROADMAP.md` mtime advances between paged calls, the cache is
  wiped (per `m_roadmapCacheMtimeMs` check at
  `remotecontrol_roadmap_query_verb.cpp`) and the next call re-parses against
  the new content. A caller paging with `offset:=prior_next_offset`
  may receive a different bullet set (duplicates or misses).
  Documented limitation — callers needing transactional consistency
  should consume in one call. Cold-eyes review 2026-05-16 L4.
- **INV-11 / one helper call site per emission branch.** The
  pagination logic lives in
  `PaginationEngine::pageBullets(arr, offset, limit, downshift = {})`
  (`src/paginationengine.{h,cpp}`, joined to `ants_core_lib`); the
  cap is read inside, from `softCapBytes()`. Called once per
  emission branch: in `cmdRoadmapQuery`, the section-bullet,
  full-file and section_index branches; in `cmdChangelogQuery`,
  its two list branches. Source-scrape regression test asserts the
  call-site count (cold-eyes review 2026-05-16 M5).

## Tests

`tests/features/roadmap_query_pagination/`:
- **`spec.md`** — INVs above.
- **`test_roadmap_query_pagination.cpp`** — source-scrape +
  source-walk:
  - INV-1: small-roadmap envelope shape (no pagination fields).
  - INV-2: arg echo + clamp behaviour.
  - INV-3: auto-truncate trigger anchor.
  - INV-4/5: next_offset advance + offset-past-end shape.
  - INV-6: section_index pages `sections[]`.
  - INV-7: filter order — status/rollup runs before pagination.
  - INV-8: bad_args refusal on each invalid input shape.
  - INV-9: explicit limit bounds the page, then the byte cut trims it.
    `Inv9ExplicitLimitHonoured` (removed; replaced by
    `Inv9ExplicitLimitCutToSoftCap`) and `Inv9LimitClampedTo500` asserted the
    old whole-page behaviour; the latter is rewritten: the clamp test uses rows
    small enough that 500 fit under the budget, and a large-row case
    checks `truncated`, `next_offset` and no downshift.

Pure-function pagination logic factored into a small helper (e.g.
`PaginationEngine::pageBullets(arr, offset, limit)` in
`ants_core_lib`) so unit tests don't need the full `cmdRoadmapQuery`
roundtrip. The helper takes the post-filter JsonArray and returns
the paginated slice + envelope-augment hints. Source-scrape covers
the dispatch + envelope-emission sites; helper covers the math.

## RAM / build cost

In-process: zero new state (pagination is stateless — args in, slice
out). Token-on-the-wire impact: positive (auto-truncate keeps the
response cacheable + parseable; pre-fix a 100 KB response evicted
the idempotent-read cache anyway). Code: ~80 LoC in
`cmdRoadmapQuery`, ~40 LoC dispatch fwd, ~30 LoC helper, ~250 LoC
test = **~400 LoC**.

## Migration

Additive. Callers that ignore the new envelope fields get truncated
responses they previously got spilled-to-file responses for — a
strict improvement (they actually get bullets they can parse).
Callers that read the new fields can page deterministically.

No removed envelope fields, no renamed fields. Schema only adds.

## Pairs / cross-refs

- **ANTS-1437** — section_index mode. Removes ~80% of the need for
  this fix (caller asks for slug list, picks one, drills in). This
  spec covers the remaining 20%: "give me everything active, I'll
  paginate."
- **ANTS-1287** — section mode. Pagination args apply within a
  section too (sections can be large).
- **ANTS-1398** — rollup filter. Runs before pagination so `total`
  is meaningful to the caller.
- **ANTS-1357** — idempotent-read cache. Once paginated, the
  individual page responses ARE cacheable (each fits under cap).
  Pre-1436, the giant unpaginated response was never cached.

## Open questions

- **Should auto-truncate be opt-out via `no_truncate:true`?**
  Resolved: NO. A caller that needs the full payload pages
  deterministically via INV-4. Since ANTS-5651, `limit` no longer
  bypasses the byte cut either.
- **`kBulletAverageBytes` adaptive vs constant?** Resolved by
  cold-eyes H3 fold-in: replaced with **measure-then-cut** binary
  search. No constant needed; the actual serialized bytes drive
  the cut point, so dialect (ants-v1 vs GFM) is auto-handled.
- **Cursor-based vs offset-based pagination?** Resolved: offset for
  v1. The mtime-invalidation hazard (INV-10) is documented; the
  typical use is one-shot enumeration where add-during-paging is
  rare. Revisit only if a real bug report surfaces.

## Cold-eyes loop log

Rows live in [`../reviews/ANTS-1436-roadmap-query-pagination-auto-truncate-loop-log.md`](../reviews/ANTS-1436-roadmap-query-pagination-auto-truncate-loop-log.md).
