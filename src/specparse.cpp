// ANTS-3665 — see specparse.h. Moved from remotecontrol.cpp's
// anonymous namespace.

#include "specparse.h"

#include "markdownscan.h"

#include <QJsonArray>
#include <QList>
#include <QPair>
#include <QRegularExpression>
#include <QSet>
#include <QStringList>
#include <QVector>

#include <algorithm>   // ANTS-3799 — stable_sort over the merged invariant list

namespace SpecParse {

bool isHeaderBlockEnd(const QString &line) {
    static const QRegularExpression blockEndRe(QStringLiteral(R"(^##\s)"));
    return blockEndRe.match(line).hasMatch();
}

bool endsFieldValue(const QString &line) {
    // A field marker at the start of a line: `**<name>:**`. The name may not
    // contain `*` or `:`, which is what keeps an inline bold run from opening
    // a field mid-value.
    static const QRegularExpression markerRe(
        QStringLiteral(R"(^\*\*[^*:]+:\*\*)"));
    // Not MarkdownScan::atxHeading: ANTS-3785 § 2.1 rules out its indent.
    static const QRegularExpression headingRe(QStringLiteral(R"(^#{1,6}\s)"));
    return line.trimmed().isEmpty() || markerRe.match(line).hasMatch() ||
           headingRe.match(line).hasMatch();
}

FieldExtent headerField(const QStringList &lines, const QString &name) {
    const QRegularExpression wantRe(
        QStringLiteral(R"(^\*\*)") + QRegularExpression::escape(name) +
        QStringLiteral(R"(:\*\*\s*(.*)$)"));

    // Bound the search to the header block (see the header comment). The
    // predicate is shared with docsindex.cpp — ANTS-3786. ANTS-7114 — a fenced
    // line is neither the block end nor a field, as spec_lint's
    // checkHeaderBlock reads the block.
    MarkdownScan::FenceTracker tracker;
    QVector<bool> fence;
    int limit = lines.size();
    for (int i = 0; i < lines.size(); ++i) {
        fence.append(tracker.feed(lines.at(i)));
        if (!fence.last() && isHeaderBlockEnd(lines.at(i))) { limit = i; break; }
    }

    for (int i = 0; i < limit; ++i) {
        if (fence.at(i)) continue;
        const auto m = wantRe.match(lines.at(i));
        if (!m.hasMatch()) continue;

        FieldExtent e;
        e.line = i;
        QStringList parts;
        const QString head = m.captured(1).trimmed();
        if (!head.isEmpty()) parts << head;

        int j = i + 1;
        for (; j < limit && !endsFieldValue(lines.at(j)); ++j)
            parts << lines.at(j).trimmed();
        e.lineCount = j - i;
        e.value = parts.join(QLatin1Char(' '));
        return e;
    }
    return {};
}

// ANTS-3676 — flat-offset mask of every inline code span in `text`.
//
// The clause marker was located by its first occurrence, so a spec that
// DISCUSSES the marker — which it must, to define the check that reads it —
// was cut at the mention: the prose before became `body` and the prose after
// became `test_surface`. spec_lint's own invariant_no_test check consumes
// this parser, so it read a corrupt surface on exactly the specs most likely
// to talk about spec format.
//
// MarkdownScan reports line/col and this parser works on flat offsets into
// one string, so the conversion is the whole of this helper. The mask covers
// a span's CONTENT: a marker cannot hide inside a backtick run, and the
// content is what must not be searched.
static QVector<bool> inlineCodeMask(const QString &text) {
    const QStringList lines = text.split(QLatin1Char('\n'));
    QVector<int> lineStart(lines.size(), 0);
    int acc = 0;
    for (int i = 0; i < lines.size(); ++i) {
        lineStart[i] = acc;
        acc += lines.at(i).size() + 1;   // + the '\n' that split() removed
    }

    QVector<bool> mask(text.size(), false);
    const QVector<bool> fence = MarkdownScan::fenceMask(lines);
    for (const auto &s : MarkdownScan::codeSpans(lines, fence)) {
        const int from = lineStart.value(s.startLine) + s.startCol;
        const int to   = lineStart.value(s.endLine) + s.endCol;
        for (int i = qMax(0, from); i < to && i < mask.size(); ++i)
            mask[i] = true;
    }
    return mask;
}

// ANTS-3665 — lift the `*Test:*` clause out of a bullet-form invariant body
// and return it; `invBody` keeps the rest. Empty when the body declares no
// clause. specs.md § 6 promises `test_surface` from BOTH forms, but only the
// table branch delivered it, so every bullet-form spec — which is nearly all
// of them — returned the clause buried in `body` and the field absent.
// ANTS-3662's `invariant_no_test` check cannot be asked of a parser that
// never extracts one.
//
// The clause ends at its PARAGRAPH, not at the end of the invariant. Bullets
// here routinely carry further paragraphs arguing why the invariant is shaped
// as it is; that prose is about the invariant, not about how to test it. It
// stays in `body`, which is why this splices the clause out rather than
// truncating at it — nothing is lost either way.
static QString takeTestClause(QString &invBody) {
    static const QRegularExpression testRe(
        QStringLiteral(R"(\*Test:\*\s*)"));
    // ANTS-3676 — the first marker OUTSIDE an inline code span. A quoted
    // mention is the document talking about the marker, not declaring one.
    // ANTS-5758 — the clause also ends at a *Breaks when:* (or an older
    // spec's *Broken by:*) marker. specs.md § 7's skeleton puts it on the
    // next line of the same paragraph, and lifting it into test_surface made
    // command_test_no_expectation read the breaking condition as the
    // command's result.
    static const QRegularExpression breaksRe(
        QStringLiteral(R"(\*(?:Breaks when|Broken by):\*)"));
    const QVector<bool> quoted = inlineCodeMask(invBody);
    QRegularExpressionMatch testM;
    auto tit = testRe.globalMatch(invBody);
    while (tit.hasNext()) {
        const auto m = tit.next();
        if (!quoted.value(m.capturedStart())) {
            testM = m;
            break;
        }
    }
    if (!testM.hasMatch()) return QString();

    const int clauseFrom = testM.capturedEnd();
    const int para = invBody.indexOf(QStringLiteral("\n\n"), clauseFrom);
    int clauseTo = para >= 0 ? para : invBody.size();
    auto mit = breaksRe.globalMatch(invBody, clauseFrom);
    while (mit.hasNext()) {
        const auto m = mit.next();
        if (m.capturedStart() >= clauseTo) break;
        if (!quoted.value(m.capturedStart())) {
            clauseTo = m.capturedStart();
            break;
        }
    }
    const QString testSurface =
        invBody.mid(clauseFrom, clauseTo - clauseFrom).trimmed();

    // The rest: the prose before the clause, then any paragraphs after it.
    QString head = invBody.left(testM.capturedStart()).trimmed();
    const QString tail = invBody.mid(clauseTo).trimmed();
    if (!tail.isEmpty()) {
        if (!head.isEmpty()) head += QStringLiteral("\n\n");
        head += tail;
    }
    invBody = std::move(head);
    return testSurface;
}

InvariantsSection invariantsSection(const QString &body) {
    // ANTS-4115 — the heading's TEXT must CONTAIN the word "invariants"; it need
    // not BEGIN with it. OneUp writes `## 5. Correctness invariants` in all 13 of
    // its specs and the anchored form matched none of them, so the section was
    // never located and every bullet under it was invisible — invariants:[]
    // beside possible_untabled_invariants:9, the parser reporting that it can see
    // them and will not return them. Strict-first keeps the old choice on a
    // document carrying both a real Invariants section and a heading that merely
    // mentions one (`## Why these invariants matter`), where the loose form alone
    // would take whichever came first.
    // ANTS-6613 — the word matches in any case, as spec_log's
    // findSectionHeading does: an `## INVARIANTS` section that append_inv
    // writes into must be one its duplicate guard reads.
    static const QRegularExpression hdrRe(
        QStringLiteral(R"(^(#{2,3})\s+(?:\d+\.\s+)?invariants\b.*$)"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression hdrLooseRe(
        QStringLiteral(R"(^(#{2,3})\s+(?:\d+\.\s+)?.*\binvariants\b.*$)"),
        QRegularExpression::CaseInsensitiveOption);
    // Section ends at the next `## ` heading and no other: a `### Invariants`
    // section is not ended by a following `###`.
    static const QRegularExpression nextHdrRe(QStringLiteral(R"(^##\s+\S)"));

    // ANTS-6972 — a heading inside a fenced block is an example, not the
    // section, and does not end it: the same fenceMask spec_log's section
    // finders walk.
    const QStringList lines = body.split(QLatin1Char('\n'));
    const QVector<bool> fence = MarkdownScan::fenceMask(lines);
    QVector<int> lineStart(lines.size(), 0);
    for (int i = 1; i < lines.size(); ++i)
        lineStart[i] = lineStart[i - 1] + static_cast<int>(lines.at(i - 1).size()) + 1;
    const auto firstLine = [&](const QRegularExpression &re, int from) {
        for (int i = from; i < lines.size(); ++i)
            if (!fence.at(i) && re.match(lines.at(i)).hasMatch()) return i;
        return -1;
    };

    InvariantsSection out;
    const QRegularExpression *form = &hdrRe;
    int hdr = firstLine(hdrRe, 0);
    if (hdr < 0) {
        form = &hdrLooseRe;
        hdr = firstLine(hdrLooseRe, 0);
    }
    if (hdr < 0) return out;
    out.headingStart = lineStart.at(hdr);
    out.start        = lineStart.at(hdr) + static_cast<int>(lines.at(hdr).size());
    const int next = firstLine(nextHdrRe, hdr + 1);
    out.end = next >= 0 ? lineStart.at(next) : static_cast<int>(body.size());
    // ANTS-7114 — a heading of the same form outside the section is a rival.
    out.headingCount = 1;
    if (next >= 0)
        for (int i = firstLine(*form, next); i >= 0; i = firstLine(*form, i + 1))
            ++out.headingCount;
    return out;
}

QJsonObject parseSpecBody(const QString &body) {
    QJsonObject out;
    QString title, status, kind;

    // Title: first line starting with `# <PREFIX>-NNNN — title` or
    // `# <PREFIX>-NNNN - title`. Tolerate either em-dash or hyphen.
    // ANTS-3356 — generalised the `ANTS-` prefix to any `<PREFIX>-NNNN`
    // (e.g. `# DOOM-0009 — Path tracer`) so non-Ants spec titles parse;
    // the id arm is non-greedy-anchored by the `-[0-9]+` + separator.
    static const QRegularExpression titleRe(
        QStringLiteral(R"(^#\s+[A-Za-z][A-Za-z0-9_-]*-[0-9]+\s*[—\-]\s*(.+?)\s*$)"),
        QRegularExpression::MultilineOption);
    const auto titleM = titleRe.match(body);
    if (titleM.hasMatch()) title = titleM.captured(1);

    // Metadata: the `**Status:**` / `**Kind:**` header fields. ANTS-3785 —
    // both may wrap onto continuation lines, so the extent rule owns where each
    // one ends; matching a single line here truncated the wrapped-Status
    // majority (ANTS-3672) — `tools/spec-header-survey.py` measures the share,
    // which is not transcribed here because it drifts on every new spec
    // (ANTS-3789). Costs one split of the body, which this function is the only
    // caller of.
    const QStringList bodyLines = body.split(QLatin1Char('\n'));
    const FieldExtent statusExtent = headerField(bodyLines, QStringLiteral("Status"));
    if (statusExtent.found()) status = statusExtent.value;
    const FieldExtent kindExtent = headerField(bodyLines, QStringLiteral("Kind"));
    if (kindExtent.found()) kind = kindExtent.value;

    out["title"]  = title;
    out["status"] = status;
    out["kind"]   = kind;

    // Locate the Invariants section. Accept `## N. Invariants`,
    // `## Invariants`, `### Invariants`, in any case.
    QJsonArray invariants;
    const InvariantsSection sec = invariantsSection(body);
    if (sec.start >= 0) {
        const int sectionStart = sec.start;
        const int sectionEnd   = sec.end;
        const QString section = body.mid(sectionStart,
                                         sectionEnd - sectionStart);

        // (a) Table-form rows: `| INV-N | body | test_surface |`.
        //
        // HORIZONTAL whitespace only between the cells (ANTS-3683). `\s` matches
        // a newline, so the original `\s*` let one match span two rows: on a
        // MALFORMED two-column table (`| INV-1 | a rule |`) the third group
        // swallowed the following line, returning one invariant whose
        // test_surface was literally `| INV-2 | another` — and consuming INV-2,
        // so it vanished from the list entirely. A well-formed three-column
        // table masked it, because the lazy groups close on the same line first.
        // Found by ANTS-3662's `invariant_no_test` check, which is exactly the
        // defect it exists to report.
        //
        // ANTS-6613 — a cell is `.+?` that never splits an escaped `\|`, so it
        // agrees with MarkdownScan::tableCells: in `| INV-1 | a \| b | t |`
        // the body is `a \| b`, not `a \`. Without a `\|` it is plain `.+?`.
        static const QString cell = QStringLiteral(R"(((?:\\\||(?!\\\|).)+?))");
        static const QRegularExpression tableRe(
            QStringLiteral(R"(^\|[ \t]*()") + SpecParse::invIdPattern() +
                QStringLiteral(R"()[ \t]*\|[ \t]*)") + cell +
                QStringLiteral(R"([ \t]*\|[ \t]*)") + cell +
                QStringLiteral(R"([ \t]*\|[ \t]*$)"),
            QRegularExpression::MultilineOption);
        // ANTS-3799 — both forms are parsed and merged by document position,
        // rather than the bullet branch being skipped whenever the table branch
        // matched anything. The old short-circuit made ONE `| INV-N | .. | .. |`
        // row anywhere in the section suppress every bullet invariant in it:
        // they vanished from this list, so spec_lint read an empty
        // `test_surface` for each and reported `invariant_no_test`, while its
        // independent anchor scan still knew they existed. Reported by finbreak
        // against a spec with 11 bullet invariants and a `### Withdrawn
        // invariants` summary table — 11 false findings on a conforming doc,
        // arriving at the top of a /cold-eyes run as unchallengeable fact.
        //
        // Recording withdrawn invariants as an `Id | Withdrawn | Now` table is
        // the obvious form for that content and the permanent-id rule in
        // specs.md pushes authors toward it, so the two forms coexisting in one
        // document is a shape to support, not to forbid.
        QList<QPair<int, QJsonObject>> byPosition;   // section offset -> invariant

        auto it = tableRe.globalMatch(section);
        while (it.hasNext()) {
            const auto m = it.next();
            QJsonObject inv;
            inv["id"]           = m.captured(1);
            inv["body"]         = m.captured(2);
            inv["test_surface"] = m.captured(3);
            byPosition.append({static_cast<int>(m.capturedStart()), inv});
        }

        // (b) Bullet-form: `- **INV-N** — body...`, multi-line until the
        // next `- **INV-` bullet or ATX heading. A blank line does not end
        // it: later paragraphs stay in `body` (see the *Test:* note below).
        {
            // Split on the bullet anchor — capture group keeps the
            // INV-N marker, then accumulate body lines until the
            // next anchor.
            //
            // The separator may sit on the next line only when it is `—` or
            // `:`; a `-` must be on the marker's own line, and the trailing
            // whitespace never crosses a newline. A `\s*` there let an
            // empty-bodied `- **INV-1**` eat the next line's `- ` so the
            // following `- **INV-2**` was never matched. The body is taken
            // from the match end and trimmed, so one that starts on the next
            // line reads the same.
            static const QRegularExpression bulletStartRe(
                QLatin1Char('^') + SpecParse::invBulletAnchorPattern() +
                    QStringLiteral(R"((?:[ \t]*[-/]|\s*[—–:])?[ \t]*)"),
                QRegularExpression::MultilineOption);
            auto bit = bulletStartRe.globalMatch(section);
            QList<QPair<QString, int>> starts;  // id, position-after-marker
            QList<int> markerAt;                // where each bullet's line begins
            QList<bool> boldStillOpen;          // the title is inside the bold
            while (bit.hasNext()) {
                const auto m = bit.next();
                starts.append({m.captured(1), m.capturedEnd()});
                markerAt.append(static_cast<int>(m.capturedStart()));
                boldStillOpen.append(m.captured(0).count(QStringLiteral("**")) == 1);
            }
            for (int i = 0; i < starts.size(); ++i) {
                const int from = starts[i].second;
                // The body ends at the newline before the next bullet. Taken
                // from the anchor's own match: a literal "\n- **INV-" search
                // missed a next bullet the anchor admits (`-  **INV-2**`, two
                // spaces) and let this body run on through it.
                const int to = (i + 1 < starts.size())
                                   ? markerAt[i + 1] - 1
                                   : section.size();
                // `>=`: an empty-bodied bullet's match ends exactly at the
                // newline before the next one (to == from), and its body is
                // empty, not the rest of the section.
                const int end = to >= from ? to : section.size();
                // ANTS-3697 — a bullet-form body also ends at the next ATX
                // heading. A heading can never be a continuation of a bullet,
                // so this needs no lookahead and cannot truncate a legitimate
                // multi-paragraph body. Without it the invariant immediately
                // preceding a subheading swallowed the heading and the prose
                // under it — and the pattern that triggers it, grouping
                // withdrawn invariants under their own `###`, is what the
                // permanent-id rule in specs.md pushes authors toward.
                // takeTestClause below inherits the clamp, since it operates
                // on whatever this body turned out to be.
                // Column 0 only, unlike MarkdownScan::atxHeading: a body's
                // continuation lines are indented.
                static const QRegularExpression headingRe(
                    QStringLiteral(R"(^#{1,6}\s)"),
                    QRegularExpression::MultilineOption);
                const auto hm = headingRe.match(section, from);
                const int stop = (hm.hasMatch() && hm.capturedStart() < end)
                                     ? hm.capturedStart()
                                     : end;
                QString invBody = section.mid(from, stop - from).trimmed();
                // ANTS-6046 — `- **INV-N — title.** prose`: the title is part
                // of the claim, and the marker closing its bold is not.
                if (boldStillOpen[i]) {
                    const int close = invBody.indexOf(QStringLiteral("**"));
                    if (close >= 0) {
                        invBody.remove(close, 2);
                        invBody = invBody.trimmed();
                    }
                }

                const QString testSurface = takeTestClause(invBody);

                QJsonObject inv;
                inv["id"]   = starts[i].first;
                inv["body"] = invBody;
                // Omitted, never empty-string: absence is what says "this
                // invariant has no test surface" (see specparse.h).
                if (!testSurface.isEmpty()) inv["test_surface"] = testSurface;
                byPosition.append({from, inv});
            }
        }

        // ANTS-3799 — emit in document order, first occurrence of an id
        // winning. Position order matters because the two forms are now
        // interleaved: a document whose live invariants are bullets and whose
        // withdrawn ones are a table must come back in the order a reader sees,
        // not tables-then-bullets. First-wins is the dedup rule for the case
        // where an id appears in both forms; whichever the author wrote first
        // is the live one, and the other is the tombstone.
        std::stable_sort(byPosition.begin(), byPosition.end(),
                         [](const QPair<int, QJsonObject> &a,
                            const QPair<int, QJsonObject> &b) {
                             return a.first < b.first;
                         });
        QSet<QString> emitted;
        for (const auto &p : std::as_const(byPosition)) {
            const QString id = p.second.value(QStringLiteral("id")).toString();
            if (emitted.contains(id)) continue;
            emitted.insert(id);
            invariants.append(p.second);
        }
    }

    // ANTS-3569 — surface invariants declared inline in prose (outside the
    // recognized table/bullet forms, e.g. `**Invariant (INV-N): ...**`) so a
    // caller trusting invariants_count knows the structured list may be
    // incomplete. Count distinct INV-N tokens present in the spec body but
    // absent from the structured list. Inline prose is not the sanctioned
    // form (specs.md § bullet form), so we hint rather than parse every shape.
    QSet<QString> structuredInvIds;
    for (const auto &v : invariants)
        structuredInvIds.insert(v.toObject().value(QStringLiteral("id")).toString());
    // ANTS-4107 — a sub-lettered id (INV-3b) is its own invariant, not text
    // inside INV-3. It is matched with the plain-numbered form in both structured
    // branches above, so a /cold-eyes split is returned as an entry of its own
    // rather than absorbed into the body of the invariant before it. The trailing
    // lookahead keeps `INV-3` inside a longer word from reading as `INV-3b`.
    static const QRegularExpression invTokenRe(
        SpecParse::invIdPattern() + QStringLiteral("(?![A-Za-z0-9])"));
    QSet<QString> untabledInvIds;
    auto invTokIt = invTokenRe.globalMatch(body);
    while (invTokIt.hasNext()) {
        const QString id = invTokIt.next().captured(0);
        if (!structuredInvIds.contains(id)) untabledInvIds.insert(id);
    }

    out["invariants"]                   = invariants;
    out["invariants_count"]             = invariants.size();
    out["possible_untabled_invariants"] = untabledInvIds.size();
    return out;
}

}  // namespace SpecParse
