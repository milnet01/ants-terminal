// ANTS-5734 — see trace.h. One pass: walk the project (§ 2.5), read each
// file once, find the name as a whole word, parse only the files that hold
// it (their rows come from the cache when unchanged), then join the
// documents, spec invariants and roadmap items (§ 2.7) and page the rows
// under the byte cap (§ 2.2).

#include "trace/trace.h"

#include "codewalk.h"
#include "focusedtest.h"
#include "hostexec.h"
#include "markdownscan.h"
#include "utf8cut.h"
#include "pathvalidation.h"
#include "projectsettings.h"
#include "readregion.h"
#include "specparse.h"
#include "trace/depth.h"
#include "trace/extract.h"
#include "trace/languages.h"
#include "trace/queries.h"
#include "walkrules.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMap>
#include <QProcess>
#include <QRegularExpression>
#include <QSet>

#include <algorithm>
#include <cstring>
#include <optional>
#include <tuple>

namespace trace {

namespace {

constexpr int kMaxWalkFiles = 5000;                 // § 2.5, SymbolQuery's cap
constexpr qint64 kMaxFileBytes = 2LL * 1024 * 1024;  // § 2.5
// § 2.1 — the read family's caps (ANTS-7463, F458: taken, not copied).
constexpr int kDefaultMaxBytes = ReadRegion::kDefaultBytesCap;
constexpr int kMaxBytesCeiling = ReadRegion::kMaxBytesCeiling;
constexpr int kTextMax = 200;                        // a row's quoted line
constexpr int kGitListMs = 10000;                    // git ls-files' time budget

// ANTS-5748 / § 2.5 — every path git would track under `root`, ignored ones
// left out, sorted by path. Nothing where `root` is not in a git checkout, or
// git is absent, fails or overruns: the caller then walks the directory.
std::optional<QStringList> gitListedPaths(const QString &root) {
    QProcess git;
    HostExec::start(git, QStringLiteral("git"),
              {QStringLiteral("-C"), root, QStringLiteral("ls-files"),
               QStringLiteral("--cached"), QStringLiteral("--others"),
               QStringLiteral("--exclude-standard"), QStringLiteral("--deduplicate"),
               QStringLiteral("-z")});
    if (!git.waitForFinished(kGitListMs)) {
        git.kill();
        git.waitForFinished();
        return std::nullopt;
    }
    if (git.exitStatus() != QProcess::NormalExit || git.exitCode() != 0)
        return std::nullopt;
    QStringList paths;
    for (const QByteArray &p : git.readAllStandardOutput().split('\0'))
        if (!p.isEmpty()) paths << QString::fromUtf8(p);
    paths.sort();
    return paths;
}

const QStringList &allSections() {
    static const QStringList s = {
        QStringLiteral("definitions"), QStringLiteral("callers"),
        QStringLiteral("callees"),     QStringLiteral("references"),
        QStringLiteral("tests"),       QStringLiteral("docs"),
        QStringLiteral("spec_invariants"), QStringLiteral("roadmap_items")};
    return s;
}

QJsonObject refuse(const char *code, const QString &message) {
    return {{QStringLiteral("ok"), false},
            {QStringLiteral("error"), QStringLiteral("trace: ") + message},
            {QStringLiteral("code"), QString::fromLatin1(code)}};
}

bool isWordByte(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '_';
}

// Byte offsets of `needle` in `hay` as a whole word.
QVector<int> wholeWordHits(const QByteArray &hay, const QByteArray &needle) {
    QVector<int> out;
    if (needle.isEmpty()) return out;
    qsizetype i = 0;
    while ((i = hay.indexOf(needle, i)) >= 0) {
        const bool before = i == 0 || !isWordByte(hay.at(i - 1));
        const qsizetype e = i + needle.size();
        const bool after = e >= hay.size() || !isWordByte(hay.at(e));
        if (before && after) out.append(int(i));
        i += 1;
    }
    return out;
}

bool isPathByte(char c) { return isWordByte(c) || c == '-' || c == '.' || c == '/'; }

// Path mode (§ 2.7): the project-relative path, and the basename where it
// is unique, each bounded so "probe.service" does not match
// "probe.services". A basename hit inside a full-path hit is dropped.
QVector<int> pathHits(const QByteArray &hay, const QByteArray &rel, const QByteArray &base) {
    QVector<int> out;
    QVector<std::pair<int, int>> full;
    auto scan = [&](const QByteArray &needle, bool slashBefore) {
        QVector<int> hits;
        qsizetype i = 0;
        while (!needle.isEmpty() && (i = hay.indexOf(needle, i)) >= 0) {
            const char b = i > 0 ? hay.at(i - 1) : ' ';
            const bool beforeOk = i == 0 || (!isPathByte(b) || (slashBefore && b == '/'));
            const qsizetype e = i + needle.size();
            const char a = e < hay.size() ? hay.at(e) : ' ';
            const bool afterOk = !(isWordByte(a) || a == '-' || a == '/');
            if (beforeOk && afterOk) hits.append(int(i));
            i += 1;
        }
        return hits;
    };
    for (int h : scan(rel, false)) {
        out.append(h);
        full.append({h, h + int(rel.size())});
    }
    if (!base.isEmpty() && base != rel) {
        for (int h : scan(base, true)) {
            const bool inside = std::any_of(full.begin(), full.end(), [&](const auto &r) {
                return h >= r.first && h < r.second;
            });
            if (!inside) out.append(h);
        }
    }
    std::sort(out.begin(), out.end());
    return out;
}

// Line starts, for byte offset -> (1-based line, 0-based column).
struct LineIndex {
    QVector<int> starts;
    explicit LineIndex(const QByteArray &text) {
        starts.append(0);
        for (int i = 0; i < text.size(); ++i)
            if (text.at(i) == '\n') starts.append(i + 1);
    }
    int lineOf(int byte) const {
        return int(std::upper_bound(starts.begin(), starts.end(), byte) - starts.begin());
    }
    int columnOf(int byte) const { return byte - starts.at(lineOf(byte) - 1); }
    QString textOf(const QByteArray &text, int line) const {
        const int s = starts.at(line - 1);
        const int e = line < starts.size() ? starts.at(line) - 1 : int(text.size());
        QByteArray t = text.mid(s, e - s).trimmed();
        if (t.size() > kTextMax) t = Utf8Cut::prefix(t, kTextMax);
        return QString::fromUtf8(t);
    }
};

bool inAny(const QVector<ByteRange> &ranges, uint32_t b) {
    return std::any_of(ranges.begin(), ranges.end(),
                       [b](const ByteRange &r) { return r.contains(b); });
}

// One row, with the key § 2.2's order sorts it by.
struct Row {
    QString file;
    int line = 0;
    int column = 0;
    QString tie;   // a last key, so two rows on one spot keep one order
    QJsonValue value;
    qint64 seq = 0;   // the order rows were found in; the key after `tie`
};

bool rowBefore(const Row &a, const Row &b) {
    return std::tie(a.file, a.line, a.column, a.tie, a.seq) <
           std::tie(b.file, b.line, b.column, b.tie, b.seq);
}

// ANTS-6503 — a section's rows: every one is counted, and only the first
// `keep` in § 2.2's order are held. A page shows rows [offset, offset + page)
// of one sequence spanning the sections, so a section's share of it lies in
// its own first offset + page rows. Should the held rows run out first,
// pageInto ends the page there, with next_offset.
class RowWindow {
public:
    explicit RowWindow(qint64 keep = 1) : m_keep(qMax<qint64>(1, keep)) {}

