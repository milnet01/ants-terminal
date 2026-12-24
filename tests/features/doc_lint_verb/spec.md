# doc_lint_verb — verb-layer conformance

Contract for `tests/features/doc_lint_verb/test_doc_lint_verb.cpp`. Owning spec:
[`docs/specs/ANTS-3663-doc-lint-every-deterministic-doc.md`](../../../docs/specs/ANTS-3663-doc-lint-every-deterministic-doc.md).

Phase-1 rows only. `RemoteControl::cmdDocLint` needs a live `MainWindow`, so
behavioural rows drive the pure helper `docLintBuildResponse` — and, for the
half INV-2 asserts about narrowing, the engine — while wiring rows source-scrape
the registration sites. Same split as the doc_integrity, doc_symbols and
doc_dedup verb lanes.

**ANTS-5506 adds two `doc_facts` verb-layer rows: INV-26 and INV-28.** Both
need `cmdDocLint`'s two injected inputs (§ 2.6 of the owning spec) —
`projectVersion` from `.claude/bump.json`, `CMakeLists.txt` or
`pyproject.toml`, and the live `tools/list` verb schema — which only a real MainWindow-equivalent supplies.
`docLintBuildResponse` cannot exercise either, so both rows drive a real
`ants-mcpd` child process over stdio via `ants_test::McpdSession`
(`tests/features/standalone_mcp_server/mcpd_session.h`), the same harness
`tests/features/mcpd_call/` uses — `src/mcpdmain.cpp` wires the same
vocabulary provider `src/mainwindow.cpp` does.

## What each row locks

| Row | Invariant | Claim |
|---|---|---|
| `Inv2CheckFilterAndUnknownName` | INV-2 | `checks[]` narrows findings and `counts` together, and an unknown name is refused rather than read as "all". |
| `Inv8VerbContractMinimums` | INV-8 | `caller_cwd` is Required at both sites; a supplied path is validated before the walk; a well-formed non-existent in-root path refuses `not_found` (ANTS-5554); nothing to scan is `ok:true` with empty arrays. |
| `Inv11CapTruncatesAfterTheSort` | INV-11 | The page is a prefix of the uncapped run, the flag is set, and `counts` still describes the whole run. |
| `Inv13EtagNeverSkipsAFix` | INV-13 | The schema carries no `etag_match`, and `isEtagSupportedTool` has no entry. |
| `Inv26VersionTruthPrefersBumpFile` | INV-26 | `cmdDocLint` resolves `projectVersion` from `.claude/bump.json` before `CMakeLists.txt`: present, a document claim matching the CMake version but not the bump target produces a `version_drift` finding; absent, the same claim (now matching the CMake fallback) produces none. `version_unavailable` is false in both runs. |
| `Inv28LiveSchemaIsForwarded` | INV-28 | Once an `ants-mcpd` session has served `tools/list`, `doc_facts`'s `verbArgs` map is populated from the live schema: an unknown top-level key on a real verb call is flagged, including `etag_match` (doc_lint is outside `isEtagSupportedTool`, INV-13), and `schema_unavailable` is false. |
| `Ants7298ExcludeAndMaxDocBytes` | ANTS-7298 | `exclude` path globs (`*` crosses `/`) leave documents out of the walk and the reply counts them in `excluded`; `max_doc_bytes` raises the per-document cap so a document past the default is checked; a malformed value of either refuses `bad_args`. |
| `Ants6834NameInASkippedTrackedFileIsNoFinding` | ANTS-3661 INV-14 | Against real git, a name written only in a tracked `.wxs` or workflow file raises no `unresolved_symbol`; one only in a code comment, another document or an untracked file still does. |

## Why INV-2's guard run exists

The narrowing half asserts that one checker's findings are absent. That passes
against an engine producing nothing at all — the state it first ran in — so the
row opens with an unfiltered run asserting both checkers really do fire on this
fixture.

## Why INV-2's refusal arm is a scrape

The arm is a source assertion, and it asserts the
**guard** rather than the identifier — see the mutation table below for why that
distinction had to be made.

## Why INV-13 is a phase-1 row and a registration assertion

The exclusion from `isEtagSupportedTool` is unconditional from the first
version: there is one registration entry, so "the read phase has ETag support
and the fix phase gives it up" is not something the registration can express. A
test deferred to the fix phase would leave it unasserted for the whole life of
the read-only verb — exactly the window in which a reader adds the entry back by
symmetry with the five siblings.

It cannot be behavioural. A verb outside the ETag set returns no `etag`, so
there is nothing to feed back, and an arbitrary `etag_match` would fail to match
even for a verb that is in the set.

## Must fail first — what each mutation actually turned red

