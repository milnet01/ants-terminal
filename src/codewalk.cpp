// The source files a code-reading verb looks at (ANTS-5785, 5786, 5787).

#include "codewalk.h"
#include "mcprefusal.h"

#include "codebaseindex.h"
#include "pathvalidation.h"
#include "projectsettings.h"

#include <QDir>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSet>

#include <algorithm>

namespace CodeWalk {

namespace {

// isNoiseDir already names every directory starting with ".".
void walkInto(const QDir &root, const QString &dir, const KeepFile &keep, int limit,  // NOLINT(misc-no-recursion): directory depth; symlinks are not followed
              QStringList &out) {
    const QFileInfoList entries = QDir(dir).entryInfoList(
        QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks,
        QDir::Name);
    for (const QFileInfo &fi : entries) {
        if (limit >= 0 && out.size() >= limit) return;
        if (fi.isDir()) {
            if (!ProjectSettings::isNoiseDir(fi.fileName()))
                walkInto(root, fi.absoluteFilePath(), keep, limit, out);
            continue;
        }
        const QString rel = root.relativeFilePath(fi.absoluteFilePath());
        if (keep(fi, rel)) out.append(rel);
    }
}

} // namespace

QStringList walkTree(const QString &rootCanonical, const QString &dir, const KeepFile &keep,
                     int limit) {
    QStringList out;
    const QString start = QDir::cleanPath(QDir(rootCanonical).absoluteFilePath(dir));
    if (QFileInfo(start).isDir())
        walkInto(QDir(rootCanonical), start, keep, limit, out);
    return out;
}

// ANTS-4096 — a generated source file is not review material: a lane briefed
// from one reviews a compiler's output. The prefix-only test this replaces
// (`moc_`/`ui_`/`qrc_`) missed every SUFFIX-shaped generator, which is how a
// shaders/ directory partitioned into 22 `*.spv.h` byte-array headers and none
// of the 19 hand-written GLSL sources beside them.
//
// The one file-name list (ANTS-4120): find_sources, the review engine and
// AuditDialog::isGeneratedOrAuditArtifact call it. AuditDialog adds audit-artifact
// rules (`.audit_cache/`, `audit_fixtures/`) on top, which mean nothing for
// a review partition, so they stay there.
bool isGeneratedSource(const QString &fileName) {
    static const QStringList kPrefixes = {
        QStringLiteral("moc_"), QStringLiteral("ui_"), QStringLiteral("qrc_"),
    };
    for (const QString &p : kPrefixes)
        if (fileName.startsWith(p)) return true;

    // Suffix-shaped generators: shader byte arrays (glslc/spirv `-mfs`),
    // protobuf/gRPC, flex/bison, minified web files, and the `*_generated.<ext>` convention.
    static const QStringList kSuffixes = {
        QStringLiteral(".spv.h"),  QStringLiteral(".spv.hpp"),
        QStringLiteral(".pb.h"),   QStringLiteral(".pb.cc"),
        QStringLiteral(".yy.cc"),  QStringLiteral(".tab.cc"),
        QStringLiteral(".ttf.h"),  QStringLiteral(".moc"),
        QStringLiteral(".min.js"), QStringLiteral(".min.css"),
    };
    for (const QString &s : kSuffixes)
        if (fileName.endsWith(s, Qt::CaseInsensitive)) return true;

    static const QRegularExpression reGenerated(
        QStringLiteral(R"(_generated\.[A-Za-z0-9]+$)"),
        QRegularExpression::CaseInsensitiveOption);
    return reGenerated.match(fileName).hasMatch();
}

bool isTestPath(const QString &relPath, const QStringList &testRoots) {
    for (const QString &t : testRoots) {
        const QString root = QDir::cleanPath(t);
        if (root == QLatin1String(".")) continue;
        if (relPath == root || relPath.startsWith(root + QLatin1Char('/')))
            return true;
    }
    const QStringList parts = relPath.split(QLatin1Char('/'));
    for (int i = 0; i + 1 < parts.size(); ++i) {
        const QString &p = parts.at(i);
        if (p == QLatin1String("tests") || p == QLatin1String("test")
            || p == QLatin1String("__tests__") || p == QLatin1String("spec"))
            return true;
    }
    static const QRegularExpression reTestName(QStringLiteral(
        R"(^test_|_tests?\.[^.]+$|\.(test|spec)\.[^.]+$)"));
    return reTestName.match(parts.last()).hasMatch();
}

Result collect(const QString &rootCanonical, const QJsonArray &paths,
               const Options &opts, const QString &verb) {
    Result r;
    const QDir root(rootCanonical);
    const ProjectSettings::Settings settings = ProjectSettings::load(rootCanonical);

    QStringList requested;
    for (const QJsonValue v : paths) {
        if (!v.isString()) {
            r.refusal = mcp::refusal(QStringLiteral("bad_args"),
                                QStringLiteral("%1: \"paths\" entries must be strings")
                                    .arg(verb));
            return r;
        }
        requested.append(v.toString());
    }
    if (requested.isEmpty()) {
        requested = settings.sourceRoots.value_or(QStringList());
        if (requested.isEmpty())
            requested.append(root.exists(QStringLiteral("src")) ? QStringLiteral("src")
                                                                 : QStringLiteral("."));
    }

    QStringList named;   // files asked for by name: kept as asked
    QStringList walked;  // files found under a directory: filtered below
    QSet<QString> seenWalked;
    for (const QString &raw : requested) {
        const PathValidation::Check check =
            PathValidation::validatePath(raw, rootCanonical, verb, QStringLiteral("paths"));
        if (check.bad) {
            r.refusal = check.err;
            return r;
        }
        const QFileInfo fi(check.resolved);
        if (check.resolved.isEmpty() || !fi.exists()) {
            r.refusal = mcp::refusal(QStringLiteral("bad_path"),
                                QStringLiteral("%1: \"paths\" entry \"%2\" does not exist")
                                    .arg(verb, raw));
            return r;
        }
        if (fi.isFile())
            named.append(root.relativeFilePath(fi.canonicalFilePath()));
        else if (walked.size() <= kMaxFiles)
            // Up to kMaxFiles + 1, so a cut walk can be told from a full one. A
            // file already walked is not kept again, so overlapping `paths`
            // (`src`, `src/x`) count it once.
            walked += walkTree(rootCanonical, fi.canonicalFilePath(),
                [&](const QFileInfo &f, const QString &rel) {
                    if (seenWalked.contains(rel)
                        || !(CodebaseIndex::isIndexableFile(f)
                             || (opts.includeStyles && isStyleSheet(f.fileName()))))
                        return false;
                    seenWalked.insert(rel);
                    return true;
                }, kMaxFiles + 1 - int(walked.size()));
    }

    // A walk that stopped at kMaxFiles + 1 left files unseen. The cap below
    // only sees what survived the filters, so a cut walk whose tests or
    // generated files were then dropped would read as complete.
    if (walked.size() > kMaxFiles) r.truncated = true;

    const QSet<QString> ignored = ProjectSettings::gitIgnoredPaths(rootCanonical, walked);
    const QStringList testRoots = settings.testRoots.value_or(QStringList());
    QSet<QString> kept(named.cbegin(), named.cend());
    for (const QString &rel : std::as_const(walked)) {
        if (ignored.contains(rel)) continue;
        if (!opts.includeGenerated && isGeneratedSource(QFileInfo(rel).fileName())) {
            ++r.skippedGenerated;
            continue;
        }
        if (!opts.includeTests && isTestPath(rel, testRoots)) {
            ++r.skippedTests;
            continue;
        }
        kept.insert(rel);
    }

    if (!opts.exclude.isEmpty())
        r.skippedExcluded = int(kept.removeIf([&](const QString &rel) {
            return ProjectSettings::isGeneratedPath(rel, opts.exclude);
        }));

    QStringList rels(kept.cbegin(), kept.cend());
    std::sort(rels.begin(), rels.end());
    if (rels.size() > kMaxFiles) {
        rels = rels.mid(0, kMaxFiles);
        r.truncated = true;
    }
    for (const QString &rel : std::as_const(rels)) {
        const QString abs = root.absoluteFilePath(rel);
        if (QFileInfo(abs).size() > kMaxFileBytes) {
            ++r.skippedTooLarge;
            continue;
        }
        r.files.append(abs);
    }
    return r;
}

bool isStyleSheet(const QString &fileName) {
    static const QSet<QString> k = {QStringLiteral("css"), QStringLiteral("scss"),
                                    QStringLiteral("less")};
    return k.contains(QFileInfo(fileName).suffix().toLower());
}

bool isMarkupPage(const QString &fileName) {
    static const QSet<QString> k = {QStringLiteral("html"), QStringLiteral("htm"),
                                    QStringLiteral("xhtml"), QStringLiteral("jinja"),
                                    QStringLiteral("jinja2"), QStringLiteral("vue"),
                                    QStringLiteral("svelte")};
    return k.contains(QFileInfo(fileName).suffix().toLower());
}

Result collectFromArgs(const QString &rootCanonical, const QJsonObject &args,
                       const QString &verb, bool includeStyles) {
    Options opts;
    opts.includeStyles = includeStyles;
    Result bad;
    bad.refusal = mcp::stringList(args, verb, QStringLiteral("exclude"), &opts.exclude);
    if (!bad.refusal.isEmpty()) return bad;
    opts.includeTests = args.value(QStringLiteral("include_tests")).toBool(false);
    opts.includeGenerated =
        args.value(QStringLiteral("include_generated")).toBool(false);
    return collect(rootCanonical, args.value(QStringLiteral("paths")).toArray(),
                   opts, verb);
}

QJsonObject scannedSummary(const Result &r) {
    QJsonObject s;
    s[QStringLiteral("files")] = int(r.files.size());
    s[QStringLiteral("skipped_tests")] = r.skippedTests;
    s[QStringLiteral("skipped_generated")] = r.skippedGenerated;
    s[QStringLiteral("skipped_too_large")] = r.skippedTooLarge;
    s[QStringLiteral("skipped_excluded")] = r.skippedExcluded;
    s[QStringLiteral("truncated")] = r.truncated;
    return s;
}

} // namespace CodeWalk
