// ANTS-7220 — the Claude panel's Waiting page: every tab whose Claude is waiting
// on the user, and what for. The other pages are about the current tab only.

#pragma once

#include <QPointer>

#include <functional>
#include <memory>

#include "claudepanel.h"
#include "claudewaits.h"

class ClaudeCardList;
class QLabel;

// A tab whose Claude shows a prompt or has ended its turn.
struct ClaudeIdleTab {
    QPointer<QObject> terminal;
    QString name;
    ClaudeWaitReader::Chat chat;
};

class ClaudeWaitingPage : public ClaudePanelPage {
    Q_OBJECT
public:
    explicit ClaudeWaitingPage(std::function<QList<ClaudeIdleTab>()> idle, QWidget *parent = nullptr);

    void refresh() override;   // the cards follow once a worker has read the chats
    void setThemeColors(const QColor &background, const QColor &text) override;

signals:
    void chosen(QObject *terminal);

private:
    struct Waiting {
        ClaudeIdleTab tab;
        ClaudeWait wait;
    };
    void showWaiting(const QList<Waiting> &waiting);

    std::function<QList<ClaudeIdleTab>()> m_idle;
    std::shared_ptr<ClaudeWaitReader> m_reader = std::make_shared<ClaudeWaitReader>();
    QList<QPointer<QObject>> m_terminals;   // one per card
    QLabel *m_heading = nullptr;
    ClaudeCardList *m_list = nullptr;
};
