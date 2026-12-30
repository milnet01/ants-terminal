// ANTS-5785 — see duplicateblocks.h. Contract:
// tests/features/mcp_duplicate_blocks/spec.md.
//
// Three steps. Every file becomes its compared lines, each interned to an
// id. Every pair of places sharing a short seed run is extended to its
// longest match, skipping a few edited lines while the match stays similar
// enough. Pair matches over the same code are then joined into groups, so
// three copies are one group rather than three pairs.

#include "duplicateblocks.h"
#include "pathvalidation.h"

#include "codewalk.h"
#include "fileoutline.h"   // netBraceDelta
#include "mcprefusal.h"
#include "digitseparator.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QHash>
#include <QJsonArray>
#include <QRegularExpression>
#include <QSet>

#include <algorithm>

namespace DuplicateBlocks {
namespace {

inline constexpr int kSeed = 3;          // lines in a seed run
inline constexpr int kMaxGap = 3;        // edited lines skipped on one side
inline constexpr int kMaxBucket = 30;    // a seed in more places is boilerplate
inline constexpr int kMaxDiffLinesReported = 20;  // changed lines listed per group
inline constexpr int kDefaultMinLines = 5;
inline constexpr int kDefaultTop = 50;
inline constexpr double kDefaultSimilarity = 0.8;

struct File {
    QString rel;
    QStringList raw;      // each compared line as written, trimmed
    QStringList norm;     // what is compared
    QList<int> lineNo;    // its 1-based line in the file
    QList<int> ids;       // norm, interned
};

// The line without a trailing `//` comment, when the `//` is outside quotes.
// A character literal (`'"'`) is skipped whole, so its quote opens no string
// (ANTS-7285); a digit separator (`1'000`) is not one.
QString dropTrailingComment(const QString &t) {
    bool inStr = false;
    for (int i = 0; i + 1 < t.size(); ++i) {
        const QChar c = t.at(i);
        if (c == QLatin1Char('\\')) { ++i; continue; }
        if (!inStr && c == QLatin1Char('\'') && !DigitSeparator::at(t, i)) {
            int j = i + 1;
            while (j < t.size() && t.at(j) != QLatin1Char('\'')) j += t.at(j) == QLatin1Char('\\') ? 2 : 1;
            if (j < t.size()) { i = j; continue; }
        }
        if (c == QLatin1Char('"')) inStr = !inStr;
        if (!inStr && c == QLatin1Char('/') && t.at(i + 1) == QLatin1Char('/')
            && (i == 0 || t.at(i - 1).isSpace()))
            return t.left(i).trimmed();
    }
    return t;
}

// The leads that open a comment line, by the file's kind: in CSS a line may
// open with `#id` or `--name`.
bool opensComment(const QString &t, bool style) {
    for (const char *lead : {"//", "/*", "*", "<!--", "{#"})
        if (t.startsWith(QLatin1String(lead))) return true;
    return !style && (t.startsWith(QLatin1Char('#')) || t.startsWith(QLatin1String("--")));
}

// ANTS-7922 — drops the lines of a list that is written alike in many files and
// is no copied code: an import list over several lines, and a template's table
// head.
class ListSkipper {
public:
    explicit ListSkipper(bool markup) : m_markup(markup) {}

