#include "auditengine.h"
#include "auditcache.h"
#include "auditcachedir.h"
#include "pathvalidation.h"
#include "roadmapfoldin.h"

#include "auditfpledger.h"
#include "regexharden.h"  // ANTS-1665 — isCatastrophicRegex / hardenUserRegex
#include "secretredact.h"  // ANTS-4448 — strip credentials from the remote URL
#include "auditscope.h"  // AuditScope::runGit
#include "configbackup.h"  // ConfigWriteLock
#include "secureio.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDebug>
#include <QDir>
#include <QUrl>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QJsonValue>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QTextStream>
#include <QStringTokenizer>
#include <QXmlStreamReader>

#include <algorithm>
#include <cstdlib>
#include <optional>

namespace AuditEngine {

namespace {
// True where `needle` starts a word of `path`: at its start, after a
// non-letter, or at a lower-to-upper change. So "test" matches tests/ and
// FooTest.cpp, and not latest.cpp.
bool startsAWordIn(const QString &path, const QString &needle) {
    for (qsizetype at = path.indexOf(needle, 0, Qt::CaseInsensitive); at >= 0;
         at = path.indexOf(needle, at + 1, Qt::CaseInsensitive)) {
        if (at == 0 || !path.at(at - 1).isLetter()
            || (path.at(at - 1).isLower() && path.at(at).isUpper()))
            return true;
    }
    return false;
}
}  // namespace


// ANTS-1665 — the catastrophic-regex detector + LIMIT_MATCH hardener moved to
// ants_core_lib (src/regexharden.cpp) so widget-side consumers can reach them
// without linking the audit lib. These remain the AuditEngine:: API (callers
// like settingsdialog / AuditDialog are unchanged); they forward to the single
// source of truth in ants::regex. (ANTS-1123 unification preserved.)
bool isCatastrophicRegex(const QString &pattern) {
    return ants::regex::isCatastrophicRegex(pattern);
}

QString hardenUserRegex(const QString &pattern) {
    return ants::regex::hardenUserRegex(pattern);
}

// ── ANTS-3615 — allowlist loader / matcher / glob compiler.
// Moved verbatim off AuditDialog (which now delegates) so the headless
// `audit_run` path can apply the same `.audit_allowlist.json` filter the
// GUI dialog has always applied. Behaviour is byte-identical to the
// pre-move dialog methods.

QRegularExpression globToRegex(const QString &glob) {
    // Convert a minimal subset of glob to regex:
    //   **   — any path (including slashes)
    //   *    — any segment (no slashes)
    //   ?    — one char (no slash)
    // Everything else is escaped.
    QString re;
    re.reserve(glob.size() * 2);
    re.append('^');
    for (int i = 0; i < glob.size(); ++i) {
        const QChar c = glob[i];
        if (c == '*' && i + 1 < glob.size() && glob[i + 1] == '*') {
            re.append(".*");
            ++i;
        } else if (c == '*') {
            re.append("[^/]*");
        } else if (c == '?') {
            re.append("[^/]");
        } else {
            re.append(QRegularExpression::escape(QString(c)));
        }
    }
    re.append('$');
    return QRegularExpression(re);
}

QList<AllowlistEntry> loadAllowlist(const QString &allowlistPath) {
    QList<AllowlistEntry> out;
    QByteArray bytes;
    if (!readAuditStateFile(allowlistPath, &bytes)) return out;
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(bytes, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        qWarning(".audit_allowlist.json: %s", qPrintable(err.errorString()));
        return out;
    }
    const QJsonArray entries = doc.object().value("allowlist").toArray();
    for (const QJsonValue &v : entries) {
        if (!v.isObject()) continue;
        const QJsonObject o = v.toObject();
        const QString rule = o.value("rule").toString();
        const QString glob = o.value("path_glob").toString();
        const QString line = o.value("line_regex").toString();
        if (rule.isEmpty() || glob.isEmpty() || line.isEmpty()) continue;
        if (isCatastrophicRegex(line)) {
            qWarning(".audit_allowlist.json: line_regex rejected for "
                     "shape-DoS risk: %s", qPrintable(line));
            continue;
        }
        AllowlistEntry e;
        e.rule      = rule;
        e.pathRegex = globToRegex(glob);
        e.lineRegex = QRegularExpression(hardenUserRegex(line));
        if (!e.lineRegex.isValid()) {
            qWarning(".audit_allowlist.json: bad line_regex '%s': %s",
                     qPrintable(line),
                     qPrintable(e.lineRegex.errorString()));
            continue;
        }
        e.reason    = o.value("reason").toString();
        out.append(e);
    }
    return out;
}

AllowlistAdd addAllowlistEntry(const QString &allowlistPath, const QString &rule,
                               const QString &pathGlob, const QString &lineRegex,
                               const QString &reason, bool dryRun) {
    // A repository can ship this file as a link to one of the user's own, and
    // the write below would follow it.
    const QFileInfo file(allowlistPath);
    if (file.isSymLink()
        && !file.canonicalFilePath().startsWith(QFileInfo(file.path()).canonicalFilePath()
                                                + QLatin1Char('/')))
        return AllowlistAdd::Unreadable;

    // The two tests loadAllowlist drops an entry on.
    if (isCatastrophicRegex(lineRegex)
        || !QRegularExpression(hardenUserRegex(lineRegex)).isValid())
        return AllowlistAdd::BadPattern;

    // ANTS-6478 — held across the read and the write, and a file that exists
    // but cannot be read or parsed is refused: the entry alone would replace
    // every entry it holds. A dry run leaves no lock file behind.
    std::optional<ConfigWriteLock> lock;
    if (!dryRun) {
        lock.emplace(allowlistPath, ConfigWriteLock::kGuiTimeoutMs);
        if (!lock->acquired()) return AllowlistAdd::WriteFailed;
    }
    QJsonObject root;
    if (QFileInfo::exists(allowlistPath)) {
        QByteArray bytes;
        if (!readAuditStateFile(allowlistPath, &bytes)) return AllowlistAdd::Unreadable;
        const QJsonDocument doc = QJsonDocument::fromJson(bytes);
        if (!doc.isObject()) return AllowlistAdd::Unreadable;
        root = doc.object();
    }
    const QJsonValue held = root.value("allowlist");
    if (!held.isUndefined() && !held.isArray()) return AllowlistAdd::Unreadable;
    QJsonArray entries = held.toArray();
    for (const QJsonValue &v : std::as_const(entries)) {
        const QJsonObject o = v.toObject();
        if (o.value("rule").toString() == rule && o.value("path_glob").toString() == pathGlob
            && o.value("line_regex").toString() == lineRegex)
            return AllowlistAdd::AlreadyThere;
    }
    if (dryRun) return AllowlistAdd::Added;

    entries.append(QJsonObject{{"rule", rule}, {"path_glob", pathGlob},
                               {"line_regex", lineRegex}, {"reason", reason}});
    if (!root.contains("version")) root["version"] = 1;
    root["allowlist"] = entries;

    QSaveFile sf(allowlistPath);
    if (!sf.open(QIODevice::WriteOnly)) return AllowlistAdd::WriteFailed;
    if (!setOwnerOnlyPerms(sf)) warnNotOwnerOnly(allowlistPath, "audit allowlist");
    const QByteArray body = QJsonDocument(root).toJson(QJsonDocument::Indented);
    if (sf.write(body) != body.size() || !sf.commit()) return AllowlistAdd::WriteFailed;
    if (!setOwnerOnlyPerms(allowlistPath)) warnNotOwnerOnly(allowlistPath, "audit allowlist");
    return AllowlistAdd::Added;
}

bool readAuditStateFile(const QString &path, QByteArray *out) {
    // Generous: a baseline holds one fingerprint per finding.
    constexpr qint64 kMaxAuditStateFileBytes = 16LL * 1024 * 1024;
    // A device or pipe reports no size, and its read may never end.
    if (!QFileInfo(path).isFile()) return false;
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return false;
    if (f.size() > kMaxAuditStateFileBytes) {
        qWarning("audit: skipping %s — larger than %lld bytes",
                 qPrintable(path), static_cast<long long>(kMaxAuditStateFileBytes));
        return false;
    }
    *out = f.readAll();
    return true;
}

bool allowlisted(const QList<AllowlistEntry> &allowlist,
                 const QString &checkId,
                 const QString &file,
                 const QString &message) {
    if (allowlist.isEmpty()) return false;
    for (const AllowlistEntry &e : allowlist) {
        if (e.rule != checkId) continue;
        if (!file.isEmpty() && !e.pathRegex.match(file).hasMatch()) continue;
        if (!e.lineRegex.match(message).hasMatch()) continue;
        return true;
    }
    return false;
}

// ANTS-1709 — centralised directory-exclusion set. See the header for
// the rationale (one source of truth, no per-tool drift). `build` is the
// only globbed family; each formatter emits it in its own syntax.
const QStringList &excludedDirNames() {
    static const QStringList kNames = {
        QStringLiteral(".git"),
        QStringLiteral("node_modules"),
        QStringLiteral(".cache"),
        QStringLiteral("dist"),
        QStringLiteral("vendor"),
        QLatin1String(AuditCacheDir::kName),
        QStringLiteral("external"),
        QStringLiteral("third_party"),
        QStringLiteral("__pycache__"),
        QStringLiteral(".claude"),
        QStringLiteral("target"),
        QStringLiteral(".venv"),
        QStringLiteral("venv"),
        QStringLiteral(".tox"),
        QStringLiteral(".pytest_cache"),
        QStringLiteral(".mypy_cache"),
        QStringLiteral("Testing"),
    };
    return kNames;
}

QString findExcludeExpr() {
    // ANTS-6895 / ANTS-7155 — every folder at any depth, as grep's
    // --exclude-dir matches: a nested tools/x/node_modules/ or tools/x/build/
    // is as foreign as a top-level one.
    QString s;
    for (const QString &d : excludedDirGlobs())
        s += QStringLiteral(" -not -path '*/") + d + QStringLiteral("/*'");
    return s;
}

QString grepExcludeExpr() {
    QString s = QStringLiteral(" --exclude-dir=build --exclude-dir='build-*'");
    for (const QString &d : excludedDirNames())
        s += QStringLiteral(" --exclude-dir=") + d;
    return s;
}

const QStringList &excludedDirGlobs() {
    static const QStringList kGlobs = [] {
        QStringList g{QStringLiteral("build"), QStringLiteral("build-*")};
        g += excludedDirNames();
        return g;
    }();
    return kGlobs;
}

QStringList semgrepExcludeArgs(const QStringList &dirs) {
    QStringList a;
    for (const QString &d : dirs)
        a += {QStringLiteral("--exclude"), d};
    return a;
}

QStringList banditExcludeArgs(const QStringList &dirs) {
    QStringList globs;
    for (const QString &d : dirs) {
        if (d.contains(QLatin1Char('/')))
            globs += d;
        else
            globs += {QStringLiteral("*/") + d + QStringLiteral("/*"),
                      QStringLiteral("*/") + d};
    }
    return {QStringLiteral("-x"), globs.join(QLatin1Char(','))};
}

namespace {
// argv as a shell fragment: a flag bare, a value single-quoted. Values can include the project path.
QString shellFragment(const QStringList &argv) {
    QString s;
    for (const QString &a : argv)
        s += a.startsWith(QLatin1Char('-')) ? QLatin1Char(' ') + a
                                            : QStringLiteral(" '") + QString(a).replace("'", "'\\''") + QLatin1Char('\'');
    return s;
}
}  // namespace

static QString folderRegex(const QString &dir) {
    return "(^|/)" + QRegularExpression::escape(dir).replace("\\*", "[^/]*") + "(/|$)";
}

QStringList checkerExclusions(const QString &tool, const QStringList &dirs, const QString &root) {
    QStringList args;
    if (tool == "vulture") {
        // Bare names match substrings anywhere in the absolute file name.
        QStringList patterns;
        const QString prefix = root + '/';
        for (const QString &dir : dirs)
            patterns += {prefix + dir + "/*", prefix + "*/" + dir + "/*"};
        return {"--exclude", patterns.join(',')};
    }
    for (const QString &dir : dirs) {
        if (tool == "deptry") args += {"--extend-exclude", folderRegex(dir)};
        else args += {"--exclude", dir};
    }
    return args;
}

QString checkerExcludeExpr(const QString &tool, const QString &root) {
    return shellFragment(checkerExclusions(tool, excludedDirGlobs(), root));
}

QString semgrepExcludeExpr() {
    return shellFragment(semgrepExcludeArgs(excludedDirGlobs()));
}

QString banditExcludeArg() {
    return shellFragment(banditExcludeArgs(excludedDirGlobs()));
}

const QStringList &excludedDirRegexes() {
    static const QStringList kRegexes = [] {
        QStringList out;
        for (const QString &d : excludedDirGlobs())
            out << folderRegex(d);
        return out;
    }();
    return kRegexes;
}

QStringList eslintExcludeArgs(const QStringList &dirs) {
    QStringList a;
    for (const QString &d : dirs)
        a += {QStringLiteral("--ignore-pattern"), QStringLiteral("**/") + d + QLatin1Char('/')};
    return a;
}

QString eslintIgnoreExpr() {
    return shellFragment(eslintExcludeArgs(excludedDirGlobs()));
}

QString astGrepGlobsExpr() {
    QStringList a;
    for (const QString &d : excludedDirGlobs())
        a += {QStringLiteral("--globs"), QStringLiteral("!**/") + d + QStringLiteral("/**")};
    return shellFragment(a);
}

const QString &skippedPathEre() {
    static const QString kEre = [] {
        QStringList dirs = excludedDirGlobs();
        // Folders only here: a coverage scan that skipped every "generated"
        // folder would report the names defined there as missing.
        dirs += {QStringLiteral("CMakeFiles"), QStringLiteral("generated")};
        for (QString &d : dirs)
            d.replace(QLatin1Char('.'), QLatin1String("\\."))
                .replace(QLatin1Char('*'), QLatin1String("[^/]*"));
        return QStringLiteral("(^|/)(") + dirs.join(QLatin1Char('|'))
               + QStringLiteral(")/|(^|/)(moc_[^/]*\\.cpp|ui_[^/]*\\.h|qrc_[^/]*\\.cpp)$");
    }();
    return kEre;
}

QString projectSkipEre(const QStringList &projectPaths) {
    static const QRegularExpression special(QStringLiteral("([][.*+?^${}()|])"));
    QStringList paths;
    for (const QString &path : projectPaths) {
        QString escaped = path;
        escaped.replace(special, QStringLiteral("\\\\1"));
        // A folder covers what is below it; a file is matched whole.
        paths << escaped + (path.endsWith(QLatin1Char('/')) ? QString() : QStringLiteral("$"));
    }
    return QStringLiteral("^(\\./)?(") + paths.join(QLatin1Char('|')) + QLatin1Char(')');
}

QString skippedPathEre(const QStringList &projectPaths) {
    if (projectPaths.isEmpty()) return skippedPathEre();
    return skippedPathEre() + QLatin1Char('|') + projectSkipEre(projectPaths);
}

QString trivySkipDirsCsv() {
    return excludedDirGlobs().join(QLatin1Char(','));
}

QJsonArray flattenTrivyResults(const QJsonArray &results) {
    QJsonArray out;
    for (const QJsonValue &rv : results) {
        const QJsonObject r = rv.toObject();
        const QString target = r.value(QStringLiteral("Target")).toString();
        bool any = false;
        const auto add = [&](const QString &rule, const QString &desc,
                             const QJsonValue &sev, const QJsonValue &line) {
            QJsonObject e;
            e[QStringLiteral("File")]        = target;
            e[QStringLiteral("check_id")]    = rule;
            e[QStringLiteral("Description")] = desc;
            e[QStringLiteral("severity")]    = sev.toString();
            if (line.isDouble()) e[QStringLiteral("line_number")] = line;
            out.append(e);
            any = true;
        };
        const QJsonArray vulns = r.value(QStringLiteral("Vulnerabilities")).toArray();
        for (const QJsonValue &v : vulns) {
            const QJsonObject o = v.toObject();
            add(o.value(QStringLiteral("VulnerabilityID")).toString(),
                QStringLiteral("%1 %2: %3").arg(
                    o.value(QStringLiteral("PkgName")).toString(),
                    o.value(QStringLiteral("InstalledVersion")).toString(),
                    o.value(QStringLiteral("Title")).toString()),
                o.value(QStringLiteral("Severity")), QJsonValue());
        }
        const QJsonArray secrets = r.value(QStringLiteral("Secrets")).toArray();
        for (const QJsonValue &v : secrets) {
            const QJsonObject o = v.toObject();
            add(o.value(QStringLiteral("RuleID")).toString(),
                o.value(QStringLiteral("Title")).toString(),
                o.value(QStringLiteral("Severity")),
                o.value(QStringLiteral("StartLine")));
        }
        const QJsonArray misconfigs = r.value(QStringLiteral("Misconfigurations")).toArray();
        for (const QJsonValue &v : misconfigs) {
            const QJsonObject o = v.toObject();
            add(o.value(QStringLiteral("ID")).toString(),
                o.value(QStringLiteral("Title")).toString(),
                o.value(QStringLiteral("Severity")),
                o.value(QStringLiteral("CauseMetadata")).toObject()
                    .value(QStringLiteral("StartLine")));
        }
        if (!any) out.append(r);
    }
    return out;
}

QJsonArray flattenEslintResults(const QJsonArray &results) {
    QJsonArray out;
    for (const QJsonValue &rv : results) {
        const QJsonObject r = rv.toObject();
        const QJsonArray messages = r.value(QStringLiteral("messages")).toArray();
        for (const QJsonValue &mv : messages) {
            const QJsonObject m = mv.toObject();
            const QString text = m.value(QStringLiteral("message")).toString();
            QJsonObject e;
            // ANTS-8076 — not a finding: the file was not linted.
            if (text.startsWith(QLatin1String("File ignored")))
                e[QStringLiteral("ignored")] = true;
            e[QStringLiteral("File")]        = r.value(QStringLiteral("filePath"));
            e[QStringLiteral("Description")] = text;
            // A parse error and an unused disable comment name no rule.
            e[QStringLiteral("check_id")] =
                m.value(QStringLiteral("ruleId")).toString(QStringLiteral("eslint"));
            e[QStringLiteral("severity")] =
                m.value(QStringLiteral("severity")).toInt() == 2 ? QStringLiteral("error")
                                                                 : QStringLiteral("warning");
            if (const QJsonValue line = m.value(QStringLiteral("line")); line.isDouble())
                e[QStringLiteral("line_number")] = line;
            if (m.value(QStringLiteral("fatal")).toBool())
                e[QStringLiteral("fatal")] = true;
            out.append(e);
        }
    }
    return out;
}

QString cppcheckIgnoreShellExpr() {
    QString names = QStringLiteral("build build-*");
    for (const QString &d : excludedDirNames())
        names += QLatin1Char(' ') + d;
    return QStringLiteral(" $(for d in ") + names +
           QStringLiteral("; do [ -d \"$d\" ] && printf -- '-i %s ' \"$d\"; done)");
}

// ANTS-6894 — see the header. --directory names a wholly ignored folder once
// instead of every file in it; an ignored file elsewhere has no trailing '/'
// and is left alone.
QStringList gitIgnoredDirs(const QString &root) {
    if (root.isEmpty()) return {};   // git would read the process's own cwd
    const QString out = AuditScope::runGit(root, {
        QStringLiteral("ls-files"), QStringLiteral("-z"), QStringLiteral("--others"),
        QStringLiteral("--ignored"), QStringLiteral("--exclude-standard"),
        QStringLiteral("--directory")});
    QStringList dirs;
    for (const QString &entry : out.split(QChar(u'\0'), Qt::SkipEmptyParts))
        if (entry.endsWith(QLatin1Char('/'))) dirs << entry;
    return dirs;
}

bool inIgnoredDir(const QString &relPath, const QStringList &dirs) {
    const QString p = relPath.startsWith(QLatin1String("./")) ? relPath.mid(2) : relPath;
    return std::any_of(dirs.cbegin(), dirs.cend(),
                       [&p](const QString &d) { return p.startsWith(d); });
}

// ANTS-2182 — see the header. The probe order has `build/` first so a
// canonical build wins over an iteration tree (build-fast/build-asan).
// ANTS-3367 — the candidate list + probe live here ONCE. resolveBuildDir
// (returns the dir NAME, for the in-app dialog's clang-tidy/clazy `-p`
// shell strings) and resolveCompileCommands (returns the full PATH, for
// the MCP toolArgv) both consume it, so a new build-preset name only has
// to be added in one place (the ANTS-1707 miss class).
static const QStringList &buildDirCandidates() {
    static const QStringList kBuildDirs = {
        QStringLiteral("build"),         QStringLiteral("build-fast"),
        QStringLiteral("build-asan"),    QStringLiteral("build-workstation"),
        QStringLiteral("build-release"), QStringLiteral("build-debug"),
        QStringLiteral("build-test"),
    };
    return kBuildDirs;
}

QString resolveBuildDir(const QString &projectRoot) {
    for (const QString &d : buildDirCandidates()) {
        const QString db = projectRoot + QLatin1Char('/') + d +
                           QStringLiteral("/compile_commands.json");
        if (QFileInfo::exists(db)) return d;
    }
    return QString();
}

bool projectUsesQt(const QString &projectRoot) {
    // Signal 1 — a Qt marker in the build file. Cheapest, and definitive for
    // a CMake project.
    QFile cmake(projectRoot + QStringLiteral("/CMakeLists.txt"));
    if (cmake.open(QIODevice::ReadOnly)) {
        const QByteArray head = cmake.read(4096);
        if (head.contains("find_package(Qt6") || head.contains("find_package(Qt5")
            || head.contains("Qt6::") || head.contains("Qt5::"))
            return true;
    }
    // Signal 2 — Q_OBJECT in an early header, for a qmake / Meson / hand-rolled
    // Qt build carrying no CMake marker. Scans src/ when it exists, else the
    // project root: a flat-layout project has no src/, and that is exactly the
    // shape the src/-only scan could never detect. Capped — this runs once per
    // audit and one match settles it.
    const QString headerRoot =
        QFileInfo(projectRoot + QStringLiteral("/src")).isDir()
            ? projectRoot + QStringLiteral("/src")
            : projectRoot;
    QDirIterator it(headerRoot,
                    {QStringLiteral("*.h"), QStringLiteral("*.hpp")},
                    QDir::Files);
    int scanned = 0;
    while (it.hasNext() && scanned < 30) {
        QFile hf(it.next());
        ++scanned;
        if (!hf.open(QIODevice::ReadOnly)) continue;
        if (hf.read(2048).contains("Q_OBJECT")) return true;
    }
    return false;
}

QString resolveCompileCommands(const QString &projectRoot) {
    const QString d = resolveBuildDir(projectRoot);
    if (d.isEmpty()) return QString();
    return projectRoot + QLatin1Char('/') + d +
           QStringLiteral("/compile_commands.json");
}

// File-scope helpers carried over from auditdialog.cpp. Now public
// so the dialog can call them too — closes the silent-divergence
// vector ANTS-1123 indie-review H1 flagged.
QString resolveProjectPath(const QString &maybeRelative,
                           const QString &projectPath) {
    if (maybeRelative.isEmpty() || projectPath.isEmpty()) return {};
    return resolveUnderCanonicalRoot(maybeRelative,
                                     QFileInfo(projectPath).canonicalFilePath());
}

QString resolveUnderCanonicalRoot(const QString &maybeRelative,
                                  const QString &canonProject) {
    if (maybeRelative.isEmpty() || canonProject.isEmpty()) return {};
    // Build the candidate absolute path without yet canonicalizing the
    // relative join — QFileInfo::canonicalFilePath follows symlinks and
    // resolves `..`, so we get a single-pass check of both traversal vectors.
    const QString candidate = QFileInfo(maybeRelative).isAbsolute()
        ? maybeRelative
        : (canonProject + QStringLiteral("/") + maybeRelative);
    QString canonCandidate = QFileInfo(candidate).canonicalFilePath();   // non-const: returned by move
    if (canonCandidate.isEmpty()) return {};  // file doesn't exist
    // Require a path-segment boundary after the project root so that
    // sibling dirs sharing a prefix (e.g. /proj-foo vs /proj) don't escape.
    const QString anchored = canonProject.endsWith('/')
        ? canonProject
        : (canonProject + QStringLiteral("/"));
    if (!canonCandidate.startsWith(anchored) && canonCandidate != canonProject)
        return {};
    return canonCandidate;
}

int findingsExitCode(const QString &tool) {
    if (tool == "vulture") return 3;
    if (tool == "typos") return 2;
    if (tool == "zizmor") return 0;
    return 1;
}

QString checkerText(QString text) {
    static const QRegularExpression controls(QStringLiteral(R"(\p{Cc})"));
    return SecretRedact::scrub(text.replace(controls, " ")).text;
}

bool hasCheckerReport(const QString &tool) {
    return AuditScope::isWorkflowTool(tool) || tool == "deptry" || tool == "typos" || tool == "pip-audit";
}

QJsonDocument checkerReport(const QString &tool, const QString &raw, QJsonArray *unchecked) {
    QJsonArray findings;
    const auto add = [&](const QString &path, int line, const QString &rule,
                         const QString &message, const QString &severity = {}) {
        QJsonObject entry{{"path", checkerText(path)}, {"check_id", checkerText(rule)},
                          {"message", checkerText(message)}, {"severity", checkerText(severity)}};
        if (line > 0) entry["line_number"] = line;
        findings.append(entry);
    };
    if (tool == "typos") {
        for (const QStringView line : QStringTokenizer{raw, u'\n', Qt::SkipEmptyParts}) {
            const auto item = QJsonDocument::fromJson(line.toUtf8()).object();
            if (!item["type"].isString()) return {};
            if (item["type"] != "typo") continue;
            QStringList words;
            for (const auto corrections = item["corrections"].toArray(); const auto &word : corrections)
                words << word.toString();
            QString message = "'" + item["typo"].toString() + "'";
            if (!words.isEmpty()) message += " should be '" + words.join("' or '") + "'";
            add(item["path"].toString(), item["line_num"].toInt(), tool, message);
        }
        return QJsonDocument(findings);
    }
    const auto doc = QJsonDocument::fromJson(raw.toUtf8());
    if (tool == "pip-audit") {
        const auto dependencies = doc.object().value("dependencies");
        if (!dependencies.isArray()) return {};
        for (const auto packages = dependencies.toArray(); const auto &package : packages) {
            const auto dep = package.toObject();
            if (!dep["name"].isString()) return {};
            if (dep["skip_reason"].isString()) {
                if (unchecked)
                    unchecked->append(QJsonObject{{"name", checkerText(dep["name"].toString())},
                                                  {"skip_reason", checkerText(dep["skip_reason"].toString())}});
                continue;
            }
            if (!dep["vulns"].isArray()) return {};
            for (const auto vulns = dep["vulns"].toArray(); const auto &v : vulns) {
                const auto vuln = v.toObject();
                add("requirements.txt", 0, vuln["id"].toString(), dep["name"].toString()
                    + " " + dep["version"].toString() + ": " + vuln["description"].toString());
            }
        }
        return QJsonDocument(findings);
    }
    if (!doc.isArray()) return {};
    for (const auto rows = doc.array(); const auto &row : rows) {
        const auto item = row.toObject();
        if (item.isEmpty()) return {};
        if (tool == "actionlint") {
            add(item["filepath"].toString(), item["line"].toInt(), item["kind"].toString(),
                item["message"].toString());
        } else if (tool == "deptry") {
            const auto location = item["location"].toObject();
            const auto error = item["error"].toObject();
            add(location["file"].toString(), location["line"].toInt(), error["code"].toString(),
                error["message"].toString());
        } else if (!item["ignored"].toBool()) {
            for (const auto locations = item["locations"].toArray(); const auto &v : locations) {
                const auto location = v.toObject();
                const auto symbolic = location["symbolic"].toObject();
                if (symbolic["kind"] != "Primary") continue;
                const auto local = symbolic["key"].toObject().value("Local").toObject();
                const auto start = location["concrete"].toObject().value("location").toObject()
                                       .value("start_point").toObject();
                const int offset = start["row"].toInt(-1);
                add(local["verbatim_path"].toString(), offset == INT_MAX ? 0 : offset + 1,
                    item["ident"].toString(), item["desc"].toString(),
                    item["determinations"].toObject().value("severity").toString());
                break;
            }
        }
    }
    return QJsonDocument(findings);
}

QString sourceForCheck(const QString &checkId) {
    if (hasCheckerReport(checkId) || checkId == "vulture") return checkId;
    if (checkId.startsWith("cppcheck"))  return "cppcheck";
    if (checkId == "clang_tidy")         return "clang-tidy";
    if (checkId == "clazy")              return "clazy";
    if (checkId == "semgrep")            return "semgrep";
    if (checkId == "pylint")             return "pylint";
    if (checkId == "bandit")             return "bandit";
    if (checkId == "ruff")               return "ruff";
    if (checkId == "mypy")               return "mypy";
    if (checkId == "shellcheck")         return "shellcheck";
    if (checkId == "luacheck")           return "luacheck";
    if (checkId == "cargo_clippy")       return "cargo-clippy";
    if (checkId == "cargo_audit")        return "cargo-audit";
    if (checkId == "go_vet")             return "go vet";
    if (checkId == "govulncheck")        return "govulncheck";
    if (checkId == "golangci_lint")      return "golangci-lint";
    if (checkId == "eslint")             return "eslint";
    if (checkId == "npm_audit")          return "npm audit";
    if (checkId == "osv_scanner")        return "osv-scanner";
    if (checkId == "trufflehog")         return "trufflehog";
    if (checkId == "hadolint")           return "hadolint";
    if (checkId == "checkov")            return "checkov";
    if (checkId == "ast_grep")           return "ast-grep";
    if (checkId == "spec_code_drift" ||
        checkId == "changelog_test_coverage") return "feature-coverage";
    if (checkId.startsWith("git_"))      return "git";
    if (checkId == "compiler_warnings")  return "gcc";
    // ANTS-2003 — the secret scanners are high-signal, not bare grep. Source
    // "secrets" lands in computeConfidence's external-tool set (+10) and
    // dodges the short-grep penalty.
    if (checkId == "secrets_scan" || checkId == "gitleaks") return "secrets";
    if (checkId == "large_files" || checkId == "dup_files" ||
        checkId == "dangling_symlinks" || checkId == "binary_in_repo" ||
        checkId == "env_files" || checkId == "temp_files" ||
        checkId == "file_perms" || checkId == "header_guards" ||
        checkId == "line_stats" || checkId == "long_files" ||
        checkId == "encoding_check")
        return "find";
    return "grep";
}

QString computeDedup(const QString &file, int line,
                     const QString &checkId, const QString &title) {
    // ANTS-4452 — multi-arg .arg() substitutes every placeholder in ONE
    // pass. A chained single-arg call does not: each call re-scans text an
    // earlier one already wrote, so a literal "%3"/"%4" inside `file`
    // (legal in filesystems) is read as a placeholder and two distinct
    // findings collide onto one dedupKey. Qt documents the multi-arg
    // overload as existing for exactly this. The comment here previously
    // claimed the opposite and recommended the unsafe form.
    const QString raw = QString("%1:%2:%3:%4")
                           .arg(file, QString::number(line), checkId, title);
    return QString::fromLatin1(
        QCryptographicHash::hash(raw.toUtf8(), QCryptographicHash::Sha256)
            .toHex().left(24));
}

// ANTS-1262 — confidence score, moved verbatim from AuditDialog. Pure
// data-transform over Finding; see the header for the weighting rationale.
//   - severity is the biggest single factor (~60% of the ceiling)
//   - multi-tool agreement is strong positive (CodeQL / Snyk model)
//   - external AST tools rank above raw regex grep (they understand AST)
//   - test paths get a penalty; AI triage can override into its own band
int computeConfidence(const Finding &f) {
    int score = 10;  // floor
    // Severity base: Info=0, Minor=15, Major=30, Critical=45, Blocker=60
    score += static_cast<int>(f.severity) * 15;

    if (f.highConfidence) score += 20;

    // External AST/semantic tools — hand-curated list that matches sources
    // produced by sourceForCheck().
    static const QSet<QString> kExternalTools = {
        "cppcheck", "clang-tidy", "clazy", "semgrep",
        "pylint", "bandit", "ruff", "mypy", "shellcheck", "luacheck",
        "cargo-clippy", "cargo-audit", "go vet", "govulncheck",
        "golangci-lint", "eslint", "npm audit", "gcc",
        "zizmor", "actionlint", "deptry", "vulture", "typos", "pip-audit",
        "osv-scanner", "trufflehog", "hadolint", "checkov", "ast-grep",
        "secrets",  // ANTS-2003 — gitleaks/secrets_scan family
    };
    if (kExternalTools.contains(f.source)) score += 10;

    // Path-based penalties
    const QString lp = f.file.toLower();
    // ANTS-6982 — a relative path starts with its first segment, no slash.
    const bool inTests = lp.contains("/tests/") || lp.contains("/test/") ||
                         lp.startsWith("tests/") || lp.startsWith("test/") ||
                         // ANTS-6622 — `test_` at a segment start only, so
                         // `latest_x.cpp` / `contest_y` are not test paths.
                         lp.startsWith("test_") || lp.contains("/test_") || lp.endsWith("_test.py") ||
                         lp.endsWith("_test.go") || lp.endsWith(".test.js") ||
                         lp.endsWith(".spec.js");
    if (inTests) score -= 20;

    // Pure grep + message very short → likely noisy
    if (f.source == "grep" && f.message.size() < 30) score -= 5;

    // Explicit AI triage shifts confidence into its own band.
    if (f.aiVerdict == "FALSE_POSITIVE") score = std::min(score, 30);
    if (f.aiVerdict == "TRUE_POSITIVE")  score = std::max(score, 80);

    return std::clamp(score, 0, 100);
}

QString mergeToolChannels(const QString &stdoutStr, const QString &stderrStr) {
    // See header for the parity rationale (ANTS-2118). The stdout-empty test
    // is trimmed-aware so a tool that flushes a trailing newline (or pure
    // whitespace) on stdout still falls back to the stderr findings stream —
    // blank lines never reach parseFindings either way, so this only sharpens
    // the empty/non-empty decision without changing any finding set.
    if (stdoutStr.trimmed().isEmpty())
        return stderrStr;
    if (!stderrStr.isEmpty())
        return stdoutStr + QStringLiteral("\n") + stderrStr;
    return stdoutStr;
}

namespace {
// True when any line within ±window of lineNo (1-based) contains a needle.
bool contextWindowContains(const QStringList &fileLines, int lineNo,
                           int window, const QStringList &needles) {
    if (fileLines.isEmpty() || lineNo <= 0) return false;
    const int total = static_cast<int>(fileLines.size());
    const int lo = std::max(1, lineNo - window);
    const int hi = std::min(total, lineNo + window);
    for (int i = lo; i <= hi; ++i) {
        for (const QString &needle : needles) {
            if (fileLines.at(i - 1).contains(needle, Qt::CaseInsensitive))
                return true;
        }
    }
    return false;
}

// The lines of `relPath`, read once per applyFilter call and kept in
// `cache`. Empty when the file is unreadable, too big, or outside the
// project.
const QStringList &contextFileLines(QHash<QString, QStringList> &cache,
                                    const QString &relPath,
                                    const QString &projectPath) {
    auto cached = cache.constFind(relPath);
    if (cached != cache.constEnd()) return *cached;
    QStringList lines;
    const QString abs = resolveProjectPath(relPath, projectPath);
    // ANTS-5085 — the 4 MiB cap the dialog's AuditLineCache uses
    // (the comment/string filter caps at 2 MiB); a context window needs a source file,
    // not a generated blob.
    constexpr qint64 kMaxContextFileBytes = 4LL * 1024 * 1024;
    // ANTS-6463 — a path in the tool's output that leads out of the
    // project is not read.
    QFile src;
    if (!abs.isEmpty() &&
        PathValidation::openInsideProject(src, projectPath, abs) &&
        src.size() <= kMaxContextFileBytes) {
        src.setTextModeEnabled(true);
        lines = QString::fromUtf8(src.readAll())
                    .split('\n', Qt::KeepEmptyParts);
    }
    return *cache.insert(relPath, lines);
}
}  // namespace

FilterResult applyFilter(const QString &raw,
                         const OutputFilter &f,
                         const QString &projectPath) {
    if (raw.isEmpty()) return { QString(), 0 };

    QRegularExpression dropRe;
    bool hasDropRe = !f.dropIfMatches.isEmpty();
    if (hasDropRe) {
        if (isCatastrophicRegex(f.dropIfMatches)) {
            qWarning("audit: dropIfMatches pattern rejected for shape-DoS risk: %s",
                     qPrintable(f.dropIfMatches));
            hasDropRe = false;
        } else {
            dropRe.setPattern(hardenUserRegex(f.dropIfMatches));
            dropRe.setPatternOptions(QRegularExpression::CaseInsensitiveOption);
            if (!dropRe.isValid()) {
                qWarning("audit: dropIfMatches invalid after hardening: %s",
                         qPrintable(dropRe.errorString()));
                hasDropRe = false;
            }
        }
    }

    const bool hasContextFilter = !f.dropIfContextContains.isEmpty();
    QHash<QString, QStringList> fileCache;
    static const QRegularExpression fileLineRe(
        QStringLiteral(R"(^\./([^:]+\.(?:cpp|cc|cxx|c|h|hpp|hxx|py|sh|js|ts|go|rs|lua|java)):(\d+):)"));

    QStringList out;
    int keptCount = 0;
    // ANTS-1339 — stream over `raw` with indexOf('\n') + slice instead
    // of an up-front QStringList materialisation. The previous v1 form
    // built a full QStringList (one QString header per line) BEFORE the
    // f.maxLines bail at the loop tail, so a 64 MB tool output of
    // single-char lines allocated ~1.5–2 GB peak before being truncated
    // to the 100-line cap. The streaming walk allocates only kept lines.
    const int totalLen = raw.size();
    int pos = 0;
    while (pos <= totalLen) {
        int nl = raw.indexOf(QLatin1Char('\n'), pos);
        if (nl < 0) nl = totalLen;
        QString line = raw.mid(pos, nl - pos);
        pos = nl + 1;
        // ANTS-2118 — strip a trailing CR so CRLF output (a Windows-built
        // checker, or output piped through a CRLF-normalising layer) yields
        // the same kept lines as LF output. The downstream parseFindings
        // already per-line `.trimmed()`s, so the dedup key is CRLF-safe there;
        // this normalises applyFilter's OWN emitted body, which the dialog
        // shows verbatim and the SARIF exporter embeds as contextRegion. Cheap
        // and a no-op on LF input.
        if (line.endsWith(QLatin1Char('\r'))) line.chop(1);
        // ANTS-1123 indie-review M2: empty lines are dropped silently
        // — most checker outputs separate findings with blank lines and
        // those carry no signal for the dedup/SARIF pipeline downstream.
        if (line.isEmpty()) {
            if (nl == totalLen) break;
            continue;
        }

        bool drop = false;
        for (const QString &needle : f.dropIfContains) {
            if (line.contains(needle, Qt::CaseInsensitive)) { drop = true; break; }
        }
        if (drop) continue;

        if (!f.dropIfPathContains.isEmpty()) {
            static const QRegularExpression pathRe(QStringLiteral(R"(^(.*?):\d+:)"));
            const QString path = pathRe.match(line).captured(1);
            for (const QString &needle : f.dropIfPathContains) {
                if (startsAWordIn(path, needle)) { drop = true; break; }
            }
            if (drop) continue;
        }

        if (hasDropRe && dropRe.match(line).hasMatch()) continue;

        if (!f.keepOnlyIfContains.isEmpty()) {
            bool allHit = true;
            for (const QString &needle : f.keepOnlyIfContains) {
                if (!line.contains(needle, Qt::CaseInsensitive)) { allHit = false; break; }
            }
            if (!allHit) continue;
        }

        if (hasContextFilter) {
            const QRegularExpressionMatch m = fileLineRe.match(line);
            if (m.hasMatch() &&
                contextWindowContains(
                    contextFileLines(fileCache, m.captured(1), projectPath),
                    m.captured(2).toInt(), f.contextWindow,
                    f.dropIfContextContains))
                continue;
        }

        out << line;
        ++keptCount;
        if (f.maxLines > 0 && keptCount >= f.maxLines) break;
    }
    return { out.join('\n'), keptCount };
}

std::optional<LocatedLine> parseLocatedLine(const QString &line) {
    static const QRegularExpression rx(
        QStringLiteral(R"(^([^:]+):(\d+):(?:\d+:)?\s*(.*)$)"));
    const QRegularExpressionMatch m = rx.match(line.trimmed());
    if (!m.hasMatch()) return std::nullopt;
    return LocatedLine{m.captured(1), m.captured(2).toInt(), m.captured(3)};
}

QList<Finding> parseFindings(const QString &body, const AuditCheck &check, bool *invalidReport) {
    if (invalidReport) *invalidReport = false;
    QList<Finding> out;
    if (body.isEmpty()) return out;

    // ANTS-1123 indie-review M1: previously the second alternation
    // `[^\s:]+/[^\s:]+` matched any path-shaped token including bare
    // version refs (`cargo/1.75`, `python/3.11.4`), producing bogus
    // SARIF physicalLocation.artifactLocation.uri entries. The
    // first-alternation shape `path.ext` already covers nested paths
    // (the leading `[^\s:]+` allows `/`), so the bare-path branch
    // added no real coverage and a lot of noise. Tightened to require
    // an extension whose first character is a letter — the `1.75`
    // shape's `.75` is rejected because `7` isn't `[A-Za-z]`.
    static const QRegularExpression reJustFile(
        R"(^([^\s:]+\.[A-Za-z][A-Za-z0-9_]{0,15})$)");

    const QString source = sourceForCheck(check.id);
    const bool structured = hasCheckerReport(check.id);
    QJsonArray entries;
    if (structured) {
        const auto report = checkerReport(check.id, body);
        if (invalidReport) *invalidReport = report.isNull();
        entries = report.array();
    }
    const QStringList lines = structured ? QStringList{} : body.split('\n', Qt::SkipEmptyParts);
    for (qsizetype i = 0; i < (structured ? entries.size() : lines.size()); ++i) {
        QString line = structured ? QString() : lines.at(i).trimmed();
        if (check.id == "vulture") line = checkerText(line);
        if (!structured && line.isEmpty()) continue;

        Finding f;
        f.checkId   = check.id;
        f.checkName = check.name;
        f.category  = check.category;
        f.type      = check.type;
        f.severity  = check.severity;
        f.source    = source;
        f.message   = line;

        // ANTS-2003 — store the message without its file:line:col: prefix.
        // The raw prefix bloated the SARIF message text and made the dedup
        // title column-sensitive, so two findings at the same line differing
        // only by column were kept as separate entries (computeFingerprint
        // already stripLocation()s, so the learned-FP ledger is unaffected).
        // Lines that match no pattern keep the full line as their message.
        if (structured) {
            const auto entry = entries.at(i).toObject();
            f.file = entry["path"].toString();
            f.line = entry["line_number"].toInt();
            f.message = entry["message"].toString();
            f.checkId = entry["check_id"].toString();
            const auto severity = entry["severity"].toString();
            if (severity == "High") f.severity = Severity::Critical;
            if (severity == "Medium") f.severity = Severity::Major;
            if (severity == "Low" || severity == "Informational") f.severity = Severity::Minor;
        } else if (const auto located = parseLocatedLine(line)) {
            f.file = located->file;
            f.line = located->line;
            f.message = located->message;
        } else if (auto m3 = reJustFile.match(line); m3.hasMatch()) {
            f.file = m3.captured(1);
        }

        const QString title = f.message.left(80);
        f.dedupKey = computeDedup(f.file, check.id == "vulture" ? 0 : f.line, f.checkId, title);
        out.append(f);
    }
    return out;
}

void capFindings(CheckResult &r, int cap) {
    if (cap <= 0 || r.findings.size() <= cap) return;
    // ANTS-6383 — suppressed findings stay for the SARIF export but are never
    // shown, so they take no slot: cap the shown ones and keep the rest after.
    const auto firstHidden = std::stable_partition(
        r.findings.begin(), r.findings.end(),
        [](const Finding &f) { return !f.suppressed; });
    const qsizetype shown = firstHidden - r.findings.begin();
    if (shown <= cap) return;
    r.omittedCount = shown - cap;
    r.findings.erase(r.findings.begin() + cap, r.findings.begin() + shown);
}

int applyLearnedFpSuppressions(QList<Finding> &findings,
                               const ants::auditfp::Ledger &learnedFps) {
    int marked = 0;
    for (Finding &f : findings) {
        if (f.suppressed) continue;
        if (!learnedFps.hides(f.file, f.checkId, f.message, f.context)) continue;
        f.suppressed = true;
        if (f.aiReasoning.isEmpty())
            f.aiReasoning = QStringLiteral(
                "learned false positive (.audit_cache/learned-fp.jsonl)");
        ++marked;
    }
    return marked;
}

bool lineAboveSuppresses(const QString &rawLine, const QString &commentText,
                         const QString &ruleId) {
    if (commentText.isEmpty()) return false;
    const bool nextLineMarker =
        commentText.contains("next-line", Qt::CaseInsensitive) ||
        commentText.contains("NOLINTNEXTLINE") ||
        commentText.contains("disable-next");
    const bool lineAboveMarker =
        commentText.contains("cppcheck-suppress") ||
        commentText.contains("nosemgrep");
    if (!nextLineMarker && !lineAboveMarker) return false;
    if (!nextLineMarker) {
        // The comment openers AuditDialog's commentBody strips.
        static const char *const kOpeners[] = {"<!--", "/*", "//", "--", "#", ";"};
        const QString trimmed = rawLine.trimmed();
        const bool commentOnly = std::any_of(std::begin(kOpeners), std::end(kOpeners),
            [&](const char *op) { return trimmed.startsWith(QLatin1String(op)); });
        if (!commentOnly) return false;
    }
    return commentSuppresses(commentText, ruleId);
}

// ANTS-3506 — moved verbatim from AuditDialog::commentSuppresses (the
// pure predicate was trapped in the GUI TU). Body unchanged.
bool commentSuppresses(const QString &commentText, const QString &ruleId) {
    if (commentText.isEmpty()) return false;

    // Lowercase for case-insensitive token matching — rule ids are already
    // lowercase-alnum so this doesn't lose info.
    const QString body = commentText.toLower();
    const QString rule = ruleId.toLower();

    // The "bare" forms (no rule list) — any of these suppresses everything.
    // Matched conservatively: must be a whole word with `\b` semantics.
    static const QRegularExpression reBare(
        R"(\b(?:ants-audit:\s*disable(?:-next-line|-file)?|audit:\s*drop(?:-next-line|-file)?|nolint(?:nextline)?|cppcheck-suppress|noqa|nosec|nosemgrep|gitleaks:allow|eslint-disable(?:-line|-next-line)?|pylint:\s*disable)\b)",
        QRegularExpression::CaseInsensitiveOption);
    const auto bareMatch = reBare.match(body);
    if (!bareMatch.hasMatch()) return false;

    // Extract the rule-list payload, if any, following one of:
    //   `: rule1, rule2`    (noqa/nosec/nosemgrep/pylint:disable style)
    //   `=rule1,rule2`      (ants-audit, eslint, pylint variants)
    //   `(rule1, rule2)`    (clang-tidy, cppcheck block form)
    //   `[id1,id2]`         (cppcheck-suppress alt)
    //   ` rule1 rule2`      (eslint bare)
    // If none present → bare form → suppress everything.
    const int tokEnd = bareMatch.capturedEnd();
    const QString tail = body.mid(tokEnd).trimmed();

    // Nothing after the token = bare suppress.
    if (tail.isEmpty() || tail.startsWith("--")) return true;

    // Pull out anything that looks like a rule-id list.
    //
    // Terminator class previously
    // included `-`, which collides with the rule-id charset (rule IDs
    // commonly contain hyphens, e.g. `bash-c-non-literal`,
    // `google-cloud-credentials`). The non-greedy body match would
    // stop at the first `-` in the rule ID, and `// nosemgrep:
    // bash-c-non-literal` matched only `bash`, leaving the rest of
    // the suppression silently inactive. Terminator class is now
    // `[)\]]|$` — close-paren / close-bracket / end-of-string only.
    static const QRegularExpression reList(
        R"([:=(\[\s]\s*([a-z0-9_\-\*\s,\.]+?)(?:[)\]]|$))",
        QRegularExpression::CaseInsensitiveOption);
    const auto listMatch = reList.match(QString(" ") + tail);  // leading space ensures capture
    if (!listMatch.hasMatch()) return true;   // token present but shape unknown → conservative suppress

    const QString listStr = listMatch.captured(1);
    static const QRegularExpression reIdSep(R"([,\s]+)");  // ANTS-1647
    const QStringList ids = listStr.split(reIdSep, Qt::SkipEmptyParts);
    for (const QString &raw : ids) {
        const QString id = raw.trimmed();
        if (id.isEmpty()) continue;
        // Exact match or glob like `google-*`.
        if (id == rule) return true;
        if (id.contains('*')) {
            QString pat = QRegularExpression::escape(id);
            pat.replace("\\*", ".*");
            if (QRegularExpression("^" + pat + "$",
                    QRegularExpression::CaseInsensitiveOption)
                    .match(rule).hasMatch()) {
                return true;
            }
        }
    }
    return false;
}

// ANTS-1343 — see header comment. Pre-collapse `r.findings.size()` is
// captured before reassignment so the authored `findingCount` reflects
// the count the user actually saw on the wire from mypy, not the post-
// fold list size.
void consolidateMypyStubHints(CheckResult &r) {
    if (r.checkId != QStringLiteral("mypy")) return;
    if (r.findings.size() < 2) return;

    // Raw string uses `re` delimiter because the pattern itself
    // contains `)"`. Mirrors the prior AuditDialog::consolidate-
    // MypyStubHints body verbatim.
    static const QRegularExpression stubRe(
        QStringLiteral(R"re(Library stubs not installed for "([A-Za-z0-9_.\-]+)")re"));

    QStringList packages;
    QList<Finding> kept;
    kept.reserve(r.findings.size());
    for (const Finding &f : std::as_const(r.findings)) {
        const QRegularExpressionMatch m = stubRe.match(f.message);
        if (m.hasMatch()) {
            const QString pkg = m.captured(1);
            if (!packages.contains(pkg)) packages << pkg;
        } else {
            kept.append(f);
        }
    }
    if (packages.size() < 2) return;  // nothing to fold

    Finding hint;
    hint.checkId   = r.checkId;
    hint.checkName = r.checkName;
    hint.category  = r.category;
    hint.type      = CheckType::Info;
    hint.severity  = Severity::Info;
    hint.source    = QStringLiteral("mypy");
    QStringList pipTypes;
    for (const QString &p : std::as_const(packages))
        pipTypes << QStringLiteral("types-") + QString(p).replace('.', '-');
    hint.message = QStringLiteral("%1 missing stub package(s): pip install %2")
                       .arg(packages.size())
                       .arg(pipTypes.join(QChar(' ')));
    hint.dedupKey = computeDedup(
        QStringLiteral("mypy-stub-hint"), 0,
        QStringLiteral("mypy-stub-hint"),
        packages.join(QChar(',')));
    kept.prepend(hint);

    // ANTS-1343 — preserve the pre-collapse raw count. The post-cap
    // dispatcher at auditdialog.cpp's runCheck completion gates on
    // findingCountAuthored so the v1 `findings.size() + omittedCount`
    // overwrite no longer clobbers this value.
    const int preCollapse = r.findings.size();
    r.findings = std::move(kept);
    r.findingCount         = preCollapse + r.omittedCount;
    r.findingCountAuthored = true;
}

// ANTS-1254 — last_audit_summary helpers + parser.

namespace {

// SARIF level → ordinal (per spec § 2.0). Absent / unknown → 1
// (treated as "warning" — INV-3).
int levelOrdinal(const QString &level) {
    if (level == QStringLiteral("error")) return 2;
    if (level == QStringLiteral("note"))  return 0;
    return 1;  // warning + default
}

// Foreign-SARIF fallback when the rule index doesn't carry severity
// (per spec § 3.1 step 4). Maps level → 2 of the 5 internal labels;
// "error" is MAJOR, as in the native parsers below (summariseCppcheckXml,
// summariseClangTidyText, summariseSemgrepJson), so a tool's error reads
// the same whichever way its report arrives.
QString severityFromLevel(const QString &level) {
    if (level == QStringLiteral("note"))  return QStringLiteral("INFO");
    return QStringLiteral("MAJOR");
}

// ANTS-3372 — parse-artifact guard. Scanner output occasionally leaks a
// progress-bar line ("Working... ━━ 100% 0") into the findings stream; it
// parses as a finding with no real location (line 0, no confidence) whose
// `file` field is a chunk of terminal chrome rather than a path, and it can
// out-rank real findings as top_findings[0]. Drop these before ranking.
// Conservative on purpose: requires BOTH the no-location signature (line 0
// AND the default confidence -1) AND a junk-`file` signal — box-drawing
// glyphs (U+2500..U+257F, progress-bar fill) or a bare percentage with no
// path separator — so a genuine project-level finding at line 0 is never
// dropped.
bool isLikelyParseArtifact(const AuditSummaryFinding &f) {
    if (f.line != 0 || f.confidence != -1) return false;
    for (const QChar c : f.file) {
        const char16_t u = c.unicode();
        if (u >= 0x2500 && u <= 0x257F) return true;  // box-drawing (progress bars)
    }
    return f.file.contains(QLatin1Char('%')) && !f.file.contains(QLatin1Char('/'));
}

// ANTS-3590 — a zero-content SARIF result: empty ruleId AND empty message AND
// empty artifact uri AND startLine 0. Trivy (and any adapter that renders an
// empty result set as one blank result) can emit one; it is "nothing found",
// not a finding, so it must not tally into counts or top_findings. A real
// finding always carries at least one of these fields. Defense-in-depth: the
// producer-side drop lives in auditrunner.cpp, this guards cached/foreign SARIFs.
bool isEmptyPlaceholderResult(const QJsonObject &res) {
    if (!res.value(QStringLiteral("ruleId")).toString().isEmpty()) return false;
    if (!res.value(QStringLiteral("message")).toObject()
             .value(QStringLiteral("text")).toString().isEmpty()) return false;
    const QJsonArray locs = res.value(QStringLiteral("locations")).toArray();
    if (!locs.isEmpty()) {
        const QJsonObject phys = locs.first().toObject()
            .value(QStringLiteral("physicalLocation")).toObject();
        if (!phys.value(QStringLiteral("artifactLocation")).toObject()
                 .value(QStringLiteral("uri")).toString().isEmpty())
            return false;
        if (phys.value(QStringLiteral("region")).toObject()
                .value(QStringLiteral("startLine")).toInt(0) != 0)
            return false;
    }
    return true;
}

// Spec § 3.1 steps 5-6, shared by every summariser: drop progress-bar
// artifacts (ANTS-3372), sort level desc → confidence desc → file asc →
// line asc, then keep the first topN.
void rankAndClamp(QList<AuditSummaryFinding> &pool, int topN) {
    pool.removeIf(isLikelyParseArtifact);
    std::sort(pool.begin(), pool.end(),
              [](const AuditSummaryFinding &a,
                 const AuditSummaryFinding &b) {
                  const int la = levelOrdinal(a.level);
                  const int lb = levelOrdinal(b.level);
                  if (la != lb) return la > lb;
                  if (a.confidence != b.confidence)
                      return a.confidence > b.confidence;
                  if (a.file != b.file) return a.file < b.file;
                  return a.line < b.line;
              });
    if (topN < 0) topN = 0;
    if (pool.size() > topN) pool.erase(pool.begin() + topN, pool.end());
}

// Counts one finding of levelOrdinal `ord` into the summary's totals.
void tallyLevel(AuditSummary &s, int ord) {
    if (ord == 2)      ++s.countError;
    else if (ord == 0) ++s.countNote;
    else               ++s.countWarning;
}

// Spec § 3.1 step 4, shared by every summariser: tally the finding's level,
// and pool it when the level reaches the floor.
void tallyAndPool(AuditSummary &s, QList<AuditSummaryFinding> &pool,
                  int floorOrd, AuditSummaryFinding asf) {
    const int ord = levelOrdinal(asf.level);
    tallyLevel(s, ord);
    if (ord >= floorOrd) pool.append(std::move(asf));
}

// Spec § 3.1 step 8 — the HTML report beside the SARIF at `sarifPath`,
// or "" if there is none. Stats and lists only; never opens a file.
// Two naming schemes write SARIF + HTML pairs:
//   - AuditCache (headless runs): audit-<iso>-<sha>.{sarif,html}; found
//     by the same-stem sibling only.
//   - AuditDialog (GUI): audit-YYYYMMDD-HHmmss.{sarif,html}; the same-stem
//     sibling, else the lexicographically last audit-*.html in the folder
//     stamped within ±60 s of the SARIF.
QString htmlReportFor(const QString &sarifPath) {
    const QFileInfo sarifInfo(sarifPath);
    QString htmlCandidate = sarifInfo.absoluteFilePath();
    // ANTS-6622 — strip ".sarif" only when the path has it.
    if (htmlCandidate.endsWith(QStringLiteral(".sarif"), Qt::CaseInsensitive))
        htmlCandidate.chop(6);
    htmlCandidate.append(QStringLiteral(".html"));
    if (QFile::exists(htmlCandidate)) return htmlCandidate;

    // No sibling: a GUI-named SARIF can match a GUI report a few seconds off.
    const QString sarifBase = sarifInfo.completeBaseName();  // "audit-YYYYMMDD-HHmmss"
    QDateTime sarifStamp;
    if (sarifBase.startsWith(QStringLiteral("audit-")) && sarifBase.size() == 21) {
        sarifStamp = QDateTime::fromString(
            sarifBase.mid(6), QStringLiteral("yyyyMMdd-HHmmss"));
    }
    if (!sarifStamp.isValid()) return {};
    const QDir cacheDir = sarifInfo.absoluteDir();
    const QStringList htmls = cacheDir.entryList(
        QStringList{QStringLiteral("audit-*.html")},
        QDir::Files, QDir::Name | QDir::Reversed);
    for (const QString &name : htmls) {
        if (name.size() != 26) continue;  // "audit-YYYYMMDD-HHmmss.html"
        const QDateTime stamp = QDateTime::fromString(
            name.mid(6, 15), QStringLiteral("yyyyMMdd-HHmmss"));
        if (!stamp.isValid()) continue;
        if (std::abs(sarifStamp.secsTo(stamp)) <= 60)
            return cacheDir.absoluteFilePath(name);
    }
    return {};
}

}  // namespace

std::optional<AuditSummary> summariseSarif(
    const QString &sarifPath,
    int topN,
    const QString &levelFloor,
    bool *emptyRuns) {
    if (emptyRuns) *emptyRuns = false;
    QFile f(sarifPath);
    if (!f.open(QIODevice::ReadOnly)) return std::nullopt;
    // ANTS-7382 — one byte past the cap is enough to refuse it.
    const QByteArray bytes = f.read(AuditCache::kMaxReportBytes + 1);
    f.close();
    if (bytes.size() > AuditCache::kMaxReportBytes) return std::nullopt;

    QJsonParseError pe{};
    const QJsonDocument doc = QJsonDocument::fromJson(bytes, &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isObject()) {
        return std::nullopt;
    }
    const QJsonObject root = doc.object();
    const QJsonValue runsValue = root.value(QStringLiteral("runs"));
    const QJsonArray runs = runsValue.toArray();
    if (runs.isEmpty()) {
        // INV-10 → not_audited for `"runs": []`; a missing or non-array
        // `runs` is malformed.
        if (emptyRuns) *emptyRuns = runsValue.isArray();
        return std::nullopt;
    }

    AuditSummary s;
    s.sourcePath   = sarifPath;
    s.sourceFormat = QStringLiteral("sarif");  // ANTS-1459

    const int floorOrd = levelOrdinal(levelFloor);
    QList<AuditSummaryFinding> pool;

    // ANTS-1760 — fold ALL runs[]. The headless AuditRunner emits one
    // run per tool (idiomatic SARIF), so the pre-fix runs.first()-only
    // read summarised just the first tool in hash order and dropped the
    // rest. The dialog's single-run export still works (one run →
    // identical result). Per-run rule index resolves each result against
    // its own tool's rules; run-level metadata (run time, VCS) is
    // first-run-wins.
    for (const QJsonValue &runv : runs) {
        const QJsonObject run = runv.toObject();

        // invocations[0].startTimeUtc — first run that carries it.
        if (s.runAtIso.isEmpty()) {
            const QJsonArray invocations =
                run.value(QStringLiteral("invocations")).toArray();
            if (!invocations.isEmpty()) {
                s.runAtIso = invocations.first().toObject()
                    .value(QStringLiteral("startTimeUtc")).toString();
            }
        }

        // ANTS-1539 — SARIF run.versionControlProvenance § 3.14.18.
        // First run that carries the block wins (single-repo audits).
        if (s.branch.isEmpty() && s.commit.isEmpty() &&
            s.repositoryUri.isEmpty()) {
            const QJsonArray vcp = run.value(
                QStringLiteral("versionControlProvenance")).toArray();
            if (!vcp.isEmpty()) {
                const QJsonObject vcs = vcp.first().toObject();
                s.branch        = vcs.value(QStringLiteral("branch")).toString();
                s.commit        = vcs.value(QStringLiteral("revisionId")).toString();
                s.repositoryUri = vcs.value(QStringLiteral("repositoryUri")).toString();
            }
        }

        // Spec § 3.1 step 3 — build rule index keyed by id → severity.
        QHash<QString, QString> ruleSeverity;
        const QJsonObject tool = run.value(QStringLiteral("tool")).toObject();
        const QJsonObject driver = tool.value(QStringLiteral("driver")).toObject();
        const QJsonArray rules = driver.value(QStringLiteral("rules")).toArray();
        for (const QJsonValue &rv : rules) {
            const QJsonObject ro = rv.toObject();
            const QString id = ro.value(QStringLiteral("id")).toString();
            if (id.isEmpty()) continue;
            const QString sev = ro.value(QStringLiteral("properties")).toObject()
                                  .value(QStringLiteral("severity")).toString();
            if (!sev.isEmpty()) ruleSeverity.insert(id, sev);
        }

        // Spec § 3.1 step 4 — walk results, count, filter, build pool.
        const QJsonArray results = run.value(QStringLiteral("results")).toArray();
        for (const QJsonValue &rv : results) {
            const QJsonObject res = rv.toObject();
            // ANTS-3590 — skip a zero-content placeholder result before the
            // tally so a clean repo whose SARIF carries a blank trivy result
            // does not read as "1 actionable" with a blank MAJOR row.
            if (isEmptyPlaceholderResult(res)) continue;
            const QString level = res.value(QStringLiteral("level")).toString(
                QStringLiteral("warning"));

            const QJsonArray suppressions = res.value(
                QStringLiteral("suppressions")).toArray();
            if (!suppressions.isEmpty()) ++s.countSuppressed;

            AuditSummaryFinding asf;
            asf.level   = level;
            asf.ruleId  = res.value(QStringLiteral("ruleId")).toString();
            asf.message = res.value(QStringLiteral("message")).toObject()
                              .value(QStringLiteral("text")).toString();

            const QJsonArray locs = res.value(QStringLiteral("locations")).toArray();
            if (!locs.isEmpty()) {
                const QJsonObject phys = locs.first().toObject()
                    .value(QStringLiteral("physicalLocation")).toObject();
                // ANTS-5084 — the path, decoded when the export encoded it.
                asf.file = sarifLocationPath(
                    phys.value(QStringLiteral("artifactLocation")).toObject());
                asf.line = phys.value(QStringLiteral("region")).toObject()
                               .value(QStringLiteral("startLine")).toInt(0);
            }

            const QJsonObject props = res.value(QStringLiteral("properties")).toObject();
            if (props.contains(QStringLiteral("confidence"))) {
                asf.confidence = props.value(QStringLiteral("confidence")).toInt(-1);
            }
            asf.highConfidence = props.value(
                QStringLiteral("highConfidence")).toBool(false);

            // Resolve severity via rule index, fall back to level map.
            const auto it = ruleSeverity.constFind(asf.ruleId);
            asf.severity = (it != ruleSeverity.constEnd())
                               ? it.value() : severityFromLevel(level);

            tallyAndPool(s, pool, floorOrd, std::move(asf));
        }
    }

    rankAndClamp(pool, topN);
    s.topFindings = std::move(pool);

    s.htmlPath = htmlReportFor(sarifPath);

    return s;
}

// ANTS-1459 — cppcheck native XML parser. Mirrors summariseSarif's
// AuditSummary output so last_audit_summary callers receive the same
// envelope shape regardless of which format the project ships.
//
// Format reference: cppcheck --xml --xml-version=2 emits a tree
//   <results version="2">
//     <cppcheck version="2.x"/>
//     <errors>
//       <error id="…" severity="…" msg="…" verbose="…">
//         <location file="…" line="…" column="…"/>
//       </error>
//     </errors>
//   </results>
// Only the <error> elements (and their first <location>) carry the
// finding payload we surface. CWE / inconclusive / hash attributes
// are ignored at v1 — they have no slot in AuditSummaryFinding.
std::optional<AuditSummary> summariseCppcheckXml(
    const QString &xmlPath,
    int topN,
    const QString &levelFloor) {
    QFile f(xmlPath);
    if (!f.open(QIODevice::ReadOnly)) return std::nullopt;

    AuditSummary s;
    s.sourcePath   = xmlPath;
    s.sourceFormat = QStringLiteral("cppcheck-xml");
    // ANTS-2123 — countSuppressed stays 0 here by construction: cppcheck's XML
    // carries no per-finding suppression metadata (inconclusive/--suppress are
    // applied tool-side and the finding is simply absent from the output), so
    // there is nothing to tally. Documented gap vs the SARIF/semgrep paths.

    const int floorOrd = levelOrdinal(levelFloor);
    QList<AuditSummaryFinding> pool;

    // QXmlStreamReader does not expand DTD entities by default,
    // so XXE / billion-laughs payloads pasted into a malicious
    // cppcheck-*.xml are not reachable here. No extra hardening
    // needed.
    QXmlStreamReader xml(&f);
    bool sawResults = false;
    while (!xml.atEnd() && !xml.hasError()) {
        const auto tt = xml.readNext();
        if (tt != QXmlStreamReader::StartElement) continue;
        const QStringView name = xml.name();
        if (name == QStringLiteral("results")) {
            sawResults = true;
            continue;
        }
        if (name != QStringLiteral("error")) continue;

        const QXmlStreamAttributes a = xml.attributes();
        const QString cppSev =
            a.value(QStringLiteral("severity")).toString();
        const QString id =
            a.value(QStringLiteral("id")).toString();
        const QString msg =
            a.value(QStringLiteral("msg")).toString();

        // Map cppcheck severity → SARIF-level + severity-tier string.
        QString sarifLevel;
        QString sevTier;
        if (cppSev == QLatin1String("error")) {
            sarifLevel = QStringLiteral("error");
            sevTier    = QStringLiteral("MAJOR");
        } else if (cppSev == QLatin1String("warning")) {
            sarifLevel = QStringLiteral("warning");
            sevTier    = QStringLiteral("MAJOR");
        } else if (cppSev == QLatin1String("information")) {
            sarifLevel = QStringLiteral("note");
            sevTier    = QStringLiteral("INFO");
        } else {  // style / performance / portability / unknown
            sarifLevel = QStringLiteral("note");
            sevTier    = QStringLiteral("MINOR");
        }

        // First nested <location> only (cppcheck can emit several;
        // v1 mirrors SARIF's locations[0] convention).
        QString locFile;
        int     locLine = 0;
        while (!xml.atEnd()) {
            const auto next = xml.readNext();
            if (next == QXmlStreamReader::EndElement &&
                xml.name() == QStringLiteral("error")) {
                break;
            }
            if (next == QXmlStreamReader::StartElement &&
                xml.name() == QStringLiteral("location") &&
                locFile.isEmpty()) {
                const auto la = xml.attributes();
                locFile = la.value(QStringLiteral("file")).toString();
                locLine = la.value(QStringLiteral("line")).toInt();
            }
        }

        // cppcheck XML has no confidence signal at v1; leave defaults.
        tallyAndPool(s, pool, floorOrd,
                     {.level = sarifLevel, .severity = sevTier, .ruleId = id,
                      .file = locFile, .line = locLine, .message = msg});
    }

    if (xml.hasError() || !sawResults) return std::nullopt;

    rankAndClamp(pool, topN);
    s.topFindings = std::move(pool);
    return s;
}

// ANTS-1494 — clang-tidy native text parser. Format:
//   path/to/file.cpp:42:5: warning: message text [check-name]
// Multi-line context (^^^ markers, fix-it hints) is ignored — only the
// finding header lines are surfaced.
std::optional<AuditSummary> summariseClangTidyText(
    const QString &textPath,
    int topN,
    const QString &levelFloor) {
    QFile f(textPath);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) return std::nullopt;

