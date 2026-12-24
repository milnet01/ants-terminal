# roadmap_query `query` keyword filter — Feature Spec (ANTS-3391)

## Purpose
`roadmap_query` previously parsed a `query` arg but discarded it (surfaced
only as a non-fatal `ignored_args:["query"]` advisory), so a caller could
not search roadmap items by keyword — they had to fetch everything and
filter by hand. This adds a case-insensitive substring filter over each
bullet's text, composing with the existing `status` + `section=` filters.
It is a list-path filter, not a targeted selector.

## Invariants

- **INV-1** — `mcp::bulletMatchesQuery(bullet, needle)` is a
  case-insensitive substring test over the bullet's `headline` field:
  `"Crash"` matches a `"Crash on resume"` headline and `"crash"` matches it
  too (both directions case-folded).
- **INV-2** — the match also covers the `body` field, so a keyword that
  appears only in the continuation prose (not the headline) still matches.
- **INV-3** — the match also covers `headline_full` (the untruncated text
  emitted when a long headline was capped at 120 chars), so a keyword past
  the cap is still findable.
- **INV-4** — a needle absent from every surface searched returns false.
- **INV-5** — `cmdRoadmapQuery` wires the filter on BOTH emission branches
  via `applyQueryFilter`, building one `mcp::QueryMatcher` per filter rather
  than a per-bullet `mcp::bulletMatchesQuery` call (ANTS-5104), refuses to combine
  `query` with the targeted / aggregate surfaces (`bad_mode_combo` for
  `id` / `ids` / `mode:section_index` / `mode:bundles`), and echoes the
  applied `query` back in the envelope.
- **INV-6** — `roadmap_query`'s inputSchema declares the `query` property
  (so the dispatch layer recognises it and no longer flags it in
  `ignored_args`).
- **INV-8** (ANTS-3560) — when a `query` matches zero bullets on a roadmap
  that still contains id-bearing bullets, the empty-result warning is
  query-specific (`no bullet matched query "<q>"`, naming the count of
  id-bearing bullets searched and hinting at `ids:[...]` for a
  space/comma-separated multi-id query), NOT the ANTS-1538 "every entry
  has no [PROJ-NNNN] id" text. The gate distinguishes the two by the
  id-bearing count, taken after the ID-prune and before
  `applyQueryFilter`. Reported by Rolodex (2026-07-16): a
  space-separated multi-id `query` hit the misleading ANTS-1538 warning.
- **INV-9** (ANTS-4423) — INV-8 holds on the `section=` path as well, with
  its own message (`no bullet in this section matched query "<q>"`).
  Since ANTS-6129 both paths share one tail, so one gate serves both.
  ANTS-3560 shipped the query-aware
  branch on the full-file path only, so a section query that matched
  nothing kept the ANTS-1538 text and kept prescribing
  `include_narrator_bullets` / `include_section_headers` — two flags that
  cannot affect a keyword miss. Found in-session on this project's own
  `ROADMAP.md` (2026-08-17): 40 bullets in the target section, all
  id-bearing, `count:0`, warning blaming the ID filter; a control query on a
  keyword that does occur returned 37, which is what identifies the keyword
  filter as the cause. **A wrong reason is worse than no reason** — it sends
  the reader to re-issue with flags that change nothing and invites the
  conclusion that the section is full of narrator prose.
  *Test (INV-8 and INV-9):*
  `roadmap_query_prose_no_id_warning.Ants4423QueryMissIsNamedInBothArms`,
  which drives the verb in both arms; that bundle links `RemoteControl`.
- **INV-10** (ANTS-5257) — the match also covers `id` when `id` contains
  whitespace. On a github-task-list roadmap the bold title is parsed into
  `id`, so without this a bullet cannot be found by its own title. A real
  id never contains a space, so `query:"ants"` still does not match every
  `ANTS-NNNN` item. Both bullet-list paths echo `query_fields`, naming what
  was searched. *Test:* `QueryMatcher.Ants5257TitleParsedIntoIdIsSearched`
  in `tests/features/mcp_projection/`.
- **INV-11** (ANTS-7297) — `query` and `body_match` are matched whole,
  whatever their length; only the echoed copy is capped at 200 characters,
  and a clipped echo ends in "…" (ANTS-7827).
  *Test:* `roadmap_query_prose_no_id_warning.Ants7297LongQueryIsMatchedWhole`,
  which drives the verb.
- **INV-12** (ANTS-7297) — `query_headline_only:true` leaves the body out of
  the `query` match, and `query_fields` then omits `body`.
  *Test:* `roadmap_query_prose_no_id_warning.Ants7297QueryHeadlineOnly`.
- **INV-13** (ANTS-6281) — under `regex:true` a `query` starting `regex:`
  gets a `query_hint` saying the prefix is matched as literal text.
  *Test:* `roadmap_query_prose_no_id_warning.Ants6281LiteralRegexPrefixIsHinted`.
- **INV-7** (ANTS-3420 → ANTS-3422) — the `mainwindow.cpp` `roadmap_query`
  provider forwards `query` (and the ANTS-3402 `max_body_bytes` /
  ANTS-1907 `include_section_etags` / `section_etag_match` companions) to
  `cmdRoadmapQuery`. INV-5/INV-6 proved the handler and schema were
  correct, but the hand-maintained forward list omitted these args, so
  each was dropped at the MCP boundary and inert end-to-end. ANTS-3422
  retired that allowlist for a verbatim
  `rcDelegate(rc, &RemoteControl::cmdRoadmapQuery)` forward that passes the
  whole args object through — so every arg (present and future) reaches
  the handler by construction and the drop bug-class cannot recur.
- **INV-14** — under whole-word matching a term may start or end with a sign
  (`C++`, `--flag`); a sign beside the term in the text still bounds a word.

## Test
`tests/features/roadmap_query_keyword_filter/` (label `features`), in the
`test_core` bundle. INV-1..4 drive the pure `mcp::bulletMatchesQuery`
(Qt6::Core, in `ants_core_lib`); INV-5/INV-6 source-scrape
`remotecontrol.cpp` (`ANTS_RC_SOURCES`) and `claudeintegration.cpp`
(`SRC_CLAUDE_INTEGRATION_CPP_PATH`) for the wiring; INV-7 source-scrapes
`mainwindow.cpp` (`SRC_MAINWINDOW_CPP`) for the dispatch forward. Verify
INV-1..4 fail against pre-ANTS-3391 source (the matcher did not exist) and
INV-7 fails against pre-ANTS-3422 source (the verbatim `rcDelegate`
forward was absent — the provider still used the hand-maintained per-arg
lambda).