    // True when `t`, a trimmed line, belongs to such a list.
    bool skips(const QString &t) {
        if (!m_close.isEmpty()) {
            if (t.contains(m_close, Qt::CaseInsensitive)) m_close.clear();
            return true;
        }
        struct Opener { QRegularExpression re; QString close; };
        static const QList<Opener> kImports = {
            // Python: from x import (
            {QRegularExpression(QStringLiteral("^from\\s+\\S+\\s+import\\s*\\([^)]*$")), QStringLiteral(")")},
            // JavaScript and TypeScript: import { and export {
            {QRegularExpression(QStringLiteral(
                 "^(?:import(?:\\s+type)?(?:\\s+\\w+\\s*,)?|export(?:\\s+type)?)\\s*\\{[^}]*$")),
             QStringLiteral("}")},
            // Rust: use a::{
            {QRegularExpression(QStringLiteral("^(?:pub(?:\\([^)]*\\))?\\s+)?use\\s+[\\w:]+::\\{[^;]*$")),
             QStringLiteral(";")},
            // Go: import (
            {QRegularExpression(QStringLiteral("^import\\s*\\($")), QStringLiteral(")")}};
        for (const Opener &o : kImports)
            if (o.re.match(t).hasMatch()) {
                m_close = o.close;
                return true;
            }
        if (!m_markup) return false;
        static const QRegularExpression head(QStringLiteral("^<thead[\\s>]"),
                                             QRegularExpression::CaseInsensitiveOption);
        static const QRegularExpression headCell(QStringLiteral("^<th[\\s>]"),
                                                 QRegularExpression::CaseInsensitiveOption);
        if (head.match(t).hasMatch()) {
            const QString close = QStringLiteral("</thead>");
            if (!t.contains(close, Qt::CaseInsensitive)) m_close = close;
            return true;
        }
        return headCell.match(t).hasMatch();
    }

private:
    bool m_markup;
    QString m_close;   // what ends the list being skipped; empty outside one
};

bool compared(const QString &t, bool style) {
    static const QRegularExpression punctOnly(QStringLiteral("^[\\s{}()\\[\\];,.:]*$"));
    static const QRegularExpression elseLine(QStringLiteral("^\\}?\\s*else\\s*\\{?$"));
    static const QRegularExpression access(
        QStringLiteral("^(?:public|private|protected)(?:\\s+(?:slots|Q_SLOTS))?\\s*:$"));
    static const QRegularExpression import(
        QStringLiteral("^(?:import\\s|from\\s+\\S+\\s+import\\s|using\\s+namespace\\s|package\\s"
                       "|(?:pub\\s+)?use\\s+[\\w:\\\\]+[^=(]*;$)"));
    if (t.isEmpty() || opensComment(t, style)) return false;
    return !punctOnly.match(t).hasMatch() && !elseLine.match(t).hasMatch()
        && !access.match(t).hasMatch() && !import.match(t).hasMatch();
}

QString normaliseNames(const QString &t) {
    static const QRegularExpression str(QStringLiteral("\"(?:\\\\.|[^\"\\\\])*\"|'(?:\\\\.|[^'\\\\])*'"));
    static const QRegularExpression num(QStringLiteral("\\b\\d[\\w.]*\\b"));
    static const QRegularExpression ident(QStringLiteral("\\b[A-Za-z_]\\w*\\b"));
    static const QSet<QString> kKeywords = {
        QStringLiteral("if"), QStringLiteral("else"), QStringLiteral("for"), QStringLiteral("while"),
        QStringLiteral("do"), QStringLiteral("switch"), QStringLiteral("case"), QStringLiteral("default"),
        QStringLiteral("return"), QStringLiteral("break"), QStringLiteral("continue"),
        QStringLiteral("const"), QStringLiteral("auto"), QStringLiteral("static"), QStringLiteral("new"),
        QStringLiteral("delete"), QStringLiteral("true"), QStringLiteral("false"), QStringLiteral("nullptr"),
        QStringLiteral("this"), QStringLiteral("void"), QStringLiteral("int"), QStringLiteral("bool"),
        QStringLiteral("def"), QStringLiteral("in"), QStringLiteral("not"), QStringLiteral("and"),
        QStringLiteral("or"), QStringLiteral("None"), QStringLiteral("self"), QStringLiteral("try"),
        QStringLiteral("catch"), QStringLiteral("except"), QStringLiteral("throw"), QStringLiteral("raise")};
    QString s = t;
    s.replace(str, QStringLiteral("S"));
    s.replace(num, QStringLiteral("N"));
    QString out;
    int last = 0;
    for (auto it = ident.globalMatch(s); it.hasNext();) {
        const auto m = it.next();
        out += s.mid(last, m.capturedStart() - last);
        const QString w = m.captured(0);
        out += (kKeywords.contains(w) || w == QLatin1String("S") || w == QLatin1String("N"))
                   ? w : QStringLiteral("I");
        last = int(m.capturedEnd());
    }
    out += s.mid(last);
    return out;
}

// The line that ends the TypeScript interface or type alias opening on line
// `first`, or -1 when none is found within kMaxTypeLines.
int typeDeclarationEnd(const QStringList &lines, int first) {
    constexpr int kMaxTypeLines = 1000;
    static const QRegularExpression interfaceHead(QStringLiteral("\\binterface\\s"));
    static const QRegularExpression templateText(QStringLiteral("`(?:\\\\.|[^`\\\\])*`"));
    // An alias with no `;` goes on while one line ends, or the next begins, so.
    static const QRegularExpression goesOn(QStringLiteral("(?:[=|&<,(\\[:?]|=>)$"));
    static const QRegularExpression continues(QStringLiteral("^[=|&<>,()\\[\\]:?{}]"));
    const bool isInterface = interfaceHead.match(lines.at(first)).hasMatch();
    bool inComment = false, opened = false;
    QString rawClose;
    int depth = 0;
    QString last;   // the declaration's last code so far, trimmed
    int lastLine = first;
    for (int i = first; i < lines.size() && i - first < kMaxTypeLines; ++i) {
        QString line = lines.at(i);
        line.remove(templateText);
        int lastCode = -1;
        const int delta = FileOutline::netBraceDelta(line, inComment, rawClose, nullptr, &lastCode);
        const QString code = line.left(lastCode + 1).trimmed();
        if (code.isEmpty()) continue;
        if (i > first && depth == 0 && !isInterface && !goesOn.match(last).hasMatch()
            && !continues.match(code).hasMatch())
            return lastLine;
        depth += delta;
        opened = opened || code.contains(QLatin1Char('{'));
        if (depth < 0) return -1;
        last = code;
        lastLine = i;
        if (depth == 0 && (isInterface ? opened : code.endsWith(QLatin1Char(';')))) return i;
    }
    return !isInterface && depth == 0 ? lastLine : -1;
}

// ANTS-8138 — true for each line of a TypeScript interface or type alias
// written over several lines: with names ignored, one looks like any other. A
// declaration whose end is not found marks nothing, so no code is lost to a
// shape typeDeclarationEnd() does not know.
QList<bool> typeDeclarationLines(const QStringList &lines) {
    static const QRegularExpression head(QStringLiteral(
        "^\\s*(?:export\\s+)?(?:default\\s+)?(?:declare\\s+)?"
        "(?:interface\\s+\\w|type\\s+\\w+\\s*(?:[=<]|$))"));
    QList<bool> isType(lines.size(), false);
    for (int i = 0; i < lines.size(); ++i) {
        if (!head.match(lines.at(i)).hasMatch()) continue;
        const int end = typeDeclarationEnd(lines, i);
        if (end <= i) continue;
        std::fill(isType.begin() + i, isType.begin() + end + 1, true);
        i = end;
    }
    return isType;
}

File load(const QString &rel, const QString &text, bool names,
          const QList<QRegularExpression> &ignore, QHash<QString, int> *vocab) {
    static const QRegularExpression ws(QStringLiteral("\\s+"));
    File f;
    f.rel = rel;
    const bool style = CodeWalk::isStyleSheet(rel);
    ListSkipper lists(CodeWalk::isMarkupPage(rel));
    const auto ignored = [&ignore](const QString &t) {
        return std::any_of(ignore.cbegin(), ignore.cend(),
                           [&t](const QRegularExpression &re) { return re.match(t).hasMatch(); });
    };
    const QStringList lines = text.split(QLatin1Char('\n'));
    static const QRegularExpression typeScript(QStringLiteral("\\.[cm]?tsx?$"));
    const QList<bool> isType = names && typeScript.match(rel).hasMatch()
        ? typeDeclarationLines(lines) : QList<bool>(lines.size(), false);
    for (int i = 0; i < lines.size(); ++i) {
        const QString t = dropTrailingComment(lines.at(i).trimmed());
        if (isType.at(i) || lists.skips(t) || !compared(t, style) || ignored(t)) continue;
        QString n = QString(t).replace(ws, QStringLiteral(" "));
        if (names) n = normaliseNames(n);
        f.raw.append(t);
        f.norm.append(n);
        f.lineNo.append(i + 1);
        auto known = vocab->constFind(n);
        f.ids.append(known != vocab->cend() ? known.value()
                                            : vocab->insert(n, int(vocab->size())).value());
    }
    return f;
}

struct DiffLine {
    int file = 0;
    int index = 0;   // a compared-line index
};

// One pair of places and how far they match, in compared-line indices.
struct Match {
    int fa = 0, sa = 0, ea = 0;   // [sa, ea)
    int fb = 0, sb = 0, eb = 0;
    int matched = 0;
    double similarity = 1.0;
    bool diverged = false;
    QList<DiffLine> diff;
};

class Finder {
public:
    Finder(const QList<File> &files, int minLines, double similarity, bool names)
        : m_files(files), m_minLines(minLines), m_similarity(similarity), m_names(names) {}

