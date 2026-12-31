// ANTS-3833 TU 9/31 — Docs and project layout verbs.
#include "remotecontrol.h"
#include "remotecontrol_internal.h"
#include "auditproject.h"        // ANTS-7977 — project_settings op:detect
#include "codebaseindex.h"
#include "docsindex.h"
#include "fileturn.h"            // ANTS-8106
#include "jsonpresentkeys.h"
#include "speclint.h"            // ANTS-3662 — spec_lint verb
#include "gitwrap.h"             // ANTS-5537 — spec_lint diff scope
#include "specconformance.h"     // ANTS-4108 — spec_conformance verb
#include "mcprefusal.h"
#include "pathvalidation.h"
#include "projectsettings.h"    // ANTS-2160 — .ants/project.json overrides
#include "falseposledger.h"
#include "resolvedroot.h"
#include "secureio.h"
#include "versioncheck.h"     // ANTS-5510
#include "dependencyinventory.h"   // ANTS-5515
#include "featurecoverage.h"       // ANTS-7183 — loadAllowlist
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QRegularExpression>
#include <QSet>
#include <QSaveFile>
#include <QCryptographicHash>
#include <QDirIterator>

#include <limits>
#include <optional>

using namespace rcdetail;  // ANTS-3833

// ANTS-2139 — docs_index: serve a pre-computed project documentation map.
// caller_cwd Required. A `doc_path` selector routes through PathValidation
// (bad_path on escape, incl. an in-root symlink resolving outside root). The
// disk cache + lazy refresh live in DocsIndex::serve.
QJsonDocument RemoteControl::cmdDocsIndex(const QJsonObject &req) {
    const QString rootCanonical = resolveRootOrGlobal(m_roots, req);
    if (rootCanonical.isEmpty()) {
        QJsonObject o;
        o["ok"]    = false;
        o["error"] = QStringLiteral("docs_index: no focused project");
        o["code"]  = QStringLiteral("bad_path");
        return QJsonDocument(o);
    }

    DocsIndex::QueryParams params;
    params.topic = req.value(QStringLiteral("topic")).toString();
    params.id    = req.value(QStringLiteral("id")).toString();

    const QString rawDocPath = req.value(QStringLiteral("doc_path")).toString();
    if (!rawDocPath.isEmpty()) {
        const auto check = PathValidation::validatePath(
            rawDocPath, rootCanonical,
            QStringLiteral("docs_index"), QStringLiteral("doc_path"));
        if (check.bad) return QJsonDocument(check.err);
        // Project-relative form for the index lookup (empty .resolved = a
        // not-yet-existing in-root path, still a valid soft-miss query).
        QString rel = check.resolved.isEmpty() ? rawDocPath : check.resolved;
        if (rel.startsWith(rootCanonical))
            rel = rel.mid(rootCanonical.size()).startsWith(QLatin1Char('/'))
                      ? rel.mid(rootCanonical.size() + 1)
                      : rel.mid(rootCanonical.size());
        params.docPath = std::move(rel);
    }

    return QJsonDocument(
        DocsIndex::serve(rootCanonical, QDateTime::currentMSecsSinceEpoch(),
                         params));
}

// ANTS-3737 — a content fingerprint of the doc set a run actually checked,
// folded into the envelope so the CENTRAL ETag becomes content-sensitive.
//
// The ETag is a sha256 of the response body (ClaudeIntegration::etagFor). For
// most verbs that is content-sensitive because the content IS the body —
// cmdFeedbackQuery says exactly that of its own delta. The three doc verbs are
// the exception: they report FINDINGS, not content. Edit three specs without
// changing a finding and the body is byte-identical, so `etag_match` answers
// 304 "unchanged" and the caller skips the re-check. That is the worst moment
// for a false 304 — the reason to re-run after a fix batch is to catch a NEW
// finding the fix introduced, and zero-findings is the COMMON state, so two
// different document states collide precisely where it matters. Fin Break
// feedback, 2026-07-30 (observed: same etag 77ce38c85a1b9ab4 across a
// substantive three-file edit, while spec_query saw the new mtime/size).
//
// (relpath, size, mtime_ms) per checked file. The run just read every one of
// them, so the stat is cheap. mtime granularity errs conservative: a touch
// with no content change busts the cache (one wasted re-run) rather than
// hiding a real change — the safe direction.
QString RemoteControl::docSetDigest(const QString &rootCanonical,
                                    const QStringList &checkedDocs) {
    QCryptographicHash h(QCryptographicHash::Sha256);
    for (const QString &rel : checkedDocs) {
        const QFileInfo fi(QDir(rootCanonical).filePath(rel));
        h.addData(rel.toUtf8());
        h.addData(QByteArray::number(static_cast<qint64>(fi.size())));
        h.addData(QByteArray::number(fi.lastModified().toMSecsSinceEpoch()));
    }
    return QString::fromUtf8(h.result().toHex().left(16));
}

// ANTS-5554 — a checker that scanned nothing because the path names nothing
// must not answer ok:true: a push gate would read a typo as a clean run.
static QJsonObject docPathNotFound(const QString &verb, const QString &rawPath) {
    QJsonObject o;
    o[QStringLiteral("ok")]    = false;
    o[QStringLiteral("code")]  = QStringLiteral("not_found");
    o[QStringLiteral("error")] =
        QStringLiteral("%1: \"%2\" does not exist").arg(verb, rawPath);
    return o;
}

// The opening the doc verbs share: no project refuses bad_path, and a `path`
// is validated before any walk, so a root-escape refuses bad_path (INV-10)
// and a path naming nothing refuses not_found. Null when the verb may go on.
static QJsonDocument docVerbRefusal(const QString &verb, const QString &rootCanonical,
                                    const QString &rawPath) {
    if (rootCanonical.isEmpty())
        return QJsonDocument(mcp::refusal(QStringLiteral("bad_path"),
                                          verb + QStringLiteral(": no focused project")));
    if (rawPath.isEmpty()) return {};
    const auto check = PathValidation::validatePath(rawPath, rootCanonical, verb,
                                                    QStringLiteral("path"));
    if (check.bad) return QJsonDocument(check.err);
    if (check.resolved.isEmpty()) return QJsonDocument(docPathNotFound(verb, rawPath));
    return {};
}

// The project's docs_dir override, else `docs`.
static QString docsDirOf(const QString &rootCanonical) {
    return ProjectSettings::load(rootCanonical).docsDir.value_or(QStringLiteral("docs"));
}

// A doc walk's documents, cut to the per-run document cap.
static QStringList docVerbWalk(QStringList relDocs) {
    const DocIntegrity::Options walk;  // shared caps: the doc walks cost the same
    if (relDocs.size() > walk.maxDocsPerRun)
        relDocs = relDocs.mid(0, walk.maxDocsPerRun);
    return relDocs;
}

// A walked document's text; nullopt when it is over `maxDocBytes` or cannot
// be opened, which leaves it silently out of the run (INV-15).
static std::optional<QString> docVerbRead(const QString &rootCanonical,
                                          const QString &rel, qint64 maxDocBytes) {
    QFile f(QDir(rootCanonical).filePath(rel));
    if (f.size() > maxDocBytes) return std::nullopt;
    if (!f.open(QIODevice::ReadOnly)) return std::nullopt;
    return QString::fromUtf8(f.readAll());
}

// ANTS-3601 — doc_integrity: deterministic dead-anchor / broken-link / TOC
// checks over a project-relative doc set. caller_cwd Required (the dispatcher
// enforces caller_cwd_required before this runs). Optional `path` (a single
// doc or a dir, default the docs_dir override else `docs/`) routes through
// PathValidation; an optional `kinds` filter narrows findings + counts; the
// ETag-304 short-circuit is applied centrally (isEtagSupportedTool). Findings
// come from DocIntegrity::check (docintegrity.cpp). See docs/specs/ANTS-3601-deterministic-doc-integrity-check.md.
// ANTS-7298, ANTS-7810 — `exclude`: path globs (`*` crosses `/`) a doc
// verb's walk leaves out. Malformed, it refuses: ignored, the run would be
// unfiltered and still read as an answer. Fills only excludedPathGlobs.
static std::optional<QJsonDocument> docExcludeArg(const QJsonObject &req, const QString &verb,
                                                  DocDedup::Options *exclude) {
    const QJsonValue arg = req.value(QStringLiteral("exclude"));
    if (arg.isUndefined()) return std::nullopt;
    bool good = arg.isArray();
    for (const QJsonValue &v : arg.toArray()) {
        good = good && v.isString() && !v.toString().trimmed().isEmpty();
        exclude->excludedPathGlobs << v.toString().trimmed();
    }
    if (good) return std::nullopt;
    return QJsonDocument(mcp::refusal(QStringLiteral("bad_args"),
        QStringLiteral("%1: exclude must be an array of non-blank path globs").arg(verb)));
}

// ANTS-6757, ANTS-7867 — `kinds`: the finding kinds a reply lists. Malformed, it
// refuses: ignored, the reply would be the one the caller asked not to get.
static std::optional<QJsonDocument> docKindsArg(const QJsonObject &req, const QString &verb,
                                                QStringList *kinds) {
    const QJsonValue arg = req.value(QStringLiteral("kinds"));
    if (arg.isUndefined()) return std::nullopt;
    bool good = arg.isArray();
    for (const auto elems = arg.toArray(); const QJsonValue &v : elems) {
        good = good && v.isString() && !v.toString().trimmed().isEmpty();
        *kinds << v.toString().trimmed();
    }
    if (good) return std::nullopt;
    return QJsonDocument(mcp::refusal(QStringLiteral("bad_args"),
        QStringLiteral("%1: kinds must be an array of finding kinds").arg(verb)));
}

static QList<DocFinding::Finding> findingsOfKinds(QList<DocFinding::Finding> findings,
                                                  const QStringList &kinds) {
    if (!kinds.isEmpty())
        findings.removeIf([&](const DocFinding::Finding &f) { return !kinds.contains(f.kind); });
    return findings;
}

// A pair is a near_duplicate finding's other end, so the two go together.
static bool wantsPairs(const QStringList &kinds) {
    return kinds.isEmpty() || kinds.contains(QStringLiteral("near_duplicate"));
}

// ANTS-7921 — several specs with no required section are usually older than the
// format. Names the mark that exempts one, or is empty when there are few.
static QString missingSectionHint(const QList<DocFinding::Finding> &findings) {
    constexpr int kManyDocs = 5;
    QSet<QString> docs;
    for (const DocFinding::Finding &f : findings)
        if (f.kind == QLatin1String("missing_section")) docs.insert(f.file);
    if (docs.size() < kManyDocs) return {};
    return QStringLiteral(
        "%1 documents lack required sections. In one written before the format, put "
        "<!-- spec-lint: no-required-sections --> on a line of its own: its sections "
        "are then not checked.").arg(docs.size());
}

QJsonDocument RemoteControl::cmdDocIntegrity(const QJsonObject &req) {
    // ANTS-3719 — `~global` / `~claude-config` routes to ~/.claude, the same
    // sentinel workspace_search and file_outline already take (ANTS-1390).
    // Without it this verb could not reach the only corpus the ungranted_tool
    // check serves: a skill tree is not an Ants project and has no root a
    // per-call path would validate against, which is exactly why ANTS-3719 was
    // filed CONSIDERED until ANTS-3713 settled the second-allowed-root posture.
    // Re-rooting rather than widening keeps INV-6/INV-10 intact — every path
    // is still validated, against ~/.claude instead of the project.
    const QString rootCanonical = resolveRootOrGlobal(m_roots, req);
    const QString rawPath = req.value(QStringLiteral("path")).toString();
    if (QJsonDocument r = docVerbRefusal(QStringLiteral("doc_integrity"), rootCanonical,
                                         rawPath);
        !r.isNull())
        return r;
    // ANTS-4106 — `paths:[…]`, the multi-file form file_outline already has.
    // /apply-fixes step 5 says to pass the files a run edited, precisely to
    // avoid a whole-tree walk; a real pass edits a handful spread across the
    // tree (CLAUDE.md + CHANGELOG.md + ROADMAP.md at the root, two under
    // docs/) and no single `path` covers that set, so the full walk was what
    // happened — 28 documents checked when 5 were edited, and a pre-existing
    // finding in an untouched file read as one this pass caused. Wins over
    // `path` when both are sent (file_outline's rule). docs_digest and the
    // ETag need no change: they already key off the walked set, which is now
    // the union.
    QStringList rawPaths;
    const QJsonArray pathsArr = req.value(QStringLiteral("paths")).toArray();
    for (const QJsonValue &v : pathsArr) {
        const QString p = v.toString().trimmed();
        if (!p.isEmpty()) rawPaths << p;
    }
    for (const QString &p : std::as_const(rawPaths)) {
        const auto check = PathValidation::validatePath(
            p, rootCanonical, QStringLiteral("doc_integrity"),
            QStringLiteral("paths"));
        if (check.bad) return QJsonDocument(check.err);
        if (check.resolved.isEmpty())
            return QJsonDocument(docPathNotFound(QStringLiteral("doc_integrity"), p));
    }

    DocDedup::Options exclude;  // only its excludedPathGlobs is read
    if (auto r = docExcludeArg(req, QStringLiteral("doc_integrity"), &exclude)) return *r;

    const QString docsDir = docsDirOf(rootCanonical);
    bool walkCut = false;
    QStringList relDocs = docVerbWalk(
        rawPaths.isEmpty()
            ? docIntegrityEnumerate(rootCanonical, rawPath, docsDir, &walkCut)
            : docIntegrityEnumerateMany(rootCanonical, rawPaths, docsDir,
                                        &walkCut));
    const qsizetype walked = relDocs.size();
    relDocs.removeIf([&](const QString &rel) { return DocDedup::isExcludedPath(rel, exclude); });

    DocIntegrity::Options opts;
    opts.resolveOutOfScopeAnchors = true;   // ANTS-7810

    QStringList checked;
    DocIntegrity::Suppressed suppressed;   // ANTS-4641 / ANTS-4642
    const QList<DocIntegrity::Finding> findings =
        DocIntegrity::check(rootCanonical, relDocs, opts, &checked, &suppressed);

    QSet<QString> kindFilter;
    for (const auto elems = req.value(QStringLiteral("kinds")).toArray(); const auto &v : elems)
        kindFilter.insert(v.toString());

    // etag injected centrally (isEtagSupportedTool) — over THIS envelope, so
    // docs_digest is what makes it content-sensitive (ANTS-3737).
    QJsonObject out = docIntegrityBuildResponse(findings, kindFilter, checked);
    // ANTS-4641 / ANTS-4642 — say what the run deliberately did NOT report.
    // Both keys ship unconditionally, empty included: a checker that suppresses
    // silently cannot be told from one that never looked, which is the whole
    // reason these two classes were worth fixing rather than muting.
    QJsonObject headingSup;
    for (auto it = suppressed.headingNumbers.constBegin();
         it != suppressed.headingNumbers.constEnd(); ++it) {
        QJsonArray nums;
        for (int n : it.value()) nums.append(n);
        headingSup[it.key()] = nums;
    }
    out[QStringLiteral("heading_sequence_suppressed")] = headingSup;
    out[QStringLiteral("broken_link_suppressed")]      = suppressed.quotedLinks;
    out[QStringLiteral("docs_digest")] = docSetDigest(rootCanonical, checked);
    // ANTS-5623 — a cut walk may have missed a document; say so.
    if (walkCut) out[QStringLiteral("walk_truncated")] = true;
    if (req.contains(QStringLiteral("exclude")))
        out[QStringLiteral("excluded")] = int(walked - relDocs.size());
    return QJsonDocument(out);
}

// ANTS-6948 — the bounded markdown walk doc_integrity and doc_citations share:
// every .md under `dirAbs`, as absolute paths in walk order. Each caller passes
// its own caps. Sets *truncated (never clears it) when a cap stops the walk.
//
// ANTS-5098 / ANTS-5623 — no name filter: with "*.md" the iterator stepped
// through every other entry unseen, so nothing bounded the walk. Every entry
// visited, file or directory, counts against `maxEntries`.
//
// Dot-directories are left out by the FILTER: omitting QDir::Hidden stops the
// iterator descending into .git, .venv, .ants and the rest. Adding QDir::Hidden
// would re-open that recursion; the ANTS-4728 test holds it shut.
//
// ANTS-6449 — a symlinked doc is kept only if it lands inside the root.
// ANTS-7119 — so is the walk's start: a `dirAbs` reached through a symlinked
// folder that leaves the root yields nothing. Symlinked folders below the
// start are not descended (no FollowSymlinks), so this one check covers them.
static QStringList boundedMdWalk(const QString &rootCanonical,
                                 const QString &dirAbs, int maxEntries,
                                 int maxDocs, bool *truncated) {
    QStringList out;
    if (!PathValidation::isInsideProject(rootCanonical, dirAbs)) return out;
    QDirIterator it(dirAbs, QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot,
                    QDirIterator::Subdirectories);
    int visited = 0;
    while (it.hasNext()) {
        if (visited >= maxEntries || out.size() >= maxDocs) {
            if (truncated) *truncated = true;
            break;
        }
        const QString path = it.next();
        ++visited;
        if (!it.fileInfo().isFile() ||
            !path.endsWith(QLatin1String(".md"), Qt::CaseInsensitive))
            continue;
        if (it.fileInfo().isSymLink() &&
            !PathValidation::isInsideProject(rootCanonical, path))
            continue;
        out << path;
    }
    return out;
}

// ANTS-3601 — pure: a validated `rawPath` → sorted project-relative doc set.
// Despite the name, this is the one document walk every docs verb shares:
// doc_integrity, doc_symbols, spec_lint (and specLintSiblingInvNumbers),
// doc_dedup and doc_lint. A change here changes all of them; so does a change
// to the DocIntegrity::Options caps those verbs read as `walk`.
QStringList RemoteControl::docIntegrityEnumerate(const QString &rootCanonical,
                                                 const QString &rawPath,
                                                 const QString &docsDirDefault,
                                                 bool *truncated,
                                                 int maxEntries) {
    if (truncated) *truncated = false;
    const QDir rootDir(rootCanonical);
    const auto collectMd = [&](const QString &dirAbs) {
        QStringList out;
        for (const QString &path : boundedMdWalk(rootCanonical, dirAbs, maxEntries,
                                                 kDocWalkMaxDocs, truncated))
            out << rootDir.relativeFilePath(path);
        out.sort();
        return out;
    };
    if (rawPath.isEmpty())  // default → the docs_dir override else docs/
        return collectMd(QDir::cleanPath(rootDir.filePath(docsDirDefault)));
    const QString abs = QDir::cleanPath(rootDir.filePath(rawPath));
    const QFileInfo fi(abs);
    if (fi.isDir())  return collectMd(abs);           // dir → recursive *.md
    // file → one doc, unless it resolves outside the root (ANTS-6984: this
    // branch checks for itself instead of trusting the caller's path check).
    if (fi.isFile())
        return PathValidation::isInsideProject(rootCanonical, abs)
            ? QStringList{rootDir.relativeFilePath(abs)} : QStringList{};
    return {};  // non-existent in-root path; the verbs refuse it first (ANTS-5554)
}

