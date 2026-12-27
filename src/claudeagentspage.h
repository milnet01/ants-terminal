// ANTS-7218 — the Claude panel's Agents page: one card per helper agent the
// current tab's Claude is running, with what each is doing.

#pragma once

#include <functional>
#include <memory>

#include "claudeagentcards.h"
#include "claudepanel.h"

class QLabel;
class QScrollArea;
class QVBoxLayout;

class ClaudeAgentsPage : public ClaudePanelPage {
    Q_OBJECT
public:
    // The current tab's Claude chat; an empty transcript means it has none.
    struct Chat {
        QString transcript;
        QList<ClaudeBackgroundTask> tasks;
    };

    explicit ClaudeAgentsPage(std::function<Chat()> chat, QWidget *parent = nullptr);

    void refresh() override;   // the cards follow once a worker has read them
    void setThemeColors(const QColor &background, const QColor &text) override;

private:
    void showCards(const QString &transcript, const QList<ClaudeAgentCard> &cards);

    std::function<Chat()> m_chat;
    // Used by one worker at a time, which can outlive the panel.
    std::shared_ptr<ClaudeAgentReader> m_reader = std::make_shared<ClaudeAgentReader>();
    bool m_reading = false;
    bool m_askAgain = false;   // refresh() was called while a worker read
    QLabel *m_heading = nullptr;
    QScrollArea *m_scroll = nullptr;
    QVBoxLayout *m_layout = nullptr;   // the labels, then a stretch
    QList<QLabel *> m_labels;          // one per agent
    bool m_asCards = true;             // else a line each
};
