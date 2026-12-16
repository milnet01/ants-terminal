// ANTS-5340 — see mcpdversion.h.

#include "mcpdversion.h"
#include "antsversion.h"

// cppcheck-suppress missingInclude  // ANTS-1682: generated at build time
#include "build_info.h"
#include "procstat.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QDeadlineTimer>
#include <QStandardPaths>

#include <memory>
#include <vector>

#include <unistd.h>

namespace mcpd {

namespace {

bool isExecutableFile(const QString &path) {
    const QFileInfo fi(path);
    return !path.isEmpty() && fi.isFile() && fi.isExecutable();
}

// The user-level registration only: that is the one `claude mcp add` writes
// by default, and the one this project's README tells the user to run.
QString registeredCommand(const QString &claudeJsonPath) {
    QFile f(claudeJsonPath);
    if (!f.open(QIODevice::ReadOnly)) return {};
    const QJsonObject root = QJsonDocument::fromJson(f.readAll()).object();
    return root.value(QStringLiteral("mcpServers")).toObject()
        .value(QStringLiteral("ants")).toObject()
        .value(QStringLiteral("command")).toString();
}

qint64 parentOf(qint64 pid) {
    QFile f(QStringLiteral("/proc/%1/stat").arg(pid));
    if (!f.open(QIODevice::ReadOnly)) return 0;
    return procstat::ppid(QString::fromUtf8(f.readAll()));
}

QList<qint64> ancestorsOf(qint64 pid) {
    QList<qint64> chain;
    for (qint64 p = parentOf(pid); p > 0 && !chain.contains(p); p = parentOf(p))
        chain.append(p);
    return chain;
}

}  // namespace

QString versionLine() {
    return QStringLiteral("ants-mcpd %1 · %2 %3 (%4) · commit %5")
        .arg(QStringLiteral(ANTS_VERSION),
             QString::fromLatin1(ANTS_BUILD_DATE),
             QString::fromLatin1(ANTS_BUILD_TIME),
             QString::fromLatin1(ANTS_BUILD_TYPE),
             QString::fromLatin1(ANTS_BUILD_COMMIT));
}

QString locateBinary(const QString &claudeJsonPath, const QString &appDir) {
    QString registered = registeredCommand(claudeJsonPath);
    if (isExecutableFile(registered)) return registered;
    QString sibling = appDir + QStringLiteral("/ants-mcpd");
    if (isExecutableFile(sibling)) return sibling;
    return QStandardPaths::findExecutable(QStringLiteral("ants-mcpd"));
}

QString queryVersion(const QString &binary, int timeoutMs) {
    return queryVersion(Launch{binary, {}}, timeoutMs);
}

// ANTS-5558 — the args go before `--version`, so an AppImage registration is
// asked `$APPIMAGE --mcpd --version` rather than starting the terminal.
QString queryVersion(const Launch &launch, int timeoutMs) {
    return queryVersions({launch}, timeoutMs).value(0);
}

QStringList queryVersions(const QList<Launch> &launches, int timeoutMs) {
    std::vector<std::unique_ptr<QProcess>> procs;
    for (const Launch &launch : launches) {
        auto p = std::make_unique<QProcess>();
        if (!launch.program.isEmpty()) {
            p->setStandardInputFile(QProcess::nullDevice());
            p->start(launch.program, launch.args + QStringList{QStringLiteral("--version")});
        }
        procs.push_back(std::move(p));
    }
    const QDeadlineTimer deadline(timeoutMs);
    QStringList out;
    for (const auto &p : procs) {
        if (!p->waitForFinished(static_cast<int>(deadline.remainingTime()))) {
            p->kill();
            p->waitForFinished(1000);
            out.append(QString());
            continue;
        }
        const bool ok = p->exitStatus() == QProcess::NormalExit && p->exitCode() == 0;
        out.append(ok ? QString::fromUtf8(p->readAllStandardOutput())
                            .section(QLatin1Char('\n'), 0, 0).trimmed()
                      : QString());
    }
    return out;
}

QList<RunningCopy> runningCopies(int timeoutMs) {
    // readlink on another user's /proc/<pid>/exe fails, so only this user's
    // processes are ever read.
    static const QString kDeleted = QStringLiteral(" (deleted)");
    QList<RunningCopy> out;
    QList<Launch> exes;
    const QDir proc(QStringLiteral("/proc"));
    for (const QString &entry : proc.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        bool ok = false;
        const qint64 pid = entry.toLongLong(&ok);
        if (!ok || pid <= 0) continue;
        const QString exePath = QStringLiteral("/proc/%1/exe").arg(pid);
        // Raw readlink: the kernel's " (deleted)" suffix must survive intact.
        char buf[4096];
        const ssize_t n = ::readlink(QFile::encodeName(exePath).constData(),
                                     buf, sizeof(buf));
        if (n <= 0) continue;
        QString target = QFile::decodeName(QByteArray(buf, n));
        RunningCopy copy;
        copy.pid = pid;
        if (target.endsWith(kDeleted)) {
            copy.replaced = true;
            target.chop(kDeleted.size());
        }
        // A rebuild's linker may leave a temporary name (".ants-mcpd.NNN")
        // behind the deleted target, so match that too.
        const QString base = target.section(QLatin1Char('/'), -1);
        if (base != QLatin1String("ants-mcpd")
            && !base.startsWith(QLatin1String(".ants-mcpd.")))
            continue;
        exes.append(Launch{exePath, {}});
        copy.ancestors = ancestorsOf(pid);
        out.append(copy);
    }
    const QStringList versions = queryVersions(exes, timeoutMs);
    for (qsizetype i = 0; i < out.size(); ++i) out[i].version = versions.at(i);
    return out;
}

bool isStale(const RunningCopy &copy, const QString &diskVersion) {
    return copy.replaced || copy.version.isEmpty() || copy.version != diskVersion;
}

QJsonObject readClaudeJson(const QString &claudeJsonPath) {
    QFile f(claudeJsonPath);
    if (!f.open(QIODevice::ReadOnly)) return {};
    return QJsonDocument::fromJson(f.readAll()).object();
}

Launch registeredLaunch(const QString &claudeJsonPath) {
    return registeredLaunch(readClaudeJson(claudeJsonPath));
}

Launch registeredLaunch(const QJsonObject &claudeJson) {
    const QJsonObject ants = claudeJson
        .value(QStringLiteral("mcpServers")).toObject()
        .value(QStringLiteral("ants")).toObject();
    Launch l;
    l.program = ants.value(QStringLiteral("command")).toString();
    for (const auto elems = ants.value(QStringLiteral("args")).toArray(); const auto &a : elems)
        l.args.append(a.toString());
    return l;
}

Launch locateLaunch(const QString &claudeJsonPath, const QString &appDir) {
    Launch reg = registeredLaunch(claudeJsonPath);
    if (isExecutableFile(reg.program)) return reg;
    // A fallback binary is not what was registered, so it runs with no args.
    return Launch{locateBinary(QString(), appDir), {}};
}

int projectRegistrationCount(const QString &claudeJsonPath) {
    return projectRegistrationCount(readClaudeJson(claudeJsonPath));
}

int projectRegistrationCount(const QJsonObject &claudeJson) {
    const QJsonObject projects = claudeJson.value(QStringLiteral("projects")).toObject();
    int n = 0;
    for (auto it = projects.constBegin(); it != projects.constEnd(); ++it)
        if (it.value().toObject().value(QStringLiteral("mcpServers"))
                .toObject().contains(QStringLiteral("ants")))
            ++n;
    return n;
}

}  // namespace mcpd