// ANTS-4106 — pure: several validated paths → their de-duplicated, sorted
// union. Overlapping entries (a dir and a file inside it) collapse to one
// doc, so a caller listing everything a fix pass touched cannot double-count
// a document into two findings.
QStringList RemoteControl::docIntegrityEnumerateMany(
    const QString &rootCanonical, const QStringList &rawPaths,
    const QString &docsDirDefault, bool *truncated) {
    if (truncated) *truncated = false;
    QSet<QString> seen;
    QStringList out;
    for (const QString &p : rawPaths) {
        bool cut = false;
        const QStringList part =
            docIntegrityEnumerate(rootCanonical, p, docsDirDefault, &cut);
        if (cut && truncated) *truncated = true;
        for (const QString &d : part)
            if (!seen.contains(d)) { seen.insert(d); out << d; }
    }
    out.sort();
    return out;
}

// ANTS-3601 — pure: DocIntegrity findings → the response object, filtered by
// `kinds` (empty = all). Both findings[] and counts{} narrow together (INV-18).
QJsonObject RemoteControl::docIntegrityBuildResponse(
    const QList<DocIntegrity::Finding> &findings, const QSet<QString> &kinds,
    const QStringList &checkedDocs) {
    const auto wanted = [&](const QString &k) {
        return kinds.isEmpty() || kinds.contains(k);
    };

    // Every wanted kind has a count, zero included.
    QJsonObject counts;
    for (DocIntegrity::Kind k : DocIntegrity::allKinds())
        if (wanted(DocIntegrity::kindName(k)))
            counts[DocIntegrity::kindName(k)] = 0;
    QJsonArray findingsArr;
    for (const DocIntegrity::Finding &f : findings) {
        const QString ks = DocIntegrity::kindName(f.kind);
        if (!wanted(ks)) continue;
        QJsonObject fo;
        fo[QStringLiteral("kind")]    = ks;
        fo[QStringLiteral("file")]    = f.file;
        fo[QStringLiteral("line")]    = f.line;
        fo[QStringLiteral("message")] = f.message;
        findingsArr.append(fo);
        counts[ks] = counts.value(ks).toInt() + 1;
    }

    QJsonObject o;
    o[QStringLiteral("ok")]           = true;
    o[QStringLiteral("findings")]     = findingsArr;
    o[QStringLiteral("counts")]       = counts;
    o[QStringLiteral("checked_docs")] = QJsonArray::fromStringList(checkedDocs);
    return o;
}

// ANTS-3661 — the refusal-code half of DocSymbols' `excludedNames`. Parsed from
// the project's own `docs/standards/mcp-error-codes.md` (CLAUDE.md names it the
// canonical taxonomy) rather than hardcoded, so a project that adds a code does
// not acquire a permanent false candidate. A project without that standard
// contributes nothing here — which is correct: it has no such vocabulary.
//
// Backticked snake_case runs only. That shape is what a refusal code is, and
// widening it would start excluding real symbols from a file this verb has no
// business trusting that far.
static QSet<QString> docSymbolsRefusalCodes(const QString &rootCanonical) {
    QSet<QString> out;
    QFile f(QDir(rootCanonical).filePath(
        QStringLiteral("docs/standards/mcp-error-codes.md")));
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) return out;
    static const QRegularExpression re(QStringLiteral("`([a-z][a-z0-9]*(?:_[a-z0-9]+)+)`"));
    const QString text = QString::fromUtf8(f.readAll());
    auto it = re.globalMatch(text);
    while (it.hasNext()) out.insert(it.next().captured(1));
    return out;
}

// DocSymbols' whole `excludedNames`: the refusal codes, plus every MCP verb
// name when the vocabulary provider is installed (ANTS-3688), plus (ANTS-7183)
// the names the project lists in .ants_doc_drift_allow.txt: ones its documents
// mention on purpose and its code never defines, such as X11 atoms.
static QSet<QString> docSymbolsExcludedNames(
    const QString &rootCanonical, const std::function<QStringList()> &verbVocabulary) {
    QSet<QString> names = docSymbolsRefusalCodes(rootCanonical);
    names.unite(FeatureCoverage::loadAllowlist(rootCanonical));
    if (verbVocabulary)
        for (const QString &n : verbVocabulary()) names.insert(n);
    return names;
}

// ANTS-6834 — DocSymbols::Options::literalUses: the first line of a tracked
// file the symbol walks skip, documents aside, that writes each name as a
// whole word. A comment or string in code stays no use (ANTS-5357), or a
// removed function named in one would never report; the one exception is an
// environment-variable-shaped name quoted whole (ANTS-7833).
static std::function<DocSymbols::LiteralUses(const QStringList &)>
docSymbolsLiteralUses(const QString &rootCanonical) {
    return [rootCanonical](const QStringList &names) {
        // ANTS-4917 — one alternation, not one -e per name: git tries each
        // pattern on each line, so 512 of them ran seven times as long. A needle
        // is an identifier (isValidSymbol), so it needs no escaping. A killed
        // or cut grep leaves names not_checked, so both limits are wide.
        constexpr int kGrepBudgetMs = 15000;
        constexpr int kGrepStdoutCap = 4 * 1024 * 1024;
        const QStringList argv{QStringLiteral("grep"), QStringLiteral("--no-color"),
                               QStringLiteral("-n"), QStringLiteral("-z"), QStringLiteral("-I"),
                               QStringLiteral("-w"), QStringLiteral("-E"), QStringLiteral("-e"),
                               QLatin1Char('(') + names.join(QLatin1Char('|')) + QLatin1Char(')'),
                               QStringLiteral("--"), QStringLiteral("."),
                               QStringLiteral(":(exclude)*.md"),
                               QStringLiteral(":(exclude)*.markdown")};
        const GitWrap::Result g =
            GitWrap::runWithin(rootCanonical, argv, kGrepStdoutCap, kGrepBudgetMs, false);
        QByteArray bytes = g.stdoutBytes;
        if (g.stdoutTruncated || g.timedOut) bytes.truncate(bytes.lastIndexOf('\n') + 1);  // a cut line
        QList<QRegularExpression> words;
        for (const QString &n : names)
            words << QRegularExpression(
                QStringLiteral("\\b%1\\b").arg(QRegularExpression::escape(n)));
        // ANTS-7833 — an environment variable's name is read in code as a
        // quoted string (os.environ.get("DB_URL")), so in a walked file a
        // capitals-and-underscore name counts when it is quoted whole.
        static const QRegularExpression envShape(QStringLiteral("^[A-Z][A-Z0-9]*_[A-Z0-9_]*$"));
        const auto quotedEnvName = [](const QString &text, const QString &n) {
            return text.contains(QLatin1Char('"') + n + QLatin1Char('"'))
                || text.contains(QLatin1Char('\'') + n + QLatin1Char('\''));
        };
        DocSymbols::LiteralUses uses;
        uses.complete = !g.timedOut && !g.stdoutTruncated;
        QHash<QString, SymbolQuery::CallMatch> &out = uses.found;
        for (const GitWrap::GrepHit &h : GitWrap::parseGrepZ(bytes, QString())) {
            if (out.size() == names.size()) break;   // ANTS-7359: every name found
            const bool walked = SymbolQuery::isWalkedFile(h.path);
            for (qsizetype i = 0; i < names.size(); ++i) {
                const QString &n = names.at(i);
                if (out.contains(n) || !h.text.contains(n)) continue;
                const bool use = walked
                    ? envShape.match(n).hasMatch() && quotedEnvName(h.text, n)
                    : h.text.contains(words.at(i));
                if (use) out.insert(n, {h.path, h.line, h.text.trimmed(), QString()});
            }
        }
        return uses;
    };
}

// ANTS-3661 — doc_symbols: resolve the identifiers a doc asserts something
// about, and report — never judge. caller_cwd Required. `path` routes through
// PathValidation and then the SAME enumeration doc_integrity uses. ETag-304 is
// applied centrally (isEtagSupportedTool). Engine: DocSymbols::scan. See
// docs/specs/ANTS-3661-doc-symbols-resolve-identifiers-doc.md.
QJsonDocument RemoteControl::cmdDocSymbols(const QJsonObject &req) {
    const QString rootCanonical = resolveRootOrGlobal(m_roots, req);  // ANTS-6885
    const QString rawPath = req.value(QStringLiteral("path")).toString();
    if (QJsonDocument r = docVerbRefusal(QStringLiteral("doc_symbols"), rootCanonical, rawPath);
        !r.isNull())
        return r;
    bool walkCut = false;
    QStringList relDocs = docVerbWalk(
        docIntegrityEnumerate(rootCanonical, rawPath, docsDirOf(rootCanonical), &walkCut));
    const DocIntegrity::Options walk;

    // ANTS-3689-INV-6 — validate `only` before the scan, and REFUSE an
    // unrecognised value rather than reading it as "all". A filter that
    // silently widens returns the oversized payload the caller passed it to
    // avoid, and says nothing about why.
    const QString only = req.value(QStringLiteral("only")).toString();
    if (!only.isEmpty() && only != QLatin1String("all")
        && only != QLatin1String("unresolved")
        && only != QLatin1String("not_checked")) {
        QJsonObject bad;
        bad[QStringLiteral("ok")]    = false;
        bad[QStringLiteral("code")]  = QStringLiteral("bad_args");
        bad[QStringLiteral("error")] = QStringLiteral(
            "doc_symbols: unknown only=\"%1\"").arg(only.left(64));
        bad[QStringLiteral("accepted")] = QJsonArray{
            QStringLiteral("all"), QStringLiteral("unresolved"),
            QStringLiteral("not_checked")};
        return QJsonDocument(bad);
    }

    // ANTS-5313-INV-7 — `mode` is validated like `only`: an unknown value
    // refuses rather than falling back to the full reply, and `only` with
    // mode:"locator" refuses because it filters rows that mode never emits.
    const QString mode = req.value(QStringLiteral("mode")).toString();
    const bool locator = mode == QLatin1String("locator");
    if ((!mode.isEmpty() && !locator && mode != QLatin1String("full"))
        || (locator && !only.isEmpty() && only != QLatin1String("all"))) {
        QJsonObject bad;
        bad[QStringLiteral("ok")]    = false;
        bad[QStringLiteral("code")]  = QStringLiteral("bad_args");
        bad[QStringLiteral("error")] = locator
            ? QStringLiteral("doc_symbols: only= does not apply to mode:\"locator\"")
            : QStringLiteral("doc_symbols: unknown mode=\"%1\"").arg(mode.left(64));
        bad[QStringLiteral("accepted")] = QJsonArray{
            QStringLiteral("full"), QStringLiteral("locator")};
        return QJsonDocument(bad);
    }

    // ANTS-5265-INV-5 — count_only drops the rows, so mode:"locator" and a
    // narrowing `only` would have nothing to act on. Refuse rather than
    // ignore them, as ANTS-5313-INV-7 does for `only` with the locator.
    const bool countOnly = req.value(QStringLiteral("count_only")).toBool();
    if (countOnly && (locator || (!only.isEmpty() && only != QLatin1String("all")))) {
        QJsonObject bad;
        bad[QStringLiteral("ok")]    = false;
        bad[QStringLiteral("code")]  = QStringLiteral("bad_args");
        bad[QStringLiteral("error")] = locator
            ? QStringLiteral("doc_symbols: count_only does not apply to mode:\"locator\"")
            : QStringLiteral("doc_symbols: count_only does not combine with only=");
        return QJsonDocument(bad);
    }

    DocSymbols::Options opts;
    opts.rootCanonical = rootCanonical;
    opts.excludedNames =
        docSymbolsExcludedNames(rootCanonical, m_mcpVerbVocabularyProvider);
    opts.literalUses = docSymbolsLiteralUses(rootCanonical);
    // ANTS-7833 — names an outside library defines, as the document writes
    // them: they are left out like a verb name. Malformed, it refuses.
    if (const QJsonValue ext = req.value(QStringLiteral("external")); !ext.isUndefined()) {
        bool good = ext.isArray();
        for (const QJsonValue &v : ext.toArray()) {
            good = good && v.isString() && !v.toString().trimmed().isEmpty();
            opts.excludedNames.insert(v.toString().trimmed());
        }
        if (!good)
            return QJsonDocument(mcp::refusal(QStringLiteral("bad_args"),
                QStringLiteral("doc_symbols: external must be an array of non-blank names")));
    }

    QVector<DocSymbols::Symbol> symbols;
    QList<DocFinding::Finding> findings;
    QStringList checked;
    QStringList texts;
    bool truncated = false;
    for (const QString &rel : std::as_const(relDocs)) {
        const std::optional<QString> doc = docVerbRead(rootCanonical, rel, walk.maxDocBytes);
        if (!doc) continue;
        checked << rel;
        texts << *doc;
    }
    // ANTS-7362 — one resolution for the run: the budget, the deadline and
    // each walk are spent once, however many documents name a needle.
    const DocSymbols::Resolutions run = DocSymbols::resolveRun(texts, opts);
    opts.resolved = &run;
    for (qsizetype i = 0; i < checked.size(); ++i) {
        const DocSymbols::ScanResult r = DocSymbols::scan(texts.at(i), checked.at(i), opts);
        symbols += r.symbols;
        for (DocFinding::Finding fnd : r.findings) {
            fnd.emissionIndex = findings.size();  // run-wide, not per-document
            findings.push_back(fnd);
        }
        truncated = truncated || r.truncated;
    }
    // etag injected centrally (isEtagSupportedTool); docs_digest keeps it
    // content-sensitive (ANTS-3737 — same shape as doc_integrity).
    QJsonObject out = locator
        ? docSymbolsBuildLocatorResponse(
              DocSymbols::locate(symbols, [&rootCanonical](const QString &rel) {
                  QFile f(QDir(rootCanonical).filePath(rel));
                  return f.open(QIODevice::ReadOnly)
                             ? QString::fromUtf8(f.readAll()).split(QLatin1Char('\n'))
                             : QStringList();
              }),
              truncated, checked)
        // ANTS-7393 — unresolved rows by default; only:"all" adds the
        // resolved ones, which made a single-doc reply 57 KB to 400 KB.
        : docSymbolsBuildResponse(symbols, findings, truncated, checked,
                                  only.isEmpty() ? QStringLiteral("unresolved") : only,
                                  countOnly);
    out[QStringLiteral("docs_digest")] = docSetDigest(rootCanonical, checked);
    // ANTS-5623 — a cut walk may have missed a document; say so.
    if (walkCut) out[QStringLiteral("walk_truncated")] = true;
    return QJsonDocument(out);
}

// ANTS-3661 — pure: engine output → the response object.
QJsonObject RemoteControl::docSymbolsBuildResponse(
    const QVector<DocSymbols::Symbol> &symbols,
    const QList<DocFinding::Finding> &findings, bool truncated,
    const QStringList &checkedDocs, const QString &only, bool countOnly) {
    // ANTS-3689 — the doc_citations `only:"stale"` shape: narrow the rows a
    // caller acts on, leave `counts` whole-document. The counting below runs
    // over every symbol and the append is what the filter gates, so the two
    // cannot drift.
    const QString onlyApplied = only.isEmpty() ? QStringLiteral("all") : only;
    QJsonArray symbolsArr;
    int resolved = 0, unresolved = 0, notChecked = 0, referenced = 0, withheld = 0;
    for (const DocSymbols::Symbol &s : symbols) {
        QJsonObject so;
        so[QStringLiteral("symbol")]     = s.symbol;
        if (!s.docFile.isEmpty()) so[QStringLiteral("doc")] = s.docFile;   // ANTS-7833
        so[QStringLiteral("doc_line")]   = s.docLine;
        so[QStringLiteral("doc_col")]    = s.docCol;
        so[QStringLiteral("resolution")] = DocSymbols::resolutionStr(s.resolution);
        if (s.resolution == DocSymbols::Resolution::Resolved) {
            QJsonArray defs;
            for (const SymbolQuery::DefMatch &d : s.definitions) {
                QJsonObject dobj;
                dobj[QStringLiteral("file")]      = d.file;
                dobj[QStringLiteral("line")]      = d.line;
                dobj[QStringLiteral("signature")] = d.signature;
                dobj[QStringLiteral("lang")]      = d.lang;
                dobj[QStringLiteral("kind")]      = d.kind;
                defs.append(dobj);
            }
            so[QStringLiteral("definitions")] = defs;
            ++resolved;
        } else if (s.resolution == DocSymbols::Resolution::Unresolved) {
            ++unresolved;
        } else if (s.resolution == DocSymbols::Resolution::Referenced) {
            // ANTS-5357 — where the code uses it, so a reader can confirm.
            if (s.usedAt) {
                QJsonObject u;
                u[QStringLiteral("file")] = s.usedAt->file;
                u[QStringLiteral("line")] = s.usedAt->line;
                so[QStringLiteral("used_at")] = u;
            }
            ++referenced;
        } else {
            ++notChecked;
        }
        const QString res = DocSymbols::resolutionStr(s.resolution);
        if (onlyApplied == QLatin1String("all") || onlyApplied == res)
            symbolsArr.append(so);
        else
            ++withheld;
    }

    QJsonObject counts;
    counts[QStringLiteral("total")]       = symbols.size();
    counts[QStringLiteral("resolved")]    = resolved;
    counts[QStringLiteral("unresolved")]  = unresolved;
    counts[QStringLiteral("not_checked")] = notChecked;
    counts[QStringLiteral("referenced")]  = referenced;
    // ANTS-4359 — split the unresolved bucket by the SHAPE the document wrote,
    // so a reader starts with the class where "no such symbol" is a real
    // defect rather than reading two dozen names one by one. On one standard
    // that bucket was 24 of 58 and every name looked benign, so the whole of
    // it was logged into a cold-review brief as settled noise — with one
    // genuine defect inside it, which survived two full loops.
    //
    // A count, never a filter: nothing is dropped and nothing is judged
    // (§ 2.3's report-never-judge rule). Each finding also carries its own
    // `shape`, so the list can be sorted rather than only summarised.
    // ANTS-7833 — counted over the unresolved symbols, not the findings: a
    // bare name raises no finding (ANTS-7158), so the findings undercounted.
    {
        int callN = 0, qualN = 0, bareN = 0;
        for (const DocSymbols::Symbol &s : symbols) {
            if (s.resolution != DocSymbols::Resolution::Unresolved) continue;
            const QString sh = DocSymbols::spanShape(s.symbol);
            if (sh == QLatin1String("call"))           ++callN;
            else if (sh == QLatin1String("qualified")) ++qualN;
            else                                       ++bareN;
        }
        QJsonObject byShape;
        byShape[QStringLiteral("call")]      = callN;
        byShape[QStringLiteral("qualified")] = qualN;
        byShape[QStringLiteral("bare")]      = bareN;
        counts[QStringLiteral("unresolved_by_shape")] = byShape;
    }

    QJsonObject o;
    o[QStringLiteral("ok")]           = true;
    o[QStringLiteral("symbols")]      = symbolsArr;
    o[QStringLiteral("counts")]       = counts;
    o[QStringLiteral("findings")]     = DocFinding::toJson(findings);
    o[QStringLiteral("truncated")]    = truncated;
    o[QStringLiteral("checked_docs")] = QJsonArray::fromStringList(checkedDocs);
    // ANTS-3689 — the applied value and what it cost, so a short list is
    // distinguishable from a document with little in it. Emitted always:
    // absence would otherwise be a third state a reader has to interpret.
    o[QStringLiteral("only")]                 = onlyApplied;
    o[QStringLiteral("symbols_filtered_out")] = withheld;
    // ANTS-5265 — the totals without the rows. counts above is built the
    // same either way, so the two replies cannot disagree about it.
    if (countOnly) {
        o.remove(QStringLiteral("symbols"));
        o.remove(QStringLiteral("findings"));
        o[QStringLiteral("findings_count")] = findings.size();
    }
    return o;
}

