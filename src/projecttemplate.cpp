// ANTS-1057 — see projecttemplate.h.

#include "projecttemplate.h"

#include "configpaths.h"
#include "hostexec.h"
#include "processgroup.h"
#include "roadmapfoldin.h"

#include <QDate>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QObject>
#include <QProcess>
#include <QRegularExpression>
#include <QSet>
#include <QTemporaryDir>

#include <csignal>
#include <cstdio>
#include <filesystem>
#include <optional>
#include <utility>

namespace ProjectTemplate {
namespace {

// The template's files and links, relative to it, hidden ones included and its
// own git repository left out; nullopt past kMaxFiles or kMaxBytes.
std::optional<QStringList> filesIn(const QString &dir) {
    QStringList files, folders{QString()};
    qint64 bytes = 0;
    while (!folders.isEmpty()) {
        const QString folder = folders.takeFirst();
        const auto entries = QDir(dir + QLatin1Char('/') + folder)
            .entryInfoList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
        for (const QFileInfo &entry : entries) {
            const QString rel = folder + entry.fileName();
            if (rel == QLatin1String(".git")) continue;
            if (entry.isDir() && !entry.isSymLink()) {
                folders << rel + QLatin1Char('/');
            } else if (entry.isSymLink() || entry.isFile()) {   // not a socket or a pipe
                if (!entry.isSymLink()) bytes += entry.size();
                files << rel;
            }
            if (files.size() + folders.size() > kMaxFiles || bytes > kMaxBytes) return std::nullopt;
        }
    }
    return files;
}

QString tooBig() {
    return QObject::tr("That folder holds more than %1 files or %2 MB, so it is probably not a template.")
        .arg(kMaxFiles).arg(kMaxBytes / (1024 * 1024));
}

const QRegularExpression &blankRe() {
    static const QRegularExpression re(QStringLiteral("\\{\\{([A-Z][A-Z0-9_]*)\\}\\}"));
    return re;
}

bool isText(const QByteArray &bytes) { return !bytes.contains('\0'); }

// `text` with each blank `values` holds filled in, in one pass, so a value
// that looks like a blank is left as typed.
QString filled(const QString &text, const QMap<QString, QString> &values) {
    QString out;
    qsizetype from = 0;
    for (auto it = blankRe().globalMatch(text); it.hasNext();) {
        const auto m = it.next();
        if (!values.contains(m.captured(1))) continue;
        out += QStringView(text).mid(from, m.capturedStart(0) - from);
        out += values.value(m.captured(1));
        from = m.capturedEnd(0);
    }
    return out + text.mid(from);
}

// Latin-1 maps every byte to one character and back, so a file that is not
// UTF-8 keeps its bytes.
QByteArray filledBytes(const QByteArray &bytes, const QMap<QString, QString> &values) {
    if (!isText(bytes)) return bytes;
    QMap<QString, QString> raw;
    for (auto it = values.cbegin(); it != values.cend(); ++it)
        raw.insert(it.key(), QString::fromLatin1(it.value().toUtf8()));
    return filled(QString::fromLatin1(bytes), raw).toLatin1();
}

// The blanks Ants fills itself.
QMap<QString, QString> ownValues(const QString &name, const QString &prefix) {
    const QDate today = QDate::currentDate();
    return {{QStringLiteral("PROJECT_NAME"), name},
            {QStringLiteral("PROJECT_NAME_LOWER"), name.toLower()},
            {QStringLiteral("ID_PREFIX"), prefix},
            {QStringLiteral("ISO_DATE"), today.toString(Qt::ISODate)},
            {QStringLiteral("YEAR"), QString::number(today.year())}};
}

// Copies the template with its blanks filled, permissions kept and links kept
// as links; the reason on failure.
QString copyFilled(const QString &from, const QString &to, const QMap<QString, QString> &values) {
    const auto files = filesIn(from);
    if (!files) return tooBig();
    for (const QString &rel : *files) {
        const QString dest = QDir::cleanPath(to + QLatin1Char('/') + filled(rel, values));
        if (!dest.startsWith(to + QLatin1Char('/')))
            return QObject::tr("The template names a file outside the project: %1").arg(rel);
        const QString failed = QObject::tr("Could not copy %1 from the template.").arg(rel);
        const QString source = from + QLatin1Char('/') + rel;
        if (!QDir().mkpath(QFileInfo(dest).path())) return failed;
        if (QFileInfo(source).isSymLink()) {
            std::error_code error;
            std::filesystem::copy_symlink(QFile::encodeName(source).toStdString(),
                                          QFile::encodeName(dest).toStdString(), error);
            if (error) return failed;
            continue;
        }
        QFile in(source);
        QFile out(dest);
        if (!in.open(QIODevice::ReadOnly) || !out.open(QIODevice::WriteOnly | QIODevice::NewOnly)) return failed;
        const QByteArray bytes = filledBytes(in.readAll(), values);
        if (out.write(bytes) != bytes.size() || !out.flush()
            || !out.setPermissions(in.permissions() | QFileDevice::ReadOwner | QFileDevice::WriteOwner))
            return QObject::tr("Could not write %1.").arg(dest);
    }
    return {};
}

struct Ran {
    bool ok = false;
    QByteArray out;
    QString lastLine;   // of its error text, for a note
};

// Ants' environment without the variables that point git at another
// repository than the folder it runs in.
QProcessEnvironment cleanEnvironment() {
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    for (const QString &name : GitSafety::repositoryEnvVars()) env.remove(name);
    return env;
}

// Runs one program in `dir`. Past `timeoutMs` it is stopped with everything it
// started.
Ran run(const QString &dir, int timeoutMs, const QString &program, const QStringList &args) {
    QProcess p;
    ProcessGroup::startsOwnGroup(p);
    p.setWorkingDirectory(dir);
    p.setStandardInputFile(QProcess::nullDevice());
    p.setProcessEnvironment(cleanEnvironment());
    p.start(program, args);
    if (!p.waitForStarted()) return {false, {}, p.errorString()};
    const qint64 pid = p.processId();
    if (!p.waitForFinished(timeoutMs)) {
        ProcessGroup::signalGroup(pid, SIGKILL);
        p.waitForFinished(2000);
        return {false, {}, QObject::tr("it took too long")};
    }
    Ran r;
    r.ok = p.exitStatus() == QProcess::NormalExit && p.exitCode() == 0;
    r.out = p.readAllStandardOutput();
    QByteArray said = p.readAllStandardError().trimmed();
    if (said.isEmpty()) said = r.out.trimmed();
    r.lastLine = QString::fromUtf8(said.mid(said.lastIndexOf('\n') + 1));
    return r;
}

// The same, on the host when Ants is a Flatpak, which holds no git. Not
// HostExec::start: that turns git's hooks off, and the first commit is to run
// the template's.
Ran runOnHost(const QString &dir, int timeoutMs, const QString &program, const QStringList &args) {
    const auto launch = HostExec::wrap(program, args, dir, cleanEnvironment(), HostExec::inFlatpak());
    return run(dir, timeoutMs, launch.program, launch.args);
}

// Turns on the hooks the template ships. Git never reads hooks from a copied
// folder, so without this they look installed and do nothing.
void turnOnHooks(const QString &dir, int timeoutMs, QStringList *notes) {
    const QString script = dir + QStringLiteral("/scripts/setup-hooks.sh");
    if (QFileInfo::exists(script)) {
        // Through sh, which HostExec::wrap knows how to clean the environment of.
        const Ran r = runOnHost(dir, timeoutMs, QStringLiteral("/bin/sh"),
                                {QStringLiteral("-c"), QStringLiteral("exec \"$0\""), script});
        if (!r.ok) {
            *notes << QObject::tr("The template's checks are off: its set-up script failed (%1).").arg(r.lastLine);
            return;
        }
    }
    if (!QFileInfo(dir + QStringLiteral("/.githooks")).isDir()) return;
    const Ran r = runOnHost(dir, timeoutMs, QStringLiteral("git"),
                            {QStringLiteral("config"), QStringLiteral("--get"), QStringLiteral("core.hooksPath")});
    if (r.out.trimmed() != ".githooks")
        *notes << QObject::tr("The template's checks are off: nothing turned on its .githooks folder.");
}

// Writes .ants/project.json and puts the roadmap in the store, so both are in
// the first commit.
void registerWithAnts(const Request &r, QStringList *notes) {
    if (r.mcpd.isEmpty()) {
        *notes << QObject::tr("The Ants MCP tools were not found, so the project is not registered with them.");
        return;
    }
    // False, with a note, when the verb refuses; the steps after it need it.
    const auto call = [&](const char *verb, QJsonObject args) {
        args.insert(QStringLiteral("caller_cwd"), r.targetDir);
        const Ran ran = run(r.targetDir, r.stepTimeoutMs, r.mcpd, {QStringLiteral("--call"), QLatin1String(verb),
            QString::fromUtf8(QJsonDocument(args).toJson(QJsonDocument::Compact))});
        const QJsonObject reply = QJsonDocument::fromJson(ran.out).object();
        if (reply.value(QStringLiteral("ok")).toBool()) return true;
        QString why = reply.value(QStringLiteral("error")).toString();
        if (why.isEmpty()) why = ran.lastLine;
        *notes << QObject::tr("The project is not fully registered with the Ants MCP tools: %1 said %2")
                      .arg(QLatin1String(verb), why);
        return false;
    };
    // init refuses a settings file that is there; the template's own is kept.
    const bool settled = (QFileInfo::exists(r.targetDir + QStringLiteral("/.ants/project.json"))
                          || call("project_settings", {{QStringLiteral("op"), QStringLiteral("init")}}))
        && call("project_settings", {{QStringLiteral("op"), QStringLiteral("set")},
                                     {QStringLiteral("id_format"),
                                      QJsonObject{{QStringLiteral("prefix"), r.idPrefix}}}});
    if (!settled || !QFileInfo::exists(r.targetDir + QStringLiteral("/ROADMAP.md"))) return;
    if (call("roadmap_migrate", {{QStringLiteral("project_name"), r.name}}))
        call("roadmap_log", {{QStringLiteral("op"), QStringLiteral("render")}});
}

}  // namespace

QList<Template> known(const QStringList &packDirs) {
    QList<Template> found;
    const auto add = [&found](const QString &label, const QString &dir) {
        if (QFileInfo(dir).isDir()) found.append({label, dir});
    };
    add(QObject::tr("My template (~/.claude/skeleton)"),
        ConfigPaths::claudeHome() + QStringLiteral("/skeleton/files"));
    for (const QString &pack : packDirs) {
        const auto before = found.size();
        add(QObject::tr("Ants starter project"),
            pack + QStringLiteral("/plugins/ants-workflow/skeleton/files"));
        if (found.size() > before) break;
    }
    return found;
}

QStringList blanksToAsk(const QString &templateDir, QString *error) {
    const auto files = filesIn(templateDir);
    if (!files) *error = tooBig();
    else if (files->isEmpty()) *error = QObject::tr("That folder holds no files.");
    if (!files) return {};
    QSet<QString> names;
    const auto collect = [&names](const QString &text) {
        for (auto it = blankRe().globalMatch(text); it.hasNext();) names.insert(it.next().captured(1));
    };
    for (const QString &rel : *files) {
        collect(rel);
        QFile f(templateDir + QLatin1Char('/') + rel);
        if (QFileInfo(f).isSymLink() || !f.open(QIODevice::ReadOnly)) continue;
        if (const QByteArray bytes = f.readAll(); isText(bytes)) collect(QString::fromLatin1(bytes));
    }
    const auto own = ownValues({}, {});
    QStringList ask;
    for (const QString &name : std::as_const(names))
        if (!own.contains(name)) ask << name;
    ask.sort();
    return ask;
}

QString nameProblem(const QString &name) {
    static const QRegularExpression ok(QStringLiteral("\\A[\\p{L}\\p{N}](?:[\\p{L}\\p{N} _.-]{0,62}[\\p{L}\\p{N}])?\\z"));
    if (ok.match(name).hasMatch()) return {};
    return QObject::tr("Use letters, numbers, spaces, dots, hyphens and underscores, starting and ending "
                       "with a letter or number.");
}

QString prefixProblem(const QString &prefix) {
    if (RoadmapFoldIn::isValidIdPrefix(prefix)) return {};
    return QObject::tr("Use 1 to 16 letters, numbers, hyphens or underscores, with at least one letter, "
                       "starting with a letter or number.");
}

QString suggestedPrefix(const QString &name) {
    QString capitals, letters;
    for (const QChar c : name) {
        if (c.unicode() > 127 || !c.isLetterOrNumber()) continue;
        letters += c;
        if (c.isUpper()) capitals += c;
    }
    const QString prefix = capitals.size() >= 2 ? capitals.left(6) : letters.left(4).toUpper();
    return prefixProblem(prefix).isEmpty() ? prefix : QString();
}

QString targetProblem(const QString &targetDir) {
    const QFileInfo target(targetDir);
    if (!target.exists() && !target.isSymLink()) return {};
    if (target.isDir()
        && QDir(targetDir).isEmpty(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot))
        return {};
    return QObject::tr("%1 already exists and is not empty.").arg(targetDir);
}

Result create(const Request &request) {
    Request r = request;
    r.targetDir = QDir::cleanPath(QDir(r.targetDir).absolutePath());
    if (const QString why = targetProblem(r.targetDir); !why.isEmpty()) return {why, {}};
    if (QFileInfo::exists(r.targetDir)) r.targetDir = QFileInfo(r.targetDir).canonicalFilePath();
    if (!r.templateDir.isEmpty()) {
        r.templateDir = QDir::cleanPath(QDir(r.templateDir).absolutePath());
        if ((r.targetDir + QLatin1Char('/')).startsWith(r.templateDir + QLatin1Char('/')))
            return {QObject::tr("The new project cannot be inside its template."), {}};
    }
    const QString notMade = QObject::tr("Could not create %1.").arg(r.targetDir);
    if (r.templateDir.isEmpty()) return {QDir().mkpath(r.targetDir) ? QString() : notMade, {}};

    QMap<QString, QString> values = r.blanks;
    values.insert(ownValues(r.name, r.idPrefix));
    // Copied beside the target and moved into place whole, so a copy that fails
    // leaves nothing behind. rename() replaces an empty folder and no other.
    const QString parent = QFileInfo(r.targetDir).path();
    if (!QDir().mkpath(parent)) return {notMade, {}};
    QTemporaryDir staging(parent + QStringLiteral("/.new-project-XXXXXX"));
    const QString copy = staging.filePath(QStringLiteral("copy"));
    if (!staging.isValid() || !QDir().mkpath(copy)) return {notMade, {}};
    if (const QString why = copyFilled(r.templateDir, copy, values); !why.isEmpty()) return {why, {}};
    if (std::rename(QFile::encodeName(copy).constData(), QFile::encodeName(r.targetDir).constData()) != 0)
        return {notMade, {}};

    Result result;
    const auto git = [&r](const QStringList &args) {
        return runOnHost(r.targetDir, r.stepTimeoutMs, QStringLiteral("git"), args);
    };
    // The template's CI runs on pushes to main, so the branch is named.
    if (const Ran made = git({QStringLiteral("init"), QStringLiteral("-q"), QStringLiteral("-b"),
                              QStringLiteral("main")}); !made.ok) {
        result.notes << QObject::tr("The project has no history: git did not start (%1).").arg(made.lastLine);
        return result;
    }
    turnOnHooks(r.targetDir, r.stepTimeoutMs, &result.notes);
    registerWithAnts(r, &result.notes);
    Ran saved = git({QStringLiteral("add"), QStringLiteral("-A")});
    if (saved.ok)
        saved = git({QStringLiteral("commit"), QStringLiteral("-q"), QStringLiteral("-m"),
                     QStringLiteral("chore: scaffold from the template")});
    if (!saved.ok)
        result.notes << QObject::tr("The first commit was not made: %1").arg(saved.lastLine);
    return result;
}

}  // namespace ProjectTemplate