    AuditSummary s;
    s.sourcePath   = textPath;
    s.sourceFormat = QStringLiteral("clang-tidy-text");
    // ANTS-2123 — countSuppressed stays 0 here by construction: clang-tidy's
    // text output carries no per-finding suppression metadata (NOLINT-ignored
    // diagnostics are dropped tool-side before printing), so there is nothing
    // to tally. Documented gap vs the SARIF/semgrep paths.

    const int floorOrd = levelOrdinal(levelFloor);
    QList<AuditSummaryFinding> pool;

    // Pattern: <file>:<line>:<col>: <severity>: <message> [<rule>]
    // Rule suffix is optional — clang-tidy occasionally omits it for
    // notes attached to a parent diagnostic.
    static const QRegularExpression rx(QStringLiteral(
        "^([^:]+):(\\d+):(\\d+):\\s*"
        "(warning|error|note):\\s*"
        "(.*?)(?:\\s*\\[([^\\]]+)\\])?$"));

    QTextStream ts(&f);
    while (!ts.atEnd()) {
        const QString line = ts.readLine();
        const auto m = rx.match(line);
        if (!m.hasMatch()) continue;
        const QString file    = m.captured(1);
        const int     lineNo  = m.captured(2).toInt();
        const QString sev     = m.captured(4);
        const QString msg     = m.captured(5);
        const QString ruleId  = m.captured(6);  // may be empty

        // ANTS-6622 — no space filter: the "<N> warnings generated."
        // trailer has no `:<line>:<col>:` and never matches `rx`, and a
        // filter keyed on spaces dropped every finding in a spaced path.

        const QString &sarifLevel = sev;          // warning/error/note → SARIF 1:1
        const QString sevTier =
            (sev == QLatin1String("error") || sev == QLatin1String("warning"))
                ? QStringLiteral("MAJOR") : QStringLiteral("INFO");

        tallyAndPool(s, pool, floorOrd,
                     {.level = sarifLevel, .severity = sevTier, .ruleId = ruleId,
                      .file = file, .line = lineNo, .message = msg});
    }