// ANTS-5313 — pure: the mode:"locator" reply. No symbols[] and no findings[]:
// dropping the per-occurrence rows is the whole saving. `counts` is over
// DISTINCT symbols, unlike the default mode's occurrence counts, so it is
// named `symbols` rather than `total` to keep the two from being compared.
QJsonObject RemoteControl::docSymbolsBuildLocatorResponse(
    const DocSymbols::Locators &l, bool truncated,
    const QStringList &checkedDocs) {
    QJsonObject locators;
    for (auto it = l.located.cbegin(); it != l.located.cend(); ++it)
        locators[it.key()] = it.value();
    QJsonObject ambiguous;
    for (auto it = l.ambiguous.cbegin(); it != l.ambiguous.cend(); ++it)
        ambiguous[it.key()] = it.value();
    QJsonObject referenced;   // ANTS-5357
    for (auto it = l.referenced.cbegin(); it != l.referenced.cend(); ++it)
        referenced[it.key()] = it.value();

    QJsonObject counts;
    counts[QStringLiteral("located")]     = int(l.located.size());
    counts[QStringLiteral("ambiguous")]   = int(l.ambiguous.size());
    counts[QStringLiteral("unresolved")]  = int(l.unresolved.size());
    counts[QStringLiteral("not_checked")] = int(l.notChecked.size());
    counts[QStringLiteral("declared_only")] = int(l.declaredOnly.size());
    counts[QStringLiteral("referenced")]  = int(l.referenced.size());
    counts[QStringLiteral("symbols")] =
        int(l.located.size() + l.ambiguous.size() + l.unresolved.size()
            + l.notChecked.size() + l.declaredOnly.size() + l.referenced.size());

    QJsonObject o;
    o[QStringLiteral("ok")]           = true;
    o[QStringLiteral("mode")]         = QStringLiteral("locator");
    o[QStringLiteral("locators")]     = locators;
    o[QStringLiteral("ambiguous")]    = ambiguous;
    if (!l.ambiguousAtLeast.isEmpty())
        o[QStringLiteral("ambiguous_at_least")] =
            QJsonArray::fromStringList(l.ambiguousAtLeast);
    o[QStringLiteral("unresolved")]   = QJsonArray::fromStringList(l.unresolved);
    o[QStringLiteral("not_checked")]  = QJsonArray::fromStringList(l.notChecked);
    o[QStringLiteral("declared_only")] = QJsonArray::fromStringList(l.declaredOnly);
    o[QStringLiteral("referenced")]   = referenced;
    o[QStringLiteral("counts")]       = counts;
    o[QStringLiteral("truncated")]    = truncated;
    o[QStringLiteral("checked_docs")] = QJsonArray::fromStringList(checkedDocs);
    return o;
}

// ANTS-3662 — the candidate files for spec_lint's required-section list, in
// order. A project's own standard comes before its mirror of the global one
// (ANTS-4895: the mirror answered first and demanded the global's sections).
// The `standards/` entries cover the global standards repo, which has no
// `docs/` (ANTS-4390).
static const QStringList &specLintStandardCandidates() {
    static const QStringList v = {
        QStringLiteral("docs/standards/specs.md"),
        QStringLiteral("docs/standards/spec-format.md"),
        QStringLiteral("standards/specs.md"),
        QStringLiteral("standards/spec-format.md"),
    };
    return v;
}

// The resolution order: specLintStandardCandidates() under the project root,
// then the same names under `~global` (expandGlobalConfigSentinel, ANTS-4080),
// else none and the section check is skipped. `whichOut` gets the path
// consulted, `~global/`-prefixed for the second tier (ANTS-4373).
//
// There is no `_shared` skills tier: that file always exists, so the skip arm
// could never fire. `~global` follows $HOME, so a fixture HOME with no
// `.claude/` still reaches `none`.
static QStringList specLintRequiredSections(const QString &rootCanonical,
                                            QString *whichOut = nullptr,
                                            bool *prefixMatch = nullptr) {
    const auto tryRoot = [&](const QDir &root, const QString &prefix) {
        QStringList got;
        for (const QString &rel : specLintStandardCandidates()) {
            QFile f(root.filePath(rel));
            if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) continue;
            got = SpecLint::parseRequiredSections(QString::fromUtf8(f.readAll()),
                                                  prefixMatch);
            if (!got.isEmpty()) {
                if (whichOut) *whichOut = prefix + rel;
                return got;
            }
        }
        return QStringList();
    };
    QStringList local = tryRoot(QDir(rootCanonical), QString());
    if (!local.isEmpty()) return local;

    const QString globalRoot =
        ants::expandGlobalConfigSentinel(QStringLiteral("~global"));
    if (globalRoot.isEmpty() || globalRoot == rootCanonical) return {};
    return tryRoot(QDir(globalRoot), QStringLiteral("~global/"));
}

// ANTS-4926 — the delta file the spec-format standard names as where a
// conforming project writes its overrides. Reported as an ADOPTION SIGNAL and
// never read as a candidate: adding it to the resolution list above is the
// item's route 2, which is not taken, because a project adopting with zero
// deltas writes no such file and the list would still be incomplete.
static QString specLintOverridesRel() {
    return QStringLiteral("docs/standards/spec-format-overrides.md");
}

// ANTS-4926 — WHY the project's own standard did not answer.
//
// `sections_source` is honest about WHICH standard resolved and silent about
// what that implies, and two opposite projects reach the same `~global/`
// prefix. One has ADOPTED the global standard, which forbids keeping a local
// copy and sends deltas to the file above; its `missing_section` findings are
// real. The other adopted no format standard at all; its findings state a
// shape it never signed up to. The reporter measured the second arm on
// DOOM_Ants — twelve standards, none a spec format, `missing_section` findings
// across every spec in the corpus (their measurement, not reproduced here).
//
// Nothing else in the envelope differed, so a caller either dropped real
// findings or acted on manufactured ones — and `check-doc-facts` trusts the
// prefix, which turns the check off for exactly the projects that follow the
// rule. Same shape as ANTS-4373: a skip reported without its cause.
QString RemoteControl::specLintSectionsSourceReason(const QString &rootCanonical,
                                                    const QString &sectionsSource) {
    // A project-local hit answers the question by itself, and no disk state can
    // change that answer — so this arm is decided by the source alone.
    if (!sectionsSource.isEmpty() &&
        !sectionsSource.startsWith(QStringLiteral("~global/")))
        return QStringLiteral("project_standard");

    const QDir root(rootCanonical);
    // Deltas are what adoption looks like under the standard's own rule.
    if (QFile::exists(root.filePath(specLintOverridesRel())))
        return QStringLiteral("adoption_marker");
    // A standard that exists and declares no block is a THIRD state, and an
    // actionable one: the findings came from the global list rather than from
    // the standard this project ships — ANTS-4895's hazard pointing the other
    // way.
    for (const QString &rel : specLintStandardCandidates())
        if (QFile::exists(root.filePath(rel)))
            return QStringLiteral("local_standard_no_block");
    return QStringLiteral("no_local_standard");
}

// ANTS-4127 — the two filesystem facts the spec_lint engine cannot gather for
// itself: the `tests/features/<name>` directories that EXIST, and the subset
// holding a `test_*.cpp` named in `CMakeLists.txt`. Both keyed by the BARE
// `<name>`. Read ONCE per run and shared across every document in the walk, like
// specLintRequiredSections above — the cost is one directory scan plus one file
// read whatever the walk's size.
//
// An absent directory or an unreadable CMakeLists.txt returns an EMPTY set,
// which the engine reads as "skip this check". That is the whole failure
// posture: a check that cannot see the disk must decline, never condemn.
static QSet<QString> specLintExistingTestDirs(const QString &rootCanonical) {
    QDir features(QDir(rootCanonical).filePath(QStringLiteral("tests/features")));
    if (!features.exists()) return {};
    const QStringList names =
        features.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
    return QSet<QString>(names.begin(), names.end());
}

// The wiring half. Deliberately a SUBSET of what it is handed rather than an
// independent scrape: a name CMakeLists.txt mentions but no directory backs is
// not a wired test, and letting it into the set would break the subset invariant
// the engine's header states.
static QSet<QString> specLintWiredTestDirs(const QString &rootCanonical,
                                           const QSet<QString> &existing) {
    if (existing.isEmpty()) return {};
    QFile f(QDir(rootCanonical).filePath(QStringLiteral("CMakeLists.txt")));
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) return {};
    return SpecLint::wiredTestDirs(QString::fromUtf8(f.readAll()), existing);
}

// The SpecLint inputs spec_lint and doc_lint both read from the project. Read
// ONCE per run, not once per spec: they are the same for every document in the
// walk (spec § 4). `sectionsSource` gets the standard consulted.
static SpecLint::Options specLintProjectOptions(const QString &rootCanonical,
                                                QString *sectionsSource) {
    SpecLint::Options opts;
    opts.requiredSections =
        specLintRequiredSections(rootCanonical, sectionsSource,
                                 &opts.sectionsPrefixMatch);
    // ANTS-4127 — same once-per-run rule, same reason (spec § 2.8).
    opts.existingTestDirs = specLintExistingTestDirs(rootCanonical);
    opts.wiredTestDirs    = specLintWiredTestDirs(rootCanonical,
                                                  opts.existingTestDirs);
    opts.laymanRequired = true;   // ANTS-5511
    // ANTS-4890 — the project's own coverage convention, re-read every call.
    opts.testClauseCoverage =
        ProjectSettings::load(rootCanonical).specTestClauseCoverage.value_or(false);
    return opts;
}

// ANTS-5537 — what a `since` / `staged` run read from git (spec § 2.4). Either
// `err` is set and the call refuses, or every walked document has a scope.
namespace {

struct SpecLintScope {
    QJsonObject err;                               // non-empty: refuse with it
    QJsonValue  base = QJsonValue(QJsonValue::Null);
    QHash<QString, SpecLint::DiffScope> byDoc;     // absent: unchanged document
    QHash<QString, QString> indexText;             // staged: the index copy
};

// ANTS-4110 — the project's INV NUMBERING SCHEME, decided once per run: the
// invariant numbers its specs own when numbering is project-global, else empty.
// The discriminator is ownership, not contiguity: under per-document numbering
// nearly every spec opens at INV-1, so numbers are shared; under project-global
// numbering each number belongs to exactly one document. Requiring that NO
// number is shared (across at least two specs that have any) is what makes a
// sibling lookup mean anything, and it fails toward the old behaviour — a
// corpus that shares even one number keeps every gap finding. Anchored on the
// specs dir alone, and independent of `path`, so linting one file answers the
// same way linting the tree does. Sets `*walkCut` when the walk was cut.
QSet<int> specLintSiblingInvNumbers(const QString &rootCanonical, const QString &specsDir,
                                    const DocIntegrity::Options &walk, bool *walkCut) {
    bool corpusCut = false;
    QStringList corpus = RemoteControl::docIntegrityEnumerate(rootCanonical, QString(),
                                                              specsDir, &corpusCut);
    if (corpusCut) *walkCut = true;
    if (corpus.size() > walk.maxDocsPerRun)
        corpus = corpus.mid(0, walk.maxDocsPerRun);
    QHash<int, int> ownersByNumber;
    int specsWithInvariants = 0;
    for (const QString &rel : std::as_const(corpus)) {
        if (!rel.startsWith(specsDir)) continue;
        const std::optional<QString> doc = docVerbRead(rootCanonical, rel, walk.maxDocBytes);
        if (!doc) continue;
        const QSet<int> ns = SpecLint::invariantNumbers(*doc);
        if (ns.isEmpty()) continue;
        ++specsWithInvariants;
        for (const int n : ns) ownersByNumber[n]++;
    }
    bool projectGlobal = specsWithInvariants >= 2;
    for (auto it = ownersByNumber.constBegin();
         projectGlobal && it != ownersByNumber.constEnd(); ++it)
        if (it.value() > 1) projectGlobal = false;
    if (!projectGlobal)
        return {};
    return QSet<int>(ownersByNumber.keyBegin(), ownersByNumber.keyEnd());
}

bool lintGitBroken(const GitWrap::Result &g) {
    return !g.started || g.crashed || g.timedOut;
}

// `verb` is spec_lint or doc_lint, the prefix of the message.
QJsonObject lintGitFailed(const char *verb, const QString &what,
                          const GitWrap::Result &g) {
    QJsonObject o = gitErr("git_failed",
                           QStringLiteral("%1: git %2 failed")
                               .arg(QLatin1String(verb), what),
                           g.stderrTail);
    o[QStringLiteral("exit_code")] = g.exitCode;   // the code's row requires it
    return o;
}

// The work-tree probe both lints run first: a refusal, or {} inside a work
// tree. `needs` names what needed the work tree ("staged:true needs").
QJsonObject lintWorkTreeRefusal(const char *verb, const QString &root,
                                const QString &needs) {
    const GitWrap::Result inside = GitWrap::run(
        root, {QStringLiteral("rev-parse"), QStringLiteral("--is-inside-work-tree")});
    if (lintGitBroken(inside))
        return lintGitFailed(verb, QStringLiteral("rev-parse"), inside);
    if (inside.exitCode != 0)
        return gitErr("not_a_git_repo",
                      QStringLiteral("%1: %2 the project root to be inside a "
                                     "git work tree")
                          .arg(QLatin1String(verb), needs));
    return {};
}

// The refusal order is the spec's: a git that cannot run, then the work-tree
// probe, then the ref. A failure after the probes is git_failed and never an
// empty diff, because an empty diff puts every finding out of scope and a
// broken run would then read as a clean one.
SpecLintScope specLintReadScope(const QString &root, const QString &since,
                                bool staged, const QStringList &relDocs) {
    SpecLintScope s;
    s.err = lintWorkTreeRefusal("spec_lint", root,
                                QStringLiteral("since / staged need"));
    if (!s.err.isEmpty()) return s;
    const QString ref = staged ? QStringLiteral("HEAD") : since;
    const GitWrap::Result resolved = GitWrap::run(
        root, {QStringLiteral("rev-parse"), QStringLiteral("--verify"),
               QStringLiteral("--quiet"), ref + QStringLiteral("^{commit}")});
    if (lintGitBroken(resolved)) {
        s.err = lintGitFailed("spec_lint", QStringLiteral("rev-parse --verify"), resolved);
        return s;
    }
    if (resolved.exitCode == 0) {
        s.base = QString::fromUtf8(resolved.stdoutBytes).trimmed();
    } else if (!staged) {
        s.err = gitErr("bad_args",
                       QStringLiteral("spec_lint: since '%1' does not resolve to a "
                                      "commit").arg(since));
        return s;
    }   // staged with no commit yet: `git diff --cached` uses the empty tree

    // ANTS-6650 — plain a/ and b/ headers, whatever the user's diff
    // settings say, for GitWrap::diffHeaderPath.
    QStringList argv{QStringLiteral("-c"), QStringLiteral("core.quotePath=false"),
                     QStringLiteral("diff")};
    if (staged) argv << QStringLiteral("--cached");
    argv << QStringLiteral("--relative") << QStringLiteral("--unified=0")
         << QStringLiteral("--no-renames") << QStringLiteral("--no-color")
         << QStringLiteral("--no-ext-diff") << QStringLiteral("--src-prefix=a/")
         << QStringLiteral("--dst-prefix=b/");
    if (!staged) argv << s.base.toString();
    argv << QStringLiteral("--") << relDocs;
    const GitWrap::Result diff = GitWrap::run(root, argv);
    if (lintGitBroken(diff) || diff.exitCode != 0 || diff.stdoutTruncated) {
        s.err = lintGitFailed("spec_lint", QStringLiteral("diff"), diff);
        return s;
    }

    // New and deleted files, from the file headers only: inside a hunk a
    // removed line reading `-- x` prints as `--- x` and is not a header.
    QSet<QString> newFiles, deleted;
    {
        bool inHeader = false, oldNull = false;
        QString oldPath;
        for (const QString &line : QString::fromUtf8(diff.stdoutBytes).split(QLatin1Char('\n'))) {
            if (line.startsWith(QLatin1String("diff --git "))) { inHeader = true; continue; }
            if (line.startsWith(QLatin1String("@@"))) { inHeader = false; continue; }
            if (!inHeader) continue;
            if (line.startsWith(QLatin1String("--- "))) {
                oldNull = line == QLatin1String("--- /dev/null");
                oldPath = GitWrap::diffHeaderPath(line);
            } else if (line.startsWith(QLatin1String("+++ "))) {
                if (line == QLatin1String("+++ /dev/null")) deleted.insert(oldPath);
                else if (oldNull) newFiles.insert(GitWrap::diffHeaderPath(line));
            }
        }
    }
    if (!staged) {   // untracked files count as changed, and as new
        QStringList lsArgv{QStringLiteral("ls-files"), QStringLiteral("--others"),
                           QStringLiteral("--exclude-standard"), QStringLiteral("--")};
        lsArgv << relDocs;
        const GitWrap::Result ls = GitWrap::run(root, lsArgv);
        if (lintGitBroken(ls) || ls.exitCode != 0 || ls.stdoutTruncated) {
            s.err = lintGitFailed("spec_lint", QStringLiteral("ls-files"), ls);
            return s;
        }
        for (const QString &p : QString::fromUtf8(ls.stdoutBytes).split(QLatin1Char('\n')))
            if (!p.isEmpty()) newFiles.insert(p);
    }

    for (const GitWrap::DiffFile &file : GitWrap::parseDiffHunks(diff.stdoutBytes, true)) {
        if (deleted.contains(file.path)) continue;   // read from disk, untouched
        SpecLint::DiffScope &d = s.byDoc[file.path];
        for (const GitWrap::DiffHunk &h : file.hunks) {
            if (h.newCount > 0) {
                for (int l = h.newStart; l < h.newStart + h.newCount; ++l) {
                    d.added.insert(l);
                    d.touched.insert(l);
                }
            } else {   // a pure deletion touches the lines either side of it
                if (h.newStart > 0) d.touched.insert(h.newStart);
                d.touched.insert(h.newStart + 1);
            }
            for (const QString &body : h.lines)
                if (body.startsWith(QLatin1Char('-'))) d.removed << body.mid(1);
        }
    }
    for (const QString &p : std::as_const(newFiles)) s.byDoc[p].fileNew = true;

    if (staged) {   // check what will be committed, so line numbers match it
        for (auto it = s.byDoc.cbegin(); it != s.byDoc.cend(); ++it) {
            const GitWrap::Result show = GitWrap::run(
                root, {QStringLiteral("show"), QStringLiteral(":./") + it.key()});
            if (lintGitBroken(show) || show.exitCode != 0 || show.stdoutTruncated) {
                s.err = lintGitFailed("spec_lint", QStringLiteral("show"), show);
                return s;
            }
            s.indexText.insert(it.key(), QString::fromUtf8(show.stdoutBytes));
        }
    }
    return s;
}

}  // namespace

