// ANTS-1637 — codebase_index. Only ranked mode invokes Git.

#include "codebaseindex.h"
#include "codewalk.h"   // ANTS-7443 — the shared directory walk
#include "gitwrap.h"
#include "indexcache.h"
#include "mcprefusal.h"
#include "secretredact.h"
#include "secureio.h"
#include "symbolrank.h"

#include "fileoutline.h"
#include "filepurpose.h"
#include "findsources.h"   // ANTS-6824 — classifyRole
#include "subsystemmap.h"
#include "projectsettings.h"   // ANTS-2160 — source_roots / test_roots override
#include "pathvalidation.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMap>
#include <QRegularExpression>
#include <QSet>

#include <algorithm>
#include <cmath>
#include <vector>

namespace CodebaseIndex {

// Indexed-suffix set (§ 2.2): the walk admits only these. Exported
// (ANTS-2161) so the project_settings layout detector counts source files
// by the same rule — declared in codebaseindex.h.
bool isIndexableSuffix(const QString &suffixLower) {
    // The in-step rule: count → outline → symbol query cover the same files,
    // kept in step with SymbolQuery::langForExt, except `.lua` and `.pyi`
    // (it maps both, this gate admits neither) and HTML (admitted, not
    // mapped there). Every family but `py` is delegated to FileOutline.
    // ANTS-2148 (the C family) and
    // ANTS-2150 (the brace family) each once had to patch a copy here.
    return FileOutline::isCFamilyExt(suffixLower)
        || suffixLower == QLatin1String("py")
        || FileOutline::isGenericExt(suffixLower)
    // ANTS-4096 — GLSL / Vulkan shader stages. find_definition (ANTS-3558)
    // and file_outline (ANTS-3800) have both admitted them since; this gate
    // was the one left behind, so a shader-heavy project's hand-written
    // sources were invisible to codebase_index AND to the indie_review
    // computed partition, which walks by this predicate. Delegated rather
    // than re-listed, per the in-step rule the comment above states.
        || FileOutline::isGlslExt(suffixLower)
    // ANTS-4826 — the same drift a third time. SymbolQuery::langForExt has
    // mapped `.sh`/`.bash` to Lang::Sh all along, so find_definition and
    // workspace_search have advertised shell while this gate and file_outline
    // did not — leaving a shell-first project's own sources invisible to
    // codebase_index and to the indie_review computed partition, which walks
    // by this predicate. Delegated rather than re-listed, per the in-step rule
    // the comment above states.
        || FileOutline::isShExt(suffixLower)
    // ANTS-4425 — the same drift ANTS-4096 fixed for shaders, one verb later.
    // FileOutline has outlined HTML since ANTS-4361, so this gate was again the
    // one left behind: a site project's pages were invisible to codebase_index
    // AND to the indie_review computed partition, which walks by this
    // predicate. Measured on Charls_Site 2026-08-17 — detect() counted 9 source
    // files (the .js and .py) on a tree of ~40 HTML/CSS/JS files, so the index
    // read as near-empty for a project whose content IS html.
    //
    // `css` is deliberately NOT admitted. The in-step rule this comment block
    // opens with is that count → outline → symbol query cover the SAME files,
    // and FileOutline has no CSS mode — admitting it here would count files the
    // outline cannot read, which is the drift in the other direction. It needs
    // an outline mode first, or an explicit decision to count-but-not-outline.
        || FileOutline::isHtmlExt(suffixLower)
    // ANTS-6801 — NASM, CMake and YAML, once FileOutline read them.
        || FileOutline::isAsmExt(suffixLower)
        || FileOutline::isCmakeExt(suffixLower)
        || FileOutline::isYamlExt(suffixLower);
}

// ANTS-4963 — a one-file tool is often an executable with no extension, so
// the suffix rule alone counted it as nothing. Python and shell are the two
// shebangs FileOutline::compute reads (ANTS-6352), so they are the two this
// admits, keeping count and outline in step. The execute bit keeps an
// extensionless data file such as LICENSE from being opened at all.
bool isIndexableFile(const QFileInfo &fi) {
    if (FileOutline::isCmakeFileName(fi.fileName())  // ANTS-6801
        || FileOutline::isContainerFileName(fi.fileName()))
        return true;
    const QString suffix = fi.suffix();
    if (!suffix.isEmpty())
        return isIndexableSuffix(suffix.toLower()) || FileOutline::isPyInstallerSpec(fi);
    if (!fi.isExecutable()) return false;
    QFile f(fi.filePath());
    if (!f.open(QIODevice::ReadOnly)) return false;
    const QByteArray firstLine = f.readLine(256);
    return FileOutline::isShShebang(firstLine)
        || FileOutline::isPythonShebang(firstLine);
}

namespace {

// Lane for one file. (1) longest module-map lane name the basename starts with
// (the live `subsystem op=files` src/<lane>* prefix rule); (2) else the
// basename stem when it ends with a family word (groups testauditengine.{cpp,h}
// — the ANTS-1636 gap); (3) else "".
QString laneFor(const QString &basename, const QStringList &laneNames) {
    QString best;
    for (const QString &n : laneNames)
        if (!n.isEmpty() && basename.startsWith(n) && n.size() > best.size())
            best = n;
    if (!best.isEmpty()) return best;

    // ANTS-7285 — the extension test is FileOutline's one C-family list.
    static const QRegularExpression rx(QStringLiteral(
        "^[a-z0-9]+(?:engine|dialog|widget|cache|helper)$"));
    const int dot = basename.lastIndexOf(QLatin1Char('.'));
    if (dot <= 0) return QString();
    const QString stem = basename.left(dot);
    return rx.match(stem).hasMatch() && FileOutline::isCFamilyExt(basename.mid(dot + 1))
        ? stem : QString();
}

// Lane names from the canonical map source (docs/subsystems.md|CLAUDE.md). Read
// + parsed fresh (not the SubsystemMap static cache) so a refresh in the same
// process sees an edited fixture.
QStringList laneNamesFor(const QString &rootCanonical) {
    const QString src = SubsystemMap::resolveSource(
        rootCanonical + QStringLiteral("/CLAUDE.md"));
    QFile f(src);
    if (!f.open(QIODevice::ReadOnly)) return {};
    const QString content = QString::fromUtf8(f.readAll());
    QStringList names;
    for (const SubsystemMap::Lane &l : SubsystemMap::parse(content))
        if (!l.name.isEmpty()) names << l.name;
    return names;
}

// One root's indexable files: relative paths, sorted.
// ANTS-7443 — CodeWalk::walkTree prunes the
// vendored / build-output / virtualenv trees (ANTS-3393) and gives a "."
// source_root (ANTS-3390) paths with no "./" in front, which filesByPath's exact
// match and classifyRole's tests/ prefix both need.
QStringList walkSubtree(const QString &rootCanonical, const QString &sub) {
    QStringList out = CodeWalk::walkTree(rootCanonical, sub,
        [](const QFileInfo &fi, const QString &) { return isIndexableFile(fi); });
    out.sort();
    return out;
}

QStringList candidates(const QString &rootCanonical) {
    // ANTS-2160 — honour .ants/project.json source_roots / test_roots when
    // present; else the src/ + tests/ default. Each declared root must be an
    // existing directory (a file-typed or vanished entry is skipped; if that
    // empties a key it falls back to its default — INV-5/INV-10). The load is
    // inside candidates() so every call-site (build / staleFiles / refresh)
    // is settings-aware (INV-12). removeDuplicates() collapses overlapping
    // nested declared roots (INV-9); for the disjoint src/tests default it is
    // a no-op, so absent-settings output is byte-identical (INV-1).
    const ProjectSettings::Settings s = ProjectSettings::load(rootCanonical);
    QStringList out;
    for (const QString &r : ProjectSettings::resolveRoots(
             rootCanonical, s.sourceRoots, QStringLiteral("src")))
        out += walkSubtree(rootCanonical, r);
    for (const QString &r : ProjectSettings::resolveRoots(
             rootCanonical, s.testRoots, QStringLiteral("tests")))
        out += walkSubtree(rootCanonical, r);
    out.removeDuplicates();
    // ANTS-5705 — files the project marks as generated are not indexed.
    const QStringList generated = ProjectSettings::generatedGlobs(rootCanonical);
    if (!generated.isEmpty())
        out.erase(std::remove_if(out.begin(), out.end(), [&](const QString &rel) {
            return ProjectSettings::isGeneratedPath(rel, generated);
        }), out.end());
    return out;
}

FileEntry outlineFile(const QString &rootCanonical, const QString &rel,
                      const QStringList &laneNames, const QStringList &testRoots) {
    FileEntry fe;
    fe.path = rel;
    const QString abs = rootCanonical + QLatin1Char('/') + rel;
    const QFileInfo fi(abs);
    fe.mtimeMs = fi.lastModified().toMSecsSinceEpoch();
    const QString base = fi.fileName();
    fe.role = FindSources::classifyRole(rel, testRoots);  // ANTS-6824, ANTS-7285
    fe.lane = laneFor(base, laneNames);

    const QJsonObject ol = FileOutline::compute(
        abs, FileOutline::Mode::Auto, /*includeDocComment=*/false,
        FileOutline::kMaxSymbolsCap, /*withSizes=*/false, /*maxHeadingLevel=*/0,
        /*containRoot=*/rootCanonical);   // ANTS-6454
    fe.language = ol.value(QStringLiteral("language")).toString();
    fe.lines = ol.value(QStringLiteral("total_lines")).toInt();
    QFile f(abs);
    if (PathValidation::openInsideProject(f, rootCanonical, abs))
        fe.purpose = FilePurpose::fromHead(rel, f.read(FilePurpose::kHeadBytes));
    const QJsonArray syms = ol.value(QStringLiteral("symbols")).toArray();
    fe.symbols.reserve(syms.size());
    for (const QJsonValue &v : syms) {
        const QJsonObject o = v.toObject();
        Symbol s;
        s.name = o.value(QStringLiteral("name")).toString();
        s.line = o.value(QStringLiteral("line")).toInt();
        s.kind = o.value(QStringLiteral("kind")).toString();
        fe.symbols << s;
    }
    return fe;
}

// Rough serialised-byte estimate for the incremental cache ceiling (INV-15).
qint64 estimateEntryBytes(const FileEntry &fe) {
    qint64 n = fe.path.size() + fe.language.size() + fe.role.size()
             + fe.lane.size() + fe.purpose.size() + 80;
    for (const Symbol &s : fe.symbols) n += s.name.size() + s.kind.size() + 40;
    return n;
}

void rebuildLaneToFiles(Index &idx) {
    idx.laneToFiles.clear();
    for (const FileEntry &fe : std::as_const(idx.files))
        if (!fe.lane.isEmpty()) idx.laneToFiles[fe.lane] << fe.path;
    for (auto it = idx.laneToFiles.begin(); it != idx.laneToFiles.end(); ++it)
        it.value().sort();
}

// The index's files by path. ANTS-7370 — one per query, not a scan of every
// file for each of a lane's files.
using FilesByPath = QHash<QString, const FileEntry *>;

FilesByPath filesByPath(const Index &idx) {
    FilesByPath out;
    out.reserve(idx.files.size());
    for (const FileEntry &fe : idx.files)
        if (!out.contains(fe.path)) out.insert(fe.path, &fe);
    return out;
}

QString purposeOf(const FileEntry &fe, const FilesByPath &byPath) {
    return FilePurpose::resolved(fe.path, fe.purpose, [&byPath](const QString &path) {
        const FileEntry *other = byPath.value(path);
        return other ? other->purpose : QString();
    });
}

QJsonObject symbolJson(const Symbol &s) {
    QJsonObject o;
    o[QStringLiteral("name")] = s.name;
    o[QStringLiteral("line")] = s.line;
    o[QStringLiteral("kind")] = s.kind;
    return o;
}

QJsonArray symbolsJson(const QVector<Symbol> &syms) {
    QJsonArray a;
    for (const Symbol &s : syms) a.append(symbolJson(s));
    return a;
}

// ANTS-7463 (F443) — one file's query entry; the lane digest passes its
// capped symbol list, the file_path query the whole one.
QJsonObject fileEntryJson(const FileEntry &fe, const QJsonArray &symbols,
                          const FilesByPath &byPath) {
    QJsonObject o;
    const QString purpose = purposeOf(fe, byPath);
    if (!purpose.isEmpty()) o[QStringLiteral("purpose")] = purpose;
    o[QStringLiteral("path")]     = fe.path;
    o[QStringLiteral("role")]     = fe.role;
    o[QStringLiteral("language")] = fe.language;
    o[QStringLiteral("lines")]    = fe.lines;
    o[QStringLiteral("symbols")]  = symbols;
    return o;
}

// ANTS-4914 — the files whose purpose or path holds the most of the topic's
// words, in index order: source before tests.
void addTopic(QJsonObject &env, const Index &idx, const QString &topic, int cap) {
    const QStringList words = topic.simplified().split(QLatin1Char(' '), Qt::SkipEmptyParts);
    std::vector<QRegularExpression> wanted;
    for (const QString &word : words) {
        // A short word must start one: "age" is not in "message".
        const QString start = word.size() < 4 ? QStringLiteral("(?<![a-z0-9])") : QString();
        wanted.emplace_back(start + QRegularExpression::escape(word),
                            QRegularExpression::CaseInsensitiveOption);
    }
    const FilesByPath byPath = filesByPath(idx);
    int best = 1;
    int matched = 0;
    QJsonArray files;
    for (const FileEntry &fe : idx.files) {
        const QString purpose = purposeOf(fe, byPath);
        const QString text = purpose + QLatin1Char('\n') + fe.path;
        const int hits = static_cast<int>(std::count_if(wanted.cbegin(), wanted.cend(),
            [&text](const QRegularExpression &rx) { return text.contains(rx); }));
        if (hits < best) continue;
        if (hits > best) {
            best = hits;
            matched = 0;
            files = {};
        }
        if (++matched > cap) continue;
        QJsonObject o;
        o[QStringLiteral("path")]    = fe.path;
        o[QStringLiteral("purpose")] = purpose;
        o[QStringLiteral("lines")]   = fe.lines;
        if (!fe.lane.isEmpty()) o[QStringLiteral("lane")] = fe.lane;
        files.append(o);
    }
    env[QStringLiteral("topic")]           = topic;
    env[QStringLiteral("found")]           = matched > 0;
    env[QStringLiteral("words_asked")]     = words.size();
    env[QStringLiteral("words_matched")]   = matched > 0 ? best : 0;
    env[QStringLiteral("matched_files")]   = matched;
    env[QStringLiteral("files")]           = files;
    env[QStringLiteral("topic_truncated")] = matched > cap;
}

// ANTS-3503 — no-module-map fallback. When the lane digest is requested
// but nothing was emitted (no file carries a lane → the project has no
// parseable `## Module map` to partition on, e.g. finbreak), the summary
// still can't answer "where is the code". Emit a flat, capped, sorted
// non-test file-path digest so lane-less repos get a navigable first-call
// map too. Deterministic (sorted) → keeps session_orient's 304 ETag
// stable; shares the kMaxLaneDigestFiles cap + the lane_digest_truncated
// flag. Only present when the fallback fires, so the lane-digest shape is
// byte-identical for a project that does have lanes.
// Returns whether `cap` cut the list.
bool addFlatSourceDigest(QJsonObject &env, const Index &idx, int cap) {
    bool truncated = false;
    QStringList flat;
    for (const FileEntry &fe : idx.files)
        if (fe.role != QLatin1String("test"))
            flat << fe.path;
    flat.sort();
    QJsonArray files;
    for (const QString &p : flat) {
        if (files.size() >= cap) {
            truncated = true;
            break;
        }
        files.append(p);
    }
    env[QStringLiteral("source_files")] = files;
    return truncated;
}

// The reply when no selector is given: lane, language and role counts, with the opt-in source-file digest.
void addSummary(QJsonObject &env, const Index &idx, const QueryParams &params,
                const Options &opts) {
    QMap<QString, int> laneCounts, langCounts, roleCounts;
    const FilesByPath byPath = filesByPath(idx);
    int withoutPurpose = 0;
    for (const FileEntry &fe : idx.files) {
        if (purposeOf(fe, byPath).isEmpty()) ++withoutPurpose;
        if (!fe.lane.isEmpty()) laneCounts[fe.lane]++;
        langCounts[fe.language.isEmpty() ? QStringLiteral("unknown") : fe.language]++;
        roleCounts[fe.role]++;
    }
    // ANTS-3468 — opt-in compact lane→source-file digest. The counts-only
    // summary couldn't answer "where does subsystem X live", so the
    // session_orient bundle's map still forced a grep. When laneFiles is
    // set, each lane gains a `source_files` array of its NON-test paths
    // (test files are the bulk and low-signal for "where is the code");
    // symbol-level "where is X" stays a standalone codebase_index symbol=
    // call, too big for an always-on first call. Deterministic (sorted
    // lanes + sorted paths) so it does not perturb session_orient's 304
    // ETag; globally capped so a huge tree can't bloat the bundle.
    QMap<QString, QStringList> laneSource;   // lane → sorted non-test paths
    if (params.laneFiles) {
        for (const FileEntry &fe : idx.files)
            if (!fe.lane.isEmpty() && fe.role != QLatin1String("test"))
                laneSource[fe.lane] << fe.path;
        for (auto it = laneSource.begin(); it != laneSource.end(); ++it)
            it.value().sort();
    }
    int  digestEmitted   = 0;
    // The digest's one truncation flag: the lane lists' cap, or on the
    // fallback arm below the flat list's. Sent as lane_digest_truncated, and
    // on the fallback arm also as source_files_truncated.
    bool digestTruncated = false;

    QJsonArray lanes;
    for (auto it = laneCounts.cbegin(); it != laneCounts.cend(); ++it) {
        QJsonObject l;
        l[QStringLiteral("lane")]       = it.key();
        l[QStringLiteral("file_count")] = it.value();
        if (params.laneFiles) {
            QJsonArray files;
            for (const auto elems = laneSource.value(it.key()); const QString &p : elems) {
                if (digestEmitted >= opts.maxLaneDigestFiles) {
                    digestTruncated = true;
                    break;
                }
                files.append(p);
                ++digestEmitted;
            }
            l[QStringLiteral("source_files")] = files;
        }
        lanes.append(l);
    }
    if (params.laneFiles && digestEmitted == 0) {
        digestTruncated =
            addFlatSourceDigest(env, idx, opts.maxLaneDigestFiles) || digestTruncated;
        // ANTS-4560 — the same fact under the name that matches the array
        // it describes. On this arm there are no lanes at all, so
        // `lane_digest_truncated` names a digest the caller cannot see,
        // and the flag whose name DOES look right — `files_truncated` —
        // is about the index's own cap and is correctly false. A reporter
        // read those two, concluded the list was neither complete nor
        // flagged, and inferred the project had no renderer, no scripting
        // and no tests directory. Both flags are emitted here: this one
        // because it is findable, `lane_digest_truncated` because callers
        // already key on it.
        env[QStringLiteral("source_files_truncated")] = digestTruncated;
    }
    QJsonObject langs, roles;
    for (auto it = langCounts.cbegin(); it != langCounts.cend(); ++it)
        langs[it.key()] = it.value();
    for (auto it = roleCounts.cbegin(); it != roleCounts.cend(); ++it)
        roles[it.key()] = it.value();
    env[QStringLiteral("lane_count")] = laneCounts.size();
    env[QStringLiteral("lanes")]      = lanes;
    env[QStringLiteral("languages")]  = langs;
    env[QStringLiteral("roles")]      = roles;
    env[QStringLiteral("files_without_purpose")] = withoutPurpose;
    // ANTS-2148 — soft empty-signal. An empty map (file_count:0) is
    // otherwise indistinguishable from a tiny project, so a consuming
    // session can't tell "no source admitted" from "nothing here" and
    // may trust an empty index instead of falling back to grep. The
    // flag is stable while the tree is unchanged (it does not perturb
    // session_orient's 304 ETag, unlike generated_at_ms).
    env[QStringLiteral("empty")] = idx.files.isEmpty();
    // ANTS-3468 — surface the digest cap only when the digest was emitted
    // (keeps the counts-only summary shape byte-identical when opt-out).
    if (params.laneFiles)
        env[QStringLiteral("lane_digest_truncated")] = digestTruncated;
}

}  // namespace

qint64 mapSourceMtimeMs(const QString &rootCanonical) {
    const QString src = SubsystemMap::resolveSource(
        rootCanonical + QStringLiteral("/CLAUDE.md"));
    const QFileInfo fi(src);
    return fi.exists() ? fi.lastModified().toMSecsSinceEpoch() : 0;
}

Index build(const QString &rootCanonical, qint64 generatedAtMs,
            const Options &opts) {
    Index idx;
    idx.version          = kIndexVersion;
    idx.rootCanonical    = rootCanonical;
    idx.generatedAtMs    = generatedAtMs;
    idx.mapSourceMtimeMs = mapSourceMtimeMs(rootCanonical);

    const QStringList laneNames = laneNamesFor(rootCanonical);
    const QStringList cands     = candidates(rootCanonical);
    const QStringList testRoots =
        ProjectSettings::load(rootCanonical).testRoots.value_or(QStringList());

    qint64 budget = 0;
    for (const QString &rel : cands) {
        if (idx.files.size() >= opts.maxIndexFiles) { idx.filesTruncated = true; break; }
        FileEntry fe = outlineFile(rootCanonical, rel, laneNames, testRoots);
        const qint64 est = estimateEntryBytes(fe);
        if (!idx.files.isEmpty() && budget + est > opts.maxCacheBytes) {
            idx.filesTruncated = true; break;
        }
        budget += est;
        idx.files << fe;
    }
    rebuildLaneToFiles(idx);
    return idx;
}

// ANTS-2198 — internal worker accepting a precomputed candidate list, so the
// hot serve()->refresh() path walks candidates() (which loads
// .ants/project.json) exactly once instead of 2-3x, and runs the per-file
// stat pass once instead of twice. The public staleFiles/refresh below pass a
// fresh candidates() for standalone (test) callers.
static StaleSet staleFilesWith(const Index &prev, const QString &rootCanonical,
                               qint64 currentMapSourceMtimeMs,
                               const QStringList &cands) {
    StaleSet ss;
    ss.mapSourceChanged = currentMapSourceMtimeMs != prev.mapSourceMtimeMs;
    IndexCache::diffAgainstWalk(prev.files, prev.filesTruncated, rootCanonical, cands, ss);
    return ss;
}

StaleSet staleFiles(const Index &prev, const QString &rootCanonical,
                    qint64 currentMapSourceMtimeMs) {
    return staleFilesWith(prev, rootCanonical, currentMapSourceMtimeMs,
                          candidates(rootCanonical));
}

// ANTS-2198 — internal worker taking the precomputed StaleSet + candidate
// list so the serve() hot path does not recompute either.
static Index refreshWith(const Index &prev, const QString &rootCanonical,
                         qint64 generatedAtMs, qint64 currentMapSourceMtimeMs,
                         const Options &opts, int *refreshedOut,
                         const StaleSet &ss, const QStringList &cands) {
    QSet<QString> reoutline;
    for (const QString &p : ss.changed) reoutline.insert(p);
    for (const QString &p : ss.added)   reoutline.insert(p);

    QMap<QString, FileEntry> byPath;
    for (const FileEntry &fe : prev.files) byPath.insert(fe.path, fe);

    const QStringList laneNames = laneNamesFor(rootCanonical);
    const QStringList testRoots =
        ProjectSettings::load(rootCanonical).testRoots.value_or(QStringList());

    Index idx;
    idx.version          = kIndexVersion;
    idx.rootCanonical    = rootCanonical;
    idx.generatedAtMs    = generatedAtMs;
    idx.mapSourceMtimeMs = currentMapSourceMtimeMs;

    qint64 budget = 0;
    for (const QString &rel : cands) {
        if (idx.files.size() >= opts.maxIndexFiles) { idx.filesTruncated = true; break; }
        FileEntry fe;
        if (reoutline.contains(rel) || !byPath.contains(rel)) {
            fe = outlineFile(rootCanonical, rel, laneNames, testRoots);
        } else {
            fe = byPath.value(rel);
            if (ss.mapSourceChanged)  // re-derive lane only; keep symbols
                fe.lane = laneFor(QFileInfo(rel).fileName(), laneNames);
        }
        const qint64 est = estimateEntryBytes(fe);
        if (!idx.files.isEmpty() && budget + est > opts.maxCacheBytes) {
            idx.filesTruncated = true; break;
        }
        budget += est;
        idx.files << fe;
    }
    rebuildLaneToFiles(idx);
    if (refreshedOut) *refreshedOut = ss.changed.size() + ss.added.size();
    return idx;
}

Index refresh(const Index &prev, const QString &rootCanonical,
              qint64 generatedAtMs, qint64 currentMapSourceMtimeMs,
              const Options &opts, int *refreshedOut) {
    // Standalone (test) entry: compute the candidate list + stale set once,
    // then delegate. The hot serve() path computes these once itself and calls
    // refreshWith directly, so candidates() is walked once per serve (ANTS-2198).
    const QStringList cands = candidates(rootCanonical);
    const StaleSet ss =
        staleFilesWith(prev, rootCanonical, currentMapSourceMtimeMs, cands);
    return refreshWith(prev, rootCanonical, generatedAtMs,
                       currentMapSourceMtimeMs, opts, refreshedOut, ss, cands);
}

QJsonObject query(const Index &idx, const QueryParams &params,
                  int refreshedFiles, const QString &cachePath,
                  const Options &opts) {
    const int n = (!params.symbol.isEmpty() ? 1 : 0)
                + (!params.lane.isEmpty()   ? 1 : 0)
                + (!params.filePath.isEmpty() ? 1 : 0)
                + (!params.topic.isEmpty() ? 1 : 0);
    if (n >= 2) {
        return mcp::refusal(QStringLiteral("bad_args"), QStringLiteral(
            "codebase_index: at most one of {symbol, lane, file_path, topic}"));
    }

    QJsonObject env;
    env[QStringLiteral("ok")]              = true;
    env[QStringLiteral("generated_at_ms")] = idx.generatedAtMs;
    env[QStringLiteral("file_count")]      = idx.files.size();
    env[QStringLiteral("refreshed_files")] = refreshedFiles;
    env[QStringLiteral("cache_path")]      = cachePath;
    env[QStringLiteral("files_truncated")] = idx.filesTruncated;
    bool symbolsTruncated = false;

    if (n == 0) {
        addSummary(env, idx, params, opts);
    } else if (!params.symbol.isEmpty()) {
        QJsonArray matches;
        for (const FileEntry &fe : idx.files)
            for (const Symbol &s : fe.symbols)
                if (s.name == params.symbol) {
                    QJsonObject m;
                    m[QStringLiteral("path")] = fe.path;
                    m[QStringLiteral("line")] = s.line;
                    m[QStringLiteral("kind")] = s.kind;
                    matches.append(m);
                }
        env[QStringLiteral("found")]   = !matches.isEmpty();
        env[QStringLiteral("matches")] = matches;
    } else if (!params.topic.isEmpty()) {
        addTopic(env, idx, params.topic, opts.maxTopicFiles);
    } else if (!params.lane.isEmpty()) {
        if (!idx.laneToFiles.contains(params.lane)) {
            QJsonArray names;
            for (auto it = idx.laneToFiles.cbegin(); it != idx.laneToFiles.cend(); ++it)
                names.append(it.key());
            env[QStringLiteral("found")] = false;
            env[QStringLiteral("lane")]  = params.lane;
            env[QStringLiteral("lanes")] = names;
        } else {
            env[QStringLiteral("found")] = true;
            env[QStringLiteral("lane")]  = params.lane;
            QJsonArray files;
            int emitted = 0;
            const FilesByPath byPath = filesByPath(idx);
            for (const auto elems = idx.laneToFiles.value(params.lane);
                 const QString &rel : elems) {
                const FileEntry *fe = byPath.value(rel);
                if (!fe) continue;
                QJsonArray syms;
                for (const Symbol &s : fe->symbols) {
                    if (emitted >= opts.maxQuerySymbols) { symbolsTruncated = true; break; }
                    syms.append(symbolJson(s));
                    ++emitted;
                }
                files.append(fileEntryJson(*fe, syms, byPath));
            }
            env[QStringLiteral("files")] = files;
        }
    } else {  // file_path
        const FilesByPath byPath = filesByPath(idx);
        const FileEntry *fe = byPath.value(params.filePath);
        env[QStringLiteral("found")] = fe != nullptr;
        if (fe) {
            QJsonObject entry = fileEntryJson(*fe, symbolsJson(fe->symbols), byPath);
            entry[QStringLiteral("lane")] = fe->lane;
            env[QStringLiteral("entry")] = entry;
        }
    }

    env[QStringLiteral("symbols_truncated")] = symbolsTruncated;
    return env;
}

QJsonObject toJson(const Index &idx) {
    QJsonObject o;
    o[QStringLiteral("version")]          = idx.version;
    o[QStringLiteral("root_canonical")]   = idx.rootCanonical;
    o[QStringLiteral("generated_at_ms")]  = idx.generatedAtMs;
    o[QStringLiteral("map_source_mtime_ms")] = idx.mapSourceMtimeMs;
    o[QStringLiteral("files_truncated")]  = idx.filesTruncated;
    QJsonArray files;
    for (const FileEntry &fe : idx.files) {
        QJsonObject f;
        f[QStringLiteral("path")]     = fe.path;
        f[QStringLiteral("language")] = fe.language;
        f[QStringLiteral("role")]     = fe.role;
        f[QStringLiteral("lane")]     = fe.lane;
        if (!fe.purpose.isEmpty()) f[QStringLiteral("purpose")] = fe.purpose;
        f[QStringLiteral("lines")]    = fe.lines;
        f[QStringLiteral("mtime_ms")] = fe.mtimeMs;
        f[QStringLiteral("symbols")]  = symbolsJson(fe.symbols);
        files.append(f);
    }
    o[QStringLiteral("files")] = files;
    return o;
}

Index fromJson(const QJsonObject &obj) {
    Index idx;
    idx.version          = obj.value(QStringLiteral("version")).toInt();
    idx.rootCanonical    = obj.value(QStringLiteral("root_canonical")).toString();
    idx.generatedAtMs    = static_cast<qint64>(
        obj.value(QStringLiteral("generated_at_ms")).toDouble());
    idx.mapSourceMtimeMs = static_cast<qint64>(
        obj.value(QStringLiteral("map_source_mtime_ms")).toDouble());
    idx.filesTruncated   = obj.value(QStringLiteral("files_truncated")).toBool();
    for (const auto elems = obj.value(QStringLiteral("files")).toArray();
         const QJsonValue &v : elems) {
        const QJsonObject f = v.toObject();
        FileEntry fe;
        fe.path     = f.value(QStringLiteral("path")).toString();
        fe.language = f.value(QStringLiteral("language")).toString();
        fe.role     = f.value(QStringLiteral("role")).toString();
        fe.lane     = f.value(QStringLiteral("lane")).toString();
        fe.purpose  = f.value(QStringLiteral("purpose")).toString();
        fe.lines    = f.value(QStringLiteral("lines")).toInt();
        fe.mtimeMs  = static_cast<qint64>(f.value(QStringLiteral("mtime_ms")).toDouble());
        for (const auto symbolArr = f.value(QStringLiteral("symbols")).toArray();
             const QJsonValue &sv : symbolArr) {
            const QJsonObject so = sv.toObject();
            Symbol s;
            s.name = so.value(QStringLiteral("name")).toString();
            s.line = so.value(QStringLiteral("line")).toInt();
            s.kind = so.value(QStringLiteral("kind")).toString();
            fe.symbols << s;
        }
        idx.files << fe;
    }
    rebuildLaneToFiles(idx);
    return idx;
}

QString cachePathFor(const QString &rootCanonical) {
    return IndexCache::pathFor(QStringLiteral("codebase-index"), rootCanonical);
}

QJsonObject serve(const QString &rootCanonical, qint64 nowMs,
                  const QueryParams &params, const Options &opts,
                  const QString &cachePathOverride) {
    const QString cachePath =
        cachePathOverride.isEmpty() ? cachePathFor(rootCanonical) : cachePathOverride;
    const qint64 curMapMtime = mapSourceMtimeMs(rootCanonical);

    int refreshed = 0;
    const Index idx = IndexCache::loadRefreshWrite(
        cachePath, rootCanonical, kIndexVersion, fromJson, toJson,
        [&](const Index &prev) -> std::optional<Index> {
            // ANTS-2198 — compute candidates() (loads .ants/project.json) + the
            // stale set ONCE and thread both into refreshWith, instead of
            // letting staleFiles + refresh each re-walk the tree.
            const QStringList cands = candidates(rootCanonical);
            const StaleSet ss =
                staleFilesWith(prev, rootCanonical, curMapMtime, cands);
            if (!ss.any()) return std::nullopt;
            return refreshWith(prev, rootCanonical, nowMs, curMapMtime, opts,
                               &refreshed, ss, cands);
        },
        [&] {
            Index built = build(rootCanonical, nowMs, opts);
            refreshed = built.files.size();
            return built;
        },
        "codebase_index");

    QJsonObject env = query(idx, params, refreshed, cachePath, opts);

    // ANTS-4419 — say WHY an empty index is empty. ANTS-2148 added the `empty`
    // boolean for exactly this reason ("a consuming session can't tell 'no
    // source admitted' from 'nothing here'") and stopped at a boolean, so a
    // caller still had nothing to act on. Reported by a Charls_Site session
    // that concluded "there is no code here" on a tree of ~1300 .html + 4 .py
    // files and fell back to grep — against the SessionStart hook's own advice
    // to query the index first.
    //
    // The condition is NOT the missing .git that report first proposed: the
    // same session's A/B test disproved it (the tree became a git repo, 1426
    // files tracked, and the index stayed empty). candidates() walks src/ +
    // tests/ unless .ants/project.json declares source_roots, so the real
    // condition is "the roots that were walked hold no indexable source".
    //
    // Reuses ANTS-2161's detector rather than adding a second layout analysis
    // — one owner for the question. Cost is bounded and paid only on the
    // already-empty path (the posture ANTS-3560's id-bearing scan takes), and
    // detect() short-circuits with no walk at all when the settings file
    // exists. Every field is a deterministic function of the tree, so
    // session_orient's 304 ETag stays stable (unlike generated_at_ms).
    //
    // Gated on query()'s own `empty` rather than on idx.files.isEmpty(), so
    // this fires exactly where ANTS-2148's flag does — the summary path — and
    // a symbol / lane / file_path response keeps its byte-identical shape.
    if (env.value(QStringLiteral("empty")).toBool()) {
        const ProjectSettings::Suggestion sug =
            ProjectSettings::detect(rootCanonical);
        // ORDER IS LOAD-BEARING. detect() does not walk when the settings file
        // is present, so totalSourceCount is 0 there BY CONSTRUCTION — testing
        // the count first would report a registered project as genuinely
        // empty, which is the same class of mistake as the missing-.git
        // diagnosis this item exists to correct.
        if (sug.present) {
            env[QStringLiteral("empty_reason")] =
                QStringLiteral("declared_roots_hold_no_source");
            env[QStringLiteral("empty_hint")] = QStringLiteral(
                "an .ants/project.json is present, but the source_roots it "
                "declares hold no indexable file. Check them against the "
                "tree with project_settings op:detect.");
        } else if (sug.totalSourceCount > 0) {
            env[QStringLiteral("empty_reason")] =
                QStringLiteral("project_not_registered");
            env[QStringLiteral("empty_hint")] = QStringLiteral(
                "this tree holds indexable source, but not under src/ or "
                "tests/, and no .ants/project.json says where it lives. Run "
                "project_settings op:detect then op:init to register it. The "
                "index is INAPPLICABLE here, not authoritative — do not read "
                "this as \"no code here\".");
        } else {
            env[QStringLiteral("empty_reason")] =
                QStringLiteral("no_indexable_source");
            env[QStringLiteral("empty_hint")] = QStringLiteral(
                "no file with an indexable suffix was found anywhere in this "
                "tree, so the empty index is accurate.");
        }
        // detect()'s own sentence, which carries the measured counts. Always
        // non-empty after a walk or a short-circuit (ANTS-3369), so a caller
        // gets the numbers without a second call.
        if (!sug.reason.isEmpty())
            env[QStringLiteral("empty_detail")] = sug.reason;
    }
    return env;
}

namespace {

constexpr int kRankCacheVersion = 2;

// Only trust explicitly paired landmarks. Unmarked braces need a C++ parser.
QList<QPair<int, int>> localRanges(const QString &text) {
    static const QRegularExpression marker(QStringLiteral(
        R"(^(?:(namespace\h*\{)|\}\h*//\h*namespace)\h*\r?$)"), QRegularExpression::MultilineOption);
    QList<QPair<int, int>> ranges;
    int start = 0, line = 1;
    qsizetype offset = 0;
    for (auto it = marker.globalMatch(text); it.hasNext();) {
        const auto match = it.next();
        line += QStringView(text).mid(offset, match.capturedStart() - offset).count('\n');
        offset = match.capturedStart();
        if (match.capturedStart(1) >= 0) start = line;
        else if (start) {
            ranges.append({start, line});
            start = 0;
        }
    }
    return ranges;
}

QJsonArray importStems(const QString &text, const QString &suffix) {
    static const QRegularExpression directive(QStringLiteral(
        R"rx(^\h*+(?:#\h*include\h*"([^"\r\n]+)"|(?:import|export)\b[^\r\n"']*["']([^"'\r\n]+))rx"
        R"rx(|(?:(?:(?:const|let|var)\h+[^\r\n;]*)?\brequire\h*\(\h*["']([^"'\r\n]+))|(?:from|import)\h+([\w.]+))rx"
        R"rx(|(?:pub\h+)?(?:use|mod)\h+([\w:]+)))rx"), QRegularExpression::MultilineOption);
    QJsonArray stems;
    for (auto it = directive.globalMatch(text); it.hasNext();) {
        const auto m = it.next();
        if (m.lastCapturedIndex() == 5) {
            for (const auto &part : m.captured(5).split("::", Qt::SkipEmptyParts)) stems.append(part);
        } else if (m.lastCapturedIndex() == 4) {
            stems.append(m.captured(4).section('.', -1));
        } else {
            stems.append(QFileInfo(m.captured(m.lastCapturedIndex())).completeBaseName());
        }
    }
    if (suffix == "go") {
        static const QRegularExpression block(R"(\bimport\s*\(([^)]*)\))");
        static const QRegularExpression path(R"go("([^"]+)")go");
        for (auto it = block.globalMatch(text); it.hasNext();)
            for (auto p = path.globalMatch(it.next().captured(1)); p.hasNext();)
                stems.append(p.next().captured(1).section('/', -1));
    }
    return stems;
}

QJsonObject scanRankFile(const QString &root, const QFileInfo &info) {
    QFile file(info.filePath());
    if (!PathValidation::openInsideProject(file, root, info.filePath())) return {};
    const auto bytes = file.read(CodeWalk::kMaxFileBytes + 1);
    if (bytes.size() > CodeWalk::kMaxFileBytes || bytes.contains('\0')) return {};

    const auto outline = FileOutline::compute(info.filePath(), FileOutline::Mode::Auto,
                                              false, FileOutline::kMaxSymbolsCap, false, 0, root);
    const auto suffix = info.suffix().toLower();
    const QString text = QString::fromUtf8(bytes);
    const auto ranges = (suffix == "cpp" || suffix == "cc" || suffix == "cxx")
        ? localRanges(text) : QList<QPair<int, int>>{};
    QJsonArray symbols;
    for (const auto value : outline["symbols"].toArray()) {
        const auto s = value.toObject();
        // The outliner also picks up forward declarations, conversions and streamed temporaries.
        static const QRegularExpression typeUse(QStringLiteral(
            R"(^(?:(?:struct|class)\s+\w+\s*;|operator\s+|\w+\s*<<))"));
        if (typeUse.match(s["signature"].toString()).hasMatch()) continue;
        const int line = s["line"].toInt();
        const bool local = std::any_of(ranges.begin(), ranges.end(), [line](const auto &range) {
            return range.first < line && line < range.second;
        });
        symbols.append(QJsonArray{s["name"], s["kind"], line, s["signature"], local});
    }

    const bool slash = FileOutline::isCFamilyExt(suffix) || FileOutline::isGenericExt(suffix)
                       || FileOutline::isGlslExt(suffix);
    QHash<QStringView, int> counts;
    for (qsizetype i = 0; i < text.size();) {
        const QChar c = text.at(i++);
        if ((!slash && c == '#') || (slash && c == '/' && i < text.size() && text[i] == '/')) {
            while (i < text.size() && text[i] != '\n') ++i;
            continue;
        }
        if (slash && c == '/' && i < text.size() && text[i] == '*') {
            const auto end = text.indexOf("*/", i + 1);
            if (end < 0) break;
            i = end + 2;
            continue;
        }
        if (c == '"' || c == '\'' || c == '`') {
            while (i < text.size() && text[i] != '\n') {
                const QChar next = text[i++];
                if (next == c) break;
                if (next == '\\') ++i;
            }
            continue;
        }
        if (c != '_' && !c.isLetter()) continue;
        const auto start = i - 1;
        while (i < text.size() && (text.at(i) == '_' || text.at(i).isLetterOrNumber())) ++i;
        // A short class name can qualify a longer method even though it has no weight itself.
        ++counts[QStringView(text).mid(start, i - start)];
    }
    // A declaration and its implementation should not vote for each other just by existing.
    for (const auto value : symbols) {
        const auto name = SymbolRank::identifier(value.toArray().at(0).toString());
        auto it = counts.find(QStringView(name));
        if (it != counts.end() && --it.value() == 0) counts.erase(it);
    }
    QJsonArray uses;
    for (auto it = counts.cbegin(); it != counts.cend(); ++it) {
        uses.append(it.key().toString());
        uses.append(it.value());
    }
    return {{"symbols", symbols}, {"uses", uses}, {"imports", importStems(text, suffix)}};
}

QVector<SymbolRank::File> rankFiles(const QString &root, const QSet<QString> &changed,
                                    const QString &path, bool &capped) {
    constexpr qint64 kMaxSourceBytes = 64 * 1024 * 1024; // Bound the in-memory graph before serialization.
    const auto tests = ProjectSettings::load(root).testRoots.value_or(QStringList());
    const auto cache = QFileInfo(path).size() <= kMaxCacheBytes ? IndexCache::read(path) : QJsonObject();
    const auto entries = cache["root"] == root && cache["version"].toInt() == kRankCacheVersion
        ? cache["files"].toObject() : QJsonObject();
    QJsonObject updated;
    bool dirty = false;
    QVector<SymbolRank::File> files;
    qint64 size = 0;
    for (const QString &rel : candidates(root)) {
        if (!changed.contains(rel) && CodeWalk::isTestPath(rel, tests)) continue;
        const QFileInfo info(QDir(root).filePath(rel));
        if (!info.isFile() || info.size() > CodeWalk::kMaxFileBytes) continue;
        if (files.size() == kMaxIndexFiles || size + info.size() > kMaxSourceBytes) {
            capped = true;
            break;
        }
        const auto time = info.lastModified().toMSecsSinceEpoch();
        auto row = entries[rel].toObject();
        if (row.value("time").toInteger(-1) != time || row.value("size").toInteger(-1) != info.size()) {
            row = scanRankFile(root, info);
            row["time"] = time;
            row["size"] = info.size();
            dirty = true;
        }
        updated[rel] = row;
        SymbolRank::File file;
        file.path = rel;
        for (const auto value : row.value("imports").toArray()) file.imports.insert(value.toString());
        for (const auto value : row.value("symbols").toArray()) {
            const auto s = value.toArray();
            file.symbols.append(SymbolRank::Symbol{s.at(0).toString(), s.at(1).toString(),
                                                  s.at(2).toInt(), s.at(3).toString(), s.at(4).toBool()});
        }
        const auto uses = row.value("uses").toArray();
        file.uses.reserve(uses.size() / 2);
        for (int i = 0; i + 1 < uses.size(); i += 2)
            file.uses.insert(uses[i].toString(), uses[i + 1].toInt());
        files.append(std::move(file));
        size += info.size();
    }
    if ((dirty || entries.size() != updated.size()) && ensurePrivateDir(QFileInfo(path).absolutePath())) {
        const QJsonObject obj{{"version", kRankCacheVersion}, {"root", root}, {"files", updated}};
        const auto data = QJsonDocument(obj).toJson(QJsonDocument::Compact);
        if (data.size() <= kMaxCacheBytes)
            (void)writeFileAtomicOwnerOnly(path, path + ".tmp", data, "codebase_index", TempPerms::Refuse);
    }
    return files;
}

QString safeText(const QString &input) {
    QString text = SecretRedact::scrub(input).text;
    for (QChar &c : text)
        if (c.category() == QChar::Other_Control) c = '?';
    return text;
}

QJsonObject packRanked(const SymbolRank::Result &result, int budget) {
    QJsonArray files;
    QHash<QString, int> positions;
    int used = 2; // []
    bool truncated = false;
    for (const auto &item : result.symbols) {
        const auto &s = item.symbol;
        const QJsonObject symbol{{"name", safeText(s.name)}, {"kind", safeText(s.kind)},
                                 {"line", s.line}, {"signature", safeText(s.signature).left(160)}};
        const int pos = positions.value(item.path, -1);
        QJsonObject group;
        int cost;
        if (pos < 0) {
            group = {{"path", safeText(item.path)}, {"symbols", QJsonArray{symbol}}};
            cost = QJsonDocument(group).toJson(QJsonDocument::Compact).size() + !files.isEmpty();
        } else {
            cost = QJsonDocument(symbol).toJson(QJsonDocument::Compact).size() + 1;
        }
        if (used + cost > budget) {
            truncated = true;
            break;
        }
        used += cost;
        if (pos < 0) {
            positions.insert(item.path, files.size());
            files.append(group);
        } else {
            group = files.at(pos).toObject();
            auto symbols = group["symbols"].toArray();
            symbols.append(symbol);
            group["symbols"] = symbols;
            files[pos] = group;
        }
    }
    return {{"ok", true}, {"mode", "ranked"}, {"files", files}, {"budget_bytes", budget},
            {"used_bytes", used}, {"truncated", truncated}, {"omitted_symbols", result.omitted}};
}

} // namespace

