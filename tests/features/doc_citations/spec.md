# doc_citations — engine: resolve a doc's citations and read the cited text (ANTS-3636)

Contract: [`docs/specs/ANTS-3636-doc-citations-resolve-doc-s.md`](../../../docs/specs/ANTS-3636-doc-citations-resolve-doc-s.md). This
file is the test-surface map; the spec owns the ladder, the statuses and the
caps.

`src/doccitations.{h,cpp}` — `DocCitations::check(rootCanonical, docAbsPath,
opts)` takes a document, resolves every citation `DocCitations::scan`
(ANTS-3653) found in it, reads each target, and returns the § 2.1 envelope. It
writes nothing and holds no cross-call state. Qt6::Core-only, in
`ants_core_lib`, so these fixtures need a `QTemporaryDir` and a seeded
`basenameIndex` — never a `CodebaseIndex` on disk.

The verb layer (`docCitationsValidate`, `docCitationsClampOptions`, the six
registration hooks) is `tests/features/doc_citations_verb/`, in the `test_claude`
bundle. Two directories because the two layers live in two bundles.

## Not covered here

**The anchor-symbol check is ANTS-3654.** Until it ships, `anchor_symbol` and
`anchor_found` are never emitted, `counts.anchor_missing` is always 0 and every
`ok` citation is `counts.unchecked`. `only:"stale"` therefore selects exactly the
non-`ok` citations. Three invariants are half-covered as a result and say so at
their test: INV-23 (the `\r` strip is asserted on emitted text, not on the anchor
comparison), INV-26 (the identity holds with the anchored-and-found term at 0),
INV-28 (`anchor_found:false` present-when-checked lands with ANTS-3654).

The citation grammar itself is `tests/features/doc_citations_scan/`; the
`MarkdownScan` primitives are `tests/features/markdownscan/`.

## Contract

- **INV-4** — a bare basename matching exactly one indexed path resolves; ≥2 is
  `ambiguous` with no `text`/`path`, `candidates[]` sorted by UTF-16 code unit
  and capped at `maxCandidates`, `candidates_total` the true count.
  *Test:* `DocCitations.Inv4BasenameIndexUniqueAmbiguousAndCapped`.
- **INV-5** — a bare basename absent from the index but present at the repo root
  resolves (step 3); absent from both → `unparsed[]`/`unresolvable`.
  *Test:* `DocCitations.Inv5RepoRootFallbackAndUnresolvable`.
- **INV-6** — a lexically out-of-root citation is rejected at step 0 with **zero
  filesystem calls**. *Test:* `DocCitations.Inv6OutOfRootRejectedWithoutStat`.
- **INV-7** — a continuation inherits the antecedent's resolved path only, carries
  `inherited_path:true`, and computes its own status.
  *Test:* `DocCitations.Inv7ContinuationInheritsPathOnly`.
- **INV-8** — a fenced block resets the antecedent tracker.
  *Test:* `DocCitations.Inv8FenceResetsAntecedent`.
- **INV-11** — `missing_file` / `out_of_range` / `read_error`, none emitting
  `text`. *Test:* `DocCitations.Inv11StatusesWithoutText`.
- **INV-12** — `max_range_lines` truncates the emitted lines, `end_line` unchanged.
  *Test:* `DocCitations.Inv12RangeTruncated`.
- **INV-15** — a shape-matching token resolving nowhere is `unparsed[]`, `raw` the
  grammar's capture. *Test:* `DocCitations.Inv15UnresolvableRawAndClip`.
- **INV-16** — `check` writes nothing and holds no cross-call state.
  *Test:* `DocCitations.Inv16NoWritesNoState`.
- **INV-20** — the line cache reads each cached target at most once; past the
  bounds a target is re-read per citation **with correct text both times**.
  *Test:* `DocCitations.Inv20LineCacheOpenCounts`.
- **INV-23** — a trailing `\r` is stripped from emitted `text`.
  *Test:* `DocCitations.Inv23CarriageReturnStripped`.
- **INV-25** — gate G: a candidate whose canonical path leaves the root, including
  via a symlinked directory component, is never opened.
  *Test:* `DocCitations.Inv25GateGCanonicalises`.
- **INV-27** — a range past EOF is `ok` + `end_clamped`; `range_truncated` is not
  set by that alone; all three range flags may fire together.
  *Test:* `DocCitations.Inv27EndClampedIndependentOfTruncation`.
- **INV-30** — `doc_lines` is true length, `scanned_lines` the scanned prefix.
  *Test:* `DocCitations.Inv30DocLinesVersusScannedLines`.
- **INV-34** — a directory-bearing citation naming a directory is `missing_file`;
  a bare one is `unresolvable`; step 2's else is `missing_file`.
  *Test:* `DocCitations.Inv34DirectoryAndStaleIndexAsymmetry`.