    if (pool.isEmpty() && s.countError + s.countWarning + s.countNote == 0) {
        return std::nullopt;  // no parseable lines — likely wrong format
    }

    rankAndClamp(pool, topN);
    s.topFindings = std::move(pool);
    return s;
}

// ANTS-1494 — semgrep JSON output (`semgrep --json`).
std::optional<AuditSummary> summariseSemgrepJson(
    const QString &jsonPath,
    int topN,
    const QString &levelFloor) {
    QFile f(jsonPath);
    if (!f.open(QIODevice::ReadOnly)) return std::nullopt;
    // ANTS-7958 — the SARIF reader's cap; one byte past it refuses the file.
    const QByteArray raw = f.read(AuditCache::kMaxReportBytes + 1);
    f.close();
    if (raw.size() > AuditCache::kMaxReportBytes) return std::nullopt;

    QJsonParseError pe;
    const QJsonDocument doc = QJsonDocument::fromJson(raw, &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isObject())
        return std::nullopt;

    const QJsonArray results =
        doc.object().value(QStringLiteral("results")).toArray();

    // ANTS-2003 — a semgrep run that errored (e.g. a bad --config, a parse
    // failure on every file) emits a populated errors[] with an empty
    // results[]. Reporting that as a clean zero-finding run is a false
    // all-clear. Treat "errors present, no results" as a failed parse so the
    // caller surfaces it instead of "0 findings". A run with BOTH errors and
    // results is a partial success — keep the findings it did produce.
    const QJsonArray errors =
        doc.object().value(QStringLiteral("errors")).toArray();
    if (results.isEmpty() && !errors.isEmpty()) return std::nullopt;

    AuditSummary s;
    s.sourcePath   = jsonPath;
    s.sourceFormat = QStringLiteral("semgrep-json");

    const int floorOrd = levelOrdinal(levelFloor);
    QList<AuditSummaryFinding> pool;

    for (const QJsonValue &v : results) {
        const QJsonObject ro = v.toObject();
        const QString file   = ro.value(QStringLiteral("path")).toString();
        const int     lineNo = ro.value(QStringLiteral("start"))
                                  .toObject()
                                  .value(QStringLiteral("line")).toInt();
        const QString ruleId = ro.value(QStringLiteral("check_id")).toString();
        const QJsonObject extra =
            ro.value(QStringLiteral("extra")).toObject();
        const QString msg    = extra.value(QStringLiteral("message")).toString();
        const QString sevRaw = extra.value(QStringLiteral("severity"))
                                    .toString().toUpper();

        QString sarifLevel;
        QString sevTier;
        if (sevRaw == QLatin1String("ERROR")) {
            sarifLevel = QStringLiteral("error");
            sevTier    = QStringLiteral("MAJOR");
        } else if (sevRaw == QLatin1String("WARNING")) {
            sarifLevel = QStringLiteral("warning");
            sevTier    = QStringLiteral("MAJOR");
        } else {
            sarifLevel = QStringLiteral("note");
            sevTier    = QStringLiteral("INFO");
        }

        // ANTS-2123 — SARIF parity. semgrep marks a `# nosemgrep`-ignored
        // finding with extra.is_ignored=true. summariseSarif tallies
        // suppressions[] into countSuppressed (ANTS-1254 INV-3) as a PARALLEL
        // count that does not exclude the finding; mirror that here so
        // last_audit_summary reports an honest non-zero `suppressed` for a
        // semgrep run instead of always 0 (which contradicted the SARIF path
        // for the same logical run).
        if (extra.value(QStringLiteral("is_ignored")).toBool())
            ++s.countSuppressed;

        tallyAndPool(s, pool, floorOrd,
                     {.level = sarifLevel, .severity = sevTier, .ruleId = ruleId,
                      .file = file, .line = lineNo, .message = msg});
    }

    rankAndClamp(pool, topN);
    s.topFindings = std::move(pool);
    return s;
}

