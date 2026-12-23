// ANTS-3533: Keep-a-Changelog reader — see changelogquery.h + docs/specs/ANTS-3533-changelog-query-read-verb-mirror.md.

#include "changelogquery.h"
#include "markdownscan.h"

#include "changeloglog.h"  // canonicalCategories() (ANTS-3533 public)

#include <QHash>
#include <QSet>
#include <QRegularExpression>
#include <QMutexLocker>
#include <QMutex>

#include <algorithm>

namespace ChangelogQuery {

namespace {

// De-indent a continuation line: strip up to two leading spaces or one tab.
QString deindent(const QString &l) {
    if (l.startsWith(QLatin1String("  "))) return l.mid(2);
    if (l.startsWith(QLatin1Char('\t'))) return l.mid(1);
    return l;
}

// A continuation of an entry body: blank, or indented ≥2 spaces / a tab.
bool isContinuation(const QString &l) {
    if (l.trimmed().isEmpty()) return true;
    return l.startsWith(QLatin1String("  ")) || l.startsWith(QLatin1Char('\t'));
}

// Extract every <prefix>-NNNN token from `text`, document order, deduped.
QStringList extractIds(const QString &text, const QString &idPrefix) {
    QStringList out;
    if (idPrefix.isEmpty()) return out;
    // ANTS-5108 — locked, and the pattern is copied out (QRegularExpression
    // is implicitly shared, so the copy is cheap): one thread reaches this
    // today, and an unlocked QHash would not survive a second.
    static QHash<QString, QRegularExpression> cache;
    static QMutex cacheMutex;
    QRegularExpression rx;
    {
        QMutexLocker lock(&cacheMutex);
        auto it = cache.find(idPrefix);
        if (it == cache.end()) {
            it = cache.insert(
                idPrefix,
                QRegularExpression(QStringLiteral("\\b") +
                                   QRegularExpression::escape(idPrefix) +
                                   QStringLiteral("-\\d+\\b")));
        }
        rx = *it;
    }
    auto m = rx.globalMatch(text);
    while (m.hasNext()) {
        const QString id = m.next().captured(0);
        if (!out.contains(id)) out.append(id);
    }
    return out;
}

// ANTS-6831 — true when every mention of `id` in `line` comes straight after
// "part of" (any case; a backtick or a link's "[" may open the id). cut-release
// 0f reads that as naming the open epic a bullet belongs to, not a claim that
// it shipped. One plain mention on the line keeps the id claimed.
bool onlyPartOf(const QString &line, const QString &id) {
    // ANTS-7376 — no "part of" on the line, no cross-reference: skip
    // compiling two patterns per cited id.
    if (!line.contains(QLatin1String("part of"), Qt::CaseInsensitive)) return false;
    const QString esc = QRegularExpression::escape(id);
    const QRegularExpression any(QStringLiteral("\\b%1\\b").arg(esc));
    const QRegularExpression partOf(QStringLiteral("\\bpart of\\s+[`\\[]?%1\\b").arg(esc),
                                    QRegularExpression::CaseInsensitiveOption);
    int mentions = 0, crossRefs = 0;
    for (auto m = any.globalMatch(line); m.hasNext(); m.next()) ++mentions;
    for (auto m = partOf.globalMatch(line); m.hasNext(); m.next()) ++crossRefs;
    return mentions > 0 && crossRefs == mentions;
}

// Section heading: `## [<ver>]<sep><date>`, or the dated `## <yyyy-MM-dd>`,
// whose date is its version too. Returns false for any other line.
bool parseVersionHeading(const QString &line, QString &version, QString &date,
                         bool &unreleased) {
    if (!MarkdownScan::isChangelogSectionHeading(line)) return false;
    if (!line.startsWith(QLatin1String("## ["))) {
        version = date = line.mid(3).trimmed();
        unreleased = false;
        return true;
    }
    const int close = line.indexOf(QLatin1Char(']'), 4);
    if (close < 0) return false;
    version = line.mid(4, close - 4).trimmed();
    QString rest = line.mid(close + 1).trimmed();
    if (!rest.isEmpty() && ChangelogLog::isReleaseDateSeparator(rest[0]))
        rest = rest.mid(1).trimmed();
    date = std::move(rest);
    unreleased = (version.compare(QStringLiteral("Unreleased"), Qt::CaseInsensitive) == 0);
    if (unreleased) version = QStringLiteral("Unreleased");
    return true;
}

// A `### ` heading (or a bare `###`). `cat` = the trimmed name ("" if none);
// the caller decides whether it names a category.
bool parseH3Heading(const QString &line, QString &cat) {
    if (line.startsWith(QLatin1String("### "))) {
        cat = line.mid(4).trimmed();
        return true;
    }
    if (line.trimmed() == QLatin1String("###")) {
        cat.clear();
        return true;
    }
    return false;
}

// ANTS-5071 — the category a `### ` heading sets, or "" for none. A dated topic
// `<YYYY-MM-DD> <Category> — <headline>` (changelog_log op:add_subsection)
// takes the word after the date, by the writer's own rule
// (ChangelogLog::datedTopicCategory, ANTS-7292). Either name is matched in any
// case and returned in its canonical spelling, as the writer reads it
// (ANTS-6588).
QString categoryForHeading(const QString &cat) {
    if (const QString c = ChangelogLog::canonicalCategory(cat); !c.isEmpty())
        return c;
    return ChangelogLog::datedTopicCategory(cat);
}

// True for a heading that is a flat category (`### Fixed`, `### fixed`), not a
// dated topic.
bool isFlatCategoryHeading(const QString &cat) {
    return !ChangelogLog::canonicalCategory(cat).isEmpty();
}

// ANTS-7811 — the category of a flat heading with a suffix, `### Fixed —
// cppcheck audit cycle`: a canonical word, whitespace, then an em dash, en
// dash or hyphen with whitespace or the heading's end after it. parse() files its bullets under that category as a flat
// block. lint still reports the heading as unknown_category: the format has
// no suffixed category.
QString suffixedCategory(const QString &cat) {
    static const QRegularExpression re(
        QStringLiteral("^(\\w+)\\s+[\\x{2014}\\x{2013}-](?:\\s|$)"));
    const QRegularExpressionMatch m = re.match(cat);
    return m.hasMatch() ? ChangelogLog::canonicalCategory(m.captured(1)) : QString();
}

// An entry bullet: `-`, `*` or `+` and a space, at column 0. An indented
// bullet belongs to the entry above it, as a continuation line. lint's
// listItem differs on purpose: it sorts every line into list item or prose.
bool isEntryBullet(const QString &line) {
    return line.size() >= 2 && line.at(1) == QLatin1Char(' ') &&
           (line.at(0) == QLatin1Char('-') || line.at(0) == QLatin1Char('*') ||
            line.at(0) == QLatin1Char('+'));
}

// ANTS-5145 — a dated topic's headline: the heading after its date and category
// word, with a single leading `—` or `-` and the whitespace around it stripped.
QString topicHeadline(const QString &cat) {
    QString rest = cat.mid(10).trimmed();
    int wordEnd = 0;
    while (wordEnd < rest.size() && !rest.at(wordEnd).isSpace()) ++wordEnd;
    rest = rest.mid(wordEnd).trimmed();
    if (rest.startsWith(QChar(0x2014)) || rest.startsWith(QLatin1Char('-')))
        rest = rest.mid(1).trimmed();
    return rest;
}

// ANTS-6624 — MarkdownScan::fenceMask restarted at each column-0 `## [`, the
// line parse() lets close a fence left open. One unterminated fence then
// masks only the rest of its own section.
QVector<bool> sectionFenceMask(const QStringList &lines) {
    QVector<bool> mask(lines.size(), false);
    int from = 0;
    for (int i = 1; i <= lines.size(); ++i) {
        if (i < lines.size() && !MarkdownScan::isChangelogSectionHeading(lines.at(i)))
            continue;
        const QVector<bool> part = MarkdownScan::fenceMask(lines.mid(from, i - from));
        std::copy(part.cbegin(), part.cend(), mask.begin() + from);
        from = i;
    }
    return mask;
}

}  // namespace

ParseResult parse(const QString &markdown, const QString &idPrefix) {
    ParseResult result;
    QVector<QHash<QString, int>> counts;  // per-version category counts

    bool haveVersion = false;
    QString curVersion, curDate;
    bool curUnreleased = false;
    QString curCategory;  // "" == none
    int curVersionIdx = -1;

    bool building = false;
    bool topic = false;  // ANTS-5145 — the entry being built is a dated topic
    Entry curEntry;
    QStringList curBody;

    auto finalizeEntry = [&]() {
        if (!building) return;
        // Trim trailing blank continuation lines.
        while (!curBody.isEmpty() && curBody.last().trimmed().isEmpty())
            curBody.removeLast();
        if (topic) {
            // ANTS-5145 — a topic's prose also drops its leading blank lines,
            // and a topic with neither a headline nor prose makes no entry.
            while (!curBody.isEmpty() && curBody.first().trimmed().isEmpty())
                curBody.removeFirst();
            topic = false;
            if (curEntry.text.isEmpty() && curBody.isEmpty()) {
                building = false;
                return;
            }
        }
        curEntry.body = curBody.join(QLatin1Char('\n'));
        curEntry.ids = extractIds(curEntry.text + QLatin1Char('\n') + curEntry.body,
                                  idPrefix);
        result.entries.append(curEntry);
        if (curVersionIdx >= 0) {
            counts[curVersionIdx][curEntry.category]++;
        }
        building = false;
        curBody.clear();
    };

    const QStringList lines = markdown.split(QLatin1Char('\n'));
    // A column-0 `## [` is a hard block boundary: it closes any still-open
    // (unterminated) fence and starts a new version.
    const QVector<bool> fenced = MarkdownScan::changelogFenceLines(lines, 0, int(lines.size()));
    for (int lineNo = 0; lineNo < lines.size(); ++lineNo) {
        const QString &line = lines.at(lineNo);
        if (fenced.at(lineNo)) {
            if (building) curBody.append(deindent(line));
            continue;
        }

        // --- version heading ---
        QString v, d;
        bool u = false;
        if (parseVersionHeading(line, v, d, u)) {
            finalizeEntry();
            curVersion = v;
            curDate = d;
            curUnreleased = u;
            haveVersion = true;
            curCategory.clear();
            VersionInfo vi;
            vi.version = v;
            vi.date = d;
            vi.unreleased = u;
            result.versions.append(vi);
            counts.append(QHash<QString, int>{});
            curVersionIdx = result.versions.size() - 1;
            continue;
        }

        // --- category heading ---
        QString cat;
        if (parseH3Heading(line, cat)) {
            finalizeEntry();
            const QString suffixed = suffixedCategory(cat);  // ANTS-7811
            curCategory = suffixed.isEmpty() ? categoryForHeading(cat) : suffixed;
            // ANTS-5145 — a dated topic heading that sets a category is an
            // entry of its own, ahead of its bullets.
            if (haveVersion && suffixed.isEmpty() && !curCategory.isEmpty()
                && !isFlatCategoryHeading(cat)) {
                curEntry = Entry{};
                curEntry.version = curVersion;
                curEntry.date = curDate;
                curEntry.unreleased = curUnreleased;
                curEntry.category = curCategory;
                curEntry.text = topicHeadline(cat);
                building = true;
                topic = true;
                curBody.clear();
            }
            continue;
        }

        // --- entry bullet ---
        if (isEntryBullet(line)) {
            finalizeEntry();
            if (!haveVersion || curCategory.isEmpty()) {
                // No version context / no category → skip, but say so (ANTS-7811).
                if (haveVersion) ++result.versions[curVersionIdx].uncategorised_count;
                continue;
            }
            curEntry = Entry{};
            curEntry.version = curVersion;
            curEntry.date = curDate;
            curEntry.unreleased = curUnreleased;
            curEntry.category = curCategory;
            curEntry.text = line.mid(2);
            building = true;
            curBody.clear();
            continue;
        }

        // --- continuation / stray ---
        if (building) {
            // ANTS-5145 — a topic's prose is flush-left, so every line up to
            // the next bullet or heading is its body.
            if (topic || isContinuation(line)) {
                curBody.append(deindent(line));
            } else {
                finalizeEntry();  // non-indented, non-structural line ends the entry
            }
        }
    }
    finalizeEntry();

    // Build per-version category rollups in canonical order (zero-count omitted).
    const QStringList &canon = ChangelogLog::canonicalCategories();
    for (int i = 0; i < result.versions.size(); ++i) {
        const QHash<QString, int> &c = counts[i];
        int total = 0;
        for (const QString &cat : canon) {
            const int n = c.value(cat, 0);
            if (n > 0) {
                result.versions[i].categories.append(qMakePair(cat, n));
                total += n;
            }
        }
        result.versions[i].entry_count = total;
    }

    return result;
}

QHash<QString, QString> sectionTextByVersion(const QString &markdown) {
    QHash<QString, QStringList> bodies;
    QString version;
    bool inSection = false;
    // A column-0 `## [` opens a section even inside a fence, as in parse().
    for (const QString &line : markdown.split(QLatin1Char('\n'))) {
        QString v, d;
        bool u = false;
        if (parseVersionHeading(line, v, d, u)) {
            version   = v;
            inSection = true;
            bodies[version];   // a section with no body still counts
            continue;
        }
        if (inSection) bodies[version] << line;
    }
    QHash<QString, QString> out;
    for (auto it = bodies.cbegin(); it != bodies.cend(); ++it)
        out.insert(it.key(), it.value().join(QLatin1Char('\n')));
    return out;
}

QHash<QString, QStringList> citationsByVersion(const QString &markdown,
                                               const QString &idPrefix) {
    QHash<QString, QStringList> out;
    const QHash<QString, QString> text = sectionTextByVersion(markdown);
    for (auto it = text.cbegin(); it != text.cend(); ++it) {
        QStringList &ids = out[it.key()];
        for (const QString &id : extractIds(it.value(), idPrefix))
            if (!ids.contains(id)) ids << id;
    }
    return out;
}

}  // namespace ChangelogQuery

