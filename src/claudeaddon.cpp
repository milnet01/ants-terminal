#include "claudeaddon.h"

#include <QByteArray>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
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

// Written by the add-on's context.js.
QString contextsDir() {
    return QFileInfo(requestsPath()).path() + QStringLiteral("/contexts/");
}

bool isSessionId(const QString &text) {
    // fromString() lets text after the id pass.
    const QUuid id = QUuid::fromString(text);
    return !id.isNull() && id.toString(QUuid::WithoutBraces) == text;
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
    return isSessionId(sessionId) && ask("compact " + sessionId.toLatin1());
}

bool askWhatFillsContext(const QString &sessionId, const QString &question) {
    return isSessionId(sessionId) && ask("context " + sessionId.toLatin1() + ' ' + question.toLatin1());
}

QString contextAnswerPath(const QString &sessionId) {
    return contextsDir() + sessionId + QStringLiteral(".json");
}

qint64 contextWindow(const QString &sessionId, qint64 otherwise) {
    if (!isSessionId(sessionId)) return otherwise;
    const qint64 tokens = readAll(contextsDir() + sessionId + QStringLiteral(".window")).toLongLong();
    return tokens > 0 ? tokens : otherwise;
}

void tidyContexts() {
    constexpr int kKeptDays = 30;
    const QDateTime oldest = QDateTime::currentDateTime().addDays(-kKeptDays);
    const QFileInfoList reports = QDir(contextsDir()).entryInfoList(QDir::Files);
    for (const QFileInfo &report : reports)
        if (report.lastModified() < oldest) QFile::remove(report.filePath());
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
