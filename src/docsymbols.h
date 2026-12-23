// ANTS-3661 — doc_symbols: resolve the identifiers a document asserts
// something about. Qt6::Core only, in ants_core_lib beside markdownscan.h /
// docfinding.h, so it is unit-testable without RemoteControl / MainWindow.
//
// /cold-eyes § 1e calls this "the highest-yield check in the pre-pass": the
// corpus's two worst review findings were a function documented as returning
// something it did not, and a test seam a later reviewer's notes call
// "fictional". Both were written from recall; both die at a symbol lookup.
// Harvesting the question from prose is the new part — answering it is a call
// to SymbolQuery::findDefinition, the same ladder find_definition uses.
//
// REPORT-ONLY, and that is the whole design constraint (spec § 2.3). This
// engine never decides that an unresolved name is a defect: rot and a
// legitimate forward reference (a doc naming a thing it is about to create)
// look identical from here, and the judgement stays with the reader. What the
// lookup buys is the short list — the expensive half a reviewer cannot do
// cheaply. Hence no severity, no defect vocabulary, and never autoFixable.
//
// See docs/specs/ANTS-3661-doc-symbols-resolve-identifiers-doc.md.

#pragma once

#include <QHash>
#include <QList>
#include <QMap>
#include <QSet>
#include <QString>
#include <QVector>

#include <functional>

#include "docfinding.h"
#include "symbolquery.h"

namespace DocSymbols {

// Four states. `NotChecked` is a needle the run never looked up —
// elided by Options::maxSymbolsPerRun or by the resolve deadline. Reporting one
// as `Unresolved` would assert that a symbol does not exist on the strength of
// never having asked, which is the exact false claim this engine exists to
// avoid and is worse than a missing row because it is indistinguishable from a
// real one. One enum rather than a bool plus a flag: a two-boolean encoding
// admits a meaningless fourth combination, and the first consumer to read only
// the bool would silently reintroduce the defect (spec INV-7).
//
// ANTS-5357 — `Referenced`: no definition was found, but the
// project's code uses the name (SymbolQuery::DefResult::firstUse). A library's
// name, a standard flag, a build-file option or a parameter lands here. It is
// what the walk saw, not a guess at where the name lives, and it is no finding:
// a name the code uses is not rot. ANTS-6834 — nor is a name written in a
// tracked file the walks skip (Options::literalUses).
enum class Resolution { Resolved, Unresolved, NotChecked, Referenced };

// Wire strings (snake_case) — the CamelCase enum never reaches the wire.
QString resolutionStr(Resolution r);

// One candidate OCCURRENCE. A document naming `parse` forty times yields forty
// of these and one tree walk; de-duplication is a resolution cache, never a
// filter on the output.
struct Symbol {
    QString    symbol;       // the code span VERBATIM, e.g. "Foo::bar()"
    int        docLine = 0;  // 1-based
    int        docCol  = 0;  // 0-based, first content column of the span
    Resolution resolution = Resolution::NotChecked;
    QVector<SymbolQuery::DefMatch> definitions;  // only when Resolved
    std::optional<SymbolQuery::CallMatch> usedAt; // only when Referenced
    QString    docFile;      // ANTS-7833 — the document, as scan() was given it
    bool       definitionsCut = false;  // the resolver's cap dropped some
};

// ANTS-4359 — the shape a span was written in: `()` is "call", `::` is
// "qualified", anything else "bare".
QString spanShape(const QString &span);

struct Resolutions;

// What Options::literalUses found. `complete` is false when the search was
// stopped or cut, so a name it does not hold was not ruled out.
struct LiteralUses {
    QHash<QString, SymbolQuery::CallMatch> found;
    bool complete = true;
};

struct Options {
    // Verb names, schema argument names and refusal codes — the corpus's
    // largest backtick population. They are registered by STRING and declared
    // nowhere, so every one resolves nowhere and would be reported forever.
    // Injected rather than looked up: ants_core_lib is Qt6::Core-only and the
    // library dependency runs core → claude, so this engine cannot link
    // ClaudeIntegration to read the registry itself. The verb layer fills it
    // (spec § 2.4); a test supplies its own.
    QSet<QString> excludedNames;

    // Distinct needles this call may resolve. resolveRun() spends it once for
    // a whole run; a caller scanning documents one by one decrements it by
    // ScanResult::needlesLookedUp between them, which keeps the bound run-wide.
    int maxSymbolsPerRun = 500;

    // A single lowercase word shorter than this is emphasis far more often
    // than an identifier. A `::`-bearing or `()`-bearing span, or one holding
    // a capital, is exempt.
    int minIdentChars = 5;

    // Wall-clock ceiling on the resolution phase: a cap on needles alone does
    // not bound wall-clock, since each needle's cost is the tree's size. 0
    // disables. Remaining needles become NotChecked. ANTS-3680 — checked
    // between resolve chunks rather than between needles, so the granularity
    // is a chunk; what it still guarantees is that the run stops and says so.
    int resolveDeadlineMs = 10000;