    QList<Match> run() {
        const int k = qMin(kSeed, m_minLines);
        QHash<QByteArray, QList<QPair<int, int>>> seeds;
        for (int f = 0; f < m_files.size(); ++f) {
            const QList<int> &ids = m_files.at(f).ids;
            for (int p = 0; p + k <= ids.size(); ++p) {
                // A line repeated over and over is not code written twice.
                bool same = true;
                for (int i = 1; i < k; ++i) same = same && ids.at(p + i) == ids.at(p);
                if (same && k > 1) continue;
                QByteArray key;
                for (int i = 0; i < k; ++i) key += QByteArray::number(ids.at(p + i)) + ',';
                seeds[key].append({f, p});
            }
        }
        // ANTS-7371 — the buckets extended, in order of their first position:
        // QHash order changes with the process's hash seed, and the order of
        // the matches decides how Grouper widens overlapping sites.
        QList<const QList<QPair<int, int>> *> buckets;
        for (auto it = seeds.cbegin(); it != seeds.cend(); ++it)
            if (it.value().size() >= 2 && it.value().size() <= kMaxBucket)
                buckets.append(&it.value());
        std::sort(buckets.begin(), buckets.end(),
                  [](const auto *a, const auto *b) { return a->first() < b->first(); });
        // Which seeds the loop below extends, for extend()'s first-seed test.
        m_extended.clear();
        for (const File &f : m_files) m_extended.append(QList<bool>(f.ids.size(), false));
        for (const auto *b : std::as_const(buckets))
            for (const QPair<int, int> &at : *b) m_extended[at.first][at.second] = true;
        QList<Match> out;
        for (const auto *bucket : std::as_const(buckets)) {
            const QList<QPair<int, int>> &b = *bucket;
            for (int x = 0; x < b.size(); ++x)
                for (int y = x + 1; y < b.size(); ++y) {
                    Match m;
                    if (extend(b.at(x), b.at(y), k, &m)) out.append(m);
                }
        }
        return out;
    }

private:
    int id(int f, int p) const { return m_files.at(f).ids.at(p); }
    int size(int f) const { return int(m_files.at(f).ids.size()); }

