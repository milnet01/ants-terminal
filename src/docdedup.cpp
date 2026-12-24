// ANTS-3660 — doc_dedup engine. See docdedup.h for the design and
// docs/specs/ANTS-3660-doc-dedup-find-same-passage.md for the measurements every constant came from.

#include "docdedup.h"

#include "markdownscan.h"

#include <QJsonArray>
#include <QRegularExpression>
#include <QSet>

#include <algorithm>
#include <functional>

namespace DocDedup {
namespace {

// Segmentation classes, spec § 2.1. Kept byte-identical in meaning to the
// ANTS-3666 calibration script, because every constant in the spec is that
// script's output and a segmentation that differs by one rule moves the
// flagship pair by 23x. Headings are MarkdownScan::atxHeading (ANTS-7190):
// on this project's tracked markdown it and the script's `^#{1,6} ` disagree
// on no line outside a fence (measured 2026-12-01).
const QRegularExpression &listRe() {
    static const QRegularExpression re(QStringLiteral("^\\s*(?:[-*+]|\\d+\\.)\\s"));
    return re;
}
const QRegularExpression &tableRe() {
    static const QRegularExpression re(QStringLiteral("^\\s*\\|"));
    return re;
}
// A continuation line: leading whitespace then something. Matches the
// reference's `^\s+\S`, so a blank line ends a list item's continuations.
const QRegularExpression &indentRe() {
    static const QRegularExpression re(QStringLiteral("^\\s+\\S"));
    return re;
}

QString headingKey(const QString &heading) {
    static const QRegularExpression marks(QStringLiteral("^\\s*#*\\s*|\\s*#*\\s*$"));
    return QString(heading).remove(marks).toCaseFolded();
}

// Blanks each named section in place, so segment() sees it as blank lines and
// every other passage keeps its line number. Returns how many it removed.
int blankExcludedSections(QStringList &lines, const QStringList &headings) {
    QSet<QString> wanted;
    for (const QString &h : headings) wanted.insert(headingKey(h));
    int removed = 0;
    int blankedTo = 0;  // 1-based last line already blanked; a nested match is inside it
    for (const MarkdownScan::Heading &h : MarkdownScan::headings(lines)) {
        if (h.line <= blankedTo || !wanted.contains(headingKey(h.text))) continue;
        for (int ln = h.line; ln <= h.endLine; ++ln) lines[ln - 1].clear();
        blankedTo = h.endLine;
        ++removed;
    }
    return removed;
}

// ANTS-7867 — a roadmap item's trailer lines (Layman, Kind, Source …) repeat by
// design, so in a roadmap file they are blanked, each with its wrapped text.
// Returns how many trailers went.
int blankRoadmapTrailers(QStringList &lines, const QString &relPath) {
    static const QRegularExpression roadmapPath(
        QStringLiteral(R"((?:^|/)roadmap(?:\.md$|/))"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression trailer(QStringLiteral(
        R"(^\s*(?:[-*+]\s+)?\*{0,2}(?:Layman|Kind|Source|Lanes|Evidence|Verify|Reload)\*{0,2}:)"));
    if (!roadmapPath.match(relPath).hasMatch()) return 0;

    const QVector<bool> fence = MarkdownScan::fenceMask(lines);
    int removed = 0;
    bool inTrailer = false;
    for (int i = 0; i < lines.size(); ++i) {
        QString &ln = lines[i];
        if (fence.at(i)) { inTrailer = false; continue; }
        if (trailer.match(ln).hasMatch()) {
            inTrailer = true;
            ++removed;
        } else if (ln.trimmed().isEmpty() || listRe().match(ln).hasMatch()
                   || MarkdownScan::atxHeading(ln).level > 0) {
            inTrailer = false;
        }
        if (inTrailer) ln.clear();
    }
    return removed;
}

}  // namespace

QVector<QPair<int, QString>> segment(const QStringList &lines) {
    const QVector<bool> fence = MarkdownScan::fenceMask(lines);
    QVector<QPair<int, QString>> out;
    QStringList cur;
    int start = 0;

    const auto flush = [&] {
        if (!cur.isEmpty()) out.append({start, cur.join(QLatin1Char(' '))});
        cur.clear();
        start = 0;
    };

    const int n = lines.size();
    int i = 0;
    while (i < n) {
        const QString &ln = lines.at(i);
        // A masked fence line acts as a blank: it BREAKS a run rather than
        // joining it. A code sample is not a sentence in the following
        // paragraph.
        const bool breaks = ln.trimmed().isEmpty() || fence.at(i) ||
                            MarkdownScan::atxHeading(ln).level > 0 ||
                            tableRe().match(ln).hasMatch();
        if (breaks) {
            flush();
            ++i;
            continue;
        }
        if (listRe().match(ln).hasMatch()) {
            // A list item is ONE passage: its marker line joined with the
            // indented continuations beneath it, ending at the next marker, the
            // next unindented line, or a fence.
            flush();
            start = i + 1;
            cur << ln.trimmed();
            ++i;
            while (i < n && !fence.at(i) &&
                   indentRe().match(lines.at(i)).hasMatch() &&
                   !listRe().match(lines.at(i)).hasMatch()) {
                cur << lines.at(i).trimmed();
                ++i;
            }
            flush();
            continue;
        }
        if (start == 0) start = i + 1;
        cur << ln.trimmed();
        ++i;
    }
    flush();
    return out;
}

// ANTS-5403 — the figures `paragraph` states, each with up to two words either
// side. Read from the raw text, not normalise()'s words: stripping punctuation
// turns `ANTS-12` and `2026-10-08` into bare numbers. A figure with fewer than
// three real words around it has no position to compare (a list number).
static QVector<QPair<QString, QString>> figuresOf(const QString &paragraph) {
    static const QRegularExpression ws(QStringLiteral("\\s+"));
    static const QRegularExpression edges(
        QStringLiteral("^[^\\p{L}\\p{N}]+|[^\\p{L}\\p{N}]+$"));
    // ANTS-6756 — `k` or `M` directly after a number is its magnitude
    // (90-104k). Matched before lower-casing: `5m` is a unit, like `ms`.
    static const QRegularExpression figure(QStringLiteral(
        "\\A\\d+(?:[.,]\\d+)*[kM]?(?:-\\d+(?:[.,]\\d+)*[kM]?)?\\z"));
    const QString section = QStringLiteral("§");

    QStringList words;
    QVector<bool> isFigure;
    // ANTS-7362 — each regex runs only where it can change the answer: edges
    // strips nothing from a word that starts and ends with a letter or digit,
    // and a figure starts with an ASCII digit.
    const auto isLetterOrNumber = [](QChar c) { return c.isLetterOrNumber(); };
    for (const QString &chunk : paragraph.split(ws, Qt::SkipEmptyParts)) {
        const QString w = chunk.contains(section) ? section
                          : isLetterOrNumber(chunk.front()) && isLetterOrNumber(chunk.back())
                              ? chunk
                              : QString(chunk).remove(edges);
        if (w.isEmpty()) continue;
        const bool fig = w.front() >= QLatin1Char('0') && w.front() <= QLatin1Char('9')
                         && figure.match(w).hasMatch()
                         && (words.isEmpty() || words.last() != section);
        isFigure << fig;
        words << (fig ? w : w.toLower());   // a figure keeps its case: 1.5M
    }

    QVector<QPair<QString, QString>> out;
    for (int i = 0; i < words.size(); ++i) {
        if (!isFigure.at(i)) continue;
        QStringList context;
        int realWords = 0;
        for (int j = qMax(0, i - 2); j <= qMin(i + 2, int(words.size()) - 1); ++j) {
            const bool fig = isFigure.at(j);
            context << (fig ? QStringLiteral("#") : words.at(j));
            if (!fig) ++realWords;
        }
        if (realWords >= 3) out.push_back({context.join(QLatin1Char(' ')), words.at(i)});
    }
    return out;
}

QString normalise(const QString &text) {
    static const QRegularExpression emph(QStringLiteral("[*_`]+"));
    // UseUnicodePropertiesOption so \w means what it means in the reference
    // implementation: an accented letter is a word character, while the em
    // dashes, section signs and arrows this corpus is full of are not.
    static const QRegularExpression punct(
        QStringLiteral("[^\\w\\s]+"), QRegularExpression::UseUnicodePropertiesOption);
    static const QRegularExpression ws(QStringLiteral("\\s+"));

    QString t = text;
    t.remove(emph);                              // inline-code delims + emphasis
    t.replace(punct, QStringLiteral(" "));       // then punctuation
    t.replace(ws, QStringLiteral(" "));          // fold LAST — see the header
    return t.toLower().trimmed();
}

bool isPointerLine(const QString &raw) {
    // Optional list marker, optional "see", then ONE inline link or bare URL,
    // then optional trailing punctuation — and nothing else. A sentence that
    // merely contains a link is prose.
    static const QRegularExpression re(QStringLiteral(
        "^(?:[-*+]\\s+|\\d+\\.\\s+)?(?:[Ss]ee\\s+)?"
        "(?:\\[[^\\]]*\\]\\([^)]*\\)|https?://\\S+)[.,]?$"));
    return re.match(raw.trimmed()).hasMatch();
}

const QStringList &generatedPathGlobs() {
    static const QStringList globs{
        QStringLiteral("*AUTOMATED_AUDIT_REPORT*"),
        QStringLiteral("*superpowers/*"),
    };
    return globs;
}

bool isExcludedPath(const QString &relPath, const Options &opts) {
    // Deliberately NOT QRegularExpression::wildcardToRegularExpression: its `*`
    // stops at a path separator (that is what makes it a *glob*), so
    // `*superpowers/*` never matches `docs/superpowers/plans/x.md` — and
    // crossing separators is the entire point of a path glob here.
    // Qt 6.6's NonPathWildcardConversion says exactly this, but this project's
    // floor is Qt 6.2 (docs/standards/dependencies.md), so the two-line
    // translation is written out rather than raising the floor for it.
    // Compiled once per glob and thread: this runs per document (twice, from
    // the doc_dedup walk and add()), and the globs are a handful of fixed
    // strings, so rebuilding each pattern per call was pure PCRE2 compile cost.
    thread_local QHash<QString, QRegularExpression> compiled;
    for (const QString &glob : opts.excludedPathGlobs) {
        auto cit = compiled.constFind(glob);
        if (cit == compiled.constEnd()) {
            QString rx = QRegularExpression::escape(glob);
            rx.replace(QStringLiteral("\\*"), QStringLiteral(".*"));
            rx.replace(QStringLiteral("\\?"), QStringLiteral("."));
            if (compiled.size() > 256) compiled.clear();
            cit = compiled.insert(glob, QRegularExpression(
                QStringLiteral("\\A(?:") + rx + QStringLiteral(")\\z")));
        }
        if (cit->match(relPath).hasMatch()) return true;
    }
    return false;
}

std::optional<QStringList> excludedHeadingsArg(const QJsonValue &value) {
    if (value.isUndefined() || value.isNull()) return QStringList{};
    if (!value.isArray()) return std::nullopt;
    QStringList out;
    for (const auto elems = value.toArray(); const QJsonValue &v : elems) {
        if (!v.isString() || headingKey(v.toString()).isEmpty()) return std::nullopt;
        out << v.toString();
    }
    return out;
}

void Accumulator::add(const QString &text, const QString &relPath,
                      const Options &opts) {
    m_opts = opts;
    if (isExcludedPath(relPath, opts)) return;

    QStringList lines = text.split(QLatin1Char('\n'));
    if (!opts.excludedHeadings.isEmpty())
        m_sectionsExcluded += blankExcludedSections(lines, opts.excludedHeadings);
    m_trailersExcluded += blankRoadmapTrailers(lines, relPath);
    for (const auto &p : segment(lines)) {
        if (isPointerLine(p.second)) continue;
        const QStringList words =
            normalise(p.second).split(QLatin1Char(' '), Qt::SkipEmptyParts);
        if (words.size() < opts.minWords) continue;
        if (words.size() < opts.shingleSize) continue;

        // Counted BEFORE the cap, so passagesTotal is a true count and the two
        // numbers stay consistent (INV-6). A run that simply stopped walking
        // could not report the first.
        ++m_total;
        if (m_passages.size() >= opts.maxPassages) continue;

        QSet<int> ids;
        for (int i = 0; i + opts.shingleSize <= words.size(); ++i) {
            const QString key =
                words.mid(i, opts.shingleSize).join(QLatin1Char(' '));
            const auto it = m_vocab.constFind(key);
            if (it == m_vocab.constEnd()) {
                const int id = m_vocab.size();   // sequenced before the insert
                m_vocab.insert(key, id);
                ids.insert(id);
            } else {
                ids.insert(*it);
            }
        }
        Entry e;
        e.file     = relPath;
        e.line     = p.first;
        e.shingles = QVector<int>(ids.cbegin(), ids.cend());
        std::sort(e.shingles.begin(), e.shingles.end());
        for (const auto &f : figuresOf(p.second))
            e.figures.push_back({f.first, f.second});
        m_passages.push_back(std::move(e));
    }
}

Result Accumulator::finish() {
    Result r;
    r.passagesTotal    = m_total;
    r.passagesCompared = int(m_passages.size());
    r.sectionsExcluded = m_sectionsExcluded;
    r.trailersExcluded = m_trailersExcluded;
    r.truncated        = m_total > r.passagesCompared;
    m_vocab.clear();   // ANTS-7362 — add() is done with it; scoring reads ids

    // shingle -> passage ids. This plus the per-passage sets is the whole
    // run-scoped footprint (spec § 4); both are needed, because candidate
    // gathering reads the first and exact scoring reads the second.
    QHash<int, QVector<int>> postings;
    for (int i = 0; i < m_passages.size(); ++i)
        for (int s : m_passages.at(i).shingles) postings[s].push_back(i);

    r.distinctShingles = int(postings.size());
    for (auto it = postings.constBegin(); it != postings.constEnd(); ++it) {
        r.totalPostings += int(it->size());
        r.maxPostingLength = qMax(r.maxPostingLength, int(it->size()));
    }

    // (a-index, b-index) alongside pairs, so the clustering can union-find on
    // indices without re-deriving them from (file, line).
    QVector<QPair<int, int>> pairIdx;

    for (int a = 0; a < m_passages.size(); ++a) {
        const QVector<int> &A = m_passages.at(a).shingles;

        // Candidate gathering — and ONLY this step honours maxPostings.
        QSet<int> candSet;
        for (int s : A) {
            const auto it = postings.constFind(s);
            if (it == postings.constEnd()) continue;
            if (it->size() > m_opts.maxPostings) continue;   // INV-7
            for (int b : *it)
                if (b > a) candSet.insert(b);
        }
        QVector<int> cand(candSet.cbegin(), candSet.cend());
        std::sort(cand.begin(), cand.end());   // determinism, not performance

        for (int b : cand) {
            ++r.candidatePairsConsidered;
            const QVector<int> &B = m_passages.at(b).shingles;
            // ANTS-7362 — Jaccard is at most the smaller set's size over the
            // larger's, so a pair whose sizes differ that much cannot reach
            // minSimilarity. Exact: it skips only pairs the merge would drop.
            if (double(qMin(A.size(), B.size())) / qMax(A.size(), B.size())
                < m_opts.minSimilarity)
                continue;

            // Exact Jaccard over the FULL sets: a pruned shingle is counted in
            // both the intersection and the union. Scoring never sees the
            // prune (INV-1 / spec § 2.2).
            int inter = 0;
            for (int i = 0, j = 0; i < A.size() && j < B.size();) {
                if (A.at(i) == B.at(j)) { ++inter; ++i; ++j; }
                else if (A.at(i) < B.at(j)) { ++i; }
                else { ++j; }
            }
            const int uni = A.size() + B.size() - inter;
            const double sim = uni > 0 ? double(inter) / uni : 0.0;
            if (sim < m_opts.minSimilarity) continue;

            // INV-4 — canonicalise so `a` precedes `b` in (file, line) order.
            // Not free: the walk order is the caller's, and a composer that
            // adds documents unsorted would otherwise emit them either way
            // round.
            const Entry &ea = m_passages.at(a);
            const Entry &eb = m_passages.at(b);
            const bool aFirst = ea.file != eb.file ? ea.file < eb.file
                                                   : ea.line < eb.line;
            Pair p;
            p.a = {aFirst ? ea.file : eb.file, aFirst ? ea.line : eb.line};
            p.b = {aFirst ? eb.file : ea.file, aFirst ? eb.line : ea.line};
            p.similarity = sim;
            r.pairs.push_back(p);
            pairIdx.push_back({a, b});
        }
    }

    // Stable report order: strongest first, then by location.
    QVector<int> order(r.pairs.size());
    for (int i = 0; i < order.size(); ++i) order[i] = i;
    std::sort(order.begin(), order.end(), [&](int x, int y) {
        const Pair &px = r.pairs.at(x);
        const Pair &py = r.pairs.at(y);
        if (px.similarity != py.similarity) return px.similarity > py.similarity;
        if (px.a.file != py.a.file) return px.a.file < py.a.file;
        if (px.a.line != py.a.line) return px.a.line < py.a.line;
        if (px.b.file != py.b.file) return px.b.file < py.b.file;
        return px.b.line < py.b.line;
    });
    QVector<Pair> sortedPairs;
    QVector<QPair<int, int>> sortedIdx;
    sortedPairs.reserve(order.size());
    sortedIdx.reserve(order.size());
    for (int i : order) {
        sortedPairs.push_back(r.pairs.at(i));
        sortedIdx.push_back(pairIdx.at(i));
    }
    r.pairs = sortedPairs;
    pairIdx = sortedIdx;

    for (const Pair &p : std::as_const(r.pairs)) {
        DocFinding::Finding f;
        f.verb    = QStringLiteral("doc_dedup");
        f.kind    = QStringLiteral("near_duplicate");
        f.file    = p.a.file;      // anchored at the EARLIER passage
        f.line    = p.a.line;
        f.message = QStringLiteral("near-duplicate of %1:%2 (similarity %3)")
                        .arg(p.b.file)
                        .arg(p.b.line)
                        .arg(p.similarity, 0, 'f', 3);
        f.autoFixable = false;     // report-only, always — INV-5
        f.emissionIndex = int(r.findings.size());
        r.findings.push_back(f);
    }

    // ANTS-5403 — after every near_duplicate, in the same pair order, so
    // INV-10's order still holds within each kind. A context reports only when
    // the two passages share no value under it: a phrase one of them repeats
    // with both values is not a disagreement.
    for (int i = 0; i < r.pairs.size(); ++i) {
        const Pair &p = r.pairs.at(i);
        const Entry *ea = &m_passages.at(pairIdx.at(i).first);
        const Entry *eb = &m_passages.at(pairIdx.at(i).second);
        if (ea->file != p.a.file || ea->line != p.a.line) std::swap(ea, eb);

        const auto valuesAt = [](const Entry &e, const QString &context) {
            QStringList values;
            for (const Figure &f : e.figures)
                if (f.context == context) values << f.value;
            return values;
        };
        QSet<QString> seen;
        for (const Figure &fa : ea->figures) {
            if (seen.contains(fa.context)) continue;
            seen.insert(fa.context);
            const QStringList mine   = valuesAt(*ea, fa.context);
            const QStringList theirs = valuesAt(*eb, fa.context);
            if (theirs.isEmpty()) continue;
            if (std::any_of(mine.cbegin(), mine.cend(),
                            [&](const QString &v) { return theirs.contains(v); }))
                continue;

            DocFinding::Finding f;
            f.verb    = QStringLiteral("doc_dedup");
            f.kind    = QStringLiteral("figure_mismatch");
            f.file    = p.a.file;
            f.line    = p.a.line;
            f.message = QStringLiteral("states %1 where %2:%3 states %4 (near \"%5\")")
                            .arg(mine.first(), p.b.file)
                            .arg(p.b.line)
                            .arg(theirs.first(), fa.context);
            f.emissionIndex = int(r.findings.size());
            r.findings.push_back(f);
        }
    }

    // Clusters: connected components over the REPORTED pairs. N documents
    // sharing one stanza are one thing to fix, not N(N-1)/2 findings.
    QHash<int, int> parent;
    const std::function<int(int)> findRoot = [&](int x) -> int {
        if (!parent.contains(x)) parent.insert(x, x);
        while (parent.value(x) != x) {
            parent[x] = parent.value(parent.value(x));
            x = parent.value(x);
        }
        return x;
    };
    for (const auto &pi : std::as_const(pairIdx)) {
        const int ra = findRoot(pi.first);
        const int rb = findRoot(pi.second);
        if (ra != rb) parent[ra] = rb;
    }
    QHash<int, QVector<int>> groups;
    for (auto it = parent.constBegin(); it != parent.constEnd(); ++it)
        groups[findRoot(it.key())].push_back(it.key());

    QHash<int, double> best;
    for (int i = 0; i < pairIdx.size(); ++i) {
        const int root = findRoot(pairIdx.at(i).first);
        best[root] = qMax(best.value(root, 0.0), r.pairs.at(i).similarity);
    }
    for (auto it = groups.constBegin(); it != groups.constEnd(); ++it) {
        Cluster c;
        QVector<int> members = it.value();
        std::sort(members.begin(), members.end(), [&](int x, int y) {
            const Entry &ex = m_passages.at(x);
            const Entry &ey = m_passages.at(y);
            return ex.file != ey.file ? ex.file < ey.file : ex.line < ey.line;
        });
        for (int m : std::as_const(members))
            c.passages.push_back({m_passages.at(m).file, m_passages.at(m).line});
        c.maxSimilarity = best.value(it.key(), 0.0);
        r.clusters.push_back(c);
    }
    std::sort(r.clusters.begin(), r.clusters.end(),
              [](const Cluster &x, const Cluster &y) {
                  if (x.maxSimilarity != y.maxSimilarity)
                      return x.maxSimilarity > y.maxSimilarity;
                  if (x.passages.size() != y.passages.size())
                      return x.passages.size() > y.passages.size();
                  // Clusters share no passage, so (file, line) of the first
                  // one is a total order; the file alone left ties in hash
                  // order (ANTS-7362).
                  const auto &px = x.passages.first(), &py = y.passages.first();
                  return px.file != py.file ? px.file < py.file : px.line < py.line;
              });
    return r;
}

}  // namespace DocDedup
