// ANTS-3662 — spec_lint: the greppable half of the spec-format contract.
// Qt6::Core only, in ants_core_lib beside markdownscan.h / docfinding.h /
// specparse.h, so it is unit-testable without RemoteControl / MainWindow.
//
// /cold-eyes § 1e runs these checks by hand on every single review pass:
// required sections present, every INV-N carrying a test surface, gaps in the
// doc's own id sequence, a loop-log row with no outcome, and a test clause that
// is a command stating nothing it should return. All are deterministic,
// and § 1e's own notes record what hand-rolling costs — the "what-checks-this
// table integrity" class was caught in three consecutive loops before it became
// a check, and a stated count of un-caught rules "has been wrong every time a
// human wrote it".
//
// THESE § 1e CHECKS SHIP GATED OR NOT AT ALL, and that is deliberate rather
// than unfinished:
//
//   * `missing_section` runs only when the project's format standard carries a
//     machine-readable `<!-- required-sections -->` block; without one it is
//     skipped (`sectionsChecked == false`). A check against a guessed list manufactures
//     findings against every conforming spec in the corpus, which is worse than
//     not running — spec § 2.1.
//   * § 1e's loop-log BALANCE check (enumerated findings vs the row's severity
//     counts) is not implemented at all. It needs a document carrying both a
//     counts row and a per-loop enumeration; measured over `docs/` on
//     2026-07-28, 10 documents have the counts table and 22 have the
//     enumerating headings, and the two sets are DISJOINT. ANTS-3682 carries
//     the prerequisite — spec § 5.
//
// ANTS-4127 adds a check to the same walk: a `*Test:*` clause naming a
// `tests/features/<name>` directory is RESOLVED against disk instead of read,
// yielding `test_surface_absent` / `test_surface_unresolved` / `_unwired`. It
// executes nothing — resolving a citation runs nothing — and it opens nothing
// either: both filesystem facts are injected (see Options below).
//
// ANTS-4623 adds § Invariants <-> § Tests parity: test_coverage_gap and
// test_coverage_unverifiable.
//
// See docs/specs/ANTS-3662-spec-lint-greppable-half-spec.md and docs/specs/ANTS-4127-test-surface-resolution.md.

#pragma once

#include <QList>
#include <QSet>
#include <QString>
#include <QStringList>

#include "docfinding.h"

namespace SpecLint {

// ANTS-5537 — the diff a scoped run read, handed in by the verb: this engine
// runs no git and opens nothing (spec § 2.4). `active` false is the unscoped
// run, which emits no `in_diff` and no key § 2.4 adds.
struct DiffScope {
    bool        active = false;  // since or staged was passed
    bool        fileNew = false; // absent at the base, untracked, or index-added
    QSet<int>   added;           // 1-based lines the diff added
    QSet<int>   touched;         // added, plus the neighbours of a deletion
    QStringList removed;         // text of every line the diff deleted
};

struct Options {
    // The required-section list, read once per run from the format standard's
    // `<!-- required-sections -->` block. This engine is Qt6::Core-only and
    // never opens the document under review (its text is handed in, per the
    // family convention in ANTS-3664 § 2.3), so it cannot find or read that
    // file either: the verb layer supplies the list, the same injection shape
    // as `doc_symbols`' `excludedNames`. Empty means the block was absent and
    // the check is SKIPPED — not that nothing is required.
    QStringList requiredSections;

    // ANTS-4738 — match a NUMBERED required entry on its `## N. Name` prefix
    // and let a trailing qualifier pass, so `## 6. Tests (unit only)` satisfies
    // `## 6. Tests`. Off by default: loosening the default silently would
    // weaken every corpus already relying on the exact match. Set from the
    // format standard's own block, so the standard decides its house style
    // rather than the matcher dictating it — one reporting corpus had to add a
    // rule forbidding qualifiers purely to satisfy this check, and a check that
    // changes the prose it checks has stopped being a check.
    bool sectionsPrefixMatch = false;

    // ANTS-4110 — the INV numbers OTHER specs in the same corpus own. A project
    // may number invariants once across the corpus rather than restarting per
    // document, and the shared spec-format standard permits it: ids are stable
    // handles cited from CHANGELOG and sibling specs, and nothing says they
    // restart. Without this set every id living in a neighbouring spec reads as
    // a gap — 26 findings on one three-spec corpus, all false, in a bucket
    // /cold-eyes records as pre-verified. Injected the same way
    // `requiredSections` is, and for the same reason: this engine never opens a
    // second file. Empty means per-document numbering is assumed, which is the
    // pre-ANTS-4110 behaviour exactly.
    QSet<int> siblingInvNumbers;

