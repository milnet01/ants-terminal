// ANTS-7220, ANTS-7222 — the Claude panel's Waiting page: every tab whose Claude
// is waiting on the user, what for, and buttons to answer it with. The other
// pages are about the current tab only.

#pragma once

#include <QHash>
#include <QPointer>

#include <functional>
#include <memory>
#include <optional>

#include "claudepanel.h"
#include "claudewaits.h"

class ClaudeCardList;
class QLabel;

// A tab whose Claude shows a prompt or has ended its turn, or whose program says
// that it waits.
struct ClaudeIdleTab {
    QPointer<QObject> terminal;
    QString name;
    ClaudeWaitReader::Chat chat;
    std::optional<ClaudeWait> wait = {};   // of another program, which has no chat to read (ANTS-8107)
};

class ClaudeWaitingPage : public ClaudePanelPage {
    Q_OBJECT
public:
    explicit ClaudeWaitingPage(std::function<QList<ClaudeIdleTab>()> idle, QWidget *parent = nullptr);

    void refresh() override;   // the cards follow once a worker has read the chats
    void setThemeColors(const QColor &background, const QColor &text) override;

    // The answer reached Claude: its question gets no more buttons.
    void noteSent(QObject *terminal);

signals:
    void chosen(QObject *terminal);
    // A click on an answer reads the chats again first. Either the card's
    // question is still what Claude's chat ends on, or the click lapsed.
    void answered(QObject *terminal, const QString &answer);
    void lapsed();

private:
    struct Waiting {
        ClaudeIdleTab tab;
        ClaudeWait wait;
    };
    struct Click {
        QObject *terminal = nullptr;   // to compare only
        QString  question;
        QString  answer;
    };
    void draw();
    void settleClick();

    std::function<QList<ClaudeIdleTab>()> m_idle;
    std::shared_ptr<ClaudeWaitReader> m_reader = std::make_shared<ClaudeWaitReader>();
    QList<Waiting> m_waiting;             // one per card
    std::optional<Click> m_click;         // waits for the chats to be read again
    QHash<QObject *, qint64> m_sent;      // when each terminal was last sent an answer
    QLabel *m_heading = nullptr;
    ClaudeCardList *m_list = nullptr;
};
