#include "claudecompact.h"

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QList>
#include <QStandardPaths>
#include <QUuid>

namespace ClaudeCompact {

namespace {

QByteArray readAll(const QString &path) {
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}

}  // namespace

QString requestsPath() {
    return QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) +
           QStringLiteral("/ants-terminal/compact-requests");
}

bool request(const QString &sessionId) {
    // fromString() lets text after the id pass.
    if (const QUuid id = QUuid::fromString(sessionId);
        id.isNull() || id.toString(QUuid::WithoutBraces) != sessionId)
        return false;
    QFile f(requestsPath());
    if (!f.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Unbuffered)) return false;
    f.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    // One write, so two windows asking at once cannot mix their lines.
    const QByteArray line = sessionId.toLatin1() + '\n';
    return f.write(line) == line.size();
}

bool hears(pid_t claudePid) {
    if (claudePid <= 0) return false;
    const QString file = requestsPath();
    const QString tasks = QStringLiteral("/proc/%1/task").arg(claudePid);
    for (const QString &tid : QDir(tasks).entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        for (const QByteArray &child : readAll(tasks + QLatin1Char('/') + tid + QStringLiteral("/children")).split(' ')) {
            if (child.isEmpty()) continue;
            const QList<QByteArray> args =
                readAll(QStringLiteral("/proc/%1/cmdline").arg(QLatin1String(child))).split('\0');
            if (args.first().endsWith("tail") && args.size() > 1
                && QDir::cleanPath(QFile::decodeName(args.at(args.size() - 2))) == file)
                return true;
        }
    }
    return false;
}

}  // namespace ClaudeCompact