// ANTS-3662 — spec_lint: the deterministic half of /cold-eyes § 1e's spec
// pre-pass. caller_cwd Required. `path` routes through PathValidation and then
// the SAME enumeration doc_integrity uses, defaulted to `specs_dir` rather than
// `docs_dir`. ETag-304 is applied centrally (isEtagSupportedTool). Engine:
// SpecLint::check. See docs/specs/ANTS-3662-spec-lint-greppable-half-spec.md.
QJsonDocument RemoteControl::cmdSpecLint(const QJsonObject &req) {
    const QString rootCanonical = resolveRootOrGlobal(m_roots, req);  // ANTS-6885
    const QString rawPath = req.value(QStringLiteral("path")).toString();
    if (QJsonDocument r = docVerbRefusal(QStringLiteral("spec_lint"), rootCanonical, rawPath);
        !r.isNull())
        return r;
    const QString specsDir = ProjectSettings::specsDirOf(rootCanonical);
    bool walkCut = false;
    QStringList relDocs =
        docVerbWalk(docIntegrityEnumerate(rootCanonical, rawPath, specsDir, &walkCut));
    const DocIntegrity::Options walk;

    // ANTS-5537 — diff scope. Both argument checks run before any git does, so
    // a `since` shaped like an option never reaches git's argv; `isValidRange`
    // rejects a leading `-`, and a range is not a ref. Unscoped runs no git.
    const QString since = req.value(QStringLiteral("since")).toString();
    const bool staged = req.value(QStringLiteral("staged")).toBool(false);
    const bool scoped = !since.isEmpty() || staged;
    if (!since.isEmpty() && staged)
        return QJsonDocument(mcp::refusal(QStringLiteral("bad_mode_combo"),
            QStringLiteral("spec_lint: since and staged:true are exclusive")));
    if (!since.isEmpty() &&
        (!isValidRange(since) || since.contains(QLatin1String(".."))))
        return QJsonDocument(mcp::refusal(QStringLiteral("bad_args"),
            QStringLiteral("spec_lint: since must be a single git ref")));
    SpecLintScope scope;
    if (scoped) {
        scope = specLintReadScope(rootCanonical, since, staged, relDocs);
        if (!scope.err.isEmpty()) return QJsonDocument(scope.err);
    }

    // A standard absent, or present with no marked block, skips the section
    // check.
    QString sectionsSource;
    SpecLint::Options opts = specLintProjectOptions(rootCanonical, &sectionsSource);
    opts.maxFindings      = qBound(1, req.value(QStringLiteral("max_findings"))
                                          .toInt(500), 5000);
    opts.siblingInvNumbers =
        specLintSiblingInvNumbers(rootCanonical, specsDir, walk, &walkCut);

    QList<DocFinding::Finding> findings;
    QJsonObject lineCounts;
    QJsonObject siblingTests;  // ANTS-5017 — document → the test beside it
    QJsonObject stampedDocs;   // ANTS-5537 — every checked doc, scoped runs only
    QStringList checked;
    bool truncated = false, sectionsChecked = false;
    bool testCoverageChecked = false;   // ANTS-4623
    int idGapsSuppressed = 0;
    int sectionsExemptDocs = 0;
    // ANTS-4127 — the walk's total is the SUM over documents (§ 2.3), so a
    // directory cited by three specs contributes three. `surfacesChecked` is a
    // property of the injected set rather than of any one document, so it is
    // seeded from the set and not accumulated: a walk that read no document
    // still reports honestly whether resolution was on.
    int  surfacesResolved = 0;
    int  invariantsFound  = 0;   // ANTS-4894
    int  statusMissing    = 0;   // ANTS-4413
    bool surfacesChecked  = !opts.existingTestDirs.isEmpty();
    // ANTS-4737 — the walk scans EVERYTHING; the caller's cap is applied only
    // to what is emitted (specLintBuildResponse), so `counts` and
    // `findings_total` are true totals whatever max_findings says. The scan
    // ceiling bounds the finding list.
    const int callerCap = opts.maxFindings;
    constexpr int kScanCeiling = 10000;
    opts.maxFindings = kScanCeiling;
    for (const QString &rel : std::as_const(relDocs)) {
        QFile f(QDir(rootCanonical).filePath(rel));
        if (f.size() > walk.maxDocBytes) continue;
        if (!f.open(QIODevice::ReadOnly)) continue;  // unreadable → INV-15, silently out
        // ANTS-5537 — under `staged` a changed spec is checked as its index
        // copy, so line numbers and line_count describe what will be committed.
        const QString text = scope.indexText.contains(rel)
                                 ? scope.indexText.value(rel)
                                 : QString::fromUtf8(f.readAll());
        f.close();
        checked << rel;
        opts.diff = scope.byDoc.value(rel);
        opts.diff.active = scoped;

        // max_findings is a RUN cap, decremented across documents for the same
        // reason doc_symbols decrements its needle budget: the engine is
        // per-document, and a per-document cap bounds nothing run-wide.
        opts.maxFindings = qMax(1, kScanCeiling - findings.size());
        const QString testFile = DocLint::siblingTestFile(rootCanonical, rel);
        opts.siblingTest = !testFile.isEmpty();
        const SpecLint::Result r = SpecLint::check(text, rel, opts);
        if (r.siblingTestUsed) siblingTests[rel] = testFile;
        lineCounts[rel] = r.lineCount;
        stampedDocs[rel] = r.stamped;
        sectionsChecked = sectionsChecked || r.sectionsChecked;
        // ANTS-4623 — any document that had both halves to compare.
        testCoverageChecked = testCoverageChecked || r.testCoverageChecked;
        idGapsSuppressed += r.idGapsSuppressed;
        if (r.sectionsExempt) ++sectionsExemptDocs;
        surfacesResolved += r.surfacesResolved;
        invariantsFound  += r.invariantsFound;   // ANTS-4894
        if (!r.statusPresent) ++statusMissing;   // ANTS-4413
        for (DocFinding::Finding fnd : r.findings) {
            fnd.emissionIndex = findings.size();  // run-wide, not per-document
            findings.push_back(fnd);
        }
        truncated = truncated || r.truncated;
    }
    // ANTS-4737 — counts are taken here, over the full scan, and the caller's
    // cap trims only what is EMITTED. `findings_total` is the number the
    // reporter probed for and could not find; it is the denominator that makes
    // two runs at different caps comparable.
    // etag injected centrally (isEtagSupportedTool); docs_digest keeps it
    // content-sensitive (ANTS-3737 — same shape as doc_integrity).
    // ANTS-5537 — a scoped run emits in-diff findings only, and accounts for
    // the rest in counts rather than dropping it: a filter that leaves no
    // record of what it removed is a different check that has not been run.
    QList<DocFinding::Finding> inDiff, outOfDiff;
    if (scoped)
        for (const DocFinding::Finding &f : std::as_const(findings))
            (f.extra.value(QStringLiteral("in_diff")).toBool() ? inDiff
                                                                : outOfDiff)
                .append(f);
    QJsonObject out = specLintBuildResponse({
        .findings = scoped ? inDiff : findings,
        .sectionsChecked = sectionsChecked,
        .testCoverageChecked = testCoverageChecked,
        .lineCounts = lineCounts,
        .truncated = truncated,
        .checkedDocs = checked,
        .surfaces = {surfacesResolved, surfacesChecked},
        .sectionsSource = sectionsSource,
        .maxFindings = callerCap,
        .sectionsSourceReason =
            specLintSectionsSourceReason(rootCanonical, sectionsSource),
        .outOfDiff = scoped ? std::optional(outOfDiff) : std::nullopt});
    out[QStringLiteral("docs_digest")] = docSetDigest(rootCanonical, checked);
    if (scoped) {
        if (staged) out[QStringLiteral("staged")] = true;
        else        out[QStringLiteral("since")]  = since;
        out[QStringLiteral("base_commit")] = scope.base;
        out[QStringLiteral("stamped")]     = stampedDocs;
    }
    // ANTS-4110 — say that gaps were suppressed and how many. Emitted only when
    // non-zero: a caller reading a short findings list is entitled to know a
    // check declined to fire, and a constant 0 on every other project is noise.
    if (idGapsSuppressed > 0)
        out[QStringLiteral("id_gaps_suppressed")] = idGapsSuppressed;
    // ANTS-5017 — name the test that stood in for a spec's *Test:* clauses.
    if (!siblingTests.isEmpty())
        out[QStringLiteral("sibling_tests")] = siblingTests;
    // ANTS-4739 — say how many documents exempted themselves. Emitted only when
    // non-zero, like the row above: an exemption nobody is told about is
    // indistinguishable from a clean structural pass, and a constant 0 on every
    // project that uses no exemptions is noise.
    if (sectionsExemptDocs > 0)
        out[QStringLiteral("sections_exempt_docs")] = sectionsExemptDocs;
    // ANTS-4894 — ALWAYS, unlike the two rows above, because ZERO is the
    // alarm. A spec whose invariants are written in a form § 3.7 does not
    // define parses to none, every per-invariant check then runs over an empty
    // set, and the envelope is otherwise byte-comparable with one that checked
    // thirteen. Reported: a document that had been through its full review gate
    // shipped accepted with every invariant invisible to every verb that reads
    // one, and the linting path said nothing.
    out[QStringLiteral("invariants_found")] = invariantsFound;
    // ANTS-5273 — the check ran and resolved nothing, so `surfaces_checked:true`
    // beside an empty findings[] reads as a pass it is not. A skipped check has
    // surfaces_skipped_hint instead.
    if (invariantsFound > 0 && surfacesChecked && surfacesResolved == 0)
        out[QStringLiteral("surfaces_unresolved_hint")] = QStringLiteral(
            "no test clause of these %1 invariant(s) resolved to a "
            "`tests/features/<name>/` directory, the only shape this verb "
            "resolves. An empty findings[] is SILENT about their test surfaces, "
            "not a pass.").arg(invariantsFound);
    // ANTS-4413 — ALWAYS, like the row above and unlike the two conditional
    // ones. An absent Status is not cosmetic: every status-gated check reads it
    // as "unknown" rather than "shipped", so a shipped spec's false claims are
    // downgraded from FINDING to CANDIDATE, and review-contract Phase 1d routes
    // findings into its verified list while candidates go to a lane. Two specs
    // were found reading `accepted` while implemented and citing test
    // directories that do not exist; the other fifty were never looked at
    // because nothing reported the number.
    //
    // Emitted unconditionally because a zero must be readable as "checked, all
    // present" -- omitting it there makes absence mean either that or an older
    // build, which is the ambiguity this key exists to remove. Its denominator
    // is `checked_docs`, so a zero against an empty walk is not a clean result.
    //
    // A COUNT, not a finding and not a list: the item asks for the gap to stop
    // being invisible, not for a per-document verdict. The honest status of any
    // one spec is a claim about whether its code exists, which needs the code
    // checked and cannot be decided here.
    out[QStringLiteral("status_missing")] = statusMissing;
    if (const QString hint = missingSectionHint(findings); !hint.isEmpty())
        out[QStringLiteral("missing_section_hint")] = hint;
    // ANTS-5623 — a cut walk may have missed a document; say so.
    if (walkCut) out[QStringLiteral("walk_truncated")] = true;
    return QJsonDocument(out);
}

// ANTS-3662 — pure: engine output → the response object.
QJsonObject RemoteControl::specLintBuildResponse(const SpecLintRun &run) {
    const QList<DocFinding::Finding> &findings = run.findings;
    bool truncated = run.truncated;
    QJsonObject o;
    o[QStringLiteral("ok")] = true;
    // ANTS-4737 — the cap trims what is EMITTED and nothing else. Measured at
    // three caps over one unchanged corpus, the old order reported 81 uncapped,
    // 39 at max_findings:40 and 5 at max_findings:5: the cap was choosing the
    // count, so a before/after comparison taken at two caps was silently
    // meaningless — it made one real fix look twice as effective as it was.
    // workspace_search's `count_only` already documents its `count` as the true
    // total, uncapped by max_results; this now agrees with it.
    const int findingsTotal = findings.size();
    o[QStringLiteral("findings_total")] = findingsTotal;
    if (findingsTotal > run.maxFindings) {
        truncated = true;
        o[QStringLiteral("findings")] =
            DocFinding::toJson(findings.mid(0, run.maxFindings));
    } else {
        o[QStringLiteral("findings")] = DocFinding::toJson(findings);
    }
    // Counts over the whole scan, before the cap above (ANTS-3664,
    // ANTS-4737). A scoped run's out-of-diff findings count too, and are
    // split out beside it (ANTS-5537).
    const auto countsOf = [](const QList<DocFinding::Finding> &l) {
        return DocFinding::countsByVerbAndKind(l)
            .value(QStringLiteral("spec_lint")).toObject();
    };
    if (run.outOfDiff) {
        o[QStringLiteral("counts")] = countsOf(findings + *run.outOfDiff);
        o[QStringLiteral("counts_in_diff")]     = countsOf(findings);
        o[QStringLiteral("counts_out_of_diff")] = countsOf(*run.outOfDiff);
    } else {
        o[QStringLiteral("counts")] = countsOf(findings);
    }
    // Never omitted when false — see the header.
    o[QStringLiteral("sections_checked")] = run.sectionsChecked;
    // ANTS-4623 — reported always, like its two siblings: no document in the
    // walk had both a Tests section and an id-naming one, so the parity
    // comparison was never made. An empty findings list is silent about
    // coverage in that state, not a pass.
    o[QStringLiteral("test_coverage_checked")] = run.testCoverageChecked;
    // ANTS-4373 — the shape AROUND the skip, which is a separate defect from
    // the check not running. `ok:true` with an empty `findings[]` is the same
    // envelope a genuinely clean run produces, and nothing said which standard
    // was consulted, that a check was skipped, or what would make it run.
    //
    // It launders: /write-spec Step 4 reads this envelope, and
    // review-contract Phase 1d feeds the mechanical results to cold lanes as
    // SETTLED FACTS they are forbidden to question — so an unrun check
    // reported as clean becomes an unchallengeable false fact one layer
    // downstream. An ARRAY is read where a `false` is not, which is why the
    // skip is reported as one.
    o[QStringLiteral("sections_source")] =
        run.sectionsSource.isEmpty() ? QJsonValue(QJsonValue::Null)
                                     : QJsonValue(run.sectionsSource);
    // ANTS-4926 — sections_source says which standard answered; this says why
    // the project's OWN did not. A caller reads the `~global/` prefix as "this
    // project adopted no format standard", and for a conforming project that is
    // false — the standard forbids a local copy, so adoption is byte-identical
    // to absence. Emitted only when supplied: cmdSpecLint always supplies one,
    // and the pure builder invents nothing for a caller that passed none.
    if (!run.sectionsSourceReason.isEmpty()) {
        o[QStringLiteral("sections_source_reason")] = run.sectionsSourceReason;
        // No hint on the project arm: there the path already answers it.
        if (run.sectionsSourceReason == QLatin1String("adoption_marker"))
            o[QStringLiteral("sections_source_hint")] = QStringLiteral(
                "this project HAS adopted the global spec-format standard (its "
                "deltas: docs/standards/spec-format-overrides.md). The section "
                "findings are REAL: do NOT drop them on the `~global/` prefix.");
        else if (run.sectionsSourceReason == QLatin1String("local_standard_no_block"))
            o[QStringLiteral("sections_source_hint")] = QStringLiteral(
                "this project's own format standard has no required-sections "
                "block, so the global list answered. The findings state the "
                "global shape: add the block to that standard.");
        else if (run.sectionsSourceReason == QLatin1String("no_local_standard"))
            o[QStringLiteral("sections_source_hint")] = QStringLiteral(
                "no format standard is here, and no "
                "docs/standards/spec-format-overrides.md marks the global one "
                "as adopted. Verify adoption before acting on section findings.");
    }
    // ANTS-4393 — `surfaces_checked` has a DIFFERENT cause from
    // `sections_checked`, measured on a project where adding the format
    // standard flipped the first to true and left the second false. So the
    // skip list must name EVERY gated check that did not run, not just the
    // one with a documented switch: there is a documented input for section
    // structure and NONE for test surfaces, which means `ok:true,
    // findings:[]` still says nothing about surfaces on every project.
    QJsonArray skipped;
    // ANTS-4666 — name the checks that are actually GATED. This said
    // `invariant_no_test`, which is not one of them: that finding fires for
    // any INV-N whose *Test:* clause is empty and is not gated on anything, so
    // one envelope could carry findings[] of that kind, counts{} of that kind,
    // and skipped[] naming it — leaving a caller to either disclose a check
    // that demonstrably ran or redo by hand the work the verb had just done.
    // What `surfacesChecked` gates is RESOLVING a named surface against the
    // test directories that exist, and these are its three finding kinds.
    if (!run.surfaces.checked) {
        skipped.append(QStringLiteral("test_surface_absent"));
        skipped.append(QStringLiteral("test_surface_unresolved"));
        skipped.append(QStringLiteral("test_surface_unwired"));
    }
    if (!run.sectionsChecked) skipped.append(QStringLiteral("missing_section"));
    if (!run.testCoverageChecked) {
        skipped.append(QStringLiteral("test_coverage_gap"));
        skipped.append(QStringLiteral("test_coverage_unverifiable"));
    }
    if (!skipped.isEmpty()) o[QStringLiteral("skipped")] = skipped;
    if (!run.surfaces.checked) {
        // ANTS-4679 — this stated a FALSE cause for a true skip, which is the
        // class ANTS-4373 exists to close. It read "there is NO documented
        // input that turns it on — a limitation of the verb, not something
        // the project can configure". There IS an input: surfacesChecked is
        // `!existingTestDirs.isEmpty()`, and the verb layer fills that by
        // scanning <root>/tests/features/. A reporting project hand-checked
        // every invariant after being told the skip was unfixable.
        o[QStringLiteral("surfaces_skipped_hint")] = QStringLiteral(
            "test_surface_absent / test_surface_unresolved / "
            "test_surface_unwired did NOT run: only a "
            "`tests/features/<name>/` directory resolves a surface. "
            "`findings:[]` is SILENT about test surfaces, not a pass. "
            "invariant_no_test still ran; see `invariants_found`.");
    }
    if (!run.testCoverageChecked) {
        o[QStringLiteral("test_coverage_skipped_hint")] = QStringLiteral(
            "test_coverage_gap / test_coverage_unverifiable did NOT run: no "
            "document here has a Tests section citing an INV-N id. "
            "`findings:[]` is SILENT about coverage parity, not a pass.");
    }
    if (!run.sectionsChecked) {
        // Two causes, and the hint must name the right one. An empty walk
        // checked no document, so NO check ran and the format standard is
        // irrelevant — reporting "no block was found" there states a false
        // cause for a true skip, the class ANTS-4373 exists to close.
        o[QStringLiteral("skipped_hint")] =
            run.checkedDocs.isEmpty()
                ? QStringLiteral(
                      "explains `missing_section` in skipped[]: no document "
                      "was checked, so NO check ran: `path` matched "
                      "nothing under the specs dir. `checked_docs` is empty — "
                      "this says nothing about the project's format standard.")
                : QStringLiteral(
                      "explains `missing_section` in skipped[]: the "
                      "required-section check did NOT run: no `<!-- "
                      "required-sections -->` fenced block was found in any of "
                      "%1 (relative to the project root), nor in the same %2 "
                      "files relative to ~/.claude/ (ANTS-4080's global tier). "
                      "Findings are silent about section structure — this is "
                      "not a clean structural result. Add the block to "
                      "whichever of those files is this project's spec-format "
                      "standard.")
                      .arg(specLintStandardCandidates().join(QStringLiteral(", ")),
                           QString::number(specLintStandardCandidates().size()));
    }
    // ANTS-4127 — the same contract, for the same reason: the count is the
    // denominator without which two zero-finding runs are indistinguishable, and
    // the flag is what stops a zero being read as "checked and clean" when it
    // means "nobody checked". Both always emitted; neither inferred from the
    // other.
    o[QStringLiteral("surfaces_resolved")] = run.surfaces.resolved;
    o[QStringLiteral("surfaces_checked")]  = run.surfaces.checked;
    o[QStringLiteral("line_count")]       = run.lineCounts;
    o[QStringLiteral("checked_docs")]     = QJsonArray::fromStringList(run.checkedDocs);
    if (truncated) o[QStringLiteral("truncated")] = true;
    return o;
}