    // ANTS-5017 — the document's own folder holds a test_* source, so the
    // document is that test's contract and its invariants need no *Test:*
    // clause. Per document; injected because this engine reads no folder.
    bool siblingTest = false;

    // ANTS-4127 — the two filesystem facts behind test-surface resolution: the
    // `tests/features/<name>` directories that EXIST, and the subset of those
    // holding a `test_*.cpp` named in `CMakeLists.txt` (so it compiles into a
    // bundle and actually runs). Both hold the BARE `<name>`, never the
    // `tests/features/` prefix; the prefix is re-attached onto the finding's
    // `surface` field, which is the only place the full path means anything.
    //
    // Injected for the reason stated twice above: this engine is Qt6::Core-only
    // and opens nothing, so it can neither stat a directory nor read
    // `CMakeLists.txt`. The verb layer gathers both ONCE per run and shares them
    // across every document in the walk (spec § 2.8).
    //
    // EACH SET GATES ITS OWN CHECK, AND EMPTY MEANS SKIP — the contract
    // `requiredSections` already uses, for the same reason: a check against an
    // empty set condemns everything it reads. An empty `existingTestDirs` skips
    // both checks; a non-empty `existingTestDirs` with an empty `wiredTestDirs`
    // runs the existence check and skips the wiring one, so one failed read of
    // `CMakeLists.txt` cannot present as a corpus-wide defect (spec § 2.6).
    //
    // `wiredTestDirs` is a SUBSET of `existingTestDirs` by construction — the
    // gatherer filters the directories it just scanned — so a name in the second
    // and not the first is not a state it can produce. This engine does not
    // validate that and defines no behaviour for its breach.
    QSet<QString> existingTestDirs;
    QSet<QString> wiredTestDirs;

    // A directory-scoped checker with no cap is one bad corpus away from an
    // unbounded response. Per call; the verb decrements a run-wide budget.
    int maxFindings = 500;

    // ANTS-4890 — the project's `spec_test_clause_coverage` in
    // .ants/project.json. When set, an invariant whose own *Test:* clause names
    // a test is covered, so test_coverage_gap does not report it for missing
    // from the Tests section's id list. Off by default: the ANTS-4623 comparison
    // is unchanged for every project that has not opted in.
    bool testClauseCoverage = false;

    // ANTS-5511 — report a header block with no Layman line. Set by both verbs.
    // Off in the engine because it is the one header check an otherwise
    // conforming document can fail by omission, so a caller asking about another
    // check does not have to carry the line.
    bool laymanRequired = false;

    // ANTS-5537 — the scope of a `since` / `staged` run (spec § 2.4).
    DiffScope diff;
};

struct Result {
    QList<DocFinding::Finding> findings;

    // Distinguishes "every required section is there" from "nobody checked".
    // Those are the two states this verb ships between, so the flag is always
    // reported and never inferred from an empty findings list.
    bool sectionsChecked = false;

    // ANTS-4110 — id gaps NOT reported because a sibling spec owns the number.
    // Reported rather than left to be inferred, for the same reason
    // `sectionsChecked` is: a check that quietly declines to fire is what the
    // defect this field exists for was made of.
    //
    // ANTS-3784 — it also counts gaps below a floor the document declares with
    // an `<!-- invariant-id-base: N -->` line outside fenced code. One counter
    // for both, because both answer "this number is not mine" and a caller
    // auditing the suppression wants the total.
    int idGapsSuppressed = 0;

    // ANTS-5017 — Options::siblingTest stood in for a missing clause here, so
    // the caller names the file.
    bool siblingTestUsed = false;

    // ANTS-4127 — DISTINCT test surfaces this document cited that were found on
    // disk. Distinct is scoped PER DOCUMENT: a directory two invariants of one
    // spec both name counts once, and a walk's total is the sum over documents,
    // so the same directory cited by three specs contributes three. Without that
    // scope two conforming engines report different totals for one corpus.
    //
    // It is the denominator without which two zero-finding runs cannot be told
    // apart — but zero is also what a skipped run reports, which is why the flag
    // below exists and is not inferred from this.
    int  surfacesResolved = 0;

