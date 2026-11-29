// ANTS-1287: see roadmapindex.h.

#include "roadmapindex.h"

#include "markdownscan.h"   // FenceTracker
#include "roadmapparse.h"   // idTokenPattern()

#include <QChar>
#include <QRegularExpression>
#include <QStringList>

namespace RoadmapIndex {

// Moved from roadmapdialog.cpp (anonymous-namespace static) — see
// ANTS-1287 § 7. Body is byte-identical so existing parseBullets /
// extractToc / renderCardsHtml callers see no behaviour change.
int headingLevel(const QString &raw, QString *text) {
    if (raw.startsWith(QStringLiteral("#### "))) {
        if (text) *text = raw.mid(5);
        return 4;
    }
    if (raw.startsWith(QStringLiteral("### "))) {
        if (text) *text = raw.mid(4);
        return 3;
    }
    if (raw.startsWith(QStringLiteral("## "))) {
        if (text) *text = raw.mid(3);
        return 2;
    }
    if (raw.startsWith(QStringLiteral("# "))) {
        if (text) *text = raw.mid(2);
        return 1;
    }
    return 0;
}

// Moved from roadmapdialog.cpp. Lowercase + non-alnum→'-' + trim
// trailing '-'. Skips leading dashes via `prevDash = true` seed.
QString slugifyHeading(const QString &heading) {
    QString out;
    out.reserve(heading.size());
    bool prevDash = true;
    for (QChar c : heading) {
        const QChar n = c.toLower();
        if (n.isLetterOrNumber()) {
            out.append(n);
            prevDash = false;
        } else if (!prevDash) {
            out.append('-');
            prevDash = true;
        }
    }
    while (out.endsWith('-')) out.chop(1);
    return out;
}

// ANTS-1688 — see header. Anchored full match on the canonical
// allocated-ID shape; ANTS-1249 static-const lambda-init so the
// pattern compiles once.
bool isCanonicalId(const QString &id) {
    static const QRegularExpression rxCanonicalId = [] {
        // ANTS-4500 § 4.4 — the token admits a synthesised id (`DEMO-S0001`).
        // Callers here are not all locators (the duplicate-id banner, the
        // feedback id filter), and that is correct: a duplicate among
        // synthesised ids is still a duplicate.
        QRegularExpression re(QStringLiteral("^(?:") + RoadmapParse::idTokenPattern() +
                              QStringLiteral(")$"));
        re.optimize();
        return re;
    }();
    return rxCanonicalId.match(id).hasMatch();
}

// Moved out of roadmapdialog.cpp (ANTS-1287). Walk-order rule for duplicate
// headings: the Nth occurrence of "Performance" gets "performance",
// "performance-2", "performance-3", ... — every walk that assigns section
// slugs calls this in document order, so the slugs line up across them.
QString uniqueSlug(QSet<QString> &seen, const QString &heading) {
    QString base = slugifyHeading(heading);
    if (base.isEmpty()) return base;
    if (!seen.contains(base)) {
        seen.insert(base);
        return base;
    }
    int n = 2;
    QString candidate;
    do {
        candidate = base + QStringLiteral("-") + QString::number(n++);
    } while (seen.contains(candidate));
    seen.insert(candidate);
    return candidate;
}

int bulletBlockEnd(const QStringList &lines, int bulletLine) {
    int j = bulletLine + 1;
    while (j < lines.size()) {
        const QString &cont = lines[j];
        if (cont.trimmed().isEmpty()) {
            int peek = j + 1;
            while (peek < lines.size() && lines[peek].trimmed().isEmpty())
                ++peek;
            if (peek < lines.size() && lines[peek].startsWith(QStringLiteral("  "))) {
                j = peek;
                continue;
            }
            break;
        }
        if (cont.startsWith(QStringLiteral("  "))) { ++j; continue; }
        break;   // a new bullet, a heading, or any other column-0 text
    }
    return j;
}

QVector<bool> commentMask(const QStringList &lines, const QVector<bool> &fenced) {
    QVector<bool> mask(lines.size(), false);
    int openedAt = -1;   // the open comment's first line, or -1
    for (int i = 0; i < lines.size(); ++i) {
        const QString &line = lines[i];
        if (openedAt < 0) {
            if (fenced.value(i)) continue;   // ANTS-7023 — sample text
            if (line.startsWith(QStringLiteral("- ")) ||
                line.startsWith(QStringLiteral("* "))) {
                i = bulletBlockEnd(lines, i) - 1;
                continue;
            }
            if (!QStringView(line).trimmed().startsWith(u"<!--")) continue;
            openedAt = i;
        }
        mask[i] = true;
        if (line.contains(QStringLiteral("-->"))) openedAt = -1;
    }
    // Never closed: hide nothing, so one stray `<!--` cannot take every
    // section and item after it out of the roadmap.
    if (openedAt >= 0)
        std::fill(mask.begin() + openedAt, mask.end(), false);
    return mask;
}

QVector<bool> bulletScopedFenceMask(const QStringList &lines,
                                    QVector<int> *blockStarts) {
    QVector<bool> mask(lines.size(), false);
    if (blockStarts) blockStarts->clear();
    MarkdownScan::FenceTracker fence;
    int bulletEnd = -1;   // first line after the latest top-level bullet's block
    int scopeEnd  = -1;   // where the open fence, opened in that body, closes
    for (int i = 0; i < lines.size(); ++i) {
        const QString &line = lines[i];
        if (i == scopeEnd) {   // the bullet ended with its fence still open
            fence    = MarkdownScan::FenceTracker();
            scopeEnd = -1;
        }
        const bool wasOpen = fence.unterminatedOpenerLine() >= 0;
        if (!wasOpen && (line.startsWith(QStringLiteral("- ")) ||
                         line.startsWith(QStringLiteral("* "))))
            bulletEnd = bulletBlockEnd(lines, i);
        mask[i] = fence.feed(line);
        if (!wasOpen && mask[i]) {   // this line opens a fence
            if (blockStarts) blockStarts->append(i);
            if (i < bulletEnd) scopeEnd = bulletEnd;
        }
        if (fence.unterminatedOpenerLine() < 0) scopeEnd = -1;   // it closed
    }
    return mask;
}

QVector<bool> quotedLineMask(const QStringList &lines) {
    QVector<bool> mask = bulletScopedFenceMask(lines);
    const QVector<bool> inComment = commentMask(lines, mask);
    for (int i = 0; i < mask.size(); ++i) mask[i] = mask[i] || inComment[i];
    return mask;
}

QVector<Section> buildIndex(const QString &markdown) {
    QVector<Section> out;
    const QStringList lines = markdown.split('\n');
    const QVector<bool> quoted = quotedLineMask(lines);   // ANTS-7010, ANTS-7023
    QSet<QString> seen;

    // First pass: emit one Section per H2/H3 with lineStart set;
    // lineEnd is fixed up in the second pass.
    for (int i = 0; i < lines.size(); ++i) {
        if (quoted[i]) continue;
        QString headingText;
        const int level = headingLevel(lines[i], &headingText);
        if (!isSectionLevel(level)) continue;  // INV-3
        Section s;
        s.slug        = uniqueSlug(seen, headingText);
        s.headingText = headingText;
        s.level       = level;
        s.lineStart   = i;
        s.lineEnd     = -1;  // patched below
        out.append(s);
    }

    // Second pass: each section ends at the next heading with
    // level <= its own. Last section ends at total_lines.
    for (int i = 0; i < out.size(); ++i) {
        int end = lines.size();
        for (int j = i + 1; j < out.size(); ++j) {
            if (out[j].level <= out[i].level) {
                end = out[j].lineStart;
                break;
            }
        }
        out[i].lineEnd = end;
    }

    return out;
}

const Section *findBySlug(const QVector<Section> &index, const QString &slug) {
    if (slug.isEmpty()) return nullptr;
    for (const auto &s : index) {
        if (s.slug == slug) return &s;
    }
    return nullptr;
}

QString versionOfTitle(const QString &title) {
    static const QRegularExpression rx(
        QStringLiteral("^\\s*v?(\\d+\\.\\d+\\.(?:\\d+|x))(?![\\w.])"));
    const QRegularExpressionMatch m = rx.match(title);
    return m.hasMatch() ? m.captured(1) : QString();
}

const Section *findByVersion(const QVector<Section> &index, const QString &version) {
    const QString want = versionOfTitle(version);
    if (want.isEmpty() || want != version.trimmed().mid(
            version.trimmed().startsWith(QLatin1Char('v')) ? 1 : 0))
        return nullptr;
    for (const auto &s : index)
        if (versionOfTitle(s.headingText) == want) return &s;
    return nullptr;
}

QStringList descendantSlugs(const QVector<Section> &index,
                            const Section &section) {
    // Containment, not a level comparison: `rollupCounts` below bubbles a
    // child's tally into every section whose [lineStart, lineEnd] span
    // encloses it, and this set must be the one those counts were summed
    // over. It is also exactly the span `sliceSection` returns, so the
    // markdown and store backends answer a `section=` read alike.
    QStringList out{section.slug};
    for (const auto &s : index) {
        if (s.slug == section.slug) continue;
        if (s.lineStart >= section.lineStart && s.lineEnd <= section.lineEnd)
            out.append(s.slug);
    }
    return out;
}

// ANTS-1442 — descendant-aware tally rollup moved to a header-only
// template (ANTS-1693) so RoadmapDialog can reuse the identical
// tree-walk with its own count shape. See roadmapindex.h.

QString sliceSection(const QString &markdown, const Section &section) {
    if (section.lineStart < 0 || section.lineEnd <= section.lineStart) {
        return {};
    }
    // ANTS-1844 — walk newlines to the char span of [lineStart, lineEnd)
    // and return one mid(), instead of split('\n')-ing the whole ~19k-line
    // ROADMAP (allocating ~19k QStrings + a second QStringList) just to
    // extract one contiguous run. roadmap_query already re-entered this on
    // every section+body call. Byte-identical to the old
    // lines[lineStart..hi-1].join('\n'):
    //   • lo  = first char of `lineStart` (offset just past its leading \n)
    //   • end = the \n that begins `lineEnd` (excluded), or end-of-string
    //     when `lineEnd` is at/after the last line — which reproduces the
    //     trailing-newline part that split() would have emitted.
    const int n = markdown.size();
    int line = 0;
    int lo = (section.lineStart == 0) ? 0 : -1;
    int end = n;
    for (int i = 0; i < n; ++i) {
        if (markdown.at(i) != QLatin1Char('\n')) continue;
        ++line;
        if (line == section.lineStart) {
            lo = i + 1;
        } else if (line == section.lineEnd) {
            end = i;  // the separator before lineEnd — excluded from mid()
            break;
        }
    }
    if (lo < 0 || lo > end) return {};  // lineStart past end-of-document
    return markdown.mid(lo, end - lo);
}

}  // namespace RoadmapIndex
