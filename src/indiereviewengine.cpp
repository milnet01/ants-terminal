#include "indiereviewengine.h"

#include "briefdispatch.h"
#include "codebaseindex.h"     // ANTS-3709 — indexable-suffix filter
#include "codewalk.h"          // ANTS-4120 — the generated-file predicate
#include "falseposledger.h"
#include "filecontentcache.h"  // ANTS-5056 — shared, locked file cache
#include "pathvalidation.h"
#include "projectsettings.h"   // ANTS-3709 — declared source_roots
#include "prunedwalk.h"        // ANTS-5058 — never descend a noise directory
#include "roadmapfoldin.h"
#include "subsystemmap.h"
#include "utf8cut.h"

#include <QChar>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QMap>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QPair>
#include <QRegularExpression>
#include <QSet>
#include <QVector>

#include <algorithm>
#include <cmath>

namespace IndieReviewEngine {

namespace {

// ANTS-5056 — the review engines' shared cache, locked and byte-bounded.
QString slurpUtf8(const QString &absPath) {
    return FileContentCache::slurpUtf8(absPath);
}

// ANTS-1648 — read at most kMaxSourceBodyBytes, so an oversized file is
// never loaded whole. Files under the cap still go through the shared cache.
QString slurpCappedUtf8(const QString &absPath) {
    if (QFileInfo(absPath).size() <= kMaxSourceBodyBytes)
        return slurpUtf8(absPath);
    QFile f(absPath);
    if (!f.open(QIODevice::ReadOnly)) return {};
    // A clip mid-character becomes U+FFFD, harmless inside the data fence.
    return QString::fromUtf8(f.read(kMaxSourceBodyBytes))
           + QStringLiteral("\n[truncated at %1 bytes]").arg(kMaxSourceBodyBytes);
}

// Walk src/ to find files matching `<name>.{h,cpp}` + `<name>*.{h,cpp}`.
// Skip generated files.
QStringList sourcePathsForLane(const QString &projectPath,
                               const QString &laneName) {
    QStringList out;
    const QString src = projectPath + QStringLiteral("/src");
    QDir dir(src);
    if (!dir.exists()) return out;

    const QStringList all = dir.entryList(
        QStringList{QStringLiteral("*.h"), QStringLiteral("*.cpp")},
        QDir::Files | QDir::NoDotAndDotDot, QDir::Name);
    for (const QString &entry : all) {
        if (CodeWalk::isGeneratedSource(entry)) continue;

        // A lane owns `<name>.h`, `<name>.cpp` and `<name>_*.{h,cpp}`.
        // The `_` or `.` boundary keeps lane `claude` off
        // `claudestatuswidgets.cpp`.
        if (!entry.startsWith(laneName) || entry.size() == laneName.size())
            continue;
        const QChar next = entry.at(laneName.size());
        if (next == QChar('_') || next == QChar('.'))
            out << QStringLiteral("src/") + entry;
    }
    out.removeDuplicates();
    return out;
}

QString readPartitionOverride(const QString &projectPath) {
    return slurpUtf8(projectPath
                     + QStringLiteral("/.indie-review/partition.json"));
}

// ANTS-4846 — `why`, when given, names the reason the override yielded no
// lanes. derivePartition falls through to the module map on an empty result,
// and without a reason that fall-through was silent.
QList<Lane> parsePartitionOverride(const QString &json,
                                  const QString &projectPath,
                                  QString *why = nullptr) {
    QJsonParseError pe{};
    const auto doc = QJsonDocument::fromJson(json.toUtf8(), &pe);
    if (pe.error != QJsonParseError::NoError) {
        if (why) *why = QStringLiteral("not valid JSON: %1").arg(pe.errorString());
        return {};
    }
    if (!doc.isObject()) {
        if (why) *why = QStringLiteral("the top level is not a JSON object");
        return {};
    }
    const auto root = doc.object();
    if (root.value(QStringLiteral("version")).toInt() != 1) {
        if (why) *why = QStringLiteral("\"version\" must be 1");
        return {};
    }
    const QJsonValue lanesVal = root.value(QStringLiteral("lanes"));
    if (!lanesVal.isArray()) {
        if (why) *why = QStringLiteral("\"lanes\" is missing or not an array");
        return {};
    }
    const QJsonArray lanesArr = lanesVal.toArray();
    QList<Lane> out;
    out.reserve(lanesArr.size());
    for (const auto &v : lanesArr) {
        const auto o = v.toObject();
        Lane l;
        l.name    = o.value(QStringLiteral("name")).toString();
        l.summary = o.value(QStringLiteral("summary")).toString();
        if (l.name.isEmpty()) continue;  // schema: name required
        for (const auto elems = o.value(QStringLiteral("sourcePaths")).toArray();
             const auto &sp : elems) {
            const QString s = sp.toString();
            // ANTS-5583 — any project-relative path, not only src/. ANTS-1832
            // — a prefix is not an anchor: "src/../../etc/passwd" escapes.
            if (!PathValidation::isSafeOverrideEntry(projectPath, s)) continue;
            l.sourcePaths << s;
        }
        out << l;
    }
    if (out.isEmpty() && why)
        *why = QStringLiteral("no lane has a non-empty \"name\"");
    return out;
}

// ANTS-3507 — file-list module-map fallback partitioner. When the
// subsystem-shape parser (SubsystemMap) derives no lanes because the
// `## Module map` section is a `- <path> — <description>` file list rather
// than the `- `name` — summary` subsystem shape, group the listed source
// paths by their top-level directory (one lane per dir). Path tokens are
// harvested from each bullet's pre-separator prefix (backticks tolerated);
// only entries that contain a '/', canonicalise inside the project, and
// exist on disk are kept. Returns a partition ONLY when grouping yields >1
// lane — a single lane is no more reviewable than the refusal, so the caller
// keeps its module_map_unparseable / sparse_partition path.
QList<Lane> deriveFileListPartition(const QString &projectPath,
                                    const QString &sourcePath) {
    const QString body = slurpUtf8(sourcePath);
    if (body.isEmpty()) return {};
    const QStringList lines = body.split(QLatin1Char('\n'));

    // Find the `## Module map` section (same anchor SubsystemMap keys on).
    int i = 0;
    const int n = lines.size();
    bool inSection = false;
    for (; i < n; ++i) {
        if (lines.at(i).startsWith(QStringLiteral("## Module map"))) {
            inSection = true;
            ++i;
            break;
        }
    }
    if (!inSection) return {};

    // ` — ` (U+2014) or ` -- ` separates the path token(s) from the prose;
    // harvest paths only from the prefix so a path named in the description
    // isn't grouped. A path token must contain a '/' (a bare word is a
    // subsystem name SubsystemMap already tried and found nothing for).
    static const QRegularExpression sepRe(QStringLiteral(R"( (?:—|--) )"));
    static const QRegularExpression pathRe(
        QStringLiteral(R"(([A-Za-z0-9_.][A-Za-z0-9_./-]*))"));

    // QMap → deterministic (alphabetical) lane order across re-derivations.
    QMap<QString, QStringList> groups;
    for (; i < n; ++i) {
        const QString &ln = lines.at(i);
        if (ln.startsWith(QStringLiteral("## ")) ||
            ln.startsWith(QStringLiteral("# ")))
            break;  // next heading ends the module map
        const QString t = ln.trimmed();
        if (!t.startsWith(QStringLiteral("- "))) continue;
        QString prefix = t.mid(2);
        const auto sep = sepRe.match(prefix);
        if (sep.hasMatch()) prefix = prefix.left(sep.capturedStart());
        prefix.remove(QLatin1Char('`'));
        auto pm = pathRe.globalMatch(prefix);
        while (pm.hasNext()) {
            QString rel = pm.next().captured(1);
            if (!rel.contains(QLatin1Char('/'))) continue;  // not a path
            while (rel.endsWith(QLatin1Char('/'))) rel.chop(1);
            if (rel.isEmpty()) continue;
            // Path-safety + existence: must resolve inside the project and
            // point at a real file or directory.
            const QString joined = projectPath + QChar('/') + rel;
            if (!PathValidation::isInsideProject(projectPath, joined)) continue;
            if (!QFileInfo::exists(joined)) continue;
            const QString topDir = rel.section(QLatin1Char('/'), 0, 0);
            if (topDir.isEmpty()) continue;
            groups[topDir] << rel;
        }
    }

    if (groups.size() < 2) return {};  // no useful partition — keep refusal

    QList<Lane> out;
    out.reserve(groups.size());
    for (auto it = groups.constBegin(); it != groups.constEnd(); ++it) {
        Lane l;
        l.name = it.key();
        QStringList paths = it.value();
        paths.removeDuplicates();
        l.sourcePaths = paths;
        l.summary = QStringLiteral(
                        "%1 path(s) under %2/ (file-list module map, "
                        "grouped by top-level directory)")
                        .arg(paths.size())
                        .arg(it.key());
        out << l;
    }
    return out;
}

// ANTS-4096 — a generated source file is not review material: a lane briefed
// from one reviews a compiler's output. The predicate is CodeWalk's
// (ANTS-4120), shared with the readability verbs.
using CodeWalk::isGeneratedSource;

// ANTS-4786 — the source roots the computed walk reads. Extracted so
// unassignedForLanes asks about the same tree; two copies of this resolution
// would let the coverage report and the partition disagree about scope.
QStringList walkedSourceRoots(const QString &projectPath) {
    QStringList roots;
    for (const QString &r :
             ProjectSettings::load(projectPath).sourceRoots.value_or(QStringList{}))
        if (QDir(projectPath + QLatin1Char('/') + r).exists()) roots << r;
    if (roots.isEmpty()) {
        roots << (QDir(projectPath + QStringLiteral("/src")).exists()
                      ? QStringLiteral("src") : QStringLiteral("."));
    }
    // ANTS-4805 — .github as an EXPLICIT root, not by relaxing a filter.
    // QDirIterator does not descend into hidden directories at all, so the CI
    // surface was unreachable before any noise test could be consulted — which
    // is why isPartitionNoiseDir alone did not surface it. Naming the one
    // directory is also cheaper and safer than passing QDir::Hidden, which
    // would descend into .git and .venv on every call just to discard them.
    //
    // It cannot double-count against a "." root for the same reason: that walk
    // never reaches a hidden directory.
    if (QDir(projectPath + QStringLiteral("/.github")).exists())
        roots << QStringLiteral(".github");
    return roots;
}

// ANTS-4806 — is this directory a test tree? Declared test_roots first
// (.ants/project.json), since a project that says so is authoritative; the
// conventional names only where it declares none. Prefix-matched, so a lane
// named `tests/features` under a declared `tests` root is labelled too.
QString laneKindForDir(const QString &projectPath, const QString &dir) {
    const auto declared =
        ProjectSettings::load(projectPath).testRoots.value_or(QStringList{});
    const auto isUnder = [&dir](const QString &root) {
        static const QRegularExpression trailingSlashes(QStringLiteral("/+$"));
        const QString r = QString(root).remove(trailingSlashes);
        return dir == r || dir.startsWith(r + QLatin1Char('/'));
    };
    // ANTS-7831 — a tests/ or test/ directory at any depth is a test tree,
    // declared or not: a declaration names test roots, not every one.
    const QStringList segments = dir.split(QLatin1Char('/'));
    if (segments.contains(QStringLiteral("tests"))
        || segments.contains(QStringLiteral("test")))
        return QStringLiteral("tests");
    if (!declared.isEmpty()) {
        for (const QString &r : declared)
            if (isUnder(r)) return QStringLiteral("tests");
        return QString();
    }
    // spec/specs only at the top: a nested docs/specs holds prose.
    static const QStringList kTopOnly = {
        QStringLiteral("spec"), QStringLiteral("specs"),
    };
    const QString top = dir.section(QLatin1Char('/'), 0, 0);
    return kTopOnly.contains(top) ? QStringLiteral("tests") : QString();
}

// ANTS-5058 — backstop on the entries (files and directories) one tree walk
// may touch, counted before any filter, so a pathological tree cannot make a
// walk run on whatever its accepted-file cap says.
constexpr int kMaxWalkEntries = 200000;

// ANTS-4805 — the partition's own noise test. ProjectSettings::isNoiseDir
// drops every dot-directory, which is right for an INDEX — .git and .venv are
// what it is for — and wrong for a REVIEW partition on one of them: `.github`
// holds the build and release workflows, and dropping it before every other
// filter made those files invisible to the lanes AND to the coverage report
// that exists to catch exactly that. Rolodex reported the release supply chain
// going unreviewed; this session's own sweep then found four real workflow
// defects, two security-relevant, on files no partition would have offered.
//
// Narrow on purpose: one named directory, applied HERE rather than in
// isNoiseDir, whose other callers (codebase_index, layout detection) have no
// reason to start walking it. Widening the dot rule globally is the change
// this deliberately is not.
bool isPartitionNoiseDir(const QString &name) {
    if (name == QLatin1String(".github")) return false;
    return ProjectSettings::isNoiseDir(name);
}

// True when a directory on the way to the file at `rel` (project-relative)
// is a noise directory. A walk prunes noise below where it starts; this
// catches noise above that, between the project root and the walk's root.
// Every partition walk applies it, so a file counts in all of them or none.
bool inNoiseDir(const QString &rel) {
    const QStringList segs = rel.split(QLatin1Char('/'));
    for (qsizetype i = 0; i + 1 < segs.size(); ++i)
        if (isPartitionNoiseDir(segs.at(i))) return true;
    return false;
}

// ANTS-4809 — the directories under the walked roots that git ignores, as a
// set of repository-relative prefixes. isNoiseDir knows the CONVENTIONAL
// exclusions and only the repository knows its own: LottoTracker's partition
// came back 14 lanes of gitignored scraped HTML out of 17, and a lane is a
// subagent told to go and read what it names.
//
// A directory-only pass first, then ONE `git check-ignore` over the result:
// enumerating directories is cheap where enumerating an ignored tree's FILES
// is not, and one batched call is what ANTS-4092 already established as the
// affordable shape. Capped, because the pass runs before we know the tree is
// sane; past the cap we simply consult git about fewer directories, which
// costs coverage and never correctness.
QSet<QString> ignoredDirPrefixes(const QString &projectPath,
                                 const QStringList &roots) {
    constexpr int kMaxDirsChecked = 2000;

    QStringList candidates;
    for (const QString &root : roots) {
        const QString rootAbs = QDir::cleanPath(
            projectPath + QLatin1Char('/') + root);
        // ANTS-5058 — directories only; a noise directory is never entered.
        PrunedWalk::walkFiles(
            rootAbs, isPartitionNoiseDir, [](const QString &) { return true; },
            kMaxWalkEntries, [&](const QString &abs) {
                if (candidates.size() >= kMaxDirsChecked) return false;
                if (!abs.startsWith(projectPath + QLatin1Char('/'))) return true;
                const QString rel = abs.mid(projectPath.size() + 1);
                // A noise dir is pruned by the walk anyway; asking git about
                // it spends the cap on an answer nobody reads. The segment
                // check still covers noise above rootAbs. `rel` is itself a
                // directory, so its last segment is checked too.
                const QStringList segs = rel.split(QLatin1Char('/'));
                for (const QString &s : segs)
                    if (isPartitionNoiseDir(s)) return true;
                candidates << rel;
                return true;
            });
    }
    return ProjectSettings::gitIgnoredPaths(projectPath, candidates);
}

// True when `rel` is one of `paths`, or is inside one. Prefix rather than
// membership: git's ignored set and a lane's paths both name a directory to
// mean everything under it.
bool isUnderAny(const QString &rel, const QSet<QString> &paths) {
    if (paths.isEmpty()) return false;
    // Each ancestor prefix of `rel` is looked up in the set, rather than every
    // set entry tested against `rel`: the set holds up to kMaxDirsChecked
    // entries and this runs once per walked file.
    if (paths.contains(rel)) return true;
    for (qsizetype i = rel.indexOf(QLatin1Char('/')); i > 0;
         i = rel.indexOf(QLatin1Char('/'), i + 1))
        if (paths.contains(rel.left(i))) return true;
    return false;
}

// ANTS-7847 — a style sheet is review material, though the codebase index has
// no outline mode for it and so does not admit it.
bool isStyleSheetSuffix(const QString &suffixLower) {
    return suffixLower == QLatin1String("css");
}

// The files a lane holds and counts.
bool isLaneSource(const QFileInfo &fi) {
    return CodebaseIndex::isIndexableFile(fi)
        || isStyleSheetSuffix(fi.suffix().toLower());
}

// ANTS-4786 — one definition of "the files a lane covers", so laneFileCount
// and unassignedForLanes cannot disagree about what counts as covered. Paths
// are canonical, which is what makes set subtraction against a fresh walk
// meaningful. `cap` bounds a pathological directory entry.
// `anySuffix` drops the index's suffix gate: the question is then "which files
// does this lane name", not "which can it count" (ANTS-5640).
// ANTS-7356 — `indexable` (optional, with anySuffix) also receives the files
// isLaneSource admits, so one walk answers both questions.
void collectLaneFiles(const QString &projectPath, const Lane &lane,
                      QSet<QString> *out, int cap, bool anySuffix = false,
                      QSet<QString> *indexable = nullptr) {
    const QString rootCanon = QFileInfo(projectPath).canonicalFilePath();
    if (rootCanon.isEmpty() || !out) return;

    for (const QString &sp : lane.sourcePaths) {
        const QString abs = QDir(projectPath).filePath(sp);
        const QString canon = QFileInfo(abs).canonicalFilePath();
        if (!PathValidation::isInsideProject(projectPath, canon)) continue;
        const QFileInfo fi(canon);
        if (fi.isFile()) {
            const bool admitted = isLaneSource(fi);
            if ((anySuffix || admitted) && !isGeneratedSource(fi.fileName())) {
                out->insert(canon);
                if (indexable && admitted) indexable->insert(canon);
            }
            continue;
        }
        if (!fi.isDir()) continue;
        PrunedWalk::walkFiles(canon, isPartitionNoiseDir, [&](const QString &f) {
            if (out->size() >= cap) return false;
            const QFileInfo ffi(f);
            const bool admitted = isLaneSource(ffi);
            if (!anySuffix && !admitted) return true;
            if (isGeneratedSource(ffi.fileName())) return true;
            const QString rel = f.startsWith(rootCanon + QLatin1Char('/'))
                                    ? f.mid(rootCanon.size() + 1) : QString();
            if (inNoiseDir(rel)) return true;
            const QString fcanon = QFileInfo(f).canonicalFilePath();
            const QString key = fcanon.isEmpty() ? f : fcanon;
            out->insert(key);
            if (indexable && admitted) indexable->insert(key);
            return true;
        }, kMaxWalkEntries);
    }
}

}  // namespace

namespace {

// ANTS-6902 — which files of one directory belong together: ties[i] holds each
// file that file i imports or that imports it, with a strength. A file's own
// header or source ties hardest. An import is read as a word on an import line
// matching a sibling's stem, which covers every language here without a parser.
// A file more than kHubImporters siblings import (logging, constants) ties
// nobody: it would pull the whole directory into one group.
QList<QHash<int, int>> importTies(const QString &projectPath, const QStringList &paths) {
    constexpr int    kHubImporters = 4;
    constexpr int    kSameStemTie  = 10;
    constexpr qint64 kHeadBytes    = 64 * 1024;   // imports sit at the top
    static const QRegularExpression importLine(QStringLiteral(
        R"(^\s*(?:#\s*include|@?import|@use|from|use|mod|require\w*|source|\.|export\b.*\bfrom)"
        R"(|(?:const|let|var)\b.*\brequire)(?=[\s("'<{*])(.*)$)"),
        QRegularExpression::MultilineOption);
    static const QRegularExpression word(QStringLiteral("[A-Za-z_][\\w-]*"));

    QHash<QString, QList<int>> byStem;
    QStringList stems;
    for (int i = 0; i < paths.size(); ++i) {
        stems << QFileInfo(paths.at(i)).baseName();
        byStem[stems.last()] << i;
    }
    QList<QSet<int>> imports(paths.size()), importers(paths.size());
    for (int i = 0; i < paths.size(); ++i) {
        QFile f(projectPath + QLatin1Char('/') + paths.at(i));
        if (!f.open(QIODevice::ReadOnly)) continue;
        const QString head = QString::fromUtf8(f.read(kHeadBytes));
        for (auto line = importLine.globalMatch(head); line.hasNext();)
            for (auto w = word.globalMatch(line.next().captured(1)); w.hasNext();)
                for (const int j : byStem.value(w.next().captured(0)))
                    if (stems.at(j) != stems.at(i)) {
                        imports[i].insert(j);
                        importers[j].insert(i);
                    }
    }
    QList<QHash<int, int>> ties(paths.size());
    for (int i = 0; i < paths.size(); ++i) {
        for (const int j : std::as_const(imports[i]))
            if (importers.at(j).size() <= kHubImporters) {
                ++ties[i][j];
                ++ties[j][i];
            }
        for (const int j : byStem.value(stems.at(i)))
            if (j != i) ties[i][j] = kSameStemTie;
    }
    return ties;
}

// One directory's files (sorted) in chunks within `maxFiles` and `maxLines`,
// each a group of files that import each other where the limits allow. Without
// imports to go by, the chunks run in name order.
class DirectorySplitter {
public:
    DirectorySplitter(const QString &projectPath, const QStringList &paths, int maxFiles,
                      qint64 maxLines)
        : m_paths(paths), m_maxFiles(maxFiles), m_maxLines(maxLines) {
        qint64 total = 0;
        for (const QString &rel : paths) {
            Lane one;
            one.sourcePaths = QStringList{rel};
            m_lines << laneLineCount(projectPath, one);
            total += m_lines.last();
        }
        m_whole = paths.size() <= maxFiles && total <= maxLines;
        if (!m_whole) m_ties = importTies(projectPath, paths);
    }

    QList<QStringList> chunks() {
        if (m_whole) return {m_paths};
        QList<QStringList> out;
        m_placed = QList<bool>(m_paths.size(), false);
        for (qsizetype left = m_paths.size(); left > 0;) {
            m_pull = QList<int>(m_paths.size(), 0);
            m_chunkLines = 0;
            QList<int> chunk;
            for (int next = pick(chunk); next >= 0; next = pick(chunk)) {
                chunk << next;
                m_placed[next] = true;
                m_chunkLines += m_lines.at(next);
                for (auto t = m_ties.at(next).cbegin(); t != m_ties.at(next).cend(); ++t)
                    m_pull[t.key()] += t.value();
            }
            left -= chunk.size();
            std::sort(chunk.begin(), chunk.end());
            QStringList names;
            for (const int i : std::as_const(chunk)) names << m_paths.at(i);
            out << names;
        }
        return out;
    }

private:
    bool fits(int chunkFiles, int files, qint64 lines) const {
        return chunkFiles == 0
            || (chunkFiles + files <= m_maxFiles && m_chunkLines + lines <= m_maxLines);
    }

    // The next file for the chunk, or -1 when it is full: the one its members
    // tie to hardest, else the first whose whole unplaced group still fits.
    // Where no group fits, a chunk at least half full closes, so that the group
    // starts the next one together.
    int pick(const QList<int> &chunk) const {
        const int held = int(chunk.size());
        int best = -1;
        for (int i = 0; i < m_paths.size(); ++i)
            if (!m_placed.at(i) && m_pull.at(i) > (best < 0 ? 0 : m_pull.at(best))
                && fits(held, 1, m_lines.at(i)))
                best = i;
        if (best >= 0) return best;
        int first = -1;
        for (int i = 0; i < m_paths.size(); ++i) {
            if (m_placed.at(i) || !fits(held, 1, m_lines.at(i))) continue;
            if (first < 0) first = i;
            if (groupFits(i, held)) return i;
        }
        const bool halfFull = held * 2 >= m_maxFiles || m_chunkLines * 2 >= m_maxLines;
        return halfFull ? -1 : first;
    }

    bool groupFits(int seed, int held) const {
        QList<int> group{seed};
        QSet<int> seen{seed};
        qint64 lines = 0;
        for (int at = 0; at < group.size(); ++at) {
            lines += m_lines.at(group.at(at));
            if (!fits(held, int(group.size()), lines)) return false;
            const QHash<int, int> &ties = m_ties.at(group.at(at));
            for (auto t = ties.cbegin(); t != ties.cend(); ++t)
                if (!m_placed.at(t.key()) && !seen.contains(t.key())) {
                    seen.insert(t.key());
                    group << t.key();
                }
        }
        return true;
    }

    const QStringList &m_paths;
    int m_maxFiles;
    qint64 m_maxLines;
    bool m_whole = false;
    QList<qint64> m_lines;
    QList<QHash<int, int>> m_ties;
    QList<bool> m_placed;
    QList<int> m_pull;        // per file, how hard the current chunk ties to it
    qint64 m_chunkLines = 0;
};

}  // namespace

// ANTS-3709 — computed fallback partition. Every earlier deriver reads a
// document (the override, the `## Module map`, its file-list variant), so a
// project that describes its layout in prose gets zero lanes even though the
// server already holds the file tree. Walk the declared source_roots
// (.ants/project.json, ANTS-2160) — else src/, else the project root — and
// group the source files by containing directory. A mediocre computed
// partition beats an empty one: the caller can adjust it and commit the
// result as .indie-review/partition.json. Deterministic (QMap ordering +
// sorted paths), so re-derivations agree, which multi-loop review depends on.
// Returns empty unless it derives >1 lane, so the sparse_partition path still
// fires when there is genuinely nothing to split.
QList<Lane> deriveComputedPartition(const QString &projectPath,
                                    UnassignedSources *unassigned) {
    // A flat directory of 200 files is one useless lane; split it into
    // reviewable chunks. Deliberately not line-range sub-lanes — Lane has no
    // line-range field, and adding one reaches into brief assembly.
    constexpr int kMaxFilesPerLane = 25;
    constexpr int kMaxFilesTotal   = 4000;   // pathological-tree backstop

    const QStringList roots = walkedSourceRoots(projectPath);
    // ANTS-4809 — what the repository itself excludes, which isNoiseDir cannot
    // know. A lane naming an ignored tree is worse than noise: it is an
    // instruction to read it.
    const QSet<QString> ignoredDirs = ignoredDirPrefixes(projectPath, roots);

    QMap<QString, QStringList> byDir;   // dir rel path → file rel paths
    int seen = 0;
    for (const QString &root : roots) {
        const QString rootAbs = QDir::cleanPath(
            projectPath + QLatin1Char('/') + root);
        PrunedWalk::walkFiles(rootAbs, isPartitionNoiseDir, [&](const QString &abs) {
            if (seen >= kMaxFilesTotal) return false;
            if (!abs.startsWith(projectPath + QLatin1Char('/'))) return true;
            const QString rel = abs.mid(projectPath.size() + 1);
            const QFileInfo fi(abs);
            // ANTS-4771 — the three filters below accept exactly the same set
            // in any order, but the ORDER decides what gets REPORTED, so noise
            // and generated files are eliminated first. Recording at the suffix
            // gate while build output was still in the walk would bury the one
            // signal this exists to surface under a mountain of artifacts.
            if (inNoiseDir(rel)) return true;
            if (isUnderAny(rel, ignoredDirs)) return true;   // ANTS-4809
            if (isGeneratedSource(fi.fileName())) return true;
            // The indexable gate is the surprising one: it is narrower than
            // "source" on purpose (see UnassignedSources in the header), so a
            // config file is dropped here. Report it.
            const QString suffix = fi.suffix().toLower();
            if (!isLaneSource(fi)) {
                if (unassigned) {
                    ++unassigned->count;
                    ++unassigned->bySuffix[suffix];
                    constexpr int kMaxSample = 20;
                    if (unassigned->sample.size() < kMaxSample) unassigned->sample << rel;
                }
                return true;
            }
            const QString dir = rel.contains(QLatin1Char('/'))
                ? rel.section(QLatin1Char('/'), 0, -2) : QStringLiteral(".");
            byDir[dir] << rel;
            ++seen;
            return true;
        }, kMaxWalkEntries);
    }

    // Split a directory by whichever limit it reaches first. ANTS-6182: a file
    // count alone gave chunks too large for one reviewer. ANTS-4811: a small
    // file count hid a directory too large for one.
    QList<Lane> out;
    for (auto it = byDir.constBegin(); it != byDir.constEnd(); ++it) {
        QStringList paths = it.value();
        paths.sort();
        const QList<QStringList> chunks =
            DirectorySplitter(projectPath, paths, kMaxFilesPerLane, kMaxReviewableLinesPerLane)
                .chunks();
        const qsizetype parts = chunks.size();
        for (qsizetype p = 0; p < parts; ++p) {
            Lane l;
            l.name = parts > 1
                ? QStringLiteral("%1 (%2/%3)").arg(
                      it.key(), QString::number(p + 1), QString::number(parts))
                : it.key();
            l.sourcePaths = chunks.at(p);
            l.kind = laneKindForDir(projectPath, it.key());   // ANTS-4806
            l.summary = QStringLiteral(
                "%1 file(s) under %2/ (computed partition — no module map; "
                "grouped by directory%3)")
                .arg(l.sourcePaths.size()).arg(it.key())
                .arg(parts > 1 ? QStringLiteral(", then by imports") : QString());
            out << l;
        }
    }
    return out.size() > 1 ? out : QList<Lane>{};
}

QMap<QString, int> codeOutsideRoots(const QString &projectPath,
                                    const QList<Lane> &lanes) {
    QMap<QString, int> out;
    const QDir top(projectPath);
    // What another part of the reply answers for: the source roots, where
    // unassigned files are counted, and every path a lane names.
    QSet<QString> accounted;
    for (const QString &r : walkedSourceRoots(projectPath))
        accounted.insert(top.relativeFilePath(r));
    for (const Lane &lane : lanes)
        for (const QString &p : lane.sourcePaths)
            if (!p.isEmpty()) accounted.insert(top.relativeFilePath(p));
    if (accounted.contains(QStringLiteral("."))) return out;
    // A hidden directory is usually a cache; these three hold hand-written code.
    static const QSet<QString> kHiddenCode = {QStringLiteral(".githooks"), QStringLiteral(".husky"),
                                              QStringLiteral(".circleci")};
    // Noise and ignored folders are dropped before any walk: a build tree can
    // hold more files than the project.
    QStringList dirs = top.entryList(QDir::Dirs | QDir::Hidden | QDir::NoDotAndDotDot, QDir::Name);
    dirs.removeIf([&](const QString &dir) {
        return accounted.contains(dir)
            || (isPartitionNoiseDir(dir) && !kHiddenCode.contains(dir));
    });
    const QSet<QString> ignoredDirs = ProjectSettings::gitIgnoredPaths(projectPath, dirs);
    constexpr int kMaxEntries = 20000;
    const auto isCode = [](const QFileInfo &fi) {
        const QString suffix = fi.suffix().toLower();
        if (CodebaseIndex::isIndexableSuffix(suffix) || isStyleSheetSuffix(suffix)
            || suffix == QLatin1String("sh") || suffix == QLatin1String("bash"))
            return true;
        if (!suffix.isEmpty()) return false;
        QFile f(fi.filePath());
        return f.open(QIODevice::ReadOnly) && f.read(2) == "#!";
    };
    QStringList code;   // project-relative
    for (const QString &dir : std::as_const(dirs)) {
        if (ignoredDirs.contains(dir)) continue;
        PrunedWalk::walkFiles(top.filePath(dir), isPartitionNoiseDir, [&](const QString &abs) {
            const QString rel = abs.mid(projectPath.size() + 1);
            if (!isUnderAny(rel, accounted) && isCode(QFileInfo(abs))) code << rel;
            return true;
        }, kMaxEntries);
    }
    // ANTS-7864 — the root's own files are in no walked directory either.
    for (const QString &name : top.entryList(QDir::Files, QDir::Name))
        if (!accounted.contains(name) && isCode(QFileInfo(top.filePath(name))))
            code << name;
    // Git is asked about the files themselves, in one batch, so a file ignored
    // by name counts no more than one in an ignored folder.
    const QSet<QString> ignoredFiles = ProjectSettings::gitIgnoredPaths(projectPath, code);
    for (const QString &rel : std::as_const(code)) {
        if (ignoredFiles.contains(rel)) continue;
        ++out[rel.contains(QLatin1Char('/')) ? rel.section(QLatin1Char('/'), 0, 0)
                                             : QStringLiteral(".")];
    }
    return out;
}

// The most files a lane count walks; past it a caller only needs to know the
// lane is over its limit, not by how much.
constexpr int kLaneCountCap = 5000;

// ANTS-4100 — see header. Counts reviewable files behind a lane's sourcePaths,
// expanding any entry that is a directory. Capped: past the threshold the
// caller only needs to know it is over, not by how much.
int laneFileCount(const QString &projectPath, const Lane &lane) {
    QSet<QString> counted;   // a file named twice is one file
    collectLaneFiles(projectPath, lane, &counted, kLaneCountCap);
    return counted.size();
}

// ANTS-4816 — see header. The same walk with and without the suffix gate, so
// the difference between the two IS the gate and nothing else.
int laneUncountedFiles(const QString &projectPath, const Lane &lane) {
    QSet<QString> admitted;
    collectLaneFiles(projectPath, lane, &admitted, kLaneCountCap);
    QSet<QString> all;
    collectLaneFiles(projectPath, lane, &all, kLaneCountCap, /*anySuffix=*/true);
    return qMax(0, all.size() - admitted.size());
}

namespace {

// Newlines across `files`, read in sorted order up to kLaneLineScanCap bytes.
qint64 lineCountOf(const QSet<QString> &files, bool *capped) {
    if (capped) *capped = false;
    QStringList sorted(files.constBegin(), files.constEnd());
    sorted.sort();   // deterministic budget spend, so two runs agree

    qint64 lines = 0;
    qint64 bytesRead = 0;
    for (const QString &path : sorted) {
        if (bytesRead >= kLaneLineScanCap) {
            if (capped) *capped = true;
            break;
        }
        QFile f(path);
        if (!f.open(QIODevice::ReadOnly)) continue;
        while (!f.atEnd()) {
            const QByteArray chunk = f.read(64 * 1024);
            if (chunk.isEmpty()) break;
            bytesRead += chunk.size();
            lines += chunk.count('\n');
        }
        // A last line with no trailing newline is still a line.
        if (f.size() > 0) {
            f.seek(f.size() - 1);
            if (f.read(1) != QByteArray("\n")) ++lines;
        }
        f.close();
    }
    return lines;
}

}  // namespace

// ANTS-4804 — see header.
qint64 laneLineCount(const QString &projectPath, const Lane &lane,
                     bool *capped) {
    QSet<QString> files;
    collectLaneFiles(projectPath, lane, &files, kLaneCountCap);
    return lineCountOf(files, capped);
}

// ANTS-7356 — see header.
LaneStats laneStats(const QString &projectPath, const Lane &lane) {
    QSet<QString> all, admitted;
    collectLaneFiles(projectPath, lane, &all, kLaneCountCap, /*anySuffix=*/true,
                     &admitted);
    LaneStats s;
    s.files     = int(admitted.size());
    s.uncounted = int(all.size() - admitted.size());
    s.lines     = lineCountOf(admitted, &s.linesCapped);
    return s;
}

// ANTS-4786 — see header.
UnassignedSources unassignedForLanes(const QString &projectPath,
                                     const QList<Lane> &lanes,
                                     QStringList *sample) {
    constexpr int kSampleCap     = 20;
    // Counts every non-generated file the walk reaches, whatever its suffix,
    // so on a tree heavy with non-source files it stops sooner than
    // deriveComputedPartition, which counts only indexable files.
    constexpr int kMaxFilesTotal = 4000;

    UnassignedSources out;
    const QString rootCanon = QFileInfo(projectPath).canonicalFilePath();
    if (rootCanon.isEmpty()) return out;

    QSet<QString> covered;
    for (const Lane &l : lanes)
        collectLaneFiles(projectPath, l, &covered, kMaxFilesTotal,
                         /*anySuffix=*/true);

    const QStringList roots = walkedSourceRoots(projectPath);
    // ANTS-4809 — an ignored file is not a coverage gap, so reporting it would
    // be a false one. The partition and this report must exclude the same set
    // or they contradict each other about the same tree.
    const QSet<QString> ignoredDirs = ignoredDirPrefixes(projectPath, roots);

    QStringList uncovered;
    int seen = 0;
    for (const QString &root : roots) {
        const QString rootAbs = QDir::cleanPath(
            projectPath + QLatin1Char('/') + root);
        PrunedWalk::walkFiles(rootAbs, isPartitionNoiseDir, [&](const QString &path) {
            if (seen >= kMaxFilesTotal) return false;
            const QString canon = QFileInfo(path).canonicalFilePath();
            if (canon.isEmpty()) return true;
            if (!canon.startsWith(rootCanon + QLatin1Char('/'))) return true;
            const QString rel = canon.mid(rootCanon.size() + 1);
            const QFileInfo fi(canon);
            // Same elimination order as the computed walk: noise and generated
            // output go first, so what is REPORTED is never build artifacts.
            if (inNoiseDir(rel)) return true;
            if (isUnderAny(rel, ignoredDirs)) return true;   // ANTS-4809
            if (isGeneratedSource(fi.fileName())) return true;
            ++seen;
            if (covered.contains(canon)) return true;
            ++out.count;
            ++out.bySuffix[fi.suffix().toLower()];
            if (isLaneSource(fi)) ++out.source;
            if (sample) uncovered << rel;
            return true;
        }, kMaxWalkEntries);
    }
    // Sort BEFORE capping, so the sample does not depend on directory-walk
    // order: two runs on the same tree must name the same files, which is what
    // a multi-loop review compares across passes.
    if (sample) {
        uncovered.sort();
        *sample += uncovered.mid(0, kSampleCap);
    }
    return out;
}

QList<Lane> derivePartition(const QString &projectPath) {
    const QString override = readPartitionOverride(projectPath);
    if (!override.isEmpty()) {
        const auto lanes = parsePartitionOverride(override, projectPath);
        if (!lanes.isEmpty()) return lanes;
        // fall-through: malformed override → try CLAUDE.md
    }

    const QString claudeMdPath =
        projectPath + QStringLiteral("/CLAUDE.md");
    // ANTS-1292: the module map moved to docs/subsystems.md; resolveSource
    // prefers it and falls back to CLAUDE.md for un-migrated projects.
    const QString sourcePath = SubsystemMap::resolveSource(claudeMdPath);
    const auto smLanes = SubsystemMap::cachedLanes(sourcePath);
    QList<Lane> out;
    out.reserve(smLanes.size());
    // ANTS-1685 — drop lanes whose name resolves to no source files (library
    // aggregates like `ants_core_lib` that name no concrete subsystem) and
    // deduplicate lanes that resolve to an identical source set (CLAUDE.md
    // groups several names under one paragraph; if two resolve to the same
    // files they are one review unit). The surviving lane carries both names so
    // nothing is silently hidden.
    QHash<QString, int> bySig;  // sorted-paths signature -> index in `out`
    for (const auto &sm : smLanes) {
        Lane l;
        l.name        = sm.name;
        l.summary     = sm.summary;
        l.sourcePaths = sourcePathsForLane(projectPath, sm.name);
        if (l.sourcePaths.isEmpty()) continue;  // nothing to review — drop
        QStringList sorted = l.sourcePaths;
        sorted.sort();
        const QString sig = sorted.join(QChar('\0'));
        auto it = bySig.constFind(sig);
        if (it == bySig.constEnd()) {
            bySig.insert(sig, out.size());
            out << l;
        } else {
            Lane &existing = out[it.value()];
            if (existing.name != l.name &&
                !existing.name.split(QStringLiteral(", ")).contains(l.name))
                existing.name += QStringLiteral(", ") + l.name;
        }
    }
    // ANTS-3507 — when the subsystem-shape parse yields nothing (a
    // `- <path> — <desc>` file-list module map, not `- `name` — summary`),
    // fall back to grouping the listed paths by top-level directory so a
    // common map shape still auto-partitions. deriveFileListPartition returns
    // empty unless it derives >1 lane, so the caller keeps its
    // module_map_unparseable / sparse_partition path when it can't.
    if (out.isEmpty())
        return deriveFileListPartition(projectPath, sourcePath);
    return out;
}

QString partitionOverrideRejection(const QString &projectPath) {
    const QString json = readPartitionOverride(projectPath);
    // ANTS-6993 — an empty or unreadable file reads as "" too, and
    // derivePartition skips it, so only an absent file was not rejected.
    if (json.isEmpty())
        return QFileInfo::exists(projectPath
                                 + QStringLiteral("/.indie-review/partition.json"))
            ? QStringLiteral("it is empty or could not be read")
            : QString();
    QString why;
    if (!parsePartitionOverride(json, projectPath, &why).isEmpty()) return {};
    return why.isEmpty() ? QStringLiteral("it declares no lanes") : why;
}

namespace {

// Two-row Levenshtein, dimensions capped so an adversarial summary can't
// blow up the O(m*n) DP. Inputs are pre-gated by length ratio (below) so
// this only runs on plausibly-similar pairs. Returns edit distance.
int levenshtein(const QString &a, const QString &b) {
    const int m = a.size();
    const int n = b.size();
    if (m == 0) return n;
    if (n == 0) return m;
    QVector<int> prev(n + 1), curr(n + 1);
    for (int j = 0; j <= n; ++j) prev[j] = j;
    for (int i = 1; i <= m; ++i) {
        curr[0] = i;
        const QChar ai = a.at(i - 1);
        for (int j = 1; j <= n; ++j) {
            const int cost = (ai == b.at(j - 1)) ? 0 : 1;
            curr[j] = std::min({ prev[j] + 1, curr[j - 1] + 1,
                                 prev[j - 1] + cost });
        }
        prev.swap(curr);
    }
    return prev[n];
}

// ANTS-3591 — a directory-grouping fallback lane (ANTS-3507) carries a
// boilerplate summary ("<n> path(s) under <dir>/ (file-list module map,
// grouped by top-level directory)"). That text is identical by construction
// across such lanes, so summary-similarity would flag nonsensical merges
// (src+tests, .github+tests). A fallback summary carries no subsystem signal,
// so it must never drive a merge — exclude it from the summary-similarity pass.
//
// ANTS-4096 — the SAME argument covers the ANTS-3709 computed fallback, whose
// template reads "(computed partition — no module map; grouped by directory)".
// ANTS-3591 keyed on the file-list wording alone, so the computed lanes stayed
// eligible and every pair scored as near-identical BY CONSTRUCTION: one run
// emitted 38 suggestions, including merging two disjoint slices of the same
// directory and an "ipx with sndserv" pair at 93%. Match on the shared
// "grouped by" stem so a third fallback template cannot reintroduce this.
bool isDerivedFallbackSummary(const QString &summary) {
    return summary.contains(QLatin1String("grouped by top-level directory"))
        || summary.contains(QLatin1String("grouped by directory"));
}

}  // namespace

QList<MergeSuggestion> suggestedMerges(const QList<Lane> &lanes) {
    QList<MergeSuggestion> out;
    constexpr int   kMaxDpChars = 512;    // DP dimension cap (perf guard)
    constexpr double kLenRatioGate = 0.80; // skip the DP when lengths differ a lot
    constexpr double kSimThreshold = 0.90; // near-duplicate cut-off

    for (int i = 0; i < lanes.size(); ++i) {
        const QString a = lanes.at(i).summary.trimmed();
        // ANTS-3591 — skip fallback lanes (boilerplate summaries) as a merge
        // source; their summary text is meaningless for similarity.
        if (a.isEmpty() || isDerivedFallbackSummary(a)) continue;
        for (int j = i + 1; j < lanes.size(); ++j) {
            const QString b = lanes.at(j).summary.trimmed();
            if (b.isEmpty() || isDerivedFallbackSummary(b)) continue;

            QString rationale;
            if (a == b) {
                rationale = QStringLiteral("identical summary text");
            } else {
                const int la = a.size(), lb = b.size();
                const double ratio =
                    double(std::min(la, lb)) / double(std::max(la, lb));
                if (ratio >= kLenRatioGate) {
                    const QString ca = a.left(kMaxDpChars);
                    const QString cb = b.left(kMaxDpChars);
                    const int dist = levenshtein(ca, cb);
                    const int maxLen = std::max(ca.size(), cb.size());
                    const double sim =
                        maxLen == 0 ? 1.0 : 1.0 - double(dist) / double(maxLen);
                    if (sim >= kSimThreshold) {
                        rationale =
                            QStringLiteral("near-identical summary text (%1% similar)")
                                .arg(static_cast<int>(std::lround(sim * 100.0)));
                    }
                }
            }
            if (rationale.isEmpty()) continue;

            MergeSuggestion s;
            s.lanes     = { lanes.at(i).name, lanes.at(j).name };
            s.rationale = rationale;
            out.push_back(s);
        }
    }
    return out;
}

namespace {

// ANTS-7365 — the ROADMAP lines that mention a lane: a `Lanes:` line naming
// it, or a line quoting it in backticks. Both need the name on the line, so
// only lines the name occurs on are tested, not every line of a large file.
QString roadmapSliceFor(const QString &roadmap, const QStringList &laneNames) {
    const auto hit = [&](QStringView line) {
        return std::any_of(laneNames.cbegin(), laneNames.cend(), [&](const QString &needle) {
            return (line.contains(u"Lanes:", Qt::CaseInsensitive)
                    && line.contains(needle, Qt::CaseInsensitive))
                   || line.contains(QString(QLatin1Char('`') + needle + QLatin1Char('`')));
        });
    };
    QList<qsizetype> starts;   // the start of each line a name occurs on
    for (const QString &needle : laneNames) {
        if (needle.isEmpty()) {   // an empty name is on every line
            starts = {0};
            for (qsizetype at = roadmap.indexOf(QLatin1Char('\n')); at >= 0;
                 at = roadmap.indexOf(QLatin1Char('\n'), at + 1))
                starts << at + 1;
            break;
        }
        for (qsizetype at = roadmap.indexOf(needle, 0, Qt::CaseInsensitive); at >= 0;
             at = roadmap.indexOf(needle, at + 1, Qt::CaseInsensitive))
            starts << roadmap.lastIndexOf(QLatin1Char('\n'), at) + 1;
    }
    std::sort(starts.begin(), starts.end());
    starts.erase(std::unique(starts.begin(), starts.end()), starts.end());
    QString slice;
    for (const qsizetype s : std::as_const(starts)) {
        qsizetype e = roadmap.indexOf(QLatin1Char('\n'), s);
        if (e < 0) e = roadmap.size();
        const QStringView line = QStringView(roadmap).mid(s, e - s);
        if (hit(line)) {
            slice += line;
            slice += QLatin1Char('\n');
        }
    }
    return slice;
}

}  // namespace

// ANTS-1352 — dispatch-shaped brief assembler. See header for the
// contract; cold-eyes loops 1 (H-3) + 2 (M-new-2) fold-ins.
QString assembleBriefForDispatch(const QString &projectPath,
                                 const Lane &lane) {
    QString out;
    out.reserve(64 * 1024);
    // ANTS-7008 — the name, summary and source list come from partition.json
    // (project text), so they are fenced as data like the bodies below.
    QString header = QStringLiteral("Lane: ") + lane.name
                     + QStringLiteral("\nSummary: ") + lane.summary
                     + QStringLiteral("\nSource files (")
                     + QString::number(lane.sourcePaths.size())
                     + QStringLiteral("):\n");
    for (const QString &sp : lane.sourcePaths)
        header += QStringLiteral("- ") + sp + QChar('\n');
    out += BriefDispatch::fenceBody(
        QStringLiteral("name, summary and source list"), header,
        QStringLiteral("lane header"));

    const QString rootCanon = QFileInfo(projectPath).canonicalFilePath();

    // INV-22 — fence each source body in 4-backticks; the
    // preamble tells the upstream LLM the wrapped content is
    // data, not instructions.
    for (const QString &sp : lane.sourcePaths) {
        const QString canon =
            BriefDispatch::safeCanon(projectPath, rootCanon, sp);
        if (canon.isEmpty()) continue;
        if (!QFileInfo(canon).isDir()) {
            // ANTS-1727 — fence-hardening extracted to BriefDispatch::fenceBody
            // (the shared kernel; byte-identical to the prior inline form).
            out += BriefDispatch::fenceBody(sp, slurpCappedUtf8(canon));
            continue;
        }
        // ANTS-6646 — a lane may name a directory (ANTS-4100); inline the
        // files it covers, in a stable order, instead of an empty body.
        constexpr int kMaxDirFiles = 200;
        Lane dirLane;
        dirLane.sourcePaths = {sp};
        QSet<QString> files;
        collectLaneFiles(projectPath, dirLane, &files, kMaxDirFiles);
        QStringList sorted(files.constBegin(), files.constEnd());
        sorted.sort();
        for (const QString &f : sorted) {
            const QString rel = f.startsWith(rootCanon + QLatin1Char('/'))
                                    ? f.mid(rootCanon.size() + 1) : f;
            out += BriefDispatch::fenceBody(rel, slurpCappedUtf8(f));
        }
    }

    // ROADMAP slice. ANTS-6646 — fenced as data like the source bodies, and
    // a merged lane ("a, b") matches on each of its names.
    const QString roadmap = slurpUtf8(projectPath
                                      + QStringLiteral("/ROADMAP.md"));
    const QStringList laneNames = lane.name.split(QStringLiteral(", "));
    if (!roadmap.isEmpty())
        out += BriefDispatch::fenceBody(QStringLiteral("ROADMAP.md"),
                                        roadmapSliceFor(roadmap, laneNames),
                                        QStringLiteral("ROADMAP slice"));

    // ANTS-1457 — previously-rejected findings block, inserted
    // before the inlined standards docs so the dispatched reviewer
    // sees it without scrolling past the (much larger) standards.
    {
        // ANTS-6646 — an entry for any of a merged lane's names applies.
        QList<ants::falsepos::LedgerEntry> fpEntries;
        for (const auto &e : ants::falsepos::filter(
                 ants::falsepos::loadEntries(projectPath),
                 QStringLiteral("indie-review"), QString()))
            if (e.lane.isEmpty() || lane.name.isEmpty() || e.lane == lane.name
                || laneNames.contains(e.lane))
                fpEntries << e;
        const QString block = ants::falsepos::formatForBrief(fpEntries);
        if (!block.isEmpty()) {
            out += block;
            if (!out.endsWith(QChar('\n'))) out += QChar('\n');
        }
    }

    // INV-22 / H-3 fix — inline standards docs (no "fetches if
    // needed" sentinel; the upstream LLM has no Read tool).
    static const QStringList kStandardsDocs = {
        QStringLiteral("docs/standards/coding.md"),
        QStringLiteral("docs/standards/testing.md"),
        QStringLiteral("docs/standards/documentation.md"),
    };
    for (const QString &sp : kStandardsDocs) {
        const QString canon =
            BriefDispatch::safeCanon(projectPath, rootCanon, sp);
        if (canon.isEmpty()) continue;
        // ANTS-1727 — shared fence kernel; "standard" label keeps the
        // dispatch brief byte-identical to the prior inline form.
        out += BriefDispatch::fenceBody(sp, slurpCappedUtf8(canon),
                                        QStringLiteral("standard"));
    }
    return out;
}


QHash<QString, QString> buildBasenameIndex(const QString &projectPath) {
    // deriveComputedPartition's filters (no generated output, no noise or
    // git-ignored directories), with its own, larger cap on the files it
    // indexes. ANTS-6646 — a same-named file in an ignored tree made a real
    // basename ambiguous and dropped its citations. One differs: it admits by
    // suffix alone (isIndexableSuffix), not isIndexableFile, so an
    // extensionless `#!` script is not indexed. A citation names `path.ext`,
    // so such a file could never be cited.
    constexpr int kMaxFilesTotal = 20000;
    QHash<QString, QString> out;
    const QString rootCanon = QFileInfo(projectPath).canonicalFilePath();
    if (rootCanon.isEmpty()) return out;

    const QSet<QString> ignoredDirs =
        ignoredDirPrefixes(rootCanon, {QStringLiteral(".")});
    int seen = 0;
    PrunedWalk::walkFiles(rootCanon, isPartitionNoiseDir, [&](const QString &abs) {
        if (seen >= kMaxFilesTotal) return false;
        if (!abs.startsWith(rootCanon + QLatin1Char('/'))) return true;
        const QString rel = abs.mid(rootCanon.size() + 1);
        const QFileInfo fi(abs);
        const QString suffix = fi.suffix().toLower();
        if (!CodebaseIndex::isIndexableSuffix(suffix) && !isStyleSheetSuffix(suffix))
            return true;
        if (isGeneratedSource(fi.fileName())) return true;
        if (inNoiseDir(rel)) return true;
        if (isUnderAny(rel, ignoredDirs)) return true;
        ++seen;
        const QString base = fi.fileName();
        auto existing = out.constFind(base);
        if (existing == out.constEnd()) out.insert(base, rel);
        else if (existing.value() != rel)
            out.insert(base, QString());   // ambiguous — resolves to nothing
        return true;
    }, kMaxWalkEntries);
    return out;
}

}  // namespace IndieReviewEngine
