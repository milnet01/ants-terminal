#include "claudeaddon.h"

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QList>
#include <QStandardPaths>
#include <QUuid>

#include <algorithm>

namespace ClaudeAddon {

namespace {

QByteArray readAll(const QString &path) {
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}

bool ask(const QByteArray &request) {
    QFile f(requestsPath());
    if (!f.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Unbuffered)) return false;
    f.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    // One write, so two windows asking at once cannot mix their lines.
    const QByteArray line = request + '\n';
    return f.write(line) == line.size();
}

// Whether the process is an add-on's `tail` on the requests file.
bool listens(const QString &pid) {
    const QList<QByteArray> args = readAll(QStringLiteral("/proc/%1/cmdline").arg(pid)).split('\0');
    return args.first().endsWith("tail") && args.size() > 1
        && QDir::cleanPath(QFile::decodeName(args.at(args.size() - 2))) == requestsPath();
}

}  // namespace

QString requestsPath() {
    return QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) +
           QStringLiteral("/ants-terminal/session-requests");
}

bool askToCompact(const QString &sessionId) {
    // fromString() lets text after the id pass.
    if (const QUuid id = QUuid::fromString(sessionId);
        id.isNull() || id.toString(QUuid::WithoutBraces) != sessionId)
        return false;
    return ask("compact " + sessionId.toLatin1());
}

bool askToReconnect() {
    return ask("reconnect");
}

bool hears(pid_t claudePid) {
    if (claudePid <= 0) return false;
    const QString tasks = QStringLiteral("/proc/%1/task").arg(claudePid);
    for (const QString &tid : QDir(tasks).entryList(QDir::Dirs | QDir::NoDotAndDotDot))
        for (const QByteArray &child : readAll(tasks + QLatin1Char('/') + tid + QStringLiteral("/children")).split(' '))
            if (!child.isEmpty() && listens(QLatin1String(child))) return true;
    return false;
}

int listeners() {
    const QStringList pids = QDir(QStringLiteral("/proc")).entryList({QStringLiteral("[0-9]*")}, QDir::Dirs);
    return int(std::count_if(pids.begin(), pids.end(), listens));
}

}  // namespace ClaudeAddon
