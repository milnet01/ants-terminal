// ANTS-1351 — server-side audit runner.
//
//   * QProcess + QEventLoop multiplexer (§ 2.5)
//   * Runs on the caller's worker thread; an aggregate concurrency cap
//     refuses with server_busy (auditrunner.h, ANTS-3612)
//   * PathValidation on caller_cwd (INV-2)
//   * Env scrub allowlist/blocklist (INV-10)
//   * Absolute-path tool resolution via QStandardPaths::findExecutable
//     with 60 s TTL cache (INV-10)
//   * Per-tool wall-clock cap with SIGTERM/SIGKILL (INV-5)
//   * Aggregate cap of min(N*cap*1.5, 900 s) (INV-1; ANTS-3585)
//   * kExclusions list, built on AuditEngine's (INV-6)
//   * Per-call SARIF path (INV-12)
//   * Per-sample 256 B message cap + bottom-up trim cascade (INV-13)
//   * `scope:"since-tag:<X>"` argv-safe (INV-15)
//   * `cap_per_tool_seconds` + `top_findings_count` range check (INV-16)
//
// ANTS-1870 — the v2 per-finding parser landed: parseToolOutput now
// materialises the FULL `findings[]` set (each with its fp), writeSarif
// emits per-finding result entries from it (with a carry-forward run
// under since-last-run), and the runner computes a precise added/removed/
// carried-forward delta against the prior run's findings sidecar.
//
// Out of scope (logged as roadmap follow-up):
//   * Cross-tool finding correlation (cppcheck + clazy reporting the same
//     underlying defect as one) — each tool diffs within its own checkId
//     namespace (ANTS-1870 § 5).
//   * `.audit_suppress` — still GUI-only. It is keyed by the line-grain
//     `Finding::dedupKey` the runner never materialises, and the
//     drift-resilient learned-FP ledger (ANTS-1820) supersedes it here.
//     (`.audit_allowlist.json` IS applied as of ANTS-3615, through the
//     shared AuditEngine loader/matcher — hardening included.)
//   * Line-precise finding identity — the fingerprint is line-insensitive
//     by design (ANTS-1820 / ANTS-1870 § 2.2).
//
// All of the v1 scope above honours the spec's INV anchors via
// source-scrape; behavioural tests cover env scrub + cap timing.

#include "auditrunner.h"

#include <QSet>

#include "auditcache.h"     // ANTS-1555
#include "auditcachedir.h"
#include "auditdelta.h"     // ANTS-1870 since-last-run findings delta
#include "auditscope.h"     // ANTS-1504 changed-file resolver
#include "auditengine.h"    // ANTS-1576 buildVcsProvenanceBlock
#include "auditproject.h"   // ANTS-1449 the project's quiet rules
#include "auditfpledger.h"  // ANTS-1820 learned-FP ledger (headless gap)
#include "featurecoverage.h"  // ANTS-3605 in-process drift lanes (GUI parity)
#include "secureio.h"       // setOwnerOnlyPerms — 0600 on SARIF/HTML
#include "secretredact.h"   // ANTS-2188 scrub secret shapes from raw output
#include "processgroup.h"   // ANTS-5038 stop a tool's whole process tree
#include "projectsettings.h"
#include "utf8cut.h"
#include "workerthread.h"   // kQuitWaitMs

#include <QCoreApplication>
#include <QDateTime>
#include <QDeadlineTimer>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPair>          // ANTS-3706 parse-failure (file, tool) sort key
#include <QProcess>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QStandardPaths>
#include <QString>
#include <QTextStream>
#include <QUuid>
#include <QTimer>

#include <algorithm>      // ANTS-3706 std::sort over the detail keys
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>

