// ANTS-1108 — runs one Ants MCP verb as `ants-mcpd --call` in a child process,
// so a window can do a project step without Claude (docs/decisions/0006).
#pragma once

#include <QJsonObject>
#include <QObject>
#include <QString>

#include <functional>

class QProcess;

class McpdRunner : public QObject {
    Q_OBJECT
public:
    using Done = std::function<void(const QJsonObject &reply)>;

    // `mcpd` is the ants-mcpd to run, `root` the project's folder.
    McpdRunner(const QString &mcpd, const QString &root, QObject *parent = nullptr);
    // A call still running goes on by itself, so that a write to the roadmap is
    // not cut off; its `done` is not called. stop() first where it must end.
    ~McpdRunner() override;

    // Starts `verb` and returns at once. `done` gets the verb's reply; where
    // there is none, {"ok": false, "error": why}.
    void call(const QString &verb, QJsonObject args, Done done);
    // Stops the calls running now, with whatever they started. Their `done`
    // gets a reply with "stopped": true.
    void stop();
    // The `error` of a reply that is not ok, or empty.
    static QString problem(const QJsonObject &reply);

private:
    QString m_mcpd;
    QString m_root;
};
