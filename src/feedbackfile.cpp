// ANTS-1961 / ANTS-1962 — implementation of the shared feedback-file
// module. See feedbackfile.h + docs/standards/mcp-feedback-files.md.

#include "feedbackfile.h"

#include "markdownscan.h"

#include <QRegularExpression>
#include <QSet>

namespace FeedbackFile {

namespace {

// Anchor regex for a maintainer tracking-block heading. Canonical home:
// mcp-feedback-files.md § "Maintainer tracking block". The 📋 and the
// literal phrase are mandatory; the optional " update" and everything
// inside the parens are freeform.
const QRegularExpression &maintainerAnchorRe() {
    // The 📋 (U+1F4CB) must be matched as a real UTF-8 code point;
    // build the pattern via fromUtf8 so the emoji bytes are decoded
    // rather than treated as separate Latin-1 chars.
    static const QRegularExpression re(QString::fromUtf8(
        "^## \xF0\x9F\x93\x8B Ants Terminal roadmap tracking"
        "( update)? \\("));
    return re;
}

// ANTS-3603 — the fence primitives now live in MarkdownScan (markdownscan.h).
// Bring fenceOpenerChar into this namespace so the boundary scanners below
// call it unqualified, exactly as they did before the hoist.
using MarkdownScan::fenceOpenerChar;

// A boundary heading is exactly one or two leading hashes followed by a
// space (`###`+ are inert body lines). Any `# ` line counts: the v1 readers
// take the first boundary as the file's title, whatever it says. The v2
// scanner, enumerateFindingBlocks, accepts only a dated or title H1
// (ANTS-3695) and also stops at `### `.
// A column-0 format boundary, not MarkdownScan::atxHeading's general rule
// (mcp-feedback-files.md).
bool isBoundaryHeading(const QString &line) {
    if (line.startsWith(QStringLiteral("## ")) &&
        !line.startsWith(QStringLiteral("### "))) {
        return true;
    }
    if (line.startsWith(QStringLiteral("# "))) return true;
    return false;
}

bool isMaintainerHeading(const QString &line) {
    return maintainerAnchorRe().match(line).hasMatch();
}

// ANTS-3695 — the H1s this format emits: a `# <ISO date>` session heading or
// the `# Ants MCP Feedback` title. Any other `# ` line is body text to the v2
// readers (enumerateFindingBlocks, findingRecord).
const QRegularExpression &h1BoundaryRe() {
    static const QRegularExpression re(QStringLiteral(
        "^# (?:\\d{4}-\\d{2}-\\d{2}|Ants MCP Feedback\\b)"));
    return re;
}

// ANTS-6145 — true for each line inside a fenced block, opener and closer
// included. The one fence walk every scanner in this file reads, so a fence
// fix lands once. The rule is mcp-feedback-files.md's: a fence opens at up to
// 3 spaces of indent and closes on the same character, in a run at least as
// long (ANTS-4820). Not MarkdownScan::fenceMask, which also follows list
// items, a rule this format does not state.
QVector<bool> fencedLines(const QStringList &lines) {
    QVector<bool> fenced(lines.size(), false);
    QChar openFence;  // null when not inside a fence
    int   openFenceRun = 0;
    for (int i = 0; i < lines.size(); ++i) {
        const QString &line = lines.at(i);
        if (!openFence.isNull()) {
            fenced[i] = true;
            if (MarkdownScan::fenceCloses(line, openFence, openFenceRun))
                openFence = QChar();
            continue;
        }
        int openerRun = 0;
        const QChar opener = fenceOpenerChar(line, 3, &openerRun);
        if (!opener.isNull()) {
            fenced[i]    = true;
            openFence    = opener;
            openFenceRun = openerRun;
        }
    }
    return fenced;
}

// ANTS-3421 — single-source fence-aware boundary scan. One `#`/`## `
// heading outside a fenced region is a boundary; `###`+ are inert body
// lines. parse() (below) calls this, so the parser contract has exactly one
// implementation. Returns one Boundary per heading in document order.
struct Boundary {
    int     line0 = 0;         // 0-based line index of the heading
    QString text;          // the heading line, verbatim
    bool    isMaintainer = false;  // matches the maintainer anchor regex
};

QVector<Boundary> scanBoundaries(const QStringList &lines) {
    QVector<Boundary> out;
    const QVector<bool> fenced = fencedLines(lines);
    for (int i = 0; i < lines.size(); ++i) {
        const QString &line = lines.at(i);
        if (fenced.at(i) || !isBoundaryHeading(line)) continue;
        out.append({i, line, isMaintainerHeading(line)});
    }
    return out;
}

// Exclusive 0-based end of boundary `bi`'s block: the next boundary of either
// level, or EOF. parse() bounds a maintainer block with this.
int blockEnd(const QVector<Boundary> &boundaries, int bi, int lineCount) {
    return (bi + 1 < boundaries.size()) ? boundaries.at(bi + 1).line0
                                        : lineCount;
}

// ANTS-3448 — version marker regex, digit-optional (`[0-9]*`) so a malformed
// `<!-- ants-mcp-feedback: -->` captures "" (→ version 0), not a parse error.
// Read by markerVersion().
const QRegularExpression &markerRe() {
    static const QRegularExpression re(
        QStringLiteral("<!--\\s*ants-mcp-feedback:\\s*([0-9]*)\\s*-->"));
    return re;
}

// ANTS-3448 — closure regex: a `**Proposed ID:**` value beginning the literal
// `n/a` followed by a word boundary (whitespace, dash, em-dash, or EOL) — so
// `n/architecture` is NOT a closure. readV2Delta reads it.
const QRegularExpression &closureRe() {
    static const QRegularExpression re(
        QStringLiteral("^n/a\\b"), QRegularExpression::CaseInsensitiveOption);
    return re;
}

// ANTS-3631 — the awaiting marker: a `**Proposed ID:**` value the maintainer
// filled with a QUESTION for the reporting session. Un-triaged on purpose, so
// the finding stays in that session's `feedback_query` delta carrying the
// question — every other way of attaching one also fills the slot, which is
// exactly what removes the finding from the surface its reader looks at.
//
// Beside closureRe(): parse()'s classifier and the question extractor must
// not drift on what counts as a marker.
//
// TESTED BEFORE THE CLOSURE AND ID TESTS, and that ordering is the contract
// rather than an implementation detail. A question naturally quotes an id —
// "is this the same as ANTS-1234?" — so an id-first classifier reads the
// finding as triaged, drops it from the delta, adds a never-assigned id to
// mapped_ids, and hands compact_resolved a shippable-looking finding. The
// question is then silently lost, which is the whole defect this disposition
// exists to prevent.
//
// The classifier deliberately anchors on the PREFIX only, not on the em-dash
// or the closing `)_`: classification is the safety property and must fail
// toward "still un-triaged", while question extraction is display text and may
// fail soft to an empty string (standard § Maintainer triage).
const QRegularExpression &awaitingRe() {
    static const QRegularExpression re(
        QStringLiteral("^_\\(awaiting reporter\\b"),
        QRegularExpression::CaseInsensitiveOption);
    return re;
}

// The question inside `_(awaiting reporter — <question>)_`: the span between
// the em-dash and the trailing `)_`, trimmed. Empty when either is absent,
// which the marker's classification does not depend on.
QString awaitingQuestion(const QString &value) {
    if (!awaitingRe().match(value).hasMatch()) return {};
    static const QRegularExpression re(
        QString::fromUtf8("^_\\(awaiting reporter\\s*\xE2\x80\x94\\s*(.*?)\\)_\\s*$"),
        QRegularExpression::CaseInsensitiveOption);
    const auto m = re.match(value.trimmed());
    return m.hasMatch() ? m.captured(1).trimmed() : QString();
}

// ANTS-3448 — finding-bullet arm: a `- **What/Repro/Impact:**` (or `**What**:`)
// body bullet: what makes an id-less `### ` block finding-shaped in
// readV2Delta's suspected_untagged scan.
const QRegularExpression &bulletArmRe() {
    static const QRegularExpression re(
        QStringLiteral("^ *[-*] +\\*\\*(what|repro|impact)[:*]"),
        QRegularExpression::CaseInsensitiveOption);
    return re;
}

// ANTS-5108 — split a tracking-table row on its unescaped `|` and turn each
// `\|` back into `|`, the inverse of escapeTrackingCell. Splitting on every
// `|` broke a written row into extra cells, shifting status and notes.
QStringList splitTrackingRow(const QString &row) {
    QStringList cells;
    QString cell;
    for (int i = 0; i < row.size(); ++i) {
        const QChar c = row.at(i);
        if (c == QLatin1Char('\\') && i + 1 < row.size() &&
            row.at(i + 1) == QLatin1Char('|')) {
            cell += QLatin1Char('|');
            ++i;
        } else if (c == QLatin1Char('|')) {
            cells.append(cell);
            cell.clear();
        } else {
            cell += c;
        }
    }
    cells.append(cell);
    return cells;
}

}  // namespace

int markerVersion(const QString &content) {
    const QStringList lines = content.split(QLatin1Char('\n'));
    const QVector<bool> fenced = fencedLines(lines);  // ANTS-7293 — a quoted marker
    for (int i = 0; i < lines.size(); ++i) {
        if (fenced.at(i)) continue;
        const auto m = markerRe().match(lines.at(i));
        if (m.hasMatch())
            return m.captured(1).isEmpty() ? 0 : m.captured(1).toInt();
    }
    return 0;  // absent or malformed (no digits) ⟹ 0 (< 2, the v1 rule)
}

namespace {

// An ANTS id anywhere in a line: a maintainer block's ids (v1's mappedIds)
// and a `**Proposed ID:**` value's ids (v2's).
const QRegularExpression &idRe() {
    static const QRegularExpression re(QStringLiteral("ANTS-[0-9]+"));
    return re;
}

void insertIds(const QString &text, QSet<QString> *ids) {
    auto it = idRe().globalMatch(text);
    while (it.hasNext()) ids->insert(it.next().captured(0));
}

QStringList sortedIds(const QSet<QString> &ids) {
    QStringList out(ids.begin(), ids.end());
    out.sort();
    return out;
}

// ANTS-3371 — one maintainer tracking-table data row, so include_tracking
// can return per-item status without a full-file Read. False for a line that
// is not one: no leading `|`, under three cells, the `Item …` header or the
// `|---|` separator. `li` is the row's 0-based line index.
bool readTrackingRow(const QString &row, int li, TrackingRow *out) {
    // ANTS-3445 — anchored: a cell holds only a real id, never one in prose.
    static const QRegularExpression idCellRe(QStringLiteral("^ANTS-[0-9]+$"));
    static const QRegularExpression sepCellRe(QStringLiteral("^:?-{1,}:?$"));
    const QString trimmed = row.trimmed();
    if (!trimmed.startsWith(QLatin1Char('|'))) return false;
    QStringList cells = splitTrackingRow(trimmed);
    if (!cells.isEmpty() && cells.first().trimmed().isEmpty())
        cells.removeFirst();
    if (!cells.isEmpty() && cells.last().trimmed().isEmpty())
        cells.removeLast();
    for (QString &c : cells) c = c.trimmed();
    if (cells.size() < 3) return false;
    if (cells.at(0).compare(QStringLiteral("Item"), Qt::CaseInsensitive) == 0)
        return false;
    if (sepCellRe.match(cells.at(0)).hasMatch()) return false;
    out->line = li + 1;   // ANTS-3442: 1-based source line
    out->item = cells.at(0);
    // ANTS-3445 — only a real ANTS-NNNN token is an id. A closure such as
    // `(self-resolved)` or `n/a`, or a bare local counter, must not populate
    // ids, or pruneTracking reads the shared pseudo-id as "superseded" and
    // drops the earlier of two unrelated closure rows (data loss on
    // MAME_Curator #4).
    for (const QString &p : cells.at(1).split(QLatin1Char(','))) {
        const QString id = p.trimmed();
        if (idCellRe.match(id).hasMatch()) out->ids.append(id);
    }
    out->status = cells.at(2);
    if (cells.size() >= 4) out->notes = cells.at(3);
    return true;
}

// Each maintainer block, its heading to blockEnd, on both versions: its
// tracking rows go to r.trackingRows, and its ids are returned (v1's
// mappedIds). An id inside a fence still counts: the fence rule governs
// boundary detection, not id extraction.
QSet<QString> readMaintainerBlocks(const QStringList &lines,
                                   const QVector<Boundary> &boundaries,
                                   ParseResult &r) {
    QSet<QString> ids;
    for (int bi = 0; bi < boundaries.size(); ++bi) {
        if (!boundaries.at(bi).isMaintainer) continue;
        const int end = blockEnd(boundaries, bi, int(lines.size()));
        for (int li = boundaries.at(bi).line0; li < end; ++li) {
            insertIds(lines.at(li), &ids);
            TrackingRow tr;
            if (readTrackingRow(lines.at(li), li, &tr)) r.trackingRows.append(tr);
        }
    }
    return ids;
}

// ANTS-4513 — a finding's record. Its entry heading is the last boundary
// above it; filedOn is that heading's leading date.
FindingRecord findingRecord(const FindingBlock &fb, const QString &triage,
                            const QVector<Boundary> &boundaries) {
    static const QRegularExpression dateRe(
        QStringLiteral("^#+\\s+(\\d{4}-\\d{2}-\\d{2})"));
    FindingRecord rec;
    rec.heading = fb.heading;
    rec.line    = fb.headingLine0 + 1;
    rec.triage  = triage;
    // ANTS-6733 L14-20 — "" and not a null QString, which binds as SQL NULL
    // into the NOT NULL entry_heading column.
    rec.entryHeading = QStringLiteral("");
    for (const Boundary &b : boundaries) {
        if (b.line0 >= fb.headingLine0) break;
        // ANTS-6624 — a stray H1, such as a pasted shell comment, is body text
        // here as in enumerateFindingBlocks, not the entry heading.
        if (b.text.startsWith(QStringLiteral("# "))
            && !h1BoundaryRe().match(b.text).hasMatch())
            continue;
        rec.entryHeading = b.text;
    }
    const auto dm = dateRe.match(rec.entryHeading);
    if (dm.hasMatch()) rec.filedOn = dm.captured(1);
    return rec;
}

// A finding's block as the delta carries it: heading first, trailing blank
// lines dropped.
QStringList deltaBlockLines(const QStringList &lines, const FindingBlock &fb) {
    int end0 = fb.extentEnd0;
    while (end0 > fb.headingLine0 + 1 && lines.at(end0 - 1).trimmed().isEmpty())
        --end0;
    QStringList blk;
    for (int li = fb.headingLine0; li < end0 && li < lines.size(); ++li)
        blk.append(lines.at(li));
    return blk;
}

// ANTS-3744 — a fully-condensed file (ANTS-3475) keeps its ids only on a
// `## Tracked in ROADMAP (detail + status there): ANTS-…` pointer line, with
// no finding blocks left to carry a `**Proposed ID:**`. Without these ids
// mapped_id_status, the reporter's way of learning its item shipped, returns
// nothing for exactly the files tidied hardest.
QSet<QString> trackedPointerIds(const QStringList &lines) {
    static const QRegularExpression trackedLineRe(
        QStringLiteral(R"(^#{1,6}\s+Tracked in ROADMAP\b)"));
    QSet<QString> ids;
    for (const QString &l : lines)
        if (trackedLineRe.match(l).hasMatch()) insertIds(l, &ids);
    return ids;
}

// The v2 rule (spec § 2.2): the delta is every `### ` finding whose first
// `**Proposed ID:**` value is neither an ANTS id nor an `n/a` closure, joined
// in file order. Fills findings, awaiting, suspectedUntagged, mappedIds and
// the delta fields.
void readV2Delta(const QStringList &lines, const QVector<Boundary> &boundaries,
                 ParseResult &r) {
    // Fence-aware: does an id-less block carry a `- **What/Repro/Impact:**`
    // bullet? Then it is suspected_untagged (§ 2.2/5).
    const QVector<bool> fenced = fencedLines(lines);
    auto bodyHasFindingBullet = [&](const FindingBlock &fb) {
        for (int li = fb.headingLine0 + 1;
             li < fb.extentEnd0 && li < lines.size(); ++li) {
            if (!fenced.at(li) && bulletArmRe().match(lines.at(li)).hasMatch())
                return true;
        }
        return false;
    };

    QSet<QString> ids;
    QStringList deltaBlocks;   // one `\n`-joined block per un-triaged finding
    for (const FindingBlock &fb : enumerateFindingBlocks(lines)) {
        if (fb.idLine0 < 0) {
            // No id line → not a finding. A finding-shaped one is a
            // hand-editor silent-loss risk; bare prose is ignored.
            if (bodyHasFindingBullet(fb)) {
                r.suspectedUntagged.append({ fb.heading, fb.headingLine0 + 1 });
                r.findings.append(
                    findingRecord(fb, QStringLiteral("untagged"), boundaries));
            }
            continue;
        }
        const QString val = fb.idValue.trimmed();
        // ANTS-3631 — the three tests, in this order. Awaiting FIRST, before
        // the id test, because a question quoting an id would otherwise
        // classify as triaged: see awaitingRe()'s header for the loss that
        // produces. It contributes no ids, as a closure does not: an id
        // inside a question was never assigned.
        const bool isAwaiting = awaitingRe().match(val).hasMatch();
        if (isAwaiting)
            r.awaiting.append({ fb.heading, fb.headingLine0 + 1,
                                awaitingQuestion(val) });
        const bool isClosure = closureRe().match(val).hasMatch();
        if (!isAwaiting && !isClosure && idRe().match(val).hasMatch()) {
            FindingRecord rec =
                findingRecord(fb, QStringLiteral("mapped"), boundaries);
            auto it = idRe().globalMatch(val);
            while (it.hasNext()) {
                const QString id = it.next().captured(0);
                ids.insert(id);
                if (!rec.ids.contains(id)) rec.ids.append(id);
            }
            r.findings.append(rec);
            continue;   // triaged → not in the delta
        }
        if (!isAwaiting && isClosure) {
            r.findings.append(
                findingRecord(fb, QStringLiteral("closed"), boundaries));
            continue;   // closure → triaged, contributes no ids
        }
        // Un-triaged: empty, the placeholder, any non-id non-n/a text, or an
        // awaiting marker, which is un-triaged DELIBERATELY so the question
        // reaches the reporter in the surface they already read.
        r.findings.append(findingRecord(
            fb, isAwaiting ? QStringLiteral("awaiting")
                           : QStringLiteral("untriaged"), boundaries));
        const QStringList blk = deltaBlockLines(lines, fb);
        if (r.deltaStartLine < 0) r.deltaStartLine = fb.headingLine0 + 1;
        r.deltaLineCount += blk.size();
        deltaBlocks.append(blk.join(QLatin1Char('\n')));
    }
    // Pointer-line ids only when no finding block yielded one, so a file that
    // still carries write-ups keeps its own harvest.
    if (ids.isEmpty()) ids = trackedPointerIds(lines);
    r.mappedIds = sortedIds(ids);
    if (!deltaBlocks.isEmpty()) {
        r.delta = deltaBlocks.join(QLatin1Char('\n'));
        r.deltaPresent = true;
    }
}

// The v1 rule (formatVersion < 2): the delta runs from the first contributor
// heading after the last maintainer heading to EOF. With no maintainer
// heading, the first boundary is the H1 title and the delta starts at the
// first non-blank line after it. No such heading → no delta.
void readV1Delta(const QStringList &lines, const QVector<Boundary> &boundaries,
                 int lastMaintainerIdx, ParseResult &r) {
    int s = -1;   // 0-based index of the delta's first line
    for (const Boundary &b : boundaries) {
        if (b.isMaintainer) continue;
        if (lastMaintainerIdx < 0) { s = b.line0 + 1; break; }
        if (b.line0 > lastMaintainerIdx) { s = b.line0; break; }
    }
    if (s < 0) return;
    if (lastMaintainerIdx < 0)
        while (s < lines.size() && lines.at(s).trimmed().isEmpty()) ++s;
    QStringList deltaLines = lines.mid(s);
    // Drop the empty segment after a final "\n", so the count matches the
    // visible lines.
    if (!deltaLines.isEmpty() && deltaLines.last().isEmpty())
        deltaLines.removeLast();
    if (deltaLines.isEmpty()) return;
    r.delta = deltaLines.join(QLatin1Char('\n'));
    r.deltaPresent = true;
    r.deltaStartLine = s + 1;
    r.deltaLineCount = deltaLines.size();
}

}  // namespace

ParseResult parse(const QString &fileContent) {
    ParseResult r;
    // One entry per line, so 1-based line numbers map cleanly. A file ending
    // in "\n" yields a trailing empty entry, which is never a heading.
    const QStringList lines = fileContent.split(QLatin1Char('\n'));

    // ANTS-3448 — a marker of 2 or more selects the v2 delta rule. The
    // boundary scan and tracking rows below run on both versions (INV-6).
    r.formatVersion = markerVersion(fileContent);
    const QVector<Boundary> boundaries = scanBoundaries(lines);
    int lastMaintainerIdx = -1;   // 0-based line index
    for (const Boundary &b : boundaries) {
        if (!b.isMaintainer) continue;
        ++r.maintainerBlockCount;
        lastMaintainerIdx = b.line0;
    }
    r.lastMaintainerLine = (lastMaintainerIdx >= 0) ? lastMaintainerIdx + 1 : -1;
    const QSet<QString> maintainerIds =
        readMaintainerBlocks(lines, boundaries, r);

    if (r.formatVersion >= 2) {
        readV2Delta(lines, boundaries, r);
    } else {
        r.mappedIds = sortedIds(maintainerIds);
        readV1Delta(lines, boundaries, lastMaintainerIdx, r);
    }
    return r;
}

// ---------------------------------------------------------------------

// ANTS-3695 — a field value is contributor prose, and a Repro value is a
// shell transcript by nature: a `#` comment at column 0 is the most
// ordinary thing in one. Rendered flush-left it reads as an H1, which ends
// the enclosing `###` finding block — taking the `- **Proposed ID:**` line
// the verb itself just wrote outside the finding, so feedback_query drops
// the whole thing from the delta. Indenting every continuation line keeps it
// inside the list item and neutralises the entire class (hash, pipe, hyphen,
// fence, setext underline) while rendering identically. ANTS-6624 — by four
// spaces, not two: a fence opens at up to three, so an unclosed one in a
// value hid every later finding. The first line needs nothing — it already
// sits after the `- **Field:** ` label.
static QString indentContinuation(const QString &value) {
    QString v = value;
    v.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    return v.replace(QStringLiteral("\n"), QStringLiteral("\n    "));
}

QString renderFindingBlock(const QString &date, const QString &sessionLabel,
                           bool h1Heading, const QString &note,
                           const QVector<Finding> &findings) {
    QString out;
    const QString hashes = h1Heading ? QStringLiteral("# ")
                                     : QStringLiteral("## ");
    out += hashes + date;
    // ANTS-6624 — the heading is one line, as a title's is below; the note's
    // lines are indented as a field value's continuations are. ANTS-6985 —
    // its first line too: no label precedes it, so a fence or heading there
    // would sit at column 0.
    if (!sessionLabel.isEmpty())
        out += QStringLiteral(" — ") + QString(sessionLabel)
                   .replace(QStringLiteral("\r\n"), QStringLiteral(" "))
                   .replace(QLatin1Char('\n'), QLatin1Char(' '));
    out += QStringLiteral("\n");

    if (!note.isEmpty())
        out += QStringLiteral("\n    ") + indentContinuation(note) + QStringLiteral("\n");

    for (const Finding &f : findings) {
        // ANTS-3695 — a heading is one line by definition; a newline in the
        // title would put the rest of it outside the block it names.
        QString title = f.title;
        title.replace(QStringLiteral("\r\n"), QStringLiteral(" "));
        title.replace(QLatin1Char('\n'), QLatin1Char(' '));
        out += QStringLiteral("\n### ") + title + QStringLiteral("\n\n");
        if (!f.what.isEmpty())
            out += QStringLiteral("- **What:** ") + indentContinuation(f.what) +
                   QStringLiteral("\n");
        if (!f.repro.isEmpty())
            out += QStringLiteral("- **Repro:** ") + indentContinuation(f.repro) +
                   QStringLiteral("\n");
        if (!f.impact.isEmpty())
            out += QStringLiteral("- **Impact:** ") +
                   indentContinuation(f.impact) + QStringLiteral("\n");
        if (!f.suggestedFix.isEmpty())
            out += QStringLiteral("- **Suggested fix:** ") +
                   indentContinuation(f.suggestedFix) + QStringLiteral("\n");
        // Always emitted blank — the contributor never assigns an ID
        // (ANTS-1962 INV-6).
        out += QStringLiteral("- **Proposed ID:** _(maintainer to assign)_\n");
    }
    return out;
}

QString skeleton(const QString &projectTitle) {
    // ANTS-3476 — a brand-new file is born v2 (inline-ID): the `: 2` marker +
    // the v2 banner verbatim from docs/standards/mcp-feedback-files.md
    // §"File skeleton". No migrate_v2 is ever needed on a fresh file. The v1
    // marker + append_tracking banner are retained only on legacy/un-migrated
    // corpus files.
    QString out;
    out += QStringLiteral("<!-- ants-mcp-feedback: 2 -->\n");
    out += QStringLiteral("# Ants MCP Feedback — ") + projectTitle +
           QStringLiteral("\n\n");
    out += QStringLiteral(
        "> Format: docs/standards/mcp-feedback-files.md in the Ants "
        "Terminal repo.\n"
        "> **Contributors (ANTS-2226):** read new items with the "
        "`feedback_query`\n"
        "> Ants-MCP verb (the un-triaged tail) and append findings with "
        "`feedback_log\n"
        "> op:append_finding` — don't hand-edit. Each finding carries a "
        "blank\n"
        "> `**Proposed ID:**` line; leave it blank — the maintainer fills "
        "it. Never\n"
        "> assign an ANTS-NNNN id yourself.\n");
    return out;
}

// ANTS-3443 — fence-aware `### `-block enumerator, shared by readV2Delta
// and assign_id. A block runs from its `### ` heading to the next
// `#`/`## `/`### ` boundary (or EOF), fences skipped; idLine0/idValue carry
// the block's FIRST `**Proposed ID:**` line (the standard's canonical
// id-line regex, first-line-wins). Classification (finding vs prose) is the
// caller's, not the scanner's.
QVector<FindingBlock> enumerateFindingBlocks(const QStringList &lines) {
    // Canonical id-line regex — mcp-feedback-files.md § "Maintainer triage".
    // The `[ *:]+` run swallows the `:**`/`**:` separator in either order.
    // ANTS-6624 — at most one leading space: a line indented two or more is a
    // field value's continuation, not the finding's id line.
    static const QRegularExpression idLineRe(
        QStringLiteral("^ ?(?=\\S)(?:[-*] +)?\\*{0,2} *proposed id[ *:]+(.*)$"),
        QRegularExpression::CaseInsensitiveOption);
    // 1–3 hash boundary (`# `/`## `/`### `). Two differences from the v1
    // scanBoundaries: a `### ` also terminates a block, and only a dated or
    // title H1 is a boundary (below). See isBoundaryHeading for why v1 keeps
    // every H1.
    static const QRegularExpression boundaryRe(QStringLiteral("^#{1,3} "));
    // ANTS-3695 — read-side hardening for files written before the
    // continuation-indent fix: a column-0 `#` pasted from a shell transcript
    // is not a heading, but `^#{1,3} ` cannot tell it from one, and treating
    // it as a boundary orphans the rest of the finding (including its
    // Proposed ID line). Every H1 this format actually emits comes from our
    // own renderer — a `# <ISO date>` session heading or the skeleton's
    // `# Ants MCP Feedback — <project>` title — so an H1 that is neither is
    // body text. NOT "never bound at an H1" as first proposed: h1Heading mode
    // renders real session headings at that depth, and ignoring those would
    // run a block into the next session's findings. `##`/`###` are unchanged.
    // The test is h1BoundaryRe(), above.

    // Pass 1 — every boundary heading outside a fence, in document order.
    struct B { int line0; bool isSub; };   // isSub ⟹ a `### ` heading
    QVector<B> bounds;
    const QVector<bool> fenced = fencedLines(lines);
    for (int i = 0; i < lines.size(); ++i) {
        const QString &l = lines.at(i);
        if (fenced.at(i) || !boundaryRe.match(l).hasMatch()) continue;
        const bool isH1 = l.startsWith(QStringLiteral("# "));
        if (isH1 && !h1BoundaryRe().match(l).hasMatch()) continue;  // ANTS-3695
        bounds.append({ i, l.startsWith(QStringLiteral("### ")) });
    }

    // Pass 2 — for each `### ` boundary emit a block; extent = next boundary
    // of any level (or EOF).
    QVector<FindingBlock> out;
    for (int bi = 0; bi < bounds.size(); ++bi) {
        if (!bounds.at(bi).isSub) continue;
        FindingBlock fb;
        fb.headingLine0 = bounds.at(bi).line0;
        fb.heading      = lines.at(fb.headingLine0);
        fb.extentEnd0   = (bi + 1 < bounds.size()) ? bounds.at(bi + 1).line0
                                                   : lines.size();
        for (int li = fb.headingLine0 + 1; li < fb.extentEnd0; ++li) {
            if (fenced.at(li)) continue;
            const auto m = idLineRe.match(lines.at(li));
            if (m.hasMatch()) {
                fb.idLine0 = li;
                QString v = m.captured(1).trimmed();
                while (v.startsWith(QLatin1Char('*'))) v.remove(0, 1);
                while (v.endsWith(QLatin1Char('*')))   v.chop(1);
                fb.idValue = v.trimmed();
                break;   // first matching line wins
            }
        }
        out.append(fb);
    }
    return out;
}

// ANTS-3504 — a roadmap bullet's ship-date: the ISO date on the LAST body line
// beginning (after indent) with a `Resolved` marker, the date with or without
// parentheses (`Resolved (2026-07-09):` and `Resolved 2026-05-29:` both occur).
// MultilineOption anchors `^` at each body line; the last match wins (a bullet
// may carry earlier Progress/Resolved updates). "" when nothing matches — a
// mid-line `… . Resolved <date> by …` or `Resolved as of <date>` is a graceful
// miss (dateless fallback), per docs/specs/ANTS-3504-ship-date-stamp-shipped-feedback.md § 2.1.
QString shipDateFromRoadmapBody(const QString &roadmapBulletBody) {
    static const QRegularExpression re(
        QStringLiteral(R"(^\s*Resolved\s+\(?(\d{4}-\d{2}-\d{2}))"),
        QRegularExpression::MultilineOption);
    QString last;
    auto it = re.globalMatch(roadmapBulletBody);
    while (it.hasNext()) last = it.next().captured(1);
    return last;
}

// ANTS-4646(b) — rewrite the H1's project name, preserving the file's own
// prefix casing. The corpus carries both "Ants MCP feedback" and
// "Ants MCP Feedback"; this renames a project, it does not normalise a corpus.
SetTitleResult setTitle(const QString &content, const QString &projectTitle) {
    SetTitleResult out;
    out.newContent = content;
    out.newTitle   = projectTitle.trimmed();

    QStringList lines = content.split(QLatin1Char('\n'));
    int h1 = -1;
    for (const Boundary &b : scanBoundaries(lines)) {
        // scanBoundaries already skips fenced regions, so a `# ` inside a code
        // block cannot be picked up here.
        if (b.text.startsWith(QStringLiteral("# "))) { h1 = b.line0; break; }
    }
    if (h1 < 0) {
        // Never invent one: the format fixes the H1's position, and a guess
        // would put it somewhere the reader does not expect.
        out.code = QStringLiteral("no_h1");
        return out;
    }

    const QString line = lines.at(h1);
    static const QString kDash = QString::fromUtf8("\xE2\x80\x94");   // —
    // ANTS-6624 — the FIRST dash: the prefix holds none, and a project title
    // may hold its own.
    const int dash = line.indexOf(kDash);
    const QString rebuilt = dash >= 0
        ? line.left(dash + kDash.size()) + QLatin1Char(' ') + out.newTitle
        : QStringLiteral("# Ants MCP Feedback ") + kDash + QLatin1Char(' ')
              + out.newTitle;
    out.oldTitle = dash >= 0
        ? line.mid(dash + kDash.size()).trimmed()
        : line.mid(2).trimmed();

    if (rebuilt == line) return out;        // changed stays false — no write
    lines[h1]      = rebuilt;
    out.newContent = lines.join(QLatin1Char('\n'));
    out.changed    = true;
    return out;
}

// ANTS-3447 — assign_id. Fill ONE `### ` finding's `**Proposed ID:**` line:
// replace it (or its `_(maintainer to assign)_` placeholder / an existing id)
// with `- **Proposed ID:** <value>`, or insert that line as the finding's first
// body bullet when absent. Pure; single line replace or insert; no roadmap, no
// marker touch. The wrapper (cmdFeedbackLog) validates the request shape
// (hasIds XOR hasClosure, ^ANTS-[0-9]+$ ids, newline-folded closure) and owns
// the atomic write. Gates + invariants: docs/specs/ANTS-3447-feedback-log-op-assign-id.md.
AssignResult assignId(const QString &content, const AssignTarget &target) {
    AssignResult res;
    const QStringList lines = content.split(QLatin1Char('\n'));
    const QVector<FindingBlock> blocks = enumerateFindingBlocks(lines);

    // Resolve the target `### ` finding — compact_shipped's gate SHAPE
    // (ANTS-3421 § 2.3) over the `### ` enumerator (spec § 2.2 step 1 / INV-4):
    // heading_line pins a repeated heading; a bare heading matching > 1 block is
    // target_ambiguous (+ candidates); 0 matches is target_not_found.
    const QString want = target.heading.trimmed();
    const auto notFound = [&] {
        res.code = QStringLiteral("target_not_found");
        for (const FindingBlock &b : blocks) res.headings.append(b.heading.trimmed());
        res.newContent = content;
        return res;
    };
    int idx = -1;   // index into `blocks`
    if (target.headingLine > 0) {
        const int wantLine0 = target.headingLine - 1;
        for (int k = 0; k < blocks.size(); ++k)
            if (blocks.at(k).headingLine0 == wantLine0) { idx = k; break; }
        // heading_line must name a `### ` heading equal to `heading`.
        if (idx < 0 ||
            (!want.isEmpty() && blocks.at(idx).heading.trimmed() != want))
            return notFound();
    } else {
        QVector<int> matches;
        for (int k = 0; k < blocks.size(); ++k)
            if (blocks.at(k).heading.trimmed() == want) matches.append(k);
        if (matches.isEmpty()) return notFound();
        if (matches.size() > 1) {
            res.code = QStringLiteral("target_ambiguous");
            for (int k : matches)
                res.candidates.append(blocks.at(k).headingLine0 + 1);
            res.newContent = content;
            return res;
        }
        idx = matches.first();
    }

    const FindingBlock &fb = blocks.at(idx);
    res.heading = fb.heading;
    res.line    = fb.headingLine0 + 1;   // input coordinate (INV-2)
    res.value   = target.value;

    // Canonical form — byte-identical prefix to renderFindingBlock's, so the
    // enumerator + compact_resolved recognise the line (INV-3).
    const QString canonical =
        QStringLiteral("- **Proposed ID:** ") + target.value;

    QStringList outLines = lines;
    int idPos = -1;   // final index of the id line in outLines
    if (fb.idLine0 >= 0) {
        // Replace the finding's FIRST `**Proposed ID:**` line in place (any
        // stray second one is left as-is). A byte-identical assignment is a
        // harmless no-op here; the overall `changed` flag is decided by the
        // final content comparison below so a note-only change still commits.
        res.inserted = false;
        outLines[fb.idLine0] = canonical;
        idPos = fb.idLine0;
    } else {
        // No id line — insert as the first body bullet: directly under the
        // heading, or after a single blank line following it (preserve the
        // heading → blank → bullets layout, parity with migrate_v2 § 2.2 pass 2).
        // No finding-shaped gate: the maintainer named this block explicitly.
        res.inserted = true;
        int at0 = fb.headingLine0 + 1;
        if (at0 < lines.size() && lines.at(at0).trimmed().isEmpty()) ++at0;
        outLines.insert(at0, canonical);
        idPos = at0;
    }

    // ANTS-3571 — the documented `note` param was silently dropped. Render it
    // as a single `- **Note:** <note>` bullet directly under the Proposed ID
    // line (the wrapper folds newlines to spaces, so it stays one line).
    // Replace an existing note bullet in the SAME finding rather than append,
    // so a re-assign with the same id+note is a byte-identical no-op (INV-8).
    if (!target.note.isEmpty()) {
        const QString canonNote =
            QStringLiteral("- **Note:** ") + target.note;
        static const QRegularExpression noteRe(
            QStringLiteral("^- \\*\\*note:\\*\\*"),
            QRegularExpression::CaseInsensitiveOption);
        const int shift   = res.inserted ? 1 : 0;  // an id insert shifted the tail
        const int bodyEnd = fb.extentEnd0 + shift;  // exclusive, outLines coords
        int noteLine = -1;
        for (int li = fb.headingLine0 + 1;
             li < bodyEnd && li < outLines.size(); ++li) {
            if (li == idPos) continue;              // never the id line
            if (noteRe.match(outLines.at(li)).hasMatch()) { noteLine = li; break; }
        }
        if (noteLine >= 0) outLines[noteLine] = canonNote;   // replace in place
        else               outLines.insert(idPos + 1, canonNote);
        res.noteWritten = true;
    }

    res.newContent = outLines.join(QLatin1Char('\n'));
    // INV-8 idempotency spans BOTH the id line and the note bullet: `changed`
    // is the final byte comparison, so an unchanged file skips the write.
    res.changed    = (res.newContent != content);
    res.bytesDelta = static_cast<long>(res.newContent.toUtf8().size())
                   - static_cast<long>(content.toUtf8().size());
    return res;
}

}  // namespace FeedbackFile
