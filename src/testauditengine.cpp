// ANTS-1397 v1 — test_audit_* trio engine.
// See header for v1 scope + deferred items.

#include "testauditengine.h"
#include "auditcachedir.h"
#include "markdownscan.h"   // ANTS-4404 — shared CommonMark fence rules

#include "falseposledger.h"
#include "pathvalidation.h"
#include "projectsettings.h"   // ANTS-3708 — declared test_roots override
#include "roadmapfoldin.h"
#include "prunedwalk.h"      // ANTS-5062 — never descend an excluded directory

#include <QMap>

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMutex>
#include <QMutexLocker>
#include <QRegularExpression>
#include <QSet>
#include <QStringList>
#include <QTextStream>

#include <algorithm>

namespace TestAuditEngine {

namespace {

// ────────────────────────── INV-6 (canonical dimension list) ──
const QStringList &g_kDimensions() {
    static const QStringList v = {
        QStringLiteral("performance"),
        QStringLiteral("flakiness"),
        QStringLiteral("duplication"),
        QStringLiteral("isolation"),
        QStringLiteral("determinism"),
        QStringLiteral("accuracy"),
        QStringLiteral("security"),
        QStringLiteral("verbosity"),
        QStringLiteral("naming"),
        QStringLiteral("coverage_gaps"),
        QStringLiteral("splitting"),
        QStringLiteral("fixtures"),
        QStringLiteral("assertions"),
        QStringLiteral("hardcoded_data"),
        QStringLiteral("setup_teardown"),
        QStringLiteral("parametrisation"),
        QStringLiteral("error_handling"),
        QStringLiteral("doc_strings"),
    };
    return v;
}

// ANTS-4111 — the five TEST-STYLE dimensions. /test-audit cut them on
// 2026-07-30 ("they generate findings on every run, they crowd out the validity
// findings in the triage, and this is one of the more expensive reviews to
// run") and its SKILL.md has said test style is out of scope ever since — but
// dimensions_active kept returning every dimension, and the fast path tells a caller to
// seed subagents from that field. Following the verb therefore briefed
// reviewers on exactly what the skill removed, and the skill had grown a
// workaround telling sessions to intersect the envelope with its own list.
// They stay in kDimensions(), so an explicit dimensions:"csv:naming" is still
// accepted — what changes is only what "auto" means.
const QStringList &g_kStyleDimensions() {
    static const QStringList v = {
        QStringLiteral("verbosity"),
        QStringLiteral("naming"),
        QStringLiteral("splitting"),
        QStringLiteral("parametrisation"),
        QStringLiteral("doc_strings"),
    };
    return v;
}

// ANTS-7305 — review-tests retired duplication (its dimension 10) and
// coverage_gaps (its dimension 3) on 2026-08-12: neither asks whether a test is
// valid or whether running it hurts. Accepted by name, like the style five,
// but never briefed by default.
const QStringList &g_kRetiredDimensions() {
    static const QStringList v = {
        QStringLiteral("duplication"),
        QStringLiteral("coverage_gaps"),
    };
    return v;
}

const QStringList &g_kDefaultDimensions() {
    static const QStringList v = []{
        QStringList out;
        for (const QString &d : g_kDimensions())
            if (!g_kStyleDimensions().contains(d)
                && !g_kRetiredDimensions().contains(d)) out.append(d);
        return out;
    }();
    return v;
}

// ────────────────────────── INV-7 (pre-pass cap) ──
constexpr int kPrePassPerChunkCap = 20;
// ────────────────────────── INV-15 (mtime recheck rate limit) ──
constexpr qint64 kMtimeRecheckRateLimitMs = 5'000;
// ────────────────────────── Partition cache LRU ──
constexpr int kPartitionCacheCap = 16;
// (Pagination soft cap is enforced caller-side via offset/limit
// — v1 trusts the caller to page; v2 measures the rendered
// envelope size like AuditRunner's INV-13 cascade does.)

// ────────────────────────── Framework probes ──
struct FrameworkProbe {
    QString     name;
    QStringList signalFiles;       // any present → matched
    QStringList testGlobs;
};

const QVector<FrameworkProbe> &g_kFrameworks() {
    // ANTS-2047 — JS/TS test globs shared by vitest + jest. The `x`
    // extensions (.jsx/.tsx) are load-bearing: React/Preact/Solid suites
    // are overwhelmingly `*.test.tsx`, and omitting them silently hid 83%
    // of a real frontend suite (45 of 54 files) from the partition with no
    // warning. Both runners share the same glob shape.
    static const QStringList kJsTsTestGlobs = {
        QStringLiteral("**/*.spec.js"),  QStringLiteral("**/*.test.js"),
        QStringLiteral("**/*.spec.jsx"), QStringLiteral("**/*.test.jsx"),
        QStringLiteral("**/*.spec.ts"),  QStringLiteral("**/*.test.ts"),
        QStringLiteral("**/*.spec.tsx"), QStringLiteral("**/*.test.tsx"),
    };
    static const QVector<FrameworkProbe> v = {
        // Looser than TestRunners::pytestConfigMarker on purpose: this asks
        // whether the project looks like Python tests (any pyproject.toml,
        // setup.py or tox.ini), not whether pytest is configured.
        // test_polyglot_and_strip pins that.
        {QStringLiteral("pytest"),
         {QStringLiteral("pyproject.toml"), QStringLiteral("pytest.ini"),
          QStringLiteral("setup.py"), QStringLiteral("tox.ini")},
         // ANTS-7830 — a tests/ dir at any depth, as analysis/mapcheck/tests.
         {QStringLiteral("**/tests/**/*.py"), QStringLiteral("test_*.py"),
          QStringLiteral("*_test.py")}},
        // ANTS-2047 — probe vitest BEFORE jest: a vitest project also ships
        // package.json (jest's signal), so without an earlier explicit
        // `vitest.config.*` probe it was mislabelled `jest`. Both route to
        // the same JS/TS globs, so detection accuracy is the only delta.
        {QStringLiteral("vitest"),
         {QStringLiteral("vitest.config.ts"),  QStringLiteral("vitest.config.js"),
          QStringLiteral("vitest.config.mjs"), QStringLiteral("vitest.config.mts"),
          QStringLiteral("vitest.config.cjs")},
         kJsTsTestGlobs},
        {QStringLiteral("jest"),
         {QStringLiteral("package.json"), QStringLiteral("jest.config.js"),
          QStringLiteral("jest.config.ts")},
         kJsTsTestGlobs},
        // ANTS-1624 — libcheck C-unit detection. Probe before ctest so a
        // project that ships both CMake (main build) and Makefile.test
        // (libcheck suite) gets routed to libcheck and its .c globs
        // rather than ctest's .cpp-only globs.
        {QStringLiteral("libcheck"),
         {QStringLiteral("Makefile.test")},
         {QStringLiteral("tests/**/test_*.c"),
          QStringLiteral("**/test_*.c"),
          QStringLiteral("**/tst_*.c")}},
        {QStringLiteral("ctest"),
         {QStringLiteral("CMakeLists.txt")},
         // ANTS-7305 — add_test registers scripts too.
         {QStringLiteral("tests/**/*.cpp"), QStringLiteral("test_*.cpp"),
          QStringLiteral("tests/**/test_*.sh"), QStringLiteral("tests/**/*_test.sh"),
          QStringLiteral("tests/**/test_*.py"), QStringLiteral("tests/**/*_test.py")}},
        {QStringLiteral("cargo"),
         {QStringLiteral("Cargo.toml")},
         {QStringLiteral("tests/**/*.rs")}},
        {QStringLiteral("go"),
         {QStringLiteral("go.mod")},
         {QStringLiteral("**/*_test.go")}},
    };
    return v;
}

// ────────────────────────── Pre-pass pattern set ──
// PrePattern is the public TestAuditEngine::PrePassPattern (exposed for
// the ANTS-1450 drift-guard); aliased here to keep the table literal
// terse.
using PrePattern = PrePassPattern;

const QVector<PrePattern> &g_kPrePatterns() {
    // Pattern set widened ANTS-1616 — v1 was Python-centric and missed
    // every real C/C++/Qt test smell in this codebase (zero-hit rate
    // across 19 chunks reported in 2026-05-18 cross-session reports).
    // v2 ships JSON resource (see Source: in ANTS-1616 follow-up); the
    // built-in set below stays language-broad so the orchestrator's
    // pre_pass_chunk_ids[] optimisation actually fires on mixed
    // codebases.
    static const QVector<PrePattern> v = {
        // ── Python (v1 originals) ──
        {QStringLiteral("sleep_call"),     QStringLiteral("flakiness"),
            QStringLiteral("\\btime\\.sleep\\(")},
        {QStringLiteral("datetime_now"),   QStringLiteral("determinism"),
            QStringLiteral("\\bdatetime\\.now\\(")},
        {QStringLiteral("hardcoded_password"), QStringLiteral("security"),
            QStringLiteral("\\bpassword\\s*=\\s*[\"']")},
        {QStringLiteral("hardcoded_api_key"),  QStringLiteral("security"),
            QStringLiteral("\\bapi_key\\s*=\\s*[\"']")},
        {QStringLiteral("real_network"),       QStringLiteral("isolation"),
            QStringLiteral("\\b(requests|urlopen|fetch)\\(['\"]?https?://")},
        // ── C/C++ sleep + threading ──
        {QStringLiteral("cpp_sleep_for"),       QStringLiteral("flakiness"),
            QStringLiteral("\\bstd::this_thread::sleep_for\\b")},
        {QStringLiteral("qt_msleep"),           QStringLiteral("flakiness"),
            QStringLiteral("\\bQThread::(?:msleep|sleep|usleep)\\(")},
        {QStringLiteral("posix_sleep"),         QStringLiteral("flakiness"),
            QStringLiteral("\\b(?:usleep|nanosleep|sleep)\\(")},
        // ── C/C++ exit/abort in tests ──
        {QStringLiteral("cpp_exit"),            QStringLiteral("error_handling"),
            QStringLiteral("\\b(?:std::exit|::exit|exit|abort|std::abort)\\("),
            QStringLiteral("cpp")},   // ANTS-4112
        // ── stderr noise / FAIL-prints ──
        {QStringLiteral("stderr_fail_print"),   QStringLiteral("verbosity"),
            QStringLiteral("(?:std::fprintf|fprintf)\\s*\\(\\s*stderr\\b")},
        {QStringLiteral("cpp_cerr"),            QStringLiteral("verbosity"),
            QStringLiteral("\\bstd::cerr\\s*<<")},
        // ── Env-mutation without restore (isolation breach) ──
        {QStringLiteral("qputenv_call"),        QStringLiteral("isolation"),
            QStringLiteral("\\bqputenv\\s*\\(")},
        // ANTS-6901 — pytest's monkeypatch.setenv undoes itself at teardown.
        {QStringLiteral("setenv_call"),         QStringLiteral("isolation"),
            QStringLiteral("(?<!monkeypatch\\.)\\b(?:setenv|putenv|_putenv)\\s*\\(")},
        // ── External process / shell-out from tests ──
        {QStringLiteral("system_shell_out"),    QStringLiteral("isolation"),
            QStringLiteral("\\b(?:std::system|::system|system|popen)\\s*\\("),
            QStringLiteral("cpp")},   // ANTS-4112
        // ── Non-deterministic seed ──
        {QStringLiteral("cpp_rand"),            QStringLiteral("determinism"),
            QStringLiteral("\\b(?:std::rand|qrand|rand)\\s*\\(\\s*\\)")},
        {QStringLiteral("cpp_srand"),           QStringLiteral("determinism"),
            QStringLiteral("\\b(?:std::srand|srand)\\s*\\(")},
        // ── Always-true assertion smell ──
        {QStringLiteral("tautological_expect"), QStringLiteral("assertions"),
            QStringLiteral("\\b(?:EXPECT_TRUE|ASSERT_TRUE|expect)\\s*\\(\\s*(?:true|1)\\s*\\)")},
    };
    return v;
}

// ────────────────────────── Partition LRU cache ──
QHash<QString, PartitionResult> g_partitionCache;
QStringList                     g_partitionCacheLru;
QMutex                          g_partitionCacheMutex;
QHash<QString, qint64>          g_lastMtimeRecheckByToken;
QMutex                          g_recheckMutex;

// ANTS-5126 — `keepExisting` seeds the cache without displacing what is
// already there. A pre-pass-free partition still has to populate the cache,
// because synthesis looks the partition up by token and the dialog's panel
// refresh is what seeds it on open. But it must never overwrite an entry
// that carries pre-pass findings: test_audit_brief serves those out of this
// cache, and replacing a full entry with a lean one empties every brief.
void cachePartition(const PartitionResult &p, bool keepExisting = false) {
    QMutexLocker lk(&g_partitionCacheMutex);
    if (keepExisting && g_partitionCache.contains(p.partitionToken))
        return;
    if (g_partitionCache.contains(p.partitionToken)) {
        g_partitionCacheLru.removeAll(p.partitionToken);
    }
    g_partitionCache.insert(p.partitionToken, p);
    g_partitionCacheLru.append(p.partitionToken);
    while (g_partitionCacheLru.size() > kPartitionCacheCap) {
        const QString evict = g_partitionCacheLru.takeFirst();
        g_partitionCache.remove(evict);
        // ANTS-6526 — its recheck stamp goes with it. Lock order: the cache
        // mutex, then this one; nothing takes them the other way round.
        QMutexLocker rk(&g_recheckMutex);
        g_lastMtimeRecheckByToken.remove(evict);
    }
}

// ────────────────────────── Helpers ──
QString detectFramework(const QString &probeRoot,
                        QStringList *globsOut) {
    for (const auto &fw : g_kFrameworks()) {
        for (const QString &signal : fw.signalFiles) {
            if (QFileInfo::exists(probeRoot + QLatin1Char('/') + signal)) {
                if (globsOut) *globsOut = fw.testGlobs;
                return fw.name;
            }
        }
    }
    return QString();
}

// ANTS-1623 — list every framework whose signal file exists at
// `probeRoot`, in probe-table order. Used by the polyglot path to
// fill `additional_frameworks[]` so callers see all signals at once.
QStringList detectAllFrameworks(const QString &probeRoot) {
    QStringList out;
    for (const auto &fw : g_kFrameworks()) {
        for (const QString &signal : fw.signalFiles) {
            if (QFileInfo::exists(probeRoot + QLatin1Char('/') + signal)) {
                out.append(fw.name);
                break;
            }
        }
    }
    return out;
}

// ANTS-1623 — extract `<sub>` from a `path:<sub>` scope, with
// trailing-slash normalisation. Returns empty for non-path scopes.
QString scopeSubdir(const QString &scope) {
    if (!scope.startsWith(QLatin1String("path:"))) return QString();
    QString s = scope.mid(5);
    while (s.endsWith(QLatin1Char('/'))) s.chop(1);
    return s;
}

// ANTS-3708 — every signal file the framework probe looks for, deduped
// in probe-table order. Named in the `no_tests_found` refusal so the
// caller learns what was actually looked for rather than only that it
// failed (same shape as ANTS-3706's parse-failure reasons).
QString probedSignalFiles() {
    QStringList out;
    for (const auto &fw : g_kFrameworks())
        for (const QString &signal : fw.signalFiles)
            if (!out.contains(signal)) out << signal;
    return out.join(QStringLiteral(", "));
}

// ANTS-3708 — walk globs derived from `.ants/project.json` test_roots.
// A declared root is the human answering the question the sniff is
// guessing at, so it outranks a failed sniff: hand-rolled harnesses (a
// plain main() returning non-zero) ship no signal file and are the
// least sniffable thing there is. Globs are expressed relative to the
// root walkTestFiles will use for this scope — the project root, or the
// `path:` subdir — so a declared root outside a `path:` scope drops out.
// Empty when nothing is declared or no declared dir exists.
QStringList declaredTestGlobs(const QString &canon, const QString &scope) {
    const ProjectSettings::Settings s = ProjectSettings::load(canon);
    if (!s.testRoots) return {};
    // Source extensions only — a declared root may also hold fixtures,
    // golden files and READMEs, which are not test sources.
    static const QStringList kExts = {
        QStringLiteral("c"),   QStringLiteral("cc"),  QStringLiteral("cpp"),
        QStringLiteral("cxx"), QStringLiteral("py"),  QStringLiteral("rs"),
        QStringLiteral("go"),  QStringLiteral("js"),  QStringLiteral("jsx"),
        QStringLiteral("ts"),  QStringLiteral("tsx"), QStringLiteral("lua"),
        QStringLiteral("sh"),
    };
    const QString sub = scopeSubdir(scope);
    QStringList out;
    for (const QString &root : *s.testRoots) {
        const QString rel = QDir::cleanPath(root);
        if (!QFileInfo(canon + QLatin1Char('/') + rel).isDir()) continue;
        QString relToScope = rel;
        if (!sub.isEmpty()) {
            const QString subClean = QDir::cleanPath(sub);
            if (rel == subClean) {
                relToScope.clear();
            } else if (rel.startsWith(subClean + QLatin1Char('/'))) {
                relToScope = rel.mid(subClean.size() + 1);
            } else {
                continue;   // declared root sits outside the scoped subtree
            }
        }
        const QString prefix = relToScope.isEmpty()
            ? QString() : relToScope + QLatin1Char('/');
        for (const QString &ext : kExts)
            out << prefix + QStringLiteral("**/*.") + ext;
    }
    return out;
}

// ANTS-1455 — manual glob→regex conversion. Qt's
// QRegularExpression::wildcardToRegularExpression doesn't implement
// globstar (`**`); `tests/**/*.py` would not match `tests/test_a.py`
// directly. This helper handles:
//   `**/` → `(?:[^/]+/)*` (zero-or-more directory segments)
//   `**`  (no trailing `/`) → `.*`
//   `*`   → `[^/]*`
//   `?`   → `[^/]`
//   `[…]` / `[a-z]` → passed through to QRegularExpression natively
//   Other regex metachars → QRegularExpression::escape'd
QRegularExpression globToRegex(const QString &glob) {
    QString rx;
    rx.reserve(glob.size() * 2 + 4);
    rx += QStringLiteral("\\A");
    int i = 0;
    const int n = glob.size();
    while (i < n) {
        const QChar c = glob.at(i);
        if (c == QLatin1Char('*')) {
            const bool doubled = (i + 1 < n
                && glob.at(i + 1) == QLatin1Char('*'));
            if (doubled) {
                const bool trailingSlash = (i + 2 < n
                    && glob.at(i + 2) == QLatin1Char('/'));
                if (trailingSlash) {
                    rx += QStringLiteral("(?:[^/]+/)*");
                    i += 3;
                } else {
                    rx += QStringLiteral(".*");
                    i += 2;
                }
            } else {
                rx += QStringLiteral("[^/]*");
                i += 1;
            }
        } else if (c == QLatin1Char('?')) {
            rx += QStringLiteral("[^/]");
            i += 1;
        } else if (c == QLatin1Char('[')) {
            // Pass character class through verbatim until the
            // matching ']' (Qt's regex engine understands these).
            const int close = glob.indexOf(QLatin1Char(']'), i + 1);
            if (close < 0) {
                // No close — treat as literal '['.
                rx += QRegularExpression::escape(QString(c));
                i += 1;
            } else {
                rx += glob.mid(i, close - i + 1);
                i = close + 1;
            }
        } else if (c == QLatin1Char('/')) {
            rx += QLatin1Char('/');
            i += 1;
        } else {
            rx += QRegularExpression::escape(QString(c));
            i += 1;
        }
    }
    rx += QStringLiteral("\\z");
    return QRegularExpression(rx);
}

// ANTS-1455 — derive the leading path prefix from a glob, up to the
// first `**` or the last `/` if no `**`. Returns empty for globs
// without a path component (`test_*.py`, `*_test.py`, `**/test.py`).
QString globPathPrefix(const QString &glob) {
    const int starStar = glob.indexOf(QStringLiteral("**"));
    if (starStar > 0) {
        // Trim to last `/` at-or-before starStar so we don't
        // include a partial segment.
        const QString head = glob.left(starStar);
        const int lastSlash = head.lastIndexOf(QLatin1Char('/'));
        return lastSlash >= 0 ? head.left(lastSlash + 1) : QString();
    }
    if (starStar == 0) return QString();  // leading `**/`
    const int lastSlash = glob.lastIndexOf(QLatin1Char('/'));
    if (lastSlash < 0) return QString();  // no `/`
    return glob.left(lastSlash + 1);
}

// ANTS-1451: single source of truth for build-tree + tooling exclusions,
// used by walkTestFiles and by partition's framework probe. `path` is
// "/"-led, so a whole directory name between slashes is what matches.
// ANTS-6544 — build trees by name only (`build`, `build-*`, `cmake-build-*`):
// `buildtools/` or `builders/` is source and holds real tests.
bool pathIsExcluded(const QString &path) {
    static const QRegularExpression excludeRx(QStringLiteral(
        "/(node_modules|\\.venv|__pycache__|build|build-[^/]*|cmake-build-[^/]*"
        "|dist|_deps|venv|site-packages"   // ANTS-7830 — vendored Python
        "|CMakeFiles|autogen)/"));
    return excludeRx.match(path).hasMatch();
}

// Walk the project tree honouring the test_globs.
QStringList walkTestFiles(const QString &projectRoot,
                          const QStringList &testGlobs,
                          const QString &scope) {
    QStringList result;
    QString scopeRoot = projectRoot;
    if (scope.startsWith(QLatin1String("path:"))) {
        const QString sub = scope.mid(5);
        scopeRoot = projectRoot + QLatin1Char('/') + sub;
    } else if (scope.startsWith(QLatin1String("files:"))) {
        // Each comma-separated path — validate each + emit.
        const QStringList parts = scope.mid(6).split(QLatin1Char(','));
        for (const QString &p : parts) {
            const QString t = p.trimmed();
            if (t.isEmpty() || t.contains(QLatin1Char('\\'))) continue;
            const QString full = projectRoot + QLatin1Char('/') + t;
            if (QFileInfo::exists(full)) result.append(full);
        }
        return result;
    }

    // ANTS-1455: path-prefix optimisation + full-glob re-filter.
    // ANTS-5062 — one walk per distinct walk root, testing every glob that
    // roots there, and an excluded directory is never descended into. The
    // exclusion is matched against the path RELATIVE to scopeRoot, so a
    // project that itself sits under a directory named build keeps its files.
    struct GlobMatcher {
        bool               hasSlash;
        QRegularExpression rx;
    };
    QMap<QString, QList<GlobMatcher>> byWalkRoot;
    for (const QString &glob : testGlobs) {
        if (glob.isEmpty()) continue;
        const QString prefix = globPathPrefix(glob);
        const QString walkRoot = prefix.isEmpty()
            ? scopeRoot
            : QDir::cleanPath(scopeRoot + QLatin1Char('/') + prefix);
        if (!QFileInfo(walkRoot).isDir()) continue;
        byWalkRoot[walkRoot].append({glob.contains(QLatin1Char('/')), globToRegex(glob)});
    }
    QSet<QString> seen;
    for (auto w = byWalkRoot.constBegin(); w != byWalkRoot.constEnd(); ++w) {
        PrunedWalk::walkFiles(w.key(), isExcludedDir, [&](const QString &p) {
            if (seen.contains(p)) return true;
            // "/<path under scopeRoot>", or empty when p is not under it.
            const QString rel = p.startsWith(scopeRoot + QLatin1Char('/'))
                ? p.mid(scopeRoot.size()) : QString();
            if (pathIsExcluded(rel)) return true;
            for (const GlobMatcher &g : w.value()) {
                // For bare-basename globs (no `/`), match against the
                // candidate's basename. For path-bearing globs, match
                // against the candidate-relative path under scopeRoot.
                if (g.hasSlash && rel.isEmpty()) continue;
                const QString target = g.hasSlash ? rel.mid(1) : QFileInfo(p).fileName();
                if (g.rx.match(target).hasMatch()) {
                    seen.insert(p);
                    result.append(p);
                    break;
                }
            }
            return true;
        });
    }
    std::sort(result.begin(), result.end());
    return result;
}

qint64 walkMaxMtime(const QStringList &files) {
    qint64 maxMs = 0;
    for (const QString &f : files) {
        const qint64 ms = QFileInfo(f).lastModified().toMSecsSinceEpoch();
        if (ms > maxMs) maxMs = ms;
    }
    return maxMs;
}

QString computeToken(const QString &callerCwd, const QString &scope,
                     const QStringList &dimensions, qint64 maxMtime,
                     const QStringList &files, int chunkSize, qint64 byteBudget) {
    // qHash combine; format as 8 hex chars. The file list is part of the key:
    // deleting a test file, or adding one older than the newest, leaves the
    // max mtime unchanged, and a pre-pass-free partition (keepExisting) would
    // then keep serving briefs from the cached entry for the old file set.
    // ANTS-7814 — so is the packing: another chunk_size or byte budget gives
    // other chunk ids, and caching it under the same token replaced the chunk
    // set a holder of that token still briefs from.
    QStringList sorted = dimensions;
    sorted.sort();
    QStringList sortedFiles = files;
    sortedFiles.sort();
    const uint h = qHash(callerCwd)
                 ^ qHash(scope)
                 ^ qHash(sorted.join(QLatin1Char(',')))
                 ^ qHash(QString::number(maxMtime))
                 ^ qHash(sortedFiles.join(QLatin1Char('\n')))
                 ^ qHash(QStringLiteral("%1/%2").arg(chunkSize).arg(byteBudget));
    return QStringLiteral("%1").arg(h, 8, 16, QLatin1Char('0'));
}

QStringList resolveDimensions(const QString &arg) {
    if (arg.isEmpty() || arg == QLatin1String("auto"))
        return g_kDefaultDimensions();   // ANTS-4111 — style dimensions opt-in
    if (arg.startsWith(QLatin1String("csv:"))) {
        return arg.mid(4).split(QLatin1Char(','),
                                Qt::SkipEmptyParts);
    }
    return {};  // unknown shape
}

bool isCxxPath(const QString &path) {
    static const QStringList kExt = {
        QStringLiteral(".cpp"), QStringLiteral(".cxx"),
        QStringLiteral(".cc"),  QStringLiteral(".c"),
        QStringLiteral(".h"),   QStringLiteral(".hpp"),
        QStringLiteral(".hh"),  QStringLiteral(".hxx"),
        QStringLiteral(".ipp"), QStringLiteral(".tcc"),
    };
    for (const QString &e : kExt) {
        if (path.endsWith(e, Qt::CaseInsensitive)) return true;
    }
    return false;
}

bool isPyPath(const QString &path) {
    return path.endsWith(QStringLiteral(".py"), Qt::CaseInsensitive);
}

// Skip past Python string-prefix letters (r, b, u, f, rb, br, fr, rf
// and case-variants) immediately preceding a quote. Returns the index
// of the opening quote, or -1 if `i` is not a prefix start.
int matchPyStringPrefix(const QString &src, int i) {
    int n = src.size();
    int j = i;
    int letters = 0;
    while (j < n && letters < 2) {
        const QChar c = src[j];
        const QChar lc = c.toLower();
        if (lc == QLatin1Char('r') || lc == QLatin1Char('b') ||
            lc == QLatin1Char('u') || lc == QLatin1Char('f')) {
            ++j;
            ++letters;
        } else {
            break;
        }
    }
    if (letters == 0) return -1;
    if (j < n && (src[j] == QLatin1Char('"') ||
                  src[j] == QLatin1Char('\''))) {
        return j;
    }
    return -1;
}

// Word-boundary check — the char before `i` must not be a Python
// identifier char, otherwise `bar()` would look like a `b`-prefixed
// string when followed by `"` later. Cheap one-char lookback.
// Blanks a backslash escape inside a string or char literal: the backslash
// and the escaped character become spaces, except that an escaped newline
// (a line continuation) stays a newline so line numbers stay exact.
void blankEscape(QString &out, QChar escaped) {
    out.append(QLatin1Char(' '));
    out.append(escaped == QLatin1Char('\n') ? QLatin1Char('\n')
                                            : QLatin1Char(' '));
}

bool isPyPrefixBoundary(const QString &src, int i) {
    if (i == 0) return true;
    const QChar p = src[i - 1];
    if (p.isLetterOrNumber() || p == QLatin1Char('_')) return false;
    return true;
}

// ANTS-1627 — strip Python string literals (single, double, triple-
// quoted, plus r/b/u/f/rb/br/fr/rf prefixes) and `#` line comments
// before pre-pass regex matching. Mirrors stripCxxLiteralsAndComments
// for .py files. Replaces stripped content with spaces (preserving
// columns) and keeps newlines verbatim (preserving line numbers).
//
// Covers the false-positive shapes reported on RetroDB Issue 5 +
// Vestige Issue 6 (2026-05-17/18):
//   * `sleep_call` matched inside a string literal that's the search-
//     needle of a `test_no_bare_time_sleep_in_jobs` negative-grep.
//   * `hardcoded_password` matched inside a string literal asserted
//     NOT to be present (`'password: admin'` in `assert ... not in`).
//   * `sleep_call` matched inside a module docstring or `#` comment
//     describing the bug being fixed.
//
// All three collapse to "match is inside a string literal or comment"
// — the same shape the C/C++ strip already handles for raw-string
// fixture scripts.
QString stripPythonLiteralsAndComments(const QString &src) {
    QString out;
    out.reserve(src.size());
    enum State { Normal, LineComment,
                 StrS, StrD,            // single-quoted, double-quoted (single-line)
                 TripleS, TripleD };    // ''' and """
    State st = Normal;
    const int n = src.size();
    int i = 0;
    while (i < n) {
        const QChar c = src[i];
        const QChar n1 = (i + 1 < n) ? src[i + 1] : QChar();
        const QChar n2 = (i + 2 < n) ? src[i + 2] : QChar();
        switch (st) {
        case Normal: {
            // Python string prefix (r/b/u/f and pairs).
            if (isPyPrefixBoundary(src, i)) {
                const int q = matchPyStringPrefix(src, i);
                if (q >= 0) {
                    // Replace prefix letters with spaces.
                    for (int k = i; k < q; ++k) out.append(QLatin1Char(' '));
                    i = q;
                    continue;  // re-enter Normal at the quote char
                }
            }
            if (c == QLatin1Char('#')) {
                st = LineComment;
                out.append(QLatin1Char(' '));
                ++i;
            } else if (c == QLatin1Char('"') && n1 == QLatin1Char('"') &&
                       n2 == QLatin1Char('"')) {
                st = TripleD;
                out.append(QLatin1Char(' '));
                out.append(QLatin1Char(' '));
                out.append(QLatin1Char(' '));
                i += 3;
            } else if (c == QLatin1Char('\'') && n1 == QLatin1Char('\'') &&
                       n2 == QLatin1Char('\'')) {
                st = TripleS;
                out.append(QLatin1Char(' '));
                out.append(QLatin1Char(' '));
                out.append(QLatin1Char(' '));
                i += 3;
            } else if (c == QLatin1Char('"')) {
                st = StrD;
                out.append(QLatin1Char(' '));
                ++i;
            } else if (c == QLatin1Char('\'')) {
                st = StrS;
                out.append(QLatin1Char(' '));
                ++i;
            } else {
                out.append(c);
                ++i;
            }
            break;
        }
        case LineComment:
            if (c == QLatin1Char('\n')) { st = Normal; out.append(c); }
            else                         out.append(QLatin1Char(' '));
            ++i;
            break;
        case StrS:
        case StrD: {
            const QChar quote = (st == StrS) ? QLatin1Char('\'')
                                             : QLatin1Char('"');
            if (c == QLatin1Char('\\') && n1 != QChar()) {
                blankEscape(out, n1);
                i += 2;
            } else if (c == quote) {
                st = Normal;
                out.append(QLatin1Char(' '));
                ++i;
            } else if (c == QLatin1Char('\n')) {
                // Unterminated single-line string — be liberal, end on EOL.
                st = Normal;
                out.append(c);
                ++i;
            } else {
                out.append(QLatin1Char(' '));
                ++i;
            }
            break;
        }
        case TripleS:
        case TripleD: {
            const QChar quote = (st == TripleS) ? QLatin1Char('\'')
                                                : QLatin1Char('"');
            if (c == QLatin1Char('\\') && n1 != QChar()) {
                blankEscape(out, n1);
                i += 2;
            } else if (c == quote && n1 == quote && n2 == quote) {
                st = Normal;
                out.append(QLatin1Char(' '));
                out.append(QLatin1Char(' '));
                out.append(QLatin1Char(' '));
                i += 3;
            } else if (c == QLatin1Char('\n')) {
                // Preserve newline so line numbers stay exact.
                out.append(c);
                ++i;
            } else {
                out.append(QLatin1Char(' '));
                ++i;
            }
            break;
        }
        }
    }
    return out;
}

// ANTS-1491 — strip C/C++ string literals and comments before pre-pass
// regex matching, so e.g. a `sleep(...)` pattern doesn't match inside a
// C++ raw-string literal holding a Python child-process script. Mirrors
// the comment/string filter step in auditdialog's static-analysis
// pipeline. Replaces content with spaces (not deletes) to preserve
// column positions; newlines are preserved verbatim so the line-number
// map stays exact. Applied to isCxxPath() files; Python has its own
// (stripPythonLiteralsAndComments).
QString stripCxxLiteralsAndComments(const QString &src) {
    QString out;
    out.reserve(src.size());
    enum State { Normal, LineComment, BlockComment, StringLit,
                 CharLit,  RawString };
    State st = Normal;
    QString rawDelim;             // captured between R"<delim>( and )<delim>"
    // Progress into the )<delim>" closer: 0 = idle, 1 = saw ')',
    // k+1 = also matched the first k delimiter chars, so the next one
    // expected is rawDelim[rawDelimMatched - 1].
    int rawDelimMatched = 0;
    for (int i = 0; i < src.size(); ++i) {
        const QChar c = src[i];
        const QChar n = (i + 1 < src.size()) ? src[i+1] : QChar();
        switch (st) {
        case Normal: {
            // Detect raw-string prefix: R"delim( ... )delim"
            // (Or u8R, uR, UR, LR — accept letter prefix before R).
            // Cheap probe: at index `i` we're on 'R' and next is '"'.
            int rawStart = -1;
            if (c == QLatin1Char('R') && n == QLatin1Char('"')) {
                rawStart = i;
            } else if (i + 1 < src.size() &&
                       src[i+1] == QLatin1Char('R') &&
                       i + 2 < src.size() &&
                       src[i+2] == QLatin1Char('"') &&
                       (c == QLatin1Char('u') || c == QLatin1Char('U') ||
                        c == QLatin1Char('L'))) {
                rawStart = i + 1;
            } else if (c == QLatin1Char('u') && n == QLatin1Char('8') &&
                       i + 3 < src.size() &&
                       src[i+2] == QLatin1Char('R') &&
                       src[i+3] == QLatin1Char('"')) {
                rawStart = i + 2;
            }
            if (rawStart >= 0) {
                // Find delim between '"' and '('.
                int j = rawStart + 2;
                rawDelim.clear();
                while (j < src.size() && src[j] != QLatin1Char('(')) {
                    rawDelim.append(src[j]);
                    ++j;
                }
                if (j < src.size()) {
                    // Emit spaces for the entire R"delim( header.
                    for (int k = i; k <= j; ++k) {
                        out.append(src[k] == QLatin1Char('\n')
                                   ? QLatin1Char('\n')
                                   : QLatin1Char(' '));
                    }
                    i = j;            // loop ++i moves past '('
                    rawDelimMatched = 0;
                    st = RawString;
                    continue;
                }
                // fall through — treat as normal
            }
            if (c == QLatin1Char('/') && n == QLatin1Char('/')) {
                st = LineComment;
                out.append(QLatin1Char(' '));
                out.append(QLatin1Char(' '));
                ++i;
            } else if (c == QLatin1Char('/') && n == QLatin1Char('*')) {
                st = BlockComment;
                out.append(QLatin1Char(' '));
                out.append(QLatin1Char(' '));
                ++i;
            } else if (c == QLatin1Char('"')) {
                st = StringLit;
                out.append(QLatin1Char(' '));
            } else if (c == QLatin1Char('\'')) {
                st = CharLit;
                out.append(QLatin1Char(' '));
            } else {
                out.append(c);
            }
            break;
        }
        case LineComment:
            // Preserve newline so line numbers stay exact.
            if (c == QLatin1Char('\n')) { st = Normal; out.append(c); }
            else                         out.append(QLatin1Char(' '));
            break;
        case BlockComment:
            if (c == QLatin1Char('*') && n == QLatin1Char('/')) {
                st = Normal;
                out.append(QLatin1Char(' '));
                out.append(QLatin1Char(' '));
                ++i;
            } else if (c == QLatin1Char('\n')) {
                out.append(c);
            } else {
                out.append(QLatin1Char(' '));
            }
            break;
        case StringLit:
            if (c == QLatin1Char('\\') && n != QChar()) {
                blankEscape(out, n);
                ++i;
            } else if (c == QLatin1Char('"')) {
                st = Normal;
                out.append(QLatin1Char(' '));
            } else if (c == QLatin1Char('\n')) {
                // Unterminated string literal — be liberal and end on EOL.
                st = Normal;
                out.append(c);
            } else {
                out.append(QLatin1Char(' '));
            }
            break;
        case CharLit:
            if (c == QLatin1Char('\\') && n != QChar()) {
                blankEscape(out, n);
                ++i;
            } else if (c == QLatin1Char('\'')) {
                st = Normal;
                out.append(QLatin1Char(' '));
            } else if (c == QLatin1Char('\n')) {
                st = Normal;
                out.append(c);
            } else {
                out.append(QLatin1Char(' '));
            }
            break;
        case RawString: {
            // Watch for )delim" — rawDelimMatched counts the ')' and the
            // delimiter characters seen so far. ANTS-7284 — a character that
            // breaks a partial match may itself start a new one: in R"(f(x))"
            // the second ')' is the closer's.
            if (rawDelimMatched >= 1 && rawDelimMatched <= rawDelim.size() &&
                c == rawDelim[rawDelimMatched - 1]) {
                ++rawDelimMatched;
            } else if (rawDelimMatched == rawDelim.size() + 1 &&
                       c == QLatin1Char('"')) {
                st = Normal;
                rawDelimMatched = 0;
            } else {
                rawDelimMatched = (c == QLatin1Char(')')) ? 1 : 0;
            }
            out.append(c == QLatin1Char('\n') ? QLatin1Char('\n') : QLatin1Char(' '));
            break;
        }
        }
    }
    return out;
}

// Pre-pass scan one file against the pattern set; return up to N
// findings as JSON objects (file, line, pattern_id, dimension).
// `rxs` must be g_kPrePatterns() compiled one-for-one, in order: rxs[i]'s
// id, dimension and language gate are read from g_kPrePatterns().at(i).
QJsonArray prePassFile(const QString &path,
                       const QVector<QRegularExpression> &rxs,
                       int capRemaining) {
    QJsonArray out;
    if (capRemaining <= 0) return out;
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) return out;
    // ANTS-5102 — bounded read: a test file larger than this is scanned up
    // to the cap rather than read whole (and held three times over below).
    constexpr qint64 kPrePassMaxFileBytes = 1024 * 1024;
    QString raw = QString::fromUtf8(f.read(kPrePassMaxFileBytes));
    // ANTS-1491 — strip C/C++ string literals and comments before
    // matching, so patterns don't fire inside fixture-string Python
    // scripts. ANTS-1627 extends the same strip to .py files
    // (docstrings + comments + negative-grep needles like
    // `'time.sleep('` inside a `not in` assertion). Newlines/columns
    // preserved so line-number reporting stays exact.
    QString text;
    QString lang;
    if      (isCxxPath(path)) { text = stripCxxLiteralsAndComments(raw);
                                lang = QStringLiteral("cpp"); }
    else if (isPyPath(path))  { text = stripPythonLiteralsAndComments(raw);
                                lang = QStringLiteral("py"); }
    else                      { text = raw; }
    const bool stripped = !lang.isEmpty();
    // ANTS-4112 — resolve the language gate ONCE per file, not per line per
    // pattern. An ungated pattern (the common case) applies everywhere; a gated
    // one applies only to a language it names, and a file whose language is not
    // recognised — a .sh script, say — matches none of them. That is deliberate:
    // the strip above is C/C++- and Python-only, so an unrecognised file is
    // matched RAW, which is precisely where a C pattern hits English prose
    // inside a quoted string.
    QVector<bool> applies(rxs.size(), true);
    for (int i = 0; i < rxs.size() && i < g_kPrePatterns().size(); ++i) {
        const QString &langs = g_kPrePatterns().at(i).languages;
        if (langs.isEmpty()) continue;
        applies[i] = !lang.isEmpty()
                     && langs.split(QLatin1Char(',')).contains(lang);
    }
    // Matched on the raw line, and kept where the match starts in code: a
    // pattern such as `password = "` reaches into a literal, which the strip
    // blanks, quotes included.
    const QStringList lines = raw.split(QLatin1Char('\n'));
    const QStringList codeLines = stripped ? text.split(QLatin1Char('\n')) : QStringList();
    const auto matchesCode = [&](const QRegularExpression &rx, int idx) {
        const QString &line = lines.at(idx);
        if (!stripped) return rx.match(line).hasMatch();
        const QString code = codeLines.value(idx);
        for (auto it = rx.globalMatch(line); it.hasNext();) {
            const qsizetype at = it.next().capturedStart();
            if (at < code.size() && !code.at(at).isSpace()) return true;
        }
        return false;
    };
    for (int idx = 0; idx < lines.size() && out.size() < capRemaining; ++idx) {
        const int lineNo = idx + 1;
        for (int i = 0; i < rxs.size() && out.size() < capRemaining; ++i) {
            if (!applies[i]) continue;   // ANTS-4112
            if (matchesCode(rxs[i], idx)) {
                QJsonObject o;
                o["file"]       = path;
                o["line"]       = lineNo;
                o["pattern_id"] = g_kPrePatterns().at(i).id;
                o["dimension"]  = g_kPrePatterns().at(i).dimension;
                out.append(o);
            }
        }
    }
    return out;
}

// The severity tags a chunk report may write, as a regex group. Every finding
// matcher below, and parseActionableFindings, reads this one list.
constexpr char kSeverityTags[] = "(CRIT|CRITICAL|HIGH|MED|MEDIUM|LOW|INFO)";

// The five histogram keys a tag canonicalises to, in envelope order.
const QStringList &severityKeys() {
    static const QStringList k = {
        QStringLiteral("crit"), QStringLiteral("high"), QStringLiteral("med"),
        QStringLiteral("low"),  QStringLiteral("info"),
    };
    return k;
}

// A severity tag as its histogram key: lowercased, CRITICAL → crit and
// MEDIUM → med.
QString canonicalSeverity(QString sev) {
    sev = sev.toLower();
    if (sev == QLatin1String("critical")) return QStringLiteral("crit");
    if (sev == QLatin1String("medium"))   return QStringLiteral("med");
    return sev;
}

// Spaces and slashes read as `_`, so "Coverage gaps" and "Setup / teardown"
// name coverage_gaps and setup_teardown.
QString snakeWords(const QString &text) {
    static const QRegularExpression sep(QStringLiteral("[\\s/]+"));
    return QString(text).replace(sep, QStringLiteral("_"));
}

// The dimension a report header names, matched case-insensitively against
// g_kDimensions() so "Performance" and "performance" count together; "" when
// it names none.
QString dimensionInHeader(const QString &header) {
    const QString snake = snakeWords(header);
    for (const QString &d : g_kDimensions())
        if (snake.contains(d, Qt::CaseInsensitive)) return d;
    return QString();
}

// A `##` or `###` line, which opens a dimension section.
bool isSectionHeader(const QString &line) {
    static const QRegularExpression headerRx(QStringLiteral("^#{2,3}\\s+"));
    return headerRx.match(line).hasMatch();
}

// Per-dimension, per-severity finding counts (ANTS-1488).
using SeverityHistogram = QHash<QString, QHash<QString, int>>;

void countSeverity(SeverityHistogram &hist, const QString &dim, const QString &sev) {
    if (!dim.isEmpty() && g_kDimensions().contains(dim) && severityKeys().contains(sev))
        ++hist[dim][sev];
}

// ANTS-1617 — a `## Findings (JSON)` block's body: an array of objects with
// `severity` and an optional `dimension`, which falls back to `curDim`.
// Returns the number of findings it holds.
int countJsonFindings(const QString &buf, const QString &curDim, SeverityHistogram &hist) {
    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(buf.toUtf8(), &err);
    if (err.error != QJsonParseError::NoError || !doc.isArray()) return 0;
    int n = 0;
    const QJsonArray arr = doc.array();
    for (const auto &v : arr) {
        if (!v.isObject()) continue;
        const QJsonObject obj = v.toObject();
        ++n;
        QString dim = obj.value(QStringLiteral("dimension")).toString().toLower();
        if (dim.isEmpty()) dim = curDim;
        countSeverity(hist, dim,
                      canonicalSeverity(obj.value(QStringLiteral("severity")).toString()));
    }
    return n;
}

// ANTS-1689 — last resort for a report holding none of the structured shapes:
// count every inline `[SEV]` tag (e.g. `**[HIGH]** weak assertion at
// foo.py:42`), each under the section header above it. Uppercase tags only,
// as the structured matchers, so prose like "the [info] section" does not
// register.
int countInlineSeverityTags(const QStringList &lines, SeverityHistogram &hist) {
    static const QRegularExpression inlineSevRx(
        QStringLiteral("\\[") + QLatin1String(kSeverityTags) + QStringLiteral("\\]"));
    int n = 0;
    QString dim;
    for (const QString &line : lines) {
        if (isSectionHeader(line)) {
            dim = dimensionInHeader(line);
            continue;
        }
        for (auto it = inlineSevRx.globalMatch(line); it.hasNext();) {
            ++n;
            countSeverity(hist, dim, canonicalSeverity(it.next().captured(1)));
        }
    }
    return n;
}

// Count one chunk report's findings and add each one's severity to `hist`
// under its dimension. Three structured shapes are read line by line:
//   - `- [SEV] …` bullets, under the current `##`/`###` dimension header;
//   - ANTS-1617 `### [SEV] dimension: <name>` headings (RetroDB), whose
//     `dimension:` tail wins over the current header;
//   - ANTS-1617 `## Findings (JSON)` followed by a fenced JSON array.
// A finding outside a recognised dimension counts toward the total only.
// A report with none of them falls back to countInlineSeverityTags.
// Returns the finding count.
int scanChunkReport(const QString &contents, SeverityHistogram &hist) {
    static const QRegularExpression findingRx(
        QStringLiteral("^\\s*-\\s*\\[") + QLatin1String(kSeverityTags) + QStringLiteral("\\]"));
    static const QRegularExpression headingFindingRx(
        QStringLiteral("^#{3}\\s+\\[") + QLatin1String(kSeverityTags) + QStringLiteral("\\]"));
    static const QRegularExpression headingDimensionRx(QStringLiteral(
        "dimension:\\s*([\\w_]+)"));
    static const QRegularExpression findingsJsonOpenerRx(QStringLiteral(
        "^#{2}\\s+Findings\\s*\\(JSON\\)\\s*$"));

    QString curDim;
    int findings = 0;
    // The Findings(JSON) block: Outside it, AwaitingFence after its header,
    // InFence while its body accumulates.
    enum class JsonBlock : quint8 { Outside, AwaitingFence, InFence } json = JsonBlock::Outside;
    // ANTS-4404 — the fence this block opened, so its closer is matched by
    // CommonMark's rule rather than by "any line starting with three
    // backticks". A finding that quotes fenced markdown puts such a line
    // inside the JSON; the old test closed the block there and lost every
    // finding in it silently.
    QChar jsonFenceChar;
    int   jsonFenceRun = 0;
    QString jsonBuf;
    const QStringList lines = contents.split(QLatin1Char('\n'));
    for (const QString &line : lines) {
        if (json == JsonBlock::InFence) {
            if (MarkdownScan::fenceCloses(line, jsonFenceChar, jsonFenceRun)) {
                findings += countJsonFindings(jsonBuf, curDim, hist);
                json = JsonBlock::Outside;
                jsonBuf.clear();
            } else {
                jsonBuf += line + QLatin1Char('\n');
            }
            continue;
        }
        if (json == JsonBlock::AwaitingFence) {
            int openRun = 0;
            const QChar openCh = MarkdownScan::fenceOpenerChar(line, 3, &openRun);
            if (!openCh.isNull()) {
                // The opener line is not part of the body. The closer must
                // match its character and run length (CommonMark § 4.5).
                jsonFenceChar = openCh;
                jsonFenceRun  = openRun;
                json = JsonBlock::InFence;
                continue;
            }
            // Blank lines may sit between header and opener; any other line
            // abandons the block and is read as an ordinary line below.
            if (line.trimmed().isEmpty()) continue;
            json = JsonBlock::Outside;
        }
        if (findingsJsonOpenerRx.match(line).hasMatch()) {
            json = JsonBlock::AwaitingFence;
            jsonBuf.clear();
            continue;
        }
        if (const auto hfm = headingFindingRx.match(line); hfm.hasMatch()) {
            ++findings;
            const auto dimMatch = headingDimensionRx.match(line);
            countSeverity(hist, dimMatch.hasMatch() ? dimMatch.captured(1).toLower() : curDim,
                          canonicalSeverity(hfm.captured(1)));
            continue;
        }
        if (isSectionHeader(line)) {
            curDim = dimensionInHeader(line);
            continue;
        }
        if (const auto fm = findingRx.match(line); fm.hasMatch()) {
            ++findings;
            countSeverity(hist, curDim, canonicalSeverity(fm.captured(1)));
        }
    }
    // A Findings(JSON) block that was never closed still counts.
    if (json == JsonBlock::InFence && !jsonBuf.trimmed().isEmpty())
        findings += countJsonFindings(jsonBuf, curDim, hist);
    // The fallback never double-counts: it runs only when no structured
    // shape fired.
    if (findings == 0) findings = countInlineSeverityTags(lines, hist);
    return findings;
}

// INV-14 — caller_cwd → canonical project root. Empty when it is not an
// existing directory, with a cwd_bad refusal naming `verb` and the path in `r`
// (ANTS-7170, the code every verb gives for it).
template <typename Result>
QString canonicalRootOrRefuse(const QString &callerCwd, Result &r,
                              const char *verb) {
    QString canon;
    if (PathValidation::canonicalCallerDir(callerCwd, &canon)
            == PathValidation::CallerDir::Ok)
        return canon;
    r.ok = false; r.code = QStringLiteral("cwd_bad");
    r.error = QStringLiteral("%1: caller_cwd \"%2\" does not canonicalise to an "
                             "existing directory")
                  .arg(QLatin1String(verb), callerCwd);
    return {};
}

// foldIn's shared tail: insert `block` under the active release heading and
// fill `r` for `count` findings (narrative mode passes 0). ANTS-2227 —
// dry_run skips the write and reports success with the would-be block, so
// the caller can preview it.
FoldInResult insertFoldInBlock(FoldInResult r, const QString &canon,
                               const QString &block, int count, bool dryRun,
                               RoadmapFoldIn::LockWait lockWait) {
    const QString release =
        RoadmapFoldIn::findActiveReleaseHeading(canon);
    const bool wrote = dryRun
        ? true
        : RoadmapFoldIn::insertBlock(canon, release, block, lockWait, &r.busy);
    if (!wrote) {
        r.ok = false;
        r.code  = QStringLiteral("write_failed");
        r.error = QStringLiteral(
            "test_audit_fold_in: insertBlock failed (heading not "
            "found OR IO error) — release heading was \"%1\"")
                .arg(release);
        r.failedCount = count;
        return r;
    }
    r.block               = block;
    r.bytesWritten        = block.toUtf8().size();
    r.writtenCount        = count;
    r.failedCount         = 0;
    r.partial             = false;
    r.releaseBlockHeading = release;
    r.written             = canon + QLatin1String("/ROADMAP.md");
    return r;
}

}  // namespace

