// Remembers the commands run in each tab, and what the failed ones printed.

#pragma once

#include <QFuture>
#include <QJsonObject>
#include <QString>
#include <optional>

class QThread;

// One writer per window. The oldest commands go in batches, keeping at most
// 20,000 rows and a 32 MiB SQLite database. Only failures carry output.
class CommandLedger {
public:
    static constexpr int kTailLines = 20;
    static constexpr int kTailChars = 2000;
    struct Entry {
        QString tab, cwd, command;
        std::optional<int> exitCode;
        qint64 startedMs, durationMs;
        QString tail;
    };

    static QString defaultPath();
    // SHA-256 prefix of the failure text with volatile details folded away.
    static QString fingerprint(const QString &tail);
    // Read-only, on the MCP worker. Root is the canonical caller_cwd.
    static QJsonObject history(const QString &path, const QString &root, const QJsonObject &args);

    explicit CommandLedger(QString path = defaultPath());
    ~CommandLedger();
    Q_DISABLE_COPY(CommandLedger)

    // Queue work in arrival order. Neither call waits for the database.
    void record(Entry entry);
    // Reports whether the store and backups were cleared. The cutoff
    // also covers commands still running in other windows.
    QFuture<bool> forgetAll();

    // Drain the queue and report the thread of the latest insert.
    QThread *waitForWritesForTest();

private:
    class Writer;
    QString m_path;
    Writer *m_writer = nullptr;
    Writer *writer();
};