    // Grows the seed at a and b into the longest match. False when it is not
    // a match's first seed, overlaps itself, or stays under min_lines.
    bool extend(QPair<int, int> a, QPair<int, int> b, int k, Match *m) const {
        const int fa = a.first, fb = b.first;
        int pa = a.second, pb = b.second;
        if (fa == fb && pa > pb) std::swap(pa, pb);
        if (fa == fb && pb - pa < k) return false;
        // Not the match's first seed when an earlier seed of the same run is
        // one run() extends: that seed's match covers this one. A run whose
        // earlier seeds are all skipped (a repeated line, a crowded bucket)
        // starts here instead.
        for (int j = 1; pa - j >= 0 && pb - j >= 0 && id(fa, pa - j) == id(fb, pb - j); ++j)
            if (m_extended.at(fa).at(pa - j)) return false;
        // In one file the first copy must end before the second begins.
        const int limitA = fa == fb ? pb : size(fa);
        // How many compared lines match from fromA and fromB on.
        const auto runLength = [&](int fromA, int fromB) {
            int n = 0;
            while (fromA + n < limitA && fromB + n < size(fb) && id(fa, fromA + n) == id(fb, fromB + n)) ++n;
            return n;
        };
        // With normalise_names, the lines of a matched run whose raw text
        // differs: the copies renamed something there.
        const auto recordRenamed = [&](int fromA, int fromB, int n) {
            if (!m_names) return;
            for (int i = 0; i < n; ++i) {
                if (m_files.at(fa).raw.at(fromA + i) == m_files.at(fb).raw.at(fromB + i)) continue;
                m->diverged = true;
                if (m->diff.size() < kMaxDiffLinesReported) m->diff.append({fa, fromA + i});
                if (m->diff.size() < kMaxDiffLinesReported) m->diff.append({fb, fromB + i});
            }
        };
        int matched = runLength(pa, pb);
        recordRenamed(pa, pb, matched);
        int ea = pa + matched, eb = pb + matched;
        for (bool grew = true; grew;) {
            grew = false;
            for (int total = 1; total <= 2 * kMaxGap && !grew; ++total)
                for (int ga = 0; ga <= qMin(total, kMaxGap) && !grew; ++ga) {
                    const int gb = total - ga;
                    if (gb > kMaxGap) continue;
                    const int na = ea + ga, nb = eb + gb;
                    if (na + 1 >= limitA || nb + 1 >= size(fb)) continue;
                    if (id(fa, na) != id(fb, nb) || id(fa, na + 1) != id(fb, nb + 1)) continue;
                    // Measure the resumed run before recording anything.
                    const int n = runLength(na, nb);
                    const int spanA = na + n - pa, spanB = nb + n - pb;
                    const double sim = double(matched + n) / double(qMax(spanA, spanB));
                    if (sim < m_similarity) continue;
                    for (int i = ea; i < na; ++i)
                        if (m->diff.size() < kMaxDiffLinesReported) m->diff.append({fa, i});
                    for (int i = eb; i < nb; ++i)
                        if (m->diff.size() < kMaxDiffLinesReported) m->diff.append({fb, i});
                    recordRenamed(na, nb, n);
                    matched += n;
                    ea = na + n;
                    eb = nb + n;
                    m->diverged = true;
                    m->similarity = sim;
                    grew = true;
                }
        }
        if (matched < m_minLines) return false;
        m->fa = fa; m->sa = pa; m->ea = ea;
        m->fb = fb; m->sb = pb; m->eb = eb;
        m->matched = matched;
        return true;
    }