const QStringList &kDimensions() { return g_kDimensions(); }
const QStringList &kDefaultDimensions() { return g_kDefaultDimensions(); }
const QStringList &kStyleDimensions() { return g_kStyleDimensions(); }
const QStringList &kRetiredDimensions() { return g_kRetiredDimensions(); }

const QVector<PrePassPattern> &prePassPatterns() { return g_kPrePatterns(); }

bool isExcludedDir(const QString &name) {
    return pathIsExcluded(QLatin1Char('/') + name + QLatin1Char('/'));
}

namespace internal {
// A copy, taken under the lock: a pointer into the cache outlived the lock,
// and a concurrent partition() could evict the entry it pointed at.
std::optional<PartitionResult> lookupPartition(const QString &token) {
    QMutexLocker lk(&g_partitionCacheMutex);
    auto it = g_partitionCache.find(token);
    if (it == g_partitionCache.end()) return std::nullopt;
    return it.value();
}

int recheckStampCount() {
    QMutexLocker lk(&g_recheckMutex);
    return static_cast<int>(g_lastMtimeRecheckByToken.size());
}

// ANTS-1451 — thin forwarder so the regression test can exercise the
// exclusion list against a fixture tree without going through the
// full partition() pipeline (which also requires a framework probe).
QStringList walkTestFiles(const QString &projectRoot,
                          const QStringList &testGlobs,
                          const QString &scope) {
    return ::TestAuditEngine::walkTestFiles(projectRoot, testGlobs, scope);
}
}  // namespace internal

