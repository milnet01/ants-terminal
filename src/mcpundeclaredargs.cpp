// ANTS-4659 — see mcpundeclaredargs.h.
#include "mcpundeclaredargs.h"

#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStandardPaths>
#include <QThreadPool>

#include "jsonlfile.h"

namespace McpUndeclaredArgs {

QString defaultLedgerPath() {
    return QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation)
        + QStringLiteral("/ants-terminal/mcp-undeclared-args.jsonl");
}

QByteArray recordLine(const QString &ts, const QString &tool,
                      const QStringList &keys) {
    QJsonArray kept;
    for (int i = 0; i < keys.size() && i < kMaxKeysPerRecord; ++i)
        kept.append(keys.at(i).left(kMaxKeyChars));
    QJsonObject o;
    o[QStringLiteral("ts")]   = ts;
    o[QStringLiteral("tool")] = tool;
    o[QStringLiteral("keys")] = kept;
    if (keys.size() > kMaxKeysPerRecord)
        o[QStringLiteral("keys_dropped")] = keys.size() - kMaxKeysPerRecord;
    return QJsonDocument(o).toJson(QJsonDocument::Compact);
}

namespace {

QString nowIso8601() {
    return QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
}

// ANTS-6990 — one worker, so queued appends land one at a time, in call
// order (the pattern of SessionManager's savePool).
QThreadPool &appendPool() {
    static QThreadPool pool;
    static const bool configured = [] {
        pool.setMaxThreadCount(1);
        pool.setExpiryTimeout(-1);
        return true;
    }();
    (void)configured;
    return pool;
}

bool appendLine(const QString &path, const QByteArray &line, qint64 capBytes) {
    return JsonlFile::appendLine(path, line, [capBytes](QList<QByteArray> lines) {
        return JsonlFile::dropOldestToCap(std::move(lines), capBytes);
    });
}

}  // namespace

bool appendRecord(const QString &path, const QString &tool,
                  const QStringList &keys, qint64 capBytes) {
    return appendLine(path, recordLine(nowIso8601(), tool, keys),
                      capBytes);
}

void appendRecordAsync(const QString &path, const QString &tool,
                       const QStringList &keys, qint64 capBytes) {
    // Stamped now, so a queued line keeps the time of its call.
    const QByteArray line = recordLine(nowIso8601(), tool, keys);
    appendPool().start([path, line, capBytes] { appendLine(path, line, capBytes); });
}

void waitForPendingAppends() { appendPool().waitForDone(); }

}  // namespace McpUndeclaredArgs
