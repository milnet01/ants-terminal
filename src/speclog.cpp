// ANTS-1963 — implementation of the spec_log pure transforms.
// See speclog.h + docs/specs/ANTS-1963-spec-log-mcp-tool-write.md.

#include "speclog.h"

#include "markdownscan.h"
// ANTS-3785 — the header-field extent rule lives in SpecParse so the reader
// and this writer share one definition of where a field ends.
#include "specparse.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSet>
#include <QStringList>

namespace SpecLog {

namespace {

EditResult fail(const QString &code, const QString &error) {
    EditResult r;
    r.ok = false;
    r.code = code;
    r.error = error;
    return r;
}

// ANTS-6652 — the Status value, a loop label and a loop body are each written
// as one line; a line break in one would write lines the caller never meant,
// a heading or a bullet among them. Empty when `value` holds none.
QString lineBreakError(const QString &arg, const QString &value) {
    if (!value.contains(QLatin1Char('\n')) && !value.contains(QLatin1Char('\r')))
        return {};
    return QStringLiteral("spec_log: `%1` holds a line break, and it is written "
                          "as one line. Nothing was written.").arg(arg);
}

// A `## ` section boundary: exactly two hashes + space (`### `+ never
// ends a `## ` section).
bool isLevel2Heading(const QString &line) {
    return line.startsWith(QStringLiteral("## ")) &&
           !line.startsWith(QStringLiteral("### "));
}

// The 0-based index of every `## ` heading outside a fenced block, in order.
// The one fence-aware walk behind every section finder in this file, so a
// fence-rule fix reaches all of them. fenceMask follows list items
// (ANTS-3638) and closes a fence by CommonMark § 4.5 (ANTS-4820).
QVector<int> level2Headings(const QStringList &lines) {
    const QVector<bool> fence = MarkdownScan::fenceMask(lines);
    QVector<int> out;
    for (int i = 0; i < lines.size(); ++i) {
        if (!fence.at(i) && isLevel2Heading(lines.at(i))) out.append(i);
    }
    return out;
}

// The FIRST `## ` heading whose text contains `keyword` (case-insensitive
// substring), or -1 when none.
int findSectionHeading(const QStringList &lines, const QString &keyword) {
    for (int i : level2Headings(lines)) {
        if (lines.at(i).contains(keyword, Qt::CaseInsensitive)) return i;
    }
    return -1;
}

// ANTS-6755 — the one `## Loop log` heading, optionally numbered
// (`## 8. Loop log`), case-insensitive; -1 when there is none, and -1 with
// *several set when there are more (ANTS-7255).
int findPlainLoopLogHeading(const QStringList &lines, bool *several) {
    static const QRegularExpression re(
        QStringLiteral(R"(^##\s+(?:\d+(?:\.\d+)*\.?\s+)?loop log\s*$)"),
        QRegularExpression::CaseInsensitiveOption);
    int found = -1;
    for (int i : level2Headings(lines)) {
        if (!re.match(lines.at(i)).hasMatch()) continue;
        if (found >= 0) { *several = true; return -1; }
        found = i;
    }
    return found;
}

// ANTS-3651 — how MANY level-2 headings carry the keyword. A file that
// already holds two is ambiguous, and appending to the first silently deepens
// a structural defect its author has not noticed. Counting is the cheapest way
// for the caller to tell "found it" from "found several".
int countSectionHeadings(const QStringList &lines, const QString &keyword) {
    int n = 0;
    for (int i : level2Headings(lines)) {
        if (lines.at(i).contains(keyword, Qt::CaseInsensitive)) ++n;
    }
    return n;
}

// ANTS-7255 — the loop log's heading, for appendLoop and loopLogPointer
// alike: the "Cold-eyes loop log" heading, else a plain `## Loop log`. -1
// when there is none; -1 with *several set when either kind repeats, which
// is ambiguous (ANTS-3651).
int findLoopLogHeading(const QStringList &lines, bool *several) {
    *several = false;
    const QString cold = QStringLiteral("Cold-eyes loop log");
    const int nCold = countSectionHeadings(lines, cold);
    if (nCold > 1) { *several = true; return -1; }
    if (nCold == 1) return findSectionHeading(lines, cold);
    return findPlainLoopLogHeading(lines, several);
}

// ANTS-7255 — the row shapes a loop log holds. appendBulletRow writes by
// them and loopLogPointer reads by them, so the two agree on what a row is.
bool isBulletRow(const QString &line) { return line.startsWith(QStringLiteral("- **")); }
bool isHeadingRow(const QString &line) { return line.startsWith(QStringLiteral("### ")); }
bool isParagraphRow(const QString &line) {
    static const QRegularExpression re(QStringLiteral("^\\*\\*[^*]+\\*\\* — "));
    return re.match(line).hasMatch();
}
bool isLoopLogRow(const QString &line) {
    return line.trimmed().startsWith(QLatin1Char('|')) || isBulletRow(line) ||
           isHeadingRow(line) || isParagraphRow(line);
}

// The end of the section headed at `hdrIdx`: the index of the next `## `
// heading, or lines.size() at EOF.
int sectionEnd(const QStringList &lines, int hdrIdx) {
    for (int i : level2Headings(lines)) {
        if (i > hdrIdx) return i;
    }
    return lines.size();
}

// Split into lines for editing; remember whether the source ended in a
// trailing newline so we can restore it exactly (byte-fidelity outside
// the edit).
QStringList toLines(const QString &content, bool &endedWithNewline) {
    endedWithNewline = content.endsWith(QLatin1Char('\n'));
    QString body = content;
    if (endedWithNewline) body.chop(1);  // drop the single trailing \n
    return body.split(QLatin1Char('\n'));
}

// The inverse of toLines: rejoin, restoring the trailing newline.
QString fromLines(const QStringList &lines, bool endedWithNewline) {
    QString content = lines.join(QLatin1Char('\n'));
    if (endedWithNewline) content += QLatin1Char('\n');
    return content;
}

// Insert `bullet` (one or more rendered lines, no trailing newline) at
// the end of the section that starts at `hdrIdx`, i.e. after the section's
// last non-blank content line and before the next `## ` boundary, or
// before line `end` when the caller knows where the section ends.
// Returns {newContent, 1-based-line-of-bullet}.
struct InsertResult { QString content; int line = -1; };

InsertResult insertAtSectionEnd(QStringList lines, int hdrIdx,
                                const QString &bullet,
                                bool fileEndedWithNewline, int end = -1) {
    if (end < 0) end = sectionEnd(lines, hdrIdx);
    // Walk back from `end` to find the last non-blank content line of the
    // section; insert immediately after it.
    int insertAfter = hdrIdx;  // at minimum, after the heading
    for (int i = end - 1; i > hdrIdx; --i) {
        if (!lines.at(i).trimmed().isEmpty()) { insertAfter = i; break; }
    }
    // Insert position is insertAfter+1 (a new line entry).
    const int pos = insertAfter + 1;
    lines.insert(pos, bullet);
    InsertResult r;
    r.line = pos + 1;  // 1-based
    r.content = fromLines(lines, fileEndedWithNewline);
    return r;
}

// ANTS-5690 — `lines` with the header fields a spec writes as list items
// (`- **Status:** …`) or in a quote turned plain, one line for one line, so
// SpecParse's rules read them. Any other list item becomes blank: it ends a
// field's value.
QStringList plainHeaderView(const QStringList &lines) {
    static const QRegularExpression quoteRe(QStringLiteral(R"(^>[ \t]?)"));
    static const QRegularExpression fieldItemRe(
        QStringLiteral(R"(^[-*+][ \t]+(?=\*\*[^*:]+:\*\*))"));
    static const QRegularExpression itemRe(QStringLiteral(R"(^[ \t]*[-*+][ \t])"));
    const QVector<bool> fence = MarkdownScan::fenceMask(lines);
    QStringList out = lines;
    for (int i = 0; i < out.size(); ++i) {
        if (fence.at(i)) continue;
        out[i].remove(quoteRe);
        if (fieldItemRe.match(out.at(i)).hasMatch()) out[i].remove(fieldItemRe);
        else if (itemRe.match(out.at(i)).hasMatch()) out[i].clear();
    }
    return out;
}

// The Status field: a plain one first, else a list-item or quoted one.
SpecParse::FieldExtent findStatus(const QStringList &lines) {
    const QString name = QStringLiteral("Status");
    const SpecParse::FieldExtent plain = SpecParse::headerField(lines, name);
    return plain.found() ? plain
                         : SpecParse::headerField(plainHeaderView(lines), name);
}

// Adds `**Status:** text` to a spec that has no Status: after the header's
// first run of fields, in their form, else under the `# ` title. Returns its
// 0-based line, or -1 when the header has neither. Where the run's last field
// owns a list or a fence, the Status goes above that field: after it, the block
// would read as the Status's own value and the next set_status would delete it.
int insertStatus(QStringList &lines, const QString &text) {
    static const QRegularExpression fieldRe(QStringLiteral(R"(^\*\*[^*:]+:\*\*)"));
    static const QRegularExpression titleRe(QStringLiteral(R"(^#\s)"));
    static const QRegularExpression itemRe(
        QStringLiteral(R"(^(?:>[ \t]?)?([ \t]*)(?:[-*+]|\d+[.)])[ \t])"));
    const QVector<bool> fence = MarkdownScan::fenceMask(lines);
    const QStringList view = plainHeaderView(lines);
    const auto isField = [&](int i) {
        return !fence.at(i) && fieldRe.match(view.at(i)).hasMatch();
    };
    int title = -1;
    for (int i = 0; i < lines.size(); ++i) {
        if (fence.at(i)) continue;
        if (SpecParse::isHeaderBlockEnd(lines.at(i))) break;
        if (title < 0 && titleRe.match(lines.at(i)).hasMatch()) title = i;
        if (!isField(i)) continue;
        const QString prefix =
            lines.at(i).left(lines.at(i).indexOf(QStringLiteral("**")));
        // Among fields that are list items themselves, only an indented item
        // belongs to one.
        const bool fieldsAreItems = itemRe.match(lines.at(i)).hasMatch();
        const auto isBlock = [&](int k) {
            const auto item = itemRe.match(lines.at(k));
            return fence.at(k)
                   || (item.hasMatch()
                       && !(fieldsAreItems && item.captured(1).isEmpty()));
        };
        int last = i, end = i + 1;
        for (; end < lines.size() && !isBlock(end)
               && (isField(end) || !SpecParse::endsFieldValue(view.at(end)));
             ++end)
            if (isField(end)) last = end;
        // The block may follow a blank line when the text before it ends "…:".
        const QString tail = view.at(end - 1).trimmed();
        int next = end;
        if (tail.endsWith(QLatin1Char(':')) || tail.endsWith(QStringLiteral(":**")))
            while (next < lines.size() && view.at(next).trimmed().isEmpty()
                   && !isBlock(next))
                ++next;
        const int at = next < lines.size() && isBlock(next) ? last : end;
        lines.insert(at, prefix + QStringLiteral("**Status:** ") + text);
        return at;
    }
    if (title < 0) return -1;
    if (title + 1 < lines.size() && !lines.at(title + 1).trimmed().isEmpty())
        lines.insert(title + 1, QString());
    lines.insert(title + 1, QStringLiteral("**Status:** ") + text);
    lines.insert(title + 1, QString());
    return title + 2;
}

// The steps setStatus and appendStatus share: refuse a line break in the
// text, find the Status field's extent (SpecParse owns it, ANTS-3785), then
// fill the result. `edit` changes `lines` and returns the 0-based line to
// report. `needs` completes "spec_log: no Status line found (...)". With
// `insertAbsent`, an absent field is added rather than refused (ANTS-5690).
// ANTS-4114 — `previousValue` is the value being replaced. These verbs impose
// no Status vocabulary (each project's standard states its own, in shapes that
// share no grammar), so the value already in the file is the one
// project-agnostic evidence of it.
template <class Edit>
EditResult editStatusField(const QString &content, const QString &text,
                           const QString &needs, bool insertAbsent, Edit edit) {
    if (const QString e = lineBreakError(QStringLiteral("status"), text);
        !e.isEmpty())
        return fail(QStringLiteral("bad_args"), e);
    bool ewn = false;
    QStringList lines = toLines(content, ewn);
    const SpecParse::FieldExtent e = findStatus(lines);
    const int line = e.found()      ? edit(lines, e)
                     : insertAbsent ? insertStatus(lines, text)
                                    : -1;
    if (line < 0)
        return fail(QStringLiteral("unrecognised_format"),
                    QStringLiteral("spec_log: no \"**Status:**\" line found (%1)")
                        .arg(needs));

    EditResult r;
    r.ok = true;
    r.previousValue = e.value;
    r.newValue = findStatus(lines).value;
    r.inserted = !e.found();
    r.content = fromLines(lines, ewn);
    r.line = line + 1;  // 1-based; the callbacks return 0-based
    return r;
}

}  // namespace

EditResult setStatus(const QString &content, const QString &newStatus,
                     bool preserveBody) {
    // ANTS-3785 — replace the field's WHOLE extent, not just its first line.
    // Rewriting only the opener left the continuations behind as an orphaned
    // paragraph while still reporting success.
    return editStatusField(
        content, newStatus,
        QStringLiteral("set_status needs one to rewrite, or a `# ` title to "
                       "add one under"),
        /*insertAbsent=*/true,
        [&](QStringList &lines, const SpecParse::FieldExtent &e) {
            // ANTS-4136 — `preserveBody` keeps the continuation lines and
            // rewrites only the opener. The reported loss was a wrapped
            // Status whose review history lived on those lines, so keeping
            // them turns the documented recovery (re-paste from
            // `previous_status`) into the default. Deliberately a LINE rule
            // rather than a prose-splitting heuristic: there is no delimiter
            // this corpus agrees on between the state word and the prose
            // after it, and guessing one would drop text on the shapes it
            // guessed wrong — the very failure being fixed.
            if (!preserveBody) {
                for (int k = e.line + e.lineCount - 1; k > e.line; --k)
                    lines.removeAt(k);
            }
            QString &opener = lines[e.line];   // ANTS-5690 — keep its `- ` or `> `
            opener.truncate(opener.indexOf(QStringLiteral("**Status:**")));
            opener += QStringLiteral("**Status:** ") + newStatus;
            return e.line;
        });
}

EditResult appendStatus(const QString &content, const QString &text) {
    // The text lands after the last continuation line, never mid-paragraph.
    return editStatusField(
        content, text, QStringLiteral("append_status needs one to extend"),
        /*insertAbsent=*/false,
        [&](QStringList &lines, const SpecParse::FieldExtent &e) {
            const int last = e.line + e.lineCount - 1;
            QString &tail = lines[last];
            while (!tail.isEmpty() && tail.back().isSpace()) tail.chop(1);
            tail += QLatin1Char(' ') + text;
            return last;
        });
}

// A `|---|---|` separator, which is what makes the block above it a HEADER
// rather than a row that happens to contain pipes. ANTS-6613 — stricter than
// MarkdownScan::isTableDelimiterRow on purpose: every cell must be non-empty
// and hold only dashes and colons, so `| --- | |` opens no loop-log table.
// Loosening it would change which tables append_loop writes into.
static bool slIsTableSeparator(const QString &line) {
    const QString t = line.trimmed();
    if (!t.startsWith(QLatin1Char('|'))) return false;
    for (const QString &c : MarkdownScan::tableCells(line)) {
        if (c.isEmpty()) return false;
        for (const QChar ch : c) {
            if (ch != QLatin1Char('-') && ch != QLatin1Char(':')) return false;
        }
    }
    return true;
}

// The leading loop NUMBER of a data row, or -1. `4-tail` and `4-merge` are
// real labels in this corpus (a row hung off loop 4 that no review produced),
// so the number is the leading digits and the suffix is ignored.
static int slRowLoopNumber(const QString &line) {
    const QStringList cells = MarkdownScan::tableCells(line);
    if (cells.isEmpty()) return -1;
    QString lead;
    for (const QChar ch : cells.first()) {
        if (ch.isDigit()) lead.append(ch);
        else if (!lead.isEmpty()) break;
    }
    bool ok = false;
    const int n = lead.toInt(&ok);
    return ok ? n : -1;
}

// ANTS-5769 — compare two bullet rows' labels (the text between `- **` and
// the next `**`): <0 when `a` is older, >0 when newer, 0 when they cannot
// say. A label's leading number (`Loop 8`, `8-fix`) wins; a date never counts
// as one. Otherwise its first YYYY-MM-DD.
static int slBulletOrder(const QString &a, const QString &b) {
    static const QRegularExpression loopRe(
        QStringLiteral("^\\s*(?:loop\\s+)?(\\d+)(?!\\d|-\\d)"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression dateRe(
        QStringLiteral("\\d{4}-\\d{2}-\\d{2}"));
    // A `### <label>` heading row (ANTS-6361) is its whole text after `### `;
    // a `**<label>** — ` paragraph row (ANTS-7022) is bolded like a bullet's.
    const auto label = [](const QString &line) {
        if (line.startsWith(QStringLiteral("### "))) return line.mid(4);
        const int from = line.startsWith(QStringLiteral("- **")) ? 4 : 2;
        const int end = line.indexOf(QStringLiteral("**"), from);
        return end < 0 ? line.mid(from) : line.mid(from, end - from);
    };
    const QString la = label(a), lb = label(b);
    const auto ma = loopRe.match(la), mb = loopRe.match(lb);
    if (ma.hasMatch() && mb.hasMatch()) {
        const int na = ma.captured(1).toInt(), nb = mb.captured(1).toInt();
        if (na != nb) return na < nb ? -1 : 1;
    }
    const auto da = dateRe.match(la), db = dateRe.match(lb);
    if (da.hasMatch() && db.hasMatch())
        return QString::compare(da.captured(), db.captured());
    return 0;
}

// The loop log is a table: insert `cells` as a row at the end the existing
// rows run towards. `headerLine`/`sepLine` are the table's header and
// separator; `loopEnd` bounds the section.
static EditResult appendTableRow(QStringList lines, int headerLine, int sepLine,
                                 int loopEnd, const QStringList &cells,
                                 bool ewn) {
    const QStringList header = MarkdownScan::tableCells(lines.at(headerLine));
    if (cells.isEmpty()) {
        EditResult r;
        r.code = QStringLiteral("format_mismatch");
        r.error = QStringLiteral(
            "spec_log: this spec's loop log is a TABLE (columns: %1), "
            "so append_loop needs `cells` — one string per column, in "
            "that order. `loop_label`/`body` render a BULLET, which "
            "would corrupt the table. Refusing rather than writing it.")
                .arg(header.join(QStringLiteral(" | ")));
        return r;
    }
    if (cells.size() != header.size()) {
        EditResult r;
        r.code = QStringLiteral("column_mismatch");
        r.error = QStringLiteral(
            "spec_log: the loop log has %1 columns (%2) but `cells` "
            "carries %3")
                .arg(header.size())
                .arg(header.join(QStringLiteral(" | ")))
                .arg(cells.size());
        return r;
    }

    // Bound the data rows below the separator. ANTS-5476 — a blank
    // line inside the log does not end it: rows after the gap with the
    // header's column count continue it, unless they open a table of
    // their own (a row followed by a separator). Stopping at the gap
    // put the new row between loop 1 and loop 2.
    int firstData = -1, lastData = -1;
    const auto isRow = [&](int i) {
        return lines.at(i).trimmed().startsWith(QLatin1Char('|'));
    };
    for (int i = sepLine + 1; i < loopEnd && i < lines.size(); ++i) {
        if (isRow(i)) {
            if (firstData < 0) firstData = i;
            lastData = i;
            continue;
        }
        if (!lines.at(i).trimmed().isEmpty()) break;   // prose ends it
        int next = i;
        while (next < loopEnd && next < lines.size() &&
               lines.at(next).trimmed().isEmpty())
            ++next;
        const bool continues =
            next < loopEnd && next < lines.size() && isRow(next) &&
            MarkdownScan::tableCells(lines.at(next)).size() == header.size() &&
            !(next + 1 < lines.size() && slIsTableSeparator(lines.at(next + 1)));
        if (!continues) break;   // the table ended
        i = next - 1;
    }

    // ANTS-4353 — INFER the direction rather than assuming it. Loop
    // logs run in opposite orders across specs in one corpus (this
    // project has both), so "append at the end" means opposite ends
    // in different files. A row at the wrong end reads as a different
    // loop's result, and a checker that only balances per-row tallies
    // passes the corruption.
    QString rowOrder = QStringLiteral("ambiguous");
    int insertAt = (lastData >= 0) ? lastData + 1 : sepLine + 1;
    if (firstData >= 0 && lastData > firstData) {
        // ANTS-6047 — the first and last rows that carry a number: a label
        // such as `impl` has none, and must not hide the others' direction.
        int a = -1, b = -1;
        for (int i = firstData; i <= lastData; ++i) {
            const int n = isRow(i) ? slRowLoopNumber(lines.at(i)) : -1;
            if (n < 0) continue;
            if (a < 0) a = n;
            b = n;
        }
        if (a >= 0 && b >= 0 && a != b) {
            if (a < b) {
                rowOrder = QStringLiteral("oldest_first");
                insertAt = lastData + 1;
            } else {
                rowOrder = QStringLiteral("newest_first");
                insertAt = firstData;
            }
        }
    }

    QStringList escaped;
    for (const QString &c : cells) {
        QString e = c;
        e.replace(QLatin1Char('|'), QStringLiteral("\\|"));
        // ANTS-7031 — a carriage return breaks the row as a line feed does.
        e.replace(QStringLiteral("\r\n"), QStringLiteral("<br>"));
        e.replace(QLatin1Char('\r'), QStringLiteral("<br>"));
        e.replace(QLatin1Char('\n'), QStringLiteral("<br>"));
        escaped.append(e);
    }
    const QString row = QStringLiteral("| ") +
                        escaped.join(QStringLiteral(" | ")) +
                        QStringLiteral(" |");
    lines.insert(insertAt, row);

    EditResult r;
    r.ok       = true;
    r.content  = fromLines(lines, ewn);
    r.line     = insertAt + 1;   // 1-based
    r.rowShape = QStringLiteral("table");
    r.rowOrder = std::move(rowOrder);
    return r;
}

// A loop-log row that is a block of its own, one blank line from its
// neighbours: a `### <label>` heading with prose under it (ANTS-6361) or a
// `**<label>** — <body>` paragraph (ANTS-7022). `row` is its lines, the
// label's line first. `firstRow` and `lastRow` are the section's first and
// last rows of that shape (headings or paragraphs); they decide the row order, as the first
// and last bullets do.
static EditResult appendBlockRow(QStringList lines, int hdr, int loopEnd,
                                 int firstRow, int lastRow,
                                 QStringList row, const QString &shape,
                                 bool ewn) {
    QString rowOrder = QStringLiteral("ambiguous");
    if (lastRow > firstRow) {
        const int c = slBulletOrder(lines.at(firstRow),
                                    lines.at(lastRow));
        if (c != 0)
            rowOrder = c < 0 ? QStringLiteral("oldest_first")
                             : QStringLiteral("newest_first");
    }
    int at;          // where the row's first line goes
    int headingAt;   // where its `### ` line lands
    if (rowOrder == QStringLiteral("newest_first")) {
        // Above the first heading, with a blank line after the row.
        at = firstRow;
        headingAt = at;
        row << QString();
    } else {
        // After the section's last non-blank line, one blank line apart.
        int last = hdr;
        for (int i = loopEnd - 1; i > hdr; --i)
            if (!lines.at(i).trimmed().isEmpty()) { last = i; break; }
        row.prepend(QString());
        at = last + 1;
        headingAt = at + 1;   // below the blank separator
    }
    for (int k = 0; k < row.size(); ++k) lines.insert(at + k, row.at(k));
    EditResult r;
    r.ok = true;
    r.content = fromLines(lines, ewn);
    r.line = headingAt + 1;   // 1-based
    r.rowShape = shape;
    r.rowOrder = std::move(rowOrder);
    return r;
}

// ANTS-7022 — where the section's last non-blank line closes a doc-examples
// region, the rows end above it, so a new row lands inside the region with
// the others. Returns that marker's index, else `end`. A closed region masks
// its `end` marker; a stray `end` is unmasked and does not count.
static int slRowsEnd(const QStringList &lines, const QVector<bool> &fence,
                     int hdr, int end) {
    static const QRegularExpression endRe(QStringLiteral(
        "^ {0,3}<!--[ \\t]*doc-examples:[ \\t]*end[ \\t]*-->[ \\t]*$"));
    int last = end - 1;
    while (last > hdr && lines.at(last).trimmed().isEmpty()) --last;
    if (last <= hdr || fence.at(last) || !endRe.match(lines.at(last)).hasMatch())
        return end;
    return MarkdownScan::exampleMask(lines, fence).at(last) ? last : end;
}

// The loop log is not a table: its rows are `- **<label>** — <body>` bullets,
// or `### <label>` headings (appendBlockRow). Insert the new row at the end
// the existing rows run towards. `fence` is the file's fence mask.
static EditResult appendBulletRow(QStringList lines, int hdr, int loopEnd,
                                  const QVector<bool> &fence,
                                  const QString &label, const QString &body,
                                  const QStringList &cells,
                                  const QString &bullet, bool ewn) {
    // ANTS-4886 — `cells` is the caller asserting a TABLE. This section is
    // bullet-shaped, so rendering the bullet would drop every cell and
    // report success: the reported live call lost ~3.5 KB of composed prose
    // behind bytes_written:36, with ok:true and no other signal.
    if (!cells.isEmpty())
        return fail(QStringLiteral("bad_args"),
                    QStringLiteral(
                        "spec_log: `cells` was supplied but this file's "
                        "loop log is bullet-shaped, so the cells cannot be "
                        "rendered — pass `label` and `body` for a bullet "
                        "log, or convert the section to a table first. "
                        "Nothing was written."));

    // ANTS-6361 — a log whose latest row is a `### <label>` heading takes a
    // heading row. A bullet there was glued to the last heading's prose, in
    // a layout no other row used. ANTS-7022 — likewise a log of
    // `**<label>** — <body>` paragraphs takes a paragraph row.
    // ANTS-7891 — a bullet directly under a paragraph row, with no blank
    // line between, is that row's finding, not a row.
    int firstHeading = -1, lastHeading = -1, lastBullet = -1;
    int firstPara = -1, lastPara = -1;
    bool inPara = false;
    for (int i = hdr + 1; i < loopEnd; ++i) {
        if (lines.at(i).trimmed().isEmpty()) inPara = false;
        if (fence.at(i)) continue;
        if (isHeadingRow(lines.at(i))) {
            if (firstHeading < 0) firstHeading = i;
            lastHeading = i;
            inPara = false;
        } else if (isBulletRow(lines.at(i))) {
            if (!inPara) lastBullet = i;
        } else if (isParagraphRow(lines.at(i))) {
            if (firstPara < 0) firstPara = i;
            lastPara = i;
            inPara = true;
        }
    }
    const bool headingRows = lastHeading > lastBullet;
    if (headingRows || lastPara > lastBullet) {
        if (label.trimmed().isEmpty())
            return fail(QStringLiteral("bad_args"),
                        QStringLiteral(
                            "spec_log: this loop log's rows are %1, so "
                            "append_loop needs `label`. Nothing was written.")
                            .arg(headingRows
                                     ? QStringLiteral("`### <label>` headings")
                                     : QStringLiteral("`**<label>** — ` "
                                                      "paragraphs")));
        if (!headingRows)
            return appendBlockRow(
                std::move(lines), hdr, loopEnd, firstPara, lastPara,
                {QStringLiteral("**") + label + QStringLiteral("** — ") + body},
                QStringLiteral("paragraph"), ewn);
        QStringList row{QStringLiteral("### ") + label};
        if (!body.trimmed().isEmpty()) row << QString() << body;
        return appendBlockRow(std::move(lines), hdr, loopEnd, firstHeading,
                              lastHeading, row, QStringLiteral("heading"), ewn);
    }

    if (label.trimmed().isEmpty() && body.trimmed().isEmpty())
        return fail(QStringLiteral("bad_args"),
                    QStringLiteral(
                        "spec_log: a bullet row needs `label` or `body`; "
                        "both are empty, which renders the empty row "
                        "`- **` `** — `. Nothing was written."));

    // ANTS-5769 — a bullet log runs in either direction too, so infer it
    // as the table arm does. The first and last rows decide: by loop
    // number where both labels lead with one, else by date.
    int firstRow = -1, lastRow = -1;
    for (int i = hdr + 1; i < loopEnd; ++i) {
        if (fence.at(i) || !isBulletRow(lines.at(i)))
            continue;
        if (firstRow < 0) firstRow = i;
        lastRow = i;
    }
    QString rowOrder = QStringLiteral("ambiguous");
    if (firstRow >= 0 && lastRow > firstRow) {
        const int c = slBulletOrder(lines.at(firstRow), lines.at(lastRow));
        if (c != 0)
            rowOrder = c < 0 ? QStringLiteral("oldest_first")
                             : QStringLiteral("newest_first");
    }
    if (rowOrder == QStringLiteral("newest_first")) {
        lines.insert(firstRow, bullet);
        EditResult r;
        r.ok = true;
        r.content = fromLines(lines, ewn);
        r.line = firstRow + 1;   // 1-based
        r.rowShape = QStringLiteral("bullet");
        r.rowOrder = std::move(rowOrder);
        return r;
    }

    const auto ins = insertAtSectionEnd(lines, hdr, bullet, ewn, loopEnd);
    EditResult r;
    r.ok = true;
    r.content = ins.content;
    r.line = ins.line;
    r.rowShape = QStringLiteral("bullet");
    r.rowOrder = std::move(rowOrder);
    return r;
}

// The file has no loop log heading.
static EditResult createLoopLog(QStringList lines, const QString &label,
                                const QString &body, const QStringList &cells,
                                const QString &bullet, bool ewn) {
    // ANTS-4886 — creating the heading is right for a spec that has no loop
    // log yet, and wrong for one whose log is simply under a heading this
    // verb does not recognise. A markdown table it did not select separates
    // the two: the log is there, so a second one must not be opened below it.
    // Emitting the heading anyway is what made the failure self-perpetuating —
    // the next call took the table arm and wrote into the one-bullet section
    // beneath the real table, leaving the file with two logs.
    // ANTS-6652 — a table inside a fenced example is not a log.
    const QVector<bool> fence = MarkdownScan::fenceMask(lines);
    for (int i = 0; i < lines.size(); ++i) {
        if (fence.at(i) || !lines.at(i).trimmed().startsWith(QLatin1Char('|')))
            continue;
        return fail(QStringLiteral("unrecognised_format"),
                    QStringLiteral(
                        "spec_log: no \"## Cold-eyes loop log\" heading, but "
                        "this file holds a markdown table — append_loop will "
                        "not open a second log beneath it. Add the heading "
                        "above the existing table and retry. Nothing was "
                        "written."));
    }
    if (!cells.isEmpty())
        return fail(QStringLiteral("bad_args"),
                    QStringLiteral(
                        "spec_log: `cells` was supplied but this file has no "
                        "loop log to infer columns from, and a new section is "
                        "written bullet-shaped — pass `label` and `body`. "
                        "Nothing was written."));
    if (label.trimmed().isEmpty() && body.trimmed().isEmpty())
        return fail(QStringLiteral("bad_args"),
                    QStringLiteral(
                        "spec_log: a bullet row needs `label` or `body`; both "
                        "are empty. Nothing was written."));

    // No section and no table — append a new `## Cold-eyes loop log` heading +
    // the bullet at EOF (repaired, not refused). `line` is the bullet line.
    // Ensure a blank-line separator before the new heading.
    if (!lines.isEmpty() && !lines.last().trimmed().isEmpty())
        lines.append(QString());
    lines.append(QStringLiteral("## Cold-eyes loop log"));
    lines.append(QString());
    lines.append(bullet);
    EditResult r;
    r.ok = true;
    r.content = fromLines(lines, ewn);
    r.line = lines.size();  // bullet is the last line
    r.rowShape = QStringLiteral("bullet");
    return r;
}

EditResult appendLoop(const QString &content, const QString &label,
                      const QString &body, const QStringList &cells) {
    for (const QString &e : {lineBreakError(QStringLiteral("label"), label),
                             lineBreakError(QStringLiteral("body"), body)})
        if (!e.isEmpty()) return fail(QStringLiteral("bad_args"), e);
    bool ewn = false;
    QStringList lines = toLines(content, ewn);
    const QString bullet = QStringLiteral("- **") + label +
                           QStringLiteral("** — ") + body;

    // ANTS-3651 — refuse an ambiguous file rather than guessing at it. Two
    // loop-log sections means an earlier write already went wrong (that is
    // how ANTS-3636 ended up with loops ordered 1-6, 8, 9, then 7 under a
    // duplicate heading), and appending to whichever comes first buries the
    // problem one row deeper. The author has to see it to repair it.
    bool several = false;
    const int hdr = findLoopLogHeading(lines, &several);
    if (several) {
        return fail(QStringLiteral("unrecognised_format"),
                    QStringLiteral(
                        "spec_log: this file holds more than one loop log "
                        "section (\"## Cold-eyes loop log\" or \"## Loop "
                        "log\"), so append_loop cannot tell which one the row "
                        "belongs in. Merge them into a single section "
                        "(keeping the loops in order) and retry — appending to "
                        "one of them would leave the log split and out of "
                        "order."));
    }
    if (hdr < 0) return createLoopLog(std::move(lines), label, body, cells, bullet, ewn);

    // ANTS-4364 — does this section hold a TABLE? The shipped spec
    // skeleton's loop log is one, while this verb only ever wrote a
    // bullet — so on a conforming spec the verb was unusable, and
    // `review-contract` tells sessions outright not to reach for it.
    // That is self-reinforcing: a verb the governing skill says to avoid
    // gets no usage, so the mismatch never becomes pressure to fix.
    // ANTS-5100 — fence-aware, like findSectionHeading: a `## ` line or
    // a `|` row inside a fenced example is not the section's end or its
    // table.
    const QVector<bool> fence = MarkdownScan::fenceMask(lines);
    const int loopEnd = slRowsEnd(lines, fence, hdr, sectionEnd(lines, hdr));
    // ANTS-6380 — a log split when its columns changed holds two tables that
    // open with the same first column; rows go in the last of them, the live
    // one. A table opening with another column is not the loop log (ANTS-5476).
    int headerLine = -1, sepLine = -1;
    QString firstColumn;
    for (int i = hdr + 1; i + 1 < loopEnd && i + 1 < lines.size(); ++i) {
        if (fence.at(i)) continue;
        if (!lines.at(i).trimmed().startsWith(QLatin1Char('|')) ||
            !slIsTableSeparator(lines.at(i + 1)))
            continue;
        const QStringList header = MarkdownScan::tableCells(lines.at(i));
        const QString column = header.isEmpty() ? QString() : header.first();
        if (headerLine < 0) {
            firstColumn = column;
        } else if (column.compare(firstColumn, Qt::CaseInsensitive) != 0) {
            continue;
        }
        headerLine = i;
        sepLine    = i + 1;
    }

    if (headerLine >= 0)
        return appendTableRow(std::move(lines), headerLine, sepLine, loopEnd, cells, ewn);
    return appendBulletRow(std::move(lines), hdr, loopEnd, fence, label, body, cells,
                           bullet, ewn);
}

LoopLogRefs loopLogRefs(const QString &text) {
    static const QRegularExpression linkRe(
        QStringLiteral(R"(\[[^\]]*\]\(([^)\s]+)\))"));
    static const QRegularExpression codeRe(QStringLiteral("`([^`\\s]+)`"));
    const auto targets = [&text](const QRegularExpression &re, QLatin1String ending) {
        QStringList out;
        auto it = re.globalMatch(text);
        while (it.hasNext()) {
            const QString t =
                it.next().captured(1).section(QLatin1Char('#'), 0, 0);
            if (t.endsWith(ending) && !t.startsWith(QLatin1Char('/')) &&
                !t.startsWith(QLatin1Char('~')) && !t.contains(QStringLiteral("://")))
                out.append(t);
        }
        out.removeDuplicates();
        return out;
    };
    return {targets(linkRe, QLatin1String(".md")),
            targets(codeRe, QLatin1String("loop-log.md"))};
}

QString loopLogPointer(const QString &content) {
    bool ewn = false;
    const QStringList lines = toLines(content, ewn);
    bool several = false;
    const int hdr = findLoopLogHeading(lines, &several);
    if (hdr < 0) return {};
    const int end = sectionEnd(lines, hdr);
    const QVector<bool> fence = MarkdownScan::fenceMask(lines);
    QString prose;
    for (int i = hdr + 1; i < end; ++i) {
        if (fence.at(i)) continue;
        // A row of any shape appendLoop writes means the log is here.
        if (isLoopLogRow(lines.at(i)))
            return {};
        prose += lines.at(i) + QLatin1Char('\n');
    }
    const LoopLogRefs refs = loopLogRefs(prose);
    const QStringList &targets = refs.links.isEmpty() ? refs.named : refs.links;
    // Two different files linked: which one is the log is a guess.
    return targets.size() == 1 ? targets.first() : QString();
}

EditResult appendInv(const QString &content, const QString &invId,
                     const QString &body, const QString &test) {
    // ANTS-7031 — the id and body share the bullet line; `test` is written
    // one indented line per line, so its line breaks are its form.
    for (const QString &e : {lineBreakError(QStringLiteral("inv_id"), invId),
                             lineBreakError(QStringLiteral("body"), body)})
        if (!e.isEmpty()) return fail(QStringLiteral("bad_args"), e);
    bool ewn = false;
    QStringList lines = toLines(content, ewn);

    // ANTS-6972 — the bullet goes into the section the duplicate guard below
    // reads: SpecParse::invariantsSection, the one definition (user decision
    // 2026-09-14).
    const SpecParse::InvariantsSection invSec =
        SpecParse::invariantsSection(content);
    if (invSec.start < 0) {
        return fail(QStringLiteral("unrecognised_format"),
                    QStringLiteral("spec_log: no Invariants section found"));
    }
    // RC-30 (audit 2026-09-26) — appendLoop's ANTS-3651 guard, for the same
    // reason: two Invariants sections are ambiguous, and appending to the
    // first would bury the defect one bullet deeper. ANTS-7114 — counted as
    // invariantsSection chooses, so a heading that only mentions the word is
    // not a second section.
    if (invSec.headingCount > 1) {
        return fail(QStringLiteral("unrecognised_format"),
                    QStringLiteral(
                        "spec_log: this file holds more than one "
                        "\"## Invariants\" section, so append_inv cannot tell "
                        "which one the bullet belongs in. Merge them into a "
                        "single section and retry."));
    }
    const int hdr = static_cast<int>(
        content.left(invSec.headingStart).count(QLatin1Char('\n')));
    const int end = invSec.end < content.size()
        ? static_cast<int>(content.left(invSec.end).count(QLatin1Char('\n')))
        : static_cast<int>(lines.size());
    // Duplicate guard: refuse if `invId` is already an invariant.
    // ANTS-5100 — "an invariant" means what the parser reads, plus any
    // table-row anchor in the section: a row with an empty test cell is still
    // an invariant though the parser's three-cell row skips it. The old scan
    // matched `- **INV-N` across the whole file, so a table-form invariant
    // was no duplicate, a fenced example elsewhere was, and INV-3b blocked
    // INV-3 (the pattern stopped at the digits).
    QSet<QString> existing;
    for (const auto invariants = SpecParse::parseSpecBody(content) .value(QStringLiteral("invariants")).toArray();
         const auto &v : invariants)
        existing.insert(v.toObject().value(QStringLiteral("id")).toString());
    static const QRegularExpression rowRe(
        QLatin1Char('^') + SpecParse::invRowAnchorPattern(),
        QRegularExpression::MultilineOption);
    auto it = rowRe.globalMatch(
        content.mid(invSec.start, invSec.end - invSec.start));
    while (it.hasNext()) existing.insert(it.next().captured(1));
    if (existing.contains(invId)) {
        return fail(QStringLiteral("bad_args"),
                    QStringLiteral("spec_log: %1 already present "
                                   "(append_inv never renumbers / "
                                   "duplicates)").arg(invId));
    }

    // ANTS-6833 — the specs' shape: the bullet line, then `  *Test:* ...`
    // and any further line of `test` (a `*Breaks when:*`) each on its own
    // indented line. A clause the caller already closed gets no second
    // full stop, and a `test` that names its own `*Test:*` gets no second.
    const auto closed = [](QString s) {
        while (!s.isEmpty() && s.back().isSpace()) s.chop(1);
        if (!s.endsWith(QLatin1Char('.'))) s += QLatin1Char('.');
        return s;
    };
    QString bullet = QStringLiteral("- **") + invId +
                     QStringLiteral("** — ") + closed(body);
    QStringList testLines;
    for (const QString &l : test.split(QLatin1Char('\n'))) {
        if (!l.trimmed().isEmpty()) testLines << l.trimmed();
    }
    if (!testLines.isEmpty()) {
        const QString tag = QStringLiteral("*Test:*");
        if (!testLines.first().startsWith(tag))
            testLines.first().prepend(tag + QLatin1Char(' '));
        testLines.last() = closed(testLines.last());
        for (const QString &l : testLines)
            bullet += QStringLiteral("\n  ") + l;
    }

    const auto ins = insertAtSectionEnd(lines, hdr, bullet, ewn, end);
    EditResult r;
    r.ok = true;
    r.content = ins.content;
    r.line = ins.line;
    return r;
}

}  // namespace SpecLog
