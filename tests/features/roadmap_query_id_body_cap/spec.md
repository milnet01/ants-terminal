# ANTS-3425 — roadmap_query by-id `max_body_bytes` honoured end-to-end

## Problem

`roadmap_query` caches every bullet's `body` field in
`m_roadmapCacheBullets`. A targeted `id` / `ids` fetch may raise the body
cap via `max_body_bytes` (ANTS-3402): `cmdRoadmapQuery` parses it into
`idBodyCap` (clamped `[2000, 16384]`) and the id/ids branches call
`rcCapBodyFields(matches, idBodyCap)`.

But `rcCapBodyFields` only *shrinks* (`body.left(cap)` when the body is
longer than `cap`). ANTS-3402 raised the cache STORE cap to
`kRoadmapQueryBodyStoreCap` (16384) in `rcBuildBulletCacheArray` only — the
three INLINE builders that populate `m_roadmapCacheBullets` on the common
paths (full-file pre-fill, section_index lazy-fill, full-file lazy-fill
after a section hit) still called `rcSetBodyFields(o, b.body)` with the
default 2000 cap. So the cached body was pre-truncated to 2000, and a
larger `max_body_bytes` could never restore it — the arg was inert. A
caller after a large epic's full body got it cut at ~2000 chars and had to
fall back to a full-file Read of the 2 MB ROADMAP.md.

## Fix

Every builder that populates `m_roadmapCacheBullets` stores the body at
`kRoadmapQueryBodyStoreCap`, matching `rcBuildBulletCacheArray`. List and
section emission still re-truncate to the 2000 list cap at emission time
(`rcCapBodyFields(page.slice, kRoadmapQueryBodyCap)`), so only the opt-in
id/ids fetch sees the larger body. RAM is bounded by the roadmap file size
(Σ bodies ≤ the file), the bound ANTS-3402 already accepts.

## Invariants

### INV-1 — id fetch honours max_body_bytes

`cmdRoadmapQuery({id, max_body_bytes: 6000, include_body: true})` against a
bullet whose body exceeds 2000 chars returns a `body` longer than the 2000
default cap (up to the requested 6000).

### INV-2 — ids[] fetch honours max_body_bytes

The plural `ids:[...]` path applies the same raised cap: a matched bullet's
returned `body` exceeds 2000 chars.

### INV-3 — list emission still caps at 2000

An unfiltered list fetch (no `id`/`ids`, no `max_body_bytes`) still returns
each `body` truncated to the 2000 list cap with `body_truncated: true` —
the raised store cap is reserved for the targeted fetch.

### INV-4 — a truncated body keeps its head AND its tail

`cmdRoadmapQuery({include_body: true})` against a bullet whose body exceeds
the 2000 list cap returns a body of exactly 2000 chars containing the first
prose line, the last prose line, and an explicit `… [body elided — tail
follows] …` marker between them. Head-only truncation served the OLDEST
text as the answer to "what is the state of this item?" on an append-only
progress-log body (DOOM feedback, ANTS-3736).

### INV-5 — the tail survives the 16384 store cap

A body larger than `kRoadmapQueryBodyStoreCap` lost its tail at the CACHE
truncation site, before any emission cap ran — so no `max_body_bytes` value
could reach it. A ceiling fetch (`max_body_bytes: 16384`) on a ~20 K-char
body must still contain the tail sentinel.

### INV-6 — a targeted fetch's DEFAULT cap scales with the id count

ANTS-4091. Head+tail elision keeps both ends and drops the MIDDLE — which
is where a bullet's resume plan sits, so the one part the caller opened the
bullet to read is the part that goes. On a targeted fetch that cost was
avoidable: the caller has already narrowed the payload to the ids it named,
yet the default stayed at the 2000 list cap and only an explicit
`max_body_bytes` raised it.

A targeted `id` / `ids` fetch with no `max_body_bytes` now defaults to
`kRoadmapQueryBodyStoreCap / n` clamped to `[2000, 16384]`, where `n` is the
number of requested ids (1 for singular `id`). So `{id, include_body}`
against a ~3000-char body returns the body WHOLE — both sentinels present
and no `[body elided` marker. An explicit `max_body_bytes` still wins over
the derived default, and list / section / section_index paths are unchanged
(INV-3).

### INV-7 — the scaled default keeps the targeted payload bounded

The `/n` divisor is what makes INV-6 safe: a 9-id fetch (16384 / 9 < 2000)
falls to the 2000 floor, so total body payload on the targeted path stays
bounded at roughly the 16 KiB store cap however many ids are named. A
9-id fetch of long-bodied bullets emits each body at 2000 with
`body_truncated: true`.

### INV-8 — the elision marker names the remedy

The ANTS-3736 marker said only that text was elided, not how to read it. It
now also names `max_body_bytes` as the way to get more, and still carries no
counts — the byte-stability property ANTS-3736 relies on (a re-elision at
emission must not render a stale count). The marker still begins `[body
elided`, which INV-4 pins.

## Test plan

End-to-end against a seeded temp ROADMAP.md (a bullet with a ~3000-char
body) driving `RemoteControl::cmdRoadmapQuery` live (path resolved from
`caller_cwd`, `m_main`-independent). INV-1/2 assert the returned body
exceeds 2000; INV-3 asserts a plain list fetch stays capped at 2000. The
test FAILS against pre-fix code (cached body pre-truncated to 2000, so the
raised cap is inert) and passes after. This is the end-to-end coverage
ANTS-3402's source-scrape test missed.

