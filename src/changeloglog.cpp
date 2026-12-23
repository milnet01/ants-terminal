// ANTS-1548: see changeloglog.h.

#include "changeloglog.h"
#include "markdownscan.h"       // ANTS-5108
#include "wrapmatch.h"          // ANTS-5246
#include <QRegularExpression>   // ANTS-4629
#include <QDate>

#include <QStringList>
#include <QVector>

#include <algorithm>
#include <limits>

namespace ChangelogLog {

// Canonical Keep-a-Changelog category order (spec § sections).
// Public since ANTS-3533 (declared in changeloglog.h) so changelog_query
// can reuse it for the `bad_category` `accepted[]` echo.
const QStringList &canonicalCategories() {
    static const QStringList v = {
        QStringLiteral("Added"),   QStringLiteral("Changed"),
        QStringLiteral("Deprecated"), QStringLiteral("Removed"),
        QStringLiteral("Fixed"),   QStringLiteral("Security"),
    };
    return v;
}

QString kindToCategory(const QString &kind) {
    // Added — net-new surface.
    if (kind == QLatin1String("feature") ||
        kind == QLatin1String("implement") ||
        kind == QLatin1String("enhancement")) {
        return QStringLiteral("Added");
    }
    // Fixed — bug / regression / audit / review fixes.
    if (kind == QLatin1String("fix") ||
        kind == QLatin1String("doc-fix") ||
        kind == QLatin1String("audit-fix") ||
        kind == QLatin1String("review-fix")) {
        return QStringLiteral("Fixed");
    }
    // Security — its own Keep-a-Changelog category.
    if (kind == QLatin1String("security")) {
        return QStringLiteral("Security");
    }
    // Everything else (refactor/perf/optimize/chore/test/doc/release/
    // package/marketing/ux/investigate/research/accessibility) is a
    // change to existing behaviour.
    return QStringLiteral("Changed");
}

bool inheritsLaymanBody(const QString &category, const QString &kind) {
    return !(category == QLatin1String("Fixed")
             && kindToCategory(kind) == QLatin1String("Fixed"));
}

bool isValidCategory(const QString &category) {
    return canonicalCategories().contains(category);
}

QString canonicalCategory(const QString &name) {
    for (const QString &c : canonicalCategories())
        if (c.compare(name, Qt::CaseInsensitive) == 0) return c;
    return QString();
}

bool isReleaseDateSeparator(QChar c) {
    return c == QChar(0x2014) || c == QChar(0x2013) || c == QLatin1Char('-') ||
           c == QLatin1Char(':');
}

bool isDatedTopic(const QString &name) {
    return name.size() >= 10 && (name.size() == 10 || name.at(10).isSpace()) &&
           QDate::fromString(name.left(10), QStringLiteral("yyyy-MM-dd")).isValid();
}

QString datedTopicCategory(const QString &name) {
    if (!isDatedTopic(name)) return QString();
    return canonicalCategory(name.mid(10).simplified().section(QLatin1Char(' '), 0, 0));
}

namespace {
// The 0-based Keep-a-Changelog order of a `### ` heading name, in any case,
// or -1 for a non-canonical heading.
int canonicalIndexCI(const QString &name) {
    return canonicalCategories().indexOf(canonicalCategory(name));
}


// ANTS-6145 — the steps every op opens with, written once. `heading` is the
// `## [Unreleased]` line (-1 when absent); `end` is the first `## ` line after
// it, or EOF, so the section is [heading+1, end).
struct UnreleasedBounds { int heading = -1; int end = -1; };
UnreleasedBounds findUnreleased(const QStringList &lines) {
    UnreleasedBounds b;
    for (int i = 0; i < lines.size(); ++i) {
        if (lines.at(i).trimmed().compare(QStringLiteral("## [Unreleased]"),
                                          Qt::CaseInsensitive) == 0) {
            b.heading = i;
            break;
        }
    }
    if (b.heading < 0) return b;
    b.end = static_cast<int>(lines.size());
    // A `## ` line inside a fence is sample text, by the fence rule the
    // reader uses.
    const QVector<bool> fenced =
        MarkdownScan::changelogFenceLines(lines, b.heading + 1, b.end);
    for (int i = b.heading + 1; i < lines.size(); ++i) {
        if (!fenced.at(i) && lines.at(i).startsWith(QStringLiteral("## "))) {
            b.end = i;
            break;
        }
    }
    return b;
}

// The two refusals more than one op returns; every result type carries
// `code` and `error`.
template <typename Result> Result refuseNotUnreleased(Result r) {
    r.code  = QStringLiteral("not_unreleased");
    r.error = QStringLiteral(
        "changelog_log: no `## [Unreleased]` heading found — the "
        "CHANGELOG must follow Keep-a-Changelog with an Unreleased "
        "section at the top");
    return r;
}
template <typename Result>
Result refuseBadCategory(Result r, const QString &category) {
    r.code  = QStringLiteral("bad_category");
    r.error = QStringLiteral(
        "changelog_log: \"%1\" is not a Keep-a-Changelog category "
        "(Added/Changed/Deprecated/Removed/Fixed/Security)")
            .arg(category);
    return r;
}
// ANTS-5108 — a `### ` heading as ChangelogQuery::parse reads one: at column
// 0, on a line fencedLines() does not mark. The writer used to match a
// trimmed line and ignore fences, so an indented or fenced `### Added`
// inside a bullet became an insert target and a normalize boundary. It does
// not check the name: a dated topic heading matches too.
bool isH3Heading(const QString &line) {
    return line.startsWith(QStringLiteral("### "));
}

// ANTS-5108 — marks each line in [from, to) that sits inside a code fence,
// fence markers included, by the reader's rules: a top-level fence opens
// and closes per MarkdownScan, and a column-0 `## [` ends one left open.
// Fence state starts closed at `from`, which is always just below a `## `
// heading. Indexed like `lines`.
QVector<bool> fencedLines(const QStringList &lines, int from, int to) {
    return MarkdownScan::changelogFenceLines(lines, from, to);
}

// ANTS-2125 — scan the Unreleased section [sectionStart, sectionEnd) for
// non-heading prose wedged between `###` category blocks. Returns the
// 1-based line of the first offending line, or -1 if the section is
// clean. Scanning starts only once the first `### ` category heading is
// seen, so a legitimate description paragraph directly under
// `## [Unreleased]` (before any category) is NOT flagged — only prose
// interleaved between or after category blocks (the stray-footer shape
// that motivated ANTS-2125) trips it. Within the category region the
// only legal non-heading content is list items and their indented
// continuations; anything else (a `---` rule, a flush-left paragraph) is
// the malformation we warn about.
//
// ANTS-4103 — two shapes it used to call malformed and should not, both
// reported attached to a SUCCESSFUL write, so they read as "the write worked
// but your file is broken" and invite a restructuring edit to a file that
// needed none:
//   • An HTML comment. It does not render, so it is not prose a reader ever
//     sees wedged between blocks. Tracked across lines so a multi-line
//     comment block is skipped whole.
//   • Prose sitting between a `### ` heading and that block's FIRST bullet.
//     That is the heading's own description — and it is exactly what this
//     verb's own op:add_subsection writes (a dated topic heading, blank,
//     flush-left body prose, blank, then the bullets), so the scanner was
//     flagging its canonical output. The stray-footer shape ANTS-2125 exists
//     for arrives AFTER a block's bullets, and still trips: its fixture puts
//     the `---` two lines below `### Added`'s bullet.
//
// ANTS-3381 — the scan is an enumerator so the relocation pass and the
// advisory share ONE copy of the rules above. `bullet` is the 0-based line
// of the nearest preceding bullet the prose can be folded into, or -1 when
// a heading of any depth sits between them: a `#### ` sub-heading does not
// end the category block (so the prose is still flagged), but folding a
// line that follows it would not place it under that bullet, so it is
// reported and left alone.
struct InterleavedProse { int line; int bullet; };   // 0-based line indices

QVector<InterleavedProse> collectInterleavedProse(const QStringList &lines,
                                                  int sectionStart,
                                                  int sectionEnd) {
    QVector<InterleavedProse> found;
    bool sawCategory = false;
    bool sawBulletInBlock = false;   // ANTS-4103 — reset at each `### `
    bool insideComment   = false;    // ANTS-4103
    int  lastBullet      = -1;       // ANTS-3381 — fold target
    const QVector<bool> fenced = fencedLines(lines, sectionStart, sectionEnd);
    for (int i = sectionStart; i < sectionEnd && i < lines.size(); ++i) {
        if (fenced.at(i)) continue;                 // ANTS-5108 — code, not prose
        const QString &raw = lines.at(i);
        const QString t = raw.trimmed();
        if (insideComment) {                        // ANTS-4103
            if (t.contains(QStringLiteral("-->"))) insideComment = false;
            continue;
        }
        if (t.startsWith(QStringLiteral("<!--"))) { // ANTS-4103
            if (!t.contains(QStringLiteral("-->"))) insideComment = true;
            continue;
        }
        if (t.isEmpty()) continue;                  // blank spacer
        // ANTS-5108 — column 0 only; an indented `#` line is a continuation.
        if (raw.startsWith(QLatin1Char('#'))) {     // any heading line
            if (isH3Heading(raw)) {
                // A dated topic's body is prose by design, as changelog_query's
                // lint reads it; only a flat category block is bullets alone.
                sawCategory      = !isDatedTopic(t.mid(4).trimmed());
                sawBulletInBlock = false;           // ANTS-4103 — new block
            }
            lastBullet = -1;                        // ANTS-3381 — barrier
            continue;
        }
        if (!sawCategory) continue;                 // preamble or dated topic
        // A list item is a `-`/`*`/`+` marker followed by a space; a bare
        // run like `---`/`***` is a thematic break (the stray-footer
        // separator), NOT a bullet, so it must still trip the advisory.
        if (t.size() >= 2 && t.at(1) == QLatin1Char(' ') &&
            (t.at(0) == QLatin1Char('-') || t.at(0) == QLatin1Char('*') ||
             t.at(0) == QLatin1Char('+'))) {
            sawBulletInBlock = true;                // ANTS-4103
            lastBullet       = i;                   // ANTS-3381
            continue;
        }
        if (raw.startsWith(QLatin1Char(' ')) ||     // indented continuation
            raw.startsWith(QLatin1Char('\t'))) continue;
        if (!sawBulletInBlock) continue;            // ANTS-4103 — block intro
        found.append({i, lastBullet});
    }
    return found;
}

int firstInterleavedProseLine(const QStringList &lines,
                              int sectionStart, int sectionEnd) {
    const auto found = collectInterleavedProse(lines, sectionStart, sectionEnd);
    return found.isEmpty() ? -1 : found.first().line + 1;  // 1-based
}

// ANTS-3416 — detect a FEATURE-GROUPED `## [Unreleased]` section: one whose
// direct `### ` children are dated topic headings
// (`### YYYY-MM-DD …`, newest-first) with `**Bold**` category
// runs (`**Fixed**`, `**Security:**`) beneath them — the MAME Curator house
// style — rather than flat Keep-a-Changelog `### <category>` blocks.
// changelog_log models `### ` as the category slot, so a flat-category
// insert here lands the entry as a sibling of the dated topics at the
// section END, breaking the every-heading-is-a-dated-topic invariant (it
// then has to be hand-deleted). Returns the 1-based line of the first
// dated-topic heading (for the refusal message), or -1 for a normal layout.
//
// All three signals are required, to keep this a precise refusal (a false
// positive would block a legitimate insert):
//   (1) ≥1 `### ` heading in the section;
//   (2) NONE of the `### ` headings is a canonical category word — a single
//       canonical heading means it is a flat (possibly messy) category
//       layout, handled by the normal insert + the ANTS-2125 advisory, not
//       feature-grouped;
//   (3) ≥1 `**Bold**` run at the start of a line, either flush-left (a category
//       run one level BELOW the topic heading) or in a list item
//       (`- **summary**`, ANTS-3803, the shape op:add_subsection writes).
//       ANTS-4946 — OR every `### ` heading is a dated topic: MAME Curator's
//       topics carry plain prose and no bold run.
//
// A dated topic is `### YYYY-MM-DD …`, by isDatedTopic, the rule
// changelog_query reads it by (ANTS-7292).
bool isDatedTopicHeading(const QString &trimmed) {
    return isDatedTopic(trimmed.mid(4).trimmed());
}

int firstFeatureGroupedTopicLine(const QStringList &lines,
                                 int sectionStart, int sectionEnd) {
    int firstTopic = -1;
    int headingCount = 0;
    int datedCount = 0;
    bool sawBoldRun = false;
    const QVector<bool> fenced = fencedLines(lines, sectionStart, sectionEnd);
    for (int i = sectionStart; i < sectionEnd && i < lines.size(); ++i) {
        if (fenced.at(i)) continue;                 // ANTS-5108
        const QString t = lines.at(i).trimmed();
        if (isH3Heading(lines.at(i))) {
            ++headingCount;
            const QString name = t.mid(4).trimmed();
            if (canonicalCategories().contains(name, Qt::CaseInsensitive))
                return -1;  // a real category heading → not feature-grouped
            if (isDatedTopicHeading(t)) ++datedCount;
            if (firstTopic < 0) firstTopic = i + 1;  // 1-based, for humans
        } else if (t.startsWith(QStringLiteral("**"))) {  // NOLINT(bugprone-branch-clone): deliberate
            sawBoldRun = true;
        } else if (t.startsWith(QStringLiteral("- **")) ||
                   t.startsWith(QStringLiteral("* **"))) {
            // ANTS-3803 (reported by Vestige) — a LIST-ITEM bold run counts.
            // ANTS-3416 tuned this detector on MAME Curator's layout, whose
            // category runs are flush-left `**Bold**` lines, so `t.startsWith
            // ("**")` was the whole test. But op:add_subsection (ANTS-3584)
            // writes `### <date> <Category> — <headline>` followed by
            // `- **summary** (id)` bullets, whose bold runs are list items —
            // the trimmed line starts `- `, sawBoldRun stayed false, and the
            // detector returned -1 on the very format this verb produces.
            //
            // The consequence was not cosmetic: with no canonical `###`
            // category heading present either, the flat insert then appended
            // the entry at the END of [Unreleased] — reported as ~10,000 lines
            // below the top of an 11,124-line file, where no reader looks.
            sawBoldRun = true;
        }
    }
    const bool allDated = datedCount == headingCount;
    return (headingCount >= 1 && (sawBoldRun || allDated)) ? firstTopic : -1;
}
}  // namespace

// ANTS-4563 — see the header. Classify by POSITION, which is the question both
// guards were really asking and neither shared.
UnreleasedShape classifyUnreleased(const QStringList &lines, int sectionStart,
                                   int sectionEnd) {
    UnreleasedShape s;
    s.unreleasedFound = true;   // the caller located the heading to get here
    const QVector<bool> fenced = fencedLines(lines, sectionStart, sectionEnd);
    for (int i = sectionStart; i < sectionEnd && i < lines.size(); ++i) {
        if (fenced.at(i) || !isH3Heading(lines.at(i))) continue;  // ANTS-5108
        const QString t = lines.at(i).trimmed();
        if (canonicalCategories().contains(t.mid(4).trimmed(),
                                           Qt::CaseInsensitive)) {
            ++s.flatCount;
            if (s.flatCategoryLine < 0) s.flatCategoryLine = i + 1;  // 1-based
        } else if (isDatedTopicHeading(t)) {
            ++s.datedCount;
            if (s.datedTopicLine < 0) s.datedTopicLine = i + 1;
        }
    }
    s.mixed = s.flatCount > 0 && s.datedCount > 0;
    s.datedLeads =
        s.datedTopicLine > 0 &&
        (s.flatCategoryLine < 0 || s.datedTopicLine < s.flatCategoryLine);
    return s;
}

UnreleasedShape classifyUnreleased(const QString &markdown) {
    const QStringList lines = markdown.split(QLatin1Char('\n'));
    const UnreleasedBounds ub = findUnreleased(lines);
    // No section is its OWN answer, not a flat one — a caller branching on
    // datedLeads must not read "absent" as "flat".
    if (ub.heading < 0) return {};
    return classifyUnreleased(lines, ub.heading + 1, ub.end);
}

QString preRenderedSummaryReason(const QString &summary, const QString &id) {
    const QString t = summary.trimmed();
    if (t.startsWith(QLatin1String("**"))) {
        return QStringLiteral(
            "summary already starts with `**`; this verb adds the emphasis, so "
            "the entry would render as `- ****...` — pass the plain text");
    }
    // A trailing `(PREFIX-NNNN)`. Matched whatever `id` holds, and not only
    // when the two agree: a summary carrying SOME id is the caller doing this
    // verb's job either way, and if they disagree the bullet is wrong twice.
    static const QRegularExpression rxTrailingId(
        QStringLiteral("\\([A-Za-z][A-Za-z0-9_-]*-\\d+\\)$"));
    if (rxTrailingId.match(t).hasMatch()) {
        return QStringLiteral(
            "summary already ends with an id in parentheses; this verb appends "
            "`id` itself, so it would appear twice — pass the plain text%1")
            .arg(id.isEmpty() ? QString()
                              : QStringLiteral(" and let `id` carry %1").arg(id));
    }
    return QString();
}

// ANTS-5108 — a value that sits on ONE line of the output. A newline in it
// escaped the bullet or heading, and a continuation starting `### ` or
// `## [` became a heading of its own. renderFindingBlock folds feedback
// titles similarly, but leaves a lone \r and does not trim.
static QString oneLine(const QString &value) {
    QString v = MarkdownScan::flattenNewlines(value);
    v.replace(QLatin1Char('\r'), QLatin1Char(' '));
    return v.trimmed();
}

QString formatBullet(const QString &summary, const QString &body,
                     const QString &id) {
    QString head = oneLine(summary);
    QString out = QStringLiteral("- **") + head + QStringLiteral("**");
    if (!id.isEmpty()) {
        out += QStringLiteral(" (") + oneLine(id) + QStringLiteral(")");
    }
    if (!body.trimmed().isEmpty()) {
        const QStringList lines = body.split(QLatin1Char('\n'));
        for (const QString &ln : lines) {
            const QString t = ln.trimmed();
            out += QLatin1Char('\n');
            if (!t.isEmpty()) out += QStringLiteral("  ") + t;
        }
    }
    return out;
}

namespace {

// ANTS-6800 — one bullet as written: its lines, and whether a blank line (or
// anything but another bullet) follows it.
struct WrittenBullet {
    QStringList lines;
    bool        gapAfter = false;
};

QList<WrittenBullet> writtenBullets(const QStringList &lines, int from, int to) {
    QList<WrittenBullet> out;
    const QVector<bool> fenced = fencedLines(lines, from, to);
    for (int i = from; i < to; ++i) {
        const QString &l = lines.at(i);
        if (fenced.at(i)) continue;
        if (l.startsWith(QStringLiteral("- "))) {
            out.append(WrittenBullet{{l}, false});
        } else if (out.isEmpty() || out.last().gapAfter) {
            continue;
        } else if (l.startsWith(QStringLiteral("  ")) && !l.trimmed().isEmpty()) {
            out.last().lines.append(l);
        } else {
            out.last().gapAfter = true;
        }
    }
    return out;
}

BulletStyle styleOf(const QList<WrittenBullet> &bullets) {
    BulletStyle st;
    if (bullets.isEmpty()) return st;
    static const QRegularExpression idThenPeriod(
        QStringLiteral(R"(\([A-Za-z][A-Za-z0-9_]{0,15}-\d+\)\.$)"));
    int bold = 0, plain = 0, idBefore = 0, widest = 0;
    bool wrapped = false;
    for (const WrittenBullet &b : bullets) {
        if (b.lines.first().startsWith(QStringLiteral("- **"))) { ++bold; continue; }
        ++plain;
        wrapped = wrapped || b.lines.size() > 1;
        for (const QString &l : b.lines) widest = std::max(widest, int(l.size()));
        if (idThenPeriod.match(b.lines.last().trimmed()).hasMatch()) ++idBefore;
    }
    st.bold = bold >= plain;
    if (!st.bold) {
        st.idBeforePeriod = idBefore * 2 > plain;
        // One short or one very long line is not a house width.
        constexpr int kNarrowestWrap = 40, kWidestWrap = 120;
        if (wrapped) st.wrap = std::clamp(widest, kNarrowestWrap, kWidestWrap);
    }
    // The last bullet's gap is the block's end, not the house style.
    int pairs = 0, gaps = 0;
    for (int i = 0; i + 1 < bullets.size(); ++i) {
        ++pairs;
        if (bullets.at(i).gapAfter) ++gaps;
    }
    if (pairs > 0) st.blankAfter = gaps * 2 >= pairs;
    return st;
}

// "- " + `text`, wrapped at `width` with two-space continuations.
QString wrapBullet(const QString &text, int width) {
    if (width <= 0) return QStringLiteral("- ") + text;
    QStringList rows;
    QString row = QStringLiteral("-");
    bool rowHasWord = false;
    for (const QString &w : text.split(QLatin1Char(' '), Qt::SkipEmptyParts)) {
        if (rowHasWord && row.size() + 1 + w.size() > width) {
            rows << row;
            row = QStringLiteral(" ");
        }
        row += QLatin1Char(' ') + w;
        rowHasWord = true;
    }
    rows << row;
    return rows.join(QLatin1Char('\n'));
}

}  // namespace

BulletStyle unreleasedBulletStyle(const QString &markdown, const QString &category) {
    const QStringList lines = markdown.split(QLatin1Char('\n'));
    const UnreleasedBounds ub = findUnreleased(lines);
    if (ub.heading < 0) return {};
    const QVector<bool> fenced = fencedLines(lines, ub.heading + 1, ub.end);  // ANTS-7292
    for (int i = ub.heading + 1; i < ub.end; ++i) {
        if (fenced.at(i) || !isH3Heading(lines.at(i))) continue;
        if (lines.at(i).trimmed().mid(4).trimmed().compare(category, Qt::CaseInsensitive) != 0)
            continue;
        int end = i + 1;
        while (end < ub.end && (fenced.at(end) || !isH3Heading(lines.at(end)))) ++end;
        const QList<WrittenBullet> own = writtenBullets(lines, i + 1, end);
        if (!own.isEmpty()) return styleOf(own);
        break;
    }
    return styleOf(writtenBullets(lines, ub.heading + 1, ub.end));
}

QString formatBullet(const QString &summary, const QString &body,
                     const QString &id, const BulletStyle &style) {
    if (style.bold) return formatBullet(summary, body, id);
    QString text = oneLine(summary);
    const QString tag = oneLine(id);
    if (!tag.isEmpty()) {
        if (style.idBeforePeriod && text.endsWith(QLatin1Char('.')))
            text = text.chopped(1) + QStringLiteral(" (") + tag + QStringLiteral(").");
        else
            text += QStringLiteral(" (") + tag + QStringLiteral(")");
    }
    QString out = wrapBullet(text, style.wrap);
    if (!body.trimmed().isEmpty()) {
        for (const QString &ln : body.split(QLatin1Char('\n'))) {
            const QString t = ln.trimmed();
            out += QLatin1Char('\n');
            if (!t.isEmpty()) out += QStringLiteral("  ") + t;
        }
    }
    return out;
}

namespace {
// Puts `content` under `### <category>` in lines[from, to), the one placement
// rule the entry insert and the dated release merge share. An existing
// heading, in any case, takes it at the top of its block, below the heading's
// blank spacer; `blankAfter` adds a blank line after it. Otherwise a new
// heading goes before the first later-ordered category heading, or at `to`,
// with a blank line above it when the line there is not blank.
struct CategoryPlacement { int contentAt = -1; bool created = false; };
CategoryPlacement placeUnderCategory(QStringList &lines, int from, int to,
                                     const QString &category,
                                     const QStringList &content, bool blankAfter) {
    // ANTS-7292 — matched in any case and written in its canonical spelling;
    // a non-category is never placed, or it would match the first
    // non-canonical heading (a dated topic), which also orders as -1.
    const int wantOrder = canonicalIndexCI(category);
    if (wantOrder < 0) return {};
    int catHeading = -1;
    int laterHeading = -1;
    const QVector<bool> fenced = fencedLines(lines, from, to);
    for (int i = from; i < to; ++i) {
        if (fenced.at(i) || !isH3Heading(lines.at(i))) continue;  // ANTS-5108
        const int ord = canonicalIndexCI(lines.at(i).trimmed().mid(4).trimmed());
        if (ord == wantOrder) { catHeading = i; break; }
        if (ord > wantOrder && laterHeading < 0) laterHeading = i;
    }
    CategoryPlacement p;
    QStringList insert;
    int at;
    if (catHeading >= 0) {
        at = catHeading + 1;
        if (at < to && lines.at(at).trimmed().isEmpty()) ++at;
        p.contentAt = at;
        insert = content;
        if (blankAfter) insert.append(QString());
    } else {
        at = laterHeading >= 0 ? laterHeading : to;
        if (at > 0 && !lines.at(at - 1).trimmed().isEmpty()) insert.append(QString());
        insert.append(QStringLiteral("### ") + canonicalCategories().at(wantOrder));
        insert.append(QString());
        p.contentAt = at + int(insert.size());
        p.created = true;
        insert += content;
        insert.append(QString());
    }
    for (int k = 0; k < insert.size(); ++k) lines.insert(at + k, insert.at(k));
    return p;
}
}  // namespace

InsertResult insertUnreleasedEntry(const QString &markdown,
                                   const QString &category,
                                   const QString &bulletBlock,
                                   bool blankAfter) {
    InsertResult r;
    if (!isValidCategory(category)) return refuseBadCategory(r, category);

    QStringList lines = markdown.split(QLatin1Char('\n'));

    // Locate `## [Unreleased]` and bound its section [unrel+1, sectionEnd).
    const UnreleasedBounds ub = findUnreleased(lines);
    if (ub.heading < 0) return refuseNotUnreleased(r);
    const int unrel = ub.heading;
    int sectionEnd = ub.end;

    // ANTS-3416 — refuse a FEATURE-GROUPED section (dated `### ` topics +
    // `**Bold**` category runs, not flat Keep-a-Changelog categories). A
    // flat-category insert would land the entry as a sibling of the dated
    // topics at the section END, breaking the house style — so refuse and
    // let the caller hand-edit from the start rather than delete + re-add.
    const int topicLine =
        firstFeatureGroupedTopicLine(lines, unrel + 1, sectionEnd);
    if (topicLine > 0) {
        r.code = QStringLiteral("feature_grouped_section");
        r.error = QStringLiteral(
            "changelog_log: `## [Unreleased]` is feature-grouped — its "
            "`### ` subsections are topics (first at line %1), not "
            "Keep-a-Changelog categories, with `**Bold**` category runs "
            "beneath. A flat `### %2` insert would land as a sibling of the "
            "topics at the section end, breaking the house style. "
            // ANTS-4355 — the hint used to describe a THIRD heading shape
            // (`### <id> — <topic> (<date>)`) that neither this verb nor
            // changelog-format.md ever emits, so a caller who followed it
            // produced a section the writer would not have written. Name the
            // op instead: it renders the shape itself, and this is the moment
            // a caller has just been told to hand-edit, which is when a wrong
            // shape is most likely to be adopted.
            "Use op:\"add_subsection\" instead — it writes the dated-topic "
            "form this section uses (`### <date> <Category> — <headline>`). "
            "To hand-edit, copy that shape exactly.")
            .arg(topicLine).arg(category);
        return r;
    }

    // ANTS-4563 — refuse a MIXED section whose dated topics LEAD. The guard
    // above cannot see it: firstFeatureGroupedTopicLine is a PRESENCE test and
    // returns -1 the moment any `### ` heading is a canonical category word, so
    // one legacy `### Added` in the tail declassified the whole section. The
    // flat insert then found a category heading IN that tail and appended
    // there — measured on Vestige at ~10,900 lines below the newest entry, with
    // ok:true, which is why two entries had to be undone by hand.
    //
    // Refused HERE rather than only at the verb, so no direct caller can bury
    // an entry. op:"add" and every op:"add_batch" entry still WRITE — the verb
    // routes them to insertUnreleasedSubsection (ANTS-5098), which inserts at
    // the TOP among the dated topics (decided by the user
    // 2026-09-07; refusing outright was rejected, because the previous remedy
    // text pointed callers at op:add in the first place and that loop is what
    // buried the entries).
    //
    // Scoped to a MIXED section deliberately. A purely dated section is already
    // refused above, with or without a bold run (ANTS-4946).
    {
        const UnreleasedShape shape =
            classifyUnreleased(lines, unrel + 1, sectionEnd);
        if (shape.mixed && shape.datedLeads) {
            r.code = QStringLiteral("mixed_section");
            r.error = QStringLiteral(
                "changelog_log: `## [Unreleased]` is MIXED — %1 dated topic(s) "
                "lead (first at line %2) with %3 flat Keep-a-Changelog "
                "category heading(s) below them (first `### %4` at line %5). A "
                "flat `### %6` insert would land in that tail, far below the "
                "newest entry, where no reader looks. Use "
                "op:\"add_subsection\", which writes the dated-topic form this "
                "section leads with, at the top — op:\"add\" routes there for "
                "you.")
                .arg(shape.datedCount)
                .arg(shape.datedTopicLine)
                .arg(shape.flatCount)
                .arg(lines.at(shape.flatCategoryLine - 1).trimmed().mid(4)
                         .trimmed())
                .arg(shape.flatCategoryLine)
                .arg(category);
            return r;
        }
    }

    // ANTS-2125 — flag a pre-existing malformed section (non-heading
    // prose between category blocks) on the original body, before the
    // insert. Non-blocking: insertion proceeds regardless.
    const int proseLine =
        firstInterleavedProseLine(lines, unrel + 1, sectionEnd);
    if (proseLine > 0) {
        r.malformed_section = true;
        r.malformed_line = proseLine;
    }

    // ANTS-6800 — `blankAfter` spaces the bullet from the one below it, as
    // the block does.
    const CategoryPlacement p = placeUnderCategory(
        lines, unrel + 1, sectionEnd, category,
        bulletBlock.split(QLatin1Char('\n')), blankAfter);
    r.ok = true;
    r.created_category = p.created;
    r.markdown = lines.join(QLatin1Char('\n'));
    r.line = p.contentAt + 1;  // 1-based line of the inserted bullet
    return r;
}

// ANTS-5108 — a line that is a release ENTRY: not blank, not a heading
// (`### Added` alone releases nothing) and not a one-line HTML comment (a
// placeholder). Read by hasReleasableEntry, which both release paths call.
static bool isReleasableLine(const QString &line) {
    const QString t = line.trimmed();
    if (t.isEmpty() || t.startsWith(QLatin1Char('#'))) return false;
    if (t.startsWith(QStringLiteral("<!--")) && t.endsWith(QStringLiteral("-->")))
        return false;
    return true;
}

// ANTS-6624 — whether `body` holds a release entry: a releasable line outside
// a paragraph wrapped whole in parentheses. That paragraph is a placeholder
// note, such as the skeleton's "(Nothing yet. …)".
static bool hasReleasableEntry(const QStringList &body) {
    int para = -1;   // first line of the paragraph being read
    for (int i = 0; i <= body.size(); ++i) {
        if (i < body.size() && !body.at(i).trimmed().isEmpty()) {
            if (para < 0) para = i;
            continue;
        }
        if (para < 0) continue;
        const bool placeholder =
            body.at(para).trimmed().startsWith(QLatin1Char('(')) &&
            body.at(i - 1).trimmed().endsWith(QLatin1Char(')'));
        if (!placeholder && std::any_of(body.cbegin() + para,
                                        body.cbegin() + i, isReleasableLine))
            return true;
        para = -1;
    }
    return false;
}

// ANTS-5388 — the dash the newest `## [version] <sep> date` heading uses, so
// a new heading matches the file's style and anchor form. A file with no
// versioned heading gets Keep a Changelog's ` - `, and so does one using a
// colon: the reader accepts `## [1.0]: date`, but ` : ` is no file's style.
static QString releaseHeadingDash(const QStringList &lines) {
    for (const QString &line : lines) {
        if (!line.startsWith(QStringLiteral("## [")) ||
            line.startsWith(QStringLiteral("## [Unreleased]"), Qt::CaseInsensitive))
            continue;
        const QString rest = line.mid(line.indexOf(u']') + 1).trimmed();
        if (!rest.isEmpty() && rest.at(0) != QLatin1Char(':') &&
            isReleaseDateSeparator(rest.at(0)))
            return QLatin1Char(' ') + rest.at(0) + QLatin1Char(' ');
        break;
    }
    return QStringLiteral(" - ");
}

// ANTS-4363 — see the header. Close [Unreleased] into a version block.
ReleaseResult closeUnreleased(const QString &markdown,
                              const QString &version,
                              const QString &date,
                              const QString &theme) {
    ReleaseResult r;
    const QString ver = version.trimmed();
    if (ver.isEmpty()) {
        r.code  = QStringLiteral("missing_field");
        r.error = QStringLiteral(
            "changelog_log: op:\"release\" requires `version`");
        return r;
    }
    // Deliberately permissive about the version STRING (a project may ship
    // `1.2.3-rc1` or a date-version), but never about the bracket/heading
    // SHAPE — the shape is what a notes-extraction grep keys on.
    if (ver.contains(QLatin1Char('[')) || ver.contains(QLatin1Char(']')) ||
        ver.contains(QLatin1Char('\n'))) {
        r.code  = QStringLiteral("bad_args");
        r.error = QStringLiteral(
            "changelog_log: `version` must not contain brackets or newlines "
            "(the heading brackets are added for you): \"%1\"").arg(ver);
        return r;
    }

    QStringList lines = markdown.split(QLatin1Char('\n'));

    const UnreleasedBounds ub = findUnreleased(lines);
    if (ub.heading < 0) return refuseNotUnreleased(r);
    const int unrel = ub.heading;
    int sectionEnd = ub.end;

    // Refuse a version that already has a heading.
    for (int i = 0; i < lines.size(); ++i) {
        const QString t = lines.at(i).trimmed();
        if (!t.startsWith(QStringLiteral("## ["))) continue;
        const int close = t.indexOf(QLatin1Char(']'));
        if (close < 4) continue;
        if (t.mid(4, close - 4).trimmed() == ver) {
            r.code  = QStringLiteral("version_exists");
            r.error = QStringLiteral(
                "changelog_log: version \"%1\" already has a heading at line "
                "%2. Re-cutting it would leave two `## [%1]` blocks, and a "
                "notes-extraction grep cannot choose between them.")
                    .arg(ver).arg(i + 1);
            return r;
        }
    }

    // Refuse an empty section: a version block with no entries is worse than
    // no release, and it is silently produced by cutting twice.
    if (!hasReleasableEntry(lines.mid(unrel + 1, sectionEnd - unrel - 1))) {
        r.code  = QStringLiteral("nothing_to_release");
        r.error = QStringLiteral(
            "changelog_log: `## [Unreleased]` is empty — there is nothing to "
            "release. Add entries first (op:\"add\" / \"add_batch\").");
        return r;
    }

    // ANTS-5522 — the theme goes in before the body is captured, so it is
    // part of the section the caller gets back.
    const QString themePrefix = QStringLiteral("**Theme:**");
    if (const QString th = theme.trimmed(); !th.isEmpty()) {
        const auto hasThemeLine = [&](const QString &l) {
            return l.trimmed().startsWith(themePrefix);
        };
        const bool already = std::any_of(lines.cbegin() + unrel + 1,
                                         lines.cbegin() + sectionEnd, hasThemeLine);
        if (th.contains(QLatin1Char('\n')) || already) {
            r.code  = QStringLiteral("bad_args");
            r.error = already
                ? QStringLiteral("changelog_log: `## [Unreleased]` already has a "
                                 "**Theme:** line; drop `theme` or remove the line")
                : QStringLiteral("changelog_log: `theme` must be one line");
            return r;
        }
        const bool blankFollows = lines.at(unrel + 1).trimmed().isEmpty();
        lines.insert(unrel + 1, themePrefix + QLatin1Char(' ') + th);
        lines.insert(unrel + 1, QString());
        if (!blankFollows) lines.insert(unrel + 3, QString());
        sectionEnd += blankFollows ? 2 : 3;
    }

    const QString effDate = date.trimmed().isEmpty()
        ? QDate::currentDate().toString(QStringLiteral("yyyy-MM-dd"))
        : date.trimmed();
    if (!QDate::fromString(effDate, QStringLiteral("yyyy-MM-dd")).isValid()) {
        r.code  = QStringLiteral("bad_args");
        r.error = QStringLiteral(
            "changelog_log: `date` goes into the release heading, so it must "
            "be YYYY-MM-DD: \"%1\"").arg(effDate);
        return r;
    }
    r.heading = QStringLiteral("## [%1]%2%3")
                    .arg(ver, releaseHeadingDash(lines), effDate);
    r.date    = effDate;   // ANTS-4833 — resolved, so the caller sees the default

    // Capture the closed body before rewriting, trimming the blank lines that
    // bracket it — a caller pastes this straight into release notes.
    {
        QStringList bodyLines;
        for (int i = unrel + 1; i < sectionEnd && i < lines.size(); ++i)
            bodyLines.append(lines.at(i));
        while (!bodyLines.isEmpty() && bodyLines.first().trimmed().isEmpty())
            bodyLines.removeFirst();
        while (!bodyLines.isEmpty() && bodyLines.last().trimmed().isEmpty())
            bodyLines.removeLast();
        r.released_body = bodyLines.join(QLatin1Char('\n'));
    }

    lines[unrel] = r.heading;
    // The fresh empty [Unreleased], with the blank spacer the sibling ops
    // expect to find after it.
    lines.insert(unrel, QString());
    lines.insert(unrel, QStringLiteral("## [Unreleased]"));
    r.line = unrel + 3;   // 1-based line of the version heading

    r.ok = true;
    r.markdown = lines.join(QLatin1Char('\n'));
    return r;
}

// ANTS-5484 — see the header.
ReleaseResult closeUnreleasedDated(const QString &markdown,
                                   const QString &date) {
    ReleaseResult r;
    const QString effDate = date.trimmed().isEmpty()
        ? QDate::currentDate().toString(QStringLiteral("yyyy-MM-dd"))
        : date.trimmed();
    if (!QDate::fromString(effDate, QStringLiteral("yyyy-MM-dd")).isValid()) {
        r.code  = QStringLiteral("bad_args");
        r.error = QStringLiteral(
            "changelog_log: a dated release needs `date` as YYYY-MM-DD, since "
            "the date is the heading: \"%1\"").arg(effDate);
        return r;
    }

    QStringList lines = markdown.split(QLatin1Char('\n'));
    const UnreleasedBounds ub = findUnreleased(lines);
    if (ub.heading < 0) return refuseNotUnreleased(r);
    const int unrel = ub.heading;
    int sectionEnd = ub.end;

    QStringList body = lines.mid(unrel + 1, sectionEnd - unrel - 1);
    while (!body.isEmpty() && body.first().trimmed().isEmpty()) body.removeFirst();
    while (!body.isEmpty() && body.last().trimmed().isEmpty())  body.removeLast();
    if (!hasReleasableEntry(body)) {
        r.code  = QStringLiteral("nothing_to_release");
        r.error = QStringLiteral(
            "changelog_log: `## [Unreleased]` is empty — there is nothing to "
            "release. Add entries first (op:\"add\" / \"add_batch\").");
        return r;
    }
    r.released_body = body.join(QLatin1Char('\n'));
    r.heading = QStringLiteral("## ") + effDate;
    r.date    = effDate;

    int day = -1;
    for (int i = sectionEnd; i < lines.size(); ++i) {
        if (lines.at(i).trimmed() == r.heading) { day = i; break; }
    }
    if (day < 0) {
        // First close of the day: the same rewrite closeUnreleased makes.
        lines[unrel] = r.heading;
        lines.insert(unrel, QString());
        lines.insert(unrel, QStringLiteral("## [Unreleased]"));
        r.line = unrel + 3;
        r.ok = true;
        r.markdown = lines.join(QLatin1Char('\n'));
        return r;
    }

    // Same day: split [Unreleased] into its `### <Category>` blocks.
    QList<QPair<QString, QStringList>> blocks;
    const QVector<bool> bodyFenced = fencedLines(body, 0, int(body.size()));
    for (int k = 0; k < body.size(); ++k) {
        const QString &line = body.at(k);
        const QString t = line.trimmed();
        if (!bodyFenced.at(k) && isH3Heading(line)) {  // ANTS-5108
            const QString name = t.mid(4).trimmed();
            const int ord = canonicalIndexCI(name);
            if (ord < 0) {
                r.code  = QStringLiteral("merge_unsupported");
                r.error = QStringLiteral(
                    "changelog_log: `## [Unreleased]` holds \"%1\", which is "
                    "not a Keep-a-Changelog category, so it cannot be merged "
                    "into the existing `%2` section").arg(t, r.heading);
                return r;
            }
            blocks.append({canonicalCategories().at(ord), {}});
        } else if (blocks.isEmpty()) {
            r.code  = QStringLiteral("merge_unsupported");
            r.error = QStringLiteral(
                "changelog_log: `## [Unreleased]` holds text outside a `### "
                "<Category>` block, which cannot be merged into the existing "
                "`%1` section").arg(r.heading);
            return r;
        } else {
            blocks.last().second.append(line);
        }
    }

    // Empty [Unreleased]; the day's heading moves up by what was removed.
    const int removed = sectionEnd - unrel - 2;
    lines.erase(lines.begin() + unrel + 1, lines.begin() + sectionEnd);
    lines.insert(unrel + 1, QString());
    day -= removed;

    for (auto &blk : blocks) {
        QStringList content = blk.second;
        while (!content.isEmpty() && content.first().trimmed().isEmpty()) content.removeFirst();
        while (!content.isEmpty() && content.last().trimmed().isEmpty())  content.removeLast();
        if (content.isEmpty()) continue;
        int dayEnd = lines.size();
        const QVector<bool> fenced =
            fencedLines(lines, day + 1, int(lines.size()));
        for (int i = day + 1; i < lines.size(); ++i) {
            if (!fenced.at(i) && lines.at(i).startsWith(QStringLiteral("## "))) {
                dayEnd = i;
                break;
            }
        }
        // New bullets first, under the day's heading for the category.
        placeUnderCategory(lines, day + 1, dayEnd, blk.first, content, true);
    }
    r.line   = day + 1;
    r.merged = true;
    r.ok     = true;
    r.markdown = lines.join(QLatin1Char('\n'));
    return r;
}

SubsectionResult insertUnreleasedSubsection(const QString &markdown,
                                            const QString &date,
                                            const QString &category,
                                            const QString &headline,
                                            const QString &body,
                                            const QStringList &bulletBlocks) {
    SubsectionResult r;
    if (!isValidCategory(category)) return refuseBadCategory(r, category);

    QStringList lines = markdown.split(QLatin1Char('\n'));

    // Locate `## [Unreleased]`.
    const UnreleasedBounds ub = findUnreleased(lines);
    if (ub.heading < 0) return refuseNotUnreleased(r);
    const int unrel = ub.heading;

    // ANTS-4356 — the reverse of ANTS-3416's guard, and the more damaging
    // direction. `op:"add"` and `op:"normalize"` both refuse against a
    // feature-grouped section; nothing refused a DATED TOPIC written into a
    // flat one. The result is a MIXED section — a dated topic above a flat
    // `### Added` block under one `## [Unreleased]`, led by the dated topic.
    // From then on op:"add" routes every entry to the dated form (ANTS-5098),
    // so one call ended a flat project's layout for good, with ok:true and no
    // warning.
    //
    // An EMPTY [Unreleased] is deliberately allowed: that is how a project
    // converting layouts does it, and refusing there would make conversion
    // impossible rather than merely guarded. Emptying the section first is
    // what converting already means.
    {
        const int sectionEnd = ub.end;
        // Position settles it (ANTS-4489; classifyUnreleased() answers it for
        // op:"add" too, ANTS-4563). This verb inserts at the TOP of the
        // section, so when a dated topic sits ABOVE the first flat heading
        // the new entry lands among its own kind and never touches the flat
        // tail. Refuse only when no dated topic precedes the flat heading.
        const UnreleasedShape shape =
            classifyUnreleased(lines, unrel + 1, sectionEnd);
        const int flatCategoryLine = shape.flatCategoryLine;
        const int datedTopicLine   = shape.datedTopicLine;
        const int flatCount        = shape.flatCount;
        const int datedCount       = shape.datedCount;
        // A dated topic ABOVE the first flat heading = a dated section with a
        // legacy tail. The top insert is safe there, so allow it.
        const bool datedLeads = shape.datedLeads;
        if (flatCategoryLine > 0 && !datedLeads) {
            const QString firstFlat =
                lines.at(flatCategoryLine - 1).trimmed().mid(4).trimmed();
            r.code = QStringLiteral("flat_section");
            // Say what was FOUND rather than asserting a shape. The old message
            // read "is FLAT" at a section that was 99% dated, which sent the
            // reporter looking for a formatting error at the top of the file
            // that did not exist.
            r.error =
                datedCount > 0
                    ? QStringLiteral(
                          "changelog_log: `## [Unreleased]` is MIXED — %1 flat "
                          "Keep-a-Changelog category heading(s) (first `### %2` "
                          "at line %3) sit ABOVE %4 dated topic(s) (first at "
                          "line %5). A dated topic inserted at the top of the "
                          "section would land inside the flat block, so this is "
                          "refused. Move the dated topics above the category "
                          "headings, or use op:\"add\" for the flat layout.")
                          .arg(flatCount)
                          .arg(firstFlat)
                          .arg(flatCategoryLine)
                          .arg(datedCount)
                          .arg(datedTopicLine)
                    : QStringLiteral(
                          "changelog_log: `## [Unreleased]` is FLAT — it "
                          "carries %1 Keep-a-Changelog category heading(s) "
                          "(first `### %2` at line %3) and no dated topic. "
                          "Writing a dated topic here produces a MIXED "
                          "section, after which op:\"add\" writes dated topics "
                          "too and the flat layout is gone for good. Use "
                          "op:\"add\" for this "
                          "layout. To convert the project to dated topics, "
                          "empty `[Unreleased]` first — which is what "
                          "converting means.")
                          .arg(flatCount)
                          .arg(firstFlat)
                          .arg(flatCategoryLine);
            return r;
        }
    }

    // The body is written flush-left, so a heading line in it would end the
    // section or open a topic of its own.
    const QStringList bodyLines = body.split(QLatin1Char('\n'));
    static const QRegularExpression sectionHeading(QStringLiteral(R"(^#{1,3}(\s|$))"));
    const QVector<bool> fencedBody = fencedLines(bodyLines, 0, int(bodyLines.size()));
    for (int i = 0; i < bodyLines.size(); ++i) {
        if (fencedBody.at(i) || !sectionHeading.match(bodyLines.at(i)).hasMatch())
            continue;
        r.code = QStringLiteral("bad_args");
        r.error = QStringLiteral(
            "changelog_log: `body` line %1 is a heading that would break the "
            "changelog's structure; use `####` or deeper, or fence it "
            "(a `## [` or `## <date>` line ends a section even fenced)")
            .arg(i + 1);
        return r;
    }

    // Insert at the TOP of the section (newest-first): right after the
    // `## [Unreleased]` heading and its single blank spacer (if present).
    int insertAt = unrel + 1;
    if (insertAt < lines.size() && lines.at(insertAt).trimmed().isEmpty())
        ++insertAt;

    // Build the dated subsection block.
    QStringList block;
    block.append(QStringLiteral("### %1 %2 — %3")
                     .arg(oneLine(date), category, oneLine(headline)));
    block.append(QString());                       // blank after the heading
    if (!body.trimmed().isEmpty()) {
        block += bodyLines;
        block.append(QString());                   // blank after the prose
    }
    for (const QString &bb : bulletBlocks) {
        block += bb.split(QLatin1Char('\n'));
        block.append(QString());                   // blank after each bullet block
    }

    // Repair a missing spacer: if the line the block lands after is not blank
    // (no blank followed `## [Unreleased]`), prepend one so the heading and the
    // new subsection never abut.
    const bool prependedBlank =
        insertAt > 0 && !lines.at(insertAt - 1).trimmed().isEmpty();
    if (prependedBlank) block.prepend(QString());

    for (int k = 0; k < block.size(); ++k)
        lines.insert(insertAt + k, block.at(k));

    r.ok = true;
    r.markdown = lines.join(QLatin1Char('\n'));
    r.line = insertAt + 1 + (prependedBlank ? 1 : 0);   // 1-based heading line
    return r;
}

NormalizeResult normalizeUnreleased(const QString &markdown) {
    NormalizeResult r;
    QStringList lines = markdown.split(QLatin1Char('\n'));

    // 1-2. Locate `## [Unreleased]` and bound its section.
    const UnreleasedBounds ub = findUnreleased(lines);
    if (ub.heading < 0) return refuseNotUnreleased(r);
    const int unrel = ub.heading;
    int sectionEnd = ub.end;

    // 3. Refuse a FEATURE-GROUPED section (dated `### ` topics, not flat
    //    categories) — reordering dated topics by category is meaningless
    //    (parity with insertUnreleasedEntry's refusal).
    const int topicLine =
        firstFeatureGroupedTopicLine(lines, unrel + 1, sectionEnd);
    if (topicLine > 0) {
        r.code = QStringLiteral("feature_grouped_section");
        r.error = QStringLiteral(
            "changelog_log: `## [Unreleased]` is feature-grouped — its "
            "`### ` subsections are topics (first at line %1), not "
            "Keep-a-Changelog categories; op:normalize only reorders flat "
            "`### <category>` blocks.").arg(topicLine);
        return r;
    }

    // 3b. ANTS-6624 — refuse a MIXED section too. The test above returns -1
    //     once any heading is a category word, and the sort below would then
    //     move every dated topic after the flat categories.
    if (const UnreleasedShape shape =
            classifyUnreleased(lines, unrel + 1, sectionEnd);
        shape.mixed) {
        r.code = QStringLiteral("mixed_section");
        r.error = QStringLiteral(
            "changelog_log: `## [Unreleased]` is MIXED — %1 dated topic(s) "
            "(first at line %2) and %3 flat category heading(s) (first at "
            "line %4); op:normalize only reorders a section of flat "
            "`### <category>` blocks.")
            .arg(shape.datedCount).arg(shape.datedTopicLine)
            .arg(shape.flatCount).arg(shape.flatCategoryLine);
        return r;
    }

    // 4. Find the first `### ` heading. Everything from [unrel+1, firstCat)
    //    is preamble (kept untouched); no heading ⇒ nothing to reorder.
    int firstCat = -1;
    // ANTS-5108 — computed once: 4b's fold re-indents unfenced prose only,
    // so no line's fence status moves.
    const QVector<bool> fenced = fencedLines(lines, unrel + 1, sectionEnd);
    for (int i = unrel + 1; i < sectionEnd; ++i) {
        if (!fenced.at(i) && isH3Heading(lines.at(i))) {
            firstCat = i;
            break;
        }
    }
    if (firstCat < 0) {
        r.ok = true;
        r.markdown = markdown;
        r.changed = false;
        return r;
    }

    // 4b. ANTS-3381 — fold stray interleaved prose into the bullet above
    //     it as a two-space continuation. A flagged line is flush-left by
    //     construction, and nothing but blanks, continuations and HTML
    //     comments separates it from its bullet, so the fold is an
    //     in-place re-indent: the line COUNT is unchanged, which is what
    //     lets the block partition below (and `sectionEnd`) still hold.
    for (const auto &p : collectInterleavedProse(lines, unrel + 1, sectionEnd)) {
        if (p.bullet < 0) continue;              // heading barrier — advise
        lines[p.line] = QStringLiteral("  ") + lines.at(p.line);
        ProseMove m;
        m.from_line  = p.line + 1;               // 1-based, for humans
        m.under_line = p.bullet + 1;
        m.text       = lines.at(p.line).trimmed();
        r.prose_moves.append(m);
    }

    // 5. Partition [firstCat, sectionEnd) into `### `-led blocks. A block
    //    spans its heading line through the line before the next `### `
    //    (or sectionEnd) — so its bullets, blank spacer, and any wedged
    //    prose travel with it.
    struct Block { int key = 0; int origin = 0; QStringList body; };
    QVector<Block> blocks;
    int i = firstCat;
    while (i < sectionEnd) {
        const QString name = lines.at(i).trimmed().mid(4).trimmed();
        int j = i + 1;
        while (j < sectionEnd &&
               (fenced.at(j) || !isH3Heading(lines.at(j))))
            ++j;
        Block b;
        const int ci = canonicalIndexCI(name);
        b.key = (ci >= 0) ? ci : std::numeric_limits<int>::max();
        b.origin = blocks.size();
        for (int k = i; k < j; ++k) b.body.append(lines.at(k));
        blocks.append(b);
        r.order_before.append(name);
        i = j;
    }

    // 6. Stable-sort by canonical key: equal-key (duplicate) and
    //    unknown-category blocks keep their original relative order.
    QVector<Block> sorted = blocks;
    std::stable_sort(sorted.begin(), sorted.end(),
                     [](const Block &a, const Block &b) { return a.key < b.key; });

    bool rearranged = false;
    for (int b = 0; b < sorted.size(); ++b)
        if (sorted.at(b).origin != b) { rearranged = true; break; }

    // 6b. ANTS-8021 — merge a category's blocks under its first heading. Not
    //     past a `#### ` sub-heading, which would claim the later entries, nor
    //     when the later block opens with text, which would follow the wrong
    //     entry.
    const auto isBlank = [](const QString &ln) { return ln.trimmed().isEmpty(); };
    for (int b = 1; b < sorted.size();) {
        QStringList &into = sorted[b - 1].body;
        QStringList from = sorted.at(b).body.mid(1);
        while (!from.isEmpty() && isBlank(from.first())) from.removeFirst();
        if (sorted.at(b).key != sorted.at(b - 1).key ||
            sorted.at(b).key == std::numeric_limits<int>::max() ||
            (!from.isEmpty() && !from.first().startsWith(QStringLiteral("- "))) ||
            std::any_of(into.cbegin(), into.cend(), [](const QString &ln) {
                return ln.startsWith(QStringLiteral("####"));
            })) {
            ++b;
            continue;
        }
        if (!from.isEmpty()) {
            while (isBlank(into.last())) into.removeLast();
            if (into.size() == 1) into.append(QString());   // a heading alone
            into += from;
        }
        sorted.removeAt(b);
        rearranged = true;
    }

    for (const Block &b : sorted)
        r.order_after.append(r.order_before.at(b.origin));

    if (!rearranged && r.prose_moves.isEmpty()) {
        r.ok = true;
        r.markdown = markdown;
        r.changed = false;
        const int pl = firstInterleavedProseLine(lines, unrel + 1, sectionEnd);
        if (pl > 0) { r.malformed_section = true; r.malformed_line = pl; }
        return r;
    }

    // 7. Reassemble: [0, firstCat) + blocks (rearranged or not) +
    //    [sectionEnd, end).
    QStringList out;
    for (int k = 0; k < firstCat; ++k) out.append(lines.at(k));
    for (const Block &b : sorted) out += b.body;
    const int newSectionEnd = static_cast<int>(out.size());
    for (int k = sectionEnd; k < lines.size(); ++k) out.append(lines.at(k));

    r.ok = true;
    r.markdown = out.join(QLatin1Char('\n'));
    r.changed = true;
    const int pl = firstInterleavedProseLine(out, unrel + 1, newSectionEnd);
    if (pl > 0) { r.malformed_section = true; r.malformed_line = pl; }
    return r;
}

namespace {

struct LineRange { int from = 0; int to = 0; };  // [from, to)

// The entries under [Unreleased] whose head cites `id`: a `- ` bullet up to the
// next bullet or heading, or a dated `### ` topic up to the next heading.
// ANTS-6624 — a bullet inside a citing topic's range is not a second range,
// or one occurrence of the old text would count twice.
QVector<LineRange> entriesCiting(const QStringList &lines,
                                 const UnreleasedBounds &bounds,
                                 const QString &id) {
    const QRegularExpression cites(
        QStringLiteral("\\b%1\\b").arg(QRegularExpression::escape(id)));
    // ANTS-7292 — a line inside a code block neither starts nor ends an entry.
    const QVector<bool> fenced = fencedLines(lines, bounds.heading + 1, bounds.end);
    QVector<LineRange> ranges;
    for (int i = bounds.heading + 1; i < bounds.end; ++i) {
        if (!ranges.isEmpty() && i < ranges.last().to) continue;
        if (fenced.at(i)) continue;
        const QString &line = lines.at(i);
        const bool isBullet = line.startsWith(QStringLiteral("- "));
        if (!isBullet && !line.startsWith(QStringLiteral("### "))) continue;
        if (!cites.match(line).hasMatch()) continue;
        int to = i + 1;
        while (to < bounds.end &&
               (fenced.at(to) ||
                (!lines.at(to).startsWith(QLatin1Char('#')) &&
                 !(isBullet && lines.at(to).startsWith(QStringLiteral("- "))))))
            ++to;
        ranges.append({i, to});
    }
    return ranges;
}

AmendResult refuseAmend(const QString &code, const QString &error) {
    AmendResult r;
    r.code  = code;
    r.error = QStringLiteral("changelog_log: ") + error;
    return r;
}

}  // namespace

namespace {

QString leadingSpace(const QString &line) {
    int n = 0;
    while (n < line.size() && line.at(n).isSpace()) ++n;
    return line.left(n);
}

// Would `text` at the start of a line open a list item, heading or quote?
bool opensBlock(const QString &text) {
    static const QRegularExpression re(
        QStringLiteral("\\A(?:[-*+#>]|\\d+[.)])(?:\\s|\\z)"));
    return re.match(text).hasMatch();
}

// ANTS-6762 — break `line` at spaces so no piece is longer than `width` where a
// space allows it. Later pieces start with `indent`. No piece starts with text
// markdown would read as a new block.
QStringList rewrapLine(const QString &line, int width, const QString &indent) {
    QStringList out;
    QString rest = line;
    while (rest.size() > width) {
        const int textStart = static_cast<int>(leadingSpace(rest).size());
        int cut = static_cast<int>(rest.lastIndexOf(QLatin1Char(' '), width));
        while (cut > textStart && opensBlock(rest.mid(cut + 1)))
            cut = static_cast<int>(rest.lastIndexOf(QLatin1Char(' '), cut - 1));
        if (cut <= textStart) break;   // one long word: leave the rest whole
        out.append(rest.left(cut));
        rest = indent + rest.mid(cut + 1);
    }
    out.append(rest);
    return out;
}

}  // namespace

AmendResult amendUnreleased(const QString &markdown, const QString &oldText,
                            const QString &newText, const QString &id) {
    const QStringList lines = markdown.split(QLatin1Char('\n'));
    const UnreleasedBounds bounds = findUnreleased(lines);
    if (bounds.heading < 0) return refuseNotUnreleased(AmendResult{});

    QVector<LineRange> ranges = {{bounds.heading + 1, bounds.end}};
    if (!id.isEmpty()) {
        ranges = entriesCiting(lines, bounds, id);
        if (ranges.isEmpty()) {
            return refuseAmend(QStringLiteral("id_not_in_unreleased"),
                QStringLiteral("no entry under `## [Unreleased]` cites %1")
                    .arg(id));
        }
    }

    int hits = 0;
    LineRange hitRange;
    WrapMatch::Patch patch;
    for (const LineRange &range : ranges) {
        const QString text =
            lines.mid(range.from, range.to - range.from).join(QLatin1Char('\n'));
        const WrapMatch::Patch p = WrapMatch::patchOnce(
            text, oldText, newText, WrapMatch::Indent::MatchLineIndent);
        if (p.hits == 0) continue;
        if (hits == 0) { patch = p; hitRange = range; }
        hits += p.hits;
    }
    if (hits == 0) {
        return refuseAmend(QStringLiteral("text_not_found"),
            QStringLiteral("`old_text` is not under `## [Unreleased]`%1")
                .arg(id.isEmpty() ? QString()
                                  : QStringLiteral(" in an entry citing ") + id));
    }
    if (hits > 1) {
        return refuseAmend(QStringLiteral("text_ambiguous"),
            QStringLiteral("`old_text` occurs %1 times; lengthen it, or pass "
                           "`id` to name the entry").arg(hits));
    }
    if (patch.structuredBlock) {
        return refuseAmend(QStringLiteral("wrapped_block"),
            QStringLiteral("`old_text` spans lines whose layout a re-flow would "
                           "break; amend them one line at a time"));
    }

    QStringList patched = patch.text.split(QLatin1Char('\n'));
    AmendResult r;
    r.line    = hitRange.from + patch.line + 1;
    r.wrapped = patch.wrapped;
    // An old_text ending in a newline already took its whole line, so the line
    // now at this index is a neighbour, and a blank one is a real separator.
    if (newText.isEmpty() && !oldText.endsWith(QLatin1Char('\n'))
        && patch.line < patched.size()) {
        const QString left = patched.at(patch.line).trimmed();
        if (left == QStringLiteral("-")) {
            return refuseAmend(QStringLiteral("empty_bullet"),
                QStringLiteral("the deletion would leave a bare `- `; include "
                               "the `- ` and the entry's body in `old_text`"));
        }
        if (left.isEmpty()) {
            patched.removeAt(patch.line);
            r.lineRemoved = true;
        }
    }
    // ANTS-6762 — a wrapped match left the lines it spanned as one. Wrap that
    // line again at the widest of them, under the second one's indent.
    const int spanned = static_cast<int>(hitRange.to - hitRange.from) -
                        static_cast<int>(patched.size()) + 1;
    int written = static_cast<int>(newText.count(QLatin1Char('\n'))) + 1;
    if (patch.wrapped && !r.lineRemoved && spanned >= 2 &&
        !newText.contains(QLatin1Char('\n')) && patch.line < patched.size()) {
        const int first = hitRange.from + patch.line;
        int width = 0;
        for (int i = first; i < first + spanned; ++i)
            width = std::max(width, static_cast<int>(lines.at(i).size()));
        const QStringList wrappedLines =
            rewrapLine(patched.at(patch.line), width, leadingSpace(lines.at(first + 1)));
        patched.removeAt(patch.line);
        for (int i = 0; i < wrappedLines.size(); ++i)
            patched.insert(patch.line + i, wrappedLines.at(i));
        written = static_cast<int>(wrappedLines.size());
    }
    if (!r.lineRemoved && patch.line < patched.size()) {
        r.lineText = patched.at(patch.line);
        r.lineTexts = patched.mid(patch.line, written);
    }

    r.markdown =(lines.mid(0, hitRange.from) + patched + lines.mid(hitRange.to))
                     .join(QLatin1Char('\n'));
    r.changed  = r.markdown != markdown;
    r.ok       = true;
    return r;
}

}  // namespace ChangelogLog
