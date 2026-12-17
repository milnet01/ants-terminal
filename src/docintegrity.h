// ANTS-3601 — deterministic doc-integrity engine. Qt6::Core only, FS-reading,
// no widgets, no subprocess (mirrors docsindex.cpp / codebaseindex.cpp). Finds
// these classes of internal-consistency rot in markdown contract docs — all
// computable with no LLM (the count is deliberately not written out: it has
// been stale twice, at three while the list held four):
//
//   1. Dead anchors  — a `[t](#slug)` / `[t](other.md#slug)` whose slug names
//                      no real heading.
//   2. Broken links  — a `[t](relpath)` whose target file does not exist.
//   3. TOC coverage  — a hand-maintained Table of Contents that omits a
//                      section, or lists a duplicate/dead entry.
//   4. Heading order — numbered headings that run out of order, skip a
//                      number, or reuse one (ANTS-3700).
//   5. Ungranted tool — a Claude Code skill whose body calls an MCP verb its
//                      own `allowed-tools:` frontmatter never granted, so the
//                      skill is unexecutable as written (ANTS-3719).
//   6. List count    — a lead-in ("Two options:") over a list holding more
//                      items than it says (ANTS-5295).
//   7. Table columns — a table row, or its delimiter row, whose cell count
//                      differs from the header's (ANTS-5402).
//
// Consumed by the `doc_integrity` MCP verb and the cold-eyes Phase-1e feed.
// See docs/specs/ANTS-3601-deterministic-doc-integrity-check.md.

#pragma once

#include <QHash>
#include <QList>
#include <QString>
#include <QStringList>
#include <QVector>

namespace DocIntegrity {

enum class Kind {
    DeadAnchor,   // [t](#slug) / [t](other.md#slug) → slug is no real heading
    BrokenLink,   // [t](relpath) → target file does not exist under root
    TocGap,       // a section missing from the TOC, or a duplicate TOC entry
    // ANTS-3700 — a numbered heading (`## 5.7 Foo`) that is lower than the
    // sibling before it, skips a number no sibling ever fills, or repeats one.
    // Every anchor still resolves and the reader's eye reconstructs the
    // intended order, so this class survives review: spec-format.md — the
    // standard that DEFINES section ordering — shipped with 5.8 before 5.7 and
    // cleared three cold-eyes loops, two at full model.
    HeadingSequence,
    // ANTS-3719 — a skill's `allowed-tools:` frontmatter omits an MCP verb its
    // own body tells you to call. Requested by the claude_config session, which
    // paid for this twice at cold-reader prices in one skill: loop 2 of a
    // review found `doc_integrity` ungranted, loop 4 found `doc_citations`
    // ungranted again, reintroduced by a commit that added the dependency and
    // never touched the frontmatter. Both times the deterministic pre-pass that
    // skill mandates was unexecutable as declared — the gate that catches
    // everything else, itself broken.
    UngrantedTool,
    // ANTS-5295 — a lead-in that counts its list ("Three things to know:")
    // over a list holding MORE items than that. The list grew and the number
    // did not: the stale count the lean workflow's no-counts rule exists to
    // stop. Requested by the claude_config session.
    ListCount,
    // ANTS-5402 — a Markdown table row whose cell count differs from its
    // header's, counted as GitHub does: split on every unescaped `|`, code
    // spans included. A literal `|` in a cell is the usual cause, and the row
    // renders with a cell missing or spilled. Requested by the claude_config
    // session (their CFG-0024).
    TableColumns,
};

// Every Kind, in declaration order. A new Kind joins this list and kindName().
const QList<Kind> &allKinds();
// A Kind's wire string (snake_case); the CamelCase enum never reaches the wire.
QString kindName(Kind k);

struct Finding {
    // Value-initialised for determinism (ANTS-3850). Note the zero enumerator
    // is DeadAnchor, a real classification — so this makes an unset `kind`
    // reproducible, not obviously wrong. Every construction site sets it
    // explicitly; if one ever stops, prefer failing loudly over trusting this.
    Kind    kind {};
    QString file;     // project-relative path of the doc the link lives in
    int     line = 0;     // 1-based line of the offending link/entry
    QString message;  // human-readable
};

struct Options {
    qint64 maxDocBytes       = 2 * 1024 * 1024;  // per-doc read budget
    int    maxHeadingsPerDoc = 4000;
    int    maxLinksPerDoc    = 4000;
    int    maxDocsPerRun     = 2000;  // total in-scope docs ceiling; mirrors
                                      // docsindex.h kMaxIndexDocs. Docs beyond
                                      // the cap are skipped, not read.
    // ANTS-7810 — also check an anchor in a link to an existing Markdown file
    // outside relDocs. That file is read for its headings only, once a run,
    // and each such read counts against maxDocsPerRun. Off by default, so a
    // caller handing in one document never opens the ones it links to.
    bool resolveOutOfScopeAnchors = false;
    // ANTS-5294 — project-relative path → the text to check instead of the
    // file on disk (doc_lint's staged:true hands it the git index copy). A
    // document present here is never opened. doc_integrity's own verb never
    // sets it.
    QHash<QString, QString> textByRel;
};

// ANTS-4641 / ANTS-4642 — what a run deliberately did NOT report. A checker
// that suppresses silently is indistinguishable from one that never looked, so
// every suppression this engine performs is countable here. Optional: pass
// nullptr and the checks behave identically, they just say nothing about it.
struct Suppressed {
    // ANTS-4641 — heading numbers a document's own "Retired" / "Removed" /
    // "Withdrawn" section accounts for, keyed by project-relative doc path.
    // Sorted ascending. Absent key ⟺ nothing suppressed for that doc.
    QHash<QString, QList<int>> headingNumbers;
    // ANTS-4642 — links skipped because the span enclosing them is a verbatim
    // quotation of another document, summed over the run.
    int quotedLinks = 0;
};

// Check the given project-relative docs. `rootCanonical` anchors relative-link
// and cross-doc-anchor resolution. Findings are returned in (file, line)
// order. Pure: no disk writes, no cache. `checkedDocs` (if non-null) receives
// the project-relative paths actually read (a relDocs entry naming no openable
// file is silently excluded — INV-15).
QList<Finding> check(const QString &rootCanonical,
                     const QStringList &relDocs,
                     const Options &opts = {},
                     QStringList *checkedDocs = nullptr,
                     Suppressed *suppressed = nullptr);

// One ATX heading as this engine reads it: no indent, the closing `#`s
// stripped, the slug disambiguated in document order. doc_lint's TOC repair
// reads these, so the rows it writes carry the slugs this engine checks.
struct Heading {
    QString slug;
    int level = 0;
    int     line = 0;   // 1-based
    QString text;
};
// Every heading outside a fenced line (`fence` is MarkdownScan::fenceMask).
QList<Heading> headings(const QStringList &lines, const QVector<bool> &fence);

// GitHub-compatible heading anchor slug (`github-slugger` algorithm): strip
// backtick code-span markers, lowercase, delete every char that is not a
// letter/digit/space/hyphen/underscore (punctuation AND emoji/symbols go),
// then spaces→'-' without collapsing runs or trimming. `seen` carries the
// duplicate-count state across a doc's headings (2nd identical base → `-1`).
QString gfmSlug(const QString &headingText, QHash<QString, int> &seen);
// Convenience: a standalone slug with fresh duplicate state.
QString gfmSlug(const QString &headingText);

}  // namespace DocIntegrity