// ANTS-4108 — spec_conformance: RUN the patterns a spec prescribes against the
// expectation table beside them, instead of reading them. caller_cwd Required;
// `path` REQUIRED and validated under the project root — this verb reads ONE
// document, so unlike its spec_lint sibling there is no tree walk to default to.
// Engine: SpecConformance::run. See docs/specs/ANTS-4108-spec-conformance-verb.md.
QJsonDocument RemoteControl::cmdSpecConformance(const QJsonObject &req) {
    const QString rootCanonical = resolveRootCanonical(m_roots, req);
    if (rootCanonical.isEmpty()) {
        QJsonObject o;
        o[QStringLiteral("ok")]    = false;
        o[QStringLiteral("error")] =
            QStringLiteral("spec_conformance: no focused project");
        o[QStringLiteral("code")]  = QStringLiteral("bad_path");
        return QJsonDocument(o);
    }
    const QString rawPath = req.value(QStringLiteral("path")).toString();
    if (rawPath.isEmpty()) {
        QJsonObject o;
        o[QStringLiteral("ok")]    = false;
        o[QStringLiteral("error")] =
            QStringLiteral("spec_conformance: path is required");
        o[QStringLiteral("code")]  = QStringLiteral("bad_args");
        return QJsonDocument(o);
    }
    const auto check = PathValidation::validatePath(
        rawPath, rootCanonical, QStringLiteral("spec_conformance"),
        QStringLiteral("path"));
    if (check.bad) return QJsonDocument(check.err);  // root-escape → bad_path
    // `resolved` is empty when the path does not canonicalise (absent file);
    // hand the joined form to the engine so IT reports not_found, rather than
    // minting a second absence code here.
    const QString abs = check.resolved.isEmpty()
        ? QDir(rootCanonical).filePath(rawPath)
        : check.resolved;

    SpecConformance::Options opt;
    // NOT clamped. An out-of-range max_cases REFUSES the call (engine INV-7):
    // a clamp here would make a partial run read as a complete one, which is
    // the failure mode the whole verb exists to catch. ANTS-6637 — nor may a
    // value that is not a whole number fall back to the default.
    if (const QJsonValue mc = req.value(QStringLiteral("max_cases")); !mc.isUndefined()) {
        const std::optional<int> n = wholeIntArg(mc);
        if (!n) {
            QJsonObject o;
            o[QStringLiteral("ok")]    = false;
            o[QStringLiteral("error")] =
                QStringLiteral("spec_conformance: max_cases must be a whole number");
            o[QStringLiteral("code")]  = QStringLiteral("bad_args");
            return QJsonDocument(o);
        }
        opt.maxCases = *n;
    }

    return QJsonDocument(specConformanceBuildResponse(
        SpecConformance::run(abs, opt),
        QDir(rootCanonical).relativeFilePath(abs),
        req.value(QStringLiteral("etag_match")).toString()));
}

// ANTS-4108 — pure: engine envelope → the verb's response.
//
// The ETag 304 is HANDLER-LOCAL, deliberately against mcp-tools.md step 7. The
// envelope carries one measured-microsecond `observations[]` row per case, so
// the dispatcher's etag — a hash of the whole response text — would differ on
// every run: the 304 could never fire. The engine hashes the envelope MINUS
// observations (spec INV-9) and this compares that. `spec_conformance` is
// therefore absent from isEtagSupportedTool, and a test asserts that absence.
//
// The etag covers the engine's ABSOLUTE path while the response carries the
// project-relative one. That makes it strictly more discriminating, never less:
// same root + same content → same etag, and a different root is a different
// file. The rewrite is here because the envelope crosses the wire, where an
// absolute path leaks the caller's home directory and differs per machine.
QJsonObject RemoteControl::specConformanceBuildResponse(
    const QJsonObject &engineOut, const QString &relPath,
    const QString &etagMatch) {
    // A refusal passes through untouched: it carries no etag, and reporting
    // "unchanged" for a call that never ran would hide it from the caller.
    if (!engineOut.value(QStringLiteral("ok")).toBool()) return engineOut;

    QJsonObject out = engineOut;
    out[QStringLiteral("path")] = relPath;

    const QString etag = out.value(QStringLiteral("etag")).toString();
    if (!etagMatch.isEmpty() && etagMatch == etag) {
        QJsonObject env;
        env[QStringLiteral("ok")]        = true;
        env[QStringLiteral("unchanged")] = true;
        env[QStringLiteral("etag")]      = etag;
        return env;
    }
    return out;
}

// ANTS-3660 — doc_dedup: the same passage written twice, across a doc set.
// caller_cwd Required. Walks `docs_dir` like doc_integrity (a duplicated fact
// is not confined to specs), reusing docIntegrityEnumerate for the walk.
//
// Structurally unlike its two siblings: the engine is CORPUS-scoped, so this
// accumulates every document and scores once at the end rather than building a
// per-document result. See docdedup.h.
QJsonDocument RemoteControl::cmdDocDedup(const QJsonObject &req) {
    const QString rootCanonical = resolveRootOrGlobal(m_roots, req);  // ANTS-6885
    const QString rawPath = req.value(QStringLiteral("path")).toString();
    if (QJsonDocument r = docVerbRefusal(QStringLiteral("doc_dedup"), rootCanonical, rawPath);
        !r.isNull())
        return r;
    bool walkCut = false;
    QStringList relDocs = docVerbWalk(
        docIntegrityEnumerate(rootCanonical, rawPath, docsDirOf(rootCanonical), &walkCut));
    const DocIntegrity::Options walk;

    DocDedup::Options opts;
    opts.minSimilarity = qBound(0.0, req.value(QStringLiteral("min_similarity"))
                                         .toDouble(0.40), 1.0);
    opts.minWords      = qBound(1, req.value(QStringLiteral("min_words"))
                                       .toInt(15), 1000);
    opts.shingleSize   = qBound(2, req.value(QStringLiteral("shingle_size"))
                                       .toInt(3), 10);
    // Spec § 2.4: generated and templated artifacts. Measured, not chosen —
    // they supply more than half of this corpus's exact-duplicate pairs, which
    // is what those files ARE.
    opts.excludedPathGlobs = DocDedup::generatedPathGlobs();
    const auto excludedHeadings =
        DocDedup::excludedHeadingsArg(req.value(QStringLiteral("exclude_headings")));
    if (!excludedHeadings)
        return QJsonDocument(mcp::refusal(QStringLiteral("bad_args"),
            QStringLiteral("doc_dedup: exclude_headings must be an array of non-blank heading texts")));
    opts.excludedHeadings = *excludedHeadings;
    QStringList kinds;
    if (auto r = docKindsArg(req, QStringLiteral("doc_dedup"), &kinds)) return *r;
    const QStringList known{QStringLiteral("near_duplicate"), QStringLiteral("figure_mismatch")};
    for (const QString &k : std::as_const(kinds)) {
        if (known.contains(k)) continue;
        QJsonObject bad = mcp::refusal(QStringLiteral("bad_args"),
            QStringLiteral("doc_dedup: unknown kind \"%1\"").arg(k.left(64)));
        bad[QStringLiteral("accepted")] = QJsonArray::fromStringList(known);
        return QJsonDocument(bad);
    }

    DocDedup::Accumulator acc;
    QStringList checked;
    for (const QString &rel : std::as_const(relDocs)) {
        // Tested here rather than left to the engine so an excluded file is
        // never READ, and `checked_docs` lists what was actually compared.
        if (DocDedup::isExcludedPath(rel, opts)) continue;
        const std::optional<QString> doc = docVerbRead(rootCanonical, rel, walk.maxDocBytes);
        if (!doc) continue;
        checked << rel;
        acc.add(*doc, rel, opts);
    }
    // etag injected centrally (isEtagSupportedTool).
    QJsonObject out = docDedupBuildResponse(acc.finish(), checked, kinds);
    // ANTS-4460 — doc_dedup is ETag-eligible (isEtagSupportedTool) and was the
    // one doc verb emitting no docs_digest, so its central etag hashed a
    // response saying nothing about WHICH docs were compared. Two runs over
    // DIFFERENT sets that both find nothing hash identically, and the second
    // 304s `unchanged` for a question it never answered. The three sibling doc
    // verbs fold the set fingerprint in for this reason; this one now does too.
    out[QStringLiteral("docs_digest")] = docSetDigest(rootCanonical, checked);
    // ANTS-5623 — a cut walk may have missed a document; say so.
    if (walkCut) out[QStringLiteral("walk_truncated")] = true;
    return QJsonDocument(out);
}

// doc_dedup's `pairs` and `clusters` wire shapes, which doc_lint hoists whole.
static QJsonObject docDedupPassageJson(const DocDedup::Passage &p) {
    return QJsonObject{{QStringLiteral("file"), p.file},
                       {QStringLiteral("line"), p.line}};
}

// 3 dp on the wire: the score is a triage signal, and full double precision
// makes an otherwise-identical response differ in its last bits.
static double docDedupWireSimilarity(double v) { return qRound(v * 1000.0) / 1000.0; }

static QJsonArray docDedupPairsJson(const QVector<DocDedup::Pair> &pairs) {
    QJsonArray arr;
    for (const DocDedup::Pair &p : pairs)
        arr.append(QJsonObject{{QStringLiteral("a"), docDedupPassageJson(p.a)},
                               {QStringLiteral("b"), docDedupPassageJson(p.b)},
                               {QStringLiteral("similarity"),
                                docDedupWireSimilarity(p.similarity)}});
    return arr;
}

static QJsonArray docDedupClustersJson(const QVector<DocDedup::Cluster> &clusters) {
    QJsonArray arr;
    for (const DocDedup::Cluster &c : clusters) {
        QJsonArray ps;
        for (const DocDedup::Passage &p : c.passages) ps.append(docDedupPassageJson(p));
        arr.append(QJsonObject{{QStringLiteral("passages"), ps},
                               {QStringLiteral("size"), ps.size()},
                               {QStringLiteral("max_similarity"),
                                docDedupWireSimilarity(c.maxSimilarity)}});
    }
    return arr;
}

QJsonObject RemoteControl::docDedupBuildResponse(const DocDedup::Result &result,
                                                 const QStringList &checkedDocs,
                                                 const QStringList &kinds) {
    QJsonObject o;
    o[QStringLiteral("ok")]       = true;
    o[QStringLiteral("findings")] =
        DocFinding::toJson(findingsOfKinds(result.findings, kinds));
    // Counts over the WHOLE list, before any cap or filter (ANTS-3664).
    o[QStringLiteral("counts")] =
        DocFinding::countsByVerbAndKind(result.findings)
            .value(QStringLiteral("doc_dedup")).toObject();

    if (wantsPairs(kinds)) {
        o[QStringLiteral("pairs")]    = docDedupPairsJson(result.pairs);
        o[QStringLiteral("clusters")] = docDedupClustersJson(result.clusters);
    }

    o[QStringLiteral("passages_total")]    = result.passagesTotal;
    o[QStringLiteral("passages_compared")] = result.passagesCompared;
    o[QStringLiteral("checked_docs")] = QJsonArray::fromStringList(checkedDocs);
    if (result.truncated) o[QStringLiteral("truncated")] = true;
    if (result.sectionsExcluded > 0)
        o[QStringLiteral("sections_excluded")] = result.sectionsExcluded;
    if (result.trailersExcluded > 0)
        o[QStringLiteral("trailers_excluded")] = result.trailersExcluded;
    return o;
}

// Files return cited text. A Markdown walk returns only counts and stale references.
QJsonDocument RemoteControl::cmdDocCitations(const QJsonObject &req) {
    // ANTS-4565 — `~global` / `~claude-config` re-roots to ~/.claude, exactly
    // as doc_integrity does above (ANTS-3719) and as workspace_search,
    // file_outline and read_region already did. This verb was the one member
    // of that set without it, so check-doc-facts over a skill tree ran two of
    // its three checks through the sentinel and had to hand-roll the third in
    // Bash — the duplication the verb exists to remove.
    //
    // The basename map below is unaffected by having no index for that root:
    // the cache open simply fails and `opts.basenameIndex` stays empty, so
    // path citations still resolve and only basename resolution is
    // unavailable. That is a degraded answer, not a wrong one, which is why
    // this needs no `sentinel_unsupported` refusal.
    const QString rootCanonical = resolveRootOrGlobal(m_roots, req);
    const QJsonObject refusal = docCitationsValidate(rootCanonical, req);
    if (!refusal.isEmpty()) return QJsonDocument(refusal);

    DocCitations::Options opts = docCitationsClampOptions(req);

    // The basename map, in the five steps § 2.7 spells out. Step 4 is the one an
    // implementer omits: CodebaseIndex::fromJson copies `version` and
    // `root_canonical` into the struct and parses `files` unconditionally — it
    // validates neither. The reject-on-mismatch lives one level up in
    // CodebaseIndex::serve, which this deliberately bypasses because serve may
    // BUILD the index and a read verb must not spend multiple seconds doing so.
    // Skipping the check silently mines a stale-schema or wrong-project cache
    // and reports every health field green.
    QFile cacheFile(CodebaseIndex::cachePathFor(rootCanonical));
    if (cacheFile.open(QIODevice::ReadOnly)) {
        QJsonParseError perr{};
        const QJsonDocument jd = QJsonDocument::fromJson(cacheFile.readAll(), &perr);
        if (perr.error == QJsonParseError::NoError && jd.isObject()) {
            const CodebaseIndex::Index idx = CodebaseIndex::fromJson(jd.object());
            if (idx.version == CodebaseIndex::kIndexVersion
                && idx.rootCanonical == rootCanonical) {
                for (const CodebaseIndex::FileEntry &fe : idx.files)
                    opts.basenameIndex[fe.path.section(QLatin1Char('/'), -1)].append(fe.path);
                // A truncated index looks large and healthy from the map alone,
                // so the flag has to travel separately (INV-37).
                opts.basenameIndexTruncated = idx.filesTruncated;
            }
        }
    }

    // ANTS-4728 — a bare basename naming a MARKDOWN document, where the
    // codebase index cannot answer.
    //
    // Reported after measuring a skill tree: a skill cites a standard as
    // `commits.md`, the file lives at standards/<name>, and none of the
    // resolver's three routes reaches it — not the citing document's own
    // directory, not the repo root, and not the basename map, which is empty
    // in a tree with no codebase index. Every such quotation came back
    // target_unresolved: honest, but in an aggregate it is indistinguishable
    // from a clean pass, and one of the measured cases was a skill quoting its
    // own superseded wording, where not_found was the right answer.
    //
    // ONLY when the index could not answer — absent, or truncated. Where it
    // exists and is complete it already walked the project, so a basename miss
    // there is authoritative and supplementing it would be inventing a second
    // opinion.
    //
    // Ambiguity is NOT resolved here on purpose: entries are appended to the
    // same map, so a basename matching two files takes the engine's existing
    // step-2b `ambiguous` arm with its candidate list. Guessing is how a check
    // like this starts producing confident wrong answers — the rule ANTS-4638's
    // attribution already follows.
    //
    // Bounded, because this is a READ verb: markdown only, no dot-segments (so
    // .git and friends cost nothing), and a file cap. Markdown files are few
    // even in large trees; the cap is a backstop, not a budget.
    bool mdScanUsed = false;
    int  mdScanFiles = 0;
    bool mdScanTruncated = false;   // ANTS-5098
    if (opts.basenameIndex.isEmpty() || opts.basenameIndexTruncated) {
        mdScanFiles = docCitationsMdScan(rootCanonical, &opts.basenameIndex,
                                         200000, &mdScanTruncated);
        mdScanUsed  = true;
    }

    const QString rawPath = req.value(QStringLiteral("path")).toString();
    const QString abs = QDir::cleanPath(QDir(rootCanonical).filePath(rawPath));
    QJsonObject out;
    if (QFileInfo(abs).isDir()) {
        bool cut = false;
        const QStringList docs = docIntegrityEnumerate(rootCanonical, rawPath, {}, &cut);
        const QStringList bounded = docVerbWalk(docs);
        out = DocCitations::digest(rootCanonical, bounded, opts);
        if (cut || bounded.size() < docs.size()) {
            out["walk_truncated"] = true;
            out["truncated"] = true;
        }
    } else {
        out = DocCitations::check(rootCanonical, abs, opts);
    }
    // The engine reports the doc project-relative; the caller gets its own
    // string back, which is what makes a stored page self-describing.
    if (out.value(QStringLiteral("ok")).toBool())
        out[QStringLiteral("path")] = rawPath;
    // ANTS-4728 — say when a resolution could have come from the markdown
    // scan rather than the index. `basename_index_size` alone would report a
    // populated map and give no clue where it came from, and the two have
    // different coverage: the index knows every file type, this knows *.md.
    if (mdScanUsed && out.value(QStringLiteral("ok")).toBool()) {
        out[QStringLiteral("md_scan_used")]  = true;
        out[QStringLiteral("md_scan_files")] = mdScanFiles;
        // ANTS-5098 — a cut walk may have missed a document; say so.
        if (mdScanTruncated)
            out[QStringLiteral("md_scan_truncated")] = true;
    }
    // etag injected centrally (isEtagSupportedTool).
    return QJsonDocument(out);
}

QJsonObject RemoteControl::docCitationsValidate(const QString &rootCanonical,
                                                const QJsonObject &req) {
    const auto refuse = [](const QString &code, const QString &msg) {
        return QJsonObject{{QStringLiteral("ok"), false},
                           {QStringLiteral("code"), code},
                           {QStringLiteral("error"), QStringLiteral("doc_citations: ") + msg}};
    };
    if (rootCanonical.isEmpty())
        return refuse(QStringLiteral("bad_path"), QStringLiteral("no focused project"));

    const QString rawPath = req.value(QStringLiteral("path")).toString();
    if (rawPath.isEmpty())
        return refuse(QStringLiteral("missing_field"),
                      QStringLiteral("provide a file or directory path"));

    const auto checked = PathValidation::validatePath(
        rawPath, rootCanonical, QStringLiteral("doc_citations"), QStringLiteral("path"));
    if (checked.bad) return checked.err;   // root-escaping → bad_path

    const QFileInfo fi(QDir::cleanPath(QDir(rootCanonical).filePath(rawPath)));
    const QJsonValue checks = req.value("expect");
    if (!checks.isUndefined()) {
        if (fi.isDir())
            return refuse("bad_args", "expect requires a file path");
        if (!checks.isArray() || checks.toArray().size() > DocCitations::Options::maxExpect)
            return refuse("bad_args", "provide expect as an array of at most 100 entries");
        for (const QJsonValue &value : checks.toArray()) {
            const auto item = value.toObject();
            const QString substring = item["substring"].toString();
            if (item.size() != 2 || item["doc_line"].toInt() < 1 || substring.isEmpty()
                || substring.size() > DocCitations::Options::maxSubstring)
                return refuse("bad_args", "each expect entry needs a positive integer doc_line "
                                          "and a substring of 1 to 500 characters");
        }
    }
    if (fi.isDir()) return {};
    if (!fi.exists())   // ANTS-5554
        return docPathNotFound(QStringLiteral("doc_citations"), rawPath);
    if (!fi.isReadable() || fi.size() > DocCitations::Options{}.maxDocBytes)
        return refuse(QStringLiteral("read_failed"),
                      QStringLiteral("doc is unreadable or too large to hold"));
    return {};
}