    void add(Row r) {
        ++m_total;
        if (m_heap.size() < m_keep) {
            m_heap.append(std::move(r));
            std::push_heap(m_heap.begin(), m_heap.end(), rowBefore);
        } else if (rowBefore(r, m_heap.front())) {
            std::pop_heap(m_heap.begin(), m_heap.end(), rowBefore);
            m_heap.back() = std::move(r);
            std::push_heap(m_heap.begin(), m_heap.end(), rowBefore);
        }
    }
    // Another window's rows and count, as if each had been added here.
    void absorb(RowWindow &&other) {
        m_total += other.m_total - other.m_heap.size();
        for (Row &r : other.m_heap) add(std::move(r));
        other.m_heap.clear();
    }
    qint64 total() const { return m_total; }
    // The held rows in § 2.2's order; the window keeps its count.
    QVector<Row> takeSorted() {
        std::sort_heap(m_heap.begin(), m_heap.end(), rowBefore);
        return std::exchange(m_heap, {});
    }

private:
    qint64 m_keep;
    qint64 m_total = 0;
    QVector<Row> m_heap;   // a max-heap by rowBefore: front() is the last held row
};

// ANTS-6503 — about how many rows one page holds: a row's JSON is rarely
// under kRowBytesFloor bytes. A guess too small costs a page cut short, which
// next_offset continues, never a row.
constexpr int    kRowBytesFloor = 40;
constexpr qint64 kMaxPageRows   = 65536;
qint64 pageRows(int maxBytes) {
    return qBound(qint64(1), qint64(maxBytes) / kRowBytesFloor + 1, kMaxPageRows);
}

// What the per-file pass gathers.
struct Gathered {
    explicit Gathered(qint64 keepRows) : keep(keepRows), defRows(keep), docRows(keep) {}

    qint64 keep;                                // rows each window holds
    qint64 nextSeq = 0;
    RowWindow defRows, docRows;
    // Callers and references by language family, so narrowByQualifier can
    // drop a family whole and still hold each other family's first rows.
    QMap<QString, RowWindow> callersByFamily, refsByFamily;
    NamesByFamily callerNames;                  // depth 1's, for the depth walk
    QVector<CalleeHit> callees;                 // depth 1's; filled when asked for
    QSet<QString> defFamilies;
    QSet<QString> testFiles;
    QStringList defFiles;
    QHash<QString, QString> fileLang;           // rel -> language id
    QMap<QString, int> noGrammarFiles;          // lang -> files present
    QMap<QString, QString> noGrammarDetail;     // lang -> why
    QSet<QString> grammarLangs;                 // languages read, with files
    QMap<QString, QString> limitsByLang;        // ... of those, the ones with a hit
    QStringList tooLarge, timedOut, parseErrors;
    QSet<QString> parsed;                       // every file parsed, by any pass
    int filesWithErrors = 0;
    int depthErrors = 0;                        // of those, read by the depth walk alone