// ANTS-7830 — a pytest tree often keeps its conftest.py beside the tests and
// no signal file at the root. True when the walk finds a conftest.py, or with
// `conftestOnly` false a test_*.py, under `root` (excluded directories
// pruned); stops at the first. A project with declared test_roots passes
// conftestOnly: a stray test_*.py helper must not relabel its harness.
static bool hasPytestMarker(const QString &root, bool conftestOnly) {
    bool found = false;
    PrunedWalk::walkFiles(root, isExcludedDir, [&](const QString &p) {
        const QString n = p.mid(p.lastIndexOf(QLatin1Char('/')) + 1);
        found = n == QLatin1String("conftest.py")
            || (!conftestOnly && n.startsWith(QLatin1String("test_"))
                && n.endsWith(QLatin1String(".py")));
        return !found;
    });
    return found;
}

PartitionResult partition(const PartitionRequest &req) {
    PartitionResult r;
    const QString canon = canonicalRootOrRefuse(req.callerCwd, r, "test_audit_partition");
    if (canon.isEmpty()) return r;
    // INV-14 — scope:"files:..." backslash check.
    if (req.scope.startsWith(QLatin1String("files:")) &&
        req.scope.contains(QLatin1Char('\\'))) {
        r.ok = false; r.code = QStringLiteral("bad_path");
        r.error = QStringLiteral(
            "test_audit_partition: scope files list contains "
            "backslash — rejected");
        return r;
    }
    // ANTS-3627 — root-anchor every caller-supplied scope path. Both
    // scope branches concatenate onto the project root without
    // canonicalising, so `path:../..` (and `files:../../etc/passwd`,
    // which the backslash check above does not cover) would otherwise
    // walk a tree outside the project and return its paths to the
    // caller. Anchor lexically: the resolved path must be the root or
    // sit under it. Symlinks inside the root are not resolved — that
    // is a separate concern from the `..` escape this closes.
    {
        QStringList rels;
        if (req.scope.startsWith(QLatin1String("path:"))) {
            rels << scopeSubdir(req.scope);
        } else if (req.scope.startsWith(QLatin1String("files:"))) {
            for (const QString &p :
                     req.scope.mid(6).split(QLatin1Char(','))) {
                rels << p.trimmed();
            }
        }
        for (const QString &rel : rels) {
            if (rel.isEmpty()) continue;  // the walk already skips these
            const QString abs =
                QDir::cleanPath(canon + QLatin1Char('/') + rel);
            if (abs != canon
                && !abs.startsWith(canon + QLatin1Char('/'))) {
                r.ok = false; r.code = QStringLiteral("bad_path");
                r.error = QStringLiteral(
                    "test_audit_partition: scope path \"%1\" escapes the "
                    "project root — rejected").arg(rel);
                return r;
            }
        }
    }
    // INV-6 — dimensions.
    const QStringList dims = resolveDimensions(req.dimensions);
    if (dims.isEmpty()) {
        r.ok = false; r.code = QStringLiteral("unknown_dimension");
        r.error = QStringLiteral(
            "test_audit_partition: dimensions arg \"%1\" not "
            "recognised — expected \"auto\" or \"csv:<d1,d2,...>\""
            ).arg(req.dimensions);
        return r;
    }
    for (const QString &d : dims) {
        if (!g_kDimensions().contains(d)) {
            r.ok = false; r.code = QStringLiteral("unknown_dimension");
            r.error = QStringLiteral(
                "test_audit_partition: dimension \"%1\" not in "
                "kDimensions").arg(d);
            return r;
        }
    }
    // Framework detect. ANTS-1623 — when scope is `path:<sub>`, probe
    // inside that subdir FIRST so polyglot projects (e.g. pytest
    // backend + vitest frontend) route the framework to the scoped
    // tree rather than the repo root's first-match. Falls back to
    // root if the subdir has no signal file (e.g. the subdir is just
    // a test-name filter inside a single-framework project).
    QStringList globs;
    const QString sub = scopeSubdir(req.scope);
    QString probedRoot = canon;
    if (!sub.isEmpty()) {
        const QString subAbs = canon + QLatin1Char('/') + sub;
        if (QFileInfo(subAbs).isDir()) {
            const QString subFw = detectFramework(subAbs, &globs);
            if (!subFw.isEmpty()) {
                r.framework = subFw;
                probedRoot  = subAbs;
            }
        }
    }
    if (r.framework.isEmpty()) {
        r.framework = detectFramework(canon, &globs);
    }
    // ANTS-3708 — the sniff is evidence, not a gate. Two things outrank
    // a failed sniff, and both are a human naming the tests outright: an
    // explicit `files:` scope, and `test_roots` in .ants/project.json.
    // Partitioned as framework "custom", which costs the caller nothing
    // downstream — the dimension checklist is framework-agnostic.
    if (r.framework.isEmpty()
        && req.scope.startsWith(QLatin1String("files:"))) {
        r.framework = QStringLiteral("custom");
        globs.clear();          // walkTestFiles ignores globs for `files:`
    }
    // ANTS-7830 — no root signal, but the walk finds pytest's own files. A
    // declared root stays in the walk beside pytest's globs. The polyglot
    // block below then lists no pytest peer, as for a root-detected pytest.
    if (r.framework.isEmpty()) {
        const QStringList declared = declaredTestGlobs(canon, req.scope);
        if (hasPytestMarker(sub.isEmpty() ? canon : canon + QLatin1Char('/') + sub,
                            /*conftestOnly=*/!declared.isEmpty())) {
            for (const auto &fw : g_kFrameworks())
                if (fw.name == QLatin1String("pytest")) globs = fw.testGlobs;
            globs += declared;
            r.framework = QStringLiteral("pytest");
        }
    }
    if (r.framework.isEmpty()) {
        globs = declaredTestGlobs(canon, req.scope);
        if (!globs.isEmpty()) r.framework = QStringLiteral("custom");
    }
    if (r.framework.isEmpty()) {
        r.ok = false; r.code = QStringLiteral("no_tests_found");
        r.error = QStringLiteral(
            "test_audit_partition: no test framework detected at \"%1\" "
            "(probed for: %2), and no usable test_roots in "
            ".ants/project.json. Declare test_roots there, or pass "
            "scope:\"files:<csv>\" to name the test files outright.")
            .arg(canon, probedSignalFiles());
        return r;
    }
    r.testGlobs = globs;

    // ANTS-1623 — polyglot probe. Collect every framework whose
    // signal sits at the project root OR at a top-level subdir, then
    // exclude the one we already picked. Emitted as
    // {name, root_rel} pairs for the caller's second-pass dispatch.
    // Subdir scan caps at the immediate children of canon (depth-1)
    // — deeper polyglot layouts are rare; the caller can call again
    // with scope:path:<...> for those.
    {
        QSet<QString> seenNames;
        seenNames.insert(r.framework);
        QJsonArray extras;
        // Root-level peers.
        for (const QString &name : detectAllFrameworks(canon)) {
            if (seenNames.contains(name)) continue;
            seenNames.insert(name);
            QJsonObject o;
            o["name"]     = name;
            o["root_rel"] = QString();    // project root
            extras.append(o);
        }
        // Top-level subdirs.
        QDir dirIter(canon);
        const QFileInfoList children = dirIter.entryInfoList(
            QDir::Dirs | QDir::NoDotAndDotDot);
        for (const QFileInfo &child : children) {
            // The walk's exclusions, so probes don't fire on `build/` etc.
            if (isExcludedDir(child.fileName())) continue;
            for (const QString &name : detectAllFrameworks(
                     child.absoluteFilePath())) {
                if (seenNames.contains(name)) continue;
                seenNames.insert(name);
                QJsonObject o;
                o["name"]     = name;
                o["root_rel"] = child.fileName();
                extras.append(o);
            }
        }
        r.additionalFrameworks = extras;
    }
    // Walk test files.
    QStringList files = walkTestFiles(canon, globs, req.scope);
    // ANTS-3708 — same declaration-outranks-guesswork rule one step
    // later: the sniff can succeed on a root signal file (a CMakeLists
    // driving the main build) while its globs miss a test tree the
    // project has explicitly declared. Retry with the declared roots
    // before refusing; the framework label stays as detected, since the
    // signal file really is there.
    if (files.isEmpty()) {
        const QStringList declared = declaredTestGlobs(canon, req.scope);
        if (!declared.isEmpty()) {
            files = walkTestFiles(canon, declared, req.scope);
            if (!files.isEmpty()) { globs = declared; r.testGlobs = declared; }
        }
    }
    if (files.isEmpty()) {
        r.ok = false; r.code = QStringLiteral("no_tests_found");
        r.error = QStringLiteral(
            "test_audit_partition: framework=%1 detected but no "
            "test files matched (scope=%2)")
                .arg(r.framework, req.scope);
        return r;
    }
    r.totalFiles = files.size();
    // INV-9 — clamp chunk_size.
    int chunkSize = req.chunkSize;
    if (chunkSize < kChunkSizeMin) chunkSize = kChunkSizeMin;
    if (chunkSize > kChunkSizeMax) chunkSize = kChunkSizeMax;
    // Pack chunks depth-first, bounded by BOTH a file count and a byte budget.
    //
    // ANTS-4113 — chunk_size alone is a file count with no upper bound on size,
    // so a suite whose tests live in a few very large files returned ONE chunk
    // that no single reviewer could read against the full dimension list: 4 test
    // files totalling ~181 KB (one of them 94 KB) came back as chunks_count:1,
    // and the reporting session threw the partition away and sub-laned by hand.
    // The inverse case — 30 tiny files in one chunk — is fine, so the defect is
    // specifically the missing upper bound, and what makes it expensive is that
    // the result still looks like it covered everything.
    //
    // A file over the budget on its own still gets a chunk to itself rather than
    // being split into line ranges: a fragment without its header and helpers is
    // a different and worse kind of shallow review, and the Chunk contract is
    // paths, not ranges.
    //
    // ANTS-7305 — 48 KiB split a 12 MB suite into 285 chunks; 96 KiB is about
    // 24k tokens for one reviewer, still well under ANTS-4113's 181 KB.
    // ANTS-7814 — the caller may move it within the header's bounds.
    const qint64 byteBudget = std::clamp(req.chunkByteBudget,
                                         kChunkByteBudgetMin, kChunkByteBudgetMax);
    QVector<Chunk> chunks;
    const auto flush = [&chunks](Chunk &c) {
        if (c.paths.isEmpty()) return;
        c.id = QStringLiteral("c-%1")
            .arg(chunks.size() + 1, 3, 10, QLatin1Char('0'));
        chunks.append(c);
        c = Chunk();
    };
    Chunk cur;
    qint64 curBytes = 0;
    for (const QString &p : std::as_const(files)) {
        const qint64 sz = QFileInfo(p).size();
        const bool full = cur.paths.size() >= chunkSize;
        if (!cur.paths.isEmpty() && (full || curBytes + sz > byteBudget)) {
            if (!full) ++r.chunksClosedByBytes;
            flush(cur);
            curBytes = 0;
        }
        cur.paths.append(p);
        curBytes += sz;
    }
    flush(cur);
    r.chunkByteBudget = byteBudget;
    r.chunksCount = chunks.size();
    r.total       = chunks.size();
    // INV-4 — token from canonical inputs + max mtime.
    const qint64 maxMtime = walkMaxMtime(files);
    r.partitionToken = computeToken(canon, req.scope, dims, maxMtime, files,
                                    chunkSize, byteBudget);
    r.mtimeWalkComputedAt = QDateTime::currentDateTimeUtc();
    r.dimensionsActive = dims;
    // ANTS-4111 — say what "auto" left out, rather than leaving a shorter list
    // to be read as the whole taxonomy. Only on a defaulted resolution: under an
    // explicit csv: the caller already knows what it asked for, and listing
    // everything else as "skipped" would be noise.
    if (req.dimensions.isEmpty() || req.dimensions == QLatin1String("auto")) {
        for (const QString &d : g_kStyleDimensions()) {
            r.dimensionsSkipped.append(d);
            r.skipReasonPerDimension.insert(
                d, QStringLiteral("test style is out of scope by default "
                                  "(/test-audit cut it 2026-07-30); request it "
                                  "explicitly with dimensions:\"csv:%1\"").arg(d));
        }
        for (const QString &d : g_kRetiredDimensions()) {
            r.dimensionsSkipped.append(d);
            r.skipReasonPerDimension.insert(
                d, QStringLiteral("review-tests retired this dimension; request "
                                  "it explicitly with dimensions:\"csv:%1\"").arg(d));
        }
    }
    // Pre-compile patterns. ANTS-1647 — g_kPrePatterns() is a fixed static
    // table, so compile the regexes once for the process rather than on every
    // partition() call.
    static const QVector<QRegularExpression> rxs = []{
        QVector<QRegularExpression> v;
        for (const auto &p : g_kPrePatterns()) v.append(QRegularExpression(p.regex));
        return v;
    }();
    // ANTS-7367 — a later page, or a repeat call, finds this partition cached
    // with its pre-pass: reuse that instead of re-reading every file. The
    // token covers the file set, its mtimes and the packing; the chunk paths
    // are compared too, since a token is a 32-bit hash.
    const std::optional<PartitionResult> cached =
        req.prePass ? internal::lookupPartition(r.partitionToken) : std::nullopt;
    const bool reuse = cached && cached->prePassRan
        && std::equal(chunks.cbegin(), chunks.cend(), cached->chunks.cbegin(),
                      cached->chunks.cend(), [](const Chunk &a, const Chunk &b) {
                          return a.paths == b.paths;
                      });
    if (reuse) {
        r.chunks = cached->chunks;
        r.prePassFindingsByChunk = cached->prePassFindingsByChunk;
    }
    r.prePassRan = req.prePass;
    // Pre-pass per chunk; cap at kPrePassPerChunkCap per chunk.
    for (const Chunk &c : reuse ? QVector<Chunk>() : chunks) {
        // ANTS-5126 — the chunk set is built in this loop, so a skipped
        // pre-pass still appends; only the per-file scan is dropped. The
        // chunk then carries no prePassDimensions hints, which are read by
        // the brief and not by the dialog's panel.
        if (!req.prePass) {
            r.chunks.append(c);
            continue;
        }
        QJsonArray findings;
        int remaining = kPrePassPerChunkCap;
        for (const QString &path : c.paths) {
            const QJsonArray fileF = prePassFile(path, rxs, remaining);
            for (const QJsonValue &v : fileF) {
                findings.append(v);
            }
            remaining = kPrePassPerChunkCap - findings.size();
            if (remaining <= 0) break;
        }
        if (!findings.isEmpty()) {
            // Compute dimension hints from observed pattern dimensions.
            QSet<QString> hints;
            for (const QJsonValue &v : findings) {
                hints.insert(v.toObject().value(
                    QStringLiteral("dimension")).toString());
            }
            Chunk withHints = c;
            withHints.prePassDimensions = hints.values();
            std::sort(withHints.prePassDimensions.begin(),
                      withHints.prePassDimensions.end());
            const QString hk = withHints.id;
            r.prePassFindingsByChunk[hk] = findings;
            // Replace chunk-with-hints back.
            r.chunks.append(withHints);
        } else {
            r.chunks.append(c);
        }
    }
    // Cache partition for brief/synth lookup. ANTS-5126 — a pre-pass-free
    // result seeds the cache but never displaces a full one: synthesis looks
    // the partition up by token, and the dialog's panel refresh is what
    // seeds it on open, so skipping the insert entirely left synthesis with
    // no partition. Displacing a full entry would instead empty every brief,
    // which is the ANTS-2096 failure by another route. ANTS-6543 — cached
    // before the page is cut: every page shares one token, so a cached page
    // replaced the one before it.
    cachePartition(r, /*keepExisting=*/!req.prePass);
    // INV-10 — pagination. If caller passed offset/limit, slice.
    r.offset = req.offset;
    r.limit  = req.limit;
    if (req.offset > 0 || req.limit > 0) {
        const int total = r.chunks.size();
        const int off = std::min(req.offset, total);
        const int lim = (req.limit > 0) ? req.limit : (total - off);
        QVector<Chunk> page = r.chunks.mid(off, lim);
        r.chunks = page;
        r.truncated = (off + page.size() < total);
        if (r.truncated) r.nextOffset = off + page.size();
        // Filter prePassFindingsByChunk to retained chunk ids.
        QHash<QString, QJsonArray> filtered;
        for (const Chunk &c : std::as_const(r.chunks)) {
            if (r.prePassFindingsByChunk.contains(c.id))
                filtered.insert(c.id, r.prePassFindingsByChunk.value(c.id));
        }
        r.prePassFindingsByChunk = std::move(filtered);
        // ANTS-2096 — page 2+ omits the inline pre_pass map from the
        // ENVELOPE (the serializer honours prePassCached); the cached
        // result above keeps every chunk's findings for test_audit_brief.
        if (off > 0) {
            r.prePassCached = true;
        }
    }
    // Byte count (informational).
    QJsonObject env;
    env["framework"]    = r.framework;
    env["chunks_count"] = r.chunksCount;
    r.byteCount =
        QJsonDocument(env).toJson(QJsonDocument::Compact).size();
    return r;
}

