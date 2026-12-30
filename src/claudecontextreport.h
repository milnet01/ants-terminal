// What fills a Claude chat's context, and which chats just got too full
// (ANTS-5174). The add-on in the session answers with Claude Code's own figures,
// the ones its /context command shows; this words them.
// Contract: tests/features/claude_context_report/spec.md.

#pragma once

#include <QList>
#include <QSet>
#include <QString>
#include <QTime>

#include <optional>

struct ClaudeContextReport {
    struct Row {
        QString label;
        qint64  tokens = 0;
        bool    part = false;   // a part of the row above it
    };

    QList<Row> rows;            // what is in use, largest first
    qint64 freeTokens = 0;
    qint64 keptTokens = 0;      // held back for shrinking the chat
    qint64 windowTokens = 0;    // what Claude Code measures against
    qint64 shrinksAtTokens = 0; // where it compacts by itself, 0 where it does not

    // The answer to the question `ask` in `file`; none while the file holds
    // another, or is part-written.
    static std::optional<ClaudeContextReport> read(const QString &file, const QString &ask);

    QString table(QTime counted) const;   // rich text
};

// Each chat is reported once as it fills past a level, and again after it
// shrank well below it.
class ClaudeFillWatch {
public:
    struct Chat {
        QString session;
        QString name;           // its tab's
        int     percent = 0;
        bool    inView = false; // the user is looking at it
    };

    // The chats that are newly at `level` percent or more; none for a level of 0.
    QList<Chat> newlyFull(const QList<Chat> &chats, int level);

private:
    QSet<QString> m_told;       // by session
    int m_level = 0;
};