    // ANTS-4127 — false EXACTLY when `existingTestDirs` was empty, the one state
    // in which neither check ran. True once the existence check ran, INCLUDING
    // the case where the wiring check skipped for an empty `wiredTestDirs`: it
    // reports whether resolution happened at all, not whether every check fired.
    // Always reported and never inferred from a zero count, for the same reason
    // `sectionsChecked` is never inferred from an empty findings list.
    bool surfacesChecked = false;

    // ANTS-4738/4739 — this document carried the required-sections exemption
    // marker, so the section comparison was deliberately not made for it. The
    // verb layer counts these and echoes the total, because an exemption that
    // is invisible is indistinguishable from a clean pass.
    bool sectionsExempt = false;

    // ANTS-4623 — false when the document has no Tests section to compare
    // § Invariants against, the one state in which the parity check cannot
    // run. Reported rather than inferred from an empty findings list, for the
    // reason `sectionsChecked` above is: a check that quietly declines to fire
    // is indistinguishable from one that fired and found nothing.
    bool testCoverageChecked = false;

    // ANTS-4894 — how many invariants this check RECOGNISED, the union of the
    // anchor scan and the parser. A spec whose invariants are written in a form
    // § 3.7 does not define (`**INV-1.** <claim>` paragraphs, say) parses to
    // ZERO, and every per-invariant check then runs over an empty set: the
    // envelope is byte-comparable with one that checked thirteen. Reported for
    // the reason `sectionsChecked` is — a check that walks nothing is
    // indistinguishable from one that walked everything cleanly.
    //
    // A COUNT rather than a flag: zero is the alarm, and a wrong non-zero
    // number is visible where a `true` is not.
    int  invariantsFound = 0;

    // ANTS-4413 — does this document carry a `**Status:**` line at all.
    // Reported because every status-gated check reads an ABSENT status as
    // "unknown" rather than as "shipped", which silently downgrades this
    // engine's own findings: a shipped spec with no status gets
    // `test_surface_unresolved` (a CANDIDATE) where it has earned
    // `test_surface_absent` (a FINDING), and review-contract routes those two
    // to different places. So the gap is not cosmetic — it changes what this
    // verb reports about documents it DID check.
    bool statusPresent = false;

    int  lineCount = 0;   // reported, NEVER emitted as a finding (INV-6)
    bool truncated = false;

    // ANTS-5537 — the document carries an `ants-spec-format: N` stamp outside
    // fenced code, so a scoped run checks it in full. Set on every run; only a
    // scoped run emits it.
    bool stamped = false;
};

// ANTS-5537 — is this finding caused by the diff in `opts.diff` (spec § 2.4's
// per-kind table)? Public so a test can reach the rule for a kind no check
// emits yet. Reads `extra.invariant` for a gap and `extra.section` for a
// missing section.
bool findingInDiff(const DocFinding::Finding &f, const QString &text,
                   const Options &opts);

// `text` is the document's content; `relPath` is only carried onto findings.
Result check(const QString &text, const QString &relPath,
             const Options &opts = {});

// Extract a format standard's `<!-- required-sections -->` block into the
// heading list Options::requiredSections wants — the fenced block immediately
// following the marker, one literal `## N. Name` heading per line. Empty when
// the marker or its fence is absent, which is the skip signal.
//
// Here rather than in the verb layer because it is the other half of this
// engine's contract: the block's format and the list's meaning are one thing,
// and splitting them across a library boundary is how the two drift.
// ANTS-4738 — `prefixMatch`, when given, reports whether the marker asked for
// prefix matching (`required-sections: prefix`). Absent ⇒ verbatim, which is
// the pre-4738 behaviour exactly.
QStringList parseRequiredSections(const QString &standardText,
                                  bool *prefixMatch = nullptr);

// ANTS-4110 — the INV numbers a document ANCHORS (bullet or table form), for the
// verb layer's corpus scan. Deliberately cheaper and looser than `check`'s own
// scan: it does not locate the Invariants section, because its only consumer is
// an ownership question ("does any other spec declare this number?") and an
// example id quoted in prose can only make two documents look like they share a
// number — which turns the sibling suppression OFF. Failing toward the old
// behaviour is the right direction for a check that suppresses findings.
QSet<int> invariantNumbers(const QString &text);

// The members of `existing` whose feature test `cmakeText` names outside a `#`
// comment: the gatherer's half of `Options::wiredTestDirs`, taking the text so
// it opens nothing.
QSet<QString> wiredTestDirs(const QString &cmakeText, const QSet<QString> &existing);

}  // namespace SpecLint