// ANTS-4728 — see the declaration for why this is a static rather than inline
// in the handler. Bounded because doc_citations is a READ verb: markdown only,
// and a file cap that is a backstop rather than a budget — markdown files are
// few even in large trees. The walk is boundedMdWalk's, shared with
// doc_integrity (ANTS-6948); dot-directories and symlinks are handled there.
int RemoteControl::docCitationsMdScan(const QString &rootCanonical,
                                      QHash<QString, QStringList> *index,
                                      int maxEntries, bool *truncated) {
    if (truncated) *truncated = false;
    if (!index) return 0;
    constexpr int kMdScanCap = 5000;
    const QDir rootDir(rootCanonical);
    const QStringList found =
        boundedMdWalk(rootCanonical, rootCanonical, maxEntries, kMdScanCap, truncated);
    for (const QString &path : found) {
        const QString rel = rootDir.relativeFilePath(path);
        (*index)[rel.section(QLatin1Char('/'), -1)].append(rel);
    }
    return found.size();
}

// ANTS-3636 — pure: request args → Options. Out-of-domain values coerce rather
// than refuse, and a wrong-typed numeric falls back to its DEFAULT rather than
// to a clamp endpoint — a caller who sends a string got the argument wrong, and
// the default is the answer they would have had by omitting it.
DocCitations::Options RemoteControl::docCitationsClampOptions(const QJsonObject &req) {
    DocCitations::Options o;
    for (const QJsonValue &item : req.value("expect").toArray())
        o.expectations[item["doc_line"].toInt()].append(item["substring"].toString());
    const auto clamped = [&req](const char *key, int def, int lo, int hi) {
        const QJsonValue v = req.value(QLatin1String(key));
        if (!v.isDouble()) return def;
        return qBound(lo, v.toInt(def), hi);
    };
    o.maxRangeLines = clamped("max_range_lines", o.maxRangeLines, 1, 20);
    o.maxDocLines   = clamped("max_doc_lines", o.maxDocLines, 1000, 50000);
    o.maxBytes      = clamped("max_bytes", o.maxBytes, 64 * 1024, 4 * 1024 * 1024);
    // No upper clamp on offset: that bound is `count`, which the handler has not
    // computed. Paging past the end is an empty page, not an error (INV-38).
    const QJsonValue off = req.value(QStringLiteral("offset"));
    o.offset = off.isDouble() ? qMax(0, off.toInt(0)) : 0;
    o.only   = req.value(QStringLiteral("only")).toString() == QLatin1String("stale")
                   ? DocCitations::Only::Stale
                   : DocCitations::Only::All;
    // ANTS-4386 — opt-in quotation check. Off by default so no existing
    // caller's envelope moves and nobody pays for a pass they did not ask
    // for; the floor keeps it off every quoted word in the corpus.
    o.quotes        = req.value(QStringLiteral("quotes")).toBool(false);
    o.quoteMinChars = clamped("quote_min_chars", o.quoteMinChars, 10, 500);
    // ANTS-5296 — opt-in path-token check, off by default for the same reason.
    o.paths         = req.value(QStringLiteral("paths")).toBool(false);
    return o;
}

namespace {

// The layout keys: paths detect can find on disk and init proposes.
const QStringList &psLayoutKeys() {
    static const QStringList k = ProjectSettings::layoutKeys();
    return k;
}

// ANTS-7977 — what the project's owner tells every audit tool: more paths to
// skip, rules not to show, and languages to add or drop. Hearth's
// docs/audit-checks-by-language.md § 6 owns their shape, which both programs
// and the ~/.claude tools read.
const QStringList &psAuditKeys() {
    static const QStringList k = {QStringLiteral("audit_skip"),
                                  QStringLiteral("audit_quiet_rules"),
                                  QStringLiteral("languages")};
    return k;
}

// ANTS-7977 — op:detect's `audit`: the languages found with their share, the
// facets, and the list after the owner's override. `drift` names an override
// that changes nothing: an added language with no files, a dropped one the
// project does not hold.
QJsonObject psAudit(const QString &rootCanonical) {
    const AuditProject::Detection found = AuditProject::detect(rootCanonical);
    QJsonArray languages;
    for (const AuditProject::Language &l : found.languages)
        languages.append(QJsonObject{{QStringLiteral("name"), l.name},
                                     {QStringLiteral("files"), l.files},
                                     {QStringLiteral("bytes"), l.bytes},
                                     {QStringLiteral("percent"), l.percent}});
    QJsonArray effective;
    const AuditProject::Detection after = AuditProject::withOwnerLanguages(found);
    for (const AuditProject::Language &l : after.languages) effective.append(l.name);
    QJsonArray drift;
    for (const QString &name : found.ownerAdds) {
        if (!AuditProject::isLanguage(name))
            drift.append(QStringLiteral("languages.add: %1 is not a known language").arg(name));
        else if (found.filesIn({name}) == 0)
            drift.append(QStringLiteral("languages.add: no %1 files").arg(name));
    }
    for (const QString &name : found.ownerRemoves)
        if (!found.has(name))
            drift.append(QStringLiteral("languages.remove: no %1 files").arg(name));
    QJsonObject o{{QStringLiteral("languages"), languages},
                  {QStringLiteral("facets"), QJsonArray::fromStringList(found.facets)},
                  {QStringLiteral("effective_languages"), effective},
                  {QStringLiteral("drift"), drift},
                  {QStringLiteral("file_count"), found.fileCount}};
    if (found.partial) o[QStringLiteral("partial")] = true;
    return o;
}

// The set-only keys: a declaration, not a path detect can find, so detect and
// init never propose them and `undeclared` never lists them. applyWrite()
// validates each:
// - id_format (ANTS-3771) — refused `bad_args` when malformed (§ 2.5, INV-9);
// - repo_root (ANTS-5667) — the user's decision that this folder stands for a
//   child repository; must be a directory;
// - generated (ANTS-5705) — globs naming the project's machine-made files;
// - spec_test_clause_coverage (ANTS-4890) — a project's spec convention; bool;
// - claude_chrome (ANTS-5728) — whether the project uses Claude in Chrome; bool;
// - release (ANTS-1108) — the project's release commands, for Tools › Workflow;
// - the audit keys (ANTS-7977) — psAuditKeys().
const QStringList &psSetOnlyKeys() {
    static const QStringList k = QStringList{
        QStringLiteral("id_format"), QStringLiteral("repo_root"),
        QStringLiteral("generated"),
        QStringLiteral("spec_test_clause_coverage"), QStringLiteral("claude_chrome"),
        QStringLiteral("release")}
        + psAuditKeys();
    return k;
}

QJsonDocument psErr(const QString &code, const QString &msg) {
    QJsonObject o;
    o[QStringLiteral("ok")]    = false;
    o[QStringLiteral("code")]  = code;
    o[QStringLiteral("error")] = msg;
    return QJsonDocument(o);
}

// The layout keys detect proposed, as project.json would hold them. The aux
// keys ride along a source_roots suggestion (ANTS-3588, INV-19), so one init
// writes the whole block.
QJsonObject psProposedLayout(const ProjectSettings::Suggestion &sug) {
    QJsonObject o;
    if (sug.sourceRoots)
        o[QStringLiteral("source_roots")] = QJsonArray::fromStringList(*sug.sourceRoots);
    if (sug.testRoots)
        o[QStringLiteral("test_roots")] = QJsonArray::fromStringList(*sug.testRoots);
    if (sug.docsDir)   o[QStringLiteral("docs_dir")]  = *sug.docsDir;
    if (sug.specsDir)  o[QStringLiteral("specs_dir")] = *sug.specsDir;
    if (sug.roadmap)   o[QStringLiteral("roadmap")]   = *sug.roadmap;
    if (sug.changelog) o[QStringLiteral("changelog")] = *sug.changelog;
    return o;
}

// op:get and op:detect. ANTS-4903 — get is detect WITHOUT the proposal: detect
// asks "what should this project declare?", get asks "what does it declare?",
// which is what a session asks at orientation. One function, so the two
// answers to "what is declared" cannot drift.
QJsonDocument psDescribe(const QString &rootCanonical, const QString &settingsPath,
                         const QString &op) {
    const bool readOnlyGet = (op == QLatin1String("get"));
    const ProjectSettings::Suggestion sug = ProjectSettings::detect(rootCanonical);
    const QStringList &kKeys = psLayoutKeys();
    QJsonObject s = psProposedLayout(sug);
    s[QStringLiteral("reason")] = sug.reason;
    // ANTS-4648 — the present:true short-circuit returns before the walk
    // (INV-2), so both counts are still their initialiser. Emitting 0 there
    // reads as a measurement: a ~3000-line project was reported as holding
    // no source at all. Omit them instead — absent reads as not-computed,
    // which is what compact:true already does for an empty — and state
    // which shape this is, so absence is never ambiguous.
    s[QStringLiteral("counts_computed")] = sug.countsComputed;
    if (sug.countsComputed) {
        s[QStringLiteral("default_source_count")] = sug.defaultSourceCount;
        s[QStringLiteral("total_source_count")]   = sug.totalSourceCount;
    }
    // ANTS-3369 — echo what's already in effect / what was discounted,
    // emitted only when non-empty (1:1 snake_case mapping like above).
    if (sug.wouldUseRoots)
        s[QStringLiteral("would_use_roots")] =
            QJsonArray::fromStringList(*sug.wouldUseRoots);
    if (!sug.excluded.isEmpty())
        s[QStringLiteral("excluded")] =
            QJsonArray::fromStringList(sug.excluded);
    // ANTS-3705 — echo the CURRENT declaration alongside the suggestion, so
    // "which layout keys are declared, and are they still correct?" is
    // one call instead of a native Read of .ants/project.json. Reads the
    // stored file rather than ProjectSettings::load(), because load()
    // silently DROPS an entry whose path no longer resolves — which is
    // precisely the state worth surfacing: to every consumer a dropped key
    // is indistinguishable from an absent one. Each such entry is named in
    // `declared_missing`.
    QJsonObject declared;
    QJsonArray  declaredMissing;
    QString     noteText;
    QFile sf(settingsPath);
    if (sf.open(QIODevice::ReadOnly)) {
        const QJsonObject stored =
            QJsonDocument::fromJson(sf.readAll()).object();
        sf.close();
        // ANTS-4978 — the recorded reason, beside the settings it explains.
        const QJsonValue note = stored.value(QStringLiteral("_comment"));
        if (note.isString()) noteText = note.toString();
        // ANTS-5667 — repo_root is echoed and checked like a path key,
        // but stays out of kKeys so it never lands in `undeclared`.
        QStringList echoed = kKeys;
        echoed << QStringLiteral("repo_root");
        // ANTS-8106 — a list that op:"add" and op:"remove" edit is one a
        // caller must be able to read. As stored.
        for (const QString &k : psSetOnlyKeys())
            if (stored.contains(k)) declared[k] = stored.value(k);
        // ANTS-7977 — a skipped path that is gone is named.
        const QJsonArray skips = stored.value(QStringLiteral("audit_skip")).toArray();
        for (const QJsonValue &e : skips) {
            const QString path = e.toObject().value(QStringLiteral("path")).toString();
            if (!QFileInfo::exists(rootCanonical + QLatin1Char('/') + path))
                declaredMissing.append(QStringLiteral("audit_skip: ") + path);
        }
        for (const QString &k : echoed) {
            if (!stored.contains(k)) continue;
            const QJsonValue v = stored.value(k);
            declared[k] = v;
            QStringList vals;
            if (v.isString()) {
                vals << v.toString();
            } else if (v.isArray()) {
                const QJsonArray arr = v.toArray();
                for (const QJsonValue &e : arr)
                    if (e.isString()) vals << e.toString();
            }
            for (int vi = 0; vi < vals.size(); ++vi) {
                const QString rel = vals.at(vi).trimmed();
                const QString abs =
                    rootCanonical + QLatin1Char('/') + rel;
                if (rel.isEmpty()
                    || !PathValidation::isInsideProject(rootCanonical, abs))
                    declaredMissing.append(
                        QStringLiteral("%1: %2").arg(k, vals.at(vi)));
            }
        }
    }
    // ANTS-4093 — name the keys that are NOT declared, always. `declared`
    // alone answers "what is set"; the question a caller actually acts on
    // is "what is still unset", and reading a reply that says only
    // "no override needed" as "nothing to configure" is how a project
    // stays unconfigured. Derived from the same kKeys set, so the two
    // fields can't disagree about what the recognised keys are.
    //
    // ANTS-4815 — but split by whether the caller can ACT on it. op:set
    // refuses a path that is not on disk, so a key with no candidate can
    // never leave this array: a project that legitimately keeps no specs
    // had a permanently non-empty `undeclared`, and could not tell "not
    // configured yet" from "deliberately has none". What that trains is
    // ignoring the array, which costs the cases where it IS a to-do list.
    const ProjectSettings::UndeclaredSplit split =
        ProjectSettings::splitUndeclared(rootCanonical, sug, kKeys,
                                         declared.keys());
    const QJsonArray undeclared =
        QJsonArray::fromStringList(split.undeclared);
    const QJsonArray unavailable =
        QJsonArray::fromStringList(split.unavailable);

    QJsonObject o;
    o[QStringLiteral("ok")]         = true;
    o[QStringLiteral("present")]    = sug.present;
    // ANTS-4903 — name the op that answered, so a reply cannot be read as
    // the other one's; and withhold the proposal on the read.
    if (readOnlyGet) o[QStringLiteral("op")] = op;
    else {
        o[QStringLiteral("suggestion")] = s;
        o[QStringLiteral("audit")]      = psAudit(rootCanonical);   // ANTS-7977
    }
    if (!declared.isEmpty())
        o[QStringLiteral("declared")] = declared;
    if (!noteText.isEmpty()) o[QStringLiteral("note")] = noteText;
    // ANTS-5562 — always present, empty when nothing applies: a caller
    // told to check declared_missing cannot read "absent" as "clean".
    // compact:true still drops the empty ones for a caller who wants that.
    o[QStringLiteral("undeclared")]       = undeclared;
    o[QStringLiteral("unavailable")]      = unavailable;
    o[QStringLiteral("declared_missing")] = declaredMissing;
    return QJsonDocument(o);
}

// The shared atomic writer: world-readable 0644 (NOT setOwnerOnlyPerms).
// ANTS-2227 — under dry_run, return the would-be settings and landing path
// without creating .ants/ or writing the file (shares the merged `obj` the
// real write would persist, so the preview can't drift).
QJsonDocument psWrite(const QString &rootCanonical, const QString &settingsPath,
                      const QJsonObject &obj, bool dryRun) {
    if (dryRun) {
        QJsonObject o;
        o[QStringLiteral("ok")]          = true;
        o[QStringLiteral("dry_run")]     = true;
        o[QStringLiteral("written")]     = false;
        o[QStringLiteral("would_write")] = true;
        o[QStringLiteral("path")]        = settingsPath;
        o[QStringLiteral("settings")]    = obj;
        return QJsonDocument(o);
    }
    QDir().mkpath(rootCanonical + QStringLiteral("/.ants"));
    QSaveFile sf(settingsPath);
    if (!sf.open(QIODevice::WriteOnly))
        return psErr(QStringLiteral("write_failed"),
                     QStringLiteral("project_settings: cannot open %1").arg(settingsPath));
    sf.write(QJsonDocument(obj).toJson(QJsonDocument::Indented));
    if (!sf.commit())
        return psErr(QStringLiteral("write_failed"),
                     QStringLiteral("project_settings: commit failed for %1")
                         .arg(settingsPath));
    QFile::setPermissions(settingsPath,
                          QFileDevice::ReadOwner | QFileDevice::WriteOwner
                              | QFileDevice::ReadGroup | QFileDevice::ReadOther);
    fsyncParentDir(settingsPath);
    QJsonObject o;
    o[QStringLiteral("ok")]       = true;
    o[QStringLiteral("written")]  = true;
    o[QStringLiteral("path")]     = settingsPath;
    o[QStringLiteral("settings")] = obj;
    return QJsonDocument(o);
}

// The settings file as stored, into `out`; an absent file leaves it empty.
// Returns the refusal to send, or a null document.
QJsonDocument psStored(const QString &settingsPath, QJsonObject *out) {
    if (!QFileInfo::exists(settingsPath)) return {};
    QFile f(settingsPath);
    if (!f.open(QIODevice::ReadOnly))
        return psErr(QStringLiteral("read_failed"),
                     QStringLiteral("project_settings: cannot read %1").arg(settingsPath));
    // ANTS-6509 — a file over the limit is malformed, as load() reads it.
    const QByteArray raw = f.read(ProjectSettings::kMaxFileBytes + 1);
    QJsonParseError pe{};
    const QJsonDocument d = raw.size() > ProjectSettings::kMaxFileBytes
        ? QJsonDocument() : QJsonDocument::fromJson(raw, &pe);
    if (pe.error != QJsonParseError::NoError || !d.isObject()) {
        QJsonObject o = psErr(QStringLiteral("unrecognised_format"), QStringLiteral(
            "project_settings: existing .ants/project.json is not a JSON object")).object();
        o[QStringLiteral("expected_format")] = QJsonArray{QStringLiteral("json-object")};
        o[QStringLiteral("hint")] = QStringLiteral(
            "existing .ants/project.json is not a JSON object — hand-edit or delete it");
        return QJsonDocument(o);
    }
    *out = d.object();
    return {};
}

// ANTS-5521 — op:init's reply names the recognised keys it left out, split as
// op:get splits them, so the follow-up op:set is visible without a second call.
QJsonDocument psWithUndeclared(const QJsonDocument &reply, const QString &rootCanonical,
                               const QStringList &declaredKeys) {
    QJsonObject o = reply.object();
    if (!o.value(QStringLiteral("ok")).toBool()) return reply;
    const ProjectSettings::UndeclaredSplit split = ProjectSettings::splitUndeclared(
        rootCanonical, ProjectSettings::detect(rootCanonical), psLayoutKeys(), declaredKeys);
    o[QStringLiteral("undeclared")]  = QJsonArray::fromStringList(split.undeclared);
    o[QStringLiteral("unavailable")] = QJsonArray::fromStringList(split.unavailable);
    return QJsonDocument(o);
}

}  // namespace