    const QList<File> &m_files;
    QList<QList<bool>> m_extended;   // per file, per seed position
    int m_minLines;
    double m_similarity;
    bool m_names;
};

// A site: one place a group's code sits, in compared-line indices.
struct Site {
    int file = 0, start = 0, end = 0;   // [start, end)
};

class Grouper {
public:
    // The node for a range: an existing site in the same file overlapping at
    // least half of the shorter range, widened to cover both, else a new one.
    int node(int file, int start, int end) {
        // ANTS-7371 — only this file's sites, still in creation order.
        QList<int> &sameFile = m_byFile[file];
        for (const int i : std::as_const(sameFile)) {
            Site &s = m_sites[i];
            const int overlap = qMin(s.end, end) - qMax(s.start, start);
            if (overlap * 2 >= qMin(s.end - s.start, end - start)) {
                s.start = qMin(s.start, start);
                s.end = qMax(s.end, end);
                return i;
            }
        }
        m_sites.append({file, start, end});
        m_parent.append(int(m_parent.size()));
        sameFile.append(int(m_sites.size()) - 1);
        return int(m_sites.size()) - 1;
    }
    // A loop, not recursion: with no union by rank a parent chain can be as
    // long as the site count, which grows with the tree scanned (ANTS-5444).
    int find(int i) {
        int root = i;
        while (m_parent[root] != root) root = m_parent[root];
        while (m_parent[i] != root) {  // point every site on the path at the root
            const int up = m_parent[i];
            m_parent[i] = root;
            i = up;
        }
        return root;
    }
    void unite(int a, int b) { m_parent[find(a)] = find(b); }
    const QList<Site> &sites() const { return m_sites; }

private:
    QList<Site> m_sites;
    QHash<int, QList<int>> m_byFile;   // file -> its m_sites rows, oldest first
    QList<int> m_parent;
};

// A group: the sites one or more matches tie together, and what the matches
// say about them.
struct Group {
    QList<int> sites;        // positions in Grouper::sites(), before the merge
    QList<int> mergedSites;  // positions in the merged site list, after it
    int lines = 0;
    double similarity = 1.0;
    bool diverged = false;
    QList<DiffLine> diff;
};

struct Options {
    int minLines = kDefaultMinLines;
    double similarity = kDefaultSimilarity;
    int top = kDefaultTop;
    int maxDiff = kMaxDiffLinesReported;
    bool names = false;
    QList<QRegularExpression> ignore;
};

// The arguments, or a bad_args refusal.
QJsonObject parseOptions(const QJsonObject &args, const QString &verb, Options *o) {
    QJsonObject bad = mcp::boundedInt(args, verb, QStringLiteral("min_lines"),
                                      kDefaultMinLines, 2, 200, &o->minLines);
    if (!bad.isEmpty()) return bad;
    o->similarity = args.value(QStringLiteral("similarity")).toDouble(kDefaultSimilarity);
    if (o->similarity < 0.5 || o->similarity > 1.0)
        return mcp::refusal(QStringLiteral("bad_args"),
                            QStringLiteral("duplicate_blocks: \"similarity\" must be 0.5 to 1"));
    bad = mcp::boundedInt(args, verb, QStringLiteral("top"), kDefaultTop, 1, 500, &o->top);
    if (!bad.isEmpty()) return bad;
    bad = mcp::boundedInt(args, verb, QStringLiteral("max_diff"), kMaxDiffLinesReported, 0,
                          kMaxDiffLinesReported, &o->maxDiff);
    if (!bad.isEmpty()) return bad;
    o->names = args.value(QStringLiteral("normalise_names")).toBool(false);
    QStringList ignore;
    bad = mcp::stringList(args, verb, QStringLiteral("ignore"), &ignore);
    if (!bad.isEmpty()) return bad;
    for (const QString &pattern : std::as_const(ignore)) {
        const QRegularExpression re(pattern);
        if (!re.isValid())
            return mcp::refusal(QStringLiteral("bad_args"),
                                QStringLiteral("%1: \"ignore\" holds \"%2\", not a regular expression: %3")
                                    .arg(verb, pattern, re.errorString()));
        o->ignore.append(re);
    }
    return {};
}

QList<File> loadFiles(const QString &rootCanonical, const QStringList &paths, const Options &opt,
                      int *linesCompared) {
    const QDir root(rootCanonical);
    QHash<QString, int> vocab;
    QList<File> files;
    for (const QString &abs : paths) {
        QFile in;   // ANTS-6454 — re-checked at the open, not only at the walk
        if (!PathValidation::openInsideProject(in, rootCanonical, abs)) continue;
        files.append(load(root.relativeFilePath(abs), QString::fromUtf8(in.readAll()), opt.names,
                          opt.ignore, &vocab));
        *linesCompared += int(files.last().ids.size());
    }
    return files;
}

// Ties each match's two ranges to sites (Grouper::node merges a range into a
// site it overlaps by at least half the shorter range) and the matches sharing
// a site into one group.
QHash<int, Group> groupMatches(const QList<Match> &matches, Grouper &g) {
    QList<QPair<int, int>> matchNodes;
    for (const Match &m : matches) {
        const int a = g.node(m.fa, m.sa, m.ea);
        const int b = g.node(m.fb, m.sb, m.eb);
        matchNodes.append({a, b});
    }
    for (const auto &ab : std::as_const(matchNodes)) g.unite(ab.first, ab.second);

    QHash<int, Group> groups;
    for (int i = 0; i < g.sites().size(); ++i) groups[g.find(i)].sites.append(i);
    for (int i = 0; i < matches.size(); ++i) {
        const Match &m = matches.at(i);
        Group &gr = groups[g.find(matchNodes.at(i).first)];
        gr.lines = qMax(gr.lines, m.matched);
        gr.similarity = qMin(gr.similarity, m.similarity);
        gr.diverged = gr.diverged || m.diverged;
        for (const DiffLine &d : m.diff) {
            bool seen = false;
            for (const DiffLine &e : std::as_const(gr.diff))
                seen = seen || (e.file == d.file && e.index == d.index);
            if (!seen && gr.diff.size() < kMaxDiffLinesReported) gr.diff.append(d);
        }
    }
    return groups;
}

// A site widened after another was made can come to overlap it; the two are
// one place. Unlike Grouper::node's half-overlap rule, ANY overlap or touch
// merges here, since both already belong to one group. Returns the groups
// with two or more places left, largest first; `merged` gets the sites.
QList<Group> mergeSites(QHash<int, Group> &groups, const Grouper &g,
                        const QList<File> &files, QList<Site> *merged) {
    QList<Group> ordered;
    for (Group &gr : groups) {
        std::sort(gr.sites.begin(), gr.sites.end(), [&](int x, int y) {
            const Site &a = g.sites().at(x), &b = g.sites().at(y);
            return a.file != b.file ? files.at(a.file).rel < files.at(b.file).rel : a.start < b.start;
        });
        QList<int> kept;
        for (int si : std::as_const(gr.sites)) {
            const Site &s = g.sites().at(si);
            if (!kept.isEmpty()) {
                Site &last = (*merged)[kept.last()];
                if (last.file == s.file && s.start <= last.end) {
                    last.end = qMax(last.end, s.end);
                    continue;
                }
            }
            merged->append(s);
            kept.append(int(merged->size()) - 1);
        }
        gr.mergedSites = kept;
        if (gr.mergedSites.size() >= 2) ordered.append(gr);
    }
    std::sort(ordered.begin(), ordered.end(), [&](const Group &a, const Group &b) {
        if (a.lines != b.lines) return a.lines > b.lines;
        if (a.mergedSites.size() != b.mergedSites.size())
            return a.mergedSites.size() > b.mergedSites.size();
        const Site &sa = merged->at(a.mergedSites.first()), &sb = merged->at(b.mergedSites.first());
        if (sa.file != sb.file) return files.at(sa.file).rel < files.at(sb.file).rel;
        return sa.start < sb.start;
    });
    return ordered;
}

QJsonObject groupJson(const Group &gr, const QList<Site> &merged, const QList<File> &files,
                      int maxDiff) {
    QJsonArray sites;
    for (int si : gr.mergedSites) {
        const Site &s = merged.at(si);
        const File &f = files.at(s.file);
        QJsonObject o;
        o[QStringLiteral("file")] = f.rel;
        o[QStringLiteral("start")] = f.lineNo.at(s.start);
        o[QStringLiteral("end")] = f.lineNo.at(s.end - 1);
        sites.append(o);
    }
    const Site &first = merged.at(gr.mergedSites.first());
    const QString text = files.at(first.file).norm.mid(first.start, first.end - first.start)
                             .join(QLatin1Char('\n'));
    QJsonArray diff;
    for (const DiffLine &d : gr.diff.first(qMin<qsizetype>(maxDiff, gr.diff.size()))) {
        QJsonObject o;
        o[QStringLiteral("file")] = files.at(d.file).rel;
        o[QStringLiteral("line")] = files.at(d.file).lineNo.at(d.index);
        o[QStringLiteral("text")] = files.at(d.file).raw.at(d.index);
        diff.append(o);
    }
    QJsonObject o;
    o[QStringLiteral("id")] = QStringLiteral("dup:") + QString::fromLatin1(
        QCryptographicHash::hash(text.toUtf8(), QCryptographicHash::Sha1).toHex().left(12));
    o[QStringLiteral("lines")] = gr.lines;
    o[QStringLiteral("copies")] = int(gr.mergedSites.size());
    o[QStringLiteral("diverged")] = gr.diverged;
    o[QStringLiteral("finding_shape")] = gr.mergedSites.size() >= 3 || gr.diverged;
    o[QStringLiteral("similarity")] = gr.similarity;
    o[QStringLiteral("sites")] = sites;
    o[QStringLiteral("diff")] = diff;
    return o;
}

} // namespace

QJsonObject run(const QString &rootCanonical, const QJsonObject &args) {
    const QString verb = QStringLiteral("duplicate_blocks");
    Options opt;
    if (QJsonObject bad = parseOptions(args, verb, &opt); !bad.isEmpty()) return bad;

    const CodeWalk::Result walked = CodeWalk::collectFromArgs(rootCanonical, args, verb, /*includeStyles=*/true);
    if (!walked.refusal.isEmpty()) return walked.refusal;

    int linesCompared = 0;
    const QList<File> files = loadFiles(rootCanonical, walked.files, opt, &linesCompared);
    const QList<Match> matches = Finder(files, opt.minLines, opt.similarity, opt.names).run();
    Grouper g;
    QHash<int, Group> groups = groupMatches(matches, g);
    QList<Site> merged;
    const QList<Group> ordered = mergeSites(groups, g, files, &merged);

    QJsonArray out;
    for (int i = 0; i < ordered.size() && i < opt.top; ++i)
        out.append(groupJson(ordered.at(i), merged, files, opt.maxDiff));

    QJsonObject scanned = CodeWalk::scannedSummary(walked);
    scanned[QStringLiteral("lines_compared")] = linesCompared;
    scanned[QStringLiteral("groups_total")] = int(ordered.size());
    scanned[QStringLiteral("rows_truncated")] = ordered.size() > opt.top;
    QJsonObject env;
    env[QStringLiteral("ok")] = true;
    env[QStringLiteral("groups")] = out;
    env[QStringLiteral("top")] = opt.top;
    env[QStringLiteral("scanned")] = scanned;
    return env;
}

} // namespace DuplicateBlocks
