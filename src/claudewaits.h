// What each Claude chat is waiting on the user for (ANTS-7220).

#pragma once

#include <QHash>
#include <QList>
#include <QString>
#include <QStringList>

#include <optional>
#include <utility>

#include "claudetranscriptwalker.h"

// The question a reply leaves the user with: the last one in its last three
// paragraphs, code blocks left out.
struct ClaudeQuestion {
    QString     text;      // empty when it asks none
    QStringList answers;   // replies that fit it, to offer as buttons (ANTS-7222)
};
ClaudeQuestion claudeClosingQuestion(const QString &reply);

struct ClaudeWait {
    QString     what;          // "Asks: Ship it?"
    qint64      sinceMs = 0;   // the chat's newest event, 0 for unknown
    QStringList answers = {};  // as ClaudeQuestion's
};

// Reads the ends of the chats, each on from where it stopped before. Use it off
// the GUI thread, one thread at a time.
class ClaudeWaitReader {
public:
    struct Chat {
        QString transcript;
        bool    prompting = false;   // Claude Code shows a prompt it cannot pass, else its turn is over
        QString permission = {};     // the permission rule a prompt would add, where known
    };
    // None for a chat that finished without a question.
    std::optional<ClaudeWait> read(const Chat &chat);

private:
    struct End {
        ClaudeTranscript::Cursor cursor;
        QString reply;                               // Claude's last text, empty once the user has spoken
        QList<std::pair<QString, QString>> asking;   // its question and plan calls without an answer: id, words

        void fold(const QJsonObject &ev);
    };
    QHash<QString, End> m_ends;   // by transcript path
};
