// ANTS-3533: pure Keep-a-Changelog reader for the changelog_query MCP
// tool — parse CHANGELOG.md into structured {version, date, category,
// text, ids, body} records so drift-checks stop full-reading the log.
// Qt6::Core-only; lives in ants_core_lib so the remotecontrol handler
// and the feature test share one implementation.
// See docs/specs/ANTS-3533-changelog-query-read-verb-mirror.md.

#pragma once

#include "docfinding.h"

#include <QDate>
#include <QHash>
#include <QList>
#include <QPair>
#include <QString>
#include <QStringList>
#include <QVector>

namespace ChangelogQuery {

// One changelog entry inside a `## [<version>]` block: a `- ` bullet under a
// `### <category>`, or a dated topic heading (ANTS-5145). See ANTS-3533 § 2.2 / § 3.
struct Entry {
    QString     version;            // "0.7.100" | "Unreleased"
    QString     date;               // text after ']', separator stripped; "" if none
    bool        unreleased = false; // true iff version == "Unreleased"
    QString     category;           // "Added" | … (canonical)
    QString     text;               // bullet's first line, or a topic's headline; markdown kept
    QStringList ids;                // every <P>-NNNN cited in text+body, doc order
    QString     body;               // continuation lines (a topic's prose), de-indented, joined "\n"
};

// A version block skeleton for `version_index` mode (§ 2.2). `categories`
// omits zero-count categories and is in canonical Keep-a-Changelog order;
// `entry_count` == sum of the category counts (uncategorised bullets excluded).
struct VersionInfo {
    QString                     version;
    QString                     date;
    bool                        unreleased = false;
    int                         entry_count = 0;
    // ANTS-7811 — bullets in this block filed under no category (under a
    // non-category `###`, or before the first one), so entry_count omits them.
    int                         uncategorised_count = 0;
    QVector<QPair<QString, int>> categories;
};

struct ParseResult {
    QVector<Entry>       entries;   // flat, document order
    QVector<VersionInfo> versions;  // every `## [x]` block, document order
};

// Parse a Keep-a-Changelog markdown body. `idPrefix` is the project
// roadmap prefix P (e.g. "ANTS"); id extraction collects `<P>-NNNN`
// tokens from each entry's text+body (§ 3). An empty prefix yields no ids.
ParseResult parse(const QString &markdown, const QString &idPrefix);

// ANTS-5738 — whether a claim shipped by a release: the entries of `version`'s
// section and of the older ones below it that hold at least two thirds of the
// claim's words, best match first. Words compare case-insensitively without
// their common endings, and small words are left out. An empty `version` is
// the newest released section; "Unreleased" counts only when it is named.
struct ClaimMatch {
    Entry       entry;
    QStringList matched;   // the claim's words the entry holds, in claim order
    QStringList missing;   // and those it lacks
    QStringList lines;     // the body lines holding a matched word, as written
};
struct ClaimResult {
    QString           version;  // the section the claim was checked at; "" when none
    QStringList       words;    // the claim's words, in order
    QList<ClaimMatch> matches;
};
ClaimResult checkClaim(const ParseResult &parsed, const QString &version,
                       const QString &claim);

// ANTS-5315 — every `<P>-NNNN` id each `## [x]` section cites, wherever in
// the section it sits: under any `###` heading, in prose or in fenced code.
// parse() keeps only entries under a category, so it misses these. Keyed by
// the version as parse() reports it ("Unreleased" for that section); text
// above the first `## [` belongs to no section.
QHash<QString, QStringList> citationsByVersion(const QString &markdown,
                                               const QString &idPrefix);
// ANTS-6725 — the text of each `## [x]` section, keyed as citationsByVersion()
// keys it, for a caller that reads citations its own way.
QHash<QString, QString> sectionTextByVersion(const QString &markdown);

// ANTS-5543 — READ-ONLY format check, so a push gate can catch a misplaced
// line without changing the file. One finding per offending line, in document
// order, verb "changelog_query", never autoFixable:
//
//   prose_before_category    prose between a `## ` heading and its first `###`
//                            (a section with no `###` at all may hold a note)
//   bullet_outside_category  a bullet there, filed under no category
//   unknown_category         a `###` that is neither one of the six canonical
//                            categories nor a dated topic
//   category_out_of_order    a category heading that comes before one it
//                            follows in Keep-a-Changelog order
//   prose_in_category        a flush-left prose line inside a flat category
//                            block (the line normalize would fold)
//
// Blank lines, HTML comments, link reference definitions and fenced code are
// never findings, nor is one `**Theme:**` line before a section's first
// category (changelog-format.md § 2). Text above the first `## ` (the title
// and preamble) is not a section. `version` non-empty checks only that
// `## [<version>]` section ("Unreleased" matches case-insensitively).
QList<DocFinding::Finding> lint(const QString &markdown, const QString &relPath,
                                const QString &version = QString());

// ANTS-7811 — every kind lint and releaseLint emit, which the verb's `kinds`
// filter is checked against.
const QStringList &lintKinds();

// ANTS-5507 — what the release check knows that the file does not: the
// roadmap store's view, and git's newest stable tag. The caller gathers it so
// releaseLint stays pure and testable without a store or a repository.
struct ReleaseFacts {
    QHash<QString, QString> statusById;  // every store item: id -> status ("shipped", …)
    QStringList shippedSince;            // ids the store dates shipped on or after the window start
    QStringList decided;                 // of those, ids whose body records "no CHANGELOG entry"
    QString     latestTag;               // newest stable tag's X.Y.Z; "" when none
    QDate       citedSince;              // set when the caller named a window (ANTS-7874)
    QDate       since;                   // the window start shippedSince was read from
    QHash<QString, QString> headlineById;  // of the shippedSince ids (ANTS-8018)
};

// True when a roadmap body records the `Release note (…): no CHANGELOG entry`
// decision (ANTS-3533 § 2.2) — what fills ReleaseFacts::decided.
bool recordsNoEntryDecision(const QString &body);

// ANTS-5507 — release consistency, read-only, verb "changelog_query":
//
//   cited_not_shipped        a bullet in the checked section cites an id the
//                            store does not hold as shipped
//   shipped_not_cited        an id in facts.shippedSince that no bullet in the
//                            whole file cites, and that carries no recorded
//                            decision
//   tag_without_section      the newest stable tag has no `## [X.Y.Z]` section,
//                            so [Unreleased] was not moved under it
//
// A citation is an id on a bullet's lines, its indented continuations
// included (ANTS-6282), on a dated topic's flush-left prose, on the fenced
// lines of an open entry or topic, or on a `###` heading line, in any
// section. An id
// straight after "part of" names an open epic, not a claim it shipped:
// cited_not_shipped skips it unless the same line also names it plainly
// (ANTS-6831, as cut-release 0f). `version` picks the section
// cited_not_shipped checks. Empty means [Unreleased], plus every section
// dated on or after `facts.citedSince` when that is set.
//
// ANTS-8018 — a shipped id no bullet cites, whose headline an [Unreleased] or
// in-window entry citing no id holds by checkClaim's rule, goes to `*described` instead of
// being a finding. A headline under three words is never matched.
QList<DocFinding::Finding> releaseLint(const QString &markdown, const QString &idPrefix,
                                       const QString &relPath, const QString &version,
                                       const ReleaseFacts &facts,
                                       QStringList *described = nullptr);

// ANTS-8012 — `findings` with the cited_not_shipped and shipped_not_cited rows
// each folded into one finding whose message lists the ids; the rest unchanged.
QList<DocFinding::Finding> foldReleaseIds(const QList<DocFinding::Finding> &findings,
                                          const QString &idPrefix);

}  // namespace ChangelogQuery
