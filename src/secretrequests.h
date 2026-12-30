// ANTS-7223 — the request_secret verb: starts an ants-secret-box window for each
// request and answers the calls that wait for it. It never holds the value.
// Contract: docs/specs/ANTS-7223-secret-box.md § 2.2.

#pragma once

#include <QByteArray>
#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QString>

#include <functional>

class QProcess;
class QTimer;

class SecretRequests : public QObject {
    Q_OBJECT
public:
    // Returns false when the call was cancelled, so nobody got the answer.
    using Reply = std::function<bool(const QJsonObject &)>;

    // The ants-secret-box beside this program.
    static QString installedProgram();
    explicit SecretRequests(QString program = installedProgram(), QObject *parent = nullptr);
    // Waits a moment for a window that is saving.
    ~SecretRequests() override;

    // Calls `reply` exactly once, now or later. `root` is the project's folder.
    void ask(const QString &root, const QJsonObject &args, const Reply &reply);
    // Closes every window and answers its calls. Nothing is saved.
    void closeAll();

    // For tests: how long a call waits, and an unread answer is kept.
    void setTimes(int waitMs, int keepMs) { m_waitMs = waitMs; m_keepMs = keepMs; }

private:
    struct Call {
        Reply   reply;
        QTimer *patience = nullptr;
    };
    struct Window {
        QJsonObject about;      // ok, name and file, for every reply but a refusal
        QProcess   *process = nullptr;
        QByteArray  output;
        QList<Call> calls;
    };
    struct Kept {
        QJsonObject answer;
        qint64      untilMs = 0;
    };
    void open(const QString &key, const QString &root, const QString &reason, const QJsonObject &about);
    void wait(const QString &key, const Reply &reply);
    void read(const QString &key);
    void finish(const QString &key, const QJsonObject &answer);

    const QString m_program;
    QHash<QString, Window> m_windows;   // by root, file and name
    QHash<QString, Kept> m_kept;        // answers that reached no call
    int m_waitMs = 5 * 60 * 1000;
    int m_keepMs = 10 * 60 * 1000;
};
