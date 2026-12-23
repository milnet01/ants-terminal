# Feature: changelog_query (ANTS-3533)

Read-only MCP verb: a structured Keep-a-Changelog reader over CHANGELOG.md,
mirroring `roadmap_query`. Full contract: `docs/specs/ANTS-3533-changelog-query-read-verb-mirror.md`.

This test asserts the pure `ChangelogQuery::parse` parser (the net-new logic)
and source-scrapes the handler wiring.

## Parser invariants exercised (docs/specs/ANTS-3533-changelog-query-read-verb-mirror.md § 3, INV-2, INV-3, INV-10, INV-11)

- **INV-2** — recognises `## [<version>]` headings (em-dash / hyphen / no
  separator; bare `## [Unreleased]` → `unreleased=true` + version normalised),
  the dated `## <yyyy-MM-dd>` heading (version and date are that day; its
  entries and citations are not `[Unreleased]`'s),
  `### <Category>` sub-headings (any other non-canonical `###` resets category;
  a dated topic heading is INV-10's), `- `
  bullets + ≥2-space/tab continuation; a fenced block suppresses structure, but
  a column-0 `## [` inside an unterminated fence is a hard reset.
- **INV-3** — id extraction returns every `<P>-NNNN` token (P = roadmap prefix)
  in text+body joined, document order, deduped — covering trailing / multiple /
  mid-bold / mixed-parenthetical placements — and excludes `UTF-8` / `SHA-256` /
  `(SHA-256)` (prefix ≠ P).
- **INV-10** — a dated topic heading `### <YYYY-MM-DD> <Category> — <headline>`
  sets the category when the word after a valid date is canonical, so its
  bullets are entries counted in that version's rollup, beside the topic's own
  entry. An invalid date or a non-canonical word resets the category: after an
  `### Added` bullet, the bullets under such headings yield no entry.
- **INV-11** — such a heading is also an entry of its own, ahead of its
  bullets: `text` is the headline with the separator stripped, `body` its
  flush-left prose, and its `ids` come from both. An unparseable date, or a
  heading with neither a headline nor prose, makes no entry.
- Degenerate inputs (§ 3): empty changelog → no entries; a bullet before any
  version/category heading is skipped; per-version category rollup omits
  zero-count categories in canonical order.

## Handler refusals (INV-8)

- **ANTS-5146** — a present `id` or `ids` of the wrong JSON type (a number, a
  boolean, an object) refuses `bad_args` instead of returning the full list.

## Handler id lookup (INV-5)

- **ANTS-5147** — an `id` lookup returns every entry citing the id whatever
  `offset` or `limit` says, with `total` equal to that count and no
  truncation.

## The format check (ANTS-5543, `mode:"lint"`)

- **`ChangelogQueryLint.Ants5543EachShapeIsOneFinding`** — one fixture files
  each kind once, in line order, and leaves alone the preamble, a continuation
  line, one `**Theme:**` line, a dated topic's prose, a note in a section with
  no category, and — inside flat category blocks, where losing the exemption
  would fire — an HTML comment, a fenced block and a link reference.
- **`ChangelogQueryLint.Ants5543VersionNarrowsBothWays`** — `version` checks
  one section, and `unreleased` matches `Unreleased`.
- **`ChangelogQueryHandler.Ants5543LintModeIsReadOnly`** — the verb returns
  the findings, leaves the file byte-identical, and carries `findings:[]` on a
  clean file.
- **`ChangelogQueryHandler.Ants6637UnreadableFileRefusesLint`** — a
  CHANGELOG.md that exists but cannot be read refuses
  `changelog_read_failed`; it never lints as an empty, clean file.
- **`ChangelogQueryParse.Ants7811SuffixedCategoryHeadingCountsItsBullets`** —
  `### Fixed — …` and `### security - …` file their bullets under `Fixed`
  and `Security` and make no entry of their own; a word that only starts with
  a category, or a name that is none, still resets, and its bullets count in
  `uncategorised_count`. lint still calls each such heading
  `unknown_category`.
- **`ChangelogQueryHandler.Ants7811LintKindsFilter`** — `kinds` keeps only
  the findings of the kinds it names, while `counts` matches the unfiltered
  run; a release kind is accepted; null and `[]` are no filter; an unknown
  kind or a string refuses `bad_args`. The two lint tests above check every
  kind they see is one `kinds` accepts.
- **`ChangelogQueryHandler.Ants7811VersionIndexReportsUncategorised`** —
  `version_index` carries `uncategorised_count` on a version with a bullet
  under `### Notes`, and leaves it out of a version with none.
- **`ChangelogQueryHandler.Ants6989UnreadableFileRefusesEveryMode`** — the
  `entries`, `version_index` and `headline_only` modes refuse the same way;
  an unreadable file never reads as one with no entries.

Mutations run 2026-09-28 (rebuilt, run, restored, byte-compared), each
killed: drop the Theme exemption; report placeholder prose immediately; drop
the link-reference, comment or fence skip (these three SURVIVED until the
fixture moved those shapes into flat category blocks); never check order;
treat a dated topic as flat; ignore `version`; never report prose in a
category.

## The release checks (ANTS-5507, `release:true`)

- **`ChangelogQueryLint.Ants5507ReleaseChecksEachKind`** — a planned id and
  an id the roadmap lacks are `cited_not_shipped`; a shipped id named only in
  a fence is `shipped_not_cited`, but one on a bullet's continuation line is
  cited (ANTS-6282); a decided id is not;
  a tag with no section is `tag_without_section`.
- **`ChangelogQueryLint.Ants5507VersionPicksTheCitedSectionAndATaggedSectionIsClean`**
  — `version` moves the cited check to that section, and a tag whose section
  exists is no finding.
- **`ChangelogQueryLint.Ants7874SinceWidensTheCitedCheck`** — with
  `citedSince` set and no `version`, `cited_not_shipped` covers
  `[Unreleased]` and every section dated on or after it, and no older one.
  The handler sets it only when the call passes `since`.
- **`ChangelogQueryLint.Ants6831PartOfIdIsNotAShippingClaim`** — an unshipped
  id straight after "part of" (any case, in backticks or a link) is not
  `cited_not_shipped`; the same id cited plainly, on its own line or beside
  the "part of", still is.
- **`ChangelogQueryLint.Ants6624UnterminatedFenceEndsAtTheNextSection`** — a
  fence left open ends at the next column-0 `## [`, as `parse` reads it, so a
  later section's citation still counts and raises no `shipped_not_cited`.
- **`ChangelogQueryLint.Ants6933DatedTopicProseCites`** — an id in a dated
  topic's flush-left prose is cited, as `parse` files that prose as the
  topic's body; flush-left prose after a bullet, or in a flat category, is
  not.
- **`ChangelogQueryLint.Ants6284DecisionWrappedAcrossLinesIsRecorded`** — a
  `Release note (…): no CHANGELOG entry` decision counts when line breaks
  and indentation split it. The phrase without the `Release note (` form
  does not count.
- **`ChangelogQueryLint.Ants8018DescribedItemsAreNotUncited`** — an uncited
  shipped item whose headline an entry with no id holds, by the claim check's
  rule, is no finding and is named in `described`. An entry citing another id,
  one older than the window, or a headline under three words does not count.
- **`ChangelogQueryLint.Ants8012FoldKeepsKindsApart`** — `ids_only` folds each
  of `cited_not_shipped` and `shipped_not_cited` into one finding listing its
  ids; other kinds keep their rows.
- **`ChangelogQueryHandler.Ants5507ReleaseSinceMustBeADate`** — a malformed
  `since` refuses `bad_args`.

## The claim check (ANTS-5738, `mode:"claim"`)

- **`ChangelogQueryClaim.Ants5738MatchesByWordsAndQuotesTheLines`** — an
  entry matches when it holds two thirds of the claim's words, in any order
  and form; the match quotes the body lines holding one. Three of five is not
  enough.
- **`ChangelogQueryClaim.Ants5738AReleaseHoldsItsOwnAndOlderSectionsOnly`** —
  an entry of an older section counts, a newer one does not, and
  `[Unreleased]` counts only when it is named.
- **`ChangelogQueryHandler.Ants5738ClaimModeTakesATag`** — `v1.2.0` names
  section 1.2.0; no match is `ok:true, found:false`; a claim of small words
  only refuses `bad_args` and an unknown version `bad_version`.

## Wiring (source-scrape, INV-1/6/9)

- `changelog_query` registered via `rcDelegate(rc, &RemoteControl::cmdChangelogQuery)`.
- Present in the opt-in allowlists (`fields=` needs none since ANTS-4524 —
  every verb honours it): `isDefaultCompactTool`,
  `isOffloadEligible`, `isEtagSupportedTool`, `callerCwdContractFor` (Required).
- `canonicalCategories()` is public (hoisted for the `bad_category` echo).
