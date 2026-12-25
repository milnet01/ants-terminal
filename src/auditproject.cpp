#include "auditproject.h"

#include "auditengine.h"  // skippedPathEre, Finding
#include "codewalk.h"     // isGeneratedSource
#include "gitwrap.h"
#include "projectsettings.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QRegularExpression>

#include <algorithm>

namespace AuditProject {

namespace {

// A project with more files is judged on the first ones, and says so.
constexpr int kMaxFiles = 50000;
// Files with no extension whose first line is read for a shell shebang.
constexpr int kMaxShebangReads = 2000;

struct Row {
    QString name;
    QString display;
    QStringList extensions;
};

const QList<Row> &rows() {
    // ".h" is in neither C row: detect() gives it to the one the project has.
    static const QList<Row> kRows = {
        {QStringLiteral("javascript"), QStringLiteral("JavaScript"),
         {QStringLiteral("js"), QStringLiteral("mjs"), QStringLiteral("cjs"), QStringLiteral("jsx")}},
        {QStringLiteral("typescript"), QStringLiteral("TypeScript"),
         {QStringLiteral("ts"), QStringLiteral("tsx"), QStringLiteral("mts"), QStringLiteral("cts")}},
        {QStringLiteral("python"), QStringLiteral("Python"),
         {QStringLiteral("py"), QStringLiteral("pyi")}},
        {QStringLiteral("shell"), QStringLiteral("Shell"),
         {QStringLiteral("sh"), QStringLiteral("bash")}},
        {QStringLiteral("c"), QStringLiteral("C"), {QStringLiteral("c")}},
        {QStringLiteral("c++"), QStringLiteral("C++"),
         {QStringLiteral("cc"), QStringLiteral("cpp"), QStringLiteral("cxx"),
          QStringLiteral("hh"), QStringLiteral("hpp"), QStringLiteral("hxx")}},
        {QStringLiteral("rust"), QStringLiteral("Rust"), {QStringLiteral("rs")}},
        {QStringLiteral("go"), QStringLiteral("Go"), {QStringLiteral("go")}},
        {QStringLiteral("lua"), QStringLiteral("Lua"), {QStringLiteral("lua")}},
        {QStringLiteral("java"), QStringLiteral("Java"), {QStringLiteral("java")}},
    };
    return kRows;
}

// Empty outside a repository, when git fails, or when git ignores the whole
// folder: the caller then walks it.
QStringList gitFiles(const QString &root, bool &partial) {
    constexpr int kListCapBytes = 16 * 1024 * 1024;
    const GitWrap::Result r = GitWrap::run(
        root,
        {QStringLiteral("ls-files"), QStringLiteral("-z"), QStringLiteral("--cached"),
         QStringLiteral("--others"), QStringLiteral("--exclude-standard")},
        kListCapBytes);
    if (!r.started || r.timedOut || r.crashed || r.exitCode != 0) return {};
    QStringList files =
        QString::fromUtf8(r.stdoutBytes).split(QChar(u'\0'), Qt::SkipEmptyParts);
    if (r.stdoutTruncated && !files.isEmpty()) files.removeLast();  // cut mid-name
    partial = r.stdoutTruncated || files.size() > kMaxFiles;
    return files.mid(0, kMaxFiles);
}

// Folder by folder from the top, so a cut walk has still seen the top levels.
QStringList walkedFiles(const QString &root, const QRegularExpression &skipped, bool &partial) {
    QStringList files;
    QStringList folders{QString()};  // root-relative, each ending in '/'
    int seen = 0;
    for (qsizetype i = 0; i < folders.size(); ++i) {
        const QString folder = folders.at(i);  // a copy: folders grows below
        const QFileInfoList entries = QDir(root + QLatin1Char('/') + folder).entryInfoList(
            QDir::Files | QDir::Dirs | QDir::Hidden | QDir::NoDotAndDotDot | QDir::NoSymLinks);
        for (const QFileInfo &fi : entries) {
            QString rel = folder + fi.fileName();
            if (fi.isDir()) rel += QLatin1Char('/');
            if (skipped.match(rel).hasMatch()) continue;
            if (++seen > kMaxFiles) {
                partial = true;
                return files;
            }
            (fi.isDir() ? folders : files) << rel;
        }
    }
    return files;
}

bool hasShellShebang(const QString &path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return false;
    static const QRegularExpression re(QStringLiteral("^#!.*[/ ](ba)?sh(\\s|$)"));
    return re.match(QString::fromUtf8(f.readLine(128))).hasMatch();
}

// The facet a file stands for, or empty.
QString facetOf(const QString &relPath, const QString &name) {
    static const QHash<QString, QString> kTopFolderManifests = {
        {QStringLiteral("package.json"), QStringLiteral("npm")},
        {QStringLiteral("Cargo.toml"), QStringLiteral("cargo")},
        {QStringLiteral("go.mod"), QStringLiteral("go")},
    };
    const QString manifest = kTopFolderManifests.value(relPath);
    if (!manifest.isEmpty()) return manifest;
    if (name == QLatin1String("CMakeLists.txt")) return QStringLiteral("cmake");
    // Android's proguard-rules.pro is no qmake project.
    if (name.endsWith(QLatin1String(".pro")) && !name.startsWith(QLatin1String("proguard")))
        return QStringLiteral("qmake");
    if (name == QLatin1String("Dockerfile") || name.startsWith(QLatin1String("Dockerfile."))
        || name.endsWith(QLatin1String(".Dockerfile")))
        return QStringLiteral("docker");
    if (name.endsWith(QLatin1String(".tf"))) return QStringLiteral("terraform");
    return {};
}

}  // namespace

bool Detection::has(const QString &language) const {
    return std::any_of(languages.cbegin(), languages.cend(),
                       [&language](const Language &l) { return l.name == language; });
}

int Detection::filesIn(const QStringList &names) const {
    int n = 0;
    for (const Language &l : languages)
        if (names.contains(l.name)) n += l.files;
    return n;
}

Detection detect(const QString &projectPath) {
    Detection d;
    const QString root = QFileInfo(projectPath).canonicalFilePath();
    if (projectPath.isEmpty() || root.isEmpty()) return d;
    const ProjectSettings::Settings settings = ProjectSettings::load(root);
    d.skipEre = AuditEngine::skippedPathEre(settings.auditSkip);
    d.quietRules = settings.auditQuietRules;
    d.ownerAdds = settings.languagesAdd;
    d.ownerRemoves = settings.languagesRemove;
    const QRegularExpression skipped(d.skipEre);
    QStringList files = gitFiles(root, d.partial);
    if (files.isEmpty()) files = walkedFiles(root, skipped, d.partial);

    static const QHash<QString, QString> kLanguageOf = [] {
        QHash<QString, QString> h;
        for (const Row &row : rows())
            for (const QString &e : row.extensions) h.insert(e, row.name);
        return h;
    }();
    QHash<QString, Language> found;
    Language headers;  // ".h", C's or C++'s
    int shebangReads = 0;
    for (const QString &rel : std::as_const(files)) {
        if (skipped.match(rel).hasMatch() || CodeWalk::isGeneratedSource(rel.section(QLatin1Char('/'), -1)))
            continue;
        const QFileInfo fi(root + QLatin1Char('/') + rel);
        if (fi.isSymLink() || !fi.isFile()) continue;  // a submodule is a folder
        ++d.fileCount;
        const QString name = fi.fileName();
        const QString facet = facetOf(rel, name);
        if (!facet.isEmpty() && !d.facets.contains(facet)) d.facets << facet;
        if (name == QLatin1String("tsconfig.json")) found[QStringLiteral("typescript")];

        const QString ext = fi.suffix().toLower();
        QString language = kLanguageOf.value(ext);
        if (!name.contains(QLatin1Char('.')) && shebangReads < kMaxShebangReads) {
            ++shebangReads;
            if (hasShellShebang(fi.filePath())) language = QStringLiteral("shell");
        }
        if (language.isEmpty() && ext != QLatin1String("h")) continue;
        Language &into = language.isEmpty() ? headers : found[language];
        ++into.files;
        into.bytes += fi.size();
    }
    if (headers.files > 0) {
        Language &into = found[found.contains(QStringLiteral("c++")) ? QStringLiteral("c++")
                                                                     : QStringLiteral("c")];
        into.files += headers.files;
        into.bytes += headers.bytes;
    }

    qint64 total = 0;
    for (auto it = found.begin(); it != found.end(); ++it) {
        it->name = it.key();
        total += it->bytes;
    }
    d.languages = found.values();
    for (Language &l : d.languages)
        if (total > 0) l.percent = qRound(100.0 * double(l.bytes) / double(total));
    std::sort(d.languages.begin(), d.languages.end(), [](const Language &a, const Language &b) {
        return a.bytes != b.bytes ? a.bytes > b.bytes : a.name < b.name;
    });
    return d;
}

Detection withOwnerLanguages(Detection d) {
    d.languages.removeIf([&d](const Language &l) { return d.ownerRemoves.contains(l.name); });
    for (const QString &name : std::as_const(d.ownerAdds)) {
        if (d.has(name) || !isLanguage(name)) continue;
        Language added;
        added.name = name;
        d.languages << added;
    }
    return d;
}

bool isQuiet(const Finding &f, const QList<ProjectSettings::QuietRule> &rules) {
    if (rules.isEmpty()) return false;
    // "go vet" is written go-vet, and a cargo command by its own name: clippy.
    const QString tool = QString(f.source).replace(QLatin1Char(' '), QLatin1Char('-'));
    // Trivy's rules carry a kind, as in "vuln/CVE-2024-1234".
    static const QRegularExpression first(QStringLiteral(
        "^(?:(?:fatal error|error|warning|note|info|style|[A-Z]+):\\s+)*\\(?(?:[a-z]+/)?([^\\s:()]+)"));
    static const QRegularExpression last(QStringLiteral("[\\[(]([^\\[\\]()]+)[\\])]\\s*$"));
    QStringList printed{first.match(f.message).captured(1)};
    const QStringList ending = last.match(f.message).captured(1).split(QLatin1Char(','));
    for (const QString &name : ending) {
        const QString rule = name.trimmed();
        printed << rule << (rule.startsWith(QLatin1String("-W")) ? rule.mid(2) : rule);
    }
    return std::any_of(rules.cbegin(), rules.cend(), [&](const ProjectSettings::QuietRule &q) {
        const bool check = q.checker == f.checkId || q.checker == tool
            || QLatin1String("cargo-") + q.checker == tool;
        return check && (q.rule == f.checkId || printed.contains(q.rule));
    });
}

bool isLanguage(const QString &name) {
    return std::any_of(rows().cbegin(), rows().cend(),
                       [&name](const Row &row) { return row.name == name; });
}

QStringList extensions(const QStringList &names) {
    const auto wanted = [&names](const QString &n) { return names.isEmpty() || names.contains(n); };
    QStringList out;
    for (const Row &row : rows())
        if (wanted(row.name)) out << row.extensions;
    if (wanted(QStringLiteral("c")) || wanted(QStringLiteral("c++"))) out << QStringLiteral("h");
    return out;
}

QString displayName(const QString &language) {
    for (const Row &row : rows())
        if (row.name == language) return row.display;
    return language;
}

}  // namespace AuditProject