BriefResult brief(const BriefRequest &req) {
    BriefResult r;
    const QString canon = canonicalRootOrRefuse(req.callerCwd, r, "test_audit_brief");
    if (canon.isEmpty()) return r;
    if (req.partitionToken.isEmpty()) {
        r.ok = false; r.code = QStringLiteral("missing_field");
        r.error = QStringLiteral(
            "test_audit_brief: partition_token is required");
        return r;
    }
    const std::optional<PartitionResult> p =
        internal::lookupPartition(req.partitionToken);
    if (!p) {
        r.ok = false; r.code = QStringLiteral("stale_partition");
        r.error = QStringLiteral(
            "test_audit_brief: partition_token \"%1\" not found — "
            "re-run partition").arg(req.partitionToken);
        return r;
    }
    // INV-15 — shallow recheck rate-limit.
    qint64 lastRecheck = 0;
    {
        QMutexLocker lk(&g_recheckMutex);
        lastRecheck = g_lastMtimeRecheckByToken.value(
            req.partitionToken, 0);
    }
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (now - lastRecheck > kMtimeRecheckRateLimitMs) {
        QMutexLocker lk(&g_recheckMutex);
        g_lastMtimeRecheckByToken[req.partitionToken] = now;
        // (Recursive recheck would walk the test_globs roots; v1
        // skips — documented as part of INV-15's deep-tree gap.)
    }
    // Locate the chunk.
    const Chunk *chunk = nullptr;
    for (const Chunk &c : p->chunks) {
        if (c.id == req.chunkId) { chunk = &c; break; }
    }
    if (!chunk) {
        r.ok = false; r.code = QStringLiteral("bad_chunk_id");
        r.error = QStringLiteral(
            "test_audit_brief: chunk_id \"%1\" not in partition")
                .arg(req.chunkId);
        return r;
    }
    r.chunkId      = chunk->id;
    r.sourcePaths  = chunk->paths;
    r.dimensions   = p->dimensionsActive;
    QJsonObject fc;
    fc["framework"] = p->framework;
    r.frameworkContext = std::move(fc);
    r.prePassFindings  = p->prePassFindingsByChunk.value(chunk->id);
    // ANTS-1457 — prior false-positive findings filtered by
    // review_kind=test-audit. lane filter is empty because
    // test-audit partitions by chunk-id rather than lane name;
    // INV-9's bidirectional empty-match covers both lane-tagged
    // and untagged entries.
    {
        const auto fpEntries = ants::falsepos::filter(
            ants::falsepos::loadEntries(canon),
            QStringLiteral("test-audit"), QString());
        r.priorFalsePositives = ants::falsepos::formatForJsonArray(fpEntries);
    }
    // Byte count (informational): every field the test_audit_brief reply
    // carries but byte_count itself (ANTS-6626).
    r.byteCount = QJsonDocument(briefReply(r)).toJson(QJsonDocument::Compact).size();
    return r;
}

