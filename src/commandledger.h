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
    // `text` with passwords, tokens and keys masked, in the forms a command
    // line gives them, and control characters removed.
    static QString redacted(QString text);
    // SHA-256 prefix of the failure text with volatile details folded away.
    static QString fingerprint(const QString &tail);
    // Read-only, on the MCP worker. Root is the canonical caller_cwd.
    static QJsonObject history(const QString &path, const QString &root, const QJsonObject &args);
    struct Recurrence {
        QString command, fingerprint;
        qint64 lastSeenMs, failedMs, passedMs;
    };
    // Project failures that previously passed, newest first. Times are command starts.
    static QList<Recurrence> seenBefore(const QString &path, const QString &root, qint64 nowMs);
    // On the MCP worker. All matches share one Git time budget.
    static QString withSeenBefore(const QString &body, const QString &path, const QString &root,
                                  qint64 nowMs, int gitBudgetMs = 1000);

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