// ANTS-1111 — severity-tier shift on cross-tool corroboration.
void applyCorroborationShift(QList<Finding> &findings,
                             const QSet<QString> &noisyRules) {
    if (findings.isEmpty()) return;

    // Build (file:line) → set<checkId> coverage map.
    QHash<QString, QSet<QString>> coverage;
    coverage.reserve(findings.size());
    for (const Finding &f : findings) {
        if (f.file.isEmpty() || f.line <= 0) continue;
        const QString key = f.file + QChar(':') + QString::number(f.line);
        coverage[key].insert(f.checkId);
    }

    auto clamp = [](int v) {
        if (v < int(Severity::Info)) return int(Severity::Info);
        if (v > int(Severity::Blocker)) return int(Severity::Blocker);
        return v;
    };

    for (Finding &f : findings) {
        if (f.file.isEmpty() || f.line <= 0) continue;
        const QString key = f.file + QChar(':') + QString::number(f.line);
        const int distinct = coverage.value(key).size();
        int shift = 0;
        if (distinct >= 2) {
            shift = +1;
        } else if (distinct == 1 && noisyRules.contains(f.checkId)) {
            shift = -1;
        }
        if (shift != 0) {
            f.severity = static_cast<Severity>(
                clamp(int(f.severity) + shift));
        }
    }
}