QJsonObject briefReply(const BriefResult &r) {
    QJsonObject env;
    env["ok"]                    = true;
    env["chunk_id"]              = r.chunkId;
    env["source_paths"]          = QJsonArray::fromStringList(r.sourcePaths);
    env["dimensions"]            = QJsonArray::fromStringList(r.dimensions);
    env["framework_context"]     = r.frameworkContext;
    env["pre_pass_findings"]     = r.prePassFindings;
    // ANTS-1457 — prior false-positive ledger entries, for the reviewer LLM.
    env["prior_false_positives"] = r.priorFalsePositives;
    return env;
}

namespace {

// synthesize's refusals, in the order the verb has always checked them.
// Returns the canonical reports folder and sets r.mode, or returns "" with
// `r` refused.
QString synthReportsDirOrRefuse(const SynthRequest &req, SynthResult &r) {
    const QString canon = canonicalRootOrRefuse(req.callerCwd, r, "test_audit_synthesis_prompt");
    if (canon.isEmpty()) return {};
    if (req.partitionToken.isEmpty()) {
        r.ok = false; r.code = QStringLiteral("missing_field");
        r.error = QStringLiteral(
            "test_audit_synthesis_prompt: partition_token required");
        return {};
    }
    if (!internal::lookupPartition(req.partitionToken)) {
        r.ok = false; r.code = QStringLiteral("stale_partition");
        r.error = QStringLiteral(
            "test_audit_synthesis_prompt: partition_token not found");
        return {};
    }
    if (req.reportsDir.isEmpty()) {
        r.ok = false; r.code = QStringLiteral("bad_path");
        r.error = QStringLiteral(
            "test audit synthesis: reports_dir required");
        return {};
    }
    // ANTS-1455 — route through PathValidation::validatePath (single
    // source of truth for NFC + control + backslash + canonicalisation).
    const auto pv = PathValidation::validatePath(
        req.reportsDir, canon,
        QStringLiteral("test audit synthesis"),
        QStringLiteral("reports_dir"),
        /*allowOutsideRoot=*/req.allowOutsideProject);
    if (pv.bad) {
        const QJsonObject &e = pv.err;
        r.ok = false;
        // Anchor-failure under default mode → rename code from the
        // pre-fix `reports_dir_missing` to `reports_dir_outside_root`
        // (≤ 24 chars, see docs/standards/mcp-error-codes.md § Adding a new code).
        if (e.value(QStringLiteral("error")).toString()
                .contains(QStringLiteral("escapes project root"))
            && !req.allowOutsideProject) {
            r.code = QStringLiteral("reports_dir_outside_root");
            r.error = QStringLiteral(
                "test_audit_synthesis_prompt: reports_dir \"%1\" "
                "resolves outside project root; pass "
                "allow_outside_project:true to override")
                    .arg(req.reportsDir);
        } else {
            r.code = e.value(QStringLiteral("code")).toString();
            r.error = e.value(QStringLiteral("error")).toString();
        }
        return {};
    }
    const QString canonDir = pv.resolved;
    if (canonDir.isEmpty() || !QFileInfo(canonDir).isDir()) {
        r.ok = false; r.code = QStringLiteral("reports_dir_unreadable");
        r.error = QStringLiteral(
            "test_audit_synthesis_prompt: reports_dir \"%1\" does not "
            "exist, is not a directory, or is unreadable")
                .arg(req.reportsDir);
        return {};
    }
    // ANTS-1455 — mode validation; default "summary" (breaking change
    // ack: v1 always returned the full-fenced bundle, which exceeded
    // tool-result caps on real projects).
    // ANTS-1486 — "hybrid" added: summary + top-N highest-finding-count
    // chunks verbatim, so callers can decide-and-read in one round-trip
    // for heavy chunks without paging through all of mode:full.
    QString mode = req.mode;
    if (mode.isEmpty()) mode = QStringLiteral("summary");
    if (mode != QStringLiteral("summary")
        && mode != QStringLiteral("full")
        && mode != QStringLiteral("hybrid")) {
        r.ok = false; r.code = QStringLiteral("bad_mode");
        r.error = QStringLiteral(
            "test_audit_synthesis_prompt: mode \"%1\" not in "
            "{summary, full, hybrid}").arg(req.mode);
        return {};
    }
    r.mode = mode;
    return canonDir;
}

// The report files synthesize reads: *.md and *.json at the folder's top
// level, at most kMaxSynthReports of them. r.chunksTotal keeps the true
// count and r.truncated says the rest were left out (ANTS-5102). Empty,
// with `r` refused, when there are none.
// ANTS-1485 — .json reports are accepted too: subagent harnesses sometimes
// drop structured JSON instead of markdown. Downstream passes are
// regex-over-text so JSON bodies still match dimension keywords and `[SEV]`
// bullets; the experience degrades when a chunk uses pure JSON-object shape
// with no prose tags, but that's no worse than receiving fewer chunks — and
// dropping the file via reports_dir_empty was worse.
QStringList listChunkReportsOrRefuse(const QDir &dir, const SynthRequest &req,
                                     SynthResult &r) {
    QStringList reportFiles = dir.entryList({QStringLiteral("*.md"),
                                    QStringLiteral("*.json")},
                                   QDir::Files);
    if (reportFiles.isEmpty()) {
        r.ok = false; r.code = QStringLiteral("reports_dir_empty");
        r.error = QStringLiteral(
            "test_audit_synthesis_prompt: reports_dir \"%1\" contains "
            "no *.md or *.json files at top level").arg(req.reportsDir);
        return {};
    }
    r.chunksTotal = reportFiles.size();
    constexpr qsizetype kMaxSynthReports = 1000;
    if (reportFiles.size() > kMaxSynthReports) {
        reportFiles = reportFiles.mid(0, kMaxSynthReports);
        r.truncated = true;
    }
    return reportFiles;
}

// Escape BOTH the open `<chunk_report` and close `</chunk_report>`
// markers so a hostile chunk report can't forge a report frame in
// the synthesis prompt — mirrors indiereviewengine's <lane_report>
// hardening (ANTS-1445). indie-review-2026-05-21. ANTS-6655 — in any
// case and with any spacing: `</CHUNK_REPORT >` closed the fence too.
QString escapeChunkReportMarkers(QString contents) {
    static const QRegularExpression closeTag(
        QStringLiteral(R"(<\s*/\s*chunk_report\s*>)"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression openTag(
        QStringLiteral(R"(<\s*chunk_report)"),
        QRegularExpression::CaseInsensitiveOption);
    contents.replace(closeTag, QStringLiteral("&lt;/chunk_report&gt;"));
    contents.replace(openTag, QStringLiteral("&lt;chunk_report"));
    return contents;
}

// Pass 1: what every mode needs from the chunk reports, read once.
struct ChunkScan {
    QStringList contents;            // per report, markers escaped; "" if unreadable
    QList<int>  findingCount;        // per report (ANTS-1486 — hybrid's pick)
    QHash<QString, int> perDimensionCount;  // reports naming each dimension
    QHash<QString, int> fileRefCount;       // file:line citations per path
    // ANTS-1488 — per-dimension severity histograms, every dimension
    // pre-seeded to zero. The envelope drops a dimension whose total stays
    // zero.
    SeverityHistogram   sevHist;
};

// ANTS-7367 — `keepContents` false (mode:"summary", which renders no
// report text) leaves `contents` empty.
ChunkScan scanChunkReports(const QDir &dir, const QStringList &reportFiles,
                           bool keepContents) {
    static const QRegularExpression fileRefRx(QStringLiteral(
        "([\\w./-]+\\.(?:py|cpp|h|hpp|cc|js|ts|tsx|go|rs|rb|java)):"
        "(\\d+)"));
    ChunkScan scan;
    for (const QString &d : g_kDimensions()) {
        for (const QString &sev : severityKeys()) scan.sevHist[d][sev] = 0;
    }
    scan.findingCount.reserve(reportFiles.size());
    if (keepContents) scan.contents.reserve(reportFiles.size());
    for (const QString &m : reportFiles) {
        QFile f(dir.absoluteFilePath(m));
        if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) {
            if (keepContents) scan.contents.append(QString());
            scan.findingCount.append(0);
            continue;
        }
        const QByteArray raw = f.read(64 * 1024);   // ANTS-5102 — bounded read
        const QString contents = escapeChunkReportMarkers(QString::fromUtf8(raw));
        if (keepContents) scan.contents.append(contents);
        // ANTS-7044 — words name a dimension here as in a header.
        const QString snake = snakeWords(contents);
        for (const QString &d : g_kDimensions()) {
            if (snake.contains(d, Qt::CaseInsensitive)) {
                ++scan.perDimensionCount[d];
            }
        }
        auto it = fileRefRx.globalMatch(contents);
        while (it.hasNext()) {
            ++scan.fileRefCount[it.next().captured(1)];
        }
        scan.findingCount.append(scanChunkReport(contents, scan.sevHist));
    }
    return scan;
}

// The `cap` highest counts, high to low, as [{keyName, countName}]. Sets
// *capped when rows were cut.
QJsonArray topCounts(const QHash<QString, int> &counts, int cap,
                     const QString &keyName, const QString &countName,
                     bool *capped) {
    QList<QPair<QString, int>> ranked;
    for (auto it = counts.constBegin(); it != counts.constEnd(); ++it) {
        ranked.append({it.key(), it.value()});
    }
    std::sort(ranked.begin(), ranked.end(),
              [](const auto &a, const auto &b) {
                  return a.second > b.second;
              });
    QJsonArray out;
    for (int i = 0; i < ranked.size() && i < cap; ++i) {
        QJsonObject o;
        o[keyName] = ranked.at(i).first;
        o[countName] = ranked.at(i).second;
        out.append(o);
    }
    if (ranked.size() > cap) *capped = true;
    return out;
}

// ANTS-1461 — dedup file_index by basename before ranking.
// Chunk subagents cite the same logical file inconsistently
// (e.g. `test_X.py` vs `tests/test_X.py`); the raw QHash keeps
// them as two entries and double-counts the file in the top-N
// display. Two-pass merge: (1) per basename, pick the longest
// path as the canonical display key (the directory-prefixed
// form is the repo-root-relative truth the walker delivered);
// (2) sum counts under the canonical key.
QHash<QString, int> mergeFileRefsByBasename(const QHash<QString, int> &fileRefCount) {
    QHash<QString, QString> canonicalByBase;
    for (auto it = fileRefCount.constBegin();
         it != fileRefCount.constEnd(); ++it) {
        const QString &raw = it.key();
        const QString base = raw.section('/', -1);
        if (!canonicalByBase.contains(base) ||
            raw.length() > canonicalByBase.value(base).length()) {
            canonicalByBase[base] = raw;
        }
    }
    QHash<QString, int> mergedRefCount;
    for (auto it = fileRefCount.constBegin();
         it != fileRefCount.constEnd(); ++it) {
        const QString base = it.key().section('/', -1);
        mergedRefCount[canonicalByBase.value(base)] += it.value();
    }
    return mergedRefCount;
}

// ANTS-1488 — the per-dimension severity histogram envelope. Only
// dimensions that surfaced at least one finding are included (keeps the
// envelope tight; the orchestrator can probe dimensions absent from this
// map as "no findings").
QJsonObject severityEnvelope(const SeverityHistogram &sevHist) {
    QJsonObject sevEnv;
    for (auto it = sevHist.constBegin(); it != sevHist.constEnd(); ++it) {
        int total = 0;
        for (const QString &s : severityKeys()) total += it.value().value(s);
        if (total == 0) continue;
        QJsonObject row;
        for (const QString &s : severityKeys()) row[s] = it.value().value(s);
        sevEnv[it.key()] = row;
    }
    return sevEnv;
}

// The stats block summary and hybrid modes open with: top_dimensions,
// severity histograms, file_index and the chunk inventory, as already set
// on `r`.
void renderSummaryBlock(QTextStream &ts, const SynthResult &r,
                        const QStringList &reportFiles,
                        const QList<int> &findingCount, bool summaryCapped) {
    ts << "## Top dimensions (by chunk-keyword hit count)\n\n";
    for (const auto &entry : r.topDimensions) {
        const QJsonObject o = entry.toObject();
        ts << "- **" << o.value("dimension").toString()
           << "** — " << o.value("count").toInt()
           << " chunk(s)\n";
    }
    // ANTS-1488 — severity histograms.
    if (!r.severityHistograms.isEmpty()) {
        ts << "\n## Severity histograms (per dimension)\n\n";
        for (const QString &d : r.severityHistograms.keys()) {
            const QJsonObject row = r.severityHistograms.value(d).toObject();
            ts << "- **" << d << "** — "
               << "crit:" << row.value("crit").toInt() << " "
               << "high:" << row.value("high").toInt() << " "
               << "med:"  << row.value("med").toInt() << " "
               << "low:"  << row.value("low").toInt() << " "
               << "info:" << row.value("info").toInt() << "\n";
        }
    }
    ts << "\n## Most-referenced source files\n\n";
    for (const auto &entry : r.fileIndex) {
        const QJsonObject o = entry.toObject();
        ts << "- `" << o.value("file").toString()
           << "` — " << o.value("dimension_hits_total").toInt()
           << " ref(s)\n";
    }
    if (reportFiles.size() < r.chunksTotal) {
        ts << "\n*(only the first " << reportFiles.size() << " of " << r.chunksTotal
           << " chunk reports were read.)*\n";
    }
    if (summaryCapped) {
        ts << "\n*(top_dimensions and/or file_index truncated; "
              "pass mode:\"full\" for the verbatim chunk reports.)*\n";
    }
    ts << "\n## Chunk inventory\n\n";
    for (int i = 0; i < reportFiles.size(); ++i) {
        ts << "- " << reportFiles.at(i)
           << " (" << findingCount.at(i) << " findings)\n";
    }
}

// INV-8 — one chunk report, fenced against prompt injection.
void fenceChunkReport(QTextStream &ts, const QString &file, const QString &contents) {
    ts << "<chunk_report file=\"" << file.toHtmlEscaped() << "\">\n"
       << contents << "\n</chunk_report>\n\n";
}

// mode:"full" — one page of chunk reports verbatim.
// ANTS-1455 — pagination. Default limit=5 (NOT -1) prevents
// v1 callers transitioning to mode:"full" from re-creating
// the 112 KB-blob bug. Explicit limit:-1 opts into "all".
void renderFullPage(QTextStream &ts, const SynthRequest &req,
                    const QStringList &reportFiles, const QStringList &contents,
                    SynthResult &r) {
    int limit = req.limit;
    if (limit == 0) limit = 5;           // default for unset
    const int offset = qMax(0, req.offset);
    const int end = (limit < 0)
        ? reportFiles.size()
        : qMin(reportFiles.size(), offset + limit);
    ts << "Per-chunk reports (each fenced for prompt-injection "
          "defence — INV-8):\n\n";
    for (int i = offset; i < end; ++i) {
        fenceChunkReport(ts, reportFiles.at(i), contents.at(i));
        ++r.reportsCovered;
    }
    r.chunksReturned = end - offset;
    if (end < reportFiles.size()) {
        r.nextOffset = end;
        r.truncatedByLimit = true;
    } else {
        r.nextOffset = -1;
    }
}

// mode:"hybrid", after the summary block — the top-N highest-finding-count
// chunks verbatim (ANTS-1486). Default N=3; `limit` overrides it, and -1
// means every chunk, as in full mode (ANTS-6655). Ties are broken by chunk
// index, so output order is stable.
void renderTopChunks(QTextStream &ts, int limit, const QStringList &reportFiles,
                     const ChunkScan &scan, SynthResult &r) {
    int topN = limit;
    if (topN == 0) topN = 3;
    else if (topN < 0) topN = static_cast<int>(reportFiles.size());
    QList<QPair<int /*count*/, int /*idx*/>> ranked;
    ranked.reserve(reportFiles.size());
    for (int i = 0; i < reportFiles.size(); ++i)
        ranked.append({scan.findingCount.at(i), i});
    std::sort(ranked.begin(), ranked.end(),
              [](const auto &a, const auto &b) {
                  if (a.first != b.first) return a.first > b.first;
                  return a.second < b.second;
              });
    const int n = qMin(topN, static_cast<int>(ranked.size()));
    ts << "\n## Top " << n
       << " chunk(s) verbatim (by finding count)\n\n";
    ts << "Per-chunk reports (each fenced for prompt-injection "
          "defence — INV-8):\n\n";
    for (int i = 0; i < n; ++i) {
        const int idx = ranked.at(i).second;
        fenceChunkReport(ts, reportFiles.at(idx), scan.contents.at(idx));
        ++r.reportsCovered;
    }
    r.chunksReturned = n;
    r.nextOffset = -1;
}

}  // namespace

SynthResult synthesize(const SynthRequest &req) {
    SynthResult r;
    const QString canonDir = synthReportsDirOrRefuse(req, r);
    if (canonDir.isEmpty()) return r;
    const QDir dir(canonDir);
    const QStringList reportFiles = listChunkReportsOrRefuse(dir, req, r);
    if (reportFiles.isEmpty()) return r;

    // Pass 1 reads every chunk for the counts every mode reports; pass 2,
    // below, writes the prompt for the mode.
    const ChunkScan scan = scanChunkReports(dir, reportFiles,
                                            r.mode != QStringLiteral("summary"));
    QJsonObject summaries;
    for (auto it = scan.perDimensionCount.constBegin();
         it != scan.perDimensionCount.constEnd(); ++it) {
        QJsonObject s; s["count"] = it.value();
        summaries[it.key()] = s;
    }
    r.dimensionSummaries = summaries;
    bool summaryCapped = false;   // the top_dimensions / file_index caps
    r.topDimensions = topCounts(scan.perDimensionCount, 10,
                                QStringLiteral("dimension"),
                                QStringLiteral("count"), &summaryCapped);
    r.fileIndex = topCounts(mergeFileRefsByBasename(scan.fileRefCount), 30,
                            QStringLiteral("file"),
                            QStringLiteral("dimension_hits_total"),
                            &summaryCapped);
    if (summaryCapped) r.truncated = true;
    r.severityHistograms = severityEnvelope(scan.sevHist);

    QString prompt;
    QTextStream ts(&prompt);
    ts << "# Test-Audit Synthesis\n\n";
    ts << "Mode: " << r.mode << "\n";
    ts << "Reports: " << reportFiles.size() << " chunk(s) at "
       << req.reportsDir << "\n\n";
    if (r.mode == QStringLiteral("full")) {
        renderFullPage(ts, req, reportFiles, scan.contents, r);
    } else {
        renderSummaryBlock(ts, r, reportFiles, scan.findingCount, summaryCapped);
        if (r.mode == QStringLiteral("hybrid")) {
            renderTopChunks(ts, req.limit, reportFiles, scan, r);
        } else {
            // mode:"summary" — counts + top-N pointers + severity
            // histograms; no fenced bundle. Output target ≤ 16 KiB.
            r.reportsCovered = reportFiles.size();
            r.chunksReturned = 0;
            r.nextOffset = -1;
        }
    }

    if (!req.calibrationAnchor.isEmpty()) {
        ts << "\n## Calibration anchor\n"
           << "Prior raw: " << req.calibrationAnchor.value(
                QStringLiteral("raw")).toInt() << "\n"
           << "Prior actionable: " << req.calibrationAnchor.value(
                QStringLiteral("actionable")).toInt() << "\n";
    }
    ts.flush();
    r.prompt = prompt;
    r.byteCount = prompt.toUtf8().size();
    return r;
}

int pruneReportDirs(const QString &projectRoot, const QString &currentDir,
                    int keep) {
    const QDir cache(QDir(projectRoot).filePath(QLatin1String(AuditCacheDir::kName)));
    if (!cache.exists()) return 0;
    // Newest first; real directories only, so a symlink is never followed.
    const QFileInfoList dirs = cache.entryInfoList(
        {QStringLiteral("test_audit_*")},
        QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks, QDir::Time);
    int kept = 1;   // the current round's folder, whatever its age
    int removed = 0;
    for (const QFileInfo &fi : dirs) {
        if (fi.fileName() == currentDir) continue;
        if (kept < keep) { ++kept; continue; }
        if (QDir(fi.absoluteFilePath()).removeRecursively()) ++removed;
    }
    return removed;
}

FoldInResult foldIn(const FoldInRequest &req) {
    FoldInResult r;
    const auto lockWait = req.interactive ? RoadmapFoldIn::LockWait::Interactive
                                          : RoadmapFoldIn::LockWait::Standard;
    const QString canon = canonicalRootOrRefuse(req.callerCwd, r, "test_audit_fold_in");
    if (canon.isEmpty()) return r;
    // ANTS-3498 — a non-empty id_prefix override must match the canonical
    // prefix grammar (ANTS-3492) or the fold-in would stamp non-canonical ids.
    // Refuse early (before any counter touch), consistent with roadmap_log.
    if (!req.idPrefix.isEmpty() && !RoadmapFoldIn::isValidIdPrefix(req.idPrefix)) {
        r.ok = false; r.code = QStringLiteral("bad_args");
        r.error = QStringLiteral(
            "test_audit_fold_in: id_prefix \"%1\" must contain a letter and be "
            "1-16 chars of [A-Za-z0-9_-] (e.g. ANTS, 3D_E) — ANTS-3492")
                .arg(req.idPrefix);
        return r;
    }
    // ANTS-1635 — narrative-mode short-circuit. Caller supplies pre-
    // rendered markdown under the `### 🧪 Test Audit YYYY-MM-DD`
    // heading; engine inserts it verbatim, skipping ID allocation and
    // per-finding bullet rendering entirely. Useful when the natural
    // shape is "prose subsection grouped by Closed-inline / Deferred /
    // False-positives", not 30 structured bullets.
    // ANTS-5102 — the user's date, not UTC's: a fold-in after local midnight
    // was dated the day before (or after) on any machine off UTC.
    const QString heading = QStringLiteral("### 🧪 Test Audit %1")
        .arg(QDate::currentDate().toString(QStringLiteral("yyyy-MM-dd")));
    if (req.narrativeMode) {
        const QString narrative = req.narrativeMd.trimmed();
        if (narrative.isEmpty()) {
            r.ok = false;
            r.code  = QStringLiteral("narrative_md_required");
            r.error = QStringLiteral(
                "test_audit_fold_in: narrative_mode=true requires "
                "non-empty narrative_md");
            return r;
        }
        QString block;
        block.reserve(heading.size() + narrative.size() + 8);
        block += heading;
        block += QStringLiteral("\n\n");
        block += narrative;
        if (!block.endsWith(QChar('\n'))) block += QChar('\n');
        // Narrative mode does not allocate IDs and the on-roadmap
        // bullet count is opaque to the engine — count 0 leaves
        // writtenCount=0 (the standard "no per-bullet allocation" signal).
        // Callers that care about a paragraph-vs-bullet count parse the
        // returned `block` themselves.
        return insertFoldInBlock(std::move(r), canon, block, 0, req.dryRun,
                                 lockWait);
    }
    if (req.actionable.isEmpty()) {
        r.ok = false; r.code = QStringLiteral("missing_field");
        r.error = QStringLiteral(
            "test_audit_fold_in: actionable[] is required "
            "(or pass narrative_mode=true + narrative_md=\"…\" — "
            "ANTS-1635)");
        return r;
    }
    // INV-3 — single batched allocate + insertBlock.
    QString block;
    QTextStream bs(&block);
    // ANTS-6655 — every caller-supplied field is folded onto one line: a
    // newline in one wrote its own lines into ROADMAP.md, a `## ` heading
    // among them.
    bs << heading << "\n\n"
       << "Framework: " << req.framework.simplified()
       << " · Files scanned: " << req.filesScanned
       << " · Dimensions: "
       << req.dimensions.join(QLatin1String(", ")).simplified()
       << " · Raw: " << req.rawFindings
       << " · Actionable: " << req.actionable.size() << "\n\n";
    const int n = req.actionable.size();
    // ANTS-1615 — pre-validate headlines BEFORE allocating IDs so a caller
    // that forgot to supply `summary`/`headline`/`claim` gets a loud
    // `bad_actionable` refusal instead of permanently burning N counter
    // values with nothing written to ROADMAP. (Moved above allocateIds —
    // indie-review-2026-05-21.) Accept any of the three field names;
    // truncate to ~120 chars with " …" suffix.
    QStringList headlines;
    headlines.reserve(n);
    for (int i = 0; i < n; ++i) {
        const QJsonObject f = req.actionable.at(i).toObject();
        QString h;
        for (const auto &k : {QStringLiteral("headline"),
                              QStringLiteral("summary"),
                              QStringLiteral("claim")}) {
            const QString v = f.value(k).toString().simplified();
            if (!v.isEmpty()) { h = v; break; }
        }
        if (h.isEmpty()) {
            r.ok = false; r.code = QStringLiteral("bad_actionable");
            r.error = QStringLiteral(
                "test_audit_fold_in: actionable[%1] has no headline / "
                "summary / claim field (keys present: %2)")
                .arg(i).arg(f.keys().join(QLatin1String(", ")));
            r.failedCount = n;
            return r;
        }
        if (h.size() > 120) h = h.left(120).trimmed() + QStringLiteral(" …");
        headlines.append(h);
    }
    // Allocate all IDs upfront — single counter touch (INV-3).
    // ANTS-2227 — dry_run peeks the would-be IDs without bumping the
    // counter (peekIds returns empty on any counter error, mirroring
    // allocateIds, so the size-mismatch refusal below still fires).
    const QList<int> allocatedInts = req.dryRun
        ? RoadmapFoldIn::peekIds(canon, n)
        : RoadmapFoldIn::allocateIds(canon, n, lockWait, &r.busy);
    if (allocatedInts.size() != n) {
        // ANTS-1490 — surface the counter-file path in the error so the
        // caller can clear a stale `.lock` sibling or inspect the file.
        // ANTS-1527 — also populate `counterPath` as a structured
        // field so callers can extract it without parsing the prose.
        // ANTS-1618 — call inspectCounter post-failure to compose a
        // state-specific message; the prior unconditional "stale .lock
        // sibling" hint misled cross-session reports when the real
        // cause was corrupt content or permission failure.
        const QString counterPath = RoadmapFoldIn::counterFilePath(canon);
        const auto ins = RoadmapFoldIn::inspectCounter(canon, n);
        r.ok = false; r.code = QStringLiteral("id_counter_failed");
        r.counterPath = counterPath;
        const QString counterPathOrUnknown = counterPath.isEmpty()
            ? QStringLiteral("(unresolvable)") : counterPath;
        QString stateHint;
        switch (ins.state) {
        case RoadmapFoldIn::CounterState::Corrupt:
            stateHint = QStringLiteral(
                "counter contains non-integer data (preview: \"%1\") "
                "— fix the file and retry").arg(ins.preview);
            break;
        case RoadmapFoldIn::CounterState::PermissionDenied:
            stateHint = QStringLiteral(
                "no read permission on counter file");
            break;
        case RoadmapFoldIn::CounterState::PathRefused:
            stateHint = QStringLiteral(
                "counter path escapes project root (symlink guard "
                "tripped — ANTS-1342)");
            break;
        case RoadmapFoldIn::CounterState::IdsExhausted:
            // ANTS-7026 — not a counter fault; a retry gets the same answer.
            // See docs/standards/mcp-error-codes.md § 2.
            r.code = QStringLiteral("id_space_exhausted");
            stateHint = QStringLiteral(
                "%1 more ids would pass 2147483647, the largest id a "
                "fold-in can write").arg(n);
            break;
        case RoadmapFoldIn::CounterState::StoreUnreadable:
            stateHint = QStringLiteral(
                "the roadmap store's highest id could not be read — the "
                "counter file is not at fault");
            break;
        case RoadmapFoldIn::CounterState::EmptyOrAbsent:
        case RoadmapFoldIn::CounterState::Ok:
            // Ok/Empty here means inspect saw a valid counter, so the
            // failure was elsewhere — flock contention or the O_EXCL
            // rename-lock fallback (ANTS-1490) both gave up after the
            // lock wait. Retain the legacy hint.
            stateHint = QStringLiteral(
                "flock + O_EXCL rename-lock both timed out — check "
                "for a stale %1.lock sibling or a concurrent fold-in")
                .arg(counterPathOrUnknown);
            break;
        }
        r.error = QStringLiteral(
            "test_audit_fold_in: allocateIds returned %1 of %2 on "
            "counter %3 — %4")
                .arg(allocatedInts.size()).arg(n)
                .arg(counterPathOrUnknown, stateHint);
        return r;
    }
    // ANTS-3473 — stamp the project's own ID prefix (sniffed from ROADMAP.md),
    // not a hardcoded "ANTS", so a fold-in into e.g. a FIBR-NNNN roadmap
    // allocates FIBR-<n>, matching what roadmap_log op:append does in the same
    // project. Falls back to "ANTS" on a greenfield/absent roadmap.
    // ANTS-3498 — an explicit, pre-validated id_prefix override wins over the
    // sniff (parity with roadmap_log op:append).
    const QString idPrefix = req.idPrefix.isEmpty()
        ? RoadmapFoldIn::sniffIdPrefix(canon)
        : req.idPrefix;
    QStringList allocated;
    for (int v : allocatedInts) {
        allocated.append(RoadmapFoldIn::renderId(idPrefix, v));
    }
    r.allocatedIds = allocated;
    // Render per-finding bullets (headlines validated above, pre-allocation).
    for (int i = 0; i < n; ++i) {
        const QJsonObject f = req.actionable.at(i).toObject();
        const auto field = [&f](const char *key) {
            return f.value(QLatin1String(key)).toString().simplified();
        };
        bs << "- 📋 [" << allocated.at(i) << "] **"
           << headlines.at(i) << ".**\n"
           << "  - File: " << field("file")
           << ":" << f.value(QStringLiteral("line")).toInt() << "\n"
           << "  - Dimension: " << field("dimension") << "\n"
           << "  - Severity: " << field("severity") << "\n"
           << "  - Fix: " << field("fix") << "\n";
    }
    bs.flush();
    // Single insertBlock per call (INV-3), under the active release
    // heading; a dry run also previews the would-be IDs in r.allocatedIds.
    return insertFoldInBlock(std::move(r), canon, block, n, req.dryRun,
                             lockWait);
}


// ANTS-4445 — see the header for why this is additive rather than an
// extension of synthesize()'s histogram walk.
QJsonArray parseActionableFindings(const QStringList &reports) {
    // `- [SEV] file:line — description`, the shape testAuditSystemPrompt
    // asks for. The separator is an em dash there, but a model asked for one
    // routinely writes a hyphen or an en dash, so all three are accepted:
    // rejecting a finding over its punctuation would reproduce the silent
    // empty-array failure this fixes.
    //
    // `\S+` before the colon is greedy, so a path that itself contains a
    // colon keeps all of it and only the trailing :<digits> is the line.
    static const QRegularExpression findingRx(
        QStringLiteral("^\\s*-\\s*\\[") + QLatin1String(kSeverityTags) +
        QStringLiteral("\\]\\s*(\\S+):(\\d+)\\s*(?:—|–|--|-)\\s*(.+?)\\s*$"));
    static const QRegularExpression headerRx(
        QStringLiteral("^#{2,3}\\s+(.+?)\\s*$"));
    // Trailing `(N)` count in `## \U0001F9EA Naming (7)`.
    static const QRegularExpression trailingCountRx(
        QStringLiteral("\\s*\\(\\d+\\)\\s*$"));

    QJsonArray out;
    for (const QString &report : reports) {
        QString curDim;
        const QStringList lines = report.split(QChar('\n'));
        for (const QString &line : lines) {
            const QRegularExpressionMatch h = headerRx.match(line);
            if (h.hasMatch()) {
                QString text = h.captured(1);
                text.remove(trailingCountRx);
                // A header naming no known dimension keeps its own text, so
                // a finding under it still carries a dimension.
                const QString knownDim = dimensionInHeader(text);
                curDim = knownDim.isEmpty() ? text.trimmed() : knownDim;
                continue;
            }
            const QRegularExpressionMatch m = findingRx.match(line);
            if (!m.hasMatch()) continue;
            const QString summary = m.captured(4).trimmed();
            if (summary.isEmpty()) continue;   // no headline -> foldIn refuses
            QJsonObject f;
            f[QStringLiteral("dimension")] = curDim;
            f[QStringLiteral("severity")]  = canonicalSeverity(m.captured(1));
            f[QStringLiteral("file")]      = m.captured(2);
            f[QStringLiteral("line")]      = m.captured(3).toInt();
            f[QStringLiteral("summary")]   = summary;
            out.append(f);
        }
    }
    return out;
}

}  // namespace TestAuditEngine