## ANTS-4981 — the applied cap is announced when it differs

When `max_body_bytes` is given and the cap applied differs from it (raised to
the 2000 floor, or lowered to the id-count ceiling), an id or ids fetch that
returns bodies carries `body_cap_clamped:true` and `max_body_bytes_effective`.
A cap applied as asked adds neither key. *Test:*
`roadmap_query_id_body_cap.Ants4981ClampIsAnnounced`.

## ANTS-5477 — a targeted reply shortens its bodies before it spills

When the result offload is on for the call, an id fetch, or an ids fetch
paged down to one row (ANTS-7822), whose reply would reach the offload
threshold re-elides its bodies, with the same marker, until the reply
fits. It then carries `bodies_shrunk_to_fit:true` and
`max_body_bytes_effective`, and only a reply that still does not fit at the
floor spills. INV-7's 2000 floor holds when offload is off. A single id asked
for with `max_body_bytes` is left to spill, since that is ANTS-4630's route
to the middle of a long body. *Tests:* the `Ants5477*` cases in
`test_roadmap_query_id_body_cap.cpp`.

ANTS-6918 — the size measured is the whole reply: on both the id and the ids
path, `duplicate_ids` is added before the bodies are shortened. It carries
only the fetched ids' entries (ANTS-7350), so it cannot outweigh a body.
*Test:* `roadmap_query_id_body_cap.Ants6918IdFetchCarriesOnlyItsOwnDuplicates`
(the scoping; the order has no test of its own).

ANTS-6825 — a shortened reply also carries `shrink_reason`, naming the
inline limit. *Test:* `roadmap_query_id_body_cap.Ants6918IdFetchCarriesOnlyItsOwnDuplicates`.

## ANTS-7822 — an ids fetch pages instead of shortening

When the result offload is on for the call and an ids fetch's reply would
reach the offload threshold, it returns the rows that fit whole, in document
order, and names the rest in `remaining_ids`. `page_reason` names the limit,
`count` counts the rows returned, and `duplicate_ids` covers only them;
`matched_ids`, `found` and `all_ids_resolved` still describe the whole
request. Passing `remaining_ids` as `ids` fetches the rest; an id already
returned is never named again, even where the roadmap holds it twice. At least one row comes
back; a lone row still over is shortened as ANTS-5477 says. *Tests:*
`Ants7822IdsFetchPagesInsteadOfShrinking`, `Ants7822DuplicateIdIsNotNamedAgain`,
`Ants7822PageNamesTheLimit`.

## ANTS-5467 — `max_body_bytes` on the list and section paths

A list or section query that returns bodies emits them at one list cap, 2000
by default (INV-3). `max_body_bytes` had been ignored on both paths; it may
now LOWER the cap, clamped to `[400, 2000]`: the 2000 ceiling is INV-3's
payload bound across many rows, and 400 is the floor ANTS-5477 shortens to.
The cap is applied before pagination, so a page is sized by the bodies it
emits; the list path had measured at the 16 KiB store cap. A cap that
differs from the one asked for is announced as ANTS-4981 announces it.
`body_from_end` stays targeted-only. *Tests:* the three `Ants5467*` cases in
`test_roadmap_query_id_body_cap.cpp`.

## ANTS-5468 — `body_match` keeps only the matching body lines

`body_match` filters each returned body to the lines that contain it,
case-insensitively; `body_match_regex:true` reads it as a case-insensitive
regular expression, and a malformed one refuses `bad_args`. It runs on the
list, section, id and ids paths, against the whole body before any cap, and
turns bodies on. Each filtered row carries `body_lines_dropped`, and the
envelope echoes `body_match`. It refuses `bad_mode_combo` with
`include_body:false` and under `headline_only`, `section_index`, `bundles`
and `report`, which emit no body. *Tests:* the three `Ants5468*` cases in
`test_roadmap_query_id_body_cap.cpp`.

## ANTS-6203 — a literal `body_match` that reads like a pattern is refused

Where `body_match` runs in literal mode, keeps no line of any body, holds a
regex metacharacter other than a lone `.`, and compiles as a regex, the call
is refused `bad_args` with an error naming `body_match_regex:true`
(ANTS-7809). It runs on the same paths as `body_match`. A plain word, a
pattern that does not compile, a match and regex mode are not refused.
*Tests:* `Ants6203HintsAtRegexOnLiteralMiss`.

## ANTS-6996 — `body_match_context` keeps lines around each match

`body_match_context: N` also keeps the N lines either side of each line
`body_match` keeps, as `grep -C` does; windows that touch are kept once.
N is a whole number from 0 to 10, default 0; anything else refuses
`bad_args`. The envelope echoes a non-zero N. *Tests:*
`Ants6996ContextLinesAroundAMatch`.

## ANTS-7244 — `body_match` drops list rows that lack the text

On the list and section paths, a row with no matching line is dropped
(ANTS-7809). An `id` or `ids` fetch keeps its rows, so a named item that lacks
the text is not read as missing. The envelope carries `body_match_rows_hit`:
how many rows kept at least one line. A list that `body_match` emptied says
so in `warning`. *Tests:* `Ants7244CountsRowsThatKeptALine`.