    // Resolution needs the project root: this engine never opens the DOCUMENT
    // under review (its text is handed in, per the family convention in
    // ANTS-3664 § 2.3), but it does walk the SOURCE TREE. That is this
    // engine's stated exception rather than a contradiction of the rule.
    // Empty root → nothing is looked up and every needle is NotChecked.
    QString rootCanonical;

    // ANTS-6834 — a name both walks left unresolved may be written in a file
    // they skip: an installer's attribute, a workflow's environment variable.
    // Given those names, returns where each is first written in such a file;
    // the name is then Referenced. This engine opens no file itself (ANTS-3664
    // INV-5), so the caller fills it. Unset → no such lookup. Asked about each
    // unambiguous name once per run, in batches; the deadline does not cover it.
    std::function<LiteralUses(const QStringList &)> literalUses;

    // ANTS-7362 — set by a caller scanning many documents: scan() walks
    // nothing and takes each needle's state from here, where a needle it
    // lacks is NotChecked. resolveRun() fills it.
    const Resolutions *resolved = nullptr;
};

// What one set of walks found for each needle.
struct Resolutions {
    QHash<QString, Resolution>                      state;
    QHash<QString, QVector<SymbolQuery::DefMatch>>  defs;
    QHash<QString, SymbolQuery::CallMatch>          uses;
    QSet<QString>                                   cut;  // `defs` is not all
    int needlesLookedUp = 0;
};

// ANTS-7362 — the distinct needles of every text, unambiguous ones first
// across the run, resolved in shared walks within opts' needle budget and
// deadline. A needle several documents name is walked once, and a run walks
// once per chunk of needles rather than once per document.
Resolutions resolveRun(const QStringList &texts, const Options &opts);

struct ScanResult {
    QVector<Symbol>            symbols;   // ascending by docLine, then docCol
    QList<DocFinding::Finding> findings;  // one per UNRESOLVED call or qualified occurrence

    // Occurrence counts, not distinct needles — the two are not comparable,
    // which is why they are named differently.
    int total      = 0;
    int resolved   = 0;
    int unresolved = 0;
    // ANTS-4359 — the unresolved bucket split by the SHAPE the document wrote,
    // so a reader can start with the class where "no such symbol" is a real
    // defect. A span with `()` is a claim about a FUNCTION; a bare identifier
    // is as likely to be an enum value, a macro, a CMake variable or a JSON
    // key. A count, not a filter: nothing is dropped and nothing is judged.
    int unresolvedCall      = 0;
    int unresolvedQualified = 0;
    int unresolvedBare      = 0;
    int notChecked = 0;
    int referenced = 0;   // ANTS-5357

    // ANTS-3692 — NEEDLE-scoped, not occurrence-scoped: true iff some needle
    // went unwalked (budget or deadline). An ambiguous needle that resolves
    // nowhere is dropped from `symbols` rather than reported, so deriving this
    // from the emitted occurrences would call an incomplete run complete.
    bool truncated = false;
    int  needlesLookedUp = 0;  // needles attempted; the caller's budget debit (0 with Options::resolved)
};

// `text` is the document's content; `relPath` is only carried onto findings.
[[nodiscard]] ScanResult scan(const QString &text, const QString &relPath,
                const Options &opts = {});

// ANTS-5313 — the locator reduction: one answer per DISTINCT symbol, for a
// reader who wants to open the code rather than audit the document. Every
// symbol lands in exactly one bucket. Where more than one place could be
// meant, the answer is a count in `ambiguous` — never a pick, because a
// confident wrong line costs a reader more than an honest "two candidates".
// See tests/features/doc_symbols_locator/spec.md.
struct Locators {
    QMap<QString, QString> located;    // symbol → "file:line"
    QMap<QString, int>     ambiguous;  // symbol → candidate count (≥ 2)
    QStringList            ambiguousAtLeast;  // of those, counts that are a floor
    QStringList            unresolved;
    QStringList            notChecked; // never looked up — not "absent"
    // Declared, but only as a function-local name or a forward declaration:
    // real, so not `unresolved`, and still no place to point a reader.
    QStringList            declaredOnly;
    // ANTS-5357 — defined nowhere in the project, used by its code: symbol →
    // "file:line" of the first use.
    QMap<QString, QString> referenced;
};

// `sourceLines` lets a qualified symbol (`A::b`) be checked against the scope
// that encloses each candidate's line; without it only the candidate's own
// signature can confirm the qualifier (spec INV-9). It is a function, not a
// root, because a checker engine takes text and never opens a file itself
// (ANTS-3664 INV-5): the caller reads a project-relative path's lines.
using SourceLines = std::function<QStringList(const QString &relPath)>;
[[nodiscard]] Locators locate(const QVector<Symbol> &symbols, const SourceLines &sourceLines = {});

}  // namespace DocSymbols