QJsonObject ranked(const QString &root, const QJsonObject &args, const QString &cachePathOverride) {
    for (const auto key : {"symbol", "lane", "topic", "file_path", "path", "lane_files"})
        if (args.contains(key))
            return mcp::refusal("bad_args", "codebase_index: use ranked without selectors or lane_files");
    if (args["mode"] != "ranked")
        return mcp::refusal("bad_args", "codebase_index: use mode ranked with focus or budget_bytes");
    const auto requested = args.value("budget_bytes");
    const double budget = requested.toDouble(4096);
    if ((!requested.isUndefined() && !requested.isDouble()) || std::floor(budget) != budget)
        return mcp::refusal("bad_args", "codebase_index: budget_bytes must be an integer");

    QString source = "focus";
    QSet<QString> changed;
    if (args.contains("focus")) {
        const auto focus = args["focus"].toArray();
        if (!args["focus"].isArray() || focus.size() > kMaxIndexFiles)
            return mcp::refusal("bad_args", "codebase_index: focus must be an array of up to 5000 paths");
        for (const auto value : focus) {
            const QString path = value.toString();
            if (path.isEmpty() || path.size() > 4096)
                return mcp::refusal("bad_args", "codebase_index: give a nonempty focus path up to 4096 characters");
            const auto check = PathValidation::validatePath(path, root, "codebase_index", "focus");
            if (check.bad) return mcp::refusal("bad_path", "codebase_index: use focus paths inside the project");
            const QDir project(root);
            const QString rel = project.relativeFilePath(check.resolved.isEmpty()
                ? QDir::cleanPath(project.absoluteFilePath(path)) : check.resolved);
            if (rel.startsWith("../") || rel == "..")
                return mcp::refusal("bad_path", "codebase_index: use focus paths inside the project");
            changed.insert(rel);
        }
    } else {
        source = "git";
        for (const auto &argv : {QStringList{"diff", "--name-only", "--relative", "-z", "HEAD", "--"},
                                 QStringList{"ls-files", "--others", "--exclude-standard", "-z"}}) {
            const auto git = GitWrap::run(root, argv);
            if (git.timedOut || git.crashed || git.stdoutTruncated)
                return mcp::refusal("git_failed", "codebase_index: could not read all Git changes. Supply focus paths.");
            if (!git.started || git.exitCode != 0) {
                source = "no_git";
                changed.clear();
                break;
            }
            for (const auto &path : git.stdoutBytes.split('\0'))
                if (!path.isEmpty()) changed.insert(QString::fromUtf8(path));
        }
    }

    const QString cache = cachePathOverride.isEmpty() ? cachePathFor(root) + ".ranked" : cachePathOverride;
    bool capped = false;
    const auto result = SymbolRank::rank(rankFiles(root, changed, cache, capped), changed);
    auto reply = packRanked(result, int(std::clamp(budget, 1024.0, 32768.0)));
    if (!changed.isEmpty() && !result.seeds)
        reply["hint"] = "None of the changed files is in the code index, so this ranks the whole project.";
    if (capped) reply["files_truncated"] = true;
    auto paths = changed.values();
    paths.sort();
    QJsonArray listed;
    for (const QString &path : paths.mid(0, 20)) listed.append(safeText(path));
    reply["changed_files"] = listed;
    reply["changed_count"] = paths.size();
    reply["change_source"] = source;
    return reply;
}

}  // namespace CodebaseIndex
