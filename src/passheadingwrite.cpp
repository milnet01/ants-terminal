// ANTS-2126 — implementation of the pass-headings writer helpers.
// See passheadingwrite.h + docs/specs/ANTS-2126-roadmap-log-heading-format-writer.md.

#include "passheadingwrite.h"

#include "roadmapparse.h"   // ANTS-3768 — the format's status vocabulary
#include "roadmapclock.h"   // the "today" seam the store route reads

#include <QHash>
#include <QRegularExpression>
#include <QStringList>

#include <algorithm>
#include <utility>

namespace PassHeadingWrite {

namespace {

// ANTS-3768 — the format's status glyphs, and its heading, Status-line and
// block-boundary grammar, come from RoadmapParse, the reader, so the writer
// cannot drift from it.
using RoadmapParse::passBlockEnd;
using RoadmapParse::passHeadingPattern;
using RoadmapParse::passStatusLinePattern;
using RoadmapParse::passStatusValuePattern;

// ANTS-5395 — a thematic break (`---`, `***`, `___`, three or more of one
// character, spaces allowed). A pass block commonly ends in one to separate
// it from the next pass, and it belongs to the layout, not the item's text.
bool isRule(const QString &line) {
    const QString t = QString(line).remove(QChar(' ')).trimmed();
    if (t.size() < 3) return false;
    const QChar c = t.at(0);
    if (c != u'-' && c != u'*' && c != u'_') return false;
    for (const QChar x : t)
        if (x != c) return false;
    return true;
}

// ANTS-5395 — where a note goes in lines [first, end): after the last line
// with content that is not a trailing rule, so the note stays inside the
// item rather than landing after its separator. `fallback` when the span
// holds nothing else.
int noteInsertionPoint(const QStringList &lines, int first, int end, int fallback) {
    int last = end - 1;
    while (last >= first && lines.at(last).trimmed().isEmpty()) --last;
    if (last >= first && isRule(lines.at(last))) {
        --last;
        while (last >= first && lines.at(last).trimmed().isEmpty()) --last;
    }
    return last >= first ? last + 1 : fallback;
}

QString capitaliseFirst(const QString &s) {
    if (s.isEmpty()) return s;
    return s.left(1).toUpper() + s.mid(1);
}

// The Status line rewriteStatusWord() rewrote (-1 when none classifies), and
// whether its text changed: a line already carrying the status is unchanged.
struct StatusRewrite {
    int line = -1;
    bool changed = false;
};

// Rewrite the word of the first Status line in lines[from..to) that classifies
// — the reader's line — to `keyword`, and a status glyph to `emoji`, keeping its
// date and prose. `to` < 0 is lines.size(); a caller holding a whole document
// passes its block end, or a content-free Status line would send the rewrite
// into the NEXT pass's block.
StatusRewrite rewriteStatusWord(QStringList &lines, int from, const QString &keyword,
                                const QString &emoji, int to = -1);

// Synthesise the reader's id for a `#### Pass` heading match.
QString idForHead(const QRegularExpressionMatch &m) {
    return RoadmapParse::passId(m.captured(1).toInt(), m.captured(2).toInt(),
                                m.captured(3).trimmed());
}

// Folds spacing and case only. Unlike RoadmapParse::normaliseHeadline it
// keeps trailing punctuation: a pass heading's tail is free text, so a
// locator that differs from it only in punctuation answers
// bullet_not_found rather than writing to a pass it did not name exactly
// (ANTS-6963).
QString foldSpacingAndCase(const QString &s) {
    return s.simplified().toLower();
}

// Find the 0-based line index of the pass that matches the locator
// (id wins; else headline tail). -1 if none. `outId`/`outTail` receive
// the matched pass's synthesised id + heading tail.
int locatePass(const QStringList &lines, const QString &locatorId,
               const QString &locatorHeadline, QString *outId,
               QString *outTail) {
    const QString wantHeadline = foldSpacingAndCase(locatorHeadline);
    for (int i = 0; i < lines.size(); ++i) {
        const QRegularExpressionMatch m = passHeadingPattern().match(lines.at(i));
        if (!m.hasMatch()) continue;
        const QString id   = idForHead(m);
        const QString tail = m.captured(5).trimmed();
        bool hit = false;
        if (!locatorId.isEmpty()) {
            hit = (id == locatorId);
        } else if (!locatorHeadline.isEmpty()) {
            hit = (foldSpacingAndCase(tail) == wantHeadline);
        }
        if (hit) {
            if (outId)   *outId   = id;
            if (outTail) *outTail = tail;
            return i;
        }
    }
    return -1;
}
}  // namespace

// A pass block's Status keyword and glyph come from RoadmapParse::kStatuses.
QString passStatusKeyword(const QString &roadmapStatus) {
    // ANTS-7910: the emoji is an alias for its word.
    for (const RoadmapParse::LifecycleStatus &st : RoadmapParse::kStatuses)
        if (roadmapStatus == QLatin1String(st.word)
            || roadmapStatus == QString::fromUtf8(st.glyph))
            return QString::fromLatin1(st.passKeyword);
    return QString();
}

QString passStatusEmoji(const QString &keyword) {
    for (const RoadmapParse::LifecycleStatus &st : RoadmapParse::kStatuses)
        if (keyword == QLatin1String(st.passKeyword))
            return QString::fromUtf8(st.glyph);
    return QString();
}

bool isValidPassDesignator(const QString &pass) {
    return !passIdFromDesignator(pass).isEmpty();
}

QString passIdFromDesignator(const QString &pass) {
    static const QRegularExpression re(
        QStringLiteral("^") + RoadmapParse::passDesignatorRegex(QLatin1String("\\."))
        + QLatin1Char('$'));
    const QRegularExpressionMatch m = re.match(pass);
    if (!m.hasMatch()) return QString();
    return RoadmapParse::passId(m.captured(1).toInt(), m.captured(2).toInt(),
                                m.captured(3));
}

QString designatorFromPassId(const QString &id) {
    // Inverse of passIdFromDesignator. The store keeps only the synthesised
    // id, so the render recovers the designator from it — a pass block cannot
    // be emitted without one, and inventing a second place to keep it would be
    // a second thing to keep in step.
    static const QRegularExpression re(
        QStringLiteral("^PASS-") + RoadmapParse::passDesignatorRegex(QLatin1String("-"))
        + QLatin1Char('$'));
    const QRegularExpressionMatch m = re.match(id);
    if (!m.hasMatch()) return QString();
    const QString sub = m.captured(3);
    return sub.isEmpty()
        ? QStringLiteral("%1.%2").arg(m.captured(1), m.captured(2))
        : QStringLiteral("%1.%2.%3").arg(m.captured(1), m.captured(2), sub);
}

namespace {

StatusRewrite rewriteStatusWord(QStringList &lines, int from, const QString &keyword,
                                const QString &emoji, int to) {
    const int end = to < 0 ? int(lines.size()) : std::min(to, int(lines.size()));
    for (int j = from; j < end; ++j) {
        const QRegularExpressionMatch pm = passStatusLinePattern().match(lines.at(j));
        if (!pm.hasMatch()) continue;
        const QString value = pm.captured(2);
        const QRegularExpressionMatch vm = passStatusValuePattern().match(value);
        const QString lead = vm.captured(1), word = vm.captured(2);
        // A leading run that is not a status glyph (`**`) is the author's
        // decoration: kept, never replaced by an emoji.
        bool glyph = false;
        for (const RoadmapParse::LifecycleStatus &st : RoadmapParse::kStatuses)
            glyph = glyph || lead == QString::fromUtf8(st.glyph);
        if (word.isEmpty() && !glyph) continue;   // content-free: the reader skips it too
        const qsizetype gap = vm.capturedStart(2) - lead.size();
        const QString rewritten = pm.captured(1)
                 + (glyph ? emoji : lead)
                 + value.mid(lead.size(), gap)
                 + (word.isEmpty() ? QString()
                                   : (glyph ? capitaliseFirst(keyword) : keyword))
                 + value.mid(vm.capturedEnd(0));
        const bool changed = rewritten != lines.at(j);
        lines[j] = rewritten;
        return {j, changed};
    }
    return {};
}

}  // namespace

QString formatPassBlock(const QString &pass, const QString &headline,
                        const QString &keyword, const QString &body) {
    QString head = QStringLiteral("#### Pass %1").arg(pass);
    const QString tail = headline.trimmed();
    if (!tail.isEmpty()) head += QChar(' ') + tail;

    // ANTS-5231 — the author's Status line IS the status slot. The migration
    // stores it in the body, so emitting a canonical line beside it added a
    // copy on every render. The REAL reader decides whether the body declares
    // a status and what it means, so this cannot disagree with it.
    if (!body.isEmpty()) {
        QStringList block = body.split(QChar('\n'));
        block.prepend(head);
        const auto rec = RoadmapParse::parsePassHeadingBlock(block);
        if (rec && !rec->sourceStatus.isEmpty()) {
            // Already means the item's status: byte for byte, so `planned`
            // stays `planned` rather than churning to `todo` on every render.
            if (rec->status == passStatusEmoji(keyword))
                return block.join(QChar('\n'));
            if (rewriteStatusWord(block, 1, keyword, passStatusEmoji(keyword)).line >= 0)
                return block.join(QChar('\n'));
        }
    }

    QString out = head + QChar('\n') +
                  QStringLiteral("- **Status**: ") + keyword;
    if (!body.isEmpty()) out += QChar('\n') + body;
    return out;
}

WriteResult findPass(const QString &markdown,
                     const QString &locatorId,
                     const QString &locatorHeadline) {
    WriteResult r;
    r.headingLine = locatePass(markdown.split(QChar('\n')), locatorId,
                               locatorHeadline, &r.matchedId, &r.matchedHeadline);
    r.ok = r.headingLine >= 0;
    if (!r.ok)
        r.code = QStringLiteral("bullet_not_found");
    return r;
}

WriteResult flipPassStatus(const QString &markdown,
                           const QString &locatorId,
                           const QString &locatorHeadline,
                           const QString &keyword) {
    WriteResult r;
    QStringList lines = markdown.split(QChar('\n'));
    QString matchedId, matchedTail;
    const int head = locatePass(lines, locatorId, locatorHeadline,
                                &matchedId, &matchedTail);
    if (head < 0) {
        r.code = QStringLiteral("bullet_not_found");
        return r;
    }

    // Scan the block for the first `- **Status**:` line, bounded by the next
    // heading (level ≤ 4) or EOF — the same span as the reader
    // (RoadmapParse::parsePassHeadingBullets, roadmapparse.cpp). ANTS-5337:
    // both were capped at 50 lines, which missed a late line and inserted a
    // second one here.
    int statusLine = -1;
    const int blockEnd = passBlockEnd(lines, head);
    for (int j = head + 1; j < blockEnd && statusLine < 0; ++j) {
        if (passStatusLinePattern().match(lines.at(j)).hasMatch())
            statusLine = j;
    }

    const QString emoji = passStatusEmoji(keyword);
    if (statusLine < 0) {
        // INV-6 — no Status line in the window: insert one (keyword form)
        // directly under the heading.
        lines.insert(head + 1, QStringLiteral("- **Status**: ") + keyword);
        r.changedLine = head + 1;
    } else if (const StatusRewrite rw =
                   rewriteStatusWord(lines, statusLine, keyword, emoji, blockEnd);
               rw.line >= 0) {
        // ANTS-5408 — the word alone, then today's date on that line, as the
        // store route does (ANTS-5395, ANTS-5404). Writing the value whole
        // dropped `(2026-09-02). Lanes: security, packaging.` from the line.
        if (rw.changed) {
            lines[rw.line] = redatePassStatus(lines.at(rw.line),
                RoadmapClock::today().toString(QStringLiteral("yyyy-MM-dd")));
            r.changedLine = rw.line;
        } else {
            r.changedLine = statusLine;   // already this status: unchanged
        }
    } else {
        // INV-5 — a fallback: it runs only when rewriteStatusWord() found no
        // Status line with a word or a status glyph in this block, so the line
        // at `statusLine` is empty or holds decoration alone (`**`). ANTS-6648
        // — decoration is kept, as rewriteStatusWord() keeps it, and the
        // keyword follows it; it is never replaced by an emoji.
        const QRegularExpressionMatch pm =
            passStatusLinePattern().match(lines.at(statusLine));
        const QString prefix = pm.captured(1);
        const QString lead =
            passStatusValuePattern().match(pm.captured(2).trimmed()).captured(1);
        lines[statusLine] =
            prefix + (lead.isEmpty() ? keyword : lead + QChar(' ') + keyword);
        r.changedLine = statusLine;
    }

    r.ok = true;
    r.markdown = lines.join(QChar('\n'));
    r.matchedId = std::move(matchedId);
    r.matchedHeadline = std::move(matchedTail);
    r.headingLine = head;
    return r;
}

WriteResult annotatePass(const QString &markdown,
                         const QString &locatorId,
                         const QString &locatorHeadline,
                         const QString &note) {
    WriteResult r;
    QStringList lines = markdown.split(QChar('\n'));
    QString matchedId, matchedTail;
    const int head = locatePass(lines, locatorId, locatorHeadline,
                                &matchedId, &matchedTail);
    if (head < 0) {
        r.code = QStringLiteral("bullet_not_found");
        return r;
    }

    // Block end = the next heading (level ≤ 4) or EOF.
    const int blockEnd = passBlockEnd(lines, head);
    // Append after the block's last non-blank content line, so the note
    // lands inside the block rather than after its trailing blank lines.
    // ANTS-5395 — and above a trailing `---` rule, which separates passes.
    // ANTS-5404 — as a bullet, never a bare line.
    const QStringList noteLines =
        formatPassNote(note, PassNoteKind::Progress,
                       RoadmapClock::today().toString(Qt::ISODate))
            .split(QChar('\n'));
    const int insertAt = noteInsertionPoint(lines, head + 1, blockEnd, head + 1);
    for (int k = noteLines.size() - 1; k >= 0; --k) {
        lines.insert(insertAt, noteLines.at(k));
    }

    r.ok = true;
    r.markdown = lines.join(QChar('\n'));
    r.matchedId = std::move(matchedId);
    r.matchedHeadline = std::move(matchedTail);
    r.headingLine = head;
    r.changedLine = insertAt;
    return r;
}

QString insertPassNote(const QString &body, const QString &note) {
    if (note.isEmpty()) return body;
    QStringList lines = body.split(QChar('\n'));
    if (body.isEmpty()) lines.clear();
    const int at = noteInsertionPoint(lines, 0, int(lines.size()), 0);
    const QStringList noteLines = note.split(QChar('\n'));
    for (int k = int(noteLines.size()) - 1; k >= 0; --k)
        lines.insert(at, noteLines.at(k));
    return lines.join(QChar('\n'));
}

QString redatePassStatus(const QString &body, const QString &isoDate) {
    // `<word> (YYYY-MM-DD` right after the status word; the rest of the line,
    // `). Lanes: ...` included, is kept byte for byte.
    static const QRegularExpression rxDate(
        QStringLiteral("^([^\\sA-Za-z0-9_-]*\\s*[A-Za-z-]+\\s*\\()"
                       "\\d{4}-\\d{2}-\\d{2}"));
    QStringList lines = body.split(QChar('\n'));
    // The item's Status line is the one the reader classifies on (ANTS-7272).
    if (const int j = RoadmapParse::passClassifyingStatusLine(lines); j >= 0) {
        const QRegularExpressionMatch pm = passStatusLinePattern().match(lines.at(j));
        const QString value = pm.captured(2);
        const QRegularExpressionMatch dm = rxDate.match(value);
        if (dm.hasMatch())
            lines[j] = pm.captured(1) + dm.captured(1) + isoDate
                     + value.mid(dm.capturedEnd(0));
    }
    return lines.join(QChar('\n'));
}

QString formatPassNote(const QString &note, PassNoteKind kind,
                       const QString &isoDate) {
    QStringList lines = note.split(QChar('\n'));
    // The caller wrote its own bullet: its first line is kept as written.
    // ANTS-5398 — its continuation lines still take the two-space indent
    // below, or a wrapped note's lines sit at column 0 under the bullet.
    if (!lines.first().startsWith(QStringLiteral("- "))) {
        const QString label = kind == PassNoteKind::Resolution
            ? QStringLiteral("Resolution") : QStringLiteral("Progress");
        lines[0] = QStringLiteral("- **%1** (%2): %3").arg(label, isoDate, lines.first());
    }
    for (int k = 1; k < lines.size(); ++k)
        if (!lines.at(k).isEmpty() && !lines.at(k).front().isSpace())
            lines[k] = QStringLiteral("  ") + lines.at(k);
    return lines.join(QChar('\n'));
}

QString undatedPassNotes(const QString &text) {
    static const QRegularExpression rx(
        QStringLiteral("^([ \\t]*- \\*\\*(?:Progress|Resolution)\\*\\* \\()"
                       "\\d{4}-\\d{2}-\\d{2}(\\):)"),
        QRegularExpression::MultilineOption);
    return QString(text).replace(rx, QStringLiteral("\\1\\2"));
}

QString insertPassNoteAboveStatus(const QString &body, const QString &bullet) {
    QStringList lines = body.split(QChar('\n'));
    // The classifying Status line (ANTS-7272), else a content-free one.
    int j = RoadmapParse::passClassifyingStatusLine(lines);
    for (int k = 0; j < 0 && k < lines.size(); ++k)
        if (passStatusLinePattern().match(lines.at(k)).hasMatch()) j = k;
    if (j < 0)
        return insertPassNote(body, bullet);
    const QStringList add = bullet.split(QChar('\n'));
    for (int k = int(add.size()) - 1; k >= 0; --k)
        lines.insert(j, add.at(k));
    return lines.join(QChar('\n'));
}

QString passStatusWordFor(const QString &canonicalKeyword,
                          const QStringList &bodies) {
    const QString want = passStatusEmoji(canonicalKeyword);
    QStringList order;                 // first-seen order breaks a tie
    QHash<QString, int> count;
    for (const QString &body : bodies) {
        const QStringList lines = body.split(QChar('\n'));
        const int j = RoadmapParse::passClassifyingStatusLine(lines);   // ANTS-7272
        if (j < 0) continue;
        const QString value = passStatusLinePattern().match(lines.at(j)).captured(2);
        // Classify with the reader itself, so a word counts here exactly
        // when the reader would read it as this status.
        const auto rec = RoadmapParse::parsePassHeadingBlock(
            {QStringLiteral("#### Pass 0.0"), QStringLiteral("- **Status**: ") + value});
        if (!rec || rec->status != want) continue;
        const QString word = passStatusValuePattern().match(value.trimmed()).captured(2);
        if (word.isEmpty()) continue;
        if (!count.contains(word)) order.append(word);
        ++count[word];
    }
    QString best = canonicalKeyword;
    int bestCount = 0;
    for (const QString &w : std::as_const(order))
        if (count.value(w) > bestCount) { best = w; bestCount = count.value(w); }
    return best;
}

QString setPassStatusWord(const QString &body, const QString &word,
                          const QString &canonicalKeyword) {
    QStringList lines = body.split(QChar('\n'));
    rewriteStatusWord(lines, 0, word, passStatusEmoji(canonicalKeyword));
    return lines.join(QChar('\n'));
}

}  // namespace PassHeadingWrite
