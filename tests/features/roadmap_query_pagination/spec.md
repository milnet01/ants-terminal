# Feature spec: roadmap_query pagination + auto-truncate (ANTS-1436)

Live test of ANTS-1437 reproduced the Vestige spillover on this
repo's own ROADMAP.md (74,636 chars on one line, exceeded the 25k-
token cap, spilled to tmpfile). ANTS-1436 adds offset/limit args
and a server-side measure-then-cut auto-truncate so full-active
responses come back in chunks the caller can parse directly.

## Invariants

- **INV-1 / default unchanged for small roadmaps.** No pagination
  args + roadmap fits under soft cap → envelope omits
  offset/limit/total/truncated/next_offset. Source anchor:
  `shouldEmitPaginationFields` returns false when no caller arg AND
  no auto-truncate.
- **INV-2 / explicit args echo back.** caller's offset/limit echo
  in the envelope after clamping.
- **INV-3 / auto-truncate fires on large filtered.** When
  `measureCutPoint(filtered) < filtered.size()` and caller didn't
  pass limit, envelope carries `truncated:true` + `next_offset`.
- **INV-4 / next_offset advances by slice.length.**
  `next_offset == offset + slice.length` when truncated.
- **INV-5 / offset past end returns empty.** `offset >= total`
  returns empty bullets[], offset == total, no next_offset.
- **INV-6 / section_index paginates (ANTS-1729, supersedes the
  ANTS-1436 rejection).** mode: section_index now ACCEPTS offset/limit
  and routes its `sections[]` array through
  `PaginationEngine::pageBullets` (auto-truncate under the soft cap when
  limit omitted; explicit offset/limit page). The old
  `"section_index mode does not accept offset/limit"` refusal is gone.
  Source anchor: `ANTS-1729` in cmdRoadmapQuery.
- **INV-7 / filter order: status/rollup before pagination.** Total
  reflects post-filter count; pagination operates on that set.
- **INV-8 / bad_args on non-numeric or negative.** `offset:"foo"`,
  `offset:-1`, `limit:0`, `limit:"bar"` all return
  `{ok:false, code:"bad_args"}`.
- **INV-9 / explicit limit is a cap (ANTS-5651).** An explicit
  `limit` is clamped to [1, 500] and bounds the page. Small rows:
  `limit:500` returns 500. Rows too large for
  `PaginationEngine::softCapBytes()`: the page is cut by bytes,
  keeps at least one row, and carries `truncated:true` +
  `next_offset`. `limit` echoes the caller's clamped value and
  `downshifted` stays false. roadmap_query adds `page_reason` naming the
  byte cap and the next `offset` (ANTS-7829; *Test:*
  `Ants7829ShortPageSaysWhy`).
- **INV-12 / an auto-sized page fits under the offload threshold
  (ANTS-5571).** The auto path's soft cap is
  `PaginationEngine::softCapBytes()`: `kSoftCapBytes`, lowered to the
  live `mcp::offloadThresholdBytes()` less `kOffloadMarginBytes`. So
  a page the engine sized leaves the margin for its envelope. A list
  between the threshold and `kSoftCapBytes` is now trimmed. With a
  threshold above `kSoftCapBytes`, the cap stays `kSoftCapBytes`. An
  explicit-`limit` page is cut to the same cap (INV-9).
- **INV-13 / offload:false widens an explicit page (ANTS-8011).** With `limit`
  and `offload:false` the cap is `PaginationEngine::kWidePageBytes`, still under
  the client's 25k-token spill, so a long headline list comes back in one call.
  Without `limit`, or with any other `offload`, the cap is `softCapBytes()`, and
  `page_reason` names the wider page. changelog_query pages the same way, and both
  verbs declare `offload`, since a client does not send an undeclared argument.
  *Test:* `Ants8011OffloadFalseWidensThePage`.
- **INV-11 / one helper call site per emission branch.** The
  PaginationEngine::pageBullets call appears once per emission
  branch: two in cmdRoadmapQuery (the bullet tail the section and
  full-file arms share, ANTS-6129, and section_index) and three in
  cmdChangelogQuery (entries, version_index and the word search). Source-scrape regression asserts the count.

## Test scope

Two-layer:
- **Pure-function tests** on `PaginationEngine::pageBullets` —
  edge cases (empty array, single bullet, exact-at-cap, just-over-
  cap, offset past end, explicit limit + auto-pick interaction).
- **Source-scrape** on `cmdRoadmapQuery` for the call-site count,
  bad_args / bad_mode_combo anchors and the schema entry.