- **INV-37** — `basename_index_truncated` comes from `Options`, never from the
  index's size. *Test:* `DocCitations.Inv37IndexTruncatedFlagIsPassedIn`.
- **INV-41** — `file_lines` is emitted for exactly `ok` and `out_of_range`.
  *Test:* `DocCitations.Inv41FileLinesOnlyForOkAndOutOfRange`.
- **INV-43** — each emitted line is capped at `maxTextBytes` UTF-8 bytes, cut on a
  character boundary. *Test:* `DocCitations.Inv43TextClippedAtUtf8Boundary`.
- **INV-45** — a citation whose text contains a token `wrapMcpData` rewrites
  carries `text_escaped:true`. *Test:* `DocCitations.Inv45TextEscapedDisclosed`.
- **INV-46** — past `maxTargetReads` a citation needing a fresh read is
  `read_error` and `read_budget_exhausted` is set.
  *Test:* `DocCitations.Inv46ReadBudgetExhausted`.
- **INV-47** — the field set for an existing doc; plus the two refusals
  `check` itself raises, `read_failed` for a doc that no longer exists
  (ANTS-6634) and for one that is not valid UTF-8.
  *Test:* `DocCitations.Inv47FieldSetAndEngineRefusal`.
- **INV-17** — the two resumable caps drop whole trailing entries and emit
  `next_offset`; `maxUnparsed` does not.
  *Test:* `DocCitations.Inv17ResumableAndNonResumableCaps`.
- **INV-26** — the three tally identities hold with every bucket non-zero.
  *Test:* `DocCitations.Inv26TallyIdentities`.
- **INV-28** — every omit-when-false flag is omitted; `ok`/`truncated` always
  emitted; `unterminated_fence` absent rather than 0.
  *Test:* `DocCitations.Inv28FlagsOmittedWhenFalse`.
- **INV-31** — `max_doc_lines` is not resumable by paging, but a resumable cap
  binding inside the scanned prefix still emits `next_offset`.
  *Test:* `DocCitations.Inv31DocLineCapNotResumable`.
- **INV-35** — at the `max_bytes` floor at least one entry is emitted and
  `next_offset` strictly advances.
  *Test:* `DocCitations.Inv35AtLeastOneEntryAtTheFloor`.
- **INV-38** — `offset` at or past the post-filter length returns empty with no
  `next_offset`. *Test:* `DocCitations.Inv38OffsetPastTheEnd`.
- **INV-42** — `count` and `counts` are whole-doc even when an emission cap binds.
  *Test:* `DocCitations.Inv42CountsAreWholeDoc`.
- **INV-49** — a citation on a loop-log table row carries `loop_log_row:true`,
  is counted in `counts.loop_log_row` (an overlay key), and is dropped by
  `only:"stale"` whatever its status.
  *Test:* `DocCitations.Ants4918LoopLogRowCitationIsNotStale`.
- **INV-50** — a continuation after a `foreign_path` antecedent is itself
  `foreign_path` and reads nothing.
  *Test:* `DocCitations.Ants4918ForeignPathContinuationIsForeign`.
- **INV-51** — a continuation's antecedent is scoped to its paragraph: a blank
  line or an ATX heading resets the tracker.
  *Test:* `DocCitations.Ants4923ContinuationScopedToParagraph`.

## Quotation pass (ANTS-4386)

`Options::quotes` opt-in. Nothing here has ever carried an `INV-N` id: the
pass has no spec of its own, and `docs/specs/ANTS-3636-doc-citations-resolve-doc-s.md`'s ladder does not
cover it (its numbering already runs to `INV-48`, spent on a verb-layer
refusal, so the tests below are named by ticket rather than risking an id
collision). Read the top-of-test comment on each for the defect it locks.

**Statuses.** Each checked quotation is exactly one of `ok`, `not_found`,
`ambiguous`, `no_target` or `target_unresolved`. `quote_counts.skipped` is an
overlay, outside that partition and outside `quotes_checked`;
`quote_counts_overlay_keys` names it.

- Matching folds runs of whitespace, newlines included, on both sides.
  *Test:* `DocCitations.Ants4386QuotationsAreCheckedAcrossLineWraps`.
- A quoted span is detected across a hard wrap, and one quotation's closing
  mark never pairs with the next one's opening mark.
  *Test:* `DocCitations.Ants4664WrappedQuotationSpansAreDetected`.
- A quotation of one character pairs its own marks, so it hides no quotation
  after it. Marks pair by `MarkdownScan::quoteSpans`, as in `doc_integrity`.
  *Test:* `DocCitations.Ants6276ShortQuotationDoesNotHideTheNextOne`.
- A blank line after a closing fence opens no detection window, so a quotation
  below a fence is reported once.
  *Test:* `DocCitations.Ants4697BlankLineAfterAFenceOpensNoWindow`.
- A quotation in a loop-log row is not judged. It is counted in
  `quote_counts.skipped`.
  *Test:* `DocCitations.Ants4637LoopLogRowsAreSkippedAndCounted`.