// ANTS-5041 — see the header. One combined list, so a line two checks both
// flag counts as corroborated; the shifted severities go back in order.
void applyCorroborationShiftAcross(QList<CheckResult> &results,
                                   const QSet<QString> &noisyRules) {
    QList<Finding> all;
    for (const CheckResult &r : results) all += r.findings;
    applyCorroborationShift(all, noisyRules);
    qsizetype i = 0;
    for (CheckResult &r : results)
        for (Finding &f : r.findings) f.severity = all[i++].severity;
}

// ANTS-1111 — render a fold-in subsection block per
// roadmap-format.md § 3.8 + § 3.5.
QString templateRoadmapFoldInBlock(const QList<Finding> &actionable,
                                   const QList<int> &allocatedIds,
                                   const QString &dateIso,
                                   const QString &idPrefix) {
    if (actionable.isEmpty() || actionable.size() != allocatedIds.size()) {
        return {};
    }

    auto themeFromMessage = [](const QString &m) -> QString {
        // First sentence (up to '.') trimmed; cap at 80 chars.
        const int dot = m.indexOf('.');
        QString first = (dot > 0) ? m.left(dot) : m;
        first = first.trimmed();
        if (first.size() > 80) first = first.left(77) + QStringLiteral("...");
        return first;
    };

    QString out;
    out.reserve(256 + actionable.size() * 200);
    out += QStringLiteral("### 🔍 Audit fold-in (");
    out += dateIso;
    out += QStringLiteral(")\n\n");

    for (int i = 0; i < actionable.size(); ++i) {
        const Finding &f = actionable.at(i);
        QStringList body;
        if (!f.file.isEmpty() && f.line > 0)
            body << QStringLiteral("At `") + RoadmapFoldIn::mdCodeSpanText(f.file) + QChar(':')
                        + QString::number(f.line) + QStringLiteral("` (rule `")
                        + RoadmapFoldIn::mdCodeSpanText(f.checkId) + QStringLiteral("`).");
        else if (!f.checkId.isEmpty())
            body << QStringLiteral("Rule `") + RoadmapFoldIn::mdCodeSpanText(f.checkId)
                        + QStringLiteral("`.");
        out += RoadmapFoldIn::renderFoldInBullet(
            idPrefix, allocatedIds.at(i),
            {.headline = QStringLiteral("**")
                         + RoadmapFoldIn::escapeMdInline(
                               themeFromMessage(f.message))
                         + QStringLiteral(".**"),
             .body = body,
             .kind = QStringLiteral("fix"),
             .source = QStringLiteral("check-code-") + dateIso,
             .lanes = RoadmapFoldIn::laneFromPath(f.file)});
        if (i + 1 < actionable.size()) out += QChar('\n');
    }

    return out;
}

