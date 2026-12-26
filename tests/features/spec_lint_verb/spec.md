# spec_lint — verb-layer conformance

Contract for `tests/features/spec_lint_verb/test_spec_lint_verb.cpp`. Owning
spec: [`docs/specs/ANTS-3662-spec-lint-greppable-half-spec.md`](../../../docs/specs/ANTS-3662-spec-lint-greppable-half-spec.md).

Behavioural rows drive the pure helpers (`SpecLint::check`,
`RemoteControl::specLintBuildResponse`) and the handler on a
`RemoteControl` with no `MainWindow`; wiring rows source-scrape the
registration sites.

## What each row locks

| Row | Invariant | Claim |
|---|---|---|
| `Inv4CommandClauseIsACandidate` | INV-4 | A command clause with no stated expectation fires as a **candidate** — never `autoFixable`, `auto_fixable` absent from the wire — and the engine executes nothing. |
| `Inv7RefusalMinimums` | INV-7 | `caller_cwd` Required at both declaration sites; `path` validated before enumeration; nothing to scan → `ok:true` with empty findings. |
| `Ants5554MissingPathRefusesNotFound` | ANTS-5554 | A `path` naming nothing refuses `not_found` on `spec_lint`, `doc_lint`, `doc_integrity`, `doc_symbols`, `doc_dedup` and `doc_citations`, as does any missing entry in `doc_integrity`'s `paths`. `doc_lint` with `staged:true` does not, since a staged-only path is absent from disk. |
| `Ants7816DocLintListsEmptySkippedAndCheckErrors` | ANTS-3663 § 2.1 | A clean `doc_lint` run returns `skipped` and `check_errors` as empty arrays, not absent. |
| `Ants4127SurfaceFieldsReachTheWire` | ANTS-4127 INV-3..5, 7, 10 | `surfaces_resolved` / `surfaces_checked` always emitted (including the falsifying `true` + `0` pair); the three new kinds carry `invariant` / `surface` / `spec_status` on the wire, with `spec_status` a **present** key holding `null`; the handler gathers both sets and sums the counter; the live `tests/features/` scan is non-empty and `wired ⊆ existing`. |
| `Ants4737CountsAreUncappedAndOnlyFindingsAreTrimmed` | ANTS-4737 | `counts` and `findings_total` are taken over the full list; `max_findings` trims `findings[]` alone and sets `truncated`. Two caps over one unchanged list report identical counts. An uncapped run trims nothing and leaves `truncated` unset. |
| `Ants4737WalkHandsTheCallerCapToTheBuilder` | ANTS-4737 | The walk passes the caller's cap through, or nothing trims. |
| `Ants4926SectionsSourceReasonSeparatesAdoptionFromAbsence` | ANTS-4926 | `sections_source_reason` says why the project's own standard did not answer: `project_standard`, `adoption_marker` (the overrides file `spec-format.md` names is present), `local_standard_no_block`, `no_local_standard`. `sections_source_hint` rides the three non-project arms and names the marker. Resolution is unchanged — the overrides file is reported, never read. An unsupplied reason emits neither key. |
| `Ants5511*` | ANTS-5511 | `header_status_unknown` (both lifecycles, the plan vocabulary and the words the surface checks sort on), `header_kind_unknown` (`RoadmapParse::canonicalKinds`), `header_field_empty` (a value on the next line counts), `header_layman_missing` (any line above the first `## ` naming it), `filename_id_mismatch` (only where the file is named for an id) and `duplicate_invariant`. Fenced lines say nothing. A scoped run reports each when its line was touched, and a missing Layman only on a new or stamped document. |
| `Ants6652KindDropsTrailingPunctuation` | ANTS-6652 | `header_kind_unknown` reads the kind without its trailing punctuation: `feature,` and `review-fix:` are kinds; `process,` is not. |
| `Ants6652CommentedOutTestIsNotWired` | ANTS-6652 | A test source named only in a CMake `#` comment is not wired; a `#` inside a quoted argument starts no comment. |
| `Ants7032BracketCommentsAndMultiLineQuotesAreRead` | ANTS-7032 | The CMake text is read across lines: a `#[[ ]]` bracket comment at any `=` level unwires what it holds, and a quoted argument spanning lines keeps a `#` on a later line as text until its closing quote. |
| `Ants6650ScopedRunIgnoresUserDiffPrefixes` | ANTS-6650 | A scoped run asks git for `a/` and `b/` headers, so a repository with `diff.mnemonicPrefix=true` still matches the edited spec and reports its finding in the diff. |
| `Ants6316*` | ANTS-6316 | `header_layman_absorbed`: a line starting `Layman` straight under a header field or its wrapped value, with no blank line between. It names the line and is reported only where the Layman check is on. A field value that mentions the word is not one. |
| `Ants5017TestBesideTheSpecIsItsSurface` | ANTS-5017 | A spec whose own folder holds a `test_*` source is not reported `invariant_no_test`; `spec_lint` names the file once in `sibling_tests`. A spec with no such file is reported as before. `doc_lint` follows the same rule. |
| `Ants5017OnlyASourceFileIsASiblingTest` | ANTS-5017 | `test_plan.md`, `TEST_STRATEGY.md`, `test_data.json` and `Test_x.cpp` are no such file; `test_x.py` is. |
| `Ants6972WrappedValueReadsAsTheParserReadsIt` | ANTS-6972 | `header_field_empty` reads a wrapped value by `SpecParse::endsFieldValue`, `headerField`'s own stop rule: a next line starting `**bold**` or `#tag` is a value; a `**Field:**` marker or a heading is not. |

