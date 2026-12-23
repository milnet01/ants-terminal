# DebtSweepEngine — Pure-Helper Conformance

Locks the public API of `src/debtsweepengine.{h,cpp}` introduced in
ANTS-1113 v1 and expanded in ANTS-1358. See `docs/specs/ANTS-1113-fold-debt-sweep-into-project.md`
for the v1 design and `docs/specs/ANTS-1358-debt-sweep-detector-expansion.md` for the
detector-expansion addendum.

## Invariants under test

- **INV-3.** `detectOrphanQUnused` returns a Finding for
  `Q_UNUSED(stale)` in a file that does not declare `stale`.
  Returns empty when the same file declares `int stale = 0;`.
- **INV-4.** `detectMissingInvariantTests` returns a Finding for
  a feature dir whose `spec.md` declares `INV-7` and whose
  `test_*.cpp` does not mention `INV-7`. Returns empty when the
  test file mentions it. Alphanumeric IDs work too: `INV-8b`
  produces a Finding when the test file omits it.
- **INV-9.** `applyMechanicalFix` deletes the marker line for an
  `orphan_q_unused` Finding; the post-fix file has one fewer
  line and no longer contains the marker on the original line
  number; the verdict is `{applied:true, errorCode:"",
  errorMessage:""}`. Non-fixable Finding → `{applied:false,
  errorCode:"not_fixable", …}` and file unchanged.
- **INV-10.** `templateDebtSweepFoldInBlock` first line is
  `### 🧹 Debt-sweep fold-in (<dateIso>)`; first bullet starts
  with `- 📋 [<prefix>-<id>]`; bullet contains `Kind: chore.` and
  `Source: debt-sweep-<dateIso>.`; the `<dateIso>` token is
  byte-identical between heading and Source. (ANTS-3497) The
  `<prefix>` is the caller-supplied `idPrefix` arg (the project's
  sniffed scheme), and `<id>` is zero-padded to the op:append min-4
  width via `RoadmapFoldIn::renderId` — NOT a hardcoded, un-padded
  `ANTS-<n>`. Verified by `Inv10ProjectPrefixAndPadding`
  (`[DOOM-0007]` from prefix `DOOM` + id `7`). The message and file
  are markdown-escaped (`\`, backtick, `*`, `_`, `[`, `]`), as the
  audit fold-in's are (ANTS-6622; `Inv10TemplateEscapesMarkdown`).
  A line break in them becomes a space, so the bullet stays one line
  (ANTS-6982; `Inv10TemplateKeepsMessageOnOneLine`).
- **INV-11.** `triagePrompt` emits a prompt containing one
  `[<category> / <detector_id>] <file>:<line>` block per input
  Finding. Its guidance has a line for every detector `scanAll` runs
  whose findings are not auto-fixable (ANTS-6961;
  `Ants6961TriagePromptGuidesEveryNonFixableDetector`).
- **INV-13a.** `applyMechanicalFix` returns
  `{applied:false, errorCode:"file_changed", …}` when the marker
  is no longer on the cited line (idempotent re-apply guard). For
  `orphan_q_unused`, a marker on that line for a different variable
  than the finding's message names also counts as moved (ANTS-6646;
  `Ants6646ApplyRefusesMarkerForOtherVariable`).
- **INV-13b.** `templateDebtSweepFoldInBlock` returns empty when
  inputs are mismatched-length or `deferred` is empty.

## ANTS-1358 detector expansion

- **INV-14.** `detail::scanDuplicateIncludes` returns one
  auto-fixable Finding (line = second occurrence) for a file that
  `#include`s the same header twice; empty when each header appears
  once; an include duplicated across `#if`/`#endif` branches is not
  flagged, however the directives are spaced after the `#`.
- **INV-15.** `applyMechanicalFix` deletes the redundant line for a
  `duplicate_include` Finding (`applied:true`); returns `file_changed`
  when the cited line is not a still-duplicated include.
- **INV-16.** `detail::scanObsoleteQStringIdioms` returns
  auto-fixable Findings for `QString::null`, `toAscii`, `fromAscii`;
  empty for `QString()` / `toLatin1` / `fromLatin1`.
- **INV-17.** `applyMechanicalFix` rewrites the obsolete idiom in
  place (`QString::null` → `QString()`) for an `obsolete_qstring_idiom`
  Finding (`applied:true`); a second apply returns `file_changed`. It
  rewrites only the code before a `//` comment, as the scan reads the
  line: the comment keeps its text, and a line whose only idiom is in its
  comment returns `file_changed` (ANTS-7283).
- **INV-18.** `detail::scanDeadBranchAfterReturn` flags a
  non-auto-fixable Finding for a statement after a bare `return …;`;
  empty when the following line is `}` / `case` / a label / `#…`, and
  when the `return` is conditional (`if (x) return;`).
- **INV-19.** `detectStaleTodos` (git-backed) flags a TODO whose blame
  committer-time predates the threshold, not auto-fixable; returns
  empty when `staleTodoMaxAgeDays <= 0`.

- **INV-21.** An `orphan_q_unused` message names the marker on the line,
  `Q_UNUSED(x)` or `(void)x;`.

## ANTS-3346 bulk-defer triage gate

- **INV-20.** `evaluateTriageGate(deferred, triaged)` is a pure
  predicate over the deferred set:
  - Gates on TOTAL deferred count, not composition — auto-fixability is
    not a safety signal, so a large all-auto-fixable batch is gated too
    (the mostly-`[fix]` 708-finding "Defer all" case).
  - Exactly `kBulkDeferTriageThreshold` findings is allowed (refusal is
    strictly greater-than); one more is refused (`allowed:false`,
    non-empty `reason`).
  - `triaged:true` always allows, regardless of size.
  - Echoes `total`, `nonAutoFixable` (message only), `threshold` for the
    caller's refusal envelope.

## ANTS-6646 doc-drift regressions

- `detectRoadmapShippedWithoutCommit` matches a commit subject on the
  whole id, so `ANTS-1250` does not cover `ANTS-125`
  (`Ants6646ShippedWithoutCommitMatchesWholeId`).
- `detectChangelogStaleBullets` returns empty when git cannot resolve the
  diff base (a repo with no tags and fewer than eleven commits gets
  `HEAD~10`) or the diff list hits its cap
  (`Ants6646ChangelogStaleBulletsSkipsUnresolvableBase`).

## ANTS-7231 stale type-comment detector removed

- `scanAll` runs no `stale_type_comment` detector, and the triage prompt
  carries no guidance for it (`Ants7231StaleTypeCommentDetectorIsGone`).