QJsonObject sarifArtifactLocation(const QString &file) {
    // Percent-encode everything but unreserved characters and '/', so a
    // space, '#' or '%' in a path cannot change which file the URI names.
    const QString encoded = QString::fromLatin1(QUrl::toPercentEncoding(file, "/"));
    if (QDir::isAbsolutePath(file))
        return QJsonObject{{QStringLiteral("uri"), QStringLiteral("file://") + encoded}};
    return QJsonObject{{QStringLiteral("uri"), encoded},
                       {QStringLiteral("uriBaseId"), QStringLiteral("%SRCROOT%")}};
}

QString sarifSrcRootUri(const QString &projectPath) {
    QString uri = QStringLiteral("file://")
        + QString::fromLatin1(QUrl::toPercentEncoding(projectPath, "/"));
    if (!uri.endsWith(QLatin1Char('/'))) uri += QLatin1Char('/');
    return uri;
}

QString sarifLocationPath(const QJsonObject &artifactLocation) {
    QString uri = artifactLocation.value(QStringLiteral("uri")).toString();
    if (uri.startsWith(QLatin1String("file://")))
        return QUrl::fromPercentEncoding(uri.mid(7).toUtf8());
    if (artifactLocation.value(QStringLiteral("uriBaseId")).toString()
            == QLatin1String("%SRCROOT%"))
        return QUrl::fromPercentEncoding(uri.toUtf8());
    return uri;   // unmarked: a raw path, as the headless runner writes
}