namespace ChangelogQuery {

QList<DocFinding::Finding> lint(const QString &markdown, const QString &relPath,
                                const QString &version) {
    static const QRegularExpression linkRef(QStringLiteral(R"(^ {0,3}\[[^\]]+\]:\s)"));
    static const QRegularExpression listItem(
        QStringLiteral(R"(^ {0,3}(?:[-*+]|[0-9]+[.)])(?:\s|$))"));

    QStringList lines = markdown.split(QLatin1Char('\n'));
    for (QString &l : lines)
        if (l.endsWith(QLatin1Char('\r'))) l.chop(1);
    const QVector<bool> fence = sectionFenceMask(lines);  // ANTS-6624
    const QString wanted =
        version.compare(QStringLiteral("Unreleased"), Qt::CaseInsensitive) == 0
            ? QStringLiteral("Unreleased") : version;

    QList<DocFinding::Finding> out;
    const auto add = [&out, &relPath](int line, const QString &kind, const QString &msg) {
        DocFinding::Finding f;
        f.verb          = QStringLiteral("changelog_query");
        f.kind          = kind;
        f.file          = relPath;
        f.line          = line;
        f.message       = msg;
        f.emissionIndex = int(out.size());
        out.append(f);
    };

    bool inSection = false, selected = false, seenCategory = false;
    // Prose above a section's first `###` is reported only once that heading
    // arrives: in a section with no category at all it is a placeholder note
    // ("(Nothing yet.)" in the skeleton's empty [Unreleased]), not a line
    // filed in the wrong place.
    QList<int> pendingProse;
    bool inFlatCategory = false, inComment = false, themeSeen = false;
    int  lastCanon = -1;
    QString lastCanonName;
    for (int i = 0; i < lines.size(); ++i) {
        const QString &l = lines.at(i);
        if (fence.at(i)) continue;  // fenced code is never a finding
        // Any unfenced `## ` starts a section here. parse, citationsByVersion
        // and releaseLint start one only at a version or date heading, fenced
        // or not (ANTS-6033).
        if (l.startsWith(QLatin1String("## "))) {
            QString ver, date;
            bool unreleased = false;
            if (!parseVersionHeading(l, ver, date, unreleased)) ver = l.mid(3).trimmed();
            inSection = true;
            selected = wanted.isEmpty() || ver == wanted;
            seenCategory = inFlatCategory = inComment = themeSeen = false;
            pendingProse.clear();
            lastCanon = -1;
            continue;
        }
        if (!inSection || !selected) continue;  // the preamble is not a section

        const QString t = l.trimmed();
        if (inComment) {
            if (t.contains(QLatin1String("-->"))) inComment = false;
            continue;
        }
        if (t.startsWith(QLatin1String("<!--"))) {
            inComment = !t.contains(QLatin1String("-->"));
            continue;
        }
        if (t.isEmpty() || linkRef.match(l).hasMatch()) continue;

        QString cat;
        if (parseH3Heading(l, cat)) {
            if (!seenCategory)
                for (int p : std::as_const(pendingProse))
                    add(p, QStringLiteral("prose_before_category"),
                        QStringLiteral("prose before this section's first ### category heading"));
            pendingProse.clear();
            seenCategory = true;
            const QString c = categoryForHeading(cat);
            if (c.isEmpty()) {
                inFlatCategory = false;
                // ANTS-7292 — a dated topic naming no category is still a
                // topic, as the writer reads it.
                if (!ChangelogLog::isDatedTopic(cat))
                    add(i + 1, QStringLiteral("unknown_category"),
                        QStringLiteral("\"### %1\" is not a Keep-a-Changelog category")
                            .arg(cat.left(64)));
                continue;
            }
            // A dated topic's body is prose by design; only a flat block is
            // bullets alone.
            inFlatCategory = isFlatCategoryHeading(cat);
            if (inFlatCategory) {
                const int idx = ChangelogLog::canonicalCategories().indexOf(c);
                if (idx < lastCanon)
                    add(i + 1, QStringLiteral("category_out_of_order"),
                        QStringLiteral("### %1 comes after ### %2; the order is %3")
                            .arg(c, lastCanonName,
                                 ChangelogLog::canonicalCategories().join(QStringLiteral(", "))));
                else { lastCanon = idx; lastCanonName = c; }
            }
            continue;
        }
        if (l.startsWith(QLatin1Char('#'))) continue;  // a deeper heading

        const bool item = listItem.match(l).hasMatch();
        // changelog-format.md § 2: a released section opens with ONE
        // `**Theme:**` line before its categories. That line, and only it.
        if (!seenCategory && !item && !themeSeen &&
            t.startsWith(QLatin1String("**Theme:**"))) {
            themeSeen = true;
            continue;
        }
        if (!seenCategory) {
            if (item)
                add(i + 1, QStringLiteral("bullet_outside_category"),
                    QStringLiteral("a bullet before this section's first ### category "
                                   "heading is filed under no category"));
            else
                pendingProse << i + 1;
            continue;
        }
        if (inFlatCategory && !item && !l.startsWith(QLatin1Char(' ')) &&
            !l.startsWith(QLatin1Char('\t')))
            add(i + 1, QStringLiteral("prose_in_category"),
                QStringLiteral("a flush-left prose line inside a category block; "
                               "indent it under its bullet or make it a bullet"));
    }
    // Deferred prose lands after later lines; findings are in document order.
    std::stable_sort(out.begin(), out.end(),
                     [](const DocFinding::Finding &x, const DocFinding::Finding &y) {
                         return x.line < y.line;
                     });
    for (int k = 0; k < out.size(); ++k) out[k].emissionIndex = k;
    return out;
}

const QStringList &lintKinds() {
    static const QStringList kinds = {
        QStringLiteral("prose_before_category"), QStringLiteral("bullet_outside_category"),
        QStringLiteral("unknown_category"),      QStringLiteral("category_out_of_order"),
        QStringLiteral("prose_in_category"),     QStringLiteral("cited_not_shipped"),
        QStringLiteral("shipped_not_cited"),     QStringLiteral("tag_without_section")};
    return kinds;
}

bool recordsNoEntryDecision(const QString &body) {
    // ANTS-6284 — the store renderer wraps a body, so fold each line break
    // and its indentation to one space before matching.
    const QString flat = body.simplified();
    return flat.contains(QLatin1String("Release note (")) &&
           flat.contains(QLatin1String("no CHANGELOG entry"));
}

namespace {

// A word without the ending that differs between a claim and the entry it is
// about ("remembers", "remembered"). Never shorter than three letters.
QString claimStem(QString word) {
    for (const char *ending : {"ing", "ed", "es", "s"}) {
        const QLatin1String end(ending);
        if (word.endsWith(end) && word.size() - end.size() >= 3) {
            word.chop(end.size());
            break;
        }
    }
    if (word.size() > 3 && word.endsWith(QLatin1Char('e'))) word.chop(1);
    return word;
}

QStringList claimWords(const QString &text) {
    static const QRegularExpression separators(
        QStringLiteral("[^\\p{L}\\p{N}_]+"),
        QRegularExpression::UseUnicodePropertiesOption);
    return text.toLower().split(separators, Qt::SkipEmptyParts);
}

QSet<QString> claimStems(const QString &text) {
    QSet<QString> stems;
    for (const QString &word : claimWords(text)) stems.insert(claimStem(word));
    return stems;
}

// A claim's words in order, small words and repeats left out, and their stems.
struct ClaimWords { QStringList words, stems; };

ClaimWords readClaim(const QString &claim) {
    static const QSet<QString> smallWords = {
        QStringLiteral("a"),    QStringLiteral("an"),   QStringLiteral("and"),
        QStringLiteral("are"),  QStringLiteral("as"),   QStringLiteral("at"),
        QStringLiteral("be"),   QStringLiteral("by"),   QStringLiteral("can"),
        QStringLiteral("for"),  QStringLiteral("from"), QStringLiteral("has"),
        QStringLiteral("have"), QStringLiteral("in"),   QStringLiteral("is"),
        QStringLiteral("it"),   QStringLiteral("its"),  QStringLiteral("now"),
        QStringLiteral("of"),   QStringLiteral("on"),   QStringLiteral("or"),
        QStringLiteral("that"), QStringLiteral("the"),  QStringLiteral("this"),
        QStringLiteral("to"),   QStringLiteral("when"), QStringLiteral("with"),
        QStringLiteral("you"),  QStringLiteral("your")};
    ClaimWords out;
    for (const QString &word : claimWords(claim)) {
        const QString stem = claimStem(word);
        if (smallWords.contains(word) || out.stems.contains(stem)) continue;
        out.words << word;
        out.stems << stem;
    }
    return out;
}

// Two thirds of the claim's words is near enough.
bool nearEnough(qsizetype matched, qsizetype asked) {
    return asked > 0 && matched * 3 >= asked * 2;
}

}  // namespace

QList<DocFinding::Finding> releaseLint(const QString &markdown, const QString &idPrefix,
                                       const QString &relPath, const QString &version,
                                       const ReleaseFacts &facts,
                                       QStringList *described) {
    QStringList lines = markdown.split(QLatin1Char('\n'));
    for (QString &l : lines)
        if (l.endsWith(QLatin1Char('\r'))) l.chop(1);
    const QVector<bool> fence = sectionFenceMask(lines);  // ANTS-6624
    const QString wanted =
        version.isEmpty() ||
                version.compare(QStringLiteral("Unreleased"), Qt::CaseInsensitive) == 0
            ? QStringLiteral("Unreleased") : version;

    QList<DocFinding::Finding> out;
    const auto add = [&out, &relPath](int line, const QString &kind, const QString &msg) {
        DocFinding::Finding f;
        f.verb          = QStringLiteral("changelog_query");
        f.kind          = kind;
        f.file          = relPath;
        f.line          = line;
        f.message       = msg;
        f.emissionIndex = int(out.size());
        out.append(f);
    };

    QSet<QString> cited, versions;
    int unreleasedLine = 0;
    QString section;
    bool inBullet = false;  // ANTS-6282 — a bullet's indented lines cite too, as in parse()
    bool inTopic = false;   // ANTS-6933 — so does a dated topic's flush-left prose
    bool checked = false;   // does cited_not_shipped read this section
    for (int i = 0; i < lines.size(); ++i) {
        const QString &l = lines.at(i);
        QString ver, date;
        bool unreleased = false;
        if (parseVersionHeading(l, ver, date, unreleased)) {
            section = ver;
            // ANTS-7874 — an invalid date compares below every valid one.
            checked = ver == wanted ||
                      (version.isEmpty() && facts.citedSince.isValid() &&
                       QDate::fromString(date.left(10), Qt::ISODate) >= facts.citedSince);
            versions.insert(ver);
            if (unreleased) unreleasedLine = i + 1;
            inBullet = false;
            inTopic = false;
            continue;
        }
        if (section.isEmpty()) continue;
        QString cat;
        if (fence.at(i)) {
            // ANTS-7104 — parse() keeps an open entry's fenced lines as its body.
            if (!inBullet && !inTopic) continue;
        } else if (isEntryBullet(l)) {
            inBullet = true;
            inTopic = false;
        } else if (parseH3Heading(l, cat)) {  // ANTS-7104 — a bare ### too
            inBullet = false;
            inTopic = !categoryForHeading(cat).isEmpty() && !isFlatCategoryHeading(cat);
        } else {
            inBullet = inBullet && isContinuation(l);
            if (!inBullet && !inTopic) continue;
        }
        for (const QString &id : extractIds(l, idPrefix)) {
            cited.insert(id);
            if (!checked || onlyPartOf(l, id)) continue;
            const QString status = facts.statusById.value(id);
            if (status == QLatin1String("shipped")) continue;
            add(i + 1, QStringLiteral("cited_not_shipped"),
                status.isEmpty()
                    ? QStringLiteral("%1 is cited but is not in the roadmap").arg(id)
                    : QStringLiteral("%1 is cited but its roadmap status is %2")
                          .arg(id, status));
        }
    }

    const QSet<QString> decided(facts.decided.cbegin(), facts.decided.cend());
    // ANTS-8018 — the words of each entry this window could have added that
    // cites no id at all: one citing another id describes that one.
    QList<QSet<QString>> entryStems;
    if (!facts.headlineById.isEmpty()) {
        const QList<Entry> entries = parse(markdown, idPrefix).entries;
        for (const Entry &e : entries)
            if (e.ids.isEmpty() && (e.unreleased || (facts.since.isValid() &&
                                 QDate::fromString(e.date.left(10), Qt::ISODate) >= facts.since)))
                entryStems << claimStems(e.text + QLatin1Char('\n') + e.body);
    }
    const auto isDescribed = [&](const QString &id) {
        const QStringList stems = readClaim(facts.headlineById.value(id)).stems;
        if (stems.size() < 3) return false;
        return std::any_of(entryStems.cbegin(), entryStems.cend(), [&stems](const QSet<QString> &held) {
            return nearEnough(std::count_if(stems.cbegin(), stems.cend(),
                                            [&held](const QString &s) { return held.contains(s); }),
                              stems.size());
        });
    };
    for (const QString &id : facts.shippedSince) {
        if (cited.contains(id) || decided.contains(id)) continue;
        if (isDescribed(id)) {
            if (described) *described << id;
            continue;
        }
        add(0, QStringLiteral("shipped_not_cited"),
            QStringLiteral("%1 shipped in the window but no CHANGELOG bullet cites it, "
                           "and its roadmap body records no \"no CHANGELOG entry\" "
                           "decision").arg(id));
    }

    if (!facts.latestTag.isEmpty() && !versions.contains(facts.latestTag))
        add(unreleasedLine, QStringLiteral("tag_without_section"),
            QStringLiteral("tag v%1 has no ## [%1] section; move its [Unreleased] "
                           "entries under one").arg(facts.latestTag));
    return out;
}

QList<DocFinding::Finding> foldReleaseIds(const QList<DocFinding::Finding> &findings,
                                          const QString &idPrefix) {
    QList<DocFinding::Finding> out;
    QHash<QString, qsizetype> foldAt;   // kind -> its one finding in `out`
    QHash<QString, QStringList> ids;
    for (const DocFinding::Finding &f : findings) {
        const bool folds = f.kind == QLatin1String("cited_not_shipped") ||
                           f.kind == QLatin1String("shipped_not_cited");
        if (!folds) { out << f; continue; }
        // Each message opens with the id it is about.
        const QString id = extractIds(f.message, idPrefix).value(0);
        if (!ids[f.kind].contains(id)) ids[f.kind] << id;
        if (foldAt.contains(f.kind)) continue;
        foldAt.insert(f.kind, out.size());
        out << f;
    }
    for (auto it = foldAt.cbegin(); it != foldAt.cend(); ++it) {
        const QStringList &list = ids[it.key()];
        out[it.value()].line = 0;
        out[it.value()].message =
            QStringLiteral("%1: %2").arg(list.size()).arg(list.join(QStringLiteral(", ")));
    }
    return out;
}

ClaimResult checkClaim(const ParseResult &parsed, const QString &version,
                       const QString &claim) {
    ClaimResult out;
    const auto [words, stems] = readClaim(claim);
    out.words = words;

    // The file runs newest first, so a release holds its own section and
    // every one below it.
    QSet<QString> shipped;
    for (const VersionInfo &vi : parsed.versions) {
        if (out.version.isEmpty() && (version.isEmpty() ? !vi.unreleased
                                                        : vi.version == version))
            out.version = vi.version;
        if (!out.version.isEmpty()) shipped.insert(vi.version);
    }
    if (out.words.isEmpty()) return out;

    for (const Entry &entry : parsed.entries) {
        if (!shipped.contains(entry.version)) continue;
        const QSet<QString> held =
            claimStems(entry.text + QLatin1Char('\n') + entry.body);
        ClaimMatch match;
        for (int i = 0; i < stems.size(); ++i)
            (held.contains(stems.at(i)) ? match.matched : match.missing)
                << out.words.at(i);
        if (!nearEnough(match.matched.size(), out.words.size())) continue;
        match.entry = entry;
        for (const QString &line : entry.body.split(QLatin1Char('\n'))) {
            const QSet<QString> onLine = claimStems(line);
            if (std::any_of(stems.cbegin(), stems.cend(),
                            [&onLine](const QString &s) { return onLine.contains(s); }))
                match.lines << line;
        }
        out.matches << match;
    }
    std::stable_sort(out.matches.begin(), out.matches.end(),
                     [](const ClaimMatch &a, const ClaimMatch &b) {
                         return a.matched.size() > b.matched.size();
                     });
    return out;
}

}  // namespace ChangelogQuery
