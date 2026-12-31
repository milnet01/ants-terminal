#include "claudeaddon.h"

#include "cachesweep.h"

#include <QByteArray>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QList>
#include <QRegularExpression>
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

bool isSessionId(const QString &text) {
    // fromString() lets text after the id pass.
    const QUuid id = QUuid::fromString(text);
    return !id.isNull() && id.toString(QUuid::WithoutBraces) == text;
}

// Whether the process is an add-on's `tail` on the requests file.
bool listens(const QString &pid) {
    const QList<QByteArray> args = readAll(QStringLiteral("/proc/%1/cmdline").arg(pid)).split('\0');
    if (!args.first().endsWith("tail") || args.size() < 2) return false;
    // Claude gets the add-on's folder with its links resolved.
    const QFileInfo heard(QDir::cleanPath(QFile::decodeName(args.at(args.size() - 2))));
    const QFileInfo asked(requestsPath());
    const QString folder = QDir(heard.path()).canonicalPath();   // empty when it is gone
    return heard.fileName() == asked.fileName() && !folder.isEmpty()
        && folder == QDir(asked.path()).canonicalPath();
}

}  // namespace

QString requestsPath() {
    return QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) +
           QStringLiteral("/ants-terminal/session-requests");
}

QString contextsDir() {
    const QString dir = QFileInfo(requestsPath()).path() + QStringLiteral("/contexts/");
    QDir().mkpath(dir);
    return dir;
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

std::optional<QString> takeRepeatedTool(const QString &sessionId) {
    if (!isSessionId(sessionId)) return std::nullopt;
    const QFileInfo report(contextsDir() + sessionId + QStringLiteral(".repeat"));
    if (!report.exists()) return std::nullopt;
    // Older: from before this terminal watched the chat, and no news.
    constexpr int kNewsForSecs = 120;
    const bool isNews = report.lastModified().secsTo(QDateTime::currentDateTime()) < kNewsForSecs;
    // An MCP tool is named mcp__<server>__<tool>.
    const QString tool = QString::fromUtf8(readAll(report.filePath())).section(QStringLiteral("__"), -1);
    QFile::remove(report.filePath());
    static const QRegularExpression kName(QStringLiteral("\\A[\\w.-]{1,64}\\z"));
    return isNews && kName.match(tool).hasMatch() ? std::optional(tool) : std::nullopt;
}

void tidyContexts() {
    constexpr qint64 kKeptSecs = 30 * 24 * 60 * 60;
    CacheSweep::removeOlderThan(contextsDir(), kKeptSecs, {QStringLiteral("*")});
}

bool answerPermission(const QString &token, const QString &answer) {
    return ask("answer " + token.toLatin1() + ' ' + answer.toLatin1());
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

bool isMissing(pid_t claudePid, qint64 processStartMs, qint64 lastRequestMs) {
    if (claudePid <= 0 || lastRequestMs <= processStartMs || hears(claudePid)) return false;
    const QDir files(QFileInfo(requestsPath()).path() + QStringLiteral("/claude-mod/hooks"));
    for (const QFileInfo &file : files.entryInfoList(QDir::Files))
        if (file.lastModified().toMSecsSinceEpoch() >= lastRequestMs) return false;
    return true;
}

int listeners() {
    const QStringList pids = QDir(QStringLiteral("/proc")).entryList({QStringLiteral("[0-9]*")}, QDir::Dirs);
    return int(std::count_if(pids.begin(), pids.end(), listens));
}

}  // namespace ClaudeAddon