| Mutation | Turned red |
|---|---|
| Compute `counts` after the cap instead of before it | `Inv11CapTruncatesAfterTheSort` |
| Add `doc_lint` to `isEtagSupportedTool` — the obvious registration | `Inv13EtagNeverSkipsAFix` |
| Delete the unknown-check guard so any name reads as "all" | `Inv2CheckFilterAndUnknownName` |

The third mutation **survived its first attempt**, and the fixture was sharpened
rather than the claim softened. The original arm asserted that the handler
mentions `checkNames()`; that string also occurs in the `accepted` list the
refusal emits, so deleting the membership test left every assertion satisfied.
The arm now requires the negated membership test itself.

**ANTS-5506's mutations, run 2026-09-28** (each rebuilt, run, restored and
byte-compared):

| Mutation | What it actually turned red |
|---|---|
| INV-28: leave `encoding` out of the published `verbArgs` | `Inv28LiveSchemaIsForwarded` (3 findings: `encoding` fired) |
| INV-26: ignore `.claude/bump.json`'s version | `Inv26VersionTruthPrefersBumpFile` (0 findings where 1 was due) |

**ANTS-5294's mutations, run 2026-10-21** (each rebuilt, run, restored and
byte-compared):

| Mutation | What it actually turned red |
|---|---|
| INV-29: `DocIntegrity` ignores `textByRel` and reads the disk | `Inv29StagedTextReachesEveryChecker` |
| INV-29: `doc_lint` never hands `DocCitations` its `docText` | `Inv29StagedTextReachesEveryChecker` |
| INV-30: build the staged set from `docIntegrityEnumerate` | `Inv30StagedSetIsGits` |
| INV-31: delete the `staged` + `fix` guard | `Inv31StagedRefusalsRunNothing` |

## ANTS-6315 — the coverage switch reaches the spec checker

`spec_test_clause_coverage` from `.ants/project.json` is read on every `doc_lint`
call, so it and `spec_lint` agree about one spec. *Test:*
`DocLintVerb.Ants6315ProjectCoverageSwitchReachesTheSpecChecker`.

## ANTS-6637 — the sibling INV numbers reach the spec checker

On a project that numbers invariants once across its specs, an INV number a
sibling spec owns is no `invariant_id_gap` in `doc_lint`, as in `spec_lint`.
*Test:* `DocLintVerb.Ants6637SiblingInvNumbersAreNoGap`.

## ANTS-4917 — the reply counts distinct names

`check_stats.doc_symbols` carries `needles_total`, the distinct names the run
had, and `needles_checked`, how many it looked up (ANTS-3663 INV-32).
*Test:* `DocLintVerb.Ants4917NeedleTotalsReachTheReply`.

## ANTS-7833 — doc_symbols' unresolved list stands alone

Each `doc_symbols` row names its `doc`. `unresolved_by_shape` counts the
unresolved symbols, so its three parts add up to `counts.unresolved`. Names
passed in `external` are left out, a name also covering its call form. A
name shaped `ENV_VAR` that code quotes whole is `referenced`.
*Test:* `DocLintVerb.Ants7833UnresolvedListStandsAlone`.

## ANTS-7920 — several paths in one call

`paths` takes files and folders, wins over `path`, and checks each document
once. A path naming nothing refuses `not_found`, one outside the project
`bad_path`, and an empty or misshapen list `bad_args`. With `staged:true` it
narrows git's list. *Test:* `DocLintVerb.Ants7920PathsTakesSeveral`,
`DocLintVerb.Ants7920PathsNarrowsAStagedRun`.

## ANTS-7867 — a kinds filter, and no citation cap

`kinds` narrows `findings[]` and leaves `counts` whole. A kind the run never
found is named in `kinds_unmatched`. Every citation in a document is checked,
and a document past the scan's line limit is named with that limit. *Test:*
`DocLintVerb.Ants7867KindsFilterKeepsTheCounts`,
`DocLintVerb.Ants7867EveryCitationIsChecked`.

## ANTS-7848 — the bare names that resolve nowhere

`check_stats.doc_symbols.unresolved_bare` lists each once, with the first place
it was written. *Test:* `DocLintVerb.Ants7848UnresolvedBareNamesAreListed`.

## ANTS-7875 — version_unavailable says what to add

*Test:* `DocLintVerb.Ants7875VersionUnavailableNamesTheFix`.

## ANTS-7921 — many old specs name the mark that exempts them

Five or more documents with a `missing_section` finding add
`missing_section_hint`, here and in `spec_lint`. *Test:*
`DocLintVerb.Ants7921ManyOldSpecsNameTheMark`,
`SpecLintVerb.Ants7921ManyOldSpecsNameTheMark`.