// ANTS-1576 — capture best-effort VCS state for SARIF writers. Forks
// up to three short git subprocesses (rev-parse, symbolic-ref,
// remote.origin.url) through AuditScope::runGit's time budget. Returns an
// empty array when rev-parse fails — callers omit the SARIF
// run.versionControlProvenance block in that case rather than
// emit a half-populated record.
QJsonArray buildVcsProvenanceBlock(const QString &rootCanonical) {
    if (rootCanonical.isEmpty()) return {};

    auto runShort = [&](const QStringList &argv) {
        return AuditScope::runGit(rootCanonical, argv);
    };

    const QString head = runShort({QStringLiteral("rev-parse"),
                                   QStringLiteral("HEAD")});
    if (head.isEmpty()) return {};

    const QString branch = runShort({QStringLiteral("symbolic-ref"),
                                     QStringLiteral("--short"),
                                     QStringLiteral("HEAD")});
    QString remote = runShort({QStringLiteral("config"),
                               QStringLiteral("--get"),
                               QStringLiteral("remote.origin.url")});
    if (remote.isEmpty()) {
        remote = QStringLiteral("file://") + rootCanonical;
    }
    // ANTS-4448 — the remote is written verbatim into SARIF, which is the
    // artifact people attach to a ticket, and read back out of it by
    // last_audit_summary. A credentialled remote is an ordinary form, so
    // strip the userinfo; the repository is still identified without it.
    remote = SecretRedact::stripUrlCredentials(remote);

    QJsonObject vcs;
    vcs[QStringLiteral("repositoryUri")] = remote;
    vcs[QStringLiteral("revisionId")]    = head;
    if (!branch.isEmpty()) vcs[QStringLiteral("branch")] = branch;

    QJsonArray arr;
    arr.append(vcs);
    return arr;
}

}  // namespace AuditEngine