The last of those is the only row in either lane that asserts the **project's
own state** rather than a fixture's, and it is there because an empty scan is
not an error to the engine — it is a silent skip. Nothing else would notice
this project's `tests/features/` moving; the check would simply stop finding
things and report a clean corpus.

## Why two halves of INV-4 are a scrape

"The verb runs no subprocess" is a claim about code that **does not exist**, and
a behavioural test cannot hold an absence: a run that spawns nothing and a run
that spawns something the test never triggers are indistinguishable from the
outside. The scrape asserts `speclint.cpp` contains no `QProcess`,
`std::system`, `popen` or `execve`.

The `auto_fixable` half is a scrape of a different kind — of the **wire form**,
not the source. ANTS-3664 INV-1 omits the key when the flag is false, so the
assertion is that the key is *absent*; a test written against
`auto_fixable:false` passes against a non-conforming serialiser and fails
against a conforming one.

## The clause fixture

`Inv4CommandClauseIsACandidate` feeds several clauses and expects the ones marked
`yes` to fire. The ones that do not are the point, and each is excluded by a **different
half** of the heuristic:

| Clause | Fires | Excluded by |
|---|---|---|
| `` `grep -c foo src/` `` | yes | — a bare command states nothing it should return. |
| `` `grep -c foo src/` → 3 `` | no | The trailing-alphanumeric rule. |
| `` `tests/features/spec_lint/` covers it `` | no | The trailing-alphanumeric rule **again** — the trailing prose excludes it whatever the vocabulary says, so this clause does **not** test the vocabulary. |
| ``run `ctest -R spec_lint`.`` | yes | — trailing punctuation is not an expectation. |
| `` `tests/features/spec_lint/` `` | no | The fixed vocabulary, and only that. A bare path span with nothing after it. |
| `` `grep -c foo src/` `` followed by a `*Breaks when:*` line | yes | — that line is not the command's result (ANTS-5758). |

## Verified RED before the implementation landed

| # | Mutation | Result |
|---|---|---|
| M1 | Set `autoFixable = true` on the candidate finding | RED — the `EXPECT_FALSE(f.autoFixable)` row fails. |
| M2 | Widen the command test from the vocabulary to "the span contains `/`" | RED — the bare-path clause fires, giving one candidate too many. **Survived the first run**, when the fixture's only path clause had trailing prose and was therefore excluded by the *expectation* rule rather than by the vocabulary — leaving the vocabulary's tightness untested. The bare-path clause was added for exactly this. |
| M3 | Treat any trailing text as an expectation (drop the alphanumeric rule) | RED — the `ctest` clause stops firing, giving one candidate too few. |
| M4 | Emit `sections_checked` only when true | RED — `Inv7`'s `contains("sections_checked")` row fails, which is the whole reason the field is never omitted. |