// ANTS-2161 — project_settings: detect a misplaced layout + create/update
// <root>/.ants/project.json. Ops get / detect (read-only) / init (write
// the detected or explicit block, refuse settings_exists, no clobber) / set
// (create-or-update; raw-JSON merge preserving unknown keys) / add and remove
// (single entries of a list setting, ANTS-8106). caller_cwd
// Required. The file is written world-readable (0644) by design — it holds
// only non-secret path declarations (contrast the 0600 global config). See
// docs/specs/ANTS-2161-auto-detect-non-standard-layout.md.
QJsonDocument RemoteControl::cmdProjectSettings(const QJsonObject &req) {
    const QString rootCanonical = resolveRootCanonical(m_roots, req);
    if (rootCanonical.isEmpty())
        return psErr(QStringLiteral("bad_path"),
                     QStringLiteral("project_settings: no focused project"));

    const QString op = req.value(QStringLiteral("op")).toString();
    if (op != QLatin1String("detect") && op != QLatin1String("init")
        && op != QLatin1String("set") && op != QLatin1String("get")
        && op != QLatin1String("add") && op != QLatin1String("remove"))
        return psErr(QStringLiteral("bad_mode"),
                     QStringLiteral("project_settings: op must be get|detect|init|set|add|remove"));

    const QString settingsPath = rootCanonical + QStringLiteral("/.ants/project.json");
    if (op == QLatin1String("detect") || op == QLatin1String("get"))
        return psDescribe(rootCanonical, settingsPath, op);

    // ANTS-8105 — both come from the repository, and QSaveFile writes through a
    // link: a cloned project could aim this write at a file outside itself.
    for (const QString &path : {rootCanonical + QStringLiteral("/.ants"), settingsPath}) {
        if (QFileInfo(path).isSymLink()) {
            QJsonObject o = psErr(QStringLiteral("settings_linked"),
                QStringLiteral("project_settings: %1 is a link, so nothing was written; "
                               "replace it with a real file or folder").arg(path)).object();
            o[QStringLiteral("path")] = path;
            return QJsonDocument(o);
        }
    }

    // ANTS-2227 — dry_run preview for the write ops.
    const bool dryRun = req.value(QStringLiteral("dry_run")).toBool();

    // ANTS-8106 — one writer at a time from the read to the write, so two
    // sessions changing this file at once both land.
    std::optional<FileTurn> turn;
    if (!dryRun) turn.emplace(QStringLiteral("file-turns"), settingsPath);
    if (turn && !turn->held()) {
        QJsonObject o = psErr(QStringLiteral("file_busy"),
            QStringLiteral("project_settings: another call is writing this project's settings; "
                           "retry shortly")).object();
        o[QStringLiteral("retry_after_ms")] = 250;
        return QJsonDocument(o);
    }

    // Recognised keys → a `changes` object (a present JSON-null is retained so
    // set can clear a key — INV-8). Without the set-only keys here they would
    // fall into applyWrite()'s unknown-key passthrough, never validated.
    const QStringList accepted = psLayoutKeys() + psSetOnlyKeys();
    QJsonObject changes;
    ants::copyPresentKeys(req, changes, accepted);

    // ---- init (create only, no clobber) ----
    if (op == QLatin1String("init")) {
        if (QFileInfo::exists(settingsPath)) {
            QJsonObject o;
            o[QStringLiteral("ok")]    = false;
            o[QStringLiteral("code")]  = QStringLiteral("settings_exists");
            o[QStringLiteral("error")] = QStringLiteral(
                "project_settings: .ants/project.json already exists (use op:set to update)");
            o[QStringLiteral("path")]  = settingsPath;
            return QJsonDocument(o);
        }
        // Explicit keys suppress the detector. A detected block is validated
        // exactly as explicit keys are (ANTS-3588, § 2.3): detect existence-
        // checked each path, so this is a formality unless one vanished
        // (TOCTOU) → bad_path.
        QJsonObject toApply = changes;
        if (toApply.isEmpty()) {
            const ProjectSettings::Suggestion sug = ProjectSettings::detect(rootCanonical);
            toApply = psProposedLayout(sug);
            if (toApply.isEmpty()) {             // nothing to do is not an error
                QJsonObject o;
                o[QStringLiteral("ok")]       = true;
                o[QStringLiteral("written")]  = false;
                o[QStringLiteral("reason")]   = sug.reason.isEmpty()
                    ? QStringLiteral("layout already standard; nothing to write")
                    : sug.reason;
                return psWithUndeclared(QJsonDocument(o), rootCanonical, {});
            }
        }
        QString ec, ek, ev;
        const auto merged = ProjectSettings::applyWrite(
            QJsonObject{}, toApply, rootCanonical, &ec, &ek, &ev);
        if (!merged)
            return psErr(ec, QStringLiteral("project_settings: invalid %1=%2").arg(ek, ev));
        return psWithUndeclared(psWrite(rootCanonical, settingsPath, *merged, dryRun),
                                rootCanonical, merged->keys());
    }

    // ---- set / add / remove (merge preserves unknown keys) ----
    QJsonObject existing;
    if (const QJsonDocument bad = psStored(settingsPath, &existing); !bad.isNull()) return bad;
    // ANTS-4978 — `note` records WHY the settings are what they are. It is
    // written as `_comment`, which load() and applyWrite() already pass over
    // as an unknown key; an empty string clears it.
    if (req.contains(QStringLiteral("note"))) {
        const QJsonValue n = req.value(QStringLiteral("note"));
        if (!n.isString())
            return psErr(QStringLiteral("bad_args"),
                         QStringLiteral("project_settings: note must be a string"));
        const QString text = n.toString().trimmed();
        changes[QStringLiteral("_comment")] =
            text.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(text);
    }
    if (changes.isEmpty())
        return psErr(QStringLiteral("bad_args"),
                     QStringLiteral("project_settings %1: supply at least one of %2")
                         .arg(op, accepted.join(QLatin1Char('/'))));
    QString ec, ek, ev;
    const bool wholeValues = op == QLatin1String("set");
    const auto merged = wholeValues
        ? ProjectSettings::applyWrite(existing, changes, rootCanonical, &ec, &ek, &ev)
        : ProjectSettings::applyListEdit(existing, changes,
                                         op == QLatin1String("add") ? ProjectSettings::ListEdit::Add
                                                                    : ProjectSettings::ListEdit::Remove,
                                         rootCanonical, &ec, &ek, &ev);
    if (!merged)
        return psErr(ec, QStringLiteral("project_settings: invalid %1=%2").arg(ek, ev));
    if (!wholeValues && *merged == existing) {
        QJsonObject o{
            {QStringLiteral("ok"), true}, {QStringLiteral("written"), false},
            {QStringLiteral("path"), settingsPath}, {QStringLiteral("settings"), existing},
            {QStringLiteral("reason"), op == QLatin1String("add")
                 ? QStringLiteral("every entry was already there")
                 : QStringLiteral("no such entry was there")}};
        if (dryRun) {
            o[QStringLiteral("dry_run")]     = true;
            o[QStringLiteral("would_write")] = false;
        }
        return QJsonDocument(o);
    }
    return psWrite(rootCanonical, settingsPath, *merged, dryRun);
}


// ANTS-7182 — a Python project's version: `version` in pyproject.toml's
// [project] table, else in its [tool.poetry] table. The file is read table by
// table, so another table's `version` key is never taken.
static QString pyprojectVersion(const QString &rootCanonical) {
    const auto check = PathValidation::validatePath(
        QStringLiteral("pyproject.toml"), rootCanonical, QStringLiteral("doc_lint"),
        QStringLiteral("version_source"));
    if (check.bad || check.resolved.isEmpty()) return {};
    QFile f(check.resolved);
    if (!f.open(QIODevice::ReadOnly)) return {};
    static const QRegularExpression header(QStringLiteral(R"(^\s*\[\[?\s*([^\[\]]+?)\s*\]\]?)"));
    static const QRegularExpression key(QStringLiteral(R"(^\s*version\s*=\s*["']([^"']+)["'])"));
    QHash<QString, QString> byTable;
    QString table;
    for (const QString &line : QString::fromUtf8(f.read(1 << 20)).split(QLatin1Char('\n'))) {
        if (const auto h = header.match(line); h.hasMatch()) {
            table = h.captured(1);
        } else if (const auto k = key.match(line); k.hasMatch() && !byTable.contains(table)) {
            byTable.insert(table, k.captured(1).trimmed());
        }
    }
    const QString pep621 = byTable.value(QStringLiteral("project"));
    return pep621.isEmpty() ? byTable.value(QStringLiteral("tool.poetry")) : pep621;
}

// ANTS-8137 — a Node project's version: package.json's top-level `version`.
// 0.0.0 marks a package nobody publishes, not a version its documents state.
static QString packageJsonVersion(const QString &rootCanonical) {
    const auto check = PathValidation::validatePath(
        QStringLiteral("package.json"), rootCanonical, QStringLiteral("doc_lint"),
        QStringLiteral("version_source"));
    if (check.bad || check.resolved.isEmpty()) return {};
    QFile f(check.resolved);
    if (!f.open(QIODevice::ReadOnly)) return {};
    const QString v = QJsonDocument::fromJson(f.read(1 << 20)).object()
                          .value(QStringLiteral("version")).toString().trimmed();
    return v == QLatin1String("0.0.0") ? QString() : v;
}

// ANTS-5506 — doc_facts' version truth (spec § 2.6). `.claude/bump.json` wins
// because it is the recipe the release tooling bumps from; the root
// CMakeLists.txt's project(... VERSION ...) is the fallback, then
// pyproject.toml (ANTS-7182), then package.json (ANTS-8137). None → empty, and
// version_drift reports itself unavailable rather than guessing.
static QString docLintProjectVersion(const QString &rootCanonical) {
    const QDir root(rootCanonical);
    const auto firstMatch = [&rootCanonical](const QString &rel,
                                             const QString &pattern) -> QString {
        const QRegularExpression re = VersionCheck::versionRegex(pattern);
        if (rel.isEmpty() || !re.isValid()) return {};
        // The source must stay inside the project: bump.json is repository
        // content, and a `../` path would read an arbitrary file.
        const auto check = PathValidation::validatePath(
            rel, rootCanonical, QStringLiteral("doc_lint"),
            QStringLiteral("version_source"));
        if (check.bad || check.resolved.isEmpty()) return {};
        QFile f(check.resolved);
        if (!f.open(QIODevice::ReadOnly)) return {};
        const QRegularExpressionMatch m =
            re.match(QString::fromUtf8(f.read(1 << 20)));
        if (!m.hasMatch()) return {};
        return (re.captureCount() >= 1 ? m.captured(1) : m.captured(0)).trimmed();
    };

    QFile bump(root.filePath(QStringLiteral(".claude/bump.json")));
    if (bump.open(QIODevice::ReadOnly)) {
        const QJsonObject b = QJsonDocument::fromJson(bump.read(1 << 20)).object();
        const QString v = firstMatch(b.value(QStringLiteral("version_source")).toString(),
                                     b.value(QStringLiteral("version_pattern")).toString());
        if (!v.isEmpty()) return v;
    }
    const QString cmake = firstMatch(
        QStringLiteral("CMakeLists.txt"),
        QStringLiteral(R"(project\s*\([^)]*\bVERSION\s+([0-9]+\.[0-9]+\.[0-9]+))"));
    if (!cmake.isEmpty()) return cmake;
    const QString python = pyprojectVersion(rootCanonical);
    return python.isEmpty() ? packageJsonVersion(rootCanonical) : python;
}

// ANTS-5294 — staged:true's document set and texts (spec § 2.7). Either the
// return is a refusal, or `relDocs` holds every staged *.md at or under one of
// `scopes` (empty: the whole project) and `texts` holds each one's index copy. The
// refusal order is the spec's, and ANTS-3662's: a git that cannot run, then
// the work-tree probe, then the listing and the shows. A failed listing is
// never an empty set, which would read as a clean commit.
static QJsonObject docLintReadStaged(const QString &root, const QStringList &scopes,
                                     qint64 maxDocBytes, QStringList *relDocs,
                                     QHash<QString, QString> *texts) {
    if (QJsonObject r = lintWorkTreeRefusal(
            "doc_lint", root, QStringLiteral("staged:true needs"));
        !r.isEmpty())
        return r;

    // --no-renames keeps a staged rename as an addition; -z keeps a non-ASCII
    // name unquoted.
    const GitWrap::Result list = GitWrap::run(
        root, {QStringLiteral("diff"), QStringLiteral("--cached"),
               QStringLiteral("--name-only"), QStringLiteral("-z"),
               QStringLiteral("--no-renames"), QStringLiteral("--diff-filter=ACM"),
               QStringLiteral("--relative")});
    if (lintGitBroken(list) || list.exitCode != 0 || list.stdoutTruncated)
        return lintGitFailed("doc_lint", QStringLiteral("diff --cached"), list);

    const auto inScope = [&](const QString &rel) {
        return scopes.isEmpty()
            || std::any_of(scopes.cbegin(), scopes.cend(), [&](const QString &s) {
                   return rel == s || rel.startsWith(s + QLatin1Char('/'));
               });
    };
    for (const QByteArray &name : list.stdoutBytes.split('\0')) {
        const QString rel = QString::fromUtf8(name);
        if (!rel.endsWith(QLatin1String(".md"), Qt::CaseInsensitive)) continue;
        if (!inScope(rel)) continue;
        *relDocs << rel;
    }
    relDocs->sort();

    // One byte past the cap, so the engine sees an oversize blob and skips it
    // as too_large rather than checking a cut copy.
    for (const QString &rel : std::as_const(*relDocs)) {
        const GitWrap::Result show = GitWrap::run(
            root, {QStringLiteral("show"), QStringLiteral(":./") + rel},
            static_cast<int>(maxDocBytes) + 1);
        if (lintGitBroken(show) || show.exitCode != 0)
            return lintGitFailed("doc_lint", QStringLiteral("show"), show);
        texts->insert(rel, QString::fromUtf8(show.stdoutBytes));
    }
    return {};
}

// doc_lint's `path` and `paths`, validated: the paths as given, and the
// project-relative `scopes` staged:true filters git's list by (empty: all of it).
// Returns the refusal, or nothing when the run may go on.
static std::optional<QJsonDocument> docLintPathArgs(const QJsonObject &req,
                                                    const QString &rootCanonical,
                                                    QStringList *rawPathsOut,
                                                    QStringList *scopesOut) {
    QStringList &rawPaths = *rawPathsOut;
    QStringList &scopes   = *scopesOut;
    // ANTS-7920 — `paths` wins over `path`, as in doc_integrity. Malformed or
    // empty it refuses: ignored, the run would check the default folder.
    const QJsonValue pathsArg = req.value(QStringLiteral("paths"));
    bool pathsGood = pathsArg.isArray() && !pathsArg.toArray().isEmpty();
    for (const auto elems = pathsArg.toArray(); const QJsonValue &v : elems) {
        rawPaths << v.toString().trimmed();
        pathsGood = pathsGood && !rawPaths.last().isEmpty();
    }
    if (!pathsArg.isUndefined() && !pathsGood)
        return QJsonDocument(mcp::refusal(QStringLiteral("bad_args"),
            QStringLiteral("doc_lint: paths must be a non-empty array of paths")));
    const QString pathField = pathsArg.isUndefined() ? QStringLiteral("path")
                                                     : QStringLiteral("paths");
    if (pathsArg.isUndefined())
        if (const QString p = req.value(QStringLiteral("path")).toString(); !p.isEmpty())
            rawPaths << p;

    const QDir rootDir(rootCanonical);
    bool wholeProject = false;
    for (const QString &p : std::as_const(rawPaths)) {
        const auto check = PathValidation::validatePath(
            p, rootCanonical, QStringLiteral("doc_lint"), pathField);
        if (check.bad) return QJsonDocument(check.err);  // root-escape → bad_path
        // `resolved` is empty for a path absent from disk, which a staged-only
        // path can be; the joined form is already known to stay in the root.
        const QString rel = rootDir.relativeFilePath(
            check.resolved.isEmpty() ? rootDir.filePath(p) : check.resolved);
        if (rel == QLatin1String(".")) wholeProject = true;
        scopes << rel;
    }
    if (wholeProject) scopes.clear();
    return std::nullopt;
}