namespace AuditRunner {

namespace {

// ───────────────────────────── ANTS-1351-INV-1 ──
// kAggregateCapMs (900'000) now lives in auditrunner.h — ANTS-3611 promoted
// it to the public header so the MCP layer's stale-slot reap windows derive
// from it instead of re-hardcoding a stale copy. Used unqualified below; the
// enclosing `namespace AuditRunner` resolves it.
constexpr int kCapPerToolMin             = 5;
// ANTS-3585 — raised from 60 so a big C/C++ sweep (cppcheck on a 193-file
// tree with an 8,900-line TU) can finish instead of false-timing-out. Opt-in
// per request; the default (30 s, in auditrunner.h) is unchanged.
constexpr int kCapPerToolMax             = 300;
// (Default 30 s is encoded in auditrunner.h struct initialiser.)
constexpr int kTopFindingsMin            = 0;
constexpr int kTopFindingsMax            = 100;
// ───────────────────────────── ANTS-1351-INV-9 (ANTS-3612) ──
// Aggregate concurrency cap. The v1 contract promised an `m_auditPool`
// worker pool that was never built, so N audits against N DIFFERENT project
// roots each spawned an ad-hoc QThread with no aggregate ceiling — the
// per-root in-flight gate only stops a SECOND run on the SAME root, and the
// async job registry allows 16. One sweep's external tools peak around
// 1.9 GiB RSS, so 16 concurrent sweeps is ~30 GiB: a live OOM path on a
// 32 GiB host.
//
// The cap lives HERE rather than at the MCP dispatch site so every caller
// (sync verb, async job worker, any future CLI) inherits it from the engine.
// It is deliberately a flat 2, NOT the spec's old `max(2, nproc/8)`: the
// binding resource is RAM per concurrent tool-set, not cores, and nproc/8 on
// a many-core host would authorise a memory footprint the host cannot hold.
// Two concurrent sweeps ≈ 3.8 GiB tool-side. (The spec's § 6 budget adds a
// concurrent build on top: ≈ 6.3 GiB common, ≈ 8.1 GiB worst case on the
// 12-core reference host — the older "~5 GiB ceiling" figure is retired.)
constexpr int kMaxConcurrentRuns         = 2;
int            g_activeRuns = 0;
std::mutex     g_activeRunsMutex;

bool runSlotTryAcquire() {
    std::lock_guard<std::mutex> lk(g_activeRunsMutex);
    if (g_activeRuns >= kMaxConcurrentRuns) return false;
    ++g_activeRuns;
    return true;
}

void runSlotRelease() {
    std::lock_guard<std::mutex> lk(g_activeRunsMutex);
    if (g_activeRuns > 0) --g_activeRuns;
}

}  // namespace (reopened below)

int internal::setActiveRunsForTest(int n) {
    std::lock_guard<std::mutex> lk(g_activeRunsMutex);
    const int old = g_activeRuns;
    g_activeRuns = n;
    return old;
}

namespace {
// RAII so every `return r;` below the acquisition frees the slot — runAudit
// has ~20 early-return paths and a leaked slot bricks the cap permanently.
struct RunSlotGuard {
    bool held = false;
    ~RunSlotGuard() { if (held) runSlotRelease(); }
};

// ───────────────────────────── ANTS-1351-INV-5 ──
constexpr int kKillGraceMs               = 2'000;
// ───────────────────────────── ANTS-1351-INV-10 ──
constexpr int kToolResolveCacheTtlMs     = 60'000;
// ───────────────────────────── ANTS-1351-INV-13 ──
constexpr int kSampleMessageMaxBytes     = 256;
constexpr int kEnvelopeSoftCapBytes      = 18 * 1024;
constexpr int kEnvelopeHardCapBytes      = 20 * 1024;
constexpr int kSamplesPerToolDefault     = 10;
// SARIF v2.1.0 reserves nothing useful below 10K findings; cap per
// ANTS-1351 v4 § 6 SARIF cap.
constexpr int kSarifFindingsMax          = 10'000;
// ANTS-5085 — one tool's combined stdout + stderr past this is stopped and
// reported output_too_large; the audit dialog's MAX_TOOL_OUTPUT_BYTES.
constexpr qint64 kMaxToolOutputBytes     = 64LL * 1024 * 1024;
// ANTS-5085 — the raw-output excerpt a SARIF notification carries, per tool.
constexpr int kSarifNotificationMaxChars = 64 * 1024;

// ───────────────────────────── ANTS-1351-INV-6 (kExclusions) ──
// Hardcoded — see § 8 decision "Exclusion list hardcoded in engine".
// ANTS-3394 — wired into the whole-tree (non-scoped) invocation of each
// find-everything tool via toolExclusionArgs(), so a scope:"full" sweep is
// not drowned in build-output / vendored noise.
// ANTS-6199 — the GUI audit's set (AuditEngine::excludedDirGlobs()) plus
// names only this run skips. Those stay out of the shared list because the
// GUI's grep --exclude-dir matches at any depth and would skip a source
// folder such as src/data/.
const QStringList &kExclusions() {
    static const QStringList v = [] {
        QStringList s = AuditEngine::excludedDirGlobs();
        s += {QStringLiteral("_build"), QStringLiteral("logs"),
              QStringLiteral("data"),   QStringLiteral("database"),
              QStringLiteral("env")};
        return s;
    }();
    return v;
}

// ANTS-3710 — the tools that can be told to skip a path on a whole-tree
// run. Anything absent here CANNOT honour `exclude_paths` and is reported in
// `exclude_paths_ignored_by`: gitleaks filters via its generated --config
// (ANTS-2016), and clazy/clang-tidy run off the compile DB. shellcheck's file
// list is built with them left out (ANTS-7984, shellScriptsImpl). Kept
// adjacent to toolExclusionArgs so a new branch below and this list cannot
// drift apart.
const QStringList &kExclusionCapableTools() {
    static const QStringList v = {
        QStringLiteral("cppcheck"), QStringLiteral("ruff"),
        QStringLiteral("bandit"),   QStringLiteral("semgrep"),
        QStringLiteral("trivy"),    QStringLiteral("mypy"),
        QStringLiteral("shellcheck"), QStringLiteral("eslint"),
        QStringLiteral("deptry"), QStringLiteral("vulture"), QStringLiteral("typos"),
        QStringLiteral("actionlint"), QStringLiteral("zizmor"),
    };
    return v;
}

// ANTS-3394 — per-tool exclusion flags for the whole-tree (non-scoped)
// invocation of each find-everything tool, built from kExclusions() so the
// dir set stays single-source. Scoped invocations already narrow to an
// explicit changed-file list and get NO exclusions (those files were chosen
// on purpose).
//
// .gitignore: ruff and semgrep honour it by default (no flag needed); the
// explicit set is what covers the gitignore-unaware tools (bandit, mypy,
// trivy). A caller who really wants to audit a build tree can pass `paths`
// (a scoped invocation), which bypasses these entirely.
//
// ANTS-3710 — `extra` is the caller's exclude_paths. They join the hardcoded
// set for the tools that already had a branch, and drive a cppcheck branch
// that deliberately does NOT exist for the hardcoded set: cppcheck scans
// `src/` (or `.` on a flat layout) and adding the build-output names to it
// unasked would change behaviour for every existing caller. A caller-supplied
// exclusion is asked for, so it applies.
QStringList toolExclusionArgs(const QString &tool,
                              const QStringList &extra = {}) {
    const QStringList dirs = kExclusions() + extra;
    if (tool == QLatin1String("cppcheck")) {
        // cppcheck -i <path> drops a dir or file from the scan. Caller
        // entries only — see above.
        QStringList a;
        for (const QString &d : extra)
            a += {QStringLiteral("-i"), d};
        return a;
    }
    if (tool == QLatin1String("ruff"))
        // ruff --extend-exclude ADDS to the default + .gitignore excludes.
        return {QStringLiteral("--extend-exclude"),
                dirs.join(QLatin1Char(','))};
    // ANTS-7200 — the dialog's formatter, fed this wider set.
    if (tool == QLatin1String("bandit"))
        return AuditEngine::banditExcludeArgs(dirs);
    if (tool == QLatin1String("semgrep"))
        return AuditEngine::semgrepExcludeArgs(dirs);
    if (tool == QLatin1String("trivy")) {
        // trivy --skip-dirs takes a glob; `**/<name>` skips the dir anywhere.
        QStringList a;
        for (const QString &d : dirs)
            a += {QStringLiteral("--skip-dirs"), QStringLiteral("**/") + d};
        // ANTS-8094 — a caller's entry can name a file.
        for (const QString &x : extra)
            a += {QStringLiteral("--skip-files"), QStringLiteral("**/") + x};
        return a;
    }
    if (tool == QLatin1String("eslint")) {
        QStringList a = AuditEngine::eslintExcludeArgs(kExclusions());
        // A caller's entry is a path from the root, not a name at any depth.
        for (const QString &x : extra)
            a += {QStringLiteral("--ignore-pattern"), x};
        return a;
    }
    if (tool == QLatin1String("mypy")) {
        // mypy --exclude is one regex matched against each file path. A
        // glob's `*` (build-*) stays inside one path segment.
        const auto anyOf = [](const QStringList &names) {
            QStringList escaped;
            for (const QString &d : names)
                escaped += QRegularExpression::escape(d).replace(
                    QStringLiteral("\\*"), QStringLiteral("[^/]*"));
            return QStringLiteral("(^|/)(") + escaped.join(QLatin1Char('|'))
                   + QLatin1Char(')');
        };
        QString rx = anyOf(kExclusions()) + QLatin1Char('/');
        // ANTS-8094 — a caller's entry can name a file, which nothing follows.
        if (!extra.isEmpty())
            rx += QLatin1Char('|') + anyOf(extra) + QStringLiteral("(/|$)");
        return {QStringLiteral("--exclude"), rx};
    }
    return {};
}

// ───────────────────────────── ANTS-1351-INV-10 (env policy) ──
const QStringList &kEnvAllowlist() {
    static const QStringList v = {
        QStringLiteral("PATH"),
        QStringLiteral("HOME"),
        QStringLiteral("USER"),
        QStringLiteral("LANG"),
        QStringLiteral("TERM"),
        QStringLiteral("TMPDIR"),
        QStringLiteral("XDG_CACHE_HOME"),
        // LC_* matched via prefix below.
    };
    return v;
}

const QStringList &kEnvBlocklist() {
    static const QStringList v = {
        QStringLiteral("SUDO_ASKPASS"),
        QStringLiteral("SSH_AUTH_SOCK"),
        QStringLiteral("GH_TOKEN"),
        QStringLiteral("OPENAI_API_KEY"),
        QStringLiteral("ANTHROPIC_API_KEY"),
        // AWS_* matched via prefix below.
    };
    return v;
}

}  // namespace

const QStringList &kKnownTools() {
    static const QStringList v = {
        QStringLiteral("cppcheck"),
        QStringLiteral("clazy"),
        QStringLiteral("clang-tidy"),   // ANTS-1512 — scoped-check mode
        QStringLiteral("ruff"),
        QStringLiteral("bandit"),
        QStringLiteral("semgrep"),
        QStringLiteral("gitleaks"),
        QStringLiteral("trivy"),
        QStringLiteral("shellcheck"),
        QStringLiteral("eslint"),       // ANTS-7860
        QStringLiteral("mypy"),
        QStringLiteral("zizmor"), QStringLiteral("actionlint"), QStringLiteral("vulture"),
        QStringLiteral("deptry"), QStringLiteral("typos"), QStringLiteral("pip-audit"),
    };
    return v;
}

// ANTS-3418 — tools auto-selected when the caller omits `tools`.
// Only named runs use deptry, typos, pip-audit, eslint and mypy.
// ESLint runs the project's own config
// and plugins as code, so it runs only when named (ANTS-7860); a default
// sweep says so (internal::eslintSkipReason). As for mypy: the audit runner invokes tools deps-less (no
// `uv sync` / venv), so a full-sweep mypy emits dozens of import-not-found /
// import-untyped false positives on any project that imports third-party
// libraries (the project's REAL deps-installed `uv run mypy`, run in CI and
// pre-commit, is clean). A deps-less mypy adds no signal, only noise that
// dominates every sweep's raw count. mypy stays a KNOWN tool — an explicit
// `tools:["mypy"]` still runs — it is just no longer auto-detected. Like
// ESLint, a named mypy runs code the project's config points it at.
const QStringList &kAutoDetectTools() {
    static const QStringList v = [] {
        QStringList t = kKnownTools();
        t.removeAll(QStringLiteral("mypy"));
        t.removeAll(QStringLiteral("eslint"));
        t.removeAll(QStringLiteral("deptry"));
        t.removeAll(QStringLiteral("typos"));
        t.removeAll(QStringLiteral("pip-audit"));
        return t;
    }();
    return v;
}

namespace {

// ANTS-1512 — tools that honour the `checks` filter. Other tools that
// receive `checks` refuse with `bad_args` rather than silently ignore
// them — silent-ignore is a footgun (caller assumes their narrow scope
// is applied; gets a full run instead).
bool toolHonoursChecks(const QString &tool) {
    return tool == QLatin1String("clang-tidy");
}

// ANTS-1456 cold-eyes follow-up — per-arg argv-injection guard, same
// shape as isScopeTagSafe() (ANTS-1351-INV-15): an allowlist of safe
// chars, a length cap, and an explicit reject of `-o`/`-O`. It guards the
// caller's `paths` and `exclude_paths`. ANTS-5045 removed the project-side
// argv override it was first written for: a cloned project could use that
// override to make a tool write any file or run code.
bool isAuditArgSafe(const QString &arg) {
    if (arg.isEmpty() || arg.size() > 256) return false;
    static const QRegularExpression rx(
        QStringLiteral("^[A-Za-z0-9._/=:,+@~\\-]+$"));
    if (!rx.match(arg).hasMatch()) return false;
    if (arg == QLatin1String("-o") || arg == QLatin1String("-O"))
        return false;
    return true;
}

// ANTS-1512 — per-check sanitiser. Check IDs look like
// `bugprone-integer-division`, `clang-analyzer-core.*`,
// `-readability-magic-numbers` (the leading `-` opts a check OUT in
// clang-tidy's --checks syntax). Allowlist is intentionally tight to
// keep this an argv-injection chokepoint.
bool isAuditCheckSafe(const QString &check) {
    if (check.isEmpty() || check.size() > 128) return false;
    static const QRegularExpression rx(
        QStringLiteral("^-?[A-Za-z0-9_*.,-]+$"));
    if (!rx.match(check).hasMatch()) return false;
    return true;
}

// ANTS-2185 — make a scoped positional safe to hand to a child tool as
// an argument. A path that begins with `-` (a file named e.g. `-rf.cpp`
// in a hostile-clone tree) would otherwise be parsed as a FLAG by the
// tool (argv option-injection). Prefixing `./` makes it unambiguously a
// path for every tool we spawn. Only relative, dash-leading names are
// rewritten — absolute paths and ordinary relative paths pass through
// byte-identical, so the since-last-run findings delta keeps matching
// them across runs. A `--` end-of-options separator is deliberately NOT
// used: ruff/bandit/shellcheck/mypy append flags AFTER the path list,
// and everything after `--` would be swallowed as a positional.
// ANTS-6447 — a leading `@` is rewritten too: clang-tidy, gcc and javac
// read `@file` as a response file of further options.
QString flagSafeScopedPathImpl(const QString &p) {
    return p.startsWith(QLatin1Char('-')) || p.startsWith(QLatin1Char('@'))
               ? QStringLiteral("./") + p
               : p;
}

// Per-tool argv builder. v1 uses minimal sane defaults (parallel to
// the /audit skill's step 5). ANTS-1456 — `src/` existence is
// auto-detected so flat-layout projects (RetroArch et al.) no longer
// pass `-I src/` against a missing directory and silently parse no
// sources.
// ANTS-3710 — true when project-relative `p` is one of `paths` or
// lies under one, at a path-segment boundary so "src/vendor" does not also
// swallow "src/vendorish.c".
bool isUnderAnyPath(const QString &p, const QStringList &paths) {
    for (const QString &x : paths) {
        const QString pre = x.endsWith(QLatin1Char('/')) ? x : x + QLatin1Char('/');
        if (p == x || p.startsWith(pre)) return true;
    }
    return false;
}

// The files under project-relative folder `rel` ("" is the root), skipping
// what a whole-tree tool run skips: kExclusions() folders at any depth,
// folders git ignores, the caller's exclude_paths, and folder symlinks.
void collectFiles(const QString &projectRoot, const QString &rel,
                  const QStringList &excludePaths, const QStringList &gitIgnored,
                  QStringList &out) {
    static const QList<QRegularExpression> excludedNames = [] {
        QList<QRegularExpression> v;
        for (const QString &glob : kExclusions())
            v.append(QRegularExpression(
                QRegularExpression::wildcardToRegularExpression(glob)));
        return v;
    }();
    const QDir dir(rel.isEmpty() ? projectRoot : projectRoot + QLatin1Char('/') + rel);
    const QFileInfoList entries = dir.entryInfoList(
        QDir::Files | QDir::Dirs | QDir::Hidden | QDir::NoDotAndDotDot, QDir::Name);
    for (const QFileInfo &fi : entries) {
        const QString path = rel.isEmpty() ? fi.fileName()
                                           : rel + QLatin1Char('/') + fi.fileName();
        if (isUnderAnyPath(path, excludePaths)) continue;
        if (fi.isDir()) {
            if (fi.isSymLink()
                || AuditEngine::inIgnoredDir(path + QLatin1Char('/'), gitIgnored)
                || std::any_of(excludedNames.cbegin(), excludedNames.cend(),
                               [&fi](const QRegularExpression &re) {
                                   return re.match(fi.fileName()).hasMatch();
                               }))
                continue;
            collectFiles(projectRoot, path, excludePaths, gitIgnored, out);
        } else {
            out.append(path);
        }
    }
}

// ANTS-7984 — shellcheck reads only files: handed a folder it prints
// "openBinaryFile: inappropriate type (is a directory)" and an empty list.
// So each folder in `targets` (the whole project when there are none)
// becomes the shell scripts under it, and a file target is kept when it is
// one. Every path is project-relative and passes isAuditArgSafe.
QStringList shellScriptsImpl(const QString &projectRoot,
                             const QStringList &targets,
                             const QStringList &excludePaths,
                             const QStringList &gitIgnored) {
    QStringList files;
    if (targets.isEmpty())
        collectFiles(projectRoot, QString(), excludePaths, gitIgnored, files);
    for (const QString &t : targets) {
        const QFileInfo fi(QDir(projectRoot).filePath(t));
        const QString rel = QDir(projectRoot).relativeFilePath(fi.absoluteFilePath());
        if (fi.isDir())
            collectFiles(projectRoot, rel == QLatin1String(".") ? QString() : rel,
                         excludePaths, gitIgnored, files);
        else
            files.append(t);
    }
    QStringList safe;
    for (const QString &p : AuditScope::filterForTool(files, QStringLiteral("shellcheck")))
        if (isAuditArgSafe(p)) safe.append(p);
    safe.removeDuplicates();
    return safe;
}

QStringList toolArgv(const QString &tool, const QString &projectRoot,
                     const QStringList &scopedPaths = {},
                     const QStringList &scopedChecks = {},
                     const QString &gitleaksConfig = {},
                     const QStringList &excludePaths = {}) {  // ANTS-3710
    // ANTS-2185 — guard every scoped positional against argv
    // option-injection before it reaches any tool branch's bare append.
    // This is the single chokepoint where positionals (from the resolved
    // scope set OR the `req.paths` fallback) become child argv.
    QStringList scoped;
    scoped.reserve(scopedPaths.size());
    for (const QString &p : scopedPaths)
        scoped += flagSafeScopedPathImpl(p);
    if (tool == "zizmor")
        return QStringList{"--offline", "--format=json-v1", "--no-exit-codes"}
            + scoped;
    if (tool == "actionlint")
        return QStringList{"-format", "{{json .}}"} + scoped;
    if (tool == "pip-audit")
        return {"-r", "requirements.txt", "-f", "json", "--disable-pip", "--no-deps"};
    if (tool == "deptry")
        return QStringList{".", "--json-output", "/dev/stdout"}
            + AuditEngine::checkerExclusions(tool, kExclusions() + excludePaths);
    if (tool == "typos" || tool == "vulture") {
        QStringList args = tool == "typos" ? QStringList{"--format", "json"}
                                           : QStringList{"--min-confidence", "80"};
        if (tool == "vulture" && !scoped.isEmpty()) return args + scoped;
        return args + AuditEngine::checkerExclusions(tool, kExclusions() + excludePaths, projectRoot)
            + (scoped.isEmpty() ? QStringList{"."} : scoped);
    }
    // ANTS-1456 — auto-detect src/ for flat-layout projects.
    const bool hasSrcDir = QFileInfo(
        projectRoot + QLatin1String("/src")).isDir();
    const QString srcRoot = hasSrcDir
        ? QStringLiteral("src")
        : QStringLiteral(".");
    if (tool == QLatin1String("cppcheck")) {
        // ANTS-2182 — hardened base flags. Suppress the include-resolution
        // categories that flood the MCP audit path (missingIncludeSystem
        // etc.) — mirrors the in-app AuditDialog suppress set, and is the
        // no-compile-DB fallback that keeps the result usable without one.
        // ANTS-4094 — `--library=qt` is gated on the project actually being
        // Qt. It teaches cppcheck that `emit` / `signals` / `slots` are
        // keywords: required on a Qt codebase, and destructive off one, where
        // an ordinary identifier named `emit` fails the parse and the entire
        // translation unit silently loses coverage while the sweep still
        // reports a clean-looking total. The in-app dialog has always gated
        // it (auditdialog.cpp `qtLib`); only this headless argv hardcoded it.
        QStringList args;
        if (AuditEngine::projectUsesQt(projectRoot))
            args += QStringLiteral("--library=qt");
        args += {QStringLiteral("--enable=all"),
                            QStringLiteral("--std=c++20"),
                            QStringLiteral("--quiet"),
                            QStringLiteral("--inline-suppr"),
                            QStringLiteral("--suppress=missingInclude"),
                            QStringLiteral("--suppress=missingIncludeSystem"),
                            QStringLiteral("--suppress=unmatchedSuppression"),
                            QStringLiteral("--suppress=unknownMacro"),
                            QStringLiteral("--suppress=invalidSuppression")};
        // ANTS-1512 — a narrowed (since-last-run) scope wants exactly those
        // files; it bypasses the whole-project compile DB on purpose.
        if (!scoped.isEmpty()) {
            args += QStringLiteral("-I");
            args += srcRoot;
            args += scoped;
            return args;
        }
        // ANTS-2182 — full run: drive cppcheck off the compile DB when one
        // exists so it resolves Qt system headers + per-TU flags from the
        // build (kills the missingIncludeSystem flood AND the `namespace X {`
        // mis-parsed-as-C syntaxErrors). Fall back to the src/ scan otherwise.
        const QString compileDb = AuditEngine::resolveCompileCommands(projectRoot);
        // ANTS-3710 — caller exclusions, before the scan target. `-i` is
        // honoured against both a --project= DB and a plain directory scan,
        // and the flat-layout case (srcRoot == ".") is exactly the one that
        // otherwise walks a vendored dependency tree.
        args += toolExclusionArgs(tool, excludePaths);
        if (!compileDb.isEmpty()) {
            args += QStringLiteral("--project=") + compileDb;
        } else {
            args += QStringLiteral("-I");
            args += srcRoot;
            args += srcRoot;
        }
        return args;
    }
    if (tool == QLatin1String("clazy")) {
        // ANTS-2182 — resolve the compile DB via the shared probe (build/,
        // build-fast/, …) instead of a hardcoded build/ path: clazy returns
        // 0 findings against a non-existent -p target when the DB lives in
        // an iteration tree like build-fast/.
        // ANTS-7261 — -p takes the build folder ("-p <build-path>"), as for
        // clang-tidy below.
        const QString compileDb = AuditEngine::resolveCompileCommands(projectRoot);
        QStringList args = {QStringLiteral("-checks=level1"),
                            QStringLiteral("-p"),
                            compileDb.isEmpty()
                                ? projectRoot + QLatin1String("/build")
                                : QFileInfo(compileDb).absolutePath()};
        // ANTS-1504 — narrowing scopes append the changed source files;
        // clazy-standalone takes source positionals like clang-tidy.
        if (!scoped.isEmpty()) args += scoped;
        return args;
    }
    // ANTS-1512 — clang-tidy scoped invocation. With no paths the tool
    // prints its usage banner; ANTS-3846's banner check marks that parse
    // aborted, which runAudit reports as "crashed".
    if (tool == QLatin1String("clang-tidy")) {
        // ANTS-2182 — clang-tidy -p takes the build DIR holding
        // compile_commands.json; resolve it via the shared probe rather than
        // hardcoding build/.
        const QString compileDb = AuditEngine::resolveCompileCommands(projectRoot);
        const QString tidyBuildDir = compileDb.isEmpty()
            ? projectRoot + QLatin1String("/build")
            : QFileInfo(compileDb).absolutePath();
        QStringList args = {QStringLiteral("-p"), tidyBuildDir};
        if (!scopedChecks.isEmpty()) {
            // clang-tidy --checks syntax: comma-joined, leading `-`
            // opts a check OUT. Build the joined value here; the
            // outer runner has already validated each entry.
            args += QStringLiteral("--checks=-*,") + scopedChecks.join(QChar(','));
        }
        if (!scoped.isEmpty()) args += scoped;
        return args;
    }
    // ANTS-1504 — the file-oriented tools below take the narrowed file set
    // (when non-empty) in place of their default whole-tree target.
    if (tool == QLatin1String("ruff")) {
        // A project config may ask for fixes, which rewrite the source.
        QStringList args = {QStringLiteral("check"), QStringLiteral("--no-fix"),
                            QStringLiteral("--no-fix-only")};
        if (!scoped.isEmpty()) args += scoped;
        else { args += QStringLiteral("."); args += toolExclusionArgs(tool, excludePaths); }
        args += QStringLiteral("--output-format=json");
        return args;
    }
    if (tool == QLatin1String("bandit")) {
        QStringList args;
        if (!scoped.isEmpty()) args += scoped;  // explicit files
        else {
            args += {QStringLiteral("-r"), srcRoot};       // recurse src dir
            args += toolExclusionArgs(tool, excludePaths);               // ANTS-3394
        }
        args += {QStringLiteral("-f"), QStringLiteral("json"),
                 QStringLiteral("-ll")};
        return args;
    }
    if (tool == QLatin1String("semgrep")) {
        QStringList args = {QStringLiteral("--json"),
                            QStringLiteral("--timeout"),
                            QStringLiteral("60"),
                            QStringLiteral("--metrics=off"),
                            QStringLiteral("--config"),
                            QStringLiteral("p/security-audit")};
        if (!scoped.isEmpty()) args += scoped;
        else { args += QStringLiteral("."); args += toolExclusionArgs(tool, excludePaths); }
        return args;
    }
    if (tool == QLatin1String("gitleaks")) {
        QStringList args = {QStringLiteral("detect"),
                            QStringLiteral("--no-banner"),
                            QStringLiteral("--no-git"),
                            QStringLiteral("--redact"),
                            QStringLiteral("--report-format"),
                            QStringLiteral("json"),
                            // ANTS-7983 — stdout; with no report path,
                            // gitleaks prints no report at all.
                            QStringLiteral("--report-path"),
                            QStringLiteral("-")};
        // ANTS-2016 — the allowlist config prunes build/ + .audit_cache/
        // from the --no-git filesystem walk (those dirs are .gitignored, so
        // gitleaks would otherwise scan multi-GB of build output + archived
        // audit JSON). Empty path = config write failed → run unfiltered.
        if (!gitleaksConfig.isEmpty())
            args << QStringLiteral("--config") << gitleaksConfig;
        return args;
    }
    if (tool == QLatin1String("trivy")) {
        // trivy fs is never file-scoped (it skips under narrowing), so it
        // always scans the whole tree — the exclusion set keeps it off the
        // build-output / media dirs that make it choke (ANTS-3394).
        // --config "" loads no config file: trivy reads the project's
        // trivy.yaml otherwise, whose `output` key names a file to overwrite.
        QStringList args = {QStringLiteral("fs"),
                            QStringLiteral("--config"),
                            QString(),
                            QStringLiteral("--scanners"),
                            QStringLiteral("vuln,secret"),
                            QStringLiteral("--severity"),
                            QStringLiteral("HIGH,CRITICAL"),
                            QStringLiteral("--quiet"),
                            QStringLiteral("--format"),
                            QStringLiteral("json")};
        args += toolExclusionArgs(tool, excludePaths);
        args += QStringLiteral(".");
        return args;
    }
    if (tool == QLatin1String("shellcheck")) {
        // ANTS-7984 — always a file list: runAudit hands shellcheck the
        // shell scripts its scope covers (shellScriptsImpl), and skips it
        // when there are none.
        QStringList args = {QStringLiteral("-f"), QStringLiteral("json"),
                            QStringLiteral("-S"), QStringLiteral("warning")};
        args += scoped;
        return args;
    }
    if (tool == QLatin1String("eslint")) {
        QStringList args = {QStringLiteral("--format"), QStringLiteral("json")};
        if (!scoped.isEmpty()) args += scoped;
        else { args += QStringLiteral("."); args += toolExclusionArgs(tool, excludePaths); }
        return args;
    }
    if (tool == QLatin1String("mypy")) {
        QStringList args = {QStringLiteral("--no-color-output")};
        if (!scoped.isEmpty()) args += scoped;
        else { args += toolExclusionArgs(tool, excludePaths); args += QStringLiteral("."); }
        return args;
    }
    return {};
}

// ANTS-1351-INV-10 — TTL cache for QStandardPaths::findExecutable.
// Its age is measured on a clock that never steps back (ANTS-8094).
struct ToolResolveCacheEntry {
    QString absolutePath;
    QByteArray searchPath;
    std::chrono::steady_clock::time_point resolvedAt;
};
QHash<QString, ToolResolveCacheEntry> g_toolResolveCache;
std::mutex                            g_toolResolveCacheMutex;

QString resolveToolAbsolute(const QString &tool) {
    const QByteArray searchPath = qgetenv("PATH");
    const auto now = std::chrono::steady_clock::now();
    {
        std::lock_guard<std::mutex> lk(g_toolResolveCacheMutex);
        auto it = g_toolResolveCache.find(tool);
        // ANTS-7197 — a cached path that no longer runs (the tool moved or was
        // removed) is looked up again rather than served until the TTL ends.
        if (it != g_toolResolveCache.end() && it->searchPath == searchPath &&
            now - it->resolvedAt < std::chrono::milliseconds(kToolResolveCacheTtlMs) &&
            (it->absolutePath.isEmpty() || QFileInfo(it->absolutePath).isExecutable())) {
            return it->absolutePath;
        }
    }
    QString resolved = QStandardPaths::findExecutable(tool);
    {
        std::lock_guard<std::mutex> lk(g_toolResolveCacheMutex);
        g_toolResolveCache[tool] =
            ToolResolveCacheEntry{resolved, searchPath, now};
    }
    return resolved;
}

// ANTS-7860 — a project's own ESLint, the version its config was written for,
// comes before one on PATH. Every other tool comes from PATH.
QString resolveToolFor(const QString &tool, const QString &canonProject) {
    if (tool == QLatin1String("eslint")) {
        const QFileInfo own(canonProject + QLatin1String("/node_modules/.bin/eslint"));
        if (own.isFile() && own.isExecutable()) return own.filePath();
    }
    // `clazy` is the compiler wrapper; the standalone binary takes our arguments.
    if (tool == QLatin1String("clazy"))
        return resolveToolAbsolute(QStringLiteral("clazy-standalone"));
    return resolveToolAbsolute(tool);
}

// Build the scrubbed env for a child tool — ANTS-1351-INV-10.
QProcessEnvironment buildChildEnv() {
    const QProcessEnvironment src =
        QProcessEnvironment::systemEnvironment();
    QProcessEnvironment out;
    const QStringList keys = src.keys();
    for (const QString &k : keys) {
        // Blocklist match (exact OR AWS_* prefix).
        if (kEnvBlocklist().contains(k)) continue;
        if (k.startsWith(QLatin1String("AWS_"))) continue;
        // Allowlist match (exact OR LC_* prefix).
        const bool allowExact = kEnvAllowlist().contains(k);
        const bool allowLcPrefix = k.startsWith(QLatin1String("LC_"));
        if (allowExact || allowLcPrefix) {
            out.insert(k, src.value(k));
        }
    }
    return out;
}

// ANTS-2016 — write the throwaway gitleaks config that prunes the
// build/.audit_cache dirs from the --no-git walk. `[extend] useDefault`
// keeps the full default secret-rule pack; `[allowlist] paths` are regexes
// gitleaks (≥ 8) checks against each path before reading it, so the walk
// itself is pruned (verified 68 s → ~3 s on this repo). Returns the config
// path, or {} on any write failure — the caller then runs gitleaks
// unfiltered (slow, but never broken).
QString writeGitleaksExcludeConfig(const QString &canonProject) {
    static const char kToml[] =
        "[extend]\n"
        "useDefault = true\n"
        "[allowlist]\n"
        "paths = [\n"
        "  '''(^|/)build(-[A-Za-z0-9._-]+)?/''',\n"
        "  '''(^|/)\\.audit_cache/''',\n"
        "]\n";
    const QString dir = AuditCacheDir::path(canonProject);
    if (!ensurePrivateDir(dir)) return {};  // ANTS-5085 — 0700, no umask window
    // Lives under the allowlisted .audit_cache/ dir, so it never scans itself.
    QSaveFile f(dir + QLatin1String("/.gitleaks-audit-run.toml"));
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return {};
    if (f.write(kToml, static_cast<qint64>(sizeof(kToml) - 1)) < 0) return {};
    if (!f.commit()) return {};
    return f.fileName();
}

// ANTS-1351-INV-15 — sanity-check the since-tag string for argv injection.
bool isScopeTagSafe(const QString &tag) {
    static const QRegularExpression rx(
        QStringLiteral("^[A-Za-z0-9._/+-]{1,128}$"));
    return rx.match(tag).hasMatch() &&
           !tag.startsWith(QLatin1Char('-'));
}

QString sessionIdToken() {
    // ANTS-1351-INV-12 — PID + start-time epoch makes the SARIF path
    // unique across server restarts (PID-reuse safe).
    static const QString sid =
        QStringLiteral("%1-%2")
            .arg(QCoreApplication::applicationPid())
            .arg(QDateTime::currentSecsSinceEpoch());
    return sid;
}

int g_fallbackSeq = 0;
std::mutex g_fallbackSeqMutex;

// ── ANTS-3614 — reap orphaned fallback artifacts.
// The PRIMARY artifacts land in `<root>/.audit_cache/` and are garbage-
// collected by AuditCache's manifest-driven reaper. The fallbacks written
// here do not: they live outside the cache dir, which that reaper refuses
// to touch by design. So every read-only-root sweep used to leak its SARIF
// (and sibling HTML) forever. Sweep them here — lazily, once per process,
// on the first fallback allocation — so the cleanup costs nothing on the
// overwhelmingly common writable-root path.
//
// Only names allocFallbackPath makes are considered (ANTS-8094: a report of the
// user's own in /tmp stays), symlinks are
// excluded (never follow a squatted link out of the directory), and in
// /tmp another user's same-named file simply fails to unlink under the
// sticky bit.
constexpr qint64 kFallbackReapAgeSecs = 7LL * 24 * 60 * 60;  // one week

}  // namespace

void internal::reapStaleFallbackArtifacts(const QString &dirPath) {
    static const QRegularExpression ours(
        QStringLiteral("\\Aaudit-\\d+-\\d+-\\d+-[0-9a-f]{16}\\.(sarif|html)\\z"));
    QDir dir(dirPath);
    if (!dir.exists()) return;
    const QDateTime cutoff =
        QDateTime::currentDateTime().addSecs(-kFallbackReapAgeSecs);
    const QFileInfoList stale = dir.entryInfoList(
        {QStringLiteral("audit-*.sarif"), QStringLiteral("audit-*.html")},
        QDir::Files | QDir::NoSymLinks);
    for (const QFileInfo &fi : stale) {
        if (fi.lastModified() < cutoff && ours.match(fi.fileName()).hasMatch())
            QFile::remove(fi.absoluteFilePath());
    }
}

namespace {

// Where a fallback artifact goes, in order of preference: the XDG cache
// (`~/.cache/Ants Terminal/audit/`, a 0700-eligible per-user directory),
// then /tmp. allocFallbackPath and the reaper both read this list.
QStringList fallbackArtifactDirs() {
    QStringList dirs;
    const QString cacheRoot =
        QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
    if (!cacheRoot.isEmpty()) dirs << cacheRoot + QLatin1String("/audit");
    dirs << QStringLiteral("/tmp");
    return dirs;
}

void reapFallbackArtifactsOnce() {
    static std::once_flag once;
    std::call_once(once, [] {
        for (const QString &dir : fallbackArtifactDirs())
            internal::reapStaleFallbackArtifacts(dir);
    });
}

// A fallback artifact path, `audit-<sid>-<seq>-<rand>.<ext>`, for when
// .audit_cache is read-only. The random tail (16 hex characters of a random
// UUID) defeats the predictable-filename pre-create attack that the older
// `/tmp/audit-<pid>-<epoch>-<seq>` scheme allowed (indie-review-2026-05-19
// audit-pipeline H2).
QString allocFallbackPath(const QString &ext) {
    std::lock_guard<std::mutex> lk(g_fallbackSeqMutex);
    reapFallbackArtifactsOnce();
    const int seq = ++g_fallbackSeq;
    const QString rand =
        QUuid::createUuid().toRfc4122().toHex().left(16);
    const QStringList dirs = fallbackArtifactDirs();
    QString dir = dirs.last();
    for (const QString &d : dirs) {
        if (QDir().mkpath(d)) { dir = d; break; }
    }
    return QStringLiteral("%1/audit-%2-%3-%4.%5")
        .arg(dir, sessionIdToken(), QString::number(seq), rand, ext);
}

// Finding count + sample extraction from raw tool output: JSON tools parse
// their document, plain-text tools go line by line.
struct ParsedOutput {
    int        rawCount = 0;
    int        suppressedCount = 0;  // ledger, allowlist and quiet-rule matches
    int        outOfScopeCount = 0;  // ignored or outside the requested files
    int        projectSkippedCount = 0;  // the project's share of outOfScopeCount
    QJsonArray packagesNotChecked;  // pip-audit dependencies with skip_reason
    QJsonArray samples;  // first N matching lines as {file,line,message,severity}
    // ANTS-1870 — the FULL per-finding set (every non-suppressed finding,
    // not just the `sampleCap` preview), each carrying its `fp`. Bounded at
    // kSarifFindingsMax; `cutFiles` holds the files of those past it.
    QJsonArray    findings;
    QSet<QString> cutFiles;
    // ANTS-3395 — a JSON-emitting tool logged a fatal abort (e.g. trivy
    // "run error: fs scan error") and produced no parseable findings doc.
    // The runner promotes this to a "crashed" status so the tool surfaces in
    // incomplete_tools[] (ANTS-2032) instead of a misleading clean run.
    bool       aborted = false;
    // ANTS-3585 — files cppcheck flagged with a frontend parse-failure id
    // (syntaxError / internalError / …): the whole TU failed to parse, so it
    // got zero real coverage. An eslint parse error counts too (ANTS-7860).
    // Vulture reports broken files separately on stderr.
    QStringList parseFailureFiles;
    // ANTS-3706 — file → "<checkId>: <first diagnostic>" for each of the above.
    QHash<QString, QString> parseFailureReasons;
};

// ANTS-3395 — tools whose findings are JSON. Their output
// must be parsed as JSON ONLY: the line-based fallback would mis-read a
// progress bar (bandit's Rich bar) or a log line (trivy's FATAL) as a
// finding. The plain-text tools (cppcheck / clazy / clang-tidy / mypy / vulture) stay
// line-based — their findings have no JSON form.
bool isJsonFindingTool(const QString &tool) {
    return tool == QLatin1String("ruff")    || tool == QLatin1String("bandit")
        || tool == QLatin1String("semgrep") || tool == QLatin1String("gitleaks")
        || tool == QLatin1String("trivy")   || tool == QLatin1String("shellcheck")
        || tool == QLatin1String("eslint") || AuditEngine::hasCheckerReport(tool);
}

// ANTS-7414 / ANTS-5857 — where each JSON tool puts a finding's fields, read
// from each tool's own output under toolArgv's flags (2026-12-18). A dotted
// key reads a nested object. A field the tool's key does not hold falls back
// to the generic names in jsonFindingField; trivy and eslint reach the parser in
// that generic shape (AuditEngine::flattenTrivyResults, flattenEslintResults). A numeric rule gets
// numericRulePrefix, so shellcheck's 2164 reads as SC2164.
struct JsonFindingKeys {
    const char *tool, *file, *message, *rule, *line, *severity, *numericRulePrefix;
};
constexpr JsonFindingKeys kJsonFindingKeys[] = {
    {"ruff",       "filename", "message",       "code",     "location.row", "",               ""},
    {"bandit",     "filename", "issue_text",    "test_id",  "line_number",  "issue_severity", ""},
    {"semgrep",    "path",     "extra.message", "check_id", "start.line",   "extra.severity", ""},
    {"gitleaks",   "File",     "Description",   "RuleID",   "StartLine",    "",               ""},
    {"shellcheck", "file",     "message",       "code",     "line",         "level",          "SC"},
};

JsonFindingKeys jsonFindingKeys(const QString &tool) {
    for (const JsonFindingKeys &k : kJsonFindingKeys)
        if (tool == QLatin1String(k.tool)) return k;
    return {"", "", "", "", "", "", ""};
}

QJsonValue jsonAt(const QJsonObject &o, const char *dottedKey) {
    if (!*dottedKey) return {};
    QJsonValue v = o;
    for (const QString &part : QString::fromLatin1(dottedKey).split(QLatin1Char('.')))
        v = v.toObject().value(part);
    return v;
}

// The tool's own key first, then the generic names, in order.
QJsonValue jsonFindingField(const QJsonObject &e, const char *toolKey,
                            std::initializer_list<const char *> generic) {
    const auto present = [](const QJsonValue &v) { return !v.isUndefined() && !v.isNull(); };
    if (const QJsonValue v = jsonAt(e, toolKey); present(v)) return v;
    for (const char *key : generic)
        if (const QJsonValue v = jsonAt(e, key); present(v)) return v;
    return {};
}

// A string, a number, or a SARIF-style {"text": …} message, as text.
QString jsonText(const QJsonValue &v) {
    if (v.isDouble()) return QString::number(static_cast<qint64>(v.toDouble()));
    if (v.isObject()) return v.toObject().value(QStringLiteral("text")).toString();
    return v.toString();
}

// Just past the bracket closing the one at `start`, or -1 when none does.
// Brackets inside a string do not count.
qsizetype jsonEnd(const QString &raw, qsizetype start) {
    int depth = 0;
    bool inString = false;
    for (qsizetype i = start; i < raw.size(); ++i) {
        const QChar c = raw.at(i);
        if (inString) {
            if (c == QLatin1Char('\\')) ++i;
            else if (c == QLatin1Char('"')) inString = false;
        } else if (c == QLatin1Char('"')) {
            inString = true;
        } else if (c == QLatin1Char('{') || c == QLatin1Char('[')) {
            ++depth;
        } else if ((c == QLatin1Char('}') || c == QLatin1Char(']')) && --depth == 0) {
            return i + 1;
        }
    }
    return -1;
}

// ANTS-3395 — extract the single top-level JSON document embedded in a
// (possibly progress-bar-prefixed / log-suffixed) tool stream: the first
// bracketed run that is valid JSON. Returns empty when no JSON
// is present (e.g. trivy aborted before emitting any). This is what lets a
// trailing Rich progress bar or log line no longer break the JSON parse and
// dump the whole tool into the line-based fallback.
QString extractJsonDocument(const QString &raw) {
    // ANTS-8093 — a log line may hold brackets too, before the document or
    // after it, so each candidate runs to its own closing bracket and is taken
    // only when it parses. The number tried is bounded, as each may be long.
    constexpr int kMaxTries = 64;
    qsizetype from = 0;
    for (int tries = 0; tries < kMaxTries; ++tries) {
        qsizetype start = from;
        while (start < raw.size() && raw.at(start) != QLatin1Char('{')
               && raw.at(start) != QLatin1Char('['))
            ++start;
        if (start >= raw.size()) return {};
        const qsizetype end = jsonEnd(raw, start);
        if (end > 0) {
            const QString doc = raw.mid(start, end - start);
            QJsonParseError err{};
            (void)QJsonDocument::fromJson(doc.toUtf8(), &err);
            if (err.error == QJsonParseError::NoError) return doc;
        }
        from = start + 1;
    }
    return {};
}

// ANTS-7860 — ESLint's report, which it prints as one line. A config or plugin
// may print lines of its own round it, brackets included ("[BABEL] Note: ..."),
// which extractJsonDocument would take in. Empty when there is no report.
QString extractEslintDocument(const QString &raw) {
    const QStringList lines = raw.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    for (const QString &line : lines)
        if (line.startsWith(QLatin1Char('['))
            && QJsonDocument::fromJson(line.toUtf8()).isArray())
            return line;
    return {};
}

// ANTS-3395 — a JSON tool that emitted NO parseable findings doc but logged a
// fatal abort. trivy's log line is `<iso-ts>\tFATAL\trun error: fs scan
// error: ...`; the combination (FATAL level + a run/scan error) means the
// scan aborted rather than ran clean. Matched conservatively (both tokens
// required) so a finding message merely containing the word "fatal" never
// trips it.
bool hasToolAbortMarker(const QString &raw) {
    static const QRegularExpression rxLevel(QStringLiteral("(^|\\s)FATAL(\\s|$)"));
    static const QRegularExpression rxErr(
        QStringLiteral("run error:|scan error"),
        QRegularExpression::CaseInsensitiveOption);
    return rxLevel.match(raw).hasMatch() && rxErr.match(raw).hasMatch();
}

// ANTS-3846 — a plain-text tool that printed its USAGE banner analysed
// nothing, and the runner used to parse that banner as findings. The audit of
// 2026-08-06 carried "clang-tidy Analysis — 92 finding(s)" whose contents were
// lines like "--help  Display available options": a tool that produced nothing
// read as coverage, which is strictly worse than the tool being absent.
//
// The exit code cannot be used. Verified 2026-09-06 on this machine:
// `clang-tidy --checks=-* a.cpp --` prints "Error: no checks enabled." plus
// the full banner and exits 0.
//
// Same shape as ANTS-3395's hasToolAbortMarker, which does this for the JSON
// tools; this is the line-based tools' equivalent, and it feeds the same
// `aborted` flag so both surface in incomplete_tools[] rather than as a clean
// run.
//
// CONSERVATIVE on purpose, because a diagnostic MESSAGE may mention usage:
// both markers are anchored at line start, and only the head of the stream is
// examined — a banner is the first thing a tool prints when it refuses to
// run, where a finding that talks about usage sits among other findings.
bool hasUsageBannerMarker(const QString &raw) {
    // A banner is emitted INSTEAD of work, so it is at the top. Eight lines is
    // slack for a leading blank or a version line.
    constexpr int kHeadLines = 8;
    static const QRegularExpression rxUsage(
        QStringLiteral("^[ \\t]*usage:"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression rxNoChecks(
        QStringLiteral("^[ \\t]*Error: no checks enabled"),
        QRegularExpression::CaseInsensitiveOption);
    // Walk only the head lines: splitting the whole stream (up to
    // kMaxToolOutputBytes) built a list of every line to read eight of.
    qsizetype pos = 0;
    for (int i = 0; i < kHeadLines && pos <= raw.size(); ++i) {
        qsizetype nl = raw.indexOf(QChar('\n'), pos);
        if (nl < 0) nl = raw.size();
        const QString l = raw.mid(pos, nl - pos);
        if (rxUsage.match(l).hasMatch() || rxNoChecks.match(l).hasMatch())
            return true;
        pos = nl + 1;
    }
    return false;
}

// ANTS-1449 — what .ants/project.json says about the audit.
struct ProjectRules {
    QList<ProjectSettings::QuietRule> quiet;  // counted as suppressed
    std::optional<QRegularExpression> skipped;  // paths not counted at all
};

ParsedOutput parseToolOutput(const QString &tool,
                             const QString &raw,
                             int sampleCap,
                             const ants::auditfp::Ledger &learnedFps,
                             // ANTS-3615 — project-local `.audit_allowlist.json`
                             // entries, empty when suppressions:"none". Applied
                             // at the same seam as the learned-FP ledger so both
                             // suppression sources share one drop point.
                             const QList<AuditEngine::AllowlistEntry> &allowlist
                                 = {},
                             // ANTS-7154 — on a whole-tree run, the folders git
                             // ignores (AuditEngine::gitIgnoredDirs) and the
                             // root a tool's absolute paths start with.
                             const QStringList &ignoredDirs = {},
                             const QString &root = {},
                             const ProjectRules &project = {},
                             const QSet<QString> &wanted = {}) {
    ParsedOutput out;
    // ANTS-7860 — ESLint reports even a clean run, so no report means it
    // stopped before checking anything, as on a config it cannot load.
    const bool eslint = tool == QLatin1String("eslint");
    if (raw.trimmed().isEmpty()) {
        out.aborted = eslint;
        return out;
    }
    // ANTS-7154 — a finding in a folder git ignores is out of scope, as the
    // audit dialog treats it (ANTS-6894). It is dropped before anything
    // counts it, as if the tool had skipped the folder.
    // A tool prints a path absolute or relative, as it was run; both are one
    // file to the fingerprint.
    const auto relPath = [&](const QString &fileStr) {
        const QString prefix = root + QLatin1Char('/');
        if (!root.isEmpty() && fileStr.startsWith(prefix))
            return fileStr.mid(prefix.size());
        return fileStr.startsWith(QLatin1String("./")) ? fileStr.mid(2) : fileStr;
    };
    const auto outOfScope = [&](const QString &fileStr) {
        if (!wanted.isEmpty() && !wanted.contains(relPath(fileStr))) return true;
        if (project.skipped && project.skipped->match(relPath(fileStr)).hasMatch()) {
            ++out.projectSkippedCount;
            return true;
        }
        return !ignoredDirs.isEmpty()
            && AuditEngine::inIgnoredDir(relPath(fileStr), ignoredDirs);
    };
    // The per-finding steps both branches below share. `checkId` keys the
    // learned-FP ledger (ANTS-1820), the `.audit_allowlist.json` match
    // (ANTS-3615) and the fingerprint (ANTS-1870): a JSON tool's own check
    // id, or the tool name for a line-based tool, as the GUI's
    // Finding::checkId does. So a line-based tool's ledger entries match in
    // the GUI too, and a JSON tool's only here.
    const auto suppressed = [&](const QString &checkId, const QString &fileStr,
                                const QString &msg, const QString &context) {
        Finding f;
        f.source  = tool;
        f.checkId = checkId;
        f.message = msg;
        // A ledger entry may name the file either way.
        if (!AuditProject::isQuiet(f, project.quiet)
            && !learnedFps.hides(fileStr, checkId, msg, context)
            && !learnedFps.hides(relPath(fileStr), checkId, msg, context)
            && !AuditEngine::allowlisted(allowlist, checkId, fileStr, msg))
            return false;
        ++out.suppressedCount;
        return true;
    };
    // Every finding, up to kSarifFindingsMax, goes into `findings` with its
    // line-insensitive fingerprint and the code it was reported on
    // (ANTS-7976); only the first sampleCap become samples.
    const auto record = [&](const QJsonObject &s, const QString &checkId,
                            const QString &fileStr, const QString &msg,
                            const QString &context) {
        if (out.findings.size() < kSarifFindingsMax) {
            QJsonObject f = s;
            f["fp"] = ants::auditfp::computeFingerprint(relPath(fileStr), checkId, msg);
            f["tool"] = tool;   // ANTS-6540 — computeDelta's toolsRanOk
            if (!context.isEmpty()) f["ctx"] = context;
            out.findings.append(f);
        } else {
            out.cutFiles.insert(AuditDelta::fileOf(s, root));
        }
        if (out.samples.size() < sampleCap) out.samples.append(s);
    };
    // ANTS-3846 — before anything is parsed: a line-based tool that printed a
    // usage banner refused to run, so its stream is help text rather than
    // findings. Checked here so no finding is ever built from it. The JSON
    // tools are excluded because they have ANTS-3395's own abort marker and
    // never reach the line-based path anyway.
    if (!isJsonFindingTool(tool) && hasUsageBannerMarker(raw)) {
        out.aborted = true;
        return out;
    }
    // ANTS-3395 — typos emits one JSON object per line. The other JSON tools
    // emit one document, sometimes wrapped in progress-bar / log
    // noise on the merged stream. Parse ONLY the extracted JSON span, and
    // never fall through to the line-based path below (which would turn a
    // progress bar or a FATAL log line into a phantom finding). The plain-text
    // tools fall straight through to the line-based parser.
    if (isJsonFindingTool(tool)) {
        const QString jsonDoc = tool == "typos" ? raw
            : eslint ? extractEslintDocument(raw) : extractJsonDocument(raw);
        const QJsonDocument doc = AuditEngine::hasCheckerReport(tool)
            ? AuditEngine::checkerReport(tool, jsonDoc, &out.packagesNotChecked)
            : QJsonDocument::fromJson(jsonDoc.toUtf8());
        if (!doc.isNull()) {
            // Recognise common shapes; an unknown shape yields zero findings.
            QJsonArray arr;
            if (doc.isArray())
                arr = eslint ? AuditEngine::flattenEslintResults(doc.array()) : doc.array();
            else if (doc.isObject()) {
                const QJsonObject o = doc.object();
                if (o.contains(QStringLiteral("results")) &&
                    o.value(QStringLiteral("results")).isArray()) {
                    arr = o.value(QStringLiteral("results")).toArray();
                } else if (o.contains(QStringLiteral("Results")) &&
                           o.value(QStringLiteral("Results")).isArray()) {
                    // trivy: one container per target; its findings are
                    // nested, so flatten them into entries this loop reads.
                    arr = AuditEngine::flattenTrivyResults(
                        o.value(QStringLiteral("Results")).toArray());
                }
            }
            // ANTS-3590 — count of non-finding placeholder entries dropped
            // below; rawCount is set after the loop, without them.
            int emptyEntries = 0;
            int outOfScopeEntries = 0;   // ANTS-7154
            // ANTS-1870 — iterate EVERY entry so `findings` collects the full
            // non-suppressed set; the `< sampleCap` gate now applies only to
            // the `samples` preview append below.
            const JsonFindingKeys keys = jsonFindingKeys(tool);
            for (int i = 0; i < arr.size(); ++i) {
                const QJsonObject e = arr.at(i).toObject();
                const QString fileStr = jsonText(
                    jsonFindingField(e, keys.file, {"filename", "path", "File"}));
                const QString msg = jsonText(
                    jsonFindingField(e, keys.message, {"message", "Description"}));
                const QJsonValue ruleVal = jsonFindingField(e, keys.rule, {"check_id"});
                QString ruleStr = jsonText(ruleVal);
                if (ruleVal.isDouble()) ruleStr.prepend(QLatin1String(keys.numericRulePrefix));
                // ANTS-3590 — a JSON entry that yields NO file, NO message AND
                // NO rule is not a finding: Trivy's native `Results[]` are
                // per-target containers, so a clean scan emits one such empty
                // entry that would otherwise become a blank placeholder SARIF
                // result (uri:"", ruleId:"", message:"", startLine:0) and read
                // as "1 actionable". Drop it — never count, sample, or emit.
                if (fileStr.isEmpty() && msg.isEmpty() && ruleStr.isEmpty()) {
                    ++emptyEntries;
                    continue;
                }
                if (outOfScope(fileStr)) {
                    ++outOfScopeEntries;
                    continue;
                }
                // ANTS-8076 — a file ESLint ignored got no coverage either.
                const bool ignored = e.value(QStringLiteral("ignored")).toBool();
                if ((ignored || e.value(QStringLiteral("fatal")).toBool())
                    && !out.parseFailureFiles.contains(fileStr)) {
                    out.parseFailureFiles.append(fileStr);
                    out.parseFailureReasons.insert(
                        fileStr, (tool + QStringLiteral(": ") + msg).left(200));
                }
                if (ignored) {
                    ++emptyEntries;   // not a finding
                    continue;
                }
                // rawCount keeps the tool's raw total, suppressions included.
                const QJsonValue lineVal =
                    jsonFindingField(e, keys.line, {"line_number", "start.line"});
                const QString context = learnedFps.contextAt(fileStr, lineVal.toInt());
                if (suppressed(ruleStr, fileStr, msg, context)) continue;
                QJsonObject s;
                if (!fileStr.isEmpty()) s["file"] = fileStr;
                if (lineVal.isDouble()) s["line"] = lineVal;
                s["message"]  = internal::capMessage(msg);
                s["rule"]     = ruleStr;
                s["severity"] = jsonText(jsonFindingField(e, keys.severity, {"severity"}));
                record(s, ruleStr, fileStr, msg, context);
            }
            // ANTS-3590 — exclude the dropped placeholder entries from the raw
            // total so a clean scan reports 0, not 1.
            // ANTS-6622 — not capped at kSarifFindingsMax: suppressedCount is
            // not, so `raw - suppressed` came out too low past the cap. The
            // SARIF's own cap is flagged by cutFiles.
            out.rawCount = arr.size() - emptyEntries - outOfScopeEntries;
            out.outOfScopeCount = outOfScopeEntries;
            return out;
        }
        // ANTS-3395 — a JSON tool with no parseable findings doc. Do NOT fall
        // through to the line-based parser (it would manufacture findings from
        // a progress bar / log line). If the stream carries a fatal-abort
        // marker, flag it so the runner records the tool as crashed.
        if (eslint || AuditEngine::hasCheckerReport(tool) || hasToolAbortMarker(raw)) out.aborted = true;
        return out;
    }
    // Line-based fallback for plain-text tools.
    const QStringList lines = raw.split(QChar('\n'), Qt::SkipEmptyParts);
    // ANTS-1816 — count only location-shaped lines, not every non-empty line.
    // Tool banners, "N files scanned", and blank-separated context were being
    // counted as findings, inflating rawCount / noiseRatePct (the headline
    // numbers audit_run returns + persists) for plain-text tools.
    int located = 0;
    for (int i = 0; i < lines.size(); ++i) {
        // ANTS-6586 — the GUI's parser, so both fingerprint a line alike.
        const auto loc = AuditEngine::parseLocatedLine(
            tool == "vulture" ? AuditEngine::checkerText(lines.at(i)) : lines.at(i));
        if (!loc) continue;
        const QString &fileStr = loc->file;
        const QString &msg     = loc->message;
        if (outOfScope(fileStr)) {           // ANTS-7154, before it is counted
            ++out.outOfScopeCount;
            continue;
        }
        // ANTS-3472 — mypy `note:` lines (the [annotation-unchecked] /
        // check-untyped-defs hints, and the "see here" context under an
        // error) are informational, never a standalone finding. A deps-less
        // mypy over untyped helpers emits them alone, so counting them
        // inflates rawCount / total_actionable and can mis-route a
        // /close-phase triage into a phantom fix-pass on a tree the gated
        // `mypy` reports clean. Drop them before `located`; the paired
        // `error:` line (if any) still counts.
        if (tool == QLatin1String("mypy")
            && msg.startsWith(QLatin1String("note:"), Qt::CaseInsensitive)) {
            continue;
        }
        // ANTS-7196 — cppcheck closes a run with "Active checkers: N/M" on a
        // nofile:0: location, tagged [checkersReport]: a run summary, never a
        // finding.
        if (tool == QLatin1String("cppcheck")
            && msg.endsWith(QLatin1String("[checkersReport]"))) {
            continue;
        }
        // ANTS-3585 — cppcheck tags every finding with its check-id as a
        // trailing `[id]` (default template). A parse-failure id means the
        // whole TU failed to parse (cppcheck's frontend can't handle the
        // dialect, e.g. C++23) — that file got ZERO coverage, so record it so
        // a caller isn't misled by its absence from the findings. Recorded
        // before the learned-FP `continue` below: the coverage gap is real
        // even if the diagnostic itself is suppressed.
        if (tool == QLatin1String("cppcheck")) {
            static const QRegularExpression rxCheckId(
                QStringLiteral("\\[([A-Za-z0-9_]+)\\]\\s*$"));
            static const QSet<QString> kParseFailureIds = {
                QStringLiteral("syntaxError"),
                QStringLiteral("internalError"),
                QStringLiteral("internalAstError"),
                QStringLiteral("preprocessorErrorDirective"),
                QStringLiteral("cppcheckError"),
            };
            const QRegularExpressionMatch idm = rxCheckId.match(msg);
            if (idm.hasMatch()
                && kParseFailureIds.contains(idm.captured(1))
                && !out.parseFailureFiles.contains(fileStr)) {
                out.parseFailureFiles.append(fileStr);
                // ANTS-3706 — keep the FIRST diagnostic for this file: it is
                // the one that stopped the parse; later lines are usually
                // cascade noise. Capped like `samples` so a pathological
                // template error can't bloat the envelope.
                QString reason = idm.captured(1)
                                 + QStringLiteral(": ")
                                 + msg.left(idm.capturedStart()).trimmed();
                if (reason.size() > 200) reason = reason.left(197)
                                                  + QStringLiteral("…");
                out.parseFailureReasons.insert(fileStr, reason);
            }
        }
        ++located;  // rawCount keeps the raw total, learned FPs included
        // The line-based tools (cppcheck/clazy/clang-tidy/mypy/vulture) key on the
        // tool name. (shellcheck is NOT one of them — isJsonFindingTool
        // routes it down the JSON branch above.)
        const QString context = learnedFps.contextAt(fileStr, loc->line);
        if (suppressed(tool, fileStr, msg, context)) continue;
        QJsonObject s;
        s["file"]    = fileStr;
        s["line"]    = loc->line;
        s["message"] = internal::capMessage(msg);
        s["rule"]    = tool;
        // ANTS-3694 — the line-based tools put their severity in the message
        // prefix ("error: …", "style: …"), which no consumer parsed; this
        // recorded UNKNOWN for all of them and the real severity was lost
        // before it could reach SARIF. It is recoverable without re-running
        // the tool, so recover it.
        {
            const QString sev = internal::severityFromMessagePrefix(msg);
            s["severity"] = sev.isEmpty() ? QStringLiteral("UNKNOWN") : sev;
        }
        record(s, tool, fileStr, msg, context);
    }
    out.rawCount = located;
    return out;
}

// ANTS-1870 — build one SARIF result entry from a `{file,line,rule,
// severity,message,fp}` finding object. `carried` tags the result with
// `properties.carried_forward:true` so a consumer can tell a freshly
// re-scanned finding from an assumed-still-present one.
QJsonObject sarifResultFromFinding(const QJsonObject &s, bool carried) {
    QJsonObject result;
    result["ruleId"] = s.value(QStringLiteral("rule")).toString();
    // ANTS-3694 — every result carries a `level`. Without it SARIF defaults
    // each one to "warning", so `last_audit_summary` counted every finding as
    // a warning and `severity_floor:"error"` returned nothing — the documented
    // way to ask "are there any errors?" always answered no, over a document
    // that contained real out-of-bounds and signed-overflow errors. The
    // documented `level`-descending sort was likewise a sort over a field that
    // was never present.
    result["level"] = internal::sarifLevelFor(
        s.value(QStringLiteral("severity")).toString());
    QJsonObject msg;
    msg["text"] = s.value(QStringLiteral("message")).toString();
    result["message"] = msg;
    QJsonObject artLoc;
    artLoc["uri"] = s.value(QStringLiteral("file")).toString();
    QJsonObject physLoc;
    physLoc["artifactLocation"] = artLoc;
    // RC-40 (audit 2026-09-26) — SARIF requires startLine >= 1. A finding
    // with no line (a file-level result) carries no region at all rather
    // than an invalid 0, which strict consumers reject.
    const int line = s.value(QStringLiteral("line")).toInt();
    if (line >= 1) {
        QJsonObject region;
        region["startLine"] = line;
        physLoc["region"]   = region;
    }
    QJsonObject loc;
    loc["physicalLocation"] = physLoc;
    QJsonArray locs;
    locs.append(loc);
    result["locations"] = locs;
    if (carried) {
        QJsonObject props;
        props["carried_forward"] = true;
        result["properties"] = props;
    }
    return result;
}

// Emit a SARIF v2.1.0 document with each tool as a driver entry +
// each tool's raw output as a single notification. ANTS-1870 — the
// per-tool `results[]` now carry the FULL parsed finding set
// (`findingsByTool`), not the capped samples; under since-last-run a
// non-empty `carriedForward` (prior findings on untouched files) is
// emitted as one extra synthetic run tagged carried_forward. The whole
// document is bounded at kSarifFindingsMax results, current-first — the
// carried-forward run sheds first on overflow.
bool writeSarif(const QString &path,
                const QHash<QString, ToolResult> &byTool,
                const QHash<QString, QString> &rawByTool,
                const QString &rootCanonical,
                const QHash<QString, QJsonArray> &findingsByTool,
                const QJsonArray &carriedForward = {},
                // ANTS-3629 — out-param: set when the CROSS-tool ceiling
                // shed results. The per-tool caps set findingsTruncated
                // during parse, but this document-wide one did not report
                // anything, so N tools each under the per-tool cap could
                // sum past it and the envelope still said
                // findings_truncated:false. Silent loss in the artifact a
                // reviewer treats as the complete finding set.
                bool *docTruncated = nullptr,
                // ANTS-6981 — out-param: why the write failed, when it did.
                QString *whyFailed = nullptr) {
    QJsonArray  runsArr;
    int         emitted = 0;   // running result count vs kSarifFindingsMax
    int         dropped = 0;   // ANTS-3629 — results shed at that ceiling
    // ANTS-1576 — capture once, attach to every run we emit. The probe
    // forks at most three short git subprocesses; runs once per
    // writeSarif call (not per tool).
    const QJsonArray vcpBlock = AuditEngine::buildVcsProvenanceBlock(
        rootCanonical);
    for (auto it = byTool.constBegin(); it != byTool.constEnd(); ++it) {
        const ToolResult &tr = it.value();
        QJsonObject driver;
        driver["name"]    = tr.tool;
        driver["version"] = QStringLiteral("auto");
        QJsonObject tool;
        tool["driver"] = driver;
        QJsonObject run;
        run["tool"] = tool;
        QJsonObject inv;
        inv["executionSuccessful"] = (tr.status == QLatin1String("ok"));
        inv["exitCode"]            =
            (tr.status == QLatin1String("ok"))         ? 0 :
            (tr.status == QLatin1String("timed_out"))  ? 124 : 1;
        // ANTS-1456(c) — distinguish "ran cleanly, zero findings"
        // from "ran cleanly but emitted notifications" (typically
        // config-load warnings that suppressed all findings). The
        // SARIF spec keeps `executionSuccessful: true` either way,
        // so the signal lives on `invocation.properties` for any
        // caller that wants to detect "looks clean but isn't".
        const QString rawForProp = rawByTool.value(it.key());
        const bool hasNotifications =
            (tr.status == QLatin1String("ok")) &&
            !rawForProp.isEmpty() &&
            tr.rawCount == 0;
        if (hasNotifications) {
            QJsonObject invProps;
            invProps["executionSuccessfulWithConfigWarnings"] = true;
            inv["properties"] = invProps;
        }
        QJsonArray invs;
        invs.append(inv);
        run["invocations"] = invs;
        // Notifications carry the raw tool output excerpt.
        const QString raw = rawByTool.value(it.key());
        if (!raw.isEmpty()) {
            QJsonObject notif;
            notif["level"]   = (tr.status == QLatin1String("ok"))
                ? QStringLiteral("note")
                : QStringLiteral("error");
            QJsonObject msg;
            msg["text"] = raw.left(kSarifNotificationMaxChars);   // ANTS-5085
            notif["message"] = msg;
            QJsonArray notifs;
            notifs.append(notif);
            run["toolExecutionNotifications"] = notifs;
        }
        // ANTS-1870 — results[] from the FULL parsed finding set (falls back
        // to the capped samples for a tool with no entry, which only
        // writeSarifForTest can pass). current-first cap vs kSarifFindingsMax.
        QJsonArray results;
        const QJsonArray &src = findingsByTool.contains(it.key())
            ? findingsByTool[it.key()] : tr.samples;
        for (const QJsonValue &v : src) {
            if (emitted >= kSarifFindingsMax) { ++dropped; continue; }
            results.append(sarifResultFromFinding(v.toObject(), false));
            ++emitted;
        }
        run["results"] = results;
        // ANTS-1576 — attach VCS provenance when capture succeeded.
        if (!vcpBlock.isEmpty()) {
            run["versionControlProvenance"] = vcpBlock;
        }
        runsArr.append(run);
    }
    // ANTS-1870 — carry-forward synthetic run: prior findings on untouched
    // files, assumed still present, tagged carried_forward. Sheds first on
    // the kSarifFindingsMax overflow (emitted from current runs above first).
    if (!carriedForward.isEmpty()) {
        QJsonArray results;
        for (const QJsonValue &v : carriedForward) {
            if (emitted >= kSarifFindingsMax) { ++dropped; continue; }
            results.append(sarifResultFromFinding(v.toObject(), true));
            ++emitted;
        }
        QJsonObject driver;
        driver["name"]    = QStringLiteral("carried-forward");
        driver["version"] = QStringLiteral("auto");
        QJsonObject tool;
        tool["driver"] = driver;
        QJsonObject run;
        run["tool"]    = tool;
        run["results"] = results;
        if (!vcpBlock.isEmpty())
            run["versionControlProvenance"] = vcpBlock;
        runsArr.append(run);
    }
    // ANTS-3629 — report the document-wide shed. Set even when the write
    // below fails: the caller's question is "was anything dropped from the
    // finding set", and that is already true regardless of whether the
    // file landed.
    if (docTruncated && dropped > 0) *docTruncated = true;

    QJsonObject doc;
    doc["version"] = QStringLiteral("2.1.0");
    doc["$schema"] = QStringLiteral(
        "https://json.schemastore.org/sarif-2.1.0.json");
    doc["runs"]    = runsArr;

    QSaveFile f(path);
    const auto fail = [whyFailed](const QString &why) {
        if (whyFailed) *whyFailed = why;
        return false;
    };
    if (!f.open(QIODevice::WriteOnly | QIODevice::Text))
        return fail(f.errorString());
    // ANTS-5151 — the SARIF holds the findings, secrets included: private or
    // not written. An uncommitted QSaveFile discards its temp file.
    if (!setOwnerOnlyPerms(f)) return fail(QStringLiteral("cannot make it owner-only"));
    const QByteArray bytes =
        QJsonDocument(doc).toJson(QJsonDocument::Indented);
    if (f.write(bytes) != bytes.size()) return fail(f.errorString());
    if (!f.commit()) return fail(f.errorString());
    if (!setOwnerOnlyPerms(path)) {
        QFile::remove(path);
        return fail(QStringLiteral("cannot make it owner-only"));
    }
    fsyncParentDir(path);  // ANTS-1810 — durable like the cache manifest
    return true;
}

bool writeHtml(const QString &path,
               const QHash<QString, ToolResult> &byTool,
               QString *whyFailed) {
    QSaveFile f(path);
    const auto fail = [whyFailed, &f]() {
        if (whyFailed) *whyFailed = f.errorString();
        return false;
    };
    if (!f.open(QIODevice::WriteOnly | QIODevice::Text)) return fail();
    if (!setOwnerOnlyPerms(f))
        warnNotOwnerOnly(path, "audit HTML summary");
    QTextStream s(&f);
    s << "<!DOCTYPE html><html><head><meta charset='utf-8'>"
         "<title>Audit report</title></head><body>"
         "<h1>Audit report</h1><table border='1' cellpadding='4'>"
         "<tr><th>tool</th><th>status</th><th>raw</th><th>after_filter</th>"
         "<th>elapsed_ms</th></tr>";
    for (auto it = byTool.constBegin(); it != byTool.constEnd(); ++it) {
        const ToolResult &tr = it.value();
        s << "<tr><td>" << tr.tool.toHtmlEscaped() << "</td>"
          << "<td>" << tr.status.toHtmlEscaped() << "</td>"
          << "<td>" << tr.rawCount << "</td>"
          << "<td>" << tr.afterFilterCount << "</td>"
          << "<td>" << tr.elapsedMs << "</td></tr>";
    }
    s << "</table></body></html>";
    s.flush();
    if (!f.commit()) return fail();
    if (!setOwnerOnlyPerms(path))
        warnNotOwnerOnly(path, "audit HTML summary");
    fsyncParentDir(path);  // ANTS-1810 — durable like the cache manifest
    return true;
}

// ── ANTS-1446 — compile_commands.json include-path validation.
//
// Clazy / clang-tidy consume compile_commands.json via the `-p` flag
// and follow every -I / -isystem / -include / -iquote arg verbatim,
// reading those paths' contents into the audit run. A hostile or
// misconfigured file with `-include /home/user/.ssh/id_rsa` directly
// loads the named file into every TU; samples shown back in the audit
// envelope can carry the file's bytes.
//
// v2 validation: walk the JSON, extract every include-style path from
// each entry's `arguments[]` (or `command` string), and refuse the
// audit run if any path escapes the project root AND isn't on the
// system-include allowlist. System paths (`/usr/include`, `/usr/lib`,
// `/opt`, …) are legitimate for any C/C++ project; only paths under
// the user's home / outside the build sandbox raise the alarm.
//
// Same-uid trust model still applies (an attacker with the user's UID
// already has access to anything in the user's tree); this catches
// hostile-clone vectors where the JSON itself is the attack surface
// before the user has noticed.
//
// Helpers below carry an `Impl` suffix and live in the anonymous
// namespace (file-local); `internal::` wrappers exported via the
// header delegate to them so the test bundle can drive them.

// Hardcoded allowlist of safe prefixes for system include locations.
// Order doesn't matter; the helper uses startsWith().
const QStringList &kSystemIncludePrefixes() {
    static const QStringList v = {
        QStringLiteral("/usr/include"),
        QStringLiteral("/usr/lib"),
        QStringLiteral("/usr/lib64"),
        QStringLiteral("/usr/local/include"),
        QStringLiteral("/usr/local/lib"),
        QStringLiteral("/usr/local/lib64"),
        QStringLiteral("/usr/share"),
        QStringLiteral("/opt"),
        QStringLiteral("/lib"),
        QStringLiteral("/lib64"),
    };
    return v;
}

// The arguments with their pass-through marks (-Xclang, -Xpreprocessor,
// -mllvm) dropped and -Wp, lists split, so a flag handed on to the compiler is
// read like any other.
QStringList unwrapPassedArgs(const QStringList &rawArgs) {
    QStringList args;
    for (const QString &a : rawArgs) {
        if (a == QLatin1String("-Xclang") || a == QLatin1String("-Xpreprocessor")
            || a == QLatin1String("-mllvm"))
            continue;
        if (a.startsWith(QLatin1String("-Wp,")))
            args += a.mid(4).split(QLatin1Char(','), Qt::SkipEmptyParts);
        else if (a.startsWith(QLatin1String("-Xclang=")))
            args << a.mid(8);
        else if (a.startsWith(QLatin1String("-mllvm=")))
            args << a.mid(7);
        else
            args << a;
    }
    return args;
}

// The first argument that makes the compiler load a plugin, which is code, or
// a config file of further arguments; empty when there is none.
QString codeOrConfigArg(const QStringList &rawArgs) {
    const QStringList args = unwrapPassedArgs(rawArgs);
    for (const QString &a : args) {
        if (a == QLatin1String("-load") || a.startsWith(QLatin1String("-load="))
            || a.startsWith(QLatin1String("-fplugin"))
            || a.startsWith(QLatin1String("-fpass-plugin"))
            || a == QLatin1String("--config") || a.startsWith(QLatin1String("--config=")))
            return a;
    }
    return {};
}

// Extract the paths a clang/gcc argument list makes the compiler read:
// include and macro files, include directories and sysroots. A `-x` flag
// takes its path split (`-I /p`) or glued (`-I/p`, `-I=/p`); a `--x` flag
// split (`--sysroot /p`) or after `=` (`--sysroot=/p`). ANTS-6448 widened
// the set beyond -I/-isystem/-iquote/-include. Returns the path strings,
// less a leading `=`, which GCC reads as sysroot-relative.
QStringList extractIncludeArgsImpl(const QStringList &rawArgs) {
    const QStringList args = unwrapPassedArgs(rawArgs);
    // Longest first, so -iwithprefixbefore is not read as -iwithprefix
    // with a glued path "before…".
    static const QStringList kFlags = [] {
        QStringList v = {
            QStringLiteral("-I"), QStringLiteral("-isystem"),
            QStringLiteral("-iquote"), QStringLiteral("-include"),
            QStringLiteral("-imacros"), QStringLiteral("-idirafter"),
            QStringLiteral("-include-pch"), QStringLiteral("-iprefix"),
            QStringLiteral("-iwithprefix"), QStringLiteral("-iwithprefixbefore"),
            QStringLiteral("-isysroot"), QStringLiteral("-iframework"),
            QStringLiteral("-isystem-after"), QStringLiteral("-cxx-isystem"),
            QStringLiteral("-ivfsoverlay"),
            QStringLiteral("--include"), QStringLiteral("--imacros"),
            QStringLiteral("--include-directory"),
            QStringLiteral("--include-directory-after"),
            QStringLiteral("--include-prefix"),
            QStringLiteral("--include-with-prefix"),
            QStringLiteral("--include-with-prefix-after"),
            QStringLiteral("--include-with-prefix-before"),
            QStringLiteral("--sysroot"),
        };
        std::sort(v.begin(), v.end(), [](const QString &a, const QString &b) {
            return a.size() > b.size();
        });
        return v;
    }();
    auto stripSysrootMark = [](const QString &p) {
        return p.startsWith(QLatin1Char('=')) ? p.mid(1) : p;
    };
    QStringList out;
    for (int i = 0; i < args.size(); ++i) {
        const QString &a = args.at(i);
        for (const QString &f : kFlags) {
            if (a == f) {
                if (i + 1 < args.size()) {
                    out << stripSysrootMark(args.at(i + 1));
                    ++i;
                }
                break;
            }
            if (!a.startsWith(f) || a.size() == f.size()) continue;
            const QChar next = a.at(f.size());
            const bool longFlag = f.startsWith(QLatin1String("--"));
            // A long flag takes its path only after `=`. A short flag takes
            // a glued path that starts like one, so `-isystem-x` is no match.
            if (longFlag ? next == QLatin1Char('=')
                         : (next == QLatin1Char('/') || next == QLatin1Char('.')
                            || next == QLatin1Char('~') || next == QLatin1Char('=')
                            || next.isLetterOrNumber())) {
                out << stripSysrootMark(a.mid(f.size() + (longFlag ? 1 : 0)));
                break;
            }
        }
    }
    return out;
}

// Cheap shell-style splitter for compile_commands.json's `command`
// string when no `arguments[]` array is present. Honours plain
// whitespace and escaped quotes; good enough for the CMake-generated
// shape, which is what we actually consume.
QStringList splitCommandStringImpl(const QString &cmd) {
    QStringList out;
    QString cur;
    bool inDquote = false;
    bool inSquote = false;
    for (int i = 0; i < cmd.size(); ++i) {
        const QChar c = cmd.at(i);
        if (c == QLatin1Char('\\') && i + 1 < cmd.size()) {
            cur.append(cmd.at(i + 1));
            ++i;
            continue;
        }
        if (c == QLatin1Char('"') && !inSquote) {
            inDquote = !inDquote;
            continue;
        }
        if (c == QLatin1Char('\'') && !inDquote) {
            inSquote = !inSquote;
            continue;
        }
        if (c.isSpace() && !inDquote && !inSquote) {
            if (!cur.isEmpty()) { out << cur; cur.clear(); }
            continue;
        }
        cur.append(c);
    }
    if (!cur.isEmpty()) out << cur;
    return out;
}

// Decide whether `includePath` is allowed under our policy.
//   - Empty or control-char → reject (`reason` filled in).
//   - Under project root → allow.
//   - Starts with a system prefix → allow.
//   - Else → reject as escape.
// `entryDir` is the compile_commands.json entry's `directory` field
// (used to resolve relative paths). Resolution uses lexical
// concatenation + QDir::cleanPath rather than canonicalisation, so a
// non-existent path still gets a verdict rather than slipping past.
bool isIncludePathAllowedImpl(const QString &includePath,
                              const QString &entryDir,
                              const QString &projectRoot,
                              QString *reason) {
    if (includePath.isEmpty()) {
        if (reason) *reason = QStringLiteral("empty include path");
        return false;
    }
    for (QChar c : includePath) {
        if (c.unicode() < 0x20 || c == QLatin1Char('\\')) {
            if (reason) *reason = QStringLiteral(
                "include path contains control char or backslash");
            return false;
        }
    }

    QString resolved = includePath;
    if (!QDir::isAbsolutePath(resolved)) {
        // Relative to the entry's `directory` field; fall back to
        // projectRoot if `directory` is empty.
        const QString anchor = entryDir.isEmpty() ? projectRoot : entryDir;
        resolved = QDir(anchor).filePath(resolved);
    }
    resolved = QDir::cleanPath(resolved);

    // If the path exists, canonicalise to resolve symlinks (catches
    // /tmp/foo → ../../etc/passwd).
    const QFileInfo fi(resolved);
    if (fi.exists()) {
        const QString canon = fi.canonicalFilePath();
        if (!canon.isEmpty()) resolved = canon;
    }

    if (resolved == projectRoot
     || resolved.startsWith(projectRoot + QLatin1Char('/'))) {
        return true;
    }
    for (const QString &p : kSystemIncludePrefixes()) {
        if (resolved == p
         || resolved.startsWith(p + QLatin1Char('/'))) {
            return true;
        }
    }

    if (reason) {
        *reason = QStringLiteral("path \"%1\" escapes project root and "
                                 "is not under a system-include prefix")
                      .arg(resolved);
    }
    return false;
}

constexpr qint64 kCompileCommandsMaxBytes = 32LL * 1024 * 1024;  // 32 MiB
constexpr int    kCompileCommandsMaxEntries = 50000;
constexpr qint64 kProjectConfigMaxBytes = 1024 * 1024;
constexpr int    kResponseFileMaxDepth = 4;

// A file from the audited tree, only if it is a regular file of at most
// kProjectConfigMaxBytes: a link to a device or a FIFO is never opened.
std::optional<QByteArray> readProjectFile(const QString &path) {
    if (!QFileInfo(path).isFile()) return std::nullopt;
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return std::nullopt;
    QByteArray raw = f.read(kProjectConfigMaxBytes + 1);
    if (raw.size() > kProjectConfigMaxBytes) return std::nullopt;
    return raw;
}

// Replaces each `@file` argument with what the file holds, as the compiler
// does (CMake names C++ module maps this way). The file is held to the include
// policy; false, with `why` set, when it may not be read.
bool expandResponseFiles(const QStringList &args, const QString &entryDir,
                         const QString &projectRoot, int depth,
                         QStringList &out, QString *why) {
    for (const QString &a : args) {
        if (a.size() < 2 || !a.startsWith(QLatin1Char('@'))) {
            out << a;
            continue;
        }
        const QString name = a.mid(1);
        const QString path = QDir(entryDir.isEmpty() ? projectRoot : entryDir)
                                 .absoluteFilePath(name);
        // A missing file is read by nobody: the compiler keeps the argument.
        if (!QFileInfo::exists(path)) {
            out << a;
            continue;
        }
        if (!isIncludePathAllowedImpl(name, entryDir, projectRoot, why))
            return false;
        const auto raw = readProjectFile(path);
        if (!raw || depth >= kResponseFileMaxDepth) {
            if (why) *why = QStringLiteral("response file %1 cannot be checked").arg(name);
            return false;
        }
        if (!expandResponseFiles(splitCommandStringImpl(QString::fromUtf8(*raw)),
                                 entryDir, projectRoot, depth + 1, out, why))
            return false;
    }
    return true;
}

// Validate every include-style path across every entry. Returns true
// on success. On failure it stops at the first problem and `*errReason`
// says what it was; for an escaping path that reads
// "include path <path> (entry <file>): <reason>".
bool validateCompileCommandsImpl(const QString &canonProject,
                                 QString *errReason) {
    // ANTS-3624 — probe through the SAME resolver that builds the tools'
    // `-p` argv (AuditEngine::resolveCompileCommands → build/, build-fast/,
    // build-asan/, build-workstation/, build-release/, build-debug/,
    // build-test/). This used to be a hand-rolled two-entry list of
    // `build/` + the project root, so on any tree whose DB lives in a
    // non-default build dir the validator found nothing, concluded there
    // was "nothing to validate", and returned true — while clazy and
    // clang-tidy went on to consume that very DB with its include paths
    // never checked for escapes. The validation silently did nothing
    // precisely where a non-default build tree was in use, which on this
    // project is the documented iteration workflow (build-fast/).
    // ANTS-3367 centralised the candidate list so exactly this drift
    // could not happen; this call site predates it and was missed.
    QString chosen = AuditEngine::resolveCompileCommands(canonProject);
    if (chosen.isEmpty()) {
        // Root-level DB — the one location the shared probe does not cover
        // (it only walks build-dir names). Kept from the original list.
        const QString atRoot =
            canonProject + QLatin1String("/compile_commands.json");
        if (QFile::exists(atRoot)) chosen = atRoot;
    }
    if (chosen.isEmpty()) {
        // No JSON → nothing to validate. Clazy will fail at runtime
        // and surface as status "crashed"; that's the v1 behaviour.
        return true;
    }

    // A device or a FIFO reports no size, and reading it may never end.
    if (QFileInfo::exists(chosen) && !QFileInfo(chosen).isFile()) {
        if (errReason) *errReason = QStringLiteral(
            "compile_commands.json is not a regular file");
        return false;
    }
    QFile f(chosen);
    if (!f.open(QIODevice::ReadOnly)) return true;  // unreadable → skip
    if (f.size() > kCompileCommandsMaxBytes) {
        if (errReason) *errReason = QStringLiteral(
            "compile_commands.json exceeds %1 MiB cap")
                .arg(kCompileCommandsMaxBytes / (1024 * 1024));
        return false;
    }
    const QByteArray raw = f.readAll();
    f.close();

    QJsonParseError perr;
    const QJsonDocument doc = QJsonDocument::fromJson(raw, &perr);
    if (perr.error != QJsonParseError::NoError || !doc.isArray()) {
        // Malformed → can't validate; let clazy fail at runtime.
        return true;
    }
    const QJsonArray arr = doc.array();
    if (arr.size() > kCompileCommandsMaxEntries) {
        if (errReason) *errReason = QStringLiteral(
            "compile_commands.json exceeds %1-entry cap")
                .arg(kCompileCommandsMaxEntries);
        return false;
    }
    // ANTS-7314 — entries repeat the same include paths: each (directory,
    // path) pair is checked once. Only passes are kept; a failure returns.
    QSet<QString> checkedOk;
    for (const QJsonValue &v : arr) {
        if (!v.isObject()) continue;
        const QJsonObject e = v.toObject();
        const QString entryDir = e.value(QStringLiteral("directory"))
                                  .toString();
        QStringList args;
        if (e.value(QStringLiteral("arguments")).isArray()) {
            for (const auto arguments = e.value(QStringLiteral("arguments")).toArray();
                 const QJsonValue &av : arguments) {
                args << av.toString();
            }
        } else if (e.value(QStringLiteral("command")).isString()) {
            args = splitCommandStringImpl(
                e.value(QStringLiteral("command")).toString());
        }
        QStringList expanded;
        QString why;
        if (!expandResponseFiles(args, entryDir, canonProject, 0, expanded, &why)) {
            if (errReason) *errReason = QStringLiteral("entry %1: %2")
                .arg(e.value(QStringLiteral("file")).toString(), why);
            return false;
        }
        if (const QString bad = codeOrConfigArg(expanded); !bad.isEmpty()) {
            if (errReason) *errReason = QStringLiteral(
                "entry %1: %2 loads a compiler plugin or config file")
                    .arg(e.value(QStringLiteral("file")).toString(), bad);
            return false;
        }
        const QStringList incl = extractIncludeArgsImpl(expanded);
        for (const QString &p : incl) {
            const QString key = entryDir + QLatin1Char('\0') + p;
            if (checkedOk.contains(key)) continue;
            QString reason;
            if (!isIncludePathAllowedImpl(p, entryDir, canonProject,
                                          &reason)) {
                if (errReason) {
                    const QString file = e.value(QStringLiteral("file"))
                                          .toString();
                    *errReason = QStringLiteral(
                        "include path %1 (entry %2): %3")
                            .arg(p, file, reason);
                }
                return false;
            }
            checkedOk.insert(key);
        }
    }
    return true;
}

// ANTS-6981 — in-process lane workers abandoned at a deadline and still
// running. While one runs, runAudit skips the lanes (ANTS-5067 allows one).
std::atomic<int> g_abandonedLaneWorkers{0};
// Every lane worker still running, abandoned or not (ANTS-8094).
std::atomic<int> g_runningLaneWorkers{0};

}  // namespace

namespace internal {

QString capMessage(const QString &msg) {
    const QByteArray u = msg.toUtf8();
    if (u.size() <= kSampleMessageMaxBytes) return msg;
    // Leave room for "…" (3 bytes UTF-8).
    return QString::fromUtf8(Utf8Cut::prefix(u, kSampleMessageMaxBytes - 3))
           + QStringLiteral("…");
}

qint64 measureEnvelopeBytes(const QJsonArray &samples,
                            const QHash<QString, ToolResult> &byTool) {
    // The reply's own by_tool, plus the samples, as a Compact byte count.
    QJsonObject env;
    env["by_tool"] = byToolObject(byTool);
    if (!samples.isEmpty()) env["top_findings"] = samples;
    return QJsonDocument(env).toJson(QJsonDocument::Compact).size();
}

QStringList incompleteToolNames(const QHash<QString, ToolResult> &byTool) {
    QStringList names;
    for (auto it = byTool.constBegin(); it != byTool.constEnd(); ++it) {
        if (it->status != QLatin1String("ok")) names.append(it.key());
    }
    names.sort();
    return names;
}

QSet<QString> toolsRanOk(const QHash<QString, ToolResult> &byTool) {
    QSet<QString> ok;
    for (auto it = byTool.constBegin(); it != byTool.constEnd(); ++it)
        if (it->status == QLatin1String("ok")) ok.insert(it.key());
    return ok;
}

// ANTS-5067 — shared with the worker, which outlives collectInProcessLanes
// when it is abandoned, so the worker owns everything it touches. The fields
// above the mutex are written before the worker starts and only read after.
struct InProcessLaneRun {
    QStringList ids;   // every lane, in input order
    qint64 budgetMs = 0;
    std::chrono::steady_clock::time_point deadline;
    bool workerStarted = false;
    std::mutex mutex;
    std::condition_variable cv;
    QList<InProcessLaneOutcome> done;  // finished lanes, in input order
    bool finished  = false;
    bool abandoned = false;
};

bool waitForLaneWorkers(int ms) {
    const QDeadlineTimer deadline(ms);
    while (g_runningLaneWorkers.load() > 0) {
        if (deadline.hasExpired()) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return true;
}

std::shared_ptr<InProcessLaneRun> startInProcessLanes(const QList<InProcessLane> &lanes,
                                                      const QString &projectRoot,
                                                      qint64 budgetMs) {
    const auto run = std::make_shared<InProcessLaneRun>();
    for (const InProcessLane &lane : lanes) run->ids.append(lane.id);
    run->budgetMs = budgetMs;
    run->deadline = std::chrono::steady_clock::now()
                    + std::chrono::milliseconds(std::max<qint64>(budgetMs, 0));
    if (lanes.isEmpty() || budgetMs <= 0) return run;
    run->workerStarted = true;
    ++g_runningLaneWorkers;
    static std::once_flag hooked;
    std::call_once(hooked, [] {
        qAddPostRoutine([] { waitForLaneWorkers(kQuitWaitMs); });
    });
    std::thread([run, lanes, projectRoot]() {
        for (const InProcessLane &lane : lanes) {
            {
                const std::lock_guard<std::mutex> lock(run->mutex);
                if (run->abandoned) break;  // checked between lanes, never inside one
            }
            QElapsedTimer timer;
            timer.start();
            QString output = lane.fn(projectRoot);
            const std::lock_guard<std::mutex> lock(run->mutex);
            run->done.append({lane.id, QStringLiteral("ok"), std::move(output),
                              timer.elapsed()});
        }
        const std::lock_guard<std::mutex> lock(run->mutex);
        run->finished = true;
        if (run->abandoned) --g_abandonedLaneWorkers;  // ANTS-6981
        run->cv.notify_all();
        --g_runningLaneWorkers;
    }).detach();
    return run;
}

QList<InProcessLaneOutcome> collectInProcessLanes(const std::shared_ptr<InProcessLaneRun> &run) {
    // Every lane starts timed out; a lane that finished in time takes its slot.
    QList<InProcessLaneOutcome> out;
    out.reserve(run->ids.size());
    for (const QString &id : std::as_const(run->ids))
        out.append({id, QStringLiteral("timed_out"), QString(),
                    std::max<qint64>(run->budgetMs, 0)});
    if (!run->workerStarted) return out;

    std::unique_lock<std::mutex> lock(run->mutex);
    run->cv.wait_until(lock, run->deadline, [&run] { return run->finished; });
    run->abandoned = !run->finished;
    if (run->abandoned) ++g_abandonedLaneWorkers;  // ANTS-6981
    for (qsizetype i = 0; i < run->done.size(); ++i) out[i] = run->done.at(i);
    return out;
}

QList<InProcessLaneOutcome> runInProcessLanes(const QList<InProcessLane> &lanes,
                                              const QString &projectRoot,
                                              qint64 budgetMs) {
    return collectInProcessLanes(startInProcessLanes(lanes, projectRoot, budgetMs));
}

ToolEnd toolEnd(bool outputCapped, bool timedOut, bool crashExit,
                const QByteArray &out, const QByteArray &err, bool lineOutput) {
    // ANTS-5085 — the cap's kill surfaces as a crash; the cap decides first.
    if (outputCapped) return {QStringLiteral("output_too_large"), QString()};
    const QString status = toolExitStatus(timedOut, crashExit);
    if (timedOut) {
        if (!lineOutput) return {status, QString()};
        // ANTS-8024 — the last line of each stream may be cut.
        const auto wholeLines = [](const QByteArray &b) {
            return QString::fromUtf8(b.first(b.lastIndexOf('\n') + 1));
        };
        return {status, AuditEngine::mergeToolChannels(wholeLines(out), wholeLines(err))};
    }
    // ANTS-2105 — cppcheck/clazy/clang-tidy write their findings to STDERR
    // (the JSON tools, isJsonFindingTool, put results on STDOUT). ANTS-2118 —
    // both channels fold through the shared engine helper, so this headless
    // path and the GUI dialog feed byte-identical input to parseFindings.
    return {status, AuditEngine::mergeToolChannels(QString::fromUtf8(out),
                                                   QString::fromUtf8(err))};
}

// ANTS-3585 — {tool, status, elapsed_ms, truncated} per non-ok tool, sorted by
// tool name (reuses incompleteToolNames for the sorted key set).
QJsonArray incompleteToolsDetail(const QHash<QString, ToolResult> &byTool) {
    QJsonArray out;
    for (const QString &name : incompleteToolNames(byTool)) {
        const ToolResult &tr = byTool.value(name);
        QJsonObject o;
        o[QStringLiteral("tool")]       = name;
        o[QStringLiteral("status")]     = tr.status;
        o[QStringLiteral("elapsed_ms")] = tr.elapsedMs;
        o[QStringLiteral("truncated")]  =
            (tr.status == QLatin1String("timed_out")
             || tr.status == QLatin1String("output_too_large"));   // ANTS-5085
        out.append(o);
    }
    return out;
}

// ANTS-3694 — see auditrunner.h for why these two exist.
QString severityFromMessagePrefix(const QString &message) {
    static const QRegularExpression rxSev(
        QStringLiteral("^(error|warning|style|performance|portability|"
                       "information|note|refactor|convention)\\s*:"),
        QRegularExpression::CaseInsensitiveOption);
    const QRegularExpressionMatch m = rxSev.match(message);
    return m.hasMatch() ? m.captured(1).toLower() : QString();
}

QString sarifLevelFor(const QString &severity) {
    const QString s = severity.trimmed().toLower();
    if (s == QLatin1String("error") || s == QLatin1String("high")
        || s == QLatin1String("critical"))
        return QStringLiteral("error");
    if (s == QLatin1String("warning") || s == QLatin1String("medium")
        || s == QLatin1String("moderate"))
        return QStringLiteral("warning");
    if (s == QLatin1String("note") || s == QLatin1String("info")
        || s == "informational" || s == QLatin1String("information") || s == QLatin1String("low")
        || s == QLatin1String("style") || s == QLatin1String("convention")
        || s == QLatin1String("performance")
        || s == QLatin1String("portability")
        || s == QLatin1String("refactor"))
        return QStringLiteral("note");
    // Includes "UNKNOWN" and anything a new tool invents. SARIF's own default
    // for an absent level is "warning", so this is the one value that changes
    // no consumer's reading of a finding we cannot classify.
    return QStringLiteral("warning");
}

// ANTS-3706 — one {file, tool, reason} object per parse failure, ascending by
// file then tool so the array is stable run-to-run. Built from the same
// per-tool state as parseFailureFiles below; a file two tools both failed to
// parse yields one row per tool, because the reasons differ.
QJsonArray parseFailureDetails(const QHash<QString, ToolResult> &byTool) {
    QList<QPair<QString, QString>> keys;   // (file, tool)
    for (auto it = byTool.constBegin(); it != byTool.constEnd(); ++it)
        for (const QString &f : it->parseFailureFiles)
            keys.append({f, it.key()});
    std::sort(keys.begin(), keys.end());
    QJsonArray out;
    for (const auto &k : keys) {
        QJsonObject o;
        o[QStringLiteral("file")] = k.first;
        o[QStringLiteral("tool")] = k.second;
        const QString reason =
            byTool.value(k.second).parseFailureReasons.value(k.first);
        if (!reason.isEmpty()) o[QStringLiteral("reason")] = reason;
        out.append(o);
    }
    return out;
}

// ANTS-3585 — deduped, ascending union of every tool's parseFailureFiles.
QStringList parseFailureFiles(const QHash<QString, ToolResult> &byTool) {
    QSet<QString> uniq;
    for (auto it = byTool.constBegin(); it != byTool.constEnd(); ++it) {
        for (const QString &f : it->parseFailureFiles) uniq.insert(f);
    }
    QStringList out(uniq.constBegin(), uniq.constEnd());
    out.sort();
    return out;
}

void trimSamplesCascade(QHash<QString, ToolResult> &byTool,
                        bool &samplesTruncated) {
    auto totalSize = [&]() {
        return measureEnvelopeBytes({}, byTool);
    };
    if (totalSize() <= kEnvelopeSoftCapBytes) return;
    samplesTruncated = true;
    const QList<int> trims = {5, 3};
    for (int cap : trims) {
        for (auto it = byTool.begin(); it != byTool.end(); ++it) {
            while (it->samples.size() > cap) {
                it->samples.removeLast();
            }
        }
        if (totalSize() <= kEnvelopeHardCapBytes) return;
    }
}

// ANTS-1446 — wrappers exposing the anonymous-namespace validators
// to the feature-conformance test bundle.
bool validateCompileCommands(const QString &canonProject,
                             QString *errReason) {
    return validateCompileCommandsImpl(canonProject, errReason);
}
bool writeSarifForTest(const QString &path,
                       const QHash<QString, ToolResult> &byTool,
                       const QHash<QString, QJsonArray> &findingsByTool,
                       bool *docTruncated) {
    return writeSarif(path, byTool, /*rawByTool=*/{}, /*rootCanonical=*/{},
                      findingsByTool, /*carriedForward=*/{}, docTruncated);
}
bool isIncludePathAllowed(const QString &includePath,
                          const QString &entryDir,
                          const QString &projectRoot,
                          QString *reason) {
    return isIncludePathAllowedImpl(includePath, entryDir,
                                    projectRoot, reason);
}
QStringList extractIncludeArgs(const QStringList &args) {
    return extractIncludeArgsImpl(args);
}
QStringList splitCommandString(const QString &cmd) {
    return splitCommandStringImpl(cmd);
}
// ANTS-2185 — test hook for the scoped-positional argv-injection guard.
QString flagSafeScopedPath(const QString &p) {
    return flagSafeScopedPathImpl(p);
}

namespace {

bool holdsEslintConfig(const QDir &dir) {
    const QStringList configs = dir.entryList(
        {QStringLiteral("eslint.config.*"), QStringLiteral(".eslintrc"),
         QStringLiteral(".eslintrc.*")}, QDir::Files | QDir::Hidden);
    if (!configs.isEmpty()) return true;
    const auto manifest = readProjectFile(dir.filePath(QStringLiteral("package.json")));
    return manifest && QJsonDocument::fromJson(*manifest).object()
                           .contains(QStringLiteral("eslintConfig"));
}

// ESLint looks in a folder, then in each one above it.
bool eslintConfigAtOrAbove(QDir dir) {
    do {
        if (holdsEslintConfig(dir)) return true;
    } while (dir.cdUp());
    return false;
}

// Is there a config below `projectRoot`? Looks past the folders a whole-tree
// run leaves out, and gives up after kFolderLimit folders.
bool eslintConfigBelow(const QString &projectRoot) {
    constexpr int kFolderLimit = 5000;
    QStringList queue{projectRoot};
    for (int i = 0; i < queue.size() && i < kFolderLimit; ++i) {
        const QDir dir(queue.at(i));
        if (i > 0 && holdsEslintConfig(dir)) return true;
        const QStringList subs =
            dir.entryList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks);
        for (const QString &sub : subs) {
            if (sub.startsWith(QLatin1String("build"))
                || AuditEngine::excludedDirNames().contains(sub))
                continue;
            queue << dir.filePath(sub);
        }
    }
    return false;
}

}  // namespace

QString eslintSkipReason(const QString &projectRoot, bool named,
                         const QStringList &scopedPaths) {
    const QDir root(projectRoot);
    const bool configured = eslintConfigAtOrAbove(root);
    if (!named)
        return configured
            ? QStringLiteral("runs_project_code: name eslint in tools to run it")
            : QString();
    if (configured) return QString();
    // ANTS-8076 — a monorepo keeps one config per package.
    for (const QString &path : scopedPaths) {
        const QFileInfo target(root.absoluteFilePath(path));
        if (eslintConfigAtOrAbove(QDir(target.isDir() ? target.absoluteFilePath()
                                                      : target.absolutePath())))
            return QString();
    }
    return eslintConfigBelow(projectRoot)
        ? QStringLiteral("no_eslint_config at the project root; configs sit in "
                         "subfolders, so give paths under one")
        : QStringLiteral("no_eslint_config");
}

// ANTS-3394 — test hook delegating to the anonymous-namespace argv builder.
QStringList toolArgv(const QString &tool, const QString &projectRoot,
                     const QStringList &scopedPaths,
                     const QStringList &excludePaths) {   // ANTS-3710
    return AuditRunner::toolArgv(tool, projectRoot, scopedPaths, {}, {},
                                 excludePaths);
}

// ANTS-1820 — test hook delegating to the anonymous-namespace parser.
ParsedCounts parseWithSuppression(const QString &tool, const QString &raw,
                                  int sampleCap,
                                  const ants::auditfp::Ledger &learnedFps,
                                  const QString &allowlistPath,
                                  const QStringList &ignoredDirs,
                                  const QString &root) {
    // ANTS-3615 — compile the allowlist through the same engine loader
    // runAudit uses, so the test exercises the real path (hardening included).
    const QList<AuditEngine::AllowlistEntry> allowlist =
        allowlistPath.isEmpty() ? QList<AuditEngine::AllowlistEntry>{}
                                : AuditEngine::loadAllowlist(allowlistPath);
    const ParsedOutput p =
        parseToolOutput(tool, raw, sampleCap, learnedFps, allowlist,
                        ignoredDirs, root);
    // ANTS-1870 — every finding must carry a 16-lowercase-hex fp.
    static const QRegularExpression rxFp(QStringLiteral("^[0-9a-f]{16}$"));
    bool allHex = !p.findings.isEmpty();
    for (const QJsonValue &v : p.findings) {
        if (!rxFp.match(v.toObject().value(QStringLiteral("fp")).toString())
                 .hasMatch()) {
            allHex = false;
            break;
        }
    }
    bool allTagged = !p.findings.isEmpty();
    for (const QJsonValue &v : p.findings)
        if (v.toObject().value(QStringLiteral("tool")).toString() != tool) allTagged = false;
    ParsedCounts c{};
    c.allFindingsNameTheirTool = allTagged;   // ANTS-6540
    for (const QJsonValue &v : p.findings) {
        c.fingerprints << v.toObject().value(QStringLiteral("fp")).toString();
        c.contexts << v.toObject().value(QStringLiteral("ctx")).toString();
    }
    c.rawCount              = p.rawCount;
    c.afterFilterCount      = p.rawCount - p.suppressedCount;
    c.sampleCount           = static_cast<int>(p.samples.size());
    c.findingsCount        = static_cast<int>(p.findings.size());
    c.findingsTruncated     = !p.cutFiles.isEmpty();
    c.allFindingsHaveHexFp  = allHex;
    c.aborted               = p.aborted;  // ANTS-3395
    c.parseFailureFiles     = p.parseFailureFiles;  // ANTS-3585
    c.parseFailureReasons   = p.parseFailureReasons;  // ANTS-3706
    c.samples               = p.samples;              // ANTS-7414
    return c;
}

int confidenceFor(const QString &tool, const QJsonObject &finding,
                  bool corroborated) {
    Finding f;
    const QString level =
        sarifLevelFor(finding.value(QStringLiteral("severity")).toString());
    f.severity = level == QLatin1String("error")   ? Severity::Critical
               : level == QLatin1String("warning") ? Severity::Major
                                                   : Severity::Minor;
    // ANTS-2003 — the dialog scores gitleaks as its secrets check.
    f.source = tool == QLatin1String("gitleaks") ? QStringLiteral("secrets")
                                                 : tool;
    // Tools print project-relative paths; the dialog's test-path match wants
    // a separator before `tests/`, so give a relative path a leading one.
    const QString file = finding.value(QStringLiteral("file")).toString();
    f.file = file.startsWith(QLatin1Char('/')) ? file : QLatin1Char('/') + file;
    f.message = finding.value(QStringLiteral("message")).toString();
    f.highConfidence = corroborated;
    return AuditEngine::computeConfidence(f);
}

QHash<QString, QJsonArray> applyConfidenceFloor(
    const QHash<QString, QJsonArray> &findingsByTool, int floor,
    QHash<QString, int> *dropped) {
    // file:line -> the tools that reported it, the dialog's corroboration.
    auto locationOf = [](const QJsonObject &o) {
        const int line = o.value(QStringLiteral("line")).toInt();
        const QString file = o.value(QStringLiteral("file")).toString();
        return (file.isEmpty() || line <= 0)
            ? QString() : file + QLatin1Char(':') + QString::number(line);
    };
    QHash<QString, QSet<QString>> toolsAt;
    for (auto it = findingsByTool.constBegin(); it != findingsByTool.constEnd(); ++it)
        for (const QJsonValue &v : it.value()) {
            const QString loc = locationOf(v.toObject());
            if (!loc.isEmpty()) toolsAt[loc].insert(it.key());
        }

    QHash<QString, QJsonArray> kept;
    for (auto it = findingsByTool.constBegin(); it != findingsByTool.constEnd(); ++it) {
        QJsonArray &out = kept[it.key()];
        int gone = 0;
        for (const QJsonValue &v : it.value()) {
            QJsonObject o = v.toObject();
            const QString loc = locationOf(o);
            const bool corroborated =
                !loc.isEmpty() && toolsAt.value(loc).size() >= 2;
            const int score = confidenceFor(it.key(), o, corroborated);
            if (score < floor) { ++gone; continue; }
            o[QStringLiteral("confidence")] = score;
            out.append(o);
        }
        if (dropped) (*dropped)[it.key()] = gone;
    }
    return kept;
}

}  // namespace internal

namespace {

// ANTS-3605 — the in-process audit lanes (spec↔code / contract-doc /
// changelog↔test drift). GUI-free FeatureCoverage free functions, not QProcess
// tools. Each emits `file:line: message`, which ToolRecorder::record's parseToolOutput
// line-fallback parses like any plain-text tool.
QList<internal::InProcessLane> inProcessLanes() {
    return {
        {QStringLiteral("spec_code_drift"), &FeatureCoverage::runSpecDriftCheck},
        {QStringLiteral("contract_doc_drift_standards"),
         &FeatureCoverage::runContractDocDriftStandardsCheck},
        {QStringLiteral("contract_doc_drift_specs"),
         &FeatureCoverage::runContractDocDriftSpecsCheck},
        {QStringLiteral("changelog_test_coverage"),
         &FeatureCoverage::runChangelogCoverageCheck},
    };
}

// The envelope's preview of a findings array: at most
// kSamplesPerToolDefault entries (NOT the caller's top_findings_count, which
// defaults to 0), without the internal `fp` and `ctx`. Callers keep exact counts.
QJsonArray previewFindings(const QJsonArray &src) {
    QJsonArray out;
    for (int i = 0; i < src.size() && out.size() < kSamplesPerToolDefault; ++i) {
        QJsonObject o = src.at(i).toObject();
        o.remove(QStringLiteral("fp"));
        o.remove(QStringLiteral("ctx"));
        out.append(o);
    }
    return out;
}

// ANTS-1706 — compare this run against the pinned baseline, then (on
// saveBaseline) pin this run in its place. Only tools present in both are
// compared: a tool the baseline never ran would report every finding as new.
// The comparison reads the findings the confidence floor left shown; the save
// reads them all, so a floor never shrinks the baseline.
void applyBaseline(const QString &canonProject, const RunRequest &req,
                   const QHash<QString, QJsonArray> &findingsByTool,
                   const QHash<QString, QJsonArray> &shownFindingsByTool,
                   bool findingsTruncated, RunResult &r) {
    const AuditCache::SidecarLoad base = AuditCache::readFindingsSidecar(
        canonProject, QLatin1String(AuditCache::kBaselineBasename));
    if (base.present) {
        QJsonObject sb;
        if (!base.valid) {
            sb[QStringLiteral("unavailable_reason")] =
                QStringLiteral("baseline_unreadable");
        } else if (base.truncated) {
            sb[QStringLiteral("unavailable_reason")] =
                QStringLiteral("baseline_truncated");
        } else if (findingsTruncated) {
            sb[QStringLiteral("unavailable_reason")] =
                QStringLiteral("findings_truncated");
        } else {
            QJsonArray current;
            QJsonArray notInBaseline;
            for (auto it = r.byTool.constBegin(); it != r.byTool.constEnd(); ++it) {
                if (!base.tools.contains(it.key())) {
                    notInBaseline.append(it.key());
                    continue;
                }
                for (const auto elems = shownFindingsByTool.value(it.key());
                     const QJsonValue &v : elems)
                    current.append(v);
            }
            const QJsonArray fresh =
                AuditDelta::newSinceBaseline(current, base.findings);
            sb[QStringLiteral("new")]               = previewFindings(fresh);
            sb[QStringLiteral("new_count")]         = fresh.size();
            sb[QStringLiteral("baseline_commit")]   = base.commit;
            sb[QStringLiteral("baseline_saved_at")] = base.isoTimestamp;
            if (!notInBaseline.isEmpty())
                sb[QStringLiteral("tools_not_in_baseline")] = notInBaseline;
        }
        r.sinceBaseline = sb;
    }
    if (!req.saveBaseline) return;
    // A tool that timed out or crashed reported part of its findings; pinning
    // them would show the rest as new next time. Leave it out, and name it.
    QStringList tools, leftOut;
    QJsonArray findings;
    for (auto it = r.byTool.constBegin(); it != r.byTool.constEnd(); ++it) {
        if (it->status != QLatin1String("ok")) {
            leftOut.append(it.key());
            continue;
        }
        tools.append(it.key());
        for (const auto elems = findingsByTool.value(it.key()); const QJsonValue &v : elems)
            findings.append(v);
    }
    tools.sort();
    const QString path = AuditCache::writeBaseline(
        canonProject, findings, tools, findingsTruncated);
    if (path.isEmpty()) {
        r.baselineError = QStringLiteral(
            "the baseline could not be written in %1; the earlier one, if any, stands")
                .arg(AuditCache::cacheDir(canonProject));
        return;
    }
    leftOut.sort();
    QJsonObject saved;
    saved[QStringLiteral("path")]           = path;
    saved[QStringLiteral("findings_count")] = findings.size();
    saved[QStringLiteral("tools")]          = QJsonArray::fromStringList(tools);
    // ANTS-8093 — a baseline that is not whole says so.
    if (findingsTruncated) saved[QStringLiteral("findings_truncated")] = true;
    if (!leftOut.isEmpty())
        saved[QStringLiteral("tools_left_out")] = QJsonArray::fromStringList(leftOut);
    r.baselineSaved = std::move(saved);
}

// Records a refusal on `r`. Returns false, so a check can end in
// `return refuse(…);`.
bool refuse(RunResult &r, const QString &code, const QString &error) {
    r.ok    = false;
    r.code  = code;
    r.error = error;
    return false;
}

// Refuses the first argument that is out of range or unsafe. It does no
// filesystem or process work, so it runs before the concurrency slot is
// taken and a malformed request is refused whether or not the host is busy.
bool validateRequest(const RunRequest &req, const QString &canonProject,
                     RunResult &r) {
    // ── INV-2 / PathValidation. caller_cwd → canonical projectRoot.
    if (canonProject.isEmpty() || !QFileInfo(canonProject).isDir())
        return refuse(r, QStringLiteral("bad_path"), QStringLiteral(
            "audit_run: caller_cwd \"%1\" does not canonicalise to "
            "an existing directory").arg(req.projectRoot));

    // ── INV-16 / range checks.
    if (req.capPerToolSeconds < kCapPerToolMin ||
        req.capPerToolSeconds > kCapPerToolMax)
        return refuse(r, QStringLiteral("bad_args"), QStringLiteral(
            "audit_run: cap_per_tool_seconds %1 out of [%2, %3]")
                .arg(req.capPerToolSeconds)
                .arg(kCapPerToolMin).arg(kCapPerToolMax));
    if (req.topFindingsCount < kTopFindingsMin ||
        req.topFindingsCount > kTopFindingsMax)
        return refuse(r, QStringLiteral("bad_args"), QStringLiteral(
            "audit_run: top_findings_count %1 out of [%2, %3]")
                .arg(req.topFindingsCount)
                .arg(kTopFindingsMin).arg(kTopFindingsMax));
    if (req.minConfidence < 0 || req.minConfidence > 100)
        return refuse(r, QStringLiteral("bad_args"), QStringLiteral(
            "audit_run: min_confidence %1 out of [0, 100]")
                .arg(req.minConfidence));

    // ── ANTS-1706 — a baseline pinned from a narrowed run would hold only
    // part of the tree, so every finding outside it would read as new.
    if (req.saveBaseline) {
        const bool wholeTree = req.scope.isEmpty()
            || req.scope == QLatin1String("auto")
            || req.scope == QLatin1String("full");
        if (!wholeTree || !req.paths.isEmpty() || !req.checks.isEmpty())
            return refuse(r, QStringLiteral("bad_args"), QStringLiteral(
                "audit_run: save_baseline needs a whole-tree run (scope "
                "auto or full, no paths, no checks)"));
    }

    // ── INV-15 / scope tag sanitisation.
    if (req.scope.startsWith(QLatin1String("since-tag:"))) {
        const QString tag = req.scope.mid(10);
        if (!isScopeTagSafe(tag))
            return refuse(r, QStringLiteral("bad_scope"), QStringLiteral(
                "audit_run: scope \"%1\" fails since-tag sanitisation "
                "(must match ^[A-Za-z0-9._/+-]{1,128}$ and not start "
                "with '-')").arg(req.scope));
    }

    // ── ANTS-1512 / scoped-paths sanitisation. Each path is run through
    // the isAuditArgSafe gate. Refuse the
    // whole call on any unsafe entry — silently dropping bad paths would
    // mask a typo + still run the unscoped tool, which violates "narrow
    // means narrow".
    for (const QString &p : req.paths) {
        if (!isAuditArgSafe(p))
            return refuse(r, QStringLiteral("bad_args"), QStringLiteral(
                "audit_run: paths entry \"%1\" fails argv-safety "
                "sanitisation").arg(p));
    }
    // ── ANTS-6897 — only `auto` reads `paths`. `full` and the narrowing
    // scopes build their own file list (resolveScope), so `paths` was
    // dropped and the run scanned other files under ok:true.
    if (!req.paths.isEmpty()
        && (req.scope == QLatin1String("full")
            || req.scope == QLatin1String("files")
            || req.scope == QLatin1String("branch-diff")
            || req.scope == QLatin1String("since-last-run")
            || req.scope.startsWith(QLatin1String("since-tag:"))))
        return refuse(r, QStringLiteral("bad_args"), QStringLiteral(
            "audit_run: scope \"%1\" scans its own file list and ignores "
            "paths; to scan only the given paths, omit scope or pass "
            "\"auto\"").arg(req.scope));
    // ── ANTS-3710 / exclude-paths sanitisation. Same gate and same
    // refuse-the-whole-call posture as `paths` above: a typo'd exclusion that
    // was silently dropped would leave the caller reading a noisy result as
    // if it had been filtered.
    for (const QString &p : req.excludePaths) {
        if (!isAuditArgSafe(p))
            return refuse(r, QStringLiteral("bad_args"), QStringLiteral(
                "audit_run: exclude_paths entry \"%1\" fails argv-safety "
                "sanitisation").arg(p));
    }
    // ── ANTS-1512 / scoped-checks sanitisation + tool-compatibility
    // gate. checks is honoured by clang-tidy only; refuse for other
    // tools rather than silently ignore.
    for (const QString &c : req.checks) {
        if (!isAuditCheckSafe(c))
            return refuse(r, QStringLiteral("bad_args"), QStringLiteral(
                "audit_run: checks entry \"%1\" fails sanitisation "
                "(allowed: ^-?[A-Za-z0-9_*.,-]+$, length ≤ 128)").arg(c));
    }
    if (!req.checks.isEmpty()) {
        for (const QString &t : req.tools) {
            if (!toolHonoursChecks(t))
                return refuse(r, QStringLiteral("bad_args"), QStringLiteral(
                    "audit_run: checks parameter is honoured only by "
                    "clang-tidy; requested tool \"%1\" does not support "
                    "it. Pass tools=[\"clang-tidy\"] or drop checks=.")
                        .arg(t));
        }
    }
    // ── ANTS-3626 — an unrecognised `formats` entry is refused: it would
    // suppress the ["sarif"] default and match neither writer, so the run
    // would write no artifact and still report ok:true. An EMPTY array is
    // valid and keeps the default (writeArtifacts).
    for (const QString &f : req.formats) {
        if (f != QLatin1String("sarif") && f != QLatin1String("html"))
            return refuse(r, QStringLiteral("bad_args"), QStringLiteral(
                "audit_run: formats entry \"%1\" not recognised "
                "(accepted: \"sarif\", \"html\")").arg(f));
    }
    return true;
}

// What the scope step hands the run: each tool's positional file list, and
// the since-last-run state the findings delta needs after the tools finish.
struct ScopePlan {
    // Each tool's scoped list, or the caller's `req.paths` under `auto` or
    // a demoted full scan.
    QHash<QString, QStringList> perToolPaths;
    // ANTS-1870 — `sinceLastRunActive` is set only for an actually-narrowed,
    // non-empty `since-last-run`; `priorFindingsFile` is the prior run's
    // sidecar basename (empty → no baseline → no_prior_findings).
    QSet<QString> sinceLastRunChangedFiles;
    bool          sinceLastRunActive = false;
    QString       priorFindingsFile;
    // ANTS-3605 — set true only under a narrowed (file-diff) scope with
    // changes; gates OFF the whole-project in-process drift lanes, which
    // would otherwise report drift unrelated to the changed-file set
    // (mirroring the not_file_scoped skip of repo-global tools like gitleaks).
    bool          scopeNarrowed = false;
    // ANTS-7984 — the files shellcheck reads (shellScriptsImpl), in place
    // of its perToolPaths entry, which still drives its coverage fields.
    QStringList   shellScripts;

    // The positionals toolArgv gets for `tool`.
    QStringList argvPaths(const QString &tool) const {
        if (tool == "vulture" && scopeNarrowed) return {};
        return tool == QLatin1String("shellcheck") ? shellScripts
                                                   : perToolPaths.value(tool);
    }
};

// The commit since-last-run diffs from: the newest one a run checked in full.
// A manifest with no anchor_commit has it in `commit`.
QString anchorCommitOf(const QJsonObject &lastRun) {
    return lastRun.value(lastRun.contains(QStringLiteral("anchor_commit"))
                             ? QStringLiteral("anchor_commit")
                             : QStringLiteral("commit")).toString();
}

// last_run: the files with uncommitted changes at that run, whose findings came
// from text no commit holds. Null when there were too many to list, or git
// could not say.
constexpr QLatin1String kUncommittedKey("uncommitted_files");
constexpr qsizetype kMaxUncommitted = 2000;

// What this run records under that key. A run that did not move the anchor
// re-checked only part, so it keeps the earlier names too.
QJsonValue uncommittedForRecord(const QString &canonProject, const QJsonObject &priorLastRun,
                                bool advanceAnchor) {
    const QJsonValue before = priorLastRun.value(kUncommittedKey);
    if (!advanceAnchor && before.isNull()) return QJsonValue::Null;
    bool ok = false;
    QStringList files = AuditScope::uncommittedFiles(canonProject, &ok);
    if (!ok) return QJsonValue::Null;
    if (!advanceAnchor)
        for (const auto names = before.toArray(); const QJsonValue &v : names)
            if (!files.contains(v.toString())) files << v.toString();
    if (files.size() > kMaxUncommitted) return QJsonValue::Null;
    return QJsonArray::fromStringList(files);
}

// The file-scoped tools that checked everything up to that commit.
QStringList anchorToolsOf(const QJsonObject &lastRun) {
    QStringList tools;
    if (lastRun.contains(QStringLiteral("anchor_tools"))) {
        for (const auto listed = lastRun.value(QStringLiteral("anchor_tools")).toArray();
             const QJsonValue &v : listed)
            tools << v.toString();
        return tools;
    }
    const QJsonObject byTool = lastRun.value(QStringLiteral("by_tool")).toObject();
    for (auto it = byTool.constBegin(); it != byTool.constEnd(); ++it)
        if (kKnownTools().contains(it.key()) && AuditScope::isFileScopedTool(it.key())
            && it.value().toObject().value(QStringLiteral("status")).toString()
                   == QLatin1String("ok"))
            tools << it.key();
    return tools;
}

// ANTS-8093 — the caller's `paths` that `tool` can read: its folders, and the
// files in its language. A script with no extension goes by its first line.
QStringList pathsForTool(const QString &canonProject, const QStringList &paths,
                         const QString &tool) {
    QStringList kept;
    for (const QString &p : paths) {
        const QString abs = QDir(canonProject).filePath(p);
        const QFileInfo fi(abs);
        bool reads = fi.isDir() || !AuditScope::filterForTool({p}, tool).isEmpty();
        if (!reads && fi.isFile() && !fi.fileName().contains(QLatin1Char('.'))) {
            QFile f(abs);
            const QByteArray first = f.open(QIODevice::ReadOnly) ? f.readLine(256) : QByteArray();
            reads = first.startsWith("#!") && first.contains("python")
                && !AuditScope::filterForTool({QStringLiteral("x.py")}, tool).isEmpty();
        }
        if (reads) kept.append(p);
    }
    return kept;
}

// ── ANTS-1504 — narrowing-scope resolution. A narrowing scope
// (since-last-run / files / branch-diff / since-tag) resolves the
// changed-file set and runs each file-oriented tool against only its
// matching files; repo-global tools and tools with no
// matching changed file are skipped and removed from `toolAbsPath`.
// `auto` (default) keeps the full tree. Returns false when the changeset
// is empty: `r` then holds the finished reply.
bool resolveScope(const RunRequest &req, const QString &canonProject,
                  QHash<QString, QString> &toolAbsPath, ScopePlan &plan,
                  RunResult &r) {
    QHash<QString, QStringList> &perToolPaths = plan.perToolPaths;
    // ANTS-7198 — project-wide tools scan the whole tree whatever `paths`
    // says, so they get none, and their coverage fields say so.
    const auto applyFullScan = [&](const QString &resolvedLabel) {
        r.scopeResolved = resolvedLabel;
        // Explicit paths for Vulture and workflow tools must match their languages.
        const bool sort = !req.paths.isEmpty() && req.tools.size() != 1;
        QStringList none;
        for (auto it = toolAbsPath.constBegin();
             it != toolAbsPath.constEnd(); ++it) {
            const QString &tool = it.key();
            QStringList given =
                AuditScope::isFileScopedTool(tool) ? req.paths : QStringList{};
            if ((sort || tool == "vulture") && !given.isEmpty() && !AuditScope::isWorkflowTool(tool)) {
                given = pathsForTool(canonProject, given, tool);
                if (given.isEmpty()) none << tool;
            }
            perToolPaths[tool] = given;
        }
        for (const QString &tool : std::as_const(none)) {
            toolAbsPath.remove(tool);
            r.toolsSkipped.append({tool, QStringLiteral("no_paths_for_languages")});
        }
    };

    // ── ANTS-2015 — `full`: deterministic whole-tree sweep, independent
    // of git diff state. clazy/clang-tidy need explicit source positionals
    // or they scan nothing, so `auto` (empty positionals) makes a full
    // clazy run impossible on a clean tree. Hand the file-scoped tools the
    // tracked src/ list; the repo-global scanners and any
    // tool whose language has no src/ file fall back to their own full scan
    // via empty paths. No tool is skipped — full means full.
    if (req.scope == QLatin1String("full")) {
        r.scopeResolved = QStringLiteral("full");
        bool listed = false;
        const QStringList sources =
            AuditScope::enumerateSourceFiles(canonProject, &listed);
        // ANTS-8093 — with no list each tool walks the tree itself, as under
        // `auto`, and clazy and clang-tidy check nothing.
        if (!listed) {
            r.scopeDemoted       = QStringLiteral("auto");
            r.scopeDemotedReason = QStringLiteral("git_failed");
        }
        r.changedFilesCount = static_cast<int>(sources.size());
        for (auto it = toolAbsPath.constBegin();
             it != toolAbsPath.constEnd(); ++it) {
            const QString &tool = it.key();
            if (!AuditScope::isFileScopedTool(tool) || tool == "vulture") {
                perToolPaths[tool] = {};  // full repo (ANTS-7198)
                continue;
            }
            QStringList safe;
            for (const QString &p : AuditScope::filterForTool(sources, tool))
                if (isAuditArgSafe(p)) safe.append(p);
            perToolPaths[tool] = safe.isEmpty() ? req.paths : safe;
        }
        return true;
    }

    const QJsonObject priorLastRun =
        AuditCache::loadManifest(canonProject).lastRun;
    const QString priorCommit = anchorCommitOf(priorLastRun);
    AuditScope::Resolution sr =
        AuditScope::resolveChangedFiles(canonProject, req.scope, priorCommit);
    // ANTS-8093 — a file that had uncommitted changes when it was last checked
    // may have been put back since, which no diff shows.
    if (req.scope == QLatin1String("since-last-run") && sr.demotedReason.isEmpty()) {
        const QJsonValue then = priorLastRun.value(kUncommittedKey);
        if (then.isNull()) {
            sr.demotedReason = QStringLiteral("prior_changes_unknown");
        } else {
            for (const auto files = then.toArray(); const QJsonValue &v : files) {
                const QString f = v.toString();
                if (!sr.files.contains(f) && QFileInfo(QDir(canonProject).filePath(f)).isFile())
                    sr.files.append(f);
            }
            sr.noChanges = sr.files.isEmpty();
        }
    }

    if (!sr.narrowed) {
        applyFullScan(req.scope.isEmpty() ? QStringLiteral("auto")
                                          : req.scope);
        return true;
    }
    if (!sr.demotedReason.isEmpty()) {
        // Stale-cache fallback → full scan (INV-6).
        r.scopeDemoted       = QStringLiteral("full");
        r.scopeDemotedReason = sr.demotedReason;
        applyFullScan(QStringLiteral("full"));
        return true;
    }
    if (sr.noChanges) {
        // Empty-changeset short-circuit (INV-7): spawn nothing, record
        // nothing — preserve the prior anchor for the next run.
        r.ok                = true;
        r.scopeResolved     = req.scope;
        r.scopeAnchorCommit = sr.anchorCommit;
        r.changedFilesCount = 0;
        r.noChanges         = true;
        return false;
    }

    // Narrowed with changes: per-tool filtered file sets
    // (INV-3 language filter / INV-4 global-tool skip / INV-5 path
    // safety drop).
    r.scopeResolved     = req.scope;
    r.scopeAnchorCommit = sr.anchorCommit;
    r.changedFilesCount = static_cast<int>(sr.files.size());
    plan.scopeNarrowed  = true;  // ANTS-3605 — skip whole-project lanes
    // ANTS-1870 — only `since-last-run` produces a findings delta
    // (§ 2.8 / INV-10). Capture the changed set + the prior sidecar
    // basename for the delta computation after the run completes.
    if (req.scope == QLatin1String("since-last-run")) {
        plan.sinceLastRunActive = true;
        for (const QString &f : sr.files)
            plan.sinceLastRunChangedFiles.insert(f);
        plan.priorFindingsFile = priorLastRun
            .value(QStringLiteral("findings_file")).toString();
    }
    QStringList toDrop;
    for (auto it = toolAbsPath.constBegin();
         it != toolAbsPath.constEnd(); ++it) {
        const QString &tool = it.key();
        if (!AuditScope::isFileScopedTool(tool)) {
            r.toolsSkipped.append({tool,
                QStringLiteral("not_file_scoped")});
            toDrop.append(tool);
            continue;
        }
        QStringList safe;
        for (const QString &p : AuditScope::filterForTool(sr.files, tool))
            if (isAuditArgSafe(p)) safe.append(p);
        if (safe.isEmpty()) {
            r.toolsSkipped.append({tool,
                QStringLiteral("no_changed_files_for_languages")});
            toDrop.append(tool);
            continue;
        }
        perToolPaths[tool] = safe;
    }
    for (const QString &t : toDrop) toolAbsPath.remove(t);
    return true;
}

// ── ANTS-3710 — apply exclude_paths to every positional file list, in
// one place, after whichever scope branch built it (isUnderAnyPath). The
// whole-tree half of the feature
// rides on each tool's native flag (toolExclusionArgs); this half is what
// covers a project that HAS a positional list.
void applyExcludePaths(const RunRequest &req,
                       QHash<QString, QString> &toolAbsPath,
                       ScopePlan &scope, RunResult &r) {
    if (req.excludePaths.isEmpty()) return;
    for (auto it = scope.perToolPaths.begin(); it != scope.perToolPaths.end(); ++it) {
        QStringList kept;
        for (const QString &p : it.value())
            if (!isUnderAnyPath(p, req.excludePaths)) kept.append(p);
        // ANTS-8093 — an emptied list is not "no list", which means the whole
        // tree.
        if (kept.isEmpty() && !it.value().isEmpty()) {
            toolAbsPath.remove(it.key());
            r.toolsSkipped.append({it.key(), QStringLiteral("all_paths_excluded")});
        }
        it.value() = kept;
    }
    // A file left out was not re-checked, so its earlier findings stand.
    scope.sinceLastRunChangedFiles.removeIf([&req](const QString &f) {
        return isUnderAnyPath(f, req.excludePaths);
    });
    r.excludePathsApplied = req.excludePaths;
    // Name the tools in THIS run that cannot honour it, so a partial
    // exclusion is visible rather than assumed complete.
    for (auto it = toolAbsPath.constBegin();
         it != toolAbsPath.constEnd(); ++it)
        if (!kExclusionCapableTools().contains(it.key()))
            r.excludePathsIgnoredBy.append(it.key());
    r.excludePathsIgnoredBy.sort();
}

void listWorkflows(const QString &root, QHash<QString, QString> &tools,
                   ScopePlan &scope, RunResult &r) {
    if (!tools.contains("zizmor") && !tools.contains("actionlint")) return;
    const QStringList workflows = AuditScope::workflowFiles(root);
    for (const QString tool : {"zizmor", "actionlint"}) {
        if (!tools.contains(tool)) continue;
        QStringList &paths = scope.perToolPaths[tool];
        QStringList selected;
        for (const QString &file : workflows)
            if (paths.isEmpty() || paths.contains(".") || isUnderAnyPath(file, paths))
                selected << file;
        if (selected.isEmpty()) {
            tools.remove(tool);
            r.toolsSkipped.append({tool, "no matching GitHub Actions workflows"});
        } else {
            paths = selected;
        }
    }
}

// ANTS-7984 — the shell scripts shellcheck reads. With none it is skipped:
// run with no file, shellcheck prints its usage instead of a report.
void listShellScripts(const RunRequest &req, const QString &canonProject,
                      const QStringList &gitIgnored,
                      QHash<QString, QString> &toolAbsPath, ScopePlan &scope,
                      RunResult &r) {
    const QString tool = QStringLiteral("shellcheck");
    if (!toolAbsPath.contains(tool)) return;
    scope.shellScripts = shellScriptsImpl(canonProject, scope.perToolPaths.value(tool),
                                          req.excludePaths, gitIgnored);
    if (!scope.shellScripts.isEmpty()) return;
    toolAbsPath.remove(tool);
    r.toolsSkipped.append({tool, QStringLiteral("no_shell_scripts")});
}

// ANTS-7860 — drops eslint when it has no config to run, and tells a default
// sweep of a project with one that eslint was left out.
void checkEslint(const RunRequest &req, const QString &canonProject,
                 const ScopePlan &scope,
                 QHash<QString, QString> &toolAbsPath, RunResult &r) {
    const QString tool = QStringLiteral("eslint");
    const bool named = toolAbsPath.contains(tool);
    if (!named && !req.tools.isEmpty()) return;
    const QString reason = internal::eslintSkipReason(
        canonProject, named, scope.perToolPaths.value(tool));
    if (reason.isEmpty()) return;
    toolAbsPath.remove(tool);
    r.toolsSkipped.append({tool, reason});
}

// True when a .clang-tidy that would apply to one of `paths` adds compiler
// arguments. clang-tidy takes them from the file, where the include check
// never sees them. An escaped or unreadable file counts, as it cannot be read.
bool tidyConfigAddsArgs(const QString &canonProject, const QStringList &paths) {
    static const QRegularExpression rxAddsArgs(
        QStringLiteral(R"(ExtraArgs|\\[xuU][0-9A-Fa-f])"));
    QStringList dirs{canonProject};
    for (const QString &p : paths) {
        const QFileInfo fi(QDir(canonProject).absoluteFilePath(p));
        QString dir = QDir::cleanPath(fi.isDir() ? fi.absoluteFilePath()
                                                 : fi.absolutePath());
        while (dir.startsWith(canonProject + QLatin1Char('/')) && !dirs.contains(dir)) {
            dirs << dir;
            dir = QFileInfo(dir).absolutePath();
        }
    }
    for (const QString &dir : std::as_const(dirs)) {
        const QString config = dir + QLatin1String("/.clang-tidy");
        if (!QFileInfo::exists(config)) continue;
        const auto raw = readProjectFile(config);
        if (!raw || rxAddsArgs.match(QString::fromUtf8(*raw)).hasMatch()) return true;
    }
    return false;
}

void checkTidyConfig(const QString &canonProject, const ScopePlan &scope,
                     QHash<QString, QString> &toolAbsPath, RunResult &r) {
    const QString tool = QStringLiteral("clang-tidy");
    if (!toolAbsPath.contains(tool)
        || !tidyConfigAddsArgs(canonProject, scope.perToolPaths.value(tool)))
        return;
    toolAbsPath.remove(tool);
    r.toolsSkipped.append({tool, QStringLiteral("config_adds_compiler_args")});
}

// The findings a run records on disk, as against the ones its reply shows.
struct RecordedFindings {
    QJsonArray carriedForwardForSarif;  // priorOnUntouched, tagged in SARIF
    // The whole-tree set the next sidecar holds: AuditDelta's `merged`
    // under since-last-run, the current set under auto/full.
    QJsonArray mergedForRecord;
    QStringList findingsTools;
    bool       mergedTruncated = false;
    // ANTS-5228 — what the caps shed; empty with mergedTruncated: not known.
    AuditDelta::CutFiles cutFiles;
    // Whether this run moves the since-last-run anchor to HEAD; if not, the
    // anchor it keeps.
    bool        advanceAnchor = true;
    QString     heldAnchor;
    QStringList anchorTools;
};

// ── INV-12 / SARIF + optional HTML, then the run's manifest entry.
//
// ANTS-1555 — route through `<root>/.audit_cache/` when the
// project root is writeable; fall back to allocFallbackPath on failure so
// `sarifPath` stays meaningful for callers. `cachePath` is set
// only on the cache-hit branch.
void writeArtifacts(const RunRequest &req, const QString &canonProject,
                    const QHash<QString, QString> &rawByTool,
                    const QHash<QString, QJsonArray> &fullFindingsByTool,
                    const RecordedFindings &recorded,
                    const QElapsedTimer &elapsed, RunResult &r) {
    const QStringList formats = req.formats.isEmpty()
        ? QStringList{QStringLiteral("sarif")} : req.formats;

    const AuditCache::IsoNow iso     = AuditCache::isoNow();
    const AuditCache::GitInfo gitI   = AuditCache::gitInfo(canonProject);

    bool sarifDocTruncated = false;   // ANTS-3629 — cross-tool shed flag
    QString cacheSarifAbs;
    QString cacheHtmlAbs;
    if (formats.contains(QLatin1String("sarif"))) {
        cacheSarifAbs = AuditCache::sarifPathFor(canonProject,
                                                 iso.forFilename,
                                                 gitI.shortSha);
        QString cacheWhy;   // ANTS-6981 — why the cache write failed
        if (!cacheSarifAbs.isEmpty()
         && ensurePrivateDir(AuditCache::cacheDir(canonProject))  // ANTS-1988 — 0700
         && writeSarif(cacheSarifAbs, r.byTool, rawByTool, req.projectRoot,
                       fullFindingsByTool, recorded.carriedForwardForSarif,
                       &sarifDocTruncated, &cacheWhy)) {
            r.sarifPath = cacheSarifAbs;
            r.cachePath = cacheSarifAbs;
        } else {
            if (cacheSarifAbs.isEmpty())
                cacheWhy = QStringLiteral("no cache path");
            else if (cacheWhy.isEmpty())
                cacheWhy = QStringLiteral("cannot create %1")
                               .arg(AuditCache::cacheDir(canonProject));
            const QString cacheTried = cacheSarifAbs;
            // Fall back to allocFallbackPath so callers depending on
            // sarifPath still work even on read-only roots.
            cacheSarifAbs.clear();
            const QString sp = allocFallbackPath(QStringLiteral("sarif"));
            QString fallbackWhy;
            if (writeSarif(sp, r.byTool, rawByTool, req.projectRoot,
                           fullFindingsByTool, recorded.carriedForwardForSarif,
                           &sarifDocTruncated, &fallbackWhy)) {
                r.sarifPath = sp;
            } else {
                // ANTS-6981 — both writes failed: the reply keeps ok:true and
                // the findings, and says why no sarif_path came back.
                r.sarifError = QStringLiteral("cache %1: %2; fallback %3: %4")
                                   .arg(cacheTried, cacheWhy, sp, fallbackWhy);
            }
        }
        // ANTS-3629 — a cross-tool shed is truncation too. Without this,
        // N tools each individually under the per-tool cap could sum past
        // the document ceiling and the envelope would still report
        // findings_truncated:false.
        if (sarifDocTruncated) r.findingsTruncated = true;
    }
    if (formats.contains(QLatin1String("html"))) {
        QString hp;
        if (!r.cachePath.isEmpty()) {
            cacheHtmlAbs = AuditCache::htmlPathFor(canonProject,
                                                   iso.forFilename,
                                                   gitI.shortSha);
            hp = cacheHtmlAbs;
        } else if (!r.sarifPath.isEmpty()) {
            // Fallback SARIF: mirror the sibling .html naming.
            hp = r.sarifPath;
            hp.chop(static_cast<int>(strlen(".sarif")));
            hp += QStringLiteral(".html");
        } else {
            hp = allocFallbackPath(QStringLiteral("html"));
        }
        QString why;
        if (writeHtml(hp, r.byTool, &why)) r.htmlPath = hp;
        else r.htmlError = QStringLiteral("%1: %2").arg(hp, why);
    }

    // ── ANTS-1555 / record the run in `.audit_cache/index.json`.
    // Only fires when the cache write succeeded — fallback
    // writes don't touch the manifest. priorRun is filled by
    // recordRun() from the manifest's pre-existing last_run.
    if (r.cachePath.isEmpty()) return;
    QJsonObject lastRunJson;
    lastRunJson[QStringLiteral("iso_timestamp")] = iso.forManifest;
    lastRunJson[QStringLiteral("commit")]        = gitI.shortSha;
    lastRunJson[QStringLiteral("anchor_commit")] =
        recorded.advanceAnchor ? gitI.shortSha : recorded.heldAnchor;
    lastRunJson[QStringLiteral("anchor_tools")] =
        QJsonArray::fromStringList(recorded.anchorTools);
    if (gitI.shortSha != QLatin1String("nogit"))
        lastRunJson[kUncommittedKey] = uncommittedForRecord(
            canonProject, AuditCache::loadManifest(canonProject).lastRun,
            recorded.advanceAnchor);
    if (!gitI.branch.isEmpty()) {
        lastRunJson[QStringLiteral("branch")] = gitI.branch;
    }
    lastRunJson[QStringLiteral("scope")] =
        req.scope.isEmpty() ? QStringLiteral("auto") : req.scope;
    // Store sarif/html as basenames inside the manifest; the
    // reaper resolves them to absolute paths relative to
    // .audit_cache/ (matches the "self-contained per-project
    // dir" invariant).
    lastRunJson[QStringLiteral("sarif")] =
        QFileInfo(cacheSarifAbs).fileName();
    if (!cacheHtmlAbs.isEmpty() && !r.htmlPath.isEmpty()
        && r.htmlPath == cacheHtmlAbs) {
        lastRunJson[QStringLiteral("html")] =
            QFileInfo(cacheHtmlAbs).fileName();
    }
    lastRunJson[QStringLiteral("elapsed_total_ms")] =
        static_cast<double>(elapsed.elapsed());
    lastRunJson[QStringLiteral("total_raw")]        = r.totalRaw;
    lastRunJson[QStringLiteral("total_actionable")] = r.totalActionable;
    QJsonObject byToolJson;
    for (auto it = r.byTool.constBegin();
         it != r.byTool.constEnd(); ++it) {
        QJsonObject t;
        t[QStringLiteral("elapsed_ms")] =
            static_cast<double>(it->elapsedMs);
        t[QStringLiteral("raw_count")]  = it->rawCount;
        t[QStringLiteral("status")]     = it->status;
        byToolJson[it.key()] = t;
    }
    lastRunJson[QStringLiteral("by_tool")] = byToolJson;
    lastRunJson["findings_tools"] = QJsonArray::fromStringList(recorded.findingsTools);
    lastRunJson["findings_empty"] = recorded.mergedForRecord.isEmpty() && recorded.cutFiles.isEmpty();
    // ANTS-1870 — the sidecar's `truncated` flag mirrors this; a later
    // clean run records false and self-heals the baseline (§ 2.6).
    lastRunJson[QStringLiteral("findings_truncated")] =
        recorded.mergedTruncated;

    QJsonObject prior;
    // ANTS-1870 — persist the whole-tree merged findings as the next
    // sidecar baseline. A known empty set needs no sidecar.
    const AuditCache::RecordedRun run = AuditCache::recordRun(
        canonProject, lastRunJson, &prior, recorded.mergedForRecord,
        recorded.cutFiles);
    r.priorRun = std::move(prior);
    // ANTS-8093 — the report is there (sarif_path), but nothing points to it.
    if (!run.ok) {
        r.cachePath.clear();
        r.cacheError = QStringLiteral(
            "this run could not be recorded in %1/index.json, so the next "
            "since-last-run compares with the run before it")
                .arg(AuditCache::cacheDir(canonProject));
    }
}

// The suppression sources a run reads, from req.suppressionsMode.
struct Suppressions {
    bool    on = true;
    QString allowlistPath;
};

// ── ANTS-3615 — honour `suppressions`. Before this the field was parsed
// into req.suppressionsMode and then never read: a caller passing
// "none" or "path:<file>" got no effect AND no refusal, which is worse
// than an unadvertised gap. The headless engine has three suppression
// sources — the ANTS-1820 learned-FP ledger, the project-local
// `.audit_allowlist.json` and the project's `audit_quiet_rules` — and
// `suppressions` governs them all.
// (`.audit_suppress` stays GUI-only: it is keyed by the line-grain
// dedupKey the runner never materialises, and the drift-resilient
// learned-FP ledger supersedes it for the headless path.)
bool resolveSuppressions(const RunRequest &req, const QString &canonProject,
                         Suppressions &out, RunResult &r) {
    out.allowlistPath = canonProject + QLatin1String("/.audit_allowlist.json");
    if (req.suppressionsMode.isEmpty()
        || req.suppressionsMode == QLatin1String("auto"))
        return true;
    if (req.suppressionsMode == QLatin1String("none")) {
        out.on = false;
        return true;
    }
    if (!req.suppressionsMode.startsWith(QLatin1String("path:")))
        return refuse(r, QStringLiteral("bad_args"), QStringLiteral(
            "audit_run: suppressions \"%1\" unrecognised; expected \"auto\", "
            "\"none\" or \"path:<file>\"").arg(req.suppressionsMode));
    // INV-2 — a caller-named suppression file must resolve INSIDE the
    // project root; otherwise `path:` is an arbitrary-file-read oracle
    // (a malformed-JSON qWarning would confirm existence).
    const QString named = req.suppressionsMode.mid(5);
    const QString canonNamed = QFileInfo(named).isAbsolute()
        ? QFileInfo(named).canonicalFilePath()
        : QFileInfo(canonProject + QLatin1Char('/') + named)
              .canonicalFilePath();
    if (canonNamed.isEmpty()
        || !(canonNamed == canonProject
             || canonNamed.startsWith(canonProject + QLatin1Char('/'))))
        return refuse(r, QStringLiteral("bad_path"), QStringLiteral(
            "audit_run: suppressions path \"%1\" does not resolve to an "
            "existing file under the project root").arg(named));
    out.allowlistPath = canonNamed;
    return true;
}

// The requested tools, each one this runner knows (INV-10).
bool checkToolNames(const RunRequest &req, QStringList &wantedTools,
                    RunResult &r) {
    wantedTools = req.tools;
    if (wantedTools.isEmpty()) wantedTools = kAutoDetectTools();  // ANTS-3418
    for (const QString &t : std::as_const(wantedTools)) {
        if (!kKnownTools().contains(t))
            return refuse(r, QStringLiteral("bad_tool"), QStringLiteral(
                "audit_run: unknown tool \"%1\"; allowed: %2")
                    .arg(t).arg(kKnownTools().join(QLatin1String(", "))));
    }
    return true;
}

// What drops a finding before it is counted, read once per run.
struct FindingFilters {
    // ANTS-1820 — the drift-resilient learned-FP ledger. The GUI dialog
    // records FPs into `.audit_cache/learned-fp.jsonl`; without this the
    // headless MCP/CI sweep re-surfaces every learned false positive.
    ants::auditfp::Ledger learnedFps;
    // ANTS-3615 — the project-local cross-detector allowlist, shared with
    // the GUI dialog via AuditEngine. Compiled once per run (each entry's
    // line_regex goes through isCatastrophicRegex + hardenUserRegex inside
    // the loader), then matched per finding in parseToolOutput.
    QList<AuditEngine::AllowlistEntry> allowlist;
    // ANTS-7154 — the folders git ignores; only the whole-tree tool runs
    // drop findings in them. Not a suppression, so suppressions:"none"
    // leaves it on.
    QStringList gitIgnored;
    ProjectRules project;
};

FindingFilters loadFindingFilters(const RunRequest &req, const QString &canonProject,
                                  const Suppressions &supp) {
    FindingFilters f;
    const ProjectSettings::Settings settings = ProjectSettings::load(canonProject);
    // A call that names its paths asked for them, skipped or not.
    if (!settings.auditSkip.isEmpty() && req.paths.isEmpty())
        f.project.skipped.emplace(AuditEngine::projectSkipEre(settings.auditSkip));
    f.learnedFps = supp.on ? ants::auditfp::Ledger::load(canonProject)
                           : ants::auditfp::Ledger(canonProject);
    if (supp.on) {
        f.project.quiet = settings.auditQuietRules;
        f.allowlist = AuditEngine::loadAllowlist(supp.allowlistPath);
    }
    f.gitIgnored = AuditEngine::gitIgnoredDirs(canonProject);
    return f;
}

// ── INV-10 / INV-14 — each wanted tool's absolute path. A tool not on PATH
// is reported as missing. Refuse only when no named binary can run.
// ANTS-3605 — an auto-detect sweep (empty req.tools) with no external tool
// on PATH is NOT refused: the in-process drift lanes need no external
// binary, so a tool-less host still gets that coverage — matching the GUI
// dialog, which always runs the lanes.
bool resolveToolPaths(const RunRequest &req, const QString &canonProject,
                      const QStringList &wantedTools,
                      QHash<QString, QString> &toolAbsPath, RunResult &r) {
    if (req.tools.isEmpty()) {
        r.toolsSkipped.append(ToolSkip{"deptry", "Name deptry in tools. Accurate results need the project’s packages installed."});
        r.toolsSkipped.append(ToolSkip{"typos", "Name typos in tools. Without a tuned word list it can report thousands of hits."});
        r.toolsSkipped.append(ToolSkip{"pip-audit", "Name pip-audit in tools. It asks an online server about the project’s packages."});
    }
    for (const QString &t : wantedTools) {
        if (t == "vulture" && req.tools.isEmpty()
            && !AuditProject::withOwnerLanguages(AuditProject::detect(canonProject)).has("python")) {
            r.toolsSkipped.append({t, "no Python files"});
            continue;
        }
        const QString abs = resolveToolFor(t, canonProject);
        if (abs.isEmpty()) {
            r.missingTools << t;
            r.toolsSkipped.append({t,
                QStringLiteral("not found on PATH")});
        } else if (t == "pip-audit" && !AuditScope::hasRequirements(canonProject)) {
            r.toolsSkipped.append({t, "no regular requirements.txt at the project root"});
        } else {
            toolAbsPath[t] = abs;
        }
    }
    if (!req.tools.isEmpty() && toolAbsPath.isEmpty() && !r.missingTools.isEmpty())
        return refuse(r, QStringLiteral("no_tools_runnable"), QStringLiteral(
            "audit_run: no requested tools resolved on PATH"));
    return true;
}

// ANTS-3605 — the in-process lanes run ONLY on a default auto-detect sweep
// (empty req.tools) at full scope: an explicit tools=[…] request scopes to
// those tools, and a narrowed file-diff scope skips whole-project checks.
// This mirrors AuditDialog::populateChecks.
QList<internal::InProcessLane> lanesToRun(const RunRequest &req,
                                          const ScopePlan &scope,
                                          RunResult &r) {
    if (!req.tools.isEmpty() || scope.scopeNarrowed) return {};
    QList<internal::InProcessLane> lanes = inProcessLanes();
    // ANTS-6981 — an earlier run's abandoned lane worker is still running:
    // skip the lanes rather than start a second one. External tools still run.
    if (!lanes.isEmpty() && g_abandonedLaneWorkers.load() > 0) {
        for (const internal::InProcessLane &lane : std::as_const(lanes))
            r.toolsSkipped.append({lane.id,
                QStringLiteral("an earlier run's in-process lane is still running")});
        lanes.clear();
    }
    return lanes;
}

// Turns each tool's and lane's raw output into its ToolResult on r.byTool,
// and keeps what the run's files need but the reply leaves out.
class ToolRecorder {
public:
    ToolRecorder(const QString &canonProject, const ScopePlan &scope,
                 const FindingFilters &filters, RunResult &r)
        : m_canonProject(canonProject), m_scope(scope), m_filters(filters),
          m_r(r) {}

    // Records the end of `tool` and returns true. A tool already recorded
    // keeps its first result, and the call returns false (INV-4).
    bool record(const QString &tool, const QString &status,
                const QString &rawOutput, qint64 elapsedMs, int exitCode = 0,
                const QByteArray &diagnostics = {});

    // Each tool's scrubbed output, cut to what writeSarif reads.
    QHash<QString, QString>    rawByTool;
    // ANTS-1870 — the FULL per-tool finding set (uncapped, with fp), kept
    // out of ToolResult so the envelope stays lean. Feeds the carry-forward
    // SARIF, the delta, and the recorded sidecar.
    QHash<QString, QJsonArray> fullFindingsByTool;
    AuditDelta::CutFiles       cutFiles;   // ANTS-5228 — past the per-tool cap

private:
    const QString        &m_canonProject;
    const ScopePlan      &m_scope;
    const FindingFilters &m_filters;
    RunResult            &m_r;
};

bool ToolRecorder::record(const QString &tool, const QString &status,
                          const QString &rawOutput, qint64 elapsedMs,
                          int exitCode, const QByteArray &diagnostics) {
    if (m_r.byTool.contains(tool)) return false;
    ToolResult tr;
    tr.tool       = tool;
    tr.status     = status;
    tr.elapsedMs  = elapsedMs;
    // Vulture needs the unchanged callers too. Only its findings are narrowed.
    QSet<QString> wanted;
    if (tool == "vulture" && m_scope.scopeNarrowed) {
        const auto files = m_scope.perToolPaths.value(tool);
        wanted = QSet<QString>(files.cbegin(), files.cend());
    }
    tr.pathsGiven = wanted.isEmpty() ? m_scope.perToolPaths.value(tool).size() : 0;
    // clazy and clang-tidy handed no file scan nothing, unlike the tools that
    // fall back to the project root.
    tr.wholeProject = tr.pathsGiven == 0 && tool != QLatin1String("clazy")
                      && tool != QLatin1String("clang-tidy");
    // ANTS-2188 — scrub well-known secret shapes from the raw tool
    // output at this single capture point, before it reaches either
    // sink: rawByTool (→ the SARIF notification text written to
    // .audit_cache/*.sarif) or parseToolOutput (→ samples /
    // top_findings returned over MCP). trivy's `--scanners secret`
    // surfaces the literal secret value; gitleaks already runs
    // `--redact` but trivy did not, so the secret would otherwise
    // leak verbatim to disk and back to the LLM (OWASP LLM06).
    // Scrubbing before the JSON parse is safe: the [REDACTED:*] token
    // and the secret char-classes contain no quotes, so JSON string
    // values stay balanced and rawCount is unaffected.
    const QString scrubbed = SecretRedact::scrub(rawOutput).text;
    // ANTS-7314 — writeSarif reads only this much, and whether it is
    // empty, so the rest is not kept until writeArtifacts.
    rawByTool[tool] = scrubbed.left(kSarifNotificationMaxChars);
    ParsedOutput parsed =
        parseToolOutput(tool, scrubbed, kSamplesPerToolDefault,
                        m_filters.learnedFps, m_filters.allowlist,
                        tr.wholeProject ? m_filters.gitIgnored : QStringList{},
                        m_canonProject, m_filters.project, wanted);
    if (tool == "pip-audit") m_r.packagesNotChecked = parsed.packagesNotChecked;
    if (tool == "vulture") {
        bool parseErrorsOnly = true;
        for (const auto &line : QString::fromUtf8(diagnostics).split('\n', Qt::SkipEmptyParts)) {
            const auto loc = AuditEngine::parseLocatedLine(AuditEngine::checkerText(line));
            if (!loc) {
                parseErrorsOnly = false;
                continue;
            }
            parsed.parseFailureReasons.insert(loc->file, "Python syntax error");
        }
        parsed.parseFailureFiles = parsed.parseFailureReasons.keys();
        if (exitCode == 1 && parseErrorsOnly && !parsed.parseFailureFiles.isEmpty()
            && scrubbed.trimmed().isEmpty()) exitCode = 0;
    }
    tr.rawCount         = parsed.rawCount;
    // The runner's suppression sources (the learned-FP ledger,
    // `.audit_allowlist.json` and the project's quiet rules) all drop into
    // suppressedCount; afterFilterCount is the raw total minus them.
    tr.afterFilterCount = parsed.rawCount - parsed.suppressedCount;
    tr.samples          = parsed.samples;
    m_r.projectSkippedCount += parsed.projectSkippedCount;
    // ANTS-3395 — a JSON tool that logged a fatal abort (e.g. trivy "run
    // error: fs scan error") produced no real findings; mark it crashed so
    // it surfaces in incomplete_tools[] (ANTS-2032) rather than as a clean
    // zero-finding run.
    if (tr.status == QLatin1String("ok") && parsed.aborted)
        tr.status = QStringLiteral("crashed");
    const int findingsExit = AuditEngine::findingsExitCode(tool);
    if (tr.status == QLatin1String("ok") && exitCode != 0
        && !(exitCode == findingsExit && parsed.rawCount + parsed.outOfScopeCount > 0))
        tr.status = QStringLiteral("crashed");
    tr.parseFailureFiles = parsed.parseFailureFiles;      // ANTS-3585
    tr.parseFailureReasons = parsed.parseFailureReasons;  // ANTS-3706
    fullFindingsByTool[tool] = parsed.findings;           // ANTS-1870
    if (!parsed.cutFiles.isEmpty()) cutFiles[tool] = parsed.cutFiles;
    m_r.byTool[tool]    = std::move(tr);
    return true;
}

// § 2.5 — runs every resolved tool at once on a local event loop and
// records each through `rec` as it ends. Returns once every tool has
// been recorded or the aggregate cap has fired, with no tool process or
// callback left running (ANTS-3847, ANTS-6622).
void runToolProcesses(const RunRequest &req, const QString &canonProject,
                      const QHash<QString, QString> &toolAbsPath,
                      const ScopePlan &scope, int perToolMs, int aggCapMs,
                      ToolRecorder &rec) {
    // ── Build scrubbed env (INV-10).
    const QProcessEnvironment childEnv = buildChildEnv();

    // ── ANTS-2016 — generate the gitleaks walk-exclusion config once per run
    // (only when gitleaks is actually in the resolved set). Empty on failure →
    // gitleaks runs unfiltered.
    const QString gitleaksConfig =
        toolAbsPath.contains(QStringLiteral("gitleaks"))
            ? writeGitleaksExcludeConfig(canonProject)
            : QString();

    QEventLoop loop;
    QHash<QString, std::shared_ptr<QProcess>> procs;
    QHash<QString, QElapsedTimer>      perToolTimer;
    // ANTS-6622 — each tool's process-group id, recorded at start, so the
    // reap below reaches helpers that outlive their leader.
    QHash<QString, qint64>             groupIds;
    // ANTS-5044 — tools the per-tool cap signalled. Their SIGTERM surfaces as
    // CrashExit, so the handlers consult this before calling it a crash.
    QSet<QString>                      timedOut;
    // ANTS-5085 — per-tool output drained so far, and tools stopped at the cap.
    QHash<QString, QByteArray>         outBuf;
    QHash<QString, QByteArray>         errBuf;
    QSet<QString>                      outputCapped;
    int                                pending = 0;
    QTimer aggTimer;
    aggTimer.setSingleShot(true);

    // A tool's end: the first one recorded counts, and the loop ends once
    // none is left running.
    const auto finish = [&](const QString &tool, bool timeout, bool crash, int code) {
        const QByteArray err = errBuf.take(tool);
        const bool separate = tool == "vulture" || AuditEngine::hasCheckerReport(tool);
        const internal::ToolEnd end = internal::toolEnd(
            outputCapped.contains(tool), timeout, crash, outBuf.take(tool),
            separate ? QByteArray{} : err, !isJsonFindingTool(tool));
        if (rec.record(tool, end.status, end.raw, perToolTimer.value(tool).elapsed(), code, err)
            && --pending <= 0)
            loop.quit();
    };
    const auto cutOff = [&](const QString &tool) {
        finish(tool, /*timeout=*/true, /*crash=*/true, 0);
    };

    for (auto it = toolAbsPath.constBegin();
         it != toolAbsPath.constEnd(); ++it) {
        const QString &tool = it.key();
        auto owned = std::make_shared<QProcess>();
        // ANTS-3847 — the callbacks capture this plain pointer. Capturing the
        // shared_ptr made each QProcess own the connections and timers that
        // owned it, so it was never freed. `procs` owns it; the reap after the
        // loop ends its callbacks before this function's locals go away.
        QProcess *proc = owned.get();
        proc->setProcessEnvironment(childEnv);
        proc->setWorkingDirectory(canonProject);  // INV-2
        proc->closeWriteChannel();
        // ANTS-5085 — drain output as it arrives instead of letting QProcess
        // buffer it unbounded until exit. Past kMaxToolOutputBytes the tool's
        // process group is stopped and the tool reported output_too_large.
        const auto drain = [tool, proc, &outBuf, &errBuf, &outputCapped]() {
            if (outputCapped.contains(tool)) {
                proc->readAllStandardOutput();   // discard
                proc->readAllStandardError();
                return;
            }
            QByteArray &out = outBuf[tool];
            QByteArray &err = errBuf[tool];
            out += proc->readAllStandardOutput();
            err += proc->readAllStandardError();
            if (out.size() + err.size() <= kMaxToolOutputBytes) return;
            outputCapped.insert(tool);
            outBuf.remove(tool);
            errBuf.remove(tool);
            ProcessGroup::signalGroup(proc->processId(), SIGKILL);
            proc->kill();
        };
        QProcess::connect(proc, &QProcess::readyReadStandardOutput, drain);
        QProcess::connect(proc, &QProcess::readyReadStandardError, drain);
        // ANTS-7414 — both handlers end the tool here. Qt emits errorOccurred
        // before finished on a crash, so the first call is the one finish()
        // keeps (ANTS-6198).
        const auto settle = [tool, drain, &finish, &timedOut, &groupIds](bool crashExit, int exitCode) {
            // ANTS-8094 — a group with nobody left is forgotten: its number can
            // be given to another program before the reap below.
            if (ProcessGroup::waitGroupGone(groupIds.value(tool), 0)) groupIds.remove(tool);
            drain();   // whatever arrived after the last readyRead
            finish(tool, timedOut.contains(tool), crashExit, exitCode);
        };
        QProcess::connect(proc,
            qOverload<int, QProcess::ExitStatus>(&QProcess::finished),
            [settle](int code, QProcess::ExitStatus es) {
                settle(es == QProcess::CrashExit, code);
            });
        QProcess::connect(proc, &QProcess::errorOccurred,
            [settle](QProcess::ProcessError) { settle(true, 0); });

        // Per-tool wall-clock cap (INV-5): SIGTERM at cap, SIGKILL +2s.
        // ANTS-5038 — both reach the tool's process group, so a helper it
        // forked stops with it. The pid is taken while the tool runs.
        QTimer::singleShot(perToolMs, proc,
                           [tool, proc, &cutOff, &timedOut, &groupIds]() {
            if (proc->state() == QProcess::NotRunning) return;
            timedOut.insert(tool);
            const qint64 pgid = proc->processId();
            ProcessGroup::signalGroup(pgid, SIGTERM);
            proc->terminate();
            QTimer::singleShot(kKillGraceMs, proc,
                [tool, proc, &cutOff, &groupIds]() {
                ProcessGroup::signalGroup(groupIds.value(tool), SIGKILL);
                if (proc->state() != QProcess::NotRunning) {
                    proc->kill();
                }
                cutOff(tool);
            });
        });
        QProcess::connect(proc, &QProcess::started, [tool, proc, &groupIds]() {
            groupIds[tool] = proc->processId();
        });

        procs[tool] = owned;
        perToolTimer[tool].start();
        ++pending;
        ProcessGroup::startsOwnGroup(*proc);
        proc->start(it.value(),
                    toolArgv(tool, canonProject,
                             scope.argvPaths(tool), req.checks,
                             gitleaksConfig, req.excludePaths));
    }

    // Aggregate cap.
    QObject::connect(&aggTimer, &QTimer::timeout, &loop, [&]() {
        // Kill all still-running.
        for (auto it = procs.begin(); it != procs.end(); ++it) {
            if (it.value()->state() != QProcess::NotRunning) {
                ProcessGroup::signalGroup(*it.value(), SIGKILL);
                it.value()->kill();
                cutOff(it.key());
            }
        }
        loop.quit();
    });
    aggTimer.start(aggCapMs);

    if (pending > 0) loop.exec();
    aggTimer.stop();

    // ANTS-3847 — end every tool's callbacks while the locals they capture
    // are alive. Disconnect so a late exit cannot call finish() again, then
    // kill and wait out anything still running. `procs` frees each process
    // on return, which cancels the timers it is the context of.
    // ANTS-6622 — every group still recorded is killed, not only a running
    // leader's: a leader that exited on SIGTERM inside the grace period
    // leaves behind helpers that ignored it, and their grace timer dies
    // with `procs`.
    for (const qint64 pgid : std::as_const(groupIds))
        ProcessGroup::signalGroup(pgid, SIGKILL);
    for (const auto &p : std::as_const(procs)) {
        p->disconnect();
        if (p->state() != QProcess::NotRunning) {
            ProcessGroup::signalGroup(*p, SIGKILL);
            p->kill();
            p->waitForFinished(kKillGraceMs);
        }
    }
}


// ── ANTS-1706 — the confidence floor. It changes what the reply shows
// (counts, samples, top_findings, since_baseline.new) and nothing the
// run records: the SARIF, the findings sidecar and a saved baseline
// still read the full set. Returns the findings the reply shows.
QHash<QString, QJsonArray> applyMinConfidence(
        const RunRequest &req,
        const QHash<QString, QJsonArray> &fullFindingsByTool, RunResult &r) {
    r.minConfidence = req.minConfidence;
    if (req.minConfidence <= 0) return fullFindingsByTool;
    QHash<QString, int> dropped;
    const QHash<QString, QJsonArray> shown = internal::applyConfidenceFloor(
        fullFindingsByTool, req.minConfidence, &dropped);
    for (auto it = r.byTool.begin(); it != r.byTool.end(); ++it) {
        const int gone = dropped.value(it.key());
        it->afterFilterCount -= gone;
        r.belowConfidenceFloor += gone;
        it->samples = previewFindings(shown.value(it.key()));
    }
    return shown;
}

// The reply's totals, partiality and samples, from r.byTool.
void summarise(const RunRequest &req, RunResult &r) {
    // ── Tally totals.
    for (auto it = r.byTool.constBegin(); it != r.byTool.constEnd(); ++it) {
        r.totalRaw         += it->rawCount;
        r.totalActionable  += it->afterFilterCount;
    }
    r.noiseRatePct = (r.totalRaw == 0)
        ? 0
        : (100 - (100 * r.totalActionable / r.totalRaw));

    // ── ANTS-2032 / explicit partiality. A tool that timed out or
    // crashed leaves the rest of the run intact (it's recorded with its
    // status and the others still complete); surface that as a top-level
    // flag so a caller doesn't have to scan by_tool[].status to learn the
    // run was incomplete. The SARIF artifact is written regardless,
    // so a partial run still leaves a recoverable artifact on disk.
    r.incompleteTools = internal::incompleteToolNames(r.byTool);
    r.partial         = !r.incompleteTools.isEmpty();
    // ANTS-3585 — richer partiality + zero-coverage surfaces derived once here.
    r.incompleteToolsDetail = internal::incompleteToolsDetail(r.byTool);
    r.parseFailures         = internal::parseFailureFiles(r.byTool);
    r.parseFailuresDetail   = internal::parseFailureDetails(r.byTool);

    // ── INV-13 / sample-trim cascade.
    internal::trimSamplesCascade(r.byTool, r.samplesTruncated);

    // ── INV-13 / top_findings (v1: from samples, not full SARIF).
    if (req.topFindingsCount > 0) {
        QJsonArray top;
        for (auto it = r.byTool.constBegin();
             it != r.byTool.constEnd() && top.size() < req.topFindingsCount;
             ++it) {
            for (int i = 0;
                 i < it->samples.size() && top.size() < req.topFindingsCount;
                 ++i) {
                top.append(it->samples.at(i));
            }
        }
        r.topFindings = top;
    }
}


// ANTS-8093 — the files `findings` and `cut` name that are no longer there.
QSet<QString> goneFiles(const QJsonArray &findings, const AuditDelta::CutFiles &cut,
                        const QString &canonProject) {
    QSet<QString> named;
    for (const QJsonValue &v : findings) named.insert(AuditDelta::fileOf(v, canonProject));
    for (const QSet<QString> &files : cut) named.unite(files);
    named.remove(QString());
    named.removeIf([dir = QDir(canonProject)](const QString &file) {
        return QFileInfo::exists(dir.filePath(file));
    });
    return named;
}

// ── ANTS-1870 / since-last-run findings delta + carry-forward set.
//
// Build the flat whole-of-this-run finding set from the per-tool full
// findings, then (for a narrowed since-last-run with a readable baseline
// that says what a cap cut from it) diff it against the prior sidecar. The
// carry-forward array feeds the SARIF; `mergedForRecord` is the
// whole-tree set persisted to the next sidecar (current ∪
// priorOnUntouched), so a chain of since-last-run calls does not shed
// untouched-file findings (INV-7).
RecordedFindings recordedFindings(const RunRequest &req, const ScopePlan &scope,
                                  const QString &canonProject,
                                  const ToolRecorder &rec, RunResult &r) {
    QJsonArray currentFindings;
    for (auto it = r.byTool.constBegin(); it != r.byTool.constEnd(); ++it)
        for (const auto elems = rec.fullFindingsByTool.value(it.key());
             const QJsonValue &v : elems)
            currentFindings.append(v);

    RecordedFindings recorded;
    recorded.mergedForRecord = currentFindings;  // default: auto/full = current
    recorded.cutFiles = rec.cutFiles;
    bool cutUnknown = false;   // an older build recorded no cut_files

    // What this run looked at. A tool that failed, or was handed no file,
    // re-checked nothing; so did clang-tidy, in part, under `checks`.
    QSet<QString> checked;
    bool failed = false;
    for (auto it = r.byTool.constBegin(); it != r.byTool.constEnd(); ++it) {
        if (!it->wholeProject && it->pathsGiven == 0) continue;
        if (it->status == QLatin1String("ok")) checked.insert(it.key());
        else if (kKnownTools().contains(it.key())
                 && AuditScope::isFileScopedTool(it.key())) failed = true;
    }
    if (!req.checks.isEmpty()) checked.remove(QStringLiteral("clang-tidy"));
    const bool narrow = !req.paths.isEmpty() || !req.checks.isEmpty()
        || (scope.scopeNarrowed && !scope.sinceLastRunActive);

    // The anchor moves only past changes every tool behind it has seen: else
    // the next since-last-run would never offer them to that tool again.
    const QJsonObject priorLastRun = AuditCache::loadManifest(canonProject).lastRun;
    recorded.heldAnchor  = anchorCommitOf(priorLastRun);
    recorded.anchorTools = anchorToolsOf(priorLastRun);
    recorded.findingsTools = checked.values();
    recorded.findingsTools.sort();
    QSet<QString> covered = checked;
    for (const auto &skipped : std::as_const(r.toolsSkipped))
        covered.insert(skipped.tool);
    recorded.advanceAnchor = !narrow && !failed
        && std::all_of(recorded.anchorTools.cbegin(), recorded.anchorTools.cend(),
                       [&covered](const QString &t) { return covered.contains(t); });
    if (recorded.advanceAnchor) {
        for (const QString &t : std::as_const(checked))
            if (kKnownTools().contains(t) && AuditScope::isFileScopedTool(t)
                && !recorded.anchorTools.contains(t))
                recorded.anchorTools << t;
        recorded.anchorTools.sort();
    }

    if (scope.sinceLastRunActive) {
        const AuditCache::SidecarLoad prior = AuditCache::readFindingsSidecar(
            canonProject, scope.priorFindingsFile);
        const bool empty = priorLastRun.value("findings_empty").toBool();
        if (scope.priorFindingsFile.isEmpty() && !empty) {
            r.deltaUnavailableReason = QStringLiteral("no_prior_findings");
        } else if (!prior.valid && !empty) {
            r.deltaUnavailableReason =
                QStringLiteral("prior_findings_unreadable");
        } else {
            QSet<QString> absent = checked;
            const auto tools = priorLastRun.value("findings_tools");
            if (tools.isArray()) {
                for (const auto list = tools.toArray(); const auto &tool : list)
                    absent.remove(tool.toString());
            } else {
                for (const auto &finding : prior.findings)
                    absent.remove(finding.toObject().value("tool").toString());
            }
            // ANTS-6540 — a tool skipped under narrowing
            // or one that failed re-checked nothing; its prior findings stay.
            const AuditDelta::DeltaResult d = AuditDelta::computeDelta(
                currentFindings, prior.findings,
                scope.sinceLastRunChangedFiles, checked, canonProject,
                goneFiles(prior.findings, prior.cutFiles, canonProject), rec.cutFiles,
                prior.cutFiles, absent);
            recorded.mergedForRecord = d.merged;
            recorded.cutFiles        = d.cut;
            cutUnknown = prior.truncated && prior.cutFiles.isEmpty();
            // carriedForward ∖ current = priorOnUntouched ∖ current (the
            // current ∩ prior half is already emitted by the per-tool SARIF
            // runs, so only the untouched-file findings need tagging).
            QSet<QString> curFps;
            for (const QJsonValue &v : currentFindings)
                curFps.insert(v.toObject().value(QStringLiteral("fp")).toString());
            for (const QJsonValue &v : d.carriedForward)
                if (!curFps.contains(
                        v.toObject().value(QStringLiteral("fp")).toString()))
                    recorded.carriedForwardForSarif.append(v);
            if (cutUnknown) {
                // The diff would mis-report; suppress the envelope delta but
                // still write the merged SARIF/sidecar.
                r.deltaUnavailableReason =
                    QStringLiteral("findings_truncated");
            } else {
                // Preview arrays, exact *_count fields (§ 2.8).
                QJsonObject delta;
                if (!absent.isEmpty()) {
                    QStringList names = absent.values();
                    names.sort();
                    delta["tools_not_in_baseline"] = QJsonArray::fromStringList(names);
                }
                delta[QStringLiteral("added")]   = previewFindings(d.added);
                delta[QStringLiteral("removed")] = previewFindings(d.removed);
                delta[QStringLiteral("added_count")]   = d.addedCount;
                delta[QStringLiteral("removed_count")] = d.removedCount;
                delta[QStringLiteral("carried_forward_count")] =
                    d.carriedForwardCount;
                if (d.notComparedCount > 0)
                    delta[QStringLiteral("not_compared_count")] = d.notComparedCount;
                r.delta = std::move(delta);
            }
        }
    } else {
        // A run that did not look everywhere keeps what it did not re-check. A
        // narrow one keeps every earlier finding: which of them it re-checked
        // is not known here.
        const AuditCache::SidecarLoad prior = AuditCache::readFindingsSidecar(
            canonProject,
            priorLastRun.value(QStringLiteral("findings_file")).toString());
        const auto keeps = [&](const QString &tool) { return narrow || !checked.contains(tool); };
        QJsonArray kept;
        for (const QJsonValue &v : prior.findings)
            if (keeps(v.toObject().value(QStringLiteral("tool")).toString()))
                kept.append(v);
        AuditDelta::CutFiles keptCut = prior.cutFiles;
        keptCut.removeIf([&](AuditDelta::CutFiles::iterator it) { return !keeps(it.key()); });
        if (!kept.isEmpty() || !keptCut.isEmpty()) {
            const AuditDelta::DeltaResult d = AuditDelta::computeDelta(
                currentFindings, kept, {}, {}, canonProject,
                goneFiles(kept, keptCut, canonProject), rec.cutFiles, keptCut);
            recorded.mergedForRecord = d.merged;
            recorded.cutFiles        = d.cut;
            cutUnknown = prior.truncated && prior.cutFiles.isEmpty();
        }
    }
    // ANTS-5085 — ANTS-1870 § 2.5 bounds the set the sidecar records,
    // current findings first; it was written whole. A cut marks it truncated.
    AuditDelta::capRecordedFindings(recorded.mergedForRecord, kSarifFindingsMax,
                                    canonProject, recorded.cutFiles);
    recorded.mergedTruncated = cutUnknown || !recorded.cutFiles.isEmpty();
    if (cutUnknown) recorded.cutFiles.clear();
    r.findingsTruncated = recorded.mergedTruncated;
    return recorded;
}

// ANTS-8098 — the files at the project root that make a tool of this run leave
// findings out. trivy, gitleaks and semgrep each read theirs unasked.
QStringList ignoreFilesPresent(const QString &canonProject,
                               const QHash<QString, QString> &tools) {
    static const QList<QPair<QString, QString>> kFiles = {
        {QStringLiteral("gitleaks"), QStringLiteral(".gitleaksignore")},
        {QStringLiteral("semgrep"),  QStringLiteral(".semgrepignore")},
        {QStringLiteral("trivy"),    QStringLiteral(".trivyignore")},
        {QStringLiteral("trivy"),    QStringLiteral("trivy-secret.yaml")},
    };
    QStringList present;
    for (const auto &[tool, name] : kFiles)
        if (tools.contains(tool) && QFileInfo::exists(canonProject + QLatin1Char('/') + name))
            present << name;
    return present;
}

}  // namespace

namespace {

// ANTS-8093 — `paths` and `exclude_paths` as project-relative names, since every
// later step compares them with ones git printed. Refuses a `paths` entry that
// leads out of the project, through a link included.
bool makePathsRelative(RunRequest &req, const QString &canonProject, RunResult &r) {
    const auto inside = [&canonProject](const QString &p) {
        return p == canonProject || p.startsWith(canonProject + QLatin1Char('/'));
    };
    const QDir root(canonProject);
    for (QString &p : req.paths) {
        const QString abs = QDir::cleanPath(root.absoluteFilePath(p));
        const QString found = QFileInfo(abs).canonicalFilePath();
        const QString real = found.isEmpty() ? abs : found;
        if (!inside(real))
            return refuse(r, QStringLiteral("bad_path"), QStringLiteral(
                "audit_run: paths entry \"%1\" is outside the project").arg(p));
        p = root.relativeFilePath(inside(abs) ? abs : real);
    }
    for (QString &p : req.excludePaths) {
        const QString abs = QDir::cleanPath(root.absoluteFilePath(p));
        if (inside(abs)) p = root.relativeFilePath(abs);
    }
    return true;
}

}  // namespace

RunResult runAudit(const RunRequest &given) {
    RunRequest req = given;
    RunResult r;
    QElapsedTimer elapsed;
    elapsed.start();

    QFileInfo callerFi(req.projectRoot);
    const QString canonProject = callerFi.canonicalFilePath();
    if (!validateRequest(req, canonProject, r)
        || !makePathsRelative(req, canonProject, r)) return r;
    Suppressions suppressions;
    if (!resolveSuppressions(req, canonProject, suppressions, r)) return r;
    QStringList wantedTools;
    if (!checkToolNames(req, wantedTools, r)) return r;

    // ── ANTS-3612 / INV-9 — aggregate concurrency cap. Taken AFTER every
    // argument check above, the suppressions mode and the tool names included
    // (ANTS-7261: a malformed request gets its own refusal whether or not
    // the host is busy), and BEFORE the ledger, allowlist or any process
    // work. Released by the guard on every exit path below.
    RunSlotGuard slot;
    if (!runSlotTryAcquire()) {
        refuse(r, QStringLiteral("server_busy"), QStringLiteral(
            "audit_run: %1 audits already running (aggregate concurrency "
            "cap); retry shortly").arg(kMaxConcurrentRuns));
        return r;
    }
    slot.held = true;

    const FindingFilters filters = loadFindingFilters(req, canonProject, suppressions);
    QHash<QString, QString> toolAbsPath;
    if (!resolveToolPaths(req, canonProject, wantedTools, toolAbsPath, r)) return r;
    ScopePlan scope;
    if (!resolveScope(req, canonProject, toolAbsPath, scope, r)) return r;
    listWorkflows(canonProject, toolAbsPath, scope, r);
    applyExcludePaths(req, toolAbsPath, scope, r);
    listShellScripts(req, canonProject, filters.gitIgnored, toolAbsPath, scope, r);
    checkEslint(req, canonProject, scope, toolAbsPath, r);
    checkTidyConfig(canonProject, scope, toolAbsPath, r);
    r.projectIgnoreFiles = ignoreFilesPresent(canonProject, toolAbsPath);

    // ── ANTS-1446 — compile_commands.json include-path validation.
    // Only relevant when a tool that reads the JSON is in the resolved tool
    // list: clazy and clang-tidy via `-p`, and cppcheck via `--project` when
    // it is given no file list (toolArgv). Cheap when absent (no
    // file, no parse, no refusal). Refusal short-circuits the whole
    // audit run with code:"compile_commands_escape" so the assistant
    // gets a clear error instead of an opaque "samples carry secrets"
    // outcome.
    const bool usesCompileCommands =
        toolAbsPath.contains(QStringLiteral("clazy"))
     || toolAbsPath.contains(QStringLiteral("clang-tidy"))
     || (toolAbsPath.contains(QStringLiteral("cppcheck"))
         && scope.argvPaths(QStringLiteral("cppcheck")).isEmpty());
    if (usesCompileCommands) {
        QString reason;
        if (!validateCompileCommandsImpl(canonProject, &reason)) {
            refuse(r, QStringLiteral("compile_commands_escape"), QStringLiteral(
                "audit_run: compile_commands.json validation failed: %1")
                    .arg(reason));
            return r;
        }
    }

    // ── INV-1 / aggregate cap. ANTS-5067 — the in-process lanes are counted
    // in the cap like tools, so a sweep with no external tool gives them a
    // budget.
    const QList<internal::InProcessLane> inProcess = lanesToRun(req, scope, r);
    const int perToolMs = req.capPerToolSeconds * 1000;
    const int aggCapMs  = std::min(
        static_cast<int>((toolAbsPath.size() + inProcess.size()) * perToolMs * 3 / 2),
        kAggregateCapMs);

    // ANTS-7314 — the in-process lanes run on their worker while the tools
    // run, under the same aggregate deadline.
    const auto laneRun =
        internal::startInProcessLanes(inProcess, canonProject, aggCapMs);
    // ── Spawn QProcesses on a local event loop (§ 2.5).
    ToolRecorder rec(canonProject, scope, filters, r);
    runToolProcesses(req, canonProject, toolAbsPath, scope, perToolMs,
                     aggCapMs, rec);
    // ── ANTS-3605 — the lanes are collected after the tools, before the
    // tally, so their counts fold into the totals. The lane ids are not JSON
    // tools, so INV-17's JSON-only path is not taken. ANTS-5067 — a lane
    // still running at the aggregate deadline is recorded timed_out and
    // abandoned.
    for (const internal::InProcessLaneOutcome &o :
         internal::collectInProcessLanes(laneRun))
        rec.record(o.id, o.status, o.output, o.elapsedMs);

    const QHash<QString, QJsonArray> shownFindingsByTool =
        applyMinConfidence(req, rec.fullFindingsByTool, r);
    summarise(req, r);
    const RecordedFindings recorded =
        recordedFindings(req, scope, canonProject, rec, r);
    applyBaseline(canonProject, req, rec.fullFindingsByTool,
                  shownFindingsByTool, !rec.cutFiles.isEmpty(), r);
    writeArtifacts(req, canonProject, rec.rawByTool, rec.fullFindingsByTool,
                   recorded, elapsed, r);

    r.elapsedTotalMs = elapsed.elapsed();
    return r;
}


}  // namespace AuditRunner
