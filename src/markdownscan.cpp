// ANTS-3603 — see markdownscan.h for the contract.

#include "markdownscan.h"

#include <algorithm>
#include <QDate>
#include <QHash>
#include <QRegularExpression>
#include <QRegularExpressionMatch>
#include <QString>
#include <QStringList>

namespace MarkdownScan {

const QRegularExpression &fenceRe() {
    // ANTS-3655 — the negative lookahead is CommonMark's rule that a BACKTICK
    // fence's info string may not contain a backtick. Greedy `+` takes the
    // whole run and cannot usefully backtrack (dropping a backtick from the run
    // only puts one back into the remainder), so this accepts exactly what
    // fenceOpenerChar's run-then-check hand-scan does. Input is one line, so
    // `.` needing no DOTALL is the same assumption every caller already makes.
    static const QRegularExpression re(
        QStringLiteral("^ {0,3}(```+(?!.*`)|~~~+)"));
    return re;
}

namespace {

int leadingSpaces(const QString &line) {
    int n = 0;
    while (n < line.size() && line.at(n) == QLatin1Char(' ')) ++n;
    return n;
}

// ANTS-3638 — a list-item marker, whose match width is the item's content
// column. `- `, `* `, `+ `, `1. `, `1) `; CommonMark's 9-digit ordinal cap.
const QRegularExpression &listMarkerRe() {
    static const QRegularExpression re(
        QStringLiteral("^( *)([-*+]|\\d{1,9}[.)])( +)"));
    return re;
}

}  // namespace

QChar fenceOpenerChar(const QString &line, int maxIndent, int *runLength) {
    if (runLength) *runLength = 0;
    // Hand-scanned rather than regex-matched because maxIndent varies
    // (ANTS-3638). At the default 3 this accepts exactly what fenceRe()
    // matches, which is the contract INV-1 pins — leading SPACES only, so a
    // tab-indented line still never opens a fence.
    const int ind = leadingSpaces(line);
    if (ind > maxIndent || line.size() - ind < 3) return QChar();
    const QChar c = line.at(ind);
    if (c != QLatin1Char('`') && c != QLatin1Char('~')) return QChar();
    if (line.at(ind + 1) != c || line.at(ind + 2) != c) return QChar();
    // ANTS-3655 — a backtick fence's info string may not contain a backtick
    // (CommonMark § 4.5). Without this a line that is really a multi-backtick
    // inline code span — ```` ```` ``` ```` ````, how a doc quotes fence syntax
    // — opened a fence that never closed and masked the document to its end.
    // Tilde fences are exempt: their info string may hold any character but a
    // tilde run, which the run scan below already consumed.
    int j = ind + 3;
    while (j < line.size() && line.at(j) == c) ++j;       // rest of the run
    if (c == QLatin1Char('`')) {
        if (line.indexOf(c, j) >= 0) return QChar();      // backtick in the info
    }
    if (runLength) *runLength = j - ind;
    return c;
}

bool fenceCloses(const QString &line, QChar openChar, int openRun,
                 int maxIndent) {
    if (openChar.isNull()) return false;
    int run = 0;
    const QChar c = fenceOpenerChar(line, maxIndent, &run);
    if (c.isNull() || c != openChar || run < openRun) return false;
    // ANTS-4987 — CommonMark § 4.5: a closing fence carries no info string.
    // trimmed() rather than spaces and tabs only, so a CRLF closer's trailing
    // \r still closes.
    return line.mid(leadingSpaces(line) + run).trimmed().isEmpty();
}

QVector<bool> changelogFenceLines(const QStringList &lines, int from, int to) {
    QVector<bool> fenced(lines.size(), false);
    bool inFence = false;
    QChar fenceChar;
    int fenceRun = 0;
    for (int i = from; i < to && i < lines.size(); ++i) {
        const QString &line = lines.at(i);
        int run = 0;
        const QChar c = fenceOpenerChar(line, 3, &run);
        if (!c.isNull()) {
            if (!inFence) {
                inFence = true;
                fenceChar = c;
                fenceRun = run;
            } else if (fenceCloses(line, fenceChar, fenceRun)) {
                inFence = false;
            }
            fenced[i] = true;
            continue;
        }
        if (inFence && isChangelogSectionHeading(line))
            inFence = false;
        fenced[i] = inFence;
    }
    return fenced;
}

bool isChangelogSectionHeading(const QString &line) {
    if (line.startsWith(QLatin1String("## ["))) return true;
    return line.startsWith(QLatin1String("## "))
        && QDate::fromString(line.mid(3).trimmed(), QStringLiteral("yyyy-MM-dd")).isValid();
}

QString flattenNewlines(const QString &value) {
    QString v = value;
    v.replace(QStringLiteral("\r\n"), QStringLiteral(" "));
    v.replace(QLatin1Char('\n'), QLatin1Char(' '));
    return v;
}

QVector<bool> fenceMask(const QStringList &lines) {
    return fenceMask(lines, nullptr);
}

QVector<bool> fenceMask(const QStringList &lines, int *unterminatedOpenerLine) {
    QVector<bool> mask(lines.size(), false);
    FenceTracker fence;
    for (int i = 0; i < lines.size(); ++i) mask[i] = fence.feed(lines.at(i));
    if (unterminatedOpenerLine) *unterminatedOpenerLine = fence.unterminatedOpenerLine();
    return mask;
}

bool FenceTracker::feed(const QString &line) {
    ++m_lineNo;
    if (!m_open.isNull()) {
        // Inside a fence — the opener, body, and closer all mask true.
        // The container stack is frozen: a bullet inside a code sample
        // is sample text, not a list.
        // ANTS-4987 — the shared closer rule, so this mask and the
        // hand-rolled fence loops cannot disagree about the same file.
        // ANTS-3678 — CommonMark § 4.5: the closer must be at least as long
        // as the opener (m_openRun). Without the run length a ``` line ended
        // a ```` block, and everything after it — headings included — leaked
        // out of the sample as prose.
        if (fenceCloses(line, m_open, m_openRun, m_openAllowance)) {
            m_open     = QChar();
            m_openLine = -1;
            m_openRun  = 0;
        }
        return true;
    }
    if (!line.trimmed().isEmpty()) {
        // A line indented less than the innermost item's content column
        // has left that item (blank lines do not — a list item may span
        // them). Then a marker line opens the next container. At top level
        // the allowance is CommonMark's plain 3 spaces.
        const int ind = leadingSpaces(line);
        while (!m_listCols.isEmpty() && ind < m_listCols.last())
            m_listCols.removeLast();
        const auto lm = listMarkerRe().match(line);
        if (lm.hasMatch()) m_listCols.append(lm.capturedLength());
    }
    const int allowance =
        (m_listCols.isEmpty() ? 0 : m_listCols.last()) + 3;
    int openerRun = 0;
    const QChar opener = fenceOpenerChar(line, allowance, &openerRun);
    if (opener.isNull()) return false;
    // Only the OUTERMOST unclosed opener is ever recorded: a fence char inside
    // an open fence is body text, handled above.
    m_open          = opener;
    m_openLine      = m_lineNo;
    m_openAllowance = allowance;
    m_openRun       = openerRun;
    return true;
}

// ANTS-4598 — two passes, and the order between them is the fix. Pass 1 pairs
// runs WITHIN a line; pass 2 joins what is left over across lines.
//
// The single forward sweep this replaced paired runs in document order, so a
// run left over on one line took as its closer the OPENER of a balanced line
// further down. From there the polarity is inverted for the rest of the body:
// what the author quoted reads as prose, and what they wrote as prose reads as
// quoted. For `roadmapparse`'s mask that means a quoted trailer key downstream
// is read as a declaration, which is where the defect was measured.
//
// Pairing within a line first is what separates the two shapes the sweep could
// not tell apart. A hard-wrapped span leaves a leftover run on BOTH lines and
// still joins in pass 2; a line that balances on its own keeps its runs and has
// none to donate. Measured 2026-08-20 over the machine-global store's 4291
// bodies: four bullets parse differently, all four toward the declaration their
// author wrote, and none loses a value.
//
// This is not CommonMark § 6.1's order, which pairs left to right across the
// whole paragraph. The primitive is a MASK — it decides where a span is, to
// keep a quotation from being read as a declaration — and on ambiguous input
// (`` `a `b` c` ``) CommonMark's answer and this one are equally arbitrary.
// The 409 legitimate wrapped spans in that corpus are the case worth keeping,
// and pass 2 keeps them.
QVector<CodeSpan> codeSpans(const QStringList &lines,
                            const QVector<bool> &fence) {
    QVector<CodeSpan> out;
    // A boundary is a fenced or blank line. `nextBoundary[l]` is the first
    // boundary at or after line `l` (lines.size() when none), computed once so
    // pass 2 tests a candidate without re-scanning the lines (ANTS-6634).
    QVector<int> nextBoundary(lines.size() + 1, int(lines.size()));
    for (int li = int(lines.size()) - 1; li >= 0; --li)
        nextBoundary[li] = (fence.value(li) || lines.at(li).trimmed().isEmpty())
                               ? li : nextBoundary[li + 1];
    const auto isBoundary = [&](int li) { return nextBoundary[li] == li; };

    // Every backtick run outside a boundary line, in document order.
    struct Run { int line, col, len; bool used; };
    QVector<Run> runs;
    for (int li = 0; li < lines.size(); ++li) {
        if (isBoundary(li)) continue;
        const QString &s = lines.at(li);
        int i = 0;
        while (i < s.size()) {
            if (s.at(i) != QLatin1Char('`')) { ++i; continue; }
            const int start = i;
            int len = 0;
            while (i < s.size() && s.at(i) == QLatin1Char('`')) { ++i; ++len; }
            runs.append({li, start, len, false});
        }
    }

    // Pairing (a, b) also consumes every run BETWEEN them: those runs are span
    // CONTENT, not delimiters, so a ``` quoted inside a `…` span can never
    // open one of its own. The sweep got this by resuming at the closing run;
    // with the runs collected up front it has to be said, and a draft that did
    // not say it lost the trailers of two bullets quoting a fence pattern.
    const auto pair = [&](int a, int b) {
        for (int k = a; k <= b; ++k) runs[k].used = true;
        out.append({runs[a].line, runs[a].col + runs[a].len,
                    runs[b].line, runs[b].col, runs[a].len});
    };

    // Pass 1 — within one line. `a = b` resumes past the closer, as the sweep
    // did, so the next opener is looked for outside the span just closed.
    for (int a = 0; a < runs.size(); ++a) {
        if (runs.at(a).used) continue;
        int b = a + 1;
        while (b < runs.size() && runs.at(b).line == runs.at(a).line) {
            if (!runs.at(b).used && runs.at(b).len == runs.at(a).len) break;
            ++b;
        }
        if (b >= runs.size() || runs.at(b).line != runs.at(a).line) continue;
        pair(a, b);
        a = b;
    }

    // Pass 2 — join the leftovers across lines. CommonMark § 6.1's newline
    // allowance, kept: a span may cross a line break but never a blank or a
    // fenced line, so the search stops at the first boundary rather than
    // skipping it. A run that finds no partner here is literal text and opens
    // nothing — which is what makes one stray backtick harmless.
    //
    // ANTS-6988 — the closer is the first run pass 1 left, of the same length,
    // on a later line. Those runs are indexed by length, so an opener no
    // longer walks every run up to the boundary (quadratic when a block holds
    // many unpaired runs of mixed length). A pairing consumes every run up to
    // its closer and `a` only moves forward, so a candidate past `a` is still
    // unused, and each length's cursor only moves forward.
    QHash<int, QVector<int>> leftByLen;
    for (int k = 0; k < runs.size(); ++k)
        if (!runs.at(k).used) leftByLen[runs.at(k).len].append(k);
    QHash<int, int> cursor;
    for (int a = 0; a < runs.size(); ++a) {
        if (runs.at(a).used) continue;
        const QVector<int> &cands = *leftByLen.constFind(runs.at(a).len);
        int &c = cursor[runs.at(a).len];
        while (c < cands.size() && runs.at(cands.at(c)).line <= runs.at(a).line) ++c;
        if (c == cands.size()) continue;
        const int b = cands.at(c);
        if (runs.at(b).line < nextBoundary[runs.at(a).line + 1]) pair(a, b);
    }

    // Pass 2 appends out of order; consumers read spans in document order.
    std::sort(out.begin(), out.end(), [](const CodeSpan &x, const CodeSpan &y) {
        return x.startLine != y.startLine ? x.startLine < y.startLine
                                          : x.startCol < y.startCol;
    });
    return out;
}

namespace {

// ANTS-3659 § 2.1. Anchored at both ends, so the marker must be alone on its
// line: a marker sharing a line with prose would leave "is the prose before it
// inside or outside?" with no non-arbitrary answer. The indent is space-only
// for fenceRe's reason (ANTS-3598) — a `\s` class admits `\r`, and a stray
// carriage return would then open a region.
const QRegularExpression &exampleMarkerRe() {
    static const QRegularExpression re(QStringLiteral(
        "^ {0,3}<!--[ \\t]*doc-examples:[ \\t]*(begin|end)[ \\t]*-->[ \\t]*$"));
    return re;
}

}  // namespace

QVector<bool> exampleMask(const QStringList &lines, const QVector<bool> &fence,
                          int *unterminatedOpenerLine) {
    Q_ASSERT(fence.size() == lines.size());

    QVector<bool> mask(lines.size(), false);
    int           open = -1;   // 0-based line of the FIRST unclosed begin, or -1

    const auto fill = [&mask](int from, int to) {
        for (int i = from; i <= to; ++i) mask[i] = true;
    };

    for (int li = 0; li < lines.size(); ++li) {
        if (fence.value(li)) continue;          // fenced ⇒ sample text, not syntax
        const QString &line = lines.at(li);
        // Prefilter: the marker-free document is the common case and an anchored
        // regex per line is this primitive's whole cost. Not a contract — the
        // regex alone is authoritative.
        if (!line.contains(QLatin1String("<!--"))) continue;
        const QRegularExpressionMatch m = exampleMarkerRe().match(line);
        if (!m.hasMatch()) continue;

        if (m.capturedView(1) == QLatin1String("begin")) {
            if (open < 0) open = li;            // no nesting: keep the FIRST opener
        } else if (open >= 0) {
            fill(open, li);
            open = -1;
        }
        // An `end` with no open region is ignored, and its line is not masked.
    }

    // Unterminated: mask to the end of the INPUT, matching fenceMask's
    // CommonMark leniency. For a truncated scan that is the prefix, not the
    // document — see the header.
    if (open >= 0) fill(open, lines.size() - 1);
    if (unterminatedOpenerLine) *unterminatedOpenerLine = open < 0 ? -1 : open + 1;
    return mask;
}

AtxHeading atxHeading(const QString &line) {
    int i = 0;
    while (i < 3 && i < line.size() && line.at(i) == QLatin1Char(' ')) ++i;
    int level = 0;
    while (i + level < line.size() && line.at(i + level) == QLatin1Char('#')) ++level;
    const int after = i + level;
    if (level < 1 || level > 6 ||
        (after < line.size() && line.at(after) != QLatin1Char(' ') &&
         line.at(after) != QLatin1Char('\t')))
        return {};
    QString text = line.mid(after).trimmed();
    int end = text.size();
    while (end > 0 && text.at(end - 1) == QLatin1Char('#')) --end;
    if (end == 0 || text.at(end - 1) == QLatin1Char(' ') || text.at(end - 1) == QLatin1Char('\t'))
        text = text.left(end).trimmed();
    return {level, text};
}

QString headingSlug(const QString &text) {
    QString out;
    out.reserve(text.size());
    bool pendingDash = false;
    for (const QChar c : text) {
        if (c.isLetterOrNumber()) {
            if (pendingDash && !out.isEmpty()) out.append(QLatin1Char('-'));
            pendingDash = false;
            out.append(c.toLower());
        } else {
            pendingDash = true;
        }
    }
    return out;
}

QString stripBlockquote(const QString &trimmedLine, int *depth) {
    int d = 0;
    int i = 0;
    while (i < trimmedLine.size()) {
        int j = i;
        int spaces = 0;
        while (j < trimmedLine.size() && spaces < 3 &&
               trimmedLine.at(j) == QLatin1Char(' ')) { ++j; ++spaces; }
        if (j >= trimmedLine.size() || trimmedLine.at(j) != QLatin1Char('>')) break;
        ++d;
        i = j + 1;
        // CommonMark § 5.1: one space after the marker is part of the marker.
        if (i < trimmedLine.size() && trimmedLine.at(i) == QLatin1Char(' ')) ++i;
    }
    if (depth) *depth = d;
    return d > 0 ? trimmedLine.mid(i) : trimmedLine;
}

QVector<Heading> headings(const QStringList &lines) {
    HeadingScanner scan;
    for (const QString &line : lines) scan.feed(line);
    return scan.finish();
}

void HeadingScanner::feed(const QString &line) {
    ++m_lineNo;
    if (m_fence.feed(line)) return;   // opener, closer and body are all masked
    // ANTS-4520 — a blockquoted heading is a heading. The fence mask above
    // still wins, so `> ## x` inside a fenced block stays sample text. The
    // line is not trimmed first: atxHeading reads a four-space indent as code.
    int quoteDepth = 0;
    const AtxHeading h = atxHeading(stripBlockquote(line, &quoteDepth));
    if (h.level == 0) return;
    m_out.push_back({m_lineNo, h.level, h.text, headingSlug(h.text), 0, quoteDepth});
}

QVector<Heading> HeadingScanner::finish() {
    // The spans: a section ends at the line before the next heading that
    // TERMINATES it, else at the last input line. A heading terminates an
    // earlier one when it is less deeply quoted (leaving the quote ends the
    // quoted section — ANTS-4520), or equally quoted at the same or a higher
    // level (the original rule, which is what depth 0 to depth 0 reduces
    // to). A MORE deeply quoted heading is nested inside.
    for (int i = 0; i < m_out.size(); ++i) {
        m_out[i].endLine = m_lineNo;
        for (int j = i + 1; j < m_out.size(); ++j) {
            const bool terminates =
                m_out[j].quoteDepth < m_out[i].quoteDepth ||
                (m_out[j].quoteDepth == m_out[i].quoteDepth && m_out[j].level <= m_out[i].level);
            if (terminates) { m_out[i].endLine = m_out[j].line - 1; break; }
        }
    }
    return m_out;
}

QStringList tableCells(const QString &line) {
    QString s = line.trimmed();
    if (s.startsWith(QLatin1Char('|'))) s = s.mid(1);
    if (s.endsWith(QLatin1Char('|')) &&
        !s.endsWith(QLatin1String("\\|")))
        s.chop(1);

    QStringList cells;
    QString cur;
    for (int i = 0; i < s.size(); ++i) {
        const QChar c = s.at(i);
        if (c == QLatin1Char('\\') && i + 1 < s.size() &&
            s.at(i + 1) == QLatin1Char('|')) {
            cur += QLatin1String("\\|");
            ++i;
        } else if (c == QLatin1Char('|')) {
            cells.append(cur.trimmed());
            cur.clear();
        } else {
            cur += c;
        }
    }
    cells.append(cur.trimmed());
    return cells;
}

QVector<QPair<int, int>> tableCellSpans(const QString &line) {
    QVector<QPair<int, int>> cells;
    int start = -1;                       // set by the first unescaped pipe
    for (int i = 0; i < line.size(); ++i) {
        if (line.at(i) == QLatin1Char('\\') && i + 1 < line.size() &&
            line.at(i + 1) == QLatin1Char('|')) { ++i; continue; }   // as tableCells
        if (line.at(i) != QLatin1Char('|')) continue;
        if (start >= 0) cells.append({start, i});
        start = i + 1;
    }
    // GFM lets a row omit its trailing pipe; that tail is still a cell.
    if (start >= 0 && start < line.size() &&
        !line.mid(start).trimmed().isEmpty())
        cells.append({start, line.size()});
    return cells;
}

bool isTableDelimiterRow(const QString &line) {
    static const QRegularExpression re(
        QStringLiteral(R"(^\|?[\s:|-]*-[\s:|-]*\|?$)"));
    const QString s = line.trimmed();
    return s.startsWith(QLatin1Char('|')) && s.size() > 1 &&
           re.match(s).hasMatch();
}

bool isTableRow(const QString &line) {
    const QString t = line.trimmed();
    return t.size() >= 2 && t.startsWith(QLatin1Char('|'));
}

bool endsQuoteBlock(const QString &line, bool fenced) {
    return fenced || line.trimmed().isEmpty() || isTableRow(line);
}

QVector<QuoteSpan> quoteSpans(QStringView text) {
    QVector<QuoteSpan> out;
    for (qsizetype i = 0; i < text.size(); ++i) {
        QChar closer;
        if (text.at(i) == u'"') closer = u'"';
        else if (text.at(i) == u'“') closer = u'”';
        else continue;                              // a `”` never opens
        const qsizetype j = text.indexOf(closer, i + 1);
        if (j < 0) continue;                        // unclosed: prose
        out.append({i, j});
        i = j;
    }
    return out;
}

// ANTS-4706 — blockquote markers fold with the whitespace they sit in.
//
// A quotation spanning several lines of a `> ` block matched nothing and came
// back `not_found` against a document that contains it verbatim, with the
// markers embedded in the reported text: "...theta iota > kappa lambda...".
// That is the actionable status, so its natural repair is to edit a passage
// that was already correct. A blockquote is how this corpus quotes another
// document at length, so the shape is common.
//
// Stripped per LINE and before simplifying, because that is the only place the
// marker is unambiguous: a leading `>` in markdown IS a blockquote, while a
// `>` mid-line is prose. Repeated for nesting. doc_citations folds both sides
// of its comparison and the text it reports through this one function.
//
// Not stripBlockquote: that one reads a heading line, so it keeps CommonMark's
// limit of three leading spaces and eats one space after each marker. This one
// feeds a whitespace-folding comparison, so it takes any run of spaces or tabs
// before a marker and leaves the spacing to simplified().
static QString stripBlockquoteMarkers(QStringView in) {
    if (!in.contains(u'>')) return in.toString();   // the common case, untouched
    QStringList out;
    for (QStringView v : in.split(u'\n')) {
        while (true) {
            QStringView t = v;
            while (!t.isEmpty() && (t.front() == u' ' || t.front() == u'\t'))
                t = t.sliced(1);
            if (t.isEmpty() || t.front() != u'>') break;
            v = t.sliced(1);
        }
        out.append(v.toString());
    }
    return out.join(QLatin1Char('\n'));
}

QString foldQuotedText(QStringView text) {
    static const QRegularExpression ws(QStringLiteral("\\s+"));
    return stripBlockquoteMarkers(text).simplified()
        .replace(ws, QStringLiteral(" "));
}

bool attributesQuotation(QString between) {
    static const QRegularExpression punct(QStringLiteral("[\\s:,()\u2014\u2013-]+"));
    between.replace(punct, QStringLiteral(" "));
    between = between.trimmed().toLower();
    static const QSet<QString> kLinks = {
        QStringLiteral("says"), QStringLiteral("said"), QStringLiteral("reads"),
        QStringLiteral("states"), QStringLiteral("holds"), QStringLiteral("has"),
        QStringLiteral("contains"), QStringLiteral("quotes"), QStringLiteral("writes"),
        QStringLiteral("prints"), QStringLiteral("emits"), QStringLiteral("in"),
        QStringLiteral("from")};
    return between.isEmpty() || kLinks.contains(between);
}

}  // namespace MarkdownScan
