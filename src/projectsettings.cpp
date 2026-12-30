// ANTS-2160 — per-project settings file loader. See projectsettings.h +
// docs/specs/ANTS-2160-per-project-ants-settings-file.md.

#include "projectsettings.h"

#include "codebaseindex.h"
#include "pathvalidation.h"
#include "quotationcheckverb.h"   // ANTS-5705 — globMatch
#include "roadmapfoldin.h"
#include "hostexec.h"   // ANTS-5527 — tools run on the host inside a Flatpak

#include <QDate>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QProcess>
#include <QRegularExpression>
#include <QSet>

#include <algorithm>

#include <unistd.h>

namespace ProjectSettings {

namespace {

// ANTS-6593 — every path key: its kind, which applyWrite() validates, and
// the conventional paths detect probes for it, in order. proposeAuxLayout(),
// splitUndeclared(), specsDirOf() and layoutKeys() all read this one table.
enum class PathKind { DirArray, Dir, File };
struct PathKey {
    const char *name;
    PathKind kind;
    const char *conventional[2];  // nullptr where a key has fewer
};
constexpr PathKey kPathKeys[] = {
    {"source_roots", PathKind::DirArray, {"src", nullptr}},
    {"test_roots",   PathKind::DirArray, {"tests", "test"}},
    {"docs_dir",     PathKind::Dir,      {"docs", nullptr}},
    {"specs_dir",    PathKind::Dir,      {"docs/specs", nullptr}},
    {"repo_root",    PathKind::Dir,      {nullptr, nullptr}},  // ANTS-5667 — set-only
    {"roadmap",      PathKind::File,     {"ROADMAP.md", nullptr}},
    {"changelog",    PathKind::File,     {"CHANGELOG.md", nullptr}},
};

const PathKey *findPathKey(const QString &name) {
    for (const PathKey &k : kPathKeys)
        if (name == QLatin1String(k.name)) return &k;
    return nullptr;
}

// The key's first conventional path; empty for a key with none.
QString conventionalPath(const QString &name) {
    const PathKey *k = findPathKey(name);
    return k && k->conventional[0] ? QString::fromLatin1(k->conventional[0]) : QString();
}

// A declared relative path is valid iff it is a non-blank string and
// stays inside the canonical root. isInsideProject canonicalises the
// candidate, so a root-escape OR a non-existent path (canonicalisation
// miss) both return false → dropped (INV-4/INV-5/INV-8). Returns the
// trimmed relative path on success.
std::optional<QString> validEntry(const QString &rootCanonical,
                                  const QJsonValue &v) {
    if (!v.isString()) return std::nullopt;          // null / number / etc.
    QString rel = v.toString().trimmed();
    if (rel.isEmpty()) return std::nullopt;          // empty / blank
    const QString candidate = rootCanonical + QLatin1Char('/') + rel;
    if (!PathValidation::isInsideProject(rootCanonical, candidate))
        return std::nullopt;
    return rel;
}

// A directory-array key (source_roots / test_roots): wrong-typed → nullopt;
// surviving entries kept; an array emptied by dropping → nullopt (INV-10).
std::optional<QStringList> parseDirArray(const QString &rootCanonical,
                                         const QJsonValue &v) {
    if (!v.isArray()) return std::nullopt;
    QStringList out;
    const QJsonArray arr = v.toArray();
    for (const QJsonValue &e : arr)
        if (auto ok = validEntry(rootCanonical, e)) out << *ok;
    if (out.isEmpty()) return std::nullopt;
    return out;
}

// ANTS-3771 § 2.5 — the declaration, under load()'s per-entry drop rule: an
// invalid member is DROPPED, never fatal, because an unreadable settings file
// must not take the roadmap down with it. A dropped member reads as undeclared
// and the existing fallback applies (INV-10).
//
// `prefix` is validated by the EXISTING RoadmapFoldIn::isValidIdPrefix()
// (ANTS-3492) rather than by a second grammar written here — the digit-led
// `3D_E` case is already correct there.
//
// `pattern` crosses a trust boundary: author-supplied text compiled into a
// regex and run over every bullet of a file that can be a megabyte. Two
// refusals, both dropping the member: over kIdFormatPatternMaxBytes, or does
// not compile. A pattern that does not compile is not a pattern.
std::optional<RoadmapParse::IdFormat> parseIdFormat(const QJsonValue &v) {
    if (!v.isObject()) return std::nullopt;
    const QJsonObject o = v.toObject();
    RoadmapParse::IdFormat fmt;

    const QJsonValue pv = o.value(QStringLiteral("prefix"));
    if (pv.isString()) {
        const QString pfx = pv.toString().trimmed();
        if (RoadmapFoldIn::isValidIdPrefix(pfx)) fmt.prefix = pfx;
    }

    const QJsonValue rv = o.value(QStringLiteral("pattern"));
    if (rv.isString()) {
        const QString pat = rv.toString();
        if (!pat.isEmpty() &&
            pat.toUtf8().size() <= RoadmapParse::kIdFormatPatternMaxBytes &&
            QRegularExpression(pat).isValid())
            fmt.pattern = pat;
    }

    // An object emptied by dropping becomes nullopt — the same rule
    // parseDirArray() applies to an array emptied by dropping (INV-10).
    if (!fmt.isDeclared()) return std::nullopt;
    return fmt;
}

// ANTS-5705 — a `generated` entry usable as a root-relative glob. A leading
// `!` would turn ripgrep's exclusion into an inclusion.
bool validGeneratedGlob(const QString &g) {
    return !g.isEmpty() && g.size() <= kGeneratedGlobMaxChars
        && !g.startsWith(QLatin1Char('!'))
        && !g.split(QLatin1Char('/')).contains(QStringLiteral(".."));
}

std::optional<QStringList> parseGenerated(const QJsonValue &v) {
    if (!v.isArray()) return std::nullopt;
    QStringList out;
    const QJsonArray arr = v.toArray();
    for (const QJsonValue &e : arr) {
        const QString g = e.toString().trimmed();
        if (validGeneratedGlob(g)) out << g;
    }
    if (out.isEmpty()) return std::nullopt;
    return out;
}

// ANTS-7977 — a string that is safe inside the regular expressions and the
// single-quoted shell words the audit builds, whoever wrote the file.
bool plainText(const QString &s, int maxChars) {
    if (s.isEmpty() || s.size() > maxChars || s != s.trimmed()) return false;
    return std::none_of(s.cbegin(), s.cend(), [](QChar c) {
        return !c.isPrint() || c == QLatin1Char('\'') || c == QLatin1Char('"')
            || c == QLatin1Char('\\') || c == QLatin1Char('`');
    });
}

// What is wrong with one audit entry, or empty: `{"path","by","at"}` for
// audit_skip, `{"checker","rule","by","at"}` for audit_quiet_rules.
QString auditEntryFault(const QString &key, const QJsonValue &v) {
    if (!v.isObject()) return QStringLiteral("not an object");
    const QJsonObject o = v.toObject();
    const bool skip = key == QLatin1String("audit_skip");
    const QStringList members = skip
        ? QStringList{QStringLiteral("path"), QStringLiteral("by"), QStringLiteral("at")}
        : QStringList{QStringLiteral("checker"), QStringLiteral("rule"), QStringLiteral("by"),
                      QStringLiteral("at")};
    for (const QString &m : members)
        if (!o.value(m).isString()) return QStringLiteral("%1 is missing or not a string").arg(m);
    for (auto it = o.begin(); it != o.end(); ++it)
        if (!members.contains(it.key())) return QStringLiteral("unknown member %1").arg(it.key());

    const QString by = o.value(QStringLiteral("by")).toString();
    // Only the owner may silence a rule.
    if (by != QLatin1String("owner") && !(skip && by == QLatin1String("claude")))
        return skip ? QStringLiteral("by must be owner or claude")
                    : QStringLiteral("by must be owner");
    const QString at = o.value(QStringLiteral("at")).toString();
    if (at.size() != 10 || !QDate::fromString(at, Qt::ISODate).isValid())
        return QStringLiteral("at must be a date, YYYY-MM-DD");
    if (skip) {
        const QString path = o.value(QStringLiteral("path")).toString();
        const QStringList parts = path.split(QLatin1Char('/'));
        const bool climbs = parts.contains(QStringLiteral("..")) || parts.contains(QStringLiteral("."));
        // "/" or "a//b" has an empty part before the last one.
        const bool gap = parts.mid(0, parts.size() - 1).contains(QString());
        if (!plainText(path, 512) || climbs || gap)
            return QStringLiteral("path must be relative to the project, with no . or .. part");
        return {};
    }
    static const QRegularExpression checker(QStringLiteral("^[a-z0-9][a-z0-9_.+-]{0,63}$"));
    if (!checker.match(o.value(QStringLiteral("checker")).toString()).hasMatch())
        return QStringLiteral("checker must be a program's name in lower case");
    if (!plainText(o.value(QStringLiteral("rule")).toString(), 128))
        return QStringLiteral("rule must be the checker's own name for the rule");
    return {};
}

// A language name of `languages`; whether any tool knows it is not asked here.
bool languageName(const QJsonValue &v) {
    static const QRegularExpression re(QStringLiteral("^[a-z][a-z0-9+#. -]{0,39}$"));
    return v.isString() && re.match(v.toString()).hasMatch();
}

QString languagesFault(const QJsonValue &v) {
    if (!v.isObject()) return QStringLiteral("not an object");
    const QJsonObject o = v.toObject();
    QSet<QString> seen;
    for (auto it = o.begin(); it != o.end(); ++it) {
        if (it.key() != QLatin1String("add") && it.key() != QLatin1String("remove"))
            return QStringLiteral("unknown member %1").arg(it.key());
        if (!it.value().isArray()) return QStringLiteral("%1 is not an array").arg(it.key());
        const QJsonArray names = it.value().toArray();
        for (const QJsonValue &n : names) {
            if (!languageName(n)) return QStringLiteral("not a lower-case language name");
            if (seen.contains(n.toString()))
                return QStringLiteral("%1 is listed twice").arg(n.toString());
            seen.insert(n.toString());
        }
    }
    return seen.isEmpty() ? QStringLiteral("names no language") : QString();
}

// ANTS-1108 — a command is shown before it runs, so a second line, which a
// one-line display would hide, is refused.
QString releaseFault(const QJsonValue &v) {
    if (!v.isObject()) return QStringLiteral("not an object");
    const QJsonObject o = v.toObject();
    for (const char *name : {"rehearse", "publish"}) {
        const QString command = o.value(QLatin1String(name)).toString().trimmed();
        if (command.isEmpty()) return QStringLiteral("%1 is missing").arg(QLatin1String(name));
        if (command.size() > kMaxReleaseCommandChars) return QStringLiteral("%1 is too long").arg(QLatin1String(name));
        for (const QChar ch : command)
            if (!ch.isPrint() || (ch.isSpace() && ch != QLatin1Char(' '))) return QStringLiteral("%1 holds a character that cannot be shown").arg(QLatin1String(name));
    }
    if (o.value(QStringLiteral("rehearse")).toString().trimmed() == o.value(QStringLiteral("publish")).toString().trimmed())
        return QStringLiteral("rehearse and publish are the same command");
    return o.size() == 2 ? QString() : QStringLiteral("unknown member");
}

QStringList parseAuditSkip(const QJsonValue &v) {
    QStringList out;
    const QJsonArray arr = v.toArray();
    for (const QJsonValue &e : arr) {
        if (out.size() == kMaxAuditEntries) break;
        if (auditEntryFault(QStringLiteral("audit_skip"), e).isEmpty())
            out << e.toObject().value(QStringLiteral("path")).toString();
    }
    return out;
}

QList<QuietRule> parseQuietRules(const QJsonValue &v) {
    QList<QuietRule> out;
    const QJsonArray arr = v.toArray();
    for (const QJsonValue &e : arr) {
        if (out.size() == kMaxAuditEntries) break;
        if (!auditEntryFault(QStringLiteral("audit_quiet_rules"), e).isEmpty()) continue;
        const QJsonObject o = e.toObject();
        out.append({o.value(QStringLiteral("checker")).toString(),
                    o.value(QStringLiteral("rule")).toString()});
    }
    return out;
}

QStringList parseLanguages(const QJsonValue &languages, const QString &member) {
    QStringList out;
    const QJsonArray arr = languages.toObject().value(member).toArray();
    for (const QJsonValue &n : arr)
        if (languageName(n) && !out.contains(n.toString())) out << n.toString();
    return out;
}

// The .gitattributes patterns whose line sets linguist-generated. A quoted
// pattern (one holding spaces) is skipped. A file over kMaxGitattributesBytes
// declares nothing.
QStringList gitattributesGenerated(const QString &rootCanonical) {
    QStringList out;
    QFile f(rootCanonical + QStringLiteral("/.gitattributes"));
    if (!f.open(QIODevice::ReadOnly)) return out;
    const QByteArray body = f.read(kMaxGitattributesBytes + 1);
    if (body.size() > kMaxGitattributesBytes) return out;
    static const QRegularExpression ws(QStringLiteral("\\s+"));
    const QStringList lines = QString::fromUtf8(body).split(QLatin1Char('\n'));
    for (const QString &raw : lines) {
        const QString line = raw.trimmed();
        if (line.isEmpty() || line.startsWith(QLatin1Char('#'))
            || line.startsWith(QLatin1Char('"')))
            continue;
        const QStringList words = line.split(ws, Qt::SkipEmptyParts);
        const bool marked = words.mid(1).contains(QStringLiteral("linguist-generated"))
            || words.mid(1).contains(QStringLiteral("linguist-generated=true"));
        if (marked && validGeneratedGlob(words.first())) out << words.first();
    }
    return out;
}

}  // namespace

QStringList generatedGlobs(const QString &rootCanonical) {
    if (rootCanonical.isEmpty()) return {};
    QStringList out = load(rootCanonical).generated.value_or(QStringList{});
    out += gitattributesGenerated(rootCanonical);
    out.removeDuplicates();
    return out.mid(0, kMaxGeneratedGlobs);
}

bool isGeneratedPath(const QString &relPath, const QStringList &globs) {
    const QStringList parts = relPath.split(QLatin1Char('/'), Qt::SkipEmptyParts);
    for (const QString &raw : globs) {
        QString g = raw;
        while (g.endsWith(QLatin1Char('/'))) g.chop(1);
        const bool anchored = g.contains(QLatin1Char('/'));
        if (g.startsWith(QLatin1Char('/'))) g.remove(0, 1);
        if (anchored) {
            if (QuotationCheck::globMatch(g, relPath)
                || QuotationCheck::globMatch(g + QStringLiteral("/**"), relPath))
                return true;
            continue;
        }
        for (const QString &part : parts)
            if (QuotationCheck::globMatch(g, part)) return true;
    }
    return false;
}

QStringList resolveRoots(const QString &rootCanonical,
                         const std::optional<QStringList> &declared,
                         const QString &fallback) {
    if (!declared) return {fallback};
    QStringList dirs;
    for (const QString &r : *declared)
        if (QDir(rootCanonical + QLatin1Char('/') + r).exists()) dirs << r;
    return dirs.isEmpty() ? QStringList{fallback} : dirs;
}

Settings load(const QString &rootCanonical) {
    Settings s;
    if (rootCanonical.isEmpty()) return s;

    QFile f(rootCanonical + QStringLiteral("/.ants/project.json"));
    if (!f.open(QIODevice::ReadOnly)) return s;       // absent / unreadable
    const QByteArray raw = f.read(kMaxFileBytes + 1);
    f.close();
    if (raw.size() > kMaxFileBytes) return s;         // ANTS-6509: too large

    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(raw, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject())
        return s;                                     // malformed / non-object

    const QJsonObject o = doc.object();
    s.sourceRoots = parseDirArray(rootCanonical, o.value(QStringLiteral("source_roots")));
    s.testRoots   = parseDirArray(rootCanonical, o.value(QStringLiteral("test_roots")));
    s.docsDir     = validEntry(rootCanonical, o.value(QStringLiteral("docs_dir")));
    s.roadmap     = validEntry(rootCanonical, o.value(QStringLiteral("roadmap")));
    s.changelog   = validEntry(rootCanonical, o.value(QStringLiteral("changelog")));
    s.specsDir    = validEntry(rootCanonical, o.value(QStringLiteral("specs_dir")));
    s.idFormat    = parseIdFormat(o.value(QStringLiteral("id_format")));  // ANTS-3771
    s.repoRoot    = validEntry(rootCanonical, o.value(QStringLiteral("repo_root")));  // ANTS-5667
    const QJsonValue tcc = o.value(QStringLiteral("spec_test_clause_coverage"));
    if (tcc.isBool()) s.specTestClauseCoverage = tcc.toBool();         // ANTS-4890
    const QJsonValue chrome = o.value(QStringLiteral("claude_chrome"));
    if (chrome.isBool()) s.claudeChrome = chrome.toBool();             // ANTS-5728
    s.generated   = parseGenerated(o.value(QStringLiteral("generated")));  // ANTS-5705
    // ANTS-7977
    s.auditSkip   = parseAuditSkip(o.value(QStringLiteral("audit_skip")));
    s.auditQuietRules = parseQuietRules(o.value(QStringLiteral("audit_quiet_rules")));
    const QJsonValue languages = o.value(QStringLiteral("languages"));
    s.languagesAdd    = parseLanguages(languages, QStringLiteral("add"));
    s.languagesRemove = parseLanguages(languages, QStringLiteral("remove"));
    const QJsonValue release = o.value(QStringLiteral("release"));     // ANTS-1108
    if (releaseFault(release).isEmpty())
        s.release = ReleaseCommands{release[QStringLiteral("rehearse")].toString().trimmed(),
                                    release[QStringLiteral("publish")].toString().trimmed()};
    return s;
}

bool claudeChromeFor(const QString &dir, uint trustedUid) {
    QDir d(dir);
    do {
        const QFileInfo fi(d.filePath(QStringLiteral(".ants/project.json")));
        if (fi.isFile() && fi.ownerId() == trustedUid)
            return load(d.canonicalPath()).claudeChrome.value_or(false);
    } while (d.cdUp());
    return false;
}

bool claudeChromeFor(const QString &dir) {
    return claudeChromeFor(dir, ::getuid());
}

RoadmapParse::IdFormat idFormatFor(const QString &rootCanonical) {
    // ANTS-5667 INV-9 — the repo root's declaration, so every caller of one
    // store row allocates under one prefix.
    const Settings s = load(repoRootOf(rootCanonical));
    return s.idFormat.value_or(RoadmapParse::IdFormat{});
}

QString repoRootOf(const QString &dirCanonical) {
    if (dirCanonical.isEmpty()) return dirCanonical;
    // load() has already dropped a value that escapes the folder or does not
    // exist (validEntry); what is left to refuse is a file.
    const auto rel = load(dirCanonical).repoRoot;
    if (!rel) return dirCanonical;
    const QFileInfo fi(dirCanonical + QLatin1Char('/') + *rel);
    QString canonical = fi.canonicalFilePath();
    if (canonical.isEmpty() || !fi.isDir()) return dirCanonical;
    return canonical;
}

QString specsDirOf(const QString &rootCanonical) {
    // load() has already dropped a value that escapes the root or does not
    // exist; what is left to refuse is a file (INV-5).
    if (const auto sd = load(rootCanonical).specsDir;
        sd && QFileInfo(rootCanonical + QLatin1Char('/') + *sd).isDir())
        return *sd;
    return conventionalPath(QStringLiteral("specs_dir"));
}

QStringList layoutKeys() {
    QStringList keys;
    for (const PathKey &k : kPathKeys)
        if (k.conventional[0]) keys << QString::fromLatin1(k.name);
    return keys;
}

// ----- ANTS-2161 — detector + writer ------------------------------------

namespace {

constexpr int    kDetectFileCeiling = 20000;  // walk safety cap (§5)
constexpr double kMissRatio         = 0.5;    // default walk must miss > this

// ANTS-5106 — files VISITED per counting walk, whatever their suffix. The
// budget below counts only admitted sources, so a subtree of other files
// (assets, data, generated output) was walked in full against ANTS-2161.
constexpr int    kDetectVisitCeiling = 100000;

// Admitted-suffix files under <root>/<sub> (recursive), capped at `budget`
// and at kDetectVisitCeiling files visited.
int countSourceFiles(const QString &root, const QString &sub, int budget) {
    int n = 0;
    int visited = 0;
    QDirIterator it(root + QLatin1Char('/') + sub,
                    QDir::Files | QDir::NoSymLinks, QDirIterator::Subdirectories);
    while (it.hasNext() && n < budget && visited < kDetectVisitCeiling) {
        it.next();
        ++visited;
        if (CodebaseIndex::isIndexableFile(it.fileInfo())) ++n;
    }
    return n;
}

bool validDirUnder(const QString &root, const QString &rel) {
    const QString abs = root + QLatin1Char('/') + rel;
    return PathValidation::isInsideProject(root, abs) && QFileInfo(abs).isDir();
}
bool validFileUnder(const QString &root, const QString &rel) {
    const QString abs = root + QLatin1Char('/') + rel;
    return PathValidation::isInsideProject(root, abs) && QFileInfo(abs).isFile();
}

// The key's conventional paths that exist under root as its kind needs.
QStringList conventionalOnDisk(const QString &root, const QString &name) {
    QStringList found;
    const PathKey *k = findPathKey(name);
    if (!k) return found;
    for (const char *c : k->conventional) {
        if (!c) continue;
        const QString rel = QString::fromLatin1(c);
        if (k->kind == PathKind::File ? validFileUnder(root, rel) : validDirUnder(root, rel))
            found << rel;
    }
    return found;
}

// ANTS-3588 (INV-19) — attach the conventional auxiliary layout keys that EXIST
// on disk, so a single op:init writes the whole layout block. Each field stays
// nullopt when its conventional path is absent (never a present-but-empty
// value), so the verb's `if (sug.field)` emission and the op:init applyWrite
// re-check are safe. Called with a source_roots suggestion and, since ANTS-4093,
// on the no-override path too.
void proposeAuxLayout(Suggestion &s, const QString &root,
                      const ResolvedAux &aux) {
    if (const QStringList t = conventionalOnDisk(root, QStringLiteral("test_roots"));
        !t.isEmpty())
        s.testRoots = t;
    // ANTS-3353 — an injected RESOLVED path wins over the conventional probe
    // when it differs from the default. That is the whole point: a project
    // already at the conventional path gains nothing by declaring it, while
    // one whose roadmap is `docs/ROADMAP.md` is exactly the layout the file
    // exists to pin — and was the case that heard nothing.
    //
    // A resolved path EQUAL to the default proposes nothing new, so a standard
    // project stays silent and its envelope stays ETag-stable.
    const auto propose = [&root](std::optional<QString> &slot, const QString &key,
                                 const QString &resolved) {
        if (const QStringList p = conventionalOnDisk(root, key); !p.isEmpty())
            slot = p.first();
        if (!resolved.isEmpty() && resolved != conventionalPath(key)) slot = resolved;
    };
    propose(s.docsDir,   QStringLiteral("docs_dir"),  QString());
    propose(s.specsDir,  QStringLiteral("specs_dir"), aux.specsDir);
    propose(s.roadmap,   QStringLiteral("roadmap"),   aux.roadmap);
    propose(s.changelog, QStringLiteral("changelog"), aux.changelog);
}

}  // namespace

// ANTS-4092 — the candidate dirs git itself ignores. workspace_search
// defaults to respect_gitignore:true (it shells out to rg), while this walk
// looked at everything — two verbs in one server disagreeing about what is
// project source. It bites hardest where detect is most confident: on a repo
// with no src/ the default walk indexes 0 files, so whatever is left ranks.
// On ~/.claude that was `projects/` (~2 GB of session transcripts) and
// `plugins/` (a re-downloadable vendored cache), and op:init would have
// pointed codebase_index at both.
//
// Asked ONCE, over the candidate names only, and BEFORE any counting — a
// 2 GB tree must not be walked just to be discarded. A repo-less root, an
// absent git, a non-zero-beyond-1 exit or a timeout all yield an empty set,
// i.e. exactly the pre-4092 behaviour; this narrows a suggestion, it never
// blocks one.
//
// ANTS-4809 — shared through the header; see it for why.
QSet<QString> gitIgnoredPaths(const QString &rootCanonical,
                              const QStringList &names) {
    QSet<QString> out;
    if (names.isEmpty()) return out;
    QProcess git;
    git.setWorkingDirectory(rootCanonical);
    HostExec::start(git, QStringLiteral("git"),
                    {QStringLiteral("check-ignore"), QStringLiteral("-z"),
                     QStringLiteral("--stdin")});
    if (!git.waitForStarted(2000)) return out;
    // -z: names come back as they were sent. Without it git quotes one that is
    // not plain ASCII, and the quoted form matches no folder.
    git.write(names.join(QChar('\0')).toUtf8() + '\0');
    git.closeWriteChannel();
    if (!git.waitForFinished(5000)) {
        git.kill();
        git.waitForFinished(1000);
        return out;
    }
    // check-ignore: 0 = some paths ignored, 1 = none, 128 = not a repo.
    if (git.exitStatus() != QProcess::NormalExit || git.exitCode() > 1)
        return out;
    const QString stdOut = QString::fromUtf8(git.readAllStandardOutput());
    const auto echoed = stdOut.split(QChar('\0'), Qt::SkipEmptyParts);
    for (QString name : echoed) {
        // check-ignore echoes the path as given; strip any trailing slash
        // git may normalise onto a directory name.
        while (name.endsWith(QLatin1Char('/'))) name.chop(1);
        if (!name.isEmpty()) out.insert(name);
    }
    return out;
}

// ANTS-2161 / ANTS-3393 — single source of truth for "is this a top-level
// dir the source walk should neither descend nor index". Shared by
// op:detect (below) and codebase_index's walkSubtree so both prune the
// same vendored / build-output / Python-virtualenv trees; a committed venv
// no longer drowns a flat-root source_roots=["."] index.
bool isNoiseDir(const QString &name) {
    if (name.startsWith(QLatin1Char('.'))) return true;      // .git, .ants, .cache, .venv …
    if (name.startsWith(QLatin1String("build"))) return true; // build/, build-fast/, …
    // ANTS-3357 — discount well-known vendored / third-party trees so the
    // walk doesn't rank a bundled-dependency dir as a source_root (DOOM
    // bundles SDL2 + Vulkan-Headers under `mingw-deps/`, ~632 of 654 files).
    // A *-deps / *-prefix suffix is the strongest signal for cross-compile
    // dependency staging dirs; the exact names cover the conventional
    // vendoring + Python-virtualenv layouts. Belt-and-braces only — op:init
    // still accepts explicit source_roots to override.
    if (name.endsWith(QLatin1String("-deps")) ||
        name.endsWith(QLatin1String("-prefix"))) return true; // mingw-deps, x-prefix
    static const QStringList noise = {
        QStringLiteral("node_modules"), QStringLiteral("dist"),
        QStringLiteral("target"), QStringLiteral("vendor"), QStringLiteral("out"),
        QStringLiteral("third_party"), QStringLiteral("third-party"),
        QStringLiteral("deps"), QStringLiteral("external"), QStringLiteral("extern"),
        QStringLiteral("venv"), QStringLiteral("env"),  // ANTS-3393: bare Python virtualenvs (.venv caught by the dot rule)
        QStringLiteral("__pycache__")};                 // ANTS-3393: Python bytecode cache
    return noise.contains(name);
}

namespace {

using DirCounts = QList<QPair<QString, int>>;   // top-level dir → admitted count

// What the source walk saw under a project root.
struct SourceLayout {
    DirCounts   dirCounts;
    QStringList excludedDirs;        // ANTS-3369: skipped noise dirs (non-dot)
    bool        srcDirExists = false;  // ANTS-5668: walked, source or not
    int         rootLevel    = 0;      // files directly at the repo root
    int         total        = 0;
    int         srcCount     = 0;
    int         testsCount   = 0;
};

// Already configured → no directory walk. Load the file to echo its declared
// source_roots; never second-guess the layout (ANTS-3369). An unparseable file
// → load() returns all-nullopt → wouldUseRoots nullopt, reason still non-empty
// (INV-15); detect has no refusal.
Suggestion describeConfigured(const QString &rootCanonical) {
    Suggestion s;
    s.present = true;
    const Settings declared = load(rootCanonical);
    if (declared.sourceRoots) {
        s.wouldUseRoots = declared.sourceRoots;
        s.reason = QStringLiteral(
            "settings file present; %1 source_root(s) already declared (%2)")
            .arg(declared.sourceRoots->size())
            .arg(declared.sourceRoots->join(QStringLiteral(", ")));
    } else {
        s.reason = QStringLiteral(
            "settings file present; no source_roots declared "
            "(default src/+tests/ walk in use)");
    }
    return s;
}

SourceLayout scanSourceLayout(const QString &rootCanonical) {
    SourceLayout lay;
    QDir root(rootCanonical);
    int budget = kDetectFileCeiling;
    const QFileInfoList dirs = root.entryInfoList(
        QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks, QDir::Name);
    // ANTS-4092 — one `git check-ignore` over the surviving candidates, ahead
    // of the counting loop so an ignored tree is never walked.
    QStringList gitCandidates;
    for (const QFileInfo &fi : dirs)
        if (!isNoiseDir(fi.fileName())) gitCandidates << fi.fileName();
    const QSet<QString> gitIgnored =
        gitIgnoredPaths(rootCanonical, gitCandidates);
    for (const QFileInfo &fi : dirs) {
        const QString name = fi.fileName();
        if (isNoiseDir(name)) {
            // Surface the skipped vendored/build dirs (but not dot-dirs) so
            // a caller sees what was discounted — names only, no descent.
            if (!name.startsWith(QLatin1Char('.'))) lay.excludedDirs << name;
            continue;
        }
        if (gitIgnored.contains(name)) {  // ANTS-4092
            lay.excludedDirs << name;
            continue;
        }
        if (name == QLatin1String("src")) lay.srcDirExists = true;   // ANTS-5668
        if (budget <= 0) continue;
        const int c = countSourceFiles(rootCanonical, name, budget);
        budget -= c;
        if (c > 0) lay.dirCounts.append({name, c});
    }

    // Files directly at the repo root (depth 0) — counted toward the total;
    // on a miss, rootLevel>0 drives a whole-root ["."] suggestion so they are
    // covered (ANTS-3390, INV-12/INV-17). Counted even when the subdirectory
    // walk spent the budget: the budget caps that recursive walk, and this is
    // one directory listing. Skipping it would hide root source from the
    // ["."] branch and suggest subdirectories that leave it unindexed.
    const QFileInfoList rootFiles =
        root.entryInfoList(QDir::Files | QDir::NoSymLinks, QDir::Name);
    for (const QFileInfo &fi : rootFiles)
        if (CodebaseIndex::isIndexableFile(fi)) ++lay.rootLevel;

    lay.total = lay.rootLevel;
    for (const auto &p : lay.dirCounts) {
        lay.total += p.second;
        if (p.first == QLatin1String("src"))   lay.srcCount   = p.second;
        if (p.first == QLatin1String("tests")) lay.testsCount = p.second;
    }
    return lay;
}

// The default src/+tests/ walk covers enough: echo the default roots that hold
// source so the zeros/empty reason don't read as a detection failure.
void describeDefaultWalkCovers(Suggestion &s, const SourceLayout &lay) {
    QStringList defaults;
    if (lay.srcCount   > 0) defaults << QStringLiteral("src");
    if (lay.testsCount > 0) defaults << QStringLiteral("tests");
    if (!defaults.isEmpty()) s.wouldUseRoots = defaults;
    // ANTS-5665 — "covers enough" is not "covers all". Source in another
    // top-level directory is in no index and no review lane, so propose
    // that directory and name it. Files loose at the repo root are named
    // too, without proposing ".": that would widen a walk that is mostly
    // right.
    QStringList outsideDirs, outsideNamed;
    for (const auto &p : lay.dirCounts) {
        if (p.first == QLatin1String("src") || p.first == QLatin1String("tests"))
            continue;
        outsideDirs << p.first;
        outsideNamed << QStringLiteral("%1 (%2)").arg(p.first).arg(p.second);
    }
    if (lay.rootLevel > 0)
        outsideNamed << QStringLiteral("the repo root (%1)").arg(lay.rootLevel);
    if (outsideNamed.isEmpty()) {
        s.reason = QStringLiteral(
            "default src/+tests/ walk indexed %1 of %2 source files; "
            "no source_roots override needed").arg(s.defaultSourceCount).arg(lay.total);
        return;
    }
    if (!outsideDirs.isEmpty()) {
        QStringList roots;
        if (lay.srcCount > 0) roots << QStringLiteral("src");
        s.sourceRoots = roots + outsideDirs;
    }
    s.reason = QStringLiteral(
        "default src/+tests/ walk indexed %1 of %2 source files; the rest "
        "sit outside it: %3").arg(s.defaultSourceCount).arg(lay.total)
        .arg(outsideNamed.join(QStringLiteral(", ")));
    s.reason += outsideDirs.isEmpty()
        ? QStringLiteral("; no directory to add to source_roots")
        : QStringLiteral("; suggesting source_roots that cover those directories");
}

// A miss with source loose AT the repo root (ANTS-3390) — suggest the
// whole-root walk ["."], which walkSubtree noise-prunes exactly as it does
// src/ (ANTS-3393). It covers BOTH the depth-0 entrypoint/orchestration
// files (RetroArch's retroarch.c etc.) and every first-party subdir in one
// entry. A subdirs-only suggestion can't reach root files, and source_roots
// REPLACES the src/ default, so dropping them from the suggestion drops
// them from the index. This is the rootLevel>0 half of the miss-space;
// rootLevel==0 falls through to the subdir list (INV-14/INV-17).
void describeRootLevelMiss(Suggestion &s, const SourceLayout &lay) {
    s.sourceRoots = QStringList{QStringLiteral(".")};
    s.reason = QStringLiteral(
        "default src/+tests/ walk indexed %1 of %2 source files; %3 file(s) "
        "sit loose at the repo root — suggesting the whole-root walk (\".\") "
        "so they are covered (vendored/build dirs auto-pruned)")
        .arg(s.defaultSourceCount).arg(lay.total).arg(lay.rootLevel);
}

// A miss with all uncovered source in subdirs — suggest ALL first-party
// source subdirs (every counted dir except the tests default), sorted
// count desc / name asc (ANTS-3369: no dominant-cover gate, so a low-count
// entry-point dir + a spread layout are both covered). Returns false when
// there is no first-party subdir to suggest.
bool describeSubdirMiss(Suggestion &s, const SourceLayout &lay) {
    DirCounts cands;
    for (const auto &p : lay.dirCounts)
        if (p.first != QLatin1String("tests")) cands.append(p);
    std::sort(cands.begin(), cands.end(), [](const auto &a, const auto &b) {
        return a.second != b.second ? a.second > b.second : a.first < b.first;
    });
    if (cands.isEmpty()) {
        // Defensive fallback (ANTS-3390): rootLevel==0 here — a miss WITH root
        // source took describeRootLevelMiss — and no first-party source subdir, so
        // all admitted source is under tests/. Near-unreachable via the miss
        // path (that layout has defaultSourceCount==total, so it is not a
        // miss), but keep a non-empty reason (INV-15) rather than fall through.
        s.reason = QStringLiteral(
            "default src/+tests/ walk indexed %1 of %2 source files; no "
            "first-party source subdir to suggest — declare source_roots "
            "manually").arg(s.defaultSourceCount).arg(lay.total);
        return false;
    }
    QStringList chosen;
    int covered = 0;
    const bool emptySrc = lay.srcDirExists && lay.srcCount == 0;
    // ANTS-5668 — an existing but empty src/ is a fresh skeleton's code home:
    // it leads the suggestion, so the first file written there is indexed.
    if (emptySrc) chosen << QStringLiteral("src");
    for (const auto &p : cands) { chosen << p.first; covered += p.second; }
    s.sourceRoots = chosen;
    s.reason = QStringLiteral(
        "default src/+tests/ walk indexed %1 of %2 source files; %3 hold(s) %4")
        .arg(s.defaultSourceCount).arg(lay.total)
        .arg(chosen.join(QStringLiteral(", "))).arg(covered);
    if (emptySrc)
        s.reason += QStringLiteral("; src/ holds no source yet and is kept as the code home");
    return true;
}

}  // namespace

Suggestion detect(const QString &rootCanonical, const ResolvedAux &aux) {
    if (rootCanonical.isEmpty()) return Suggestion{};
    if (QFileInfo::exists(rootCanonical + QStringLiteral("/.ants/project.json")))
        return describeConfigured(rootCanonical);

    Suggestion s;
    const SourceLayout lay = scanSourceLayout(rootCanonical);
    s.excluded           = lay.excludedDirs;
    s.totalSourceCount   = lay.total;
    s.defaultSourceCount = lay.srcCount + lay.testsCount;
    s.countsComputed     = true;   // ANTS-4648 — the walk actually ran

    if (lay.total == 0) {                                       // empty repo
        s.reason = QStringLiteral("no source files found under the project root");
        return s;
    }
    bool proposeAux = true;
    if (s.defaultSourceCount >= kMissRatio * lay.total)         // default walk covers enough
        describeDefaultWalkCovers(s, lay);
    else if (lay.rootLevel > 0)
        describeRootLevelMiss(s, lay);
    else
        proposeAux = describeSubdirMiss(s, lay);
    // ANTS-3588 (INV-19) / ANTS-4093 — every verdict that suggests something
    // also proposes the aux layout, the covers-enough one included: a
    // reply naming source_roots and nothing else reads as "nothing to
    // configure", which leaves the project in the state this verb exists
    // to end. The probe is a handful of stat calls (proposeAuxLayout).
    if (proposeAux) proposeAuxLayout(s, rootCanonical, aux);
    return s;
}

std::optional<QJsonObject> applyWrite(const QJsonObject &existing,
                                      const QJsonObject &changes,
                                      const QString &rootCanonical,
                                      QString *errCode, QString *errKey,
                                      QString *errVal) {
    const auto fail = [&](const QString &code, const QString &key,
                          const QString &val) -> std::optional<QJsonObject> {
        if (errCode) *errCode = code;
        if (errKey)  *errKey  = key;
        if (errVal)  *errVal  = val;
        return std::nullopt;
    };
    QJsonObject out = existing;
    for (auto it = changes.begin(); it != changes.end(); ++it) {
        const QString key = it.key();
        const QJsonValue v = it.value();
        if (v.isNull()) { out.remove(key); continue; }          // explicit clear (INV-8)

        const PathKey *pathKey = findPathKey(key);

        // ANTS-3771 § 2.5 — the write side is STRICT where load() is lenient,
        // exactly as every path key here already is: a caller who typed a bad
        // pattern is told, rather than having it silently dropped years later.
        // The branch has to exist at all because without it `id_format` falls
        // into the unknown-key passthrough at the bottom and is written
        // unvalidated (INV-9). No new refusal code is owed: `bad_args` is what
        // this function already returns for a wrong-typed or invalid value, and
        // `bad_path` does not apply — id_format names no path.
        if (key == QLatin1String("id_format")) {
            if (!v.isObject())
                return fail(QStringLiteral("bad_args"), key, QStringLiteral("(not an object)"));
            const QJsonObject o = v.toObject();
            for (auto m = o.begin(); m != o.end(); ++m) {
                if (m.key() != QLatin1String("prefix") &&
                    m.key() != QLatin1String("pattern"))
                    return fail(QStringLiteral("bad_args"), key,
                                QStringLiteral("(unknown member: ") + m.key() + QLatin1Char(')'));
            }
            if (o.contains(QStringLiteral("prefix"))) {
                const QJsonValue pv = o.value(QStringLiteral("prefix"));
                if (!pv.isString())
                    return fail(QStringLiteral("bad_args"), key, QStringLiteral("(prefix: not a string)"));
                const QString pfx = pv.toString().trimmed();
                if (!RoadmapFoldIn::isValidIdPrefix(pfx))
                    return fail(QStringLiteral("bad_args"), key,
                                QStringLiteral("(prefix: ") + pv.toString() + QLatin1Char(')'));
            }
            if (o.contains(QStringLiteral("pattern"))) {
                const QJsonValue rv = o.value(QStringLiteral("pattern"));
                if (!rv.isString())
                    return fail(QStringLiteral("bad_args"), key, QStringLiteral("(pattern: not a string)"));
                const QString pat = rv.toString();
                if (pat.isEmpty())
                    return fail(QStringLiteral("bad_args"), key, QStringLiteral("(pattern: empty)"));
                if (pat.toUtf8().size() > RoadmapParse::kIdFormatPatternMaxBytes)
                    return fail(QStringLiteral("bad_args"), key,
                                QStringLiteral("(pattern: over %1 bytes)")
                                    .arg(RoadmapParse::kIdFormatPatternMaxBytes));
                if (!QRegularExpression(pat).isValid())
                    return fail(QStringLiteral("bad_args"), key,
                                QStringLiteral("(pattern: does not compile)"));
            }
            if (o.isEmpty())
                return fail(QStringLiteral("bad_args"), key, QStringLiteral("(empty object)"));
            out[key] = o;
        } else if (key == QLatin1String("spec_test_clause_coverage")      // ANTS-4890
                   || key == QLatin1String("claude_chrome")) {           // ANTS-5728
            if (!v.isBool())
                return fail(QStringLiteral("bad_args"), key, QStringLiteral("(not a boolean)"));
            out[key] = v;
        } else if (key == QLatin1String("generated")) {                  // ANTS-5705
            if (!v.isArray())
                return fail(QStringLiteral("bad_args"), key, QStringLiteral("(not an array)"));
            const QJsonArray arr = v.toArray();
            if (arr.isEmpty() || arr.size() > kMaxGeneratedGlobs)
                return fail(QStringLiteral("bad_args"), key,
                            QStringLiteral("(1 to %1 globs)").arg(kMaxGeneratedGlobs));
            for (const QJsonValue &e : arr)
                if (!e.isString() || !validGeneratedGlob(e.toString().trimmed()))
                    return fail(QStringLiteral("bad_args"), key,
                                QStringLiteral("(not a root-relative glob: ")
                                    + e.toVariant().toString() + QLatin1Char(')'));
            out[key] = arr;
        } else if (key == QLatin1String("audit_skip")                    // ANTS-7977
                   || key == QLatin1String("audit_quiet_rules")) {
            if (!v.isArray())
                return fail(QStringLiteral("bad_args"), key, QStringLiteral("(not an array)"));
            const QJsonArray arr = v.toArray();
            if (arr.isEmpty() || arr.size() > kMaxAuditEntries)
                return fail(QStringLiteral("bad_args"), key,
                            QStringLiteral("(1 to %1 entries; null clears)").arg(kMaxAuditEntries));
            for (int i = 0; i < arr.size(); ++i) {
                const QString fault = auditEntryFault(key, arr.at(i));
                if (!fault.isEmpty())
                    return fail(QStringLiteral("bad_args"), key,
                                QStringLiteral("(entry %1: %2)").arg(i).arg(fault));
            }
            out[key] = arr;
        } else if (key == QLatin1String("languages")) {                  // ANTS-7977
            const QString fault = languagesFault(v);
            if (!fault.isEmpty())
                return fail(QStringLiteral("bad_args"), key, QLatin1Char('(') + fault + QLatin1Char(')'));
            out[key] = v;
        } else if (key == QLatin1String("release")) {                    // ANTS-1108
            const QString fault = releaseFault(v);
            if (!fault.isEmpty())
                return fail(QStringLiteral("bad_args"), key, QLatin1Char('(') + fault + QLatin1Char(')'));
            out[key] = v;
        } else if (pathKey && pathKey->kind == PathKind::DirArray) {
            if (!v.isArray())
                return fail(QStringLiteral("bad_args"), key, QStringLiteral("(not an array)"));
            const QJsonArray arr = v.toArray();
            if (arr.isEmpty())
                return fail(QStringLiteral("bad_args"), key, QStringLiteral("(empty array)"));
            for (const QJsonValue &e : arr) {
                if (!e.isString())
                    return fail(QStringLiteral("bad_args"), key, QStringLiteral("(non-string entry)"));
                const QString rel = e.toString().trimmed();
                if (rel.isEmpty() || !validDirUnder(rootCanonical, rel))
                    return fail(QStringLiteral("bad_path"), key, e.toString());
            }
            out[key] = arr;
        } else if (pathKey) {                                   // one dir or file
            if (!v.isString())
                return fail(QStringLiteral("bad_args"), key, QStringLiteral("(not a string)"));
            const QString rel = v.toString().trimmed();
            const bool onDisk = pathKey->kind == PathKind::File
                                    ? validFileUnder(rootCanonical, rel)
                                    : validDirUnder(rootCanonical, rel);
            if (rel.isEmpty() || !onDisk)
                return fail(QStringLiteral("bad_path"), key, v.toString());
            out[key] = rel;
        } else {
            out[key] = v;                                       // unknown key — preserve (forward-compat)
        }
    }
    // ANTS-6509 — load() treats a file over kMaxFileBytes as malformed, so a
    // write that would produce one is refused. Measured as the verb writes it.
    const qint64 bytes = QJsonDocument(out).toJson(QJsonDocument::Indented).size();
    if (bytes > kMaxFileBytes)
        return fail(QStringLiteral("bad_args"), QStringLiteral("(file size)"),
                    QStringLiteral("%1 bytes; the limit is %2").arg(bytes).arg(kMaxFileBytes));
    return out;
}

namespace {

// What makes two entries of a list setting the same entry; empty when `e`
// does not say. "src" and "src/" are one folder.
QString entryId(const QString &key, const QJsonValue &e) {
    const QJsonObject o = e.toObject();
    if (key == QLatin1String("audit_skip")) return o.value(QStringLiteral("path")).toString();
    if (key == QLatin1String("audit_quiet_rules")) {
        const QString checker = o.value(QStringLiteral("checker")).toString();
        const QString rule = o.value(QStringLiteral("rule")).toString();
        return checker.isEmpty() || rule.isEmpty() ? QString() : checker + QLatin1Char('\n') + rule;
    }
    QString id = e.toString().trimmed();
    while (id.endsWith(QLatin1Char('/'))) id.chop(1);
    return id;
}

// `stored` with `entries` put in or taken out. An entry already there stays
// as it is, so whoever recorded it first keeps its `by` and `at`.
QJsonArray editedList(const QString &key, const QJsonArray &stored, const QJsonArray &entries,
                      ListEdit how) {
    QSet<QString> named;
    for (const QJsonValue &e : entries) named.insert(entryId(key, e));
    QJsonArray out;
    QSet<QString> there;
    for (const QJsonValue &e : stored) {
        const QString id = entryId(key, e);
        if (how == ListEdit::Remove && named.contains(id)) continue;
        out.append(e);
        there.insert(id);
    }
    if (how == ListEdit::Remove) return out;
    for (const QJsonValue &e : entries) {
        const QString id = entryId(key, e);
        if (there.contains(id)) continue;
        out.append(e);
        there.insert(id);
    }
    return out;
}

// The most entries a list setting may hold; 0 for one with no limit.
int listLimit(const QString &key) {
    if (key == QLatin1String("generated")) return kMaxGeneratedGlobs;
    if (key == QLatin1String("audit_skip") || key == QLatin1String("audit_quiet_rules"))
        return kMaxAuditEntries;
    return 0;
}

}  // namespace

std::optional<QJsonObject> applyListEdit(const QJsonObject &existing, const QJsonObject &changes,
                                         ListEdit how, const QString &rootCanonical,
                                         QString *errCode, QString *errKey, QString *errVal) {
    const auto fail = [&](const QString &key, const QString &why) -> std::optional<QJsonObject> {
        if (errCode) *errCode = QStringLiteral("bad_args");
        if (errKey)  *errKey  = key;
        if (errVal)  *errVal  = QLatin1Char('(') + why + QLatin1Char(')');
        return std::nullopt;
    };
    // Why `entries` cannot be used as they are, or empty.
    const auto entriesFault = [how](const QString &key, const QJsonValue &entries) {
        if (!entries.isArray() || entries.toArray().isEmpty())
            return QStringLiteral("not a list of entries");
        if (how == ListEdit::Remove)
            for (const QJsonValue &e : entries.toArray())
                if (entryId(key, e).isEmpty()) return QStringLiteral("an entry does not say which one it is");
        return QString();
    };
    QJsonObject out = existing;
    for (auto it = changes.begin(); it != changes.end(); ++it) {
        const QString key = it.key();
        const QJsonValue given = it.value();
        const QJsonValue stored = existing.value(key);
        if (key == QLatin1String("_comment")) {   // the verb's `note`, written as op:"set" writes it
            if (given.isNull()) out.remove(key); else out[key] = given;
            continue;
        }
        if (key == QLatin1String("languages")) {   // two lists in one setting
            if (!given.isObject() || given.toObject().isEmpty()) return fail(key, QStringLiteral("not an object"));
            if (!stored.isUndefined() && !stored.isObject())
                return fail(key, QStringLiteral("the stored value is not an object; op:set replaces it"));
            const QJsonObject lists = given.toObject();
            QJsonObject merged = stored.toObject();
            for (auto list = lists.begin(); list != lists.end(); ++list) {
                const QString fault = entriesFault(key, list.value());
                if (!fault.isEmpty()) return fail(key, list.key() + QStringLiteral(": ") + fault);
                if (list.key() != QLatin1String("add") && list.key() != QLatin1String("remove"))
                    return fail(key, QStringLiteral("unknown member %1").arg(list.key()));
                if (merged.contains(list.key()) && !merged.value(list.key()).isArray())
                    return fail(key, QStringLiteral("the stored %1 is not a list; op:set replaces it").arg(list.key()));
                const QJsonArray after = editedList(key, merged.value(list.key()).toArray(),
                                                    list.value().toArray(), how);
                if (after.isEmpty()) merged.remove(list.key()); else merged[list.key()] = after;
            }
            const QString fault = merged.isEmpty() ? QString() : languagesFault(merged);
            if (!fault.isEmpty()) return fail(key, fault);
            if (merged.isEmpty()) out.remove(key); else out[key] = merged;
            continue;
        }
        const PathKey *pathKey = findPathKey(key);
        const bool dirs = pathKey && pathKey->kind == PathKind::DirArray;
        if (!dirs && listLimit(key) == 0) return fail(key, QStringLiteral("not a list setting; op:set writes it"));
        const QString fault = entriesFault(key, given);
        if (!fault.isEmpty()) return fail(key, fault);
        if (!stored.isUndefined() && !stored.isArray())
            return fail(key, QStringLiteral("the stored value is not a list; op:set replaces it"));
        QJsonArray before = stored.toArray();
        QJsonArray entries = given.toArray();
        if (how == ListEdit::Add) {
            // Only the new entries are checked: a stored folder that is gone
            // must not block adding another.
            const auto checked = applyWrite({}, QJsonObject{{key, given}}, rootCanonical,
                                            errCode, errKey, errVal);
            if (!checked) return std::nullopt;
            entries = checked->value(key).toArray();
            // A declared list replaces the default folder, so the first entry
            // added keeps that folder in use.
            if (dirs && stored.isUndefined())
                before = QJsonArray::fromStringList(conventionalOnDisk(rootCanonical, key));
        }
        const QJsonArray after = editedList(key, before, entries, how);
        if (how == ListEdit::Add && listLimit(key) > 0 && after.size() > listLimit(key))
            return fail(key, QStringLiteral("at most %1 entries").arg(listLimit(key)));
        if (after.isEmpty()) out.remove(key); else out[key] = after;
    }
    return applyWrite(out, {}, rootCanonical, errCode, errKey, errVal);   // its file-size check
}

UndeclaredSplit splitUndeclared(const QString &rootCanonical,
                                const Suggestion &s,
                                const QStringList &recognisedKeys,
                                const QStringList &declaredKeys) {
    const auto suggested = [&s](const QString &k) {
        // source_roots: a suggestion (misplaced layout) or the defaults
        // already in effect both mean a real directory holds source, so the
        // key is declarable even where declaring it changes nothing.
        if (k == QLatin1String("source_roots"))
            return s.sourceRoots.has_value() || s.wouldUseRoots.has_value();
        if (k == QLatin1String("test_roots")) return s.testRoots.has_value();
        if (k == QLatin1String("docs_dir"))   return s.docsDir.has_value();
        if (k == QLatin1String("specs_dir"))  return s.specsDir.has_value();
        if (k == QLatin1String("roadmap"))    return s.roadmap.has_value();
        if (k == QLatin1String("changelog"))  return s.changelog.has_value();
        return false;
    };
    UndeclaredSplit out;
    for (const QString &k : recognisedKeys) {
        if (declaredKeys.contains(k)) continue;
        const bool candidate = suggested(k)
                               || !conventionalOnDisk(rootCanonical, k).isEmpty();
        (candidate ? out.undeclared : out.unavailable) << k;
    }
    return out;
}

}  // namespace ProjectSettings
