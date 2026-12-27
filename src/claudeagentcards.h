// What each running helper agent of a Claude Code session is doing, for the
// Claude panel (ANTS-7218).

#pragma once

#include <QDateTime>
#include <QHash>
#include <QList>
#include <QString>

#include <utility>

#include "claudebgtasks.h"
#include "claudetranscriptwalker.h"

struct ClaudeAgentCard {
    QString   task;        // what it was started to do
    QString   type;        // the agent's type, and its model where recorded
    QString   doing;       // its newest tool call, or that it is thinking
    QDateTime startedAt;

    // "Find the parser\nExplore, opus · 2m 14s\nRead: src/a.cpp", the last line
    // cut after `doingChars` characters.
    QString card(qint64 nowMs, qsizetype doingChars) const;
    // The same on one line, without the type.
    QString row(qint64 nowMs) const;
};

// Reads the agents' transcripts, each only from where it stopped before. The
// first read of a long one takes a while, so use it off the GUI thread; one
// thread at a time.
class ClaudeAgentReader {
public:
    // One card per agent of `tasks` still running, in the order they started.
    // `transcript` is the session's own.
    QList<ClaudeAgentCard> read(const QString &transcript, const QList<ClaudeBackgroundTask> &tasks);

private:
    struct Agent {
        ClaudeTranscript::Cursor cursor;
        QString type;
        QString message;                              // the newest reply's id
        QList<std::pair<QString, QString>> running;   // its calls without a result: id, words
        QString newest;                               // the newest call of all, in words

        void fold(const QJsonObject &ev);
        QString doing() const;
    };
    QHash<QString, Agent> m_agents;   // by transcript path, those of other tabs too
};