    void add(RowWindow &w, Row r) {
        r.seq = nextSeq++;
        w.add(std::move(r));
    }
    RowWindow &family(QMap<QString, RowWindow> &byFamily, const QString &lang) {
        const QString key = langFamily(lang);
        auto it = byFamily.find(key);
        if (it == byFamily.end()) it = byFamily.insert(key, RowWindow(keep));
        return *it;
    }
};

bool isMarkdown(const QString &name) {
    const QString n = name.toLower();
    return n.endsWith(QLatin1String(".md")) || n.endsWith(QLatin1String(".markdown"));
}

// ANTS-7321 — every matcher here is an exact byte search, so text holding no
// needle at all has no hit. Checked before the costlier split or parse.
bool mayName(const QByteArray &text, bool pathMode, const QByteArray &needle,
             const QByteArray &rel, const QByteArray &base) {
    return pathMode ? text.contains(rel) || (!base.isEmpty() && text.contains(base))
                    : text.contains(needle);
}

// § 2.7 docs[]: per line, a match outside a fenced block (whole word, or a
// bounded path in path mode), or any match inside a code span. The row
// carries the nearest heading above.
void scanMarkdown(const QString &rel, const QByteArray &text, bool pathMode,
                  const QByteArray &needle, const QByteArray &rel2, const QByteArray &base,
                  Gathered &g) {
    if (!mayName(text, pathMode, needle, rel2, base)) return;
    const QList<QByteArray> lines = text.split('\n');
    QStringList textLines;
    textLines.reserve(lines.size());
    for (const QByteArray &line : lines) {
        QString s = QString::fromUtf8(line);
        if (s.endsWith(QLatin1Char('\r'))) s.chop(1);
        textLines << s;
    }
    // The project's one fence and heading rules (MarkdownScan), so a fix there
    // reaches docs[] too.
    const QVector<bool> inFence = MarkdownScan::fenceMask(textLines);
    const QVector<MarkdownScan::Heading> headings = MarkdownScan::headings(textLines);
    int nextHeading = 0;
    const MarkdownScan::Heading *heading = nullptr;
    for (int i = 0; i < lines.size(); ++i) {
        while (nextHeading < headings.size() && headings.at(nextHeading).line <= i + 1)
            heading = &headings.at(nextHeading++);
        if (inFence.at(i)) continue;
        const QByteArray &line = lines.at(i);
        bool hit = pathMode ? !pathHits(line, rel2, base).isEmpty()
                            : !wholeWordHits(line, needle).isEmpty();
        if (!hit) {
            // Inside a code span any occurrence counts.
            const QList<QByteArray> parts = line.split('`');
            for (int p = 1; p < parts.size() && !hit; p += 2)
                hit = pathMode ? (parts.at(p).contains(rel2) ||
                                  (!base.isEmpty() && parts.at(p).contains(base)))
                               : parts.at(p).contains(needle);
        }
        if (!hit) continue;
        QJsonObject o{{QStringLiteral("file"), rel},
                      {QStringLiteral("line"), i + 1},
                      {QStringLiteral("heading"),
                       heading ? QJsonValue(heading->text) : QJsonValue()},
                      {QStringLiteral("heading_line"),
                       heading ? QJsonValue(heading->line) : QJsonValue()}};
        g.add(g.docRows, {rel, i + 1, 0, QString(), o});
    }
}

// "FIX-0001-probe.md" -> "FIX-0001"; a stem with no id prefix is its own id.
QString specIdOf(const QString &fileName) {
    static const QRegularExpression idRe(QStringLiteral("^([A-Z][A-Z0-9]*-[0-9]+)"));
    QString stem = fileName;
    if (stem.endsWith(QLatin1String(".md"))) stem.chop(3);
    const auto m = idRe.match(stem);
    return m.hasMatch() ? m.captured(1) : stem;
}

bool textNames(const QString &text, bool pathMode, const QByteArray &needle,
               const QByteArray &rel, const QByteArray &base) {
    const QByteArray b = text.toUtf8();
    return pathMode ? !pathHits(b, rel, base).isEmpty() : !wholeWordHits(b, needle).isEmpty();
}


// The parsed arguments (§ 2.1) and the needles they give.
struct Request {
    bool hasSymbol = false;
    QString symbolArg;     // as given
    QString name;          // its last part
    QStringList scopes;    // the parts before it
    QSet<QString> include;
    QStringList notIncluded;   // ANTS-7368 — sections left out by default, named in the reply
    QString langFilter;
    int depth = 1;
    int maxBytes = kDefaultMaxBytes;
    int offset = 0;
    QString pathRel;       // path mode: the project-relative path
    QByteArray needle;     // symbol mode: the name
    QByteArray relNeedle;  // path mode: pathRel
    QByteArray baseNeedle; // path mode: its basename, unless ambiguous
};

// Fills `req`, or returns the refusal.
std::optional<QJsonObject> parseRequest(const QJsonObject &args, const QString &root,
                                        int prefixLen, Request &req) {
    req.hasSymbol = args.contains(QStringLiteral("symbol"));
    const bool hasPath = args.contains(QStringLiteral("path"));
    if (req.hasSymbol == hasPath)
        return refuse("bad_args", QStringLiteral("give exactly one of \"symbol\" and \"path\""));

    static const QRegularExpression symbolRe(QStringLiteral(
        "^[A-Za-z_][A-Za-z0-9_]{0,127}(?:(?:::|\\.)[A-Za-z_][A-Za-z0-9_]{0,127}){0,3}[?!]?$"));   // Ruby's empty?, save!
    if (req.hasSymbol) {
        req.symbolArg = args.value(QStringLiteral("symbol")).toString();
        if (!args.value(QStringLiteral("symbol")).isString() || !symbolRe.match(req.symbolArg).hasMatch())
            return refuse("bad_args",
                          QStringLiteral("\"symbol\" must be a name, or up to four "
                                         "names joined by :: or ."));
        static const QRegularExpression sep(QStringLiteral("::|\\."));
        req.scopes = req.symbolArg.split(sep);
        req.name = req.scopes.takeLast();
    }

    if (args.contains(QStringLiteral("include"))) {
        const QJsonValue v = args.value(QStringLiteral("include"));
        if (!v.isArray())
            return refuse("bad_args", QStringLiteral("\"include\" must be an array"));
        for (const auto elems = v.toArray(); const QJsonValue &e : elems) {
            const QString s = e.toString();
            if (!e.isString() || !allSections().contains(s))
                return refuse("bad_args", QStringLiteral("unknown \"include\" member \"%1\"")
                                              .arg(e.toVariant().toString()));
            req.include.insert(s);
        }
    } else {
        // ANTS-7368 — a symbol gets the code sections by default. Doc, spec
        // and roadmap rows are opt-in: on a common symbol they were most of a
        // reply of a few hundred KB. Callees are too, since they cost another
        // pass over the files. The reply names what it left out. A path
        // keeps every section: the docs naming a file are what it asks for.
        static const QStringList kDefault = {
            QStringLiteral("definitions"), QStringLiteral("callers"),
            QStringLiteral("references"), QStringLiteral("tests")};
        for (const QString &s : allSections()) {
            if (!req.hasSymbol || kDefault.contains(s)) req.include.insert(s);
            else req.notIncluded << s;
        }
    }

    if (args.contains(QStringLiteral("lang"))) {
        req.langFilter = args.value(QStringLiteral("lang")).toString();
        if (!isKnownLanguage(req.langFilter))
            return refuse("bad_args", QStringLiteral("unknown \"lang\" \"%1\"").arg(req.langFilter));
    }
    if (args.contains(QStringLiteral("depth"))) {
        const QJsonValue d = args.value(QStringLiteral("depth"));
        const double dv = d.toDouble(-1);
        // The range test comes first: casting an out-of-range double to int
        // is undefined.
        if (!d.isDouble() || dv < 1 || dv > 3 || dv != int(dv))
            return refuse("bad_args", QStringLiteral("\"depth\" must be 1, 2 or 3"));
        req.depth = int(dv);
    }
    if (args.contains(QStringLiteral("max_bytes"))) {
        req.maxBytes = args.value(QStringLiteral("max_bytes")).toInt(-1);
        if (req.maxBytes <= 0)
            return refuse("bad_args", QStringLiteral("\"max_bytes\" must be a positive integer"));
        req.maxBytes = qMin(req.maxBytes, kMaxBytesCeiling);   // ANTS-6628
    }
    if (args.contains(QStringLiteral("offset"))) {
        req.offset = args.value(QStringLiteral("offset")).toInt(-1);
        if (req.offset < 0)
            return refuse("bad_args", QStringLiteral("\"offset\" must be 0 or more"));
    }

    if (hasPath) {
        const QString raw = args.value(QStringLiteral("path")).toString();
        // ANTS-6455 — validatePath passes an empty path, which names no file.
        if (!args.value(QStringLiteral("path")).isString() || raw.isEmpty())
            return refuse("bad_args", QStringLiteral("\"path\" must be a non-empty string"));
        const PathValidation::Check check = PathValidation::validatePath(
            raw, root, QStringLiteral("trace"), QStringLiteral("path"), false);
        if (check.bad) return check.err;
        const QString abs = QDir::cleanPath(QDir(root).absoluteFilePath(raw));
        req.pathRel = abs.mid(prefixLen);
        req.relNeedle = req.pathRel.toUtf8();
    }
    req.needle = req.name.toUtf8();
    return std::nullopt;
}

// The walk (§ 2.5): every file under `root` a trace reads, up to
// kMaxWalkFiles.
QVector<QFileInfo> collectFiles(const QString &root, bool *walkCapped) {
    QVector<QFileInfo> files;
    const auto addFile = [&](const QFileInfo &fi) {
        if (files.size() >= kMaxWalkFiles) {
            *walkCapped = true;
            return;
        }
        files.append(fi);
    };
    std::function<void(const QString &)> walk = [&](const QString &dir) {
        for (const QFileInfo &fi : walkrules::entries(dir)) {
            if (*walkCapped) return;
            if (!walkrules::followed(fi)) continue;
            if (fi.isDir()) {
                if (!walkrules::skippedDir(fi)) walk(fi.absoluteFilePath());
                continue;
            }
            if (fi.isFile()) addFile(fi);
        }
    };
    // ANTS-5748 — in a git checkout, git's list, so ignored trees never reach
    // the cap. The directory walk's rules still apply: entries() lists no
    // dot-files, and git's list holds them.
    if (const auto listed = gitListedPaths(root)) {
        for (QString rel : *listed) {
            if (*walkCapped) break;
            if (rel.endsWith(QLatin1Char('/'))) rel.chop(1);   // a nested repository
            const QStringList parts = rel.split(QLatin1Char('/'));
            if (std::any_of(parts.cbegin(), parts.cend() - 1, walkrules::skippedDirName)
                || parts.last().startsWith(QLatin1Char('.')))
                continue;
            const QFileInfo fi(root + QLatin1Char('/') + rel);
            if (!walkrules::followed(fi)) continue;
            if (fi.isDir()) {                                   // a submodule
                if (!walkrules::skippedDir(fi)) walk(fi.absoluteFilePath());
                continue;
            }
            if (fi.isFile()) addFile(fi);
        }
    } else {
        walk(root);
    }
    return files;
}

// The last name in `Foo<T>::bar` or `pkg.mod`, with template arguments gone.
QString lastScopePart(QString receiver) {
    receiver.replace(QLatin1Char('.'), QStringLiteral("::"));
    QString part = receiver.section(QStringLiteral("::"), -1);
    const qsizetype lt = part.indexOf(QLatin1Char('<'));
    if (lt >= 0) part.truncate(lt);
    return part.trimmed();
}

// True when a Python file imports `name` from the module `module`.
bool pythonImportsFrom(const QByteArray &text, const QString &module, const QString &name) {
    const QRegularExpression from(
        QStringLiteral(R"(\bfrom\s+(?:[\w.]*\.)?%1\s+import\s+(\([^)]*\)|[^\n]*))")
            .arg(QRegularExpression::escape(module)));
    const QRegularExpression word(QStringLiteral(R"(\b%1\b)").arg(QRegularExpression::escape(name)));
    const QString s = QString::fromUtf8(text);
    for (auto it = from.globalMatch(s); it.hasNext();)
        if (word.match(it.next().captured(1)).hasMatch()) return true;
    return false;
}

// ANTS-6204: what a qualified symbol makes of one call.
enum class CallScope { Match, Unresolved, Other };

CallScope callScope(const CallRow &c, const Request &req, const QString &lang, const QString &rel,
                    const QByteArray &text) {
    if (req.scopes.isEmpty()) return CallScope::Match;
    const QString want = req.scopes.last();
    const bool python = lang == QLatin1String("python");
    if (!c.receiver.isEmpty()) {
        const QString got = lastScopePart(c.receiver);
        if (got == want) return CallScope::Match;
        if (python && (got == QLatin1String("self") || got == QLatin1String("cls")))
            return CallScope::Unresolved;
        // Perl's SUPER is whichever parent class has the method.
        if (lang == QLatin1String("perl") && got == QLatin1String("SUPER")) return CallScope::Unresolved;
        return CallScope::Other;
    }
    if (!python) return CallScope::Unresolved;
    return QFileInfo(rel).completeBaseName() == want || pythonImportsFrom(text, want, req.name)
               ? CallScope::Match : CallScope::Other;
}

// Where a caller is, as `callers` and `callees` rows give it.
QJsonValue placeJson(const QString &name, const QString &file, int line) {
    return QJsonObject{{QStringLiteral("name"), name},
                       {QStringLiteral("file"), file},
                       {QStringLiteral("line"), line}};
}

// The symbol's definitions and calls in one parsed file. Returns their name
// ranges, which addReferenceRows must not count as references.
QVector<ByteRange> addSymbolRows(const FileRows &rows, const Request &req, const QString &rel,
                                 const QString &lang, bool test, const LineIndex &lines,
                                 const QByteArray &text, Gathered &g) {
    QVector<ByteRange> skip;
    for (const DefRow &d : rows.defs) {
        if (d.name != req.name) continue;
        skip.append(d.nameRange);
        if (!req.scopes.isEmpty()) {
            const bool inScope = d.scope.size() >= req.scopes.size()
                && d.scope.mid(d.scope.size() - req.scopes.size()) == req.scopes;
            // A Python module qualifier names the file, not a class.
            const bool inModule = lang == QLatin1String("python") && req.scopes.size() == 1
                && QFileInfo(rel).completeBaseName() == req.scopes.first();
            if (!inScope && !inModule) continue;
        }
        QJsonArray sc;
        for (const QString &s : d.scope) sc.append(s);
        g.defFamilies.insert(langFamily(lang));
        g.add(g.defRows, {rel, d.line, d.column, d.isDeclaration ? QStringLiteral("d") : QString(),
                          QJsonObject{{QStringLiteral("file"), rel},
                                      {QStringLiteral("line"), d.line},
                                      {QStringLiteral("end_line"), d.endLine},
                                      {QStringLiteral("signature"), d.signature},
                                      {QStringLiteral("kind"), d.kind},
                                      {QStringLiteral("scope"), sc},
                                      {QStringLiteral("is_declaration"), d.isDeclaration},
                                      {QStringLiteral("lang"), lang}}});
        if (!g.defFiles.contains(rel)) g.defFiles << rel;
        if (!d.isDeclaration && req.include.contains(QStringLiteral("callees")))
            g.callees += calleesOf(d, rows, rel, lang);
    }
    for (const CallRow &c : rows.calls) {
        if (c.name != req.name) continue;
        skip.append(c.nameRange);
        const CallScope scope = callScope(c, req, lang, rel, text);
        if (scope == CallScope::Other) continue;
        const DefRow *enclosing = rows.enclosing(c.nameRange.start);
        if (enclosing) g.callerNames[langFamily(lang)].insert(enclosing->name);
        QJsonObject callerRow{{QStringLiteral("caller"), enclosing
                                   ? placeJson(enclosing->name, rel, enclosing->line)
                                   : QJsonValue()},
                              {QStringLiteral("file"), rel},
                              {QStringLiteral("call_line"), c.line},
                              {QStringLiteral("call_text"), lines.textOf(text, c.line)},
                              {QStringLiteral("depth"), 1}};
        if (scope == CallScope::Unresolved)
            callerRow[QStringLiteral("scope_unresolved")] = true;
        g.add(g.family(g.callersByFamily, lang), {rel, c.line, c.column, QString(), callerRow});
        if (test) g.testFiles.insert(rel);
    }
    return skip;
}

// True when the identifier starting at byte `at` is followed by `(`.
bool followedByParen(const QByteArray &text, int at) {
    int i = at;
    while (i < text.size() && (isalnum(uchar(text.at(i))) || text.at(i) == '_')) ++i;
    while (i < text.size() && (text.at(i) == ' ' || text.at(i) == '\t')) ++i;
    return i < text.size() && text.at(i) == '(';
}

// Each hit outside `skip` as a reference row, kinded by where it sits:
// a test file, else the parse's import / comment / string ranges, else code.
// `rows` is null when the file was not parsed.
void addReferenceRows(const QVector<int> &hits, const QVector<ByteRange> &skip,
                      const FileRows *rows, const QString &lang, bool test,
                      const QString &rel, const LineIndex &lines, const QByteArray &text,
                      Gathered &g) {
    for (int h : hits) {
        const uint32_t b = uint32_t(h);
        if (inAny(skip, b)) continue;
        QString kind;
        if (test) kind = QStringLiteral("test");
        else if (rows) {
            if (inAny(rows->imports, b)) kind = QStringLiteral("import");
            else if (inAny(rows->comments, b)) kind = QStringLiteral("comment");
            else if (inAny(rows->strings, b)) kind = QStringLiteral("string_or_config");
            else kind = QStringLiteral("code");
        } else if (!lang.isEmpty()) {
            kind = QStringLiteral("unparsed");
        } else {
            kind = QStringLiteral("string_or_config");
        }
        const int line = lines.lineOf(h);
        QJsonObject row{{QStringLiteral("kind"), kind},
                        {QStringLiteral("file"), rel},
                        {QStringLiteral("line"), line},
                        {QStringLiteral("text"), lines.textOf(text, line)}};
        // ANTS-6209: a macro argument may not parse as a call, so a live
        // function could read as uncalled. ANTS-6342: a parse error can also
        // read the code after it as one long string.
        const bool mayBeCode = kind == QLatin1String("code")
            || (rows && rows->hasErrors && kind == QLatin1String("string_or_config"));
        if (mayBeCode && followedByParen(text, h))
            row[QStringLiteral("possible_call")] = true;
        g.add(g.family(g.refsByFamily, lang), {rel, line, lines.columnOf(h), kind, row});
        if (test) g.testFiles.insert(rel);
    }
}

// ANTS-6204: a qualified symbol keeps only the rows in its definitions'
// languages; a qualifier that matched no definition is said, not dropped.
void narrowByQualifier(const Request &req, Gathered &g, QJsonArray &notCovered) {
    if (req.scopes.isEmpty()) return;
    if (g.defRows.total() == 0) {
        notCovered.append(QJsonObject{
            {QStringLiteral("reason"), QStringLiteral("qualifier_unmatched")},
            {QStringLiteral("detail"), QStringLiteral("no definition of %1 under %2, so references are not narrowed")
                 .arg(req.name, req.scopes.join(QStringLiteral("::")))}});
        return;
    }
    const auto foreign = [&](const QString &family) {
        return !family.isEmpty() && !g.defFamilies.contains(family);
    };
    for (QMap<QString, RowWindow> *byFamily : {&g.callersByFamily, &g.refsByFamily})
        byFamily->removeIf([&](QMap<QString, RowWindow>::iterator it) { return foreign(it.key()); });
    g.callerNames.removeIf([&](NamesByFamily::iterator it) { return foreign(it.key()); });
    for (auto it = g.testFiles.begin(); it != g.testFiles.end();)
        it = foreign(langFamily(g.fileLang.value(*it))) ? g.testFiles.erase(it) : ++it;
}

// A walked file's text. nullopt when it cannot be read, is binary, or is over
// kMaxFileBytes, which sets `*tooLarge`.
std::optional<QByteArray> readText(const QFileInfo &fi, bool *tooLarge) {
    QFile f(fi.absoluteFilePath());
    if (!f.open(QIODevice::ReadOnly)) return std::nullopt;
    // ANTS-5748 — binary first, so a large binary is skipped, not reported.
    QByteArray text = f.read(8000);
    if (std::memchr(text.constData(), '\0', size_t(text.size()))) return std::nullopt;
    // ANTS-6505 — the walk's size can be stale: read one byte past the
    // limit at most, so a file that grew since is caught, not read whole.
    if (fi.size() <= kMaxFileBytes) text += f.read(kMaxFileBytes + 1 - text.size());
    if (fi.size() <= kMaxFileBytes && text.size() <= kMaxFileBytes) return text;
    *tooLarge = true;
    return std::nullopt;
}

// ANTS-7321 — each language's query loads once per call, not per file. The
// next call loads it again, so an edited query file still takes effect.
class CallQueries {
public:
    // The query for `lang`; one that cannot read when no reader exists.
    Query get(const QString &lang) {
        if (!hasReader(lang)) return {};
        auto it = m_queries.constFind(lang);
        if (it == m_queries.constEnd()) it = m_queries.insert(lang, queryFor(lang));
        return *it;
    }
    static bool hasReader(const QString &lang) {
        return !lang.isEmpty() && (hasLineReader(lang) || languageFor(lang) != nullptr);
    }

private:
    QHash<QString, Query> m_queries;
};

// The file's rows, or null when the parse ran out of time. A file more than
// one pass parses is counted once. `namesSymbol` is false for a file only the
// depth walk reads: its language's limits and its name stay out of not_covered.
std::shared_ptr<const FileRows> parseCounted(const QFileInfo &fi, const QString &rel,
                                             const QString &lang, const Query &q,
                                             const QByteArray &text, bool namesSymbol, Gathered &g) {
    // ANTS-5799 — a language's limits bear on the answer only where it matched.
    if (namesSymbol && !q.limits.isEmpty()) g.limitsByLang.insert(lang, q.limits);
    std::shared_ptr<const FileRows> rows =
        rowsFor(fi.absoluteFilePath(), fi.lastModified().toMSecsSinceEpoch(), fi.size(), lang,
                q.query.get(), q.hash, text);
    if (rows->timedOut) {
        g.timedOut << rel;
        return nullptr;
    }
    if (!g.parsed.contains(rel)) {
        g.parsed.insert(rel);
        if (rows->hasErrors) {
            ++g.filesWithErrors;
            if (namesSymbol) g.parseErrors << rel; else ++g.depthErrors;
        }
    }
    return rows;
}

QJsonObject calleeRow(const CalleeHit &c) {
    QJsonArray definitions;
    for (const DefSite &d : c.definitions)
        definitions.append(QJsonObject{{QStringLiteral("file"), d.file},
                                       {QStringLiteral("line"), d.line},
                                       {QStringLiteral("kind"), d.kind}});
    QJsonObject row{{QStringLiteral("callee"), c.name},
                    {QStringLiteral("caller"), placeJson(c.caller.name, c.caller.file, c.caller.line)},
                    {QStringLiteral("call_line"), c.line},
                    {QStringLiteral("calls"), c.calls},
                    {QStringLiteral("depth"), c.depth},
                    {QStringLiteral("definitions"), definitions}};
    if (c.definitionsTotal > c.definitions.size())
        row.insert(QStringLiteral("definitions_total"), c.definitionsTotal);
    return row;
}

// § 2.9 — callers past depth 1 into `callers`, and what the traced definitions
// call into `callees`, each where the request asks for it.
void addDepthRows(const QVector<QFileInfo> &files, int prefixLen, const Request &req,
                  CallQueries &queries, Gathered &g, RowWindow &callers, RowWindow &callees,
                  QJsonArray &notCovered) {
    DepthStart start;
    start.symbol = req.name;
    start.depth = req.depth;
    start.callerRows = callers.total();
    start.callees = std::move(g.callees);
    if (req.include.contains(QStringLiteral("callers"))) start.callerNames = std::move(g.callerNames);
    start.onCaller = [&](const CallerHit &c) {
        g.add(callers, {c.file, c.line, c.column, QString(), QJsonObject{
            {QStringLiteral("caller"), c.caller ? placeJson(c.caller->name, c.file, c.caller->line)
                                                : QJsonValue()},
            {QStringLiteral("calls"), c.calls},
            {QStringLiteral("file"), c.file},
            {QStringLiteral("call_line"), c.line},
            {QStringLiteral("call_text"), c.text},
            {QStringLiteral("depth"), c.depth}}});
    };
    start.onCallee = [&](const CalleeHit &c) {
        // Nested definitions share a call site: the outer one's row comes first.
        const QString tie = QStringLiteral("%1").arg(c.caller.start, 10, 10, QLatin1Char('0'));
        g.add(callees, {c.caller.file, c.line, c.column, tie, calleeRow(c)});
    };

    const FilePass pass = [&](const QSet<QByteArray> &names,
                              const std::function<void(const WalkedFile &)> &visit) {
        for (const QFileInfo &fi : files) {
            if (isMarkdown(fi.fileName())) continue;
            bool tooLarge = false;   // the first pass reported it
            const std::optional<QByteArray> text = readText(fi, &tooLarge);
            if (!text) continue;
            const QString lang = languageForFile(fi.fileName(), text->left(256));
            if (!req.langFilter.isEmpty() && lang != req.langFilter) continue;
            const Query q = queries.get(lang);
            if (!q.canRead() || !holdsAnyWord(*text, names)) continue;
            const QString rel = fi.absoluteFilePath().mid(prefixLen);
            if (g.timedOut.contains(rel)) continue;   // it would only time out again
            const auto rows = parseCounted(fi, rel, lang, q, *text, false, g);
            if (!rows) continue;
            const LineIndex lines(*text);
            visit({rel, lang, *rows, [&](int line) { return lines.textOf(*text, line); }});
        }
    };
    const DepthStops stops = walkDepth(std::move(start), pass);
    for (const auto &[section, depth] : {std::pair{"callers", stops.callers},
                                         std::pair{"callees", stops.callees}})
        if (depth > 0)
            notCovered.append(QJsonObject{
                {QStringLiteral("reason"), QStringLiteral("depth_stopped")},
                {QStringLiteral("section"), QLatin1String(section)},
                {QStringLiteral("depth"), depth},
                {QStringLiteral("detail"), QStringLiteral("%1 or more rows by this depth, so no deeper one was walked")
                                               .arg(kDepthRows)}});
}

// Spec invariants (§ 2.7) whose body names the symbol or path.
QVector<Row> specInvariantRows(const QString &root, const Request &req, QJsonArray &notCovered) {
    QVector<Row> specRows;
    const bool pathMode = !req.hasSymbol;
    const QString specsRel = ProjectSettings::specsDirOf(root);
    const QDir specsDir(root + QLatin1Char('/') + specsRel);
    const QStringList specFiles =
        specsDir.exists() ? specsDir.entryList({QStringLiteral("*.md")}, QDir::Files, QDir::Name)
                          : QStringList();
    for (const QString &fname : specFiles) {
        QFile f(specsDir.filePath(fname));
        if (!f.open(QIODevice::ReadOnly)) {
            notCovered.append(QJsonObject{{QStringLiteral("reason"), QStringLiteral("source_unreadable")},
                                          {QStringLiteral("source"), QStringLiteral("spec")},
                                          {QStringLiteral("file"), specsRel + QLatin1Char('/') + fname}});
            continue;
        }
        const QByteArray raw = f.readAll();
        if (!mayName(raw, pathMode, req.needle, req.relNeedle, req.baseNeedle)) continue;
        const QJsonObject parsed = SpecParse::parseSpecBody(QString::fromUtf8(raw));
        const QString sid = specIdOf(fname);
        int n = 0;
        for (const auto invariants = parsed.value(QStringLiteral("invariants")).toArray();
             const QJsonValue &inv : invariants) {
            const QJsonObject io = inv.toObject();
            ++n;
            if (!textNames(io.value(QStringLiteral("body")).toString(), pathMode, req.needle,
                           req.relNeedle, req.baseNeedle))
                continue;
            specRows.append({specsRel + QLatin1Char('/') + fname, n, 0, QString(),
                             QJsonObject{{QStringLiteral("spec"), sid},
                                         {QStringLiteral("inv"),
                                          io.value(QStringLiteral("id")).toString()}}});
        }
    }
    return specRows;
}

// Roadmap items (§ 2.7) whose headline or body names the symbol or path:
// from the store when Env supplies it, else the roadmap file.
QVector<Row> roadmapItemRows(const QString &root, const ProjectSettings::Settings &settings,
                             const Env &env, const Request &req, QJsonArray &notCovered) {
    QVector<Row> roadmapRows;
    const bool pathMode = !req.hasSymbol;
    std::optional<QVector<RoadmapParse::BulletRecord>> bullets;
    QString err;
    if (env.roadmapBullets) bullets = env.roadmapBullets(root, &err);
    if (!bullets && err.isEmpty()) {
        const QString rel = settings.roadmap ? *settings.roadmap : QStringLiteral("ROADMAP.md");
        QFile f(root + QLatin1Char('/') + rel);
        if (f.exists()) {
            if (f.open(QIODevice::ReadOnly))
                bullets = RoadmapParse::parseBullets(QString::fromUtf8(f.readAll()),
                                                     ProjectSettings::idFormatFor(root));
            else
                err = f.errorString();
        }
    }
    if (!err.isEmpty())
        notCovered.append(QJsonObject{{QStringLiteral("reason"), QStringLiteral("source_unreadable")},
                                      {QStringLiteral("source"), QStringLiteral("roadmap")},
                                      {QStringLiteral("detail"), err}});
    int n = 0;
    for (const RoadmapParse::BulletRecord &b : bullets.value_or(QVector<RoadmapParse::BulletRecord>{})) {
        ++n;
        if (b.id.isEmpty()) continue;
        if (!textNames(b.headlineFull.isEmpty() ? b.headline : b.headlineFull, pathMode,
                       req.needle, req.relNeedle, req.baseNeedle) &&
            !textNames(b.body, pathMode, req.needle, req.relNeedle, req.baseNeedle))
            continue;
        roadmapRows.append({QString(), n, 0, QString(),
                            QJsonObject{{QStringLiteral("id"), b.id},
                                        {QStringLiteral("headline"), b.headline}}});
    }
    return roadmapRows;
}

// not_covered (§ 2.2) for what the per-file pass could not read, in a fixed
// order: no grammar, too large, parse timeout, grammar limits.
void appendCoverageGaps(Gathered &g, QJsonArray &notCovered) {
    for (auto it = g.noGrammarFiles.constBegin(); it != g.noGrammarFiles.constEnd(); ++it) {
        QJsonObject o{{QStringLiteral("reason"), QStringLiteral("no_grammar")},
                      {QStringLiteral("lang"), it.key()},
                      {QStringLiteral("files"), it.value()}};
        if (g.noGrammarDetail.contains(it.key()))
            o.insert(QStringLiteral("detail"), g.noGrammarDetail.value(it.key()));
        notCovered.append(o);
    }
    // ANTS-5799 — two or more under one top-level directory (vendored grammars,
    // typically) fold to one row with a count; a file alone keeps its name.
    QMap<QString, QStringList> tooLargeByDir;
    for (const QString &t : std::as_const(g.tooLarge))
        tooLargeByDir[t.contains(QLatin1Char('/')) ? t.section(QLatin1Char('/'), 0, 0)
                                                   : QString()] << t;
    for (auto it = tooLargeByDir.begin(); it != tooLargeByDir.end(); ++it) {
        QStringList &list = it.value();
        if (!it.key().isEmpty() && list.size() > 1) {
            notCovered.append(QJsonObject{{QStringLiteral("reason"), QStringLiteral("file_too_large")},
                                          {QStringLiteral("dir"), it.key()},
                                          {QStringLiteral("files"), int(list.size())}});
            continue;
        }
        list.sort();
        for (const QString &t : std::as_const(list))
            notCovered.append(QJsonObject{{QStringLiteral("reason"), QStringLiteral("file_too_large")},
                                          {QStringLiteral("file"), t}});
    }
    g.timedOut.sort();
    for (const QString &t : std::as_const(g.timedOut))
        notCovered.append(QJsonObject{{QStringLiteral("reason"), QStringLiteral("parse_timeout")},
                                      {QStringLiteral("file"), t}});
    // ANTS-6342 — counts can read as complete while such a file hides a caller.
    g.parseErrors.sort();
    for (const QString &t : std::as_const(g.parseErrors))
        notCovered.append(QJsonObject{
            {QStringLiteral("reason"), QStringLiteral("parse_error")},
            {QStringLiteral("file"), t},
            {QStringLiteral("detail"),
             QStringLiteral("callers in this file may be missing; check its references rows.")}});
    // The depth walk can read many more files than name the symbol, so theirs fold.
    if (g.depthErrors > 0)
        notCovered.append(QJsonObject{
            {QStringLiteral("reason"), QStringLiteral("parse_error")},
            {QStringLiteral("files"), g.depthErrors},
            {QStringLiteral("detail"),
             QStringLiteral("read for depth or callees only; rows from these files may be missing.")}});
    for (auto it = g.limitsByLang.constBegin(); it != g.limitsByLang.constEnd(); ++it)
        notCovered.append(QJsonObject{{QStringLiteral("reason"), QStringLiteral("limits")},
                                      {QStringLiteral("lang"), it.key()},
                                      {QStringLiteral("detail"), it.value()}});
}

// One section of the reply: `total` counts every row found, and `rows` holds
// those kept, in § 2.2's order (a RowWindow keeps only the first `keep`).
struct Section {
    QString key;
    qint64 total;
    QVector<Row> rows;
};

// The tests section's extra fields.
struct TestSelection {
    QJsonArray ctestPatterns;
    QString selection;   // "map" | "heuristic" | "" (none)
};

// The sections into `reply`, paged at row boundaries (§ 2.2). Every row is
// in one sequence, so `offset` indexes across sections; the row budget is
// maxBytes less the envelope with every section empty.
void pageInto(QJsonObject &reply, const QVector<Section> &sections, int offset, int maxBytes,
              const TestSelection &tests) {
    qint64 total = 0;
    for (const Section &s : sections) total += s.total;
    auto sectionValue = [&](const Section &s, const QJsonArray &rows) -> QJsonValue {
        if (s.key != QLatin1String("tests")) return rows;
        QJsonObject t{{QStringLiteral("files"), rows}};
        if (!tests.selection.isEmpty()) {
            t.insert(QStringLiteral("ctest_patterns"), tests.ctestPatterns);
            t.insert(QStringLiteral("selection"), tests.selection);
        }
        return t;
    };
    QJsonObject counts;
    for (const Section &s : sections)
        counts.insert(s.key, QJsonObject{{QStringLiteral("total"), s.total},
                                         {QStringLiteral("returned"), 0}});
    QJsonObject sizing = reply;
    for (const Section &s : sections) sizing.insert(s.key, sectionValue(s, {}));
    sizing.insert(QStringLiteral("counts"), counts);
    sizing.insert(QStringLiteral("truncated"), true);
    sizing.insert(QStringLiteral("next_offset"), total);
    const qint64 envelope = QJsonDocument(sizing).toJson(QJsonDocument::Compact).size();
    const qint64 budget = maxBytes - envelope;

    qint64 used = 0;
    qint64 start = 0;   // the section's first row's index in the one sequence
    qint64 nextOffset = -1;
    for (const Section &s : sections) {
        QJsonArray page;
        qint64 index = start;
        for (const Row &r : s.rows) {
            const qint64 i = index++;
            if (i < offset || nextOffset >= 0) continue;
            const qint64 bytes =
                (r.value.isString()
                     ? r.value.toString().toUtf8().size() + 2
                     : QJsonDocument(r.value.toObject()).toJson(QJsonDocument::Compact).size()) + 1;
            const bool first = used == 0;
            if (!first && used + bytes > budget) {
                nextOffset = i;
                continue;
            }
            used += bytes;
            page.append(r.value);
        }
        // ANTS-6503 — rows past the held ones were counted, not kept: the
        // page ends where the held rows do, and the next call holds more.
        const qint64 end = start + s.total;
        if (nextOffset < 0 && index < end && offset < end) nextOffset = qMax<qint64>(offset, index);
        start = end;
        reply.insert(s.key, sectionValue(s, page));
        QJsonObject c = counts.value(s.key).toObject();
        c.insert(QStringLiteral("returned"), int(page.size()));
        counts.insert(s.key, c);
    }
    reply.insert(QStringLiteral("counts"), counts);
    reply.insert(QStringLiteral("truncated"), nextOffset >= 0);
    reply.insert(QStringLiteral("next_offset"), nextOffset >= 0 ? QJsonValue(nextOffset) : QJsonValue());
}

}  // namespace

QJsonObject serve(const QJsonObject &args, const QString &rootCanonical, const Env &env) {
    const QString root = QDir::cleanPath(rootCanonical);
    const int prefixLen = int(root.size()) + 1;
    Request req;
    if (const auto refusal = parseRequest(args, root, prefixLen, req)) return *refusal;
    const bool pathMode = !req.hasSymbol;

    bool walkCapped = false;
    const QVector<QFileInfo> files = collectFiles(root, &walkCapped);

    QJsonArray notCovered;
    if (pathMode) {
        const QString base = QFileInfo(req.pathRel).fileName();
        int same = 0;
        for (const QFileInfo &fi : files)
            if (fi.fileName() == base) ++same;
        if (same > 1)
            notCovered.append(QJsonObject{{QStringLiteral("reason"), QStringLiteral("ambiguous_basename")},
                                          {QStringLiteral("basename"), base},
                                          {QStringLiteral("files"), same}});
        else
            req.baseNeedle = base.toUtf8();
    }

    const ProjectSettings::Settings settings = ProjectSettings::load(root);
    // ANTS-7443 (F455) — the shared test-root and test-file rules.
    const QStringList testRoots =
        ProjectSettings::resolveRoots(root, settings.testRoots, QStringLiteral("tests"));

    // ---- per file ----
    Gathered g(qint64(req.offset) + pageRows(req.maxBytes));
    CallQueries queries;
    for (const QFileInfo &fi : files) {
        const QString rel = fi.absoluteFilePath().mid(prefixLen);
        const bool md = isMarkdown(fi.fileName());
        if (md && !req.include.contains(QStringLiteral("docs"))) continue;
        bool tooLarge = false;
        const std::optional<QByteArray> read = readText(fi, &tooLarge);
        if (tooLarge) g.tooLarge << rel;
        if (!read) continue;
        const QByteArray &text = *read;
        if (md) {
            scanMarkdown(rel, text, pathMode, req.needle, req.relNeedle, req.baseNeedle, g);
            continue;
        }

        const QString lang = languageForFile(fi.fileName(), text.left(256));
        if (!req.langFilter.isEmpty() && !lang.isEmpty() && lang != req.langFilter) continue;

        const Query q = queries.get(lang);
        if (q.canRead()) {
            g.grammarLangs.insert(lang);
        } else if (!lang.isEmpty()) {
            ++g.noGrammarFiles[lang];
            if (CallQueries::hasReader(lang)) g.noGrammarDetail.insert(lang, q.error);
        }

        const QVector<int> hits = pathMode ? pathHits(text, req.relNeedle, req.baseNeedle)
                                           : wholeWordHits(text, req.needle);
        if (hits.isEmpty()) continue;
        const bool test = CodeWalk::isTestPath(rel, testRoots);
        const LineIndex lines(text);
        const std::shared_ptr<const FileRows> rows =
            q.canRead() ? parseCounted(fi, rel, lang, q, text, true, g) : nullptr;
        const QVector<ByteRange> skip = rows && req.hasSymbol
            ? addSymbolRows(*rows, req, rel, lang, test, lines, text, g)
            : QVector<ByteRange>();
        addReferenceRows(hits, skip, rows.get(), lang, test, rel, lines, text, g);
        g.fileLang.insert(rel, lang);
    }
    narrowByQualifier(req, g, notCovered);
    RowWindow callers(g.keep), refs(g.keep), callees(g.keep);
    for (RowWindow &w : g.callersByFamily) callers.absorb(std::move(w));
    for (RowWindow &w : g.refsByFamily) refs.absorb(std::move(w));
    if (req.hasSymbol) addDepthRows(files, prefixLen, req, queries, g, callers, callees, notCovered);

    QVector<Row> specRows;
    if (req.include.contains(QStringLiteral("spec_invariants")))
        specRows = specInvariantRows(root, req, notCovered);
    QVector<Row> roadmapRows;
    if (req.include.contains(QStringLiteral("roadmap_items")))
        roadmapRows = roadmapItemRows(root, settings, env, req, notCovered);

    // ---- tests (§ 2.6) ----
    QVector<Row> testRows;
    QStringList sortedTests(g.testFiles.begin(), g.testFiles.end());
    sortedTests.sort();
    for (const QString &t : std::as_const(sortedTests)) testRows.append({t, 0, 0, QString(), t});
    TestSelection tests;
    {
        const QStringList changed = pathMode ? QStringList{req.pathRel} : g.defFiles;
        if (!changed.isEmpty()) {
            const FocusedTest::Resolution res =
                FocusedTest::resolve(changed, FocusedTest::loadCoverageMap(root));
            if (res.selection != FocusedTest::Selection::Full) {
                for (const QString &p : res.patterns) tests.ctestPatterns.append(p);
                tests.selection = res.selection == FocusedTest::Selection::Map
                                      ? QStringLiteral("map") : QStringLiteral("heuristic");
            }
        }
    }

    appendCoverageGaps(g, notCovered);

    // ---- the reply ----
    QVector<Section> sections;
    const auto addHeld = [&](const QString &key, RowWindow &w) {
        sections.append({key, w.total(), w.takeSorted()});
    };
    const auto addAll = [&](const QString &key, QVector<Row> &v) {
        sections.append({key, v.size(), std::move(v)});
    };
    if (req.hasSymbol && req.include.contains(QStringLiteral("definitions")))
        addHeld(QStringLiteral("definitions"), g.defRows);
    if (req.hasSymbol && req.include.contains(QStringLiteral("callers")))
        addHeld(QStringLiteral("callers"), callers);
    if (req.hasSymbol && req.include.contains(QStringLiteral("callees")))
        addHeld(QStringLiteral("callees"), callees);
    if (req.include.contains(QStringLiteral("references")))
        addHeld(QStringLiteral("references"), refs);
    if (req.include.contains(QStringLiteral("tests")))
        addAll(QStringLiteral("tests"), testRows);
    if (req.include.contains(QStringLiteral("docs")))
        addHeld(QStringLiteral("docs"), g.docRows);
    if (req.include.contains(QStringLiteral("spec_invariants")))
        addAll(QStringLiteral("spec_invariants"), specRows);
    if (req.include.contains(QStringLiteral("roadmap_items")))
        addAll(QStringLiteral("roadmap_items"), roadmapRows);

    QJsonArray langs;
    QStringList grammarLangs(g.grammarLangs.begin(), g.grammarLangs.end());
    grammarLangs.sort();
    for (const QString &l : std::as_const(grammarLangs)) langs.append(l);

    QJsonObject reply{{QStringLiteral("ok"), true},
                      {QStringLiteral("mode"), req.hasSymbol ? QStringLiteral("symbol")
                                                             : QStringLiteral("path")},
                      {QStringLiteral("precision"), QStringLiteral("syntactic")},
                      {QStringLiteral("not_covered"), notCovered},
                      {QStringLiteral("scanned"),
                       QJsonObject{{QStringLiteral("files"), int(files.size())},
                                   {QStringLiteral("files_parsed"), int(g.parsed.size())},
                                   {QStringLiteral("files_with_parse_errors"), g.filesWithErrors},
                                   {QStringLiteral("languages"), langs},
                                   {QStringLiteral("walk_capped"), walkCapped}}}};
    if (req.hasSymbol) reply.insert(QStringLiteral("symbol"), req.symbolArg);
    else reply.insert(QStringLiteral("path"), req.pathRel);
    if (!req.notIncluded.isEmpty())
        reply.insert(QStringLiteral("not_included"), QJsonArray::fromStringList(req.notIncluded));

    pageInto(reply, sections, req.offset, req.maxBytes, tests);
    return reply;
}

}  // namespace trace