- Attribution is the same line first, then the nearest earlier line of the
  same paragraph.
  *Test:* `DocCitations.Ants4638AttributionWidensToTheParagraph`.
- Only a token naming a document (`.md`, `.markdown`, `.txt`, `.rst`, `.adoc`,
  `.org`) becomes a target. A bare basename resolves against the scanned
  document's own directory first. A target that parsed but did not resolve is
  `target_unresolved`, never `no_target`.
  *Test:* `DocCitations.Ants4639SiblingResolutionAndHonestTargetStatuses`.
- In a table row, attribution is the quotation's own cell, else the row's
  first cell.
  *Test:* `DocCitations.Ants4640TableRowAttributionIsCellScoped`.
- A path-shaped token with no document extension stops attribution: the
  quotation is `no_target` and names the token in `rejected_target`. It never
  falls through to an older document in the paragraph.
  *Test:* `DocCitations.Ants4696RejectedTargetDoesNotFallThrough`.
- A quotation inside a `> ` blockquote resolves, and the leading markers are
  stripped from its reported text. A `>` inside the quoted prose is content
  and stays.
  *Tests:* `DocCitations.Ants4706BlockquotedQuotationResolves`,
  `DocCitations.Ants4706InlineAngleBracketIsContent`.
- An `ambiguous` quotation's candidate list is capped. `candidates_total`
  counts them all, and `truncated_candidates` says the cap cut it.
  *Test:* `DocCitations.Ants4939QuoteAmbiguousCandidatesAreCapped`.
- A target attributed by several quotations is read at most once per call —
  the same target-size cap and read budget the citation path already
  enforces apply here too, and a refused read never opens the file.
  *Tests:* `DocCitations.Ants5054QuotationSharesOneReadPerTarget`,
  `DocCitations.Ants5054QuotationTargetOverSizeCapIsUnresolved`,
  `DocCitations.Ants5054QuotationReadsCountAgainstTheBudget`.
- A target's folded text is kept only inside `maxCacheBytes`; past it, each
  quotation reads the target again.
  *Test:* `DocCitations.Ants6634FoldedTargetIsChargedToTheCacheCap`.
- A quotation present in its target is `ok`, one genuinely absent is
  `not_found`, including across a hard wrap in the target — before and after
  the read path above changes.
  *Test:* `DocCitations.Ants5054QuotationOkAndNotFoundAcrossHardWrap`.

## Path-token pass (ANTS-5296)

`Options::paths` opt-in. No spec and no `INV-N` ids, for the reason the
quotation pass gives above.

- A backticked path whose first segment is a real directory here is `ok` or
  `missing`. One whose first segment is not is counted as `foreign` and never
  reported. A trailing `/` names a directory, and a leading `./` is stripped.
  *Test:* `DocCitations.Ants5296PathTokenOkMissingAndForeign`.
- Flags, URLs, home and absolute paths, bare extensions, placeholders, globs,
  braces, variables, `..` segments, citations, a leaf with no dot (the MCP
  method `tools/list`), and unbackticked prose are never judged.
  *Test:* `DocCitations.Ants5296NonPathsAreNotJudged`.
- With the option off, none of the pass's keys appear.
  *Test:* `DocCitations.Ants5296OffByDefault`.
- A fenced or doc-examples line is not scanned. A loop-log row's token is
  counted as `skipped`, not judged.
  *Test:* `DocCitations.Ants5296SpecimensAndLoopLogRowsAreNotJudged`.
- The document's own directory is a second base, after the root.
  *Test:* `DocCitations.Ants5296DocDirectoryIsASecondBase`.
- `only:"stale"` keeps the `missing` rows; the counts stay whole-document.
  One token named twice on a line is one check.
  *Test:* `DocCitations.Ants5296StaleKeepsOnlyMissingButCountsStayWhole`.

## Trap cases

| INV | What passes without the fixture |
|---|---|
| 6 | the grammar needs a dot in the final segment, so a dotless out-of-root path never matches and step 0's leading-`/` branch goes unexercised while the test passes |
| 11 | under a root CI container the permission bits are ignored, so the mode-000 row cannot fail — hence the `geteuid() == 0` skip guard |
| 26 | a partition tested with empty buckets, which cannot catch a miscount into `ok` |
| 27 | an implementation treating `end_clamped` and `range_truncated` as mutually exclusive |
| 28 | an implementation applying omit-when-false uniformly, deleting the verb's primary signal |
| 34 | an implementation that gave ladder step 3 no else — unreachable, so never caught |
| 35 | an implementation treating `max_bytes` as a hard cap |

## Test

`tests/features/doc_citations/test_doc_citations.cpp`, compiled into the
`test_core` bundle (Core-only) per `tests/features/README.md` — not a standalone
`add_executable`. Verified RED against feature-absent code before the
implementation landed.
