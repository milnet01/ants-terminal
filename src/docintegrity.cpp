// ANTS-3601 — see docintegrity.h for the contract.

#include "docintegrity.h"

#include <limits>

#include "doccitations.h"
#include "markdownscan.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QMap>
#include <QRegularExpression>
#include <QSet>
#include <QVector>

#include <algorithm>
#include <optional>

namespace DocIntegrity {

namespace {

// A markdown inline link `[text](target)`. Targets containing `)` are not
// supported (vanishingly rare in doc links, and matching them needs a full
// parser) — the `[^)]*` body matches to the first `)`.
const QRegularExpression &linkRe() {
    static const QRegularExpression re(QStringLiteral(R"(\[[^\]]*\]\(([^)]*)\))"));
    return re;
}

// ANTS-7171 — a CommonMark link title, [t](x.md "T") or [t](x.md 'T'), is
// not part of the target.
QString withoutLinkTitle(const QString &target) {
    static const QRegularExpression re(
        QStringLiteral(R"re(^(\S+)\s+("[^"]*"|'[^']*')$)re"));
    const QRegularExpressionMatch m = re.match(target);
    return m.hasMatch() ? m.captured(1) : target;
}

// A markdown list item: bullet (`-`/`*`/`+`) or ordered (`N.`/`N)`) marker,
// at any indent, followed by whitespace. (A `---` rule has no space, so it is
// not a list item.)
bool isListItem(const QString &line) {
    static const QRegularExpression re(QStringLiteral(R"(^\s*([-*+]|\d+[.)])\s)"));
    return re.match(line).hasMatch();
}

struct Link {
    QString target;  // raw target inside the parens, incl. any #anchor
    int     line = 0;    // 1-based
};

// ANTS-5295 — a lead-in's stated count against the items found beneath it.
struct CountedList {
    int line   = 0;  // 1-based line of the lead-in's colon
    int stated = 0;
    int found  = 0;
};

// ANTS-5402 — a table row whose cell count differs from its header's.
struct TableMismatch {
    int  line      = 0;  // 1-based
    int  cells     = 0;
    int  header    = 0;
    bool delimiter = false;  // the delimiter row, which drops the whole table
};

// ANTS-3700 — the leading section number of a heading, as its components:
// "5.7 Emission model" → [5, 7]; "5. Problem" → [5]; "Overview" → {}. A single
// trailing dot is consumed ("## 5. Problem" is the dominant form in this
// corpus, and the shape a strict `\d+(\.\d+)*\s` would miss). Anything that
// is not digits-and-dots up to the first space simply has no number, which is
// how prose headings opt out.
QList<int> headingNumber(const QString &text) {
    static const QRegularExpression re(
        QStringLiteral(R"(^(\d+(?:\.\d+)*)\.?(?:\s|$))"));
    const auto m = re.match(text);
    if (!m.hasMatch()) return {};
    QList<int> out;
    bool ok = true;
    for (const QString &part : m.captured(1).split(QLatin1Char('.'))) {
        const int v = part.toInt(&ok);
        if (!ok) return {};   // overflow — treat as unnumbered, not as 0
        out.append(v);
    }
    return out;
}

// Everything parsed from one doc, bounded by the Options caps.
struct DocData {
    QString        rel;
    QString        absDir;
    QSet<QString>  slugs;      // fence-aware heading slugs
    QList<Heading> headings;   // in document order (for TOC coverage)
    QList<Link>    links;
    // TOC region (check 3); tocEndLine < 0 → no recognisable TOC.
    QList<QPair<QString, int>> tocEntries;  // (slug, line)
    int            tocEndLine = -1;         // 1-based last line of the TOC run
    // ANTS-3719 — (1-based line, verb) per ungranted MCP verb, first mention
    // only. Empty for every doc that is not a skill file with an
    // `allowed-tools:` frontmatter key, which is almost all of them.
    QList<QPair<int, QString>> ungranted;
    // ANTS-4641 — section numbers this document's own Retired/Removed section
    // accounts for. Empty for every document that has no such section.
    QSet<int> accounted;
    // ANTS-4878 — (first, last) line of each MIRROR region, markers included.
    // Empty for every document that mirrors nothing, which is almost all.
    QList<QPair<int, int>> mirrors;
    // ANTS-5295 — one entry per lead-in whose list outgrew its count.
    QList<CountedList> overCounted;
    // ANTS-5402 — one entry per table row whose cell count is wrong.
    QList<TableMismatch> tableMismatches;
};

QList<Heading> extractHeadings(const QStringList &lines,
                               const QVector<bool> &fence, int cap) {
    QList<Heading> out;
    QHash<QString, int> seen;
    for (int i = 0; i < lines.size() && out.size() < cap; ++i) {
        if (fence.value(i)) continue;
        const MarkdownScan::AtxHeading h = MarkdownScan::atxHeading(lines[i]);
        if (h.level == 0) continue;
        out.append({gfmSlug(h.text, seen), h.level, i + 1, h.text});
    }
    return out;
}

// ANTS-3623 — blank out inline-code spans so link harvesting ignores them.
// Fenced blocks were already skipped via fenceMask, but INLINE code was not,
// and that was the dominant source of false positives: 21 of the 22
// broken_link findings over this project's own doc tree were back-ticked
// prose, 12 of them in doc_integrity's OWN spec, which necessarily contains
// `[text](target)` examples to describe what the checker does. A checker
// that flags the document explaining it is a checker nobody can gate on.
//
// Replaces the span (backticks included) with spaces rather than deleting
// it, so a real link whose TEXT is code — [`a/b.md`](a/b.md) — still parses:
// the brackets and the target sit outside the span and survive. Follows the
// CommonMark rule that a span closes on a backtick run of equal length.
//
// ANTS-3635(a) — the mask runs over the whole document, not line by line,
// because a code span may cross a newline (CommonMark § 6.1). Masking each
// line in isolation left the tail of a multi-line span exposed:
// docs/specs/ANTS-1150-ui-chrome-state-persistence-phase.md wraps a C++ lambda in a span that opens on :197
// and closes on :198, so `[this](int idx)` was harvested as a link.
//
// ANTS-3649 — the span-finding half now lives in MarkdownScan::codeSpans
// (whole-document scan, forward closing-run search bounded by blank and fenced
// lines, unmatched run = literal text). What is left here is the *policy*: this
// verb masks spans out, where doc_citations reads them.
QStringList maskInlineCode(const QStringList &lines,
                           const QVector<bool> &fence) {
    QStringList out = lines;
    for (const MarkdownScan::CodeSpan &s : MarkdownScan::codeSpans(lines, fence)) {
        const int from = s.startCol - s.delimLen;  // first char of the open run
        const int to   = s.endCol + s.delimLen;    // one past the close run
        if (s.startLine == s.endLine) {
            for (int k = from; k < to; ++k) out[s.startLine][k] = QLatin1Char(' ');
            continue;
        }
        // Multi-line span: this line's tail, each whole line between, and the
        // closing line's head.
        for (int k = from; k < out.at(s.startLine).size(); ++k)
            out[s.startLine][k] = QLatin1Char(' ');
        for (int m = s.startLine + 1; m < s.endLine; ++m)
            out[m].fill(QLatin1Char(' '));
        for (int k = 0; k < to; ++k) out[s.endLine][k] = QLatin1Char(' ');
    }
    return out;
}

// ANTS-4642 — the spans of a document that are a verbatim QUOTATION of another
// document. A dated review record quotes two standards word for word, and those
// standards link to their siblings: the links were correct where they were
// written and cannot resolve from the record's directory, but rewriting one
// falsifies the quotation, which is the whole point of the record. Every remedy
// either breaks the quotation or leaves the finding standing — the same shape
// that made fenced content exempt, since a specimen is not a claim and neither
// is a quotation.
//
// Document-wide rather than line-by-line, because the quotations WRAP: the real
// file opens a quotation on one line and closes it on the next, so a
// line-scoped scan sees two unbalanced quote marks and nothing else.
//
// ANTS-6276 — the marks pair by MarkdownScan::quoteSpans and the length floor
// measures MarkdownScan::foldQuotedText, both doc_citations' rules, so the two
// verbs agree about where a quotation starts and ends. A quotation does not
// cross a paragraph break, a fence or a table row (MarkdownScan::endsQuoteBlock,
// ANTS-7172), so each block is scanned on its own, and each table row alone.
struct QuotedSpan { int startLine, startCol, endLine, endCol; };

QList<QuotedSpan> quotedSpans(const QStringList &lines,
                              const QVector<bool> &fence, int minChars) {
    QList<QuotedSpan> out;
    auto endsBlock = [&](int i) {
        return MarkdownScan::endsQuoteBlock(lines.at(i), fence.value(i));
    };
    for (int first = 0; first < lines.size(); ++first) {
        if (fence.value(first) || lines.at(first).trimmed().isEmpty()) continue;
        QString window = lines.at(first);
        QVector<qsizetype> starts{0};   // window offset of each block line
        int last = first;
        while (!MarkdownScan::isTableRow(lines.at(first)) && last + 1 < lines.size()
               && !endsBlock(last + 1)) {
            window += QLatin1Char('\n');
            starts.append(window.size());
            window += lines.at(++last);
        }
        auto at = [&](qsizetype off, int &line, int &col) {
            const int k = int(std::upper_bound(starts.cbegin(), starts.cend(), off)
                              - starts.cbegin()) - 1;
            line = first + k;
            col  = int(off - starts.at(k));
        };
        for (const MarkdownScan::QuoteSpan &q : MarkdownScan::quoteSpans(window)) {
            const QStringView inner =
                QStringView(window).sliced(q.open + 1, q.close - q.open - 1);
            if (MarkdownScan::foldQuotedText(inner).size() < minChars) continue;
            QuotedSpan s{};
            at(q.open, s.startLine, s.startCol);
            at(q.close, s.endLine, s.endCol);
            out.append(s);
        }
        first = last;
    }
    return out;
}

bool insideQuotation(const QList<QuotedSpan> &spans, int line, int col) {
    for (const QuotedSpan &s : spans) {
        const bool afterOpen = line > s.startLine ||
                               (line == s.startLine && col > s.startCol);
        const bool beforeClose = line < s.endLine ||
                                 (line == s.endLine && col < s.endCol);
        if (afterOpen && beforeClose) return true;
    }
    return false;
}

// `quotedSkipped` (if non-null) counts the links dropped by the rule above.
// Both link checks lose them together, deliberately: an anchor inside someone
// else's quoted sentence is no more ours to fix than the path is.
QList<Link> extractLinks(const QStringList &lines,
                         const QVector<bool> &fence, int cap,
                         int *quotedSkipped = nullptr) {
    const QStringList scan = maskInlineCode(lines, fence);
    // doc_citations' length floor for a quotation.
    const QList<QuotedSpan> quotes =
        quotedSpans(scan, fence, DocCitations::Options{}.quoteMinChars);
    // ANTS-7812 — linkRe stops a badge `[![x](img)](target)` at the image's
    // `]`, so it never reaches the outer link. badgeRe catches the one shape
    // that matters there, an empty outer target; linkRe catches `[text]()`.
    static const QRegularExpression badgeRe(
        QStringLiteral(R"(!\[[^\]]*\]\([^)]*\)\]\(\s*\))"));
    QList<Link> out;
    for (int i = 0; i < scan.size() && out.size() < cap; ++i) {
        if (fence.value(i)) continue;
        QList<std::pair<int, QString>> found;   // column, target
        for (const QRegularExpression *re : {&linkRe(), &badgeRe}) {
            auto it = re->globalMatch(scan.at(i));
            while (it.hasNext()) {
                const auto m = it.next();
                if (insideQuotation(quotes, i, m.capturedStart(0))) {
                    if (quotedSkipped) ++*quotedSkipped;
                    continue;
                }
                found.append({int(m.capturedStart(0)),
                              re == &badgeRe ? QString()
                                             : withoutLinkTitle(m.captured(1).trimmed())});
            }
        }
        std::sort(found.begin(), found.end());   // column order, as written
        for (const auto &f : std::as_const(found)) {
            if (out.size() >= cap) break;
            out.append({f.second, i + 1});
        }
    }
    return out;
}

// ANTS-4641 — the section numbers a document's own "Retired" / "Removed" /
// "Withdrawn" section accounts for. One reference file numbers its dimensions
// 1, 4, 5-9, 11, 12, 14 and lists 2, 3, 10 and 13 as retired, stating outright
// that the numbers are NOT reused — because a reader meeting dimension 11 in an
// old report must still be able to look it up. So three of that tree's findings
// were permanent, on a correct file, and the obvious remedy — renumber to close
// the gaps — is the one action the document forbids.
//
// The signal is deliberately narrow: a LIST ITEM whose text begins `<n>.`,
// inside such a section. Sweeping the section's prose for integers would catch
// the "2026-08-12" and "question 2" in that file's own first paragraph.
QSet<int> accountedNumbers(const QStringList &lines,
                           const QList<Heading> &headings) {
    static const QRegularExpression retiredRe(
        QStringLiteral("^(retired|removed|withdrawn)\\b"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression itemRe(
        QStringLiteral("^\\s*[-*+]\\s+(?:\\*\\*|__)?(\\d{1,4})\\."));
    QSet<int> out;
    for (int h = 0; h < headings.size(); ++h) {
        if (!retiredRe.match(headings[h].text).hasMatch()) continue;
        const int level = headings[h].level;
        int end = lines.size();                       // 0-based, exclusive
        for (int k = h + 1; k < headings.size(); ++k) {
            if (headings[k].level > level) continue;  // a subsection stays in
            end = headings[k].line - 1;
            break;
        }
        for (int i = headings[h].line; i < end && i < lines.size(); ++i) {
            const auto m = itemRe.match(lines.at(i));
            if (m.hasMatch()) out.insert(m.captured(1).toInt());
        }
    }
    return out;
}

// Locate a TOC region (§ 2.5) and populate d.tocEntries + d.tocEndLine.
// DocLint's detectTocRegion (src/doclint.cpp) copies this rule to find the
// region it repairs; a change here is a change there.
void detectToc(const QStringList &lines, DocData &d) {
    int contentsLine = -1;  // 1-based line of the `## Contents` heading
    for (const Heading &h : std::as_const(d.headings)) {
        if (h.slug == QLatin1String("contents") ||
            h.slug == QLatin1String("table-of-contents")) {
            contentsLine = h.line;
            break;
        }
    }
    if (contentsLine < 0) return;  // no TOC heading → no region

    const int n = lines.size();
    int idx = contentsLine;  // 0-based index of the line AFTER the heading
    while (idx < n && lines[idx].trimmed().isEmpty()) ++idx;  // skip blanks
    if (idx >= n || !isListItem(lines[idx])) return;  // no list → no region

    int lastItem = -1;
    for (int j = idx; j < n; ++j) {
        if (lines[j].trimmed().isEmpty()) continue;  // blank within a loose list
        // ANTS-3836 — an INDENTED line that is not itself a list item is a
        // CONTINUATION of the item above (CommonMark: a wrapped item's later
        // lines sit at the item's content column), not the end of the run.
        // Breaking here truncated the TOC at the first wrapped entry, and every
        // section below it was then reported as missing from a Contents list
        // that named it — six such findings on ANTS-1870, whose entry 2 wraps
        // onto lines beginning "2.4 delta ·". Those continuation lines match no
        // ordered-list pattern (`2.4` is not `2.` + space), so the run ended at
        // entry 2. Still scanned for anchors below: a wrapped entry can carry
        // its link on the second line.
        const bool continuation =
            lastItem >= 0 && !lines[j].isEmpty() && lines[j].at(0).isSpace();
        if (!isListItem(lines[j]) && !continuation) break;   // run ends
        if (!continuation) lastItem = j + 1;                 // 1-based
        // Collect the item's in-doc anchor entries (a linkless item is skipped
        // but does not end the run).
        auto it = linkRe().globalMatch(lines[j]);
        while (it.hasNext()) {
            const QString target = withoutLinkTitle(it.next().captured(1).trimmed());
            if (target.startsWith('#'))
                d.tocEntries.append({target.mid(1), j + 1});
        }
    }
    d.tocEndLine = lastItem;
}

// Resolve a relative link target (the file part, `#anchor` already stripped by
// the caller) to an absolute path under root. Returns {skip=true} for external
// / absolute / root-escaping / pure-anchor targets (no finding, no probe).
struct Resolved {
    bool skip = false;
    QString absPath;
};
Resolved resolveRelative(const QString &rootCanonical, const QString &docAbsDir,
                         const QString &filePart) {
    if (filePart.isEmpty()) return {true, {}};                 // pure anchor
    if (filePart.contains(QLatin1String("://"))) return {true, {}};  // external
    if (filePart.startsWith(QLatin1String("mailto:"))) return {true, {}};
    if (filePart.startsWith('/')) return {true, {}};           // absolute → skip
    // ANTS-4643 — a home-relative target names a location outside the project
    // in exactly the way a leading slash does, and this resolver's contract is
    // relative targets under the root. Eight findings on one tree were links
    // into a home-directory skill tree from inside scaffolding templates: the
    // file is present at that absolute path, the resolver joined it to the
    // document's own directory, and the message said it did not exist — which
    // sends a session hunting a file that is there. Skipped, not reported, so
    // no message is left that could be wrong.
    if (filePart.startsWith(QLatin1String("~/"))) return {true, {}};
    const QString joined = QDir(docAbsDir).filePath(filePart);
    const QString clean = QDir::cleanPath(joined);
    const QString rel = QDir(rootCanonical).relativeFilePath(clean);
    if (rel.startsWith(QLatin1String("../"))) return {true, {}};  // escapes root
    return {false, clean};
}

}  // namespace

QList<Heading> headings(const QStringList &lines, const QVector<bool> &fence) {
    return extractHeadings(lines, fence, std::numeric_limits<int>::max());
}

QString gfmSlug(const QString &headingText, QHash<QString, int> &seen) {
    QString s = headingText;
    s.remove('`');          // 1. drop backtick code-span markers, keep text
    s = s.toLower();        // 2. lowercase
    QString base;           // 3. keep only letter/digit/space/'-'/'_'
    base.reserve(s.size());
    for (const QChar c : s) {
        if (c.isLetterOrNumber() || c == ' ' || c == '-' || c == '_')
            base += c;
    }
    base.replace(' ', '-');  // 4. spaces→'-', no collapse, no trim
    const int n = seen.value(base, 0);  // 5. duplicate suffix (2nd → -1)
    seen.insert(base, n + 1);
    if (n == 0) return base;
    return base + '-' + QString::number(n);
}

QString gfmSlug(const QString &headingText) {
    QHash<QString, int> seen;
    return gfmSlug(headingText, seen);
}

// ANTS-4878 — a mirrored region is another document pasted in whole, kept
// byte-identical to its owner by tools/check-standard-mirrors.sh, so its
// numbering is its own and restarts. Read as one run with the delta half above
// it, the two collide: the copy's first section reports as out of order and
// every number it reuses as a duplicate. Neither half can be edited to settle
// that — the copy must match its owner byte for byte, and renumbering the
// delta half would distort a project-owned document to suit a copy, breaking
// again whenever the owner gains a section. So the check learns the boundary
// the mirror gate already keys on; the markers are an existing contract, not a
// new declaration.
static QList<QPair<int, int>> mirrorRegions(const QStringList &lines) {
    static const QRegularExpression beginRe(
        QStringLiteral("^<!-- MIRROR BEGIN .* -->$"));
    static const QRegularExpression endRe(
        QStringLiteral("^<!-- MIRROR END -->$"));
    QList<QPair<int, int>> regions;   // 1-based, inclusive of both markers
    int begin = -1;
    for (int i = 0; i < lines.size(); ++i) {
        if (begin < 0) {
            if (beginRe.match(lines[i]).hasMatch()) begin = i + 1;
        } else if (endRe.match(lines[i]).hasMatch()) {
            regions.append({begin, i + 1});
            begin = -1;
        }
    }
    // An unclosed BEGIN runs to EOF. check-standard-mirrors.sh refuses such a
    // file outright, but this check still has to say something sane about one.
    if (begin >= 0) regions.append({begin, lines.size()});
    return regions;
}

// ANTS-7908 — "## 0.7.59 — released …" names a version, not an outline
// position: a roadmap gives a section only to releases that filed items, so
// skipped numbers between them are expected. A release heading is a bare
// X.Y.Z followed by nothing, a dash or a parenthesis; an outline heading
// ("3.5.1 Pattern invariants") goes on to a title word.
static bool isReleaseHeading(const QString &text) {
    static const QRegularExpression re(
        QStringLiteral(R"(^\d+\.\d+\.\d+(?:\s*$|\s+[-\x{2013}\x{2014}(]))"));
    return re.match(text).hasMatch();
}

// ANTS-3700 — check 4. Siblings are headings sharing a numeric parent prefix
// ([5] and [6] are siblings under ""; [5,1] and [5,2] under "5"), which is the
// grouping the numbering itself asserts — stricter and cleaner than matching
// on `#` depth, since a doc may write `## 5.` and `### 5.1` at different
// levels while meaning one hierarchy.
//
// Two deliberate limits, both to keep the check quiet enough to gate on:
//
//   * A group's FIRST heading is never flagged. A doc whose sections start at
//     2 (or 0) may be an excerpt or use appendix numbering; "should have begun
//     at 1" is a guess, and a guess repeated on every doc is what makes a
//     checker something people filter out.
//   * A skipped number that turns up LATER under the same parent is not a
//     gap — it is the out-of-order heading, already reported where it sits.
//     Without this, the commonest shape of the defect (two siblings swapped)
//     reports twice: once as a hole at 5.8, once as a reversal at 5.7.
static void checkHeadingSequence(const QString &rel, const QList<Heading> &headings,
                          const QSet<int> &accounted,
                          const QList<QPair<int, int>> &mirrors,
                          QList<int> *suppressed, QList<Finding> &out) {
    struct Group {
        QSet<int>  present;   // every number seen under this parent, any order
        QList<int> order;     // document order of those numbers
        QList<int> lines;
    };
    // ANTS-4878 — keyed by (scope, parent), where scope is the MIRROR region
    // the heading sits in (0 = the document's own text). Siblings are siblings
    // only within one scope: a copy's "## 2." is not this document's second
    // section, and comparing them is what produced the false duplicates.
    QMap<QPair<int, QString>, Group> groups;
    const auto scopeOf = [&mirrors](int line) {
        for (int i = 0; i < mirrors.size(); ++i)
            if (line >= mirrors[i].first && line <= mirrors[i].second)
                return i + 1;
        return 0;
    };

    for (const Heading &h : headings) {
        if (h.level < 2) continue;   // H1 is the doc title, not a section
        if (isReleaseHeading(h.text)) continue;
        const QList<int> num = headingNumber(h.text);
        if (num.isEmpty()) continue;
        QStringList parentParts;
        for (int i = 0; i < num.size() - 1; ++i)
            parentParts << QString::number(num[i]);
        const QString parent = parentParts.join(QLatin1Char('.'));
        Group &g = groups[{scopeOf(h.line), parent}];
        g.present.insert(num.last());
        g.order.append(num.last());
        g.lines.append(h.line);
    }

    // Emit in document order across all groups, so findings interleave the way
    // the sort at the end of check() expects.
    QList<Finding> local;
    for (auto it = groups.constBegin(); it != groups.constEnd(); ++it) {
        const QString &parent = it.key().second;
        const Group   &g      = it.value();
        const QString  prefix = parent.isEmpty()
                                    ? QString()
                                    : parent + QLatin1Char('.');
        QSet<int> seen;
        int prev = 0, high = 0;
        for (int i = 0; i < g.order.size(); ++i) {
            const int  n    = g.order[i];
            const int  line = g.lines[i];
            if (i == 0) { seen.insert(n); prev = high = n; continue; }

            if (seen.contains(n)) {
                local.append({Kind::HeadingSequence, rel, line,
                              QStringLiteral("duplicate section number %1%2")
                                  .arg(prefix, QString::number(n))});
            } else if (n < prev) {
                local.append({Kind::HeadingSequence, rel, line,
                              QStringLiteral("section %1%2 is out of order — "
                                             "it follows %1%3")
                                  .arg(prefix, QString::number(n), QString::number(prev))});
            } else if (n > high + 1) {
                QStringList missing;
                for (int k = high + 1; k < n; ++k) {
                    if (g.present.contains(k)) continue;
                    // ANTS-4641 — the document says where this number went.
                    // Reported rather than dropped: a justified gap has to be
                    // distinguishable from one nobody checked.
                    if (accounted.contains(k)) {
                        if (suppressed && !suppressed->contains(k))
                            suppressed->append(k);
                        continue;
                    }
                    missing << prefix + QString::number(k);
                }
                if (!missing.isEmpty()) {
                    local.append({Kind::HeadingSequence, rel, line,
                                  QStringLiteral("section %1%2 skips %3")
                                      .arg(prefix, QString::number(n))
                                      .arg(missing.join(QStringLiteral(", ")))});
                }
            }
            seen.insert(n);
            prev = n;
            high = std::max(high, n);
        }
    }
    out.append(local);
}

// ANTS-3719 — a Claude Code skill declares the tools it may use in an
// `allowed-tools:` YAML frontmatter key, and its body names the MCP verbs its
// procedure requires. When the two drift the skill is unexecutable exactly as
// written. Single-file, self-consistency, fully deterministic — the shape this
// engine exists for.
//
// Three deliberate narrowings, each costing recall to buy precision, because a
// false positive on a checker nobody can gate on is worse than a missed one:
//
//   * Gated on the frontmatter actually carrying `allowed-tools:`. That is
//     self-scoping — only a skill file has one — so no other markdown in a
//     docs tree is touched, and a skill that grants nothing declares nothing
//     to contradict.
//   * Matches the fully-qualified `mcp__ants__<verb>` spelling ONLY. A bare
//     backticked verb name needs a known-verb list to tell a mandate from
//     prose that merely mentions one, and this engine has no such list.
//   * Reads the granted set from `allowed-tools:`' own value, not the whole
//     frontmatter, so a `description:` naming a verb cannot silently grant it.
//
// Fence-aware like every other check here (INV-3). Measured over the live
// ~/.claude corpus when this shipped: of the 13 skills naming a verb, all 99
// mentions sit outside fences, so the mask changes no current result and is
// consistency rather than a judgement call.
static QList<QPair<int, QString>> detectUngrantedTools(const QStringList &lines,
                                                const QVector<bool> &fence) {
    static const QRegularExpression verbRe(QStringLiteral("mcp__ants__[a-z0-9_]+"));
    static const QRegularExpression topKeyRe(QStringLiteral("^[A-Za-z][A-Za-z0-9_-]*:"));
    QList<QPair<int, QString>> out;
    if (lines.isEmpty() || lines.first().trimmed() != QLatin1String("---"))
        return out;  // no frontmatter → not a skill file
    int fmEnd = -1;
    for (int i = 1; i < lines.size(); ++i)
        if (lines.at(i).trimmed() == QLatin1String("---")) { fmEnd = i; break; }
    if (fmEnd < 0) return out;  // unterminated frontmatter — parse nothing

    // The `allowed-tools:` value: its own line, plus any continuation lines
    // before the next top-level key (a YAML block list). Both the inline
    // `[A, B]` and the `- A` block forms fall out of collecting every verb
    // token in that span.
    bool inValue = false, hasAllowed = false;
    QSet<QString> granted;
    for (int i = 1; i < fmEnd; ++i) {
        const QString &l = lines.at(i);
        if (l.startsWith(QLatin1String("allowed-tools:"))) {
            hasAllowed = true;
            inValue = true;
        } else if (inValue && topKeyRe.match(l).hasMatch()) {
            inValue = false;  // next top-level key ends the value
        }
        if (!inValue) continue;
        auto it = verbRe.globalMatch(l);
        while (it.hasNext()) granted.insert(it.next().captured(0));
    }
    if (!hasAllowed) return out;

    QSet<QString> reported;  // one finding per verb, at its first mention
    for (int i = fmEnd + 1; i < lines.size(); ++i) {
        if (i < fence.size() && fence.at(i)) continue;
        auto it = verbRe.globalMatch(lines.at(i));
        while (it.hasNext()) {
            const QString v = it.next().captured(0);
            if (granted.contains(v) || reported.contains(v)) continue;
            reported.insert(v);
            out.append({i + 1, v});
        }
    }
    return out;
}

// ANTS-5295 — list_count. A lead-in ending in `:` states how many items follow
// ("Two options:"); the list beneath it holds more. Every rule below exists
// because a calibration run (2026-10-21) over every project on this machine,
// ~/.claude included, found a false positive without it:
//
//   * Only a list LONGER than its count is reported. A shorter one was almost
//     always grouping — "Three paths:" over `Path A` and `Paths B and C` — and
//     the longer one is the defect: the list grew, the number did not.
//   * Only the lead-in's last sentence is read, joined across wrapped lines,
//     and it holds exactly one number, from two to twelve. A second number
//     makes it ambiguous which one counts the list.
//   * That sentence is at most ten words. Past that, the number counts the
//     sentence's own subject rather than the list ("Two mechanisms already
//     exist and are the shape to build on:" over two mechanisms and two
//     quotations).
//   * The number opens the sentence ("Three clauses come with it:", "These two
//     paths drift:") and is followed by a plural noun or `of`; or it closes
//     the sentence after a determiner ("do these three:", "four of these:").
//     A number mid-sentence counts something else, and `Phase 2:` is a label.
//   * Not after a qualifier ("at least two", "the first three"), and not where
//     "plus" or "beside" announces an item the number leaves out.
//
// Measured with these rules on the same date: 17 findings across the machine,
// 15 of them real. The false two are a list whose last bullet is a note, and
// a count of part of the list ("Two substantive HIGHs" over two HIGHs and a
// LOW).
namespace {

int indentOf(const QString &l) {
    int n = 0;
    while (n < l.size() && l.at(n) == QLatin1Char(' ')) ++n;
    return n;
}

// Group 1 is the indent, group 2 the marker.
const QRegularExpression &markerRe() {
    static const QRegularExpression re(QStringLiteral(R"(^( *)([-*+]|\d+[.)])\s)"));
    return re;
}

bool isHeading(const QString &l) { return MarkdownScan::atxHeading(l).level > 0; }

// "two" → 2, "7" → 7, anything else → -1. Zero and one are numbers too, so a
// sentence holding "one" alongside "three" is ambiguous, not a count of three.
int numberValue(const QString &tok) {
    static const QStringList words = {
        QStringLiteral("zero"), QStringLiteral("one"), QStringLiteral("two"),
        QStringLiteral("three"), QStringLiteral("four"), QStringLiteral("five"),
        QStringLiteral("six"), QStringLiteral("seven"), QStringLiteral("eight"),
        QStringLiteral("nine"), QStringLiteral("ten"), QStringLiteral("eleven"),
        QStringLiteral("twelve")};
    const int w = words.indexOf(tok);
    if (w >= 0) return w;
    bool ok = false;
    const int v = tok.toInt(&ok);
    return ok && v >= 0 ? v : -1;
}

// The count a lead-in states, or -1 where it states none this check trusts.
int statedCount(const QString &paragraph) {
    static const QRegularExpression codeRe(QStringLiteral("`[^`]*`"));
    static const QRegularExpression tokRe(
        QStringLiteral(R"([A-Za-z0-9§#~]+(?:['’][a-z]+)?|[^\sA-Za-z0-9])"));
    static const QRegularExpression wordRe(QStringLiteral("^[a-z0-9]+$"));
    static const QRegularExpression alphaRe(QStringLiteral("^[a-z]+$"));
    static const QSet<QString> dets = {
        QStringLiteral("the"), QStringLiteral("these"), QStringLiteral("those"),
        QStringLiteral("its"), QStringLiteral("our"), QStringLiteral("their"),
        QStringLiteral("all"), QStringLiteral("my"), QStringLiteral("your"),
        QStringLiteral("here"), QStringLiteral("there"), QStringLiteral("are"),
        QStringLiteral("do")};
    static const QSet<QString> qualifiers = {
        QStringLiteral("least"), QStringLiteral("most"), QStringLiteral("than"),
        QStringLiteral("to"), QStringLiteral("about"), QStringLiteral("around"),
        QStringLiteral("over"), QStringLiteral("under"), QStringLiteral("nearly"),
        QStringLiteral("almost"), QStringLiteral("roughly"),
        QStringLiteral("approximately"), QStringLiteral("first"),
        QStringLiteral("last"), QStringLiteral("next"), QStringLiteral("top"),
        QStringLiteral("every"), QStringLiteral("per"), QStringLiteral("each"),
        QStringLiteral("§"), QStringLiteral("#"), QStringLiteral("-"),
        QStringLiteral("."), QStringLiteral("/"), QStringLiteral("~"),
        QStringLiteral("–"), QStringLiteral("—"), QStringLiteral("≥"),
        QStringLiteral("≤"), QStringLiteral("<"), QStringLiteral(">"),
        QStringLiteral("=")};
    static const QSet<QString> notCountingAfter = {
        QStringLiteral("."), QStringLiteral(")"), QStringLiteral("-"),
        QStringLiteral("/"), QStringLiteral("%"), QStringLiteral("×"),
        QStringLiteral("x"), QStringLiteral(","), QStringLiteral("+"),
        QStringLiteral("–"), QStringLiteral("—")};
    static const QSet<QString> extraItem = {
        QStringLiteral("plus"), QStringLiteral("beside"),
        QStringLiteral("besides"), QStringLiteral("alongside")};
    static const QSet<QString> notPlural = {
        QStringLiteral("this"), QStringLiteral("thus"), QStringLiteral("does"),
        QStringLiteral("always"), QStringLiteral("across"), QStringLiteral("less"),
        QStringLiteral("unless"), QStringLiteral("process"), QStringLiteral("class"),
        QStringLiteral("pass"), QStringLiteral("access"), QStringLiteral("miss"),
        QStringLiteral("status"), QStringLiteral("alias"), QStringLiteral("bypass"),
        QStringLiteral("ones")};

    QString t = paragraph;
    t.replace(codeRe, QStringLiteral(" code "));
    t.replace(QLatin1Char('*'), QLatin1Char(' '));
    const int cut = std::max({t.lastIndexOf(QLatin1String(". ")),
                              t.lastIndexOf(QLatin1String("? ")),
                              t.lastIndexOf(QLatin1String("! "))});
    if (cut >= 0) t = t.mid(cut + 2);

    QStringList low;
    for (auto it = tokRe.globalMatch(t); it.hasNext();)
        low << it.next().captured(0).toLower();

    int at = -1, n = -1, words = 0;
    for (int i = 0; i < low.size(); ++i) {
        if (wordRe.match(low.at(i)).hasMatch()) ++words;
        const int v = numberValue(low.at(i));
        if (v < 0) continue;
        if (at >= 0) return -1;  // a second number — which one counts?
        at = i;
        n = v;
    }
    if (at < 0 || n < 2 || n > 12 || words > 10) return -1;

    const QString prev = at > 0 ? low.at(at - 1) : QString();
    QStringList after = low.mid(at + 1);
    after.removeAll(QStringLiteral(":"));
    for (const QString &w : after)
        if (extraItem.contains(w)) return -1;

    bool head = at == 0;
    if (!head && at <= 2) {
        head = true;
        for (int i = 0; i < at; ++i) head = head && dets.contains(low.at(i));
    }
    const bool tail =
        (after.isEmpty() && (dets.contains(prev) || prev == QLatin1String("following"))) ||
        (after.size() == 2 && after.first() == QLatin1String("of"));
    if (!head && !tail) return -1;
    if (qualifiers.contains(prev)) return -1;
    if (prev == QLatin1String("of") && at >= 2 &&
        QStringList{QStringLiteral("one"), QStringLiteral("any"), QStringLiteral("some"),
                    QStringLiteral("none"), QStringLiteral("all")}
            .contains(low.at(at - 2)))
        return -1;  // "one of three:" picks from the list, it does not count it

    const QString next = at + 1 < low.size() ? low.at(at + 1) : QString();
    if (notCountingAfter.contains(next)) return -1;
    if (next == QLatin1String("of") || next == QLatin1String(":")) return n;
    for (int i = at + 1; i < low.size() && i <= at + 3; ++i) {
        const QString &w = low.at(i);
        if (!alphaRe.match(w).hasMatch()) break;
        if (w.size() > 3 && w.endsWith(QLatin1Char('s')) && !notPlural.contains(w))
            return n;
    }
    return -1;
}

// The sibling items of the list whose first item is line `first`. Nested
// items and continuation lines are skipped; a change of marker kind, a
// heading, a fence at the list's column, or an unindented line after a blank
// ends the list (CommonMark's rules, as far as they decide a count).
int countItems(const QStringList &lines, const QVector<bool> &fence, int first) {
    const auto m = markerRe().match(lines.at(first));
    const int sib = m.captured(1).size();
    const auto kindOf = [](const QString &marker) {
        return marker.at(0).isDigit() ? QStringLiteral("1") : marker;
    };
    const QString kind = kindOf(m.captured(2));
    int n = 0;
    bool prevBlank = false;
    for (int k = first; k < lines.size(); ++k) {
        const QString &l = lines.at(k);
        if (k < fence.size() && fence.at(k)) {
            const bool insideFence = k > first && fence.at(k - 1);
            if (!insideFence && indentOf(l) <= sib) break;
            prevBlank = false;
            continue;
        }
        if (l.trimmed().isEmpty()) { prevBlank = true; continue; }
        const auto lm = markerRe().match(l);
        if (lm.hasMatch() && lm.captured(1).size() == sib) {
            if (kindOf(lm.captured(2)) != kind) break;
            ++n;
        } else if (indentOf(l) > sib) {
            // nested item or continuation
        } else if (prevBlank || isHeading(l) || lm.hasMatch()) {
            break;
        }  // else: a lazy continuation line of the item above
        prevBlank = false;
    }
    return n;
}

QList<CountedList> detectOverCountedLists(const QStringList &lines,
                                          const QVector<bool> &fence) {
    QList<CountedList> out;
    const auto fenced = [&](int i) { return i < fence.size() && fence.at(i); };
    for (int i = 0; i < lines.size(); ++i) {
        const QString &l = lines.at(i);
        if (fenced(i) || !l.trimmed().endsWith(QLatin1Char(':'))) continue;
        const QString lead = l.trimmed();
        if (markerRe().match(l).hasMatch() || isHeading(l) ||
            lead.startsWith(QLatin1Char('|')) || lead.startsWith(QLatin1Char('>')))
            continue;
        int j = i + 1;
        while (j < lines.size() && lines.at(j).trimmed().isEmpty()) ++j;
        if (j >= lines.size() || fenced(j) || !markerRe().match(lines.at(j)).hasMatch() ||
            indentOf(lines.at(j)) < indentOf(l))
            continue;

        int p = i;
        while (p > 0 && !lines.at(p - 1).trimmed().isEmpty() && !fenced(p - 1) &&
               !markerRe().match(lines.at(p - 1)).hasMatch() && !isHeading(lines.at(p - 1)))
            --p;
        QStringList para;
        for (int k = p; k <= i; ++k) para << lines.at(k).trimmed();
        const int stated = statedCount(para.join(QLatin1Char(' ')));
        if (stated < 0) continue;
        const int found = countItems(lines, fence, j);
        if (found > stated) out.append({i + 1, stated, found});
    }
    return out;
}

// ANTS-5402 — a table row's cell count, as GitHub counts it. A `|` inside a
// code span splits too; GitHub needs it written `\|` there. Only `\|` escapes,
// so `\\|` does not split either (ANTS-7112).
int gfmCellCount(const QString &line) {
    return int(MarkdownScan::tableCells(line).size());
}

// A table's line: at most three spaces of indent, so not an indented code
// block, and holding a `|`.
bool isTableLine(const QString &line) {
    return indentOf(line) <= 3 && line.contains(QLatin1Char('|'));
}

// GitHub's delimiter row: cells of dashes with optional alignment colons.
// Stricter than MarkdownScan::isTableDelimiterRow on purpose: that one needs a
// leading `|` and accepts loose cells, while this check must also see a
// pipeless-edged table (`a | b` over `--- | ---`) whose cells are all dashes.
bool isDelimiterRow(const QString &line) {
    static const QRegularExpression re(
        QStringLiteral(R"(^\s{0,3}\|?\s*:?-+:?\s*(\|\s*:?-+:?\s*)*\|?\s*$)"));
    // Without a `|` the line is a thematic break or a setext underline.
    return line.contains(QLatin1Char('|')) && re.match(line).hasMatch();
}

// A header row followed by a delimiter row opens a table; its rows run to
// the first blank line, fence or line holding no `|`. GitHub runs a table on
// over a pipeless line too, but counting that one would flag the paragraph
// that follows a table without a blank line, a case this check leaves alone.
QList<TableMismatch> detectTableMismatches(const QStringList &lines,
                                           const QVector<bool> &fence) {
    QList<TableMismatch> out;
    const auto fenced = [&](int i) { return i < fence.size() && fence.at(i); };
    for (int i = 0; i + 1 < lines.size(); ++i) {
        if (fenced(i) || fenced(i + 1) || !isTableLine(lines.at(i)) ||
            isDelimiterRow(lines.at(i)) || !isDelimiterRow(lines.at(i + 1)))
            continue;
        const int header = gfmCellCount(lines.at(i));
        const int delim  = gfmCellCount(lines.at(i + 1));
        if (delim != header) {
            out.append({i + 2, delim, header, true});
            ++i;
            continue;
        }
        int k = i + 2;
        for (; k < lines.size(); ++k) {
            const QString &row = lines.at(k);
            if (fenced(k) || row.trimmed().isEmpty() || !isTableLine(row)) break;
            const int cells = gfmCellCount(row);
            if (cells != header) out.append({k + 1, cells, header, false});
        }
        i = k - 1;
    }
    return out;
}

}  // namespace

QList<Finding> check(const QString &rootCanonical, const QStringList &relDocs,
                     const Options &opts, QStringList *checkedDocs,
                     Suppressed *suppressed) {
    const QDir rootDir(rootCanonical);

    // ---- Phase A — parse every openable in-scope doc (capped) ---------------
    QHash<QString, DocData> byRel;   // normalized rel → parsed data
    QStringList order;               // parse/emit order
    QSet<QString> inScope;           // normalized rel set (cross-doc anchor gate)
    for (const QString &raw : relDocs) {
        if (order.size() >= opts.maxDocsPerRun) break;
        const QString abs = QDir::isAbsolutePath(raw)
                                ? QDir::cleanPath(raw)
                                : QDir::cleanPath(rootDir.filePath(raw));
        const QString rel = rootDir.relativeFilePath(abs);
        if (byRel.contains(rel)) continue;  // dedup
        // ANTS-5055 — a document over the read budget is skipped whole, as
        // doc_lint skips it, never read cut short: a cut document's slug set
        // is partial, so its own links past the cut came back dead. Being
        // outside inScope, anchors into it from other docs go unchecked.
        QString text;
        const auto given = opts.textByRel.constFind(rel);
        if (given != opts.textByRel.cend()) {
            // ANTS-5294 — supplied text is never opened. Its one caller,
            // doc_lint, skips an oversize document before handing it on.
            text = *given;
        } else {
            if (QFileInfo(abs).size() > opts.maxDocBytes) continue;
            QFile f(abs);
            if (!f.open(QIODevice::ReadOnly)) continue;  // INV-15 — silently skip
            text = QString::fromUtf8(f.read(opts.maxDocBytes));
            f.close();
        }
        // ANTS-6634 — chop a CRLF document's `\r`, as the sibling engines do,
        // so an end-anchored pattern (a MIRROR marker, a heading's `##`
        // tail) matches its last character.
        QStringList lines = text.split('\n');
        for (QString &l : lines)
            if (l.endsWith(QLatin1Char('\r'))) l.chop(1);
        const QVector<bool> fence = MarkdownScan::fenceMask(lines);

        DocData d;
        d.rel = rel;
        d.absDir = QFileInfo(abs).absolutePath();
        d.headings = extractHeadings(lines, fence, opts.maxHeadingsPerDoc);
        for (const Heading &h : std::as_const(d.headings)) d.slugs.insert(h.slug);
        d.links = extractLinks(lines, fence, opts.maxLinksPerDoc,
                               suppressed ? &suppressed->quotedLinks : nullptr);
        d.accounted = accountedNumbers(lines, d.headings);   // ANTS-4641
        d.mirrors   = mirrorRegions(lines);                  // ANTS-4878
        detectToc(lines, d);
        d.ungranted = detectUngrantedTools(lines, fence);  // ANTS-3719
        d.overCounted = detectOverCountedLists(lines, fence);  // ANTS-5295
        d.tableMismatches = detectTableMismatches(lines, fence);  // ANTS-5402

        byRel.insert(rel, d);
        inScope.insert(rel);
        order.append(rel);
        if (checkedDocs) checkedDocs->append(rel);
    }

    // ANTS-7810 — slugs of an existing Markdown target outside the in-scope
    // set, read once a run when opts.resolveOutOfScopeAnchors allows it.
    // nullptr: not checked (option off, not Markdown, over budget or
    // unreadable). Each read counts against maxDocsPerRun with the in-scope
    // docs, so total reads stay within the cap (INV-17).
    QHash<QString, std::optional<QSet<QString>>> outOfScope;
    int outOfScopeReads = 0;
    const auto targetSlugs = [&](const QString &relTarget,
                                 const QString &absPath) -> const QSet<QString> * {
        if (inScope.contains(relTarget)) return &byRel[relTarget].slugs;
        if (!opts.resolveOutOfScopeAnchors) return nullptr;
        auto it = outOfScope.find(relTarget);
        if (it == outOfScope.end()) {
            std::optional<QSet<QString>> slugs;
            const QString suffix = QFileInfo(absPath).suffix().toLower();
            const bool markdown = suffix == QLatin1String("md") || suffix == QLatin1String("markdown");
            // A symlink may point outside the project; only a target that
            // resolves inside it is read.
            const QString canon = QFileInfo(absPath).canonicalFilePath();
            if (markdown && canon.startsWith(rootCanonical + QLatin1Char('/')) &&
                order.size() + outOfScopeReads < opts.maxDocsPerRun &&
                QFileInfo(canon).size() <= opts.maxDocBytes) {
                ++outOfScopeReads;
                QFile f(canon);
                if (f.open(QIODevice::ReadOnly)) {
                    QStringList lines = QString::fromUtf8(f.readAll()).split('\n');
                    for (QString &l : lines)
                        if (l.endsWith(QLatin1Char('\r'))) l.chop(1);
                    QSet<QString> s;
                    for (const Heading &h : extractHeadings(lines, MarkdownScan::fenceMask(lines),
                                                            opts.maxHeadingsPerDoc))
                        s.insert(h.slug);
                    slugs = std::move(s);
                }
            }
            it = outOfScope.insert(relTarget, std::move(slugs));
        }
        return it->has_value() ? &it->value() : nullptr;
    };

    // ---- Phase B — run every check over each parsed doc ---------------------
    QList<Finding> findings;
    for (const QString &rel : order) {
        const DocData &d = byRel.value(rel);

        // Checks 1 (dead anchors) + 2 (broken links) over the doc's links.
        for (const Link &link : d.links) {
            const QString target = link.target;
            if (target.isEmpty()) {   // ANTS-7812
                findings.append({Kind::BrokenLink, rel, link.line,
                                 QStringLiteral("link target is empty: `()`")});
                continue;
            }
            // ANTS-4102 — a target carrying an unescaped `<`/`>` is a template
            // placeholder by construction (`../specs/<ID>-<topic>.md`), so no
            // filesystem path will ever match it and this check can never come
            // back clean on a project that keeps a doc skeleton. Local Web
            // Server Manager had documented the permanent finding as a known
            // false positive in its own workflow doc — the shape of a check
            // that has stopped carrying information. Needs no project config.
            if (target.contains(QLatin1Char('<')) || target.contains(QLatin1Char('>')))
                continue;
            const int hashIdx = target.indexOf('#');
            const QString filePart = hashIdx >= 0 ? target.left(hashIdx) : target;
            const QString anchor = hashIdx >= 0 ? target.mid(hashIdx + 1) : QString();

            if (filePart.isEmpty()) {
                // Pure in-doc anchor.
                if (!anchor.isEmpty() && !d.slugs.contains(anchor))
                    findings.append({Kind::DeadAnchor, rel, link.line,
                                     QStringLiteral("anchor #%1 resolves to no "
                                                    "heading in this doc").arg(anchor)});
                continue;
            }

            const Resolved r = resolveRelative(rootCanonical, d.absDir, filePart);
            if (r.skip) continue;  // external / absolute / escape
            if (!QFileInfo::exists(r.absPath)) {
                findings.append({Kind::BrokenLink, rel, link.line,
                                 QStringLiteral("link target `%1` does not exist")
                                     .arg(filePart)});
                continue;  // missing file — no anchor check
            }
            // File exists — its anchor is checked where its slugs are known.
            if (!anchor.isEmpty()) {
                const QString relTarget = rootDir.relativeFilePath(r.absPath);
                const QSet<QString> *slugs = targetSlugs(relTarget, r.absPath);
                if (slugs && !slugs->contains(anchor)) {
                    findings.append({Kind::DeadAnchor, rel, link.line,
                                     QStringLiteral("anchor #%1 resolves to no "
                                                    "heading in %2").arg(anchor, relTarget)});
                }
            }
        }

        // Check 3 — TOC coverage (only when a TOC region with at least one
        // `#anchor` entry was found). Coverage is matched by slug, so a TOC
        // whose items are all plain text (e.g. `- §1 Problem`) offers nothing
        // to match and would report every section missing (ANTS-3634).
        if (d.tocEndLine >= 0 && !d.tocEntries.isEmpty()) {
            // doclint.cpp regex-parses this message and the missing-section
            // one below (isDuplicateEntryGap, isMissingSectionGap): change
            // wording on both sides.
            QHash<QString, int> firstSeen;
            for (const auto &e : d.tocEntries) {
                if (firstSeen.contains(e.first)) {
                    findings.append({Kind::TocGap, rel, e.second,
                                     QStringLiteral("duplicate TOC entry '%1'")
                                         .arg(e.first)});
                } else {
                    firstSeen.insert(e.first, e.second);
                }
            }
            QSet<QString> entrySlugs;
            for (const auto &e : d.tocEntries) entrySlugs.insert(e.first);
            for (const Heading &h : d.headings) {
                if (h.level != 2) continue;
                if (h.line <= d.tocEndLine) continue;  // before/within TOC region
                if (!entrySlugs.contains(h.slug))
                    findings.append({Kind::TocGap, rel, h.line,
                                     QStringLiteral("section '%1' missing from TOC")
                                         .arg(h.text)});
            }
        }

        // Check 4 — numbered-heading sequence (ANTS-3700).
        QList<int> suppressedHere;
        checkHeadingSequence(rel, d.headings, d.accounted, d.mirrors,
                             suppressed ? &suppressedHere : nullptr, findings);
        if (suppressed && !suppressedHere.isEmpty()) {
            std::sort(suppressedHere.begin(), suppressedHere.end());
            suppressed->headingNumbers.insert(rel, suppressedHere);
        }

        // Check 5 — a skill calling an MCP verb it never granted (ANTS-3719).
        for (const auto &u : d.ungranted)
            findings.append({Kind::UngrantedTool, rel, u.first,
                             QStringLiteral("`%1` is called here but absent from "
                                            "this skill's allowed-tools")
                                 .arg(u.second)});

        // Check 6 — a lead-in counting fewer items than its list holds (ANTS-5295).
        for (const CountedList &c : d.overCounted)
            findings.append({Kind::ListCount, rel, c.line,
                             QStringLiteral("the lead-in counts %1, but the list "
                                            "beneath it holds %2 items")
                                 .arg(c.stated).arg(c.found)});

        // Check 7 — a table row with the wrong cell count (ANTS-5402).
        for (const TableMismatch &t : d.tableMismatches)
            findings.append({Kind::TableColumns, rel, t.line,
                             t.delimiter
                                 ? QStringLiteral("the delimiter row has %1 cells but "
                                                  "the header has %2, so GitHub "
                                                  "shows the table as plain text")
                                       .arg(t.cells).arg(t.header)
                                 : QStringLiteral("this row has %1 cells but the "
                                                  "header has %2; an unescaped `|` "
                                                  "(write `\\|`) splits a cell")
                                       .arg(t.cells).arg(t.header)});
    }

    std::stable_sort(findings.begin(), findings.end(),
                     [](const Finding &a, const Finding &b) {
                         if (a.file != b.file) return a.file < b.file;
                         return a.line < b.line;
                     });
    return findings;
}

const QList<Kind> &allKinds() {
    static const QList<Kind> kinds{Kind::DeadAnchor, Kind::BrokenLink,
                                   Kind::TocGap, Kind::HeadingSequence,
                                   Kind::UngrantedTool, Kind::ListCount,
                                   Kind::TableColumns};
    return kinds;
}

QString kindName(Kind k) {
    switch (k) {
    case Kind::DeadAnchor:      return QStringLiteral("dead_anchor");
    case Kind::BrokenLink:      return QStringLiteral("broken_link");
    case Kind::TocGap:          return QStringLiteral("toc_gap");
    case Kind::HeadingSequence: return QStringLiteral("heading_sequence");  // ANTS-3700
    case Kind::UngrantedTool:   return QStringLiteral("ungranted_tool");    // ANTS-3719
    case Kind::ListCount:       return QStringLiteral("list_count");        // ANTS-5295
    case Kind::TableColumns:    return QStringLiteral("table_columns");     // ANTS-5402
    }
    return QString();
}

}  // namespace DocIntegrity