// ANTS-3663 — doc_lint: the deterministic doc checkers (DocLint::checkNames())
// in ONE call, over one enumeration and one shared read, so a review pre-pass
// costs one call rather than one per checker, each re-walking the same tree.
// caller_cwd Required. `path` routes through PathValidation and then the SAME
// enumeration doc_integrity uses. Engine: DocLint::run. See
// docs/specs/ANTS-3663-doc-lint-every-deterministic-doc.md.
//
// DELIBERATELY ABSENT FROM isEtagSupportedTool, and this is not an oversight to
// be tidied up by symmetry with the checker verbs it bundles (INV-13). The
// short-circuit runs AFTER the handler and hashes what it produced, so once
// ANTS-3669 adds the write path a matching etag_match would report a COMPLETED
// repair as "unchanged" — files moved on disk and the envelope says nothing
// did. There is one registration entry, so the exclusion cannot be phased in
// later; it ships unconditional from the first version. No `etag_match`
// property either.
QJsonDocument RemoteControl::cmdDocLint(const QJsonObject &req) {
    const QString rootCanonical = resolveRootOrGlobal(m_roots, req);  // ANTS-6885
    // The path half of docVerbRefusal is below: a staged-only path is absent
    // from disk by design, so it is not refused not_found here.
    if (QJsonDocument r = docVerbRefusal(QStringLiteral("doc_lint"), rootCanonical, {});
        !r.isNull())
        return r;
    QStringList rawPaths, scopes;
    if (auto r = docLintPathArgs(req, rootCanonical, &rawPaths, &scopes)) return *r;
    QStringList kinds;
    if (auto r = docKindsArg(req, QStringLiteral("doc_lint"), &kinds)) return *r;

    // An unknown name REFUSES rather than reading as "all of them". Silently
    // running the other checks for a caller who asked for a missing one
    // returns a clean report about a question nobody answered.
    QSet<QString> checks;
    for (const auto elems = req.value(QStringLiteral("checks")).toArray();
         const QJsonValue &v : elems) {
        const QString n = v.toString();
        if (!DocLint::checkNames().contains(n)) {
            QJsonObject bad;
            bad[QStringLiteral("ok")]    = false;
            bad[QStringLiteral("code")]  = QStringLiteral("bad_args");
            bad[QStringLiteral("error")] =
                QStringLiteral("doc_lint: unknown check \"%1\"").arg(n.left(64));
            bad[QStringLiteral("accepted")] =
                QJsonArray::fromStringList(DocLint::checkNames());
            return QJsonDocument(bad);
        }
        checks.insert(n);
    }

    // ANTS-3669 — the write half. dry_run WITHOUT fix refuses rather than
    // quietly answering: the fix keys are absent under fix:false, so a
    // silently-accepted preview returns exactly the envelope of a plain read,
    // and a caller who mistyped the pair would read "nothing to repair" where
    // the truth is "never asked to repair".
    const bool wantFix = req.value(QStringLiteral("fix")).toBool();
    const bool dryRun  = req.value(QStringLiteral("dry_run")).toBool();
    if (dryRun && !wantFix) {
        QJsonObject bad;
        bad[QStringLiteral("ok")]    = false;
        bad[QStringLiteral("code")]  = QStringLiteral("bad_args");
        bad[QStringLiteral("error")] =
            QStringLiteral("doc_lint: dry_run requires fix:true");
        return QJsonDocument(bad);
    }

    // ANTS-5294 — the repair would patch the worktree from findings about the
    // index copy. Refused before any git runs.
    const bool staged = req.value(QStringLiteral("staged")).toBool();
    if (staged && wantFix)
        return QJsonDocument(mcp::refusal(QStringLiteral("bad_mode_combo"),
            QStringLiteral("doc_lint: staged:true and fix:true are exclusive")));

    // ANTS-5293 — "path" is today's rule; "auto" reads each document's Genre:
    // line. Anything else refuses: a typo must not read as the default.
    const QString genreMode =
        req.value(QStringLiteral("genre")).toString(QStringLiteral("path"));
    if (genreMode != QLatin1String("path") && genreMode != QLatin1String("auto")) {
        QJsonObject bad;
        bad[QStringLiteral("ok")]    = false;
        bad[QStringLiteral("code")]  = QStringLiteral("bad_args");
        bad[QStringLiteral("error")] =
            QStringLiteral("doc_lint: genre must be \"path\" or \"auto\"");
        return QJsonDocument(bad);
    }

    // ANTS-7298 — `max_doc_bytes` raises the per-document read cap (a
    // generated ROADMAP.md is past the default); `exclude` drops documents
    // from the walk by path glob, `*` crossing `/`. Malformed, each refuses:
    // ignored, the run would be capped or unfiltered and still read as an answer.
    constexpr qint64 kMaxDocBytesCeiling = 64LL * 1024 * 1024;
    const QJsonValue maxBytesArg = req.value(QStringLiteral("max_doc_bytes"));
    if (!maxBytesArg.isUndefined()
        && (!maxBytesArg.isDouble() || maxBytesArg.toDouble() < 1
            || maxBytesArg.toDouble() > double(kMaxDocBytesCeiling)))
        return QJsonDocument(mcp::refusal(QStringLiteral("bad_args"),
            QStringLiteral("doc_lint: max_doc_bytes takes 1 to %1").arg(kMaxDocBytesCeiling)));
    DocDedup::Options exclude;  // only its excludedPathGlobs is read
    if (auto r = docExcludeArg(req, QStringLiteral("doc_lint"), &exclude)) return *r;

    const QString docsDir  = docsDirOf(rootCanonical);
    const QString specsDir = ProjectSettings::specsDirOf(rootCanonical);
    DocLint::Options opts;
    if (!maxBytesArg.isUndefined()) opts.walk.maxDocBytes = qint64(maxBytesArg.toDouble());
    bool walkCut = false;
    QStringList relDocs;
    if (staged) {
        const QJsonObject err = docLintReadStaged(rootCanonical, scopes,
                                                  opts.walk.maxDocBytes, &relDocs,
                                                  &opts.walk.textByRel);
        if (!err.isEmpty()) return QJsonDocument(err);
    } else {
        for (const QString &p : std::as_const(rawPaths))
            if (!QFileInfo::exists(QDir(rootCanonical).filePath(p)))
                return QJsonDocument(docPathNotFound(QStringLiteral("doc_lint"), p));
        relDocs = rawPaths.isEmpty()
            ? docIntegrityEnumerate(rootCanonical, {}, docsDir, &walkCut)
            : docIntegrityEnumerateMany(rootCanonical, rawPaths, docsDir, &walkCut);
    }
    const qsizetype walked = relDocs.size();
    if (!exclude.excludedPathGlobs.isEmpty())
        relDocs.removeIf([&](const QString &rel) { return DocDedup::isExcludedPath(rel, exclude); });

    opts.rootCanonical = rootCanonical;
    opts.specsDirRel   = specsDir;
    opts.genreAuto     = genreMode == QLatin1String("auto");
    opts.checks        = checks;
    opts.fix           = wantFix;
    opts.dryRun        = dryRun;

    // The four injected inputs § 2.5 enumerates. A composer that drops them does
    // not fail — it produces the verb-name false-positive flood ANTS-3661's own
    // loops removed, and a sections_checked:false that reads as a missing
    // standard rather than a missing pass-through.
    opts.symbols.rootCanonical = rootCanonical;
    opts.symbols.excludedNames =
        docSymbolsExcludedNames(rootCanonical, m_mcpVerbVocabularyProvider);
    opts.symbols.literalUses = docSymbolsLiteralUses(rootCanonical);
    opts.spec = specLintProjectOptions(rootCanonical, nullptr);
    // ANTS-6637 — the numbering scheme spec_lint reads, so a project-global
    // INV number a sibling spec owns is no gap here either.
    if (opts.checks.isEmpty() || opts.checks.contains(QStringLiteral("spec_lint")))
        opts.spec.siblingInvNumbers =
            specLintSiblingInvNumbers(rootCanonical, specsDir, opts.walk, &walkCut);

    // ANTS-7867 — doc_citations' page caps bound a reply; this verb pages its
    // own, so a cap here would only make the counts a floor.
    opts.citations.maxCitations = std::numeric_limits<int>::max();
    opts.citations.maxBytes     = std::numeric_limits<int>::max();

    opts.dedup.excludedPathGlobs = DocDedup::generatedPathGlobs();
    const auto excludedHeadings =
        DocDedup::excludedHeadingsArg(req.value(QStringLiteral("exclude_headings")));
    if (!excludedHeadings)
        return QJsonDocument(mcp::refusal(QStringLiteral("bad_args"),
            QStringLiteral("doc_lint: exclude_headings must be an array of non-blank heading texts")));
    opts.dedup.excludedHeadings = *excludedHeadings;

    // ANTS-5506 — doc_facts' two inputs. The provider returns a COPY the
    // tools/list handler published under a mutex: this runs on a worker, and
    // the schema map itself belongs to the GUI thread (spec § 2.6).
    if (opts.checks.isEmpty() || opts.checks.contains(QStringLiteral("doc_facts"))) {
        opts.projectVersion = docLintProjectVersion(rootCanonical);
        if (m_mcpVerbArgsProvider) opts.verbArgs = m_mcpVerbArgsProvider();
    }

    const int maxFindings =
        qBound(1, req.value(QStringLiteral("max_findings")).toInt(500), 5000);
    QJsonObject out = docLintBuildResponse(DocLint::run(relDocs, opts),
                                           maxFindings, wantFix, dryRun, kinds);
    // ANTS-5623 — a cut walk may have missed a document; say so.
    if (walkCut) out[QStringLiteral("walk_truncated")] = true;
    if (req.contains(QStringLiteral("exclude")))
        out[QStringLiteral("excluded")] = int(walked - relDocs.size());
    return QJsonDocument(out);
}

// ANTS-3663 — pure: engine output → the response object.
//
// The cap is applied AFTER the engine's total sort and `counts` is computed
// BEFORE it, so the retained page is a deterministic prefix and raising the cap
// only ever appends. A cap applied during collection also returns N findings and
// also sets the flag, and only a comparison against the uncapped run tells the
// two apart.
QJsonObject RemoteControl::docLintBuildResponse(const DocLint::Result &result,
                                                int maxFindings, bool fix,
                                                bool dryRun, const QStringList &kinds) {
    QJsonObject o;
    o[QStringLiteral("ok")] = true;

    // Over the WHOLE list, before any cap: a consumer that caps first describes
    // the page rather than the run.
    o[QStringLiteral("counts")] = DocFinding::countsByVerbAndKind(result.findings);

    QList<DocFinding::Finding> page = findingsOfKinds(result.findings, kinds);
    // A kind the run never found is either clean or mistyped; the caller, who
    // has `counts`, can tell.
    QJsonArray unmatched;
    for (const QString &k : kinds)
        if (std::none_of(page.cbegin(), page.cend(),
                         [&](const DocFinding::Finding &f) { return f.kind == k; }))
            unmatched.append(k);
    if (!unmatched.isEmpty()) o[QStringLiteral("kinds_unmatched")] = unmatched;
    bool capped = false;
    if (maxFindings > 0 && page.size() > maxFindings) {
        page = page.mid(0, maxFindings);
        capped = true;
    }
    o[QStringLiteral("findings")] = DocFinding::toJson(page);

    // Always present, empty rather than absent: a caller distinguishing "clean"
    // from "malformed" needs them unconditionally.
    o[QStringLiteral("checked_docs")] = QJsonArray::fromStringList(result.checkedDocs);
    o[QStringLiteral("checks_run")]   = QJsonArray::fromStringList(result.checksRun);

    // One flag, two causes: max_findings elided findings, OR a cap elided a
    // document. Both mean this response does not describe the whole tree.
    if (capped || result.truncated) o[QStringLiteral("truncated")] = true;

    // ANTS-5293 — the genre each document was judged as, and the declared
    // words the table did not know. Both empty under genre:"path".
    const auto toObj = [](const QMap<QString, QString> &m) {
        QJsonObject obj;
        for (auto it = m.cbegin(); it != m.cend(); ++it) obj[it.key()] = it.value();
        return obj;
    };
    if (!result.genres.isEmpty())
        o[QStringLiteral("genres")] = toObj(result.genres);
    if (!result.unknownGenres.isEmpty())
        o[QStringLiteral("genre_unknown")] = toObj(result.unknownGenres);

    // ANTS-7816 — always present: [] reads "every document was read and
    // every check finished", which absence could not say.
    {
        QJsonArray arr;
        for (const DocLint::Skip &s : result.skipped)
            arr.append(QJsonObject{{QStringLiteral("file"), s.file},
                                   {QStringLiteral("reason"), s.reason}});
        o[QStringLiteral("skipped")] = arr;
    }
    {
        QJsonArray arr;
        for (const DocLint::CheckError &e : result.checkErrors) {
            QJsonObject row{{QStringLiteral("verb"), e.verb},
                            {QStringLiteral("file"), e.file},
                            {QStringLiteral("reason"), e.reason}};
            if (!e.detail.isEmpty()) row[QStringLiteral("detail")] = e.detail;
            arr.append(row);
        }
        o[QStringLiteral("check_errors")] = arr;
    }

    // doc_dedup's structured payload, hoisted whole. Hoisting only pairs hands
    // the caller the ungrouped output clustering was added to prevent. Unlike
    // doc_dedup, doc_lint omits each key when it is empty.
    if (wantsPairs(kinds) && !result.pairs.isEmpty())
        o[QStringLiteral("pairs")] = docDedupPairsJson(result.pairs);
    if (wantsPairs(kinds) && !result.clusters.isEmpty())
        o[QStringLiteral("clusters")] = docDedupClustersJson(result.clusters);

    // check_stats: an entry per checker that RAN. The per-check envelopes are
    // gone, so a value a checker would have returned at its own top level needs
    // a route here or it is lost.
    QJsonObject stats;
    const QStringList &run = result.checksRun;
    if (run.contains(QStringLiteral("doc_citations")))
        stats[QStringLiteral("doc_citations")] = QJsonObject{
            {QStringLiteral("unparsed_total"), result.stats.unparsedTotal},
            {QStringLiteral("unresolved_total"), result.stats.unresolvedTotal},   // ANTS-7812
            {QStringLiteral("examples_suppressed"), result.stats.examplesSuppressed}};
    if (run.contains(QStringLiteral("doc_symbols"))) {
        // ANTS-7848 — the names `counts.unresolved` holds that are no finding.
        constexpr int kMaxNames = 50;
        const auto &names = result.stats.unresolvedBare;
        QJsonArray bare;
        for (const DocLint::UnresolvedName &n : names.mid(0, kMaxNames))
            bare.append(QJsonObject{{QStringLiteral("symbol"), n.symbol},
                                    {QStringLiteral("doc"), n.file},
                                    {QStringLiteral("doc_line"), n.line}});
        // A NESTED counts object, not dotted keys: it is doc_symbols' own
        // shape, and flattening would collide by name with this envelope's
        // top-level `counts`, which holds findings per verb per kind.
        stats[QStringLiteral("doc_symbols")] = QJsonObject{
            {QStringLiteral("counts"),
             QJsonObject{{QStringLiteral("total"), result.stats.symbolsTotal},
                         {QStringLiteral("resolved"), result.stats.symbolsResolved},
                         {QStringLiteral("unresolved"), result.stats.symbolsUnresolved},
                         {QStringLiteral("not_checked"), result.stats.symbolsNotChecked},
                         {QStringLiteral("referenced"), result.stats.symbolsReferenced}}},
            // ANTS-4917 — distinct names, and how many of them were looked up.
            {QStringLiteral("needles_total"), result.stats.symbolNeedlesTotal},
            {QStringLiteral("needles_checked"), result.stats.symbolNeedlesChecked},
            {QStringLiteral("unresolved_bare"), bare},
            {QStringLiteral("unresolved_bare_total"), int(names.size())},
            {QStringLiteral("truncated"), result.stats.symbolsTruncated}};
    }
    if (run.contains(QStringLiteral("spec_lint"))) {
        QJsonObject lineCount;
        for (auto it = result.stats.lineCount.cbegin();
             it != result.stats.lineCount.cend(); ++it)
            lineCount[it.key()] = it.value();
        QJsonObject specStats{
            {QStringLiteral("sections_checked"), result.stats.sectionsChecked},
            {QStringLiteral("line_count"), lineCount},
            {QStringLiteral("truncated"), result.stats.specLintTruncated}};
        QJsonObject siblingTests;   // ANTS-5017
        for (auto it = result.stats.siblingTests.cbegin();
             it != result.stats.siblingTests.cend(); ++it)
            siblingTests[it.key()] = it.value();
        if (!siblingTests.isEmpty())
            specStats[QStringLiteral("sibling_tests")] = siblingTests;
        stats[QStringLiteral("spec_lint")] = specStats;
    }
    if (run.contains(QStringLiteral("doc_dedup")))
        // RUN-scoped, taken verbatim. Summing these across documents would
        // multiply each by the document count.
        stats[QStringLiteral("doc_dedup")] = QJsonObject{
            {QStringLiteral("passages_total"), result.stats.passagesTotal},
            {QStringLiteral("passages_compared"), result.stats.passagesCompared},
            {QStringLiteral("truncated"), result.stats.dedupTruncated},
            {QStringLiteral("sections_excluded"), result.stats.sectionsExcluded},
            {QStringLiteral("trailers_excluded"), result.stats.trailersExcluded}};
    if (run.contains(QStringLiteral("doc_facts"))) {
        // ANTS-5506 — the two flags are ALWAYS present when doc_facts ran:
        // without them a clean run and one with nothing to compare against
        // (no version, no schema yet) are the same envelope.
        QJsonObject facts{
            {QStringLiteral("version_claims_checked"), result.stats.versionClaimsChecked},
            {QStringLiteral("verb_calls_checked"), result.stats.verbCallsChecked},
            {QStringLiteral("version_unavailable"), result.stats.versionUnavailable},
            {QStringLiteral("schema_unavailable"), result.stats.schemaUnavailable}};
        // ANTS-7875 — the projects this reads for itself are docLintProjectVersion's.
        if (result.stats.versionUnavailable)
            facts[QStringLiteral("version_hint")] = QStringLiteral(
                "no project version found, so version claims were not checked. Name the file "
                "that holds it in .claude/bump.json: version_source is its path, "
                "version_pattern a regular expression capturing the version.");
        stats[QStringLiteral("doc_facts")] = facts;
    }
    if (!stats.isEmpty()) o[QStringLiteral("check_stats")] = stats;
    if (const QString hint = missingSectionHint(result.findings); !hint.isEmpty())
        o[QStringLiteral("missing_section_hint")] = hint;

    // ---- ANTS-3669: the fix keys ------------------------------------------
    // ABSENT under fix:false, never zero. "Nothing needed repairing" and "you
    // never asked me to repair" are different answers, and a caller reading a
    // stored envelope has only these keys to tell them apart. Under fix:true
    // they are present even when empty, which is what makes the zero readable.
    //
    // NEITHER IS PAGED BY max_findings (INV-15). That cap describes the
    // findings PAGE; letting it bound the repairs would silently make the
    // number of documents written depend on a display argument.
    if (fix) {
        // EXACTLY the four fields § 2.3 names, not DocFinding::toJson's six.
        // This array reports what was repaired; it is not a description of the
        // edit and not a join key. A caller reconciling against findings[]
        // matches on these four and, where two agree on all of them, in order —
        // both arrays are totally ordered by INV-7.
        QJsonArray fixedArr;
        for (const DocFinding::Finding &f : result.fixed)
            fixedArr.append(QJsonObject{{QStringLiteral("verb"), f.verb},
                                        {QStringLiteral("kind"), f.kind},
                                        {QStringLiteral("file"), f.file},
                                        {QStringLiteral("line"), f.line}});
        o[QStringLiteral("fixed")]         = fixedArr;
        o[QStringLiteral("files_written")] = result.filesWritten;
        // Echoed so a caller reading a stored envelope can tell a preview from
        // a run that really wrote. Under dry_run files_written is the would-be
        // count, which is the point: the two envelopes must agree (INV-12).
        if (dryRun) o[QStringLiteral("dry_run")] = true;
        if (!result.fixErrors.isEmpty()) {
            QJsonArray arr;
            for (const DocLint::FixError &e : result.fixErrors)
                arr.append(QJsonObject{{QStringLiteral("file"), e.file},
                                       {QStringLiteral("reason"), e.reason}});
            o[QStringLiteral("fix_errors")] = arr;
        }
    }

    return o;
}

// Uncapped: a cut list would read as a scan of the whole tree. A failure leaves
// it empty, which each seam below names in `skipped`.
static QStringList gitTrackedFiles(const QString &root) {
    const GitWrap::Result git = GitWrap::run(root, {QStringLiteral("ls-files")}, -1);
    if (!git.started || git.exitCode != 0) return {};
    return QString::fromUtf8(git.stdoutBytes).split(QLatin1Char('\n'), Qt::SkipEmptyParts);
}

// ANTS-5510 — version_check. The seam (src/versioncheck.cpp) does everything
// below the root; what lives here is the root and git's file list.
QJsonDocument RemoteControl::cmdVersionCheck(const QJsonObject &req) {
    QJsonObject refusal;
    const QString cwd = ants::requiredCallerCwd(m_roots, req, QStringLiteral("version_check"), &refusal);
    if (cwd.isEmpty())
        return QJsonDocument(refusal);
    return QJsonDocument(VersionCheck::run(cwd, gitTrackedFiles(cwd)));
}

// ANTS-1108 — version_bump, over the same seam.
QJsonDocument RemoteControl::cmdVersionBump(const QJsonObject &req) {
    QJsonObject refusal;
    const QString cwd = ants::requiredCallerCwd(m_roots, req, QStringLiteral("version_bump"), &refusal);
    if (cwd.isEmpty())
        return QJsonDocument(refusal);
    const QJsonValue dryRun = req.value(QStringLiteral("dry_run"));
    if (!dryRun.isUndefined() && !dryRun.isBool())
        // Read as false, it would write the files.
        return QJsonDocument(mcp::refusal(QStringLiteral("bad_args"),
                                          QStringLiteral("version_bump: \"dry_run\" must be true or false")));
    return QJsonDocument(VersionCheck::bump(cwd, req.value(QStringLiteral("version")).toString(), dryRun.toBool()));
}

// ANTS-5515 — dependency_inventory, the same shape over its own seam.
QJsonDocument RemoteControl::cmdDependencyInventory(const QJsonObject &req) {
    QJsonObject refusal;
    const QString cwd = ants::requiredCallerCwd(m_roots, req, QStringLiteral("dependency_inventory"), &refusal);
    if (cwd.isEmpty())
        return QJsonDocument(refusal);
    return QJsonDocument(DependencyInventory::run(cwd, gitTrackedFiles(cwd)));
}
