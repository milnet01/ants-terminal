#include "claudeagentspage.h"

#include <QDateTime>
#include <QLabel>
#include <QVBoxLayout>

#include "claudecardlist.h"

ClaudeAgentsPage::ClaudeAgentsPage(std::function<Chat()> chat, QWidget *parent)
    : ClaudePanelPage(parent), m_chat(std::move(chat)) {
    m_heading = newHeading();
    m_list = new ClaudeCardList(tr("Helper agents"), /*clickable=*/false);
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    layout->addWidget(m_heading);
    layout->addWidget(m_list, 1);
}

void ClaudeAgentsPage::setThemeColors(const QColor &background, const QColor &text) {
    m_list->setThemeColors(this, background, text);
}

void ClaudeAgentsPage::refresh() {
    const Chat chat = m_chat();
    readThenShow([reader = m_reader, chat] { return reader->read(chat.transcript, chat.tasks); },
                 [this, transcript = chat.transcript](const QList<ClaudeAgentCard> &cards) {
        showCards(transcript, cards);
    });
}

void ClaudeAgentsPage::showCards(const QString &transcript, const QList<ClaudeAgentCard> &agents) {
    // More than this and each agent gets one line instead of a card.
    constexpr qsizetype kMostCards = 6;
    // A long command would push the other cards out of sight.
    constexpr qsizetype kDoingChars = 90;
    m_heading->setText(transcript.isEmpty() ? tr("No Claude chat in this tab")
                       : agents.isEmpty()   ? tr("No helper agents running in the background")
                                            : tr("Helper agents running: %1").arg(agents.size()));
    const bool asCards = agents.size() <= kMostCards;
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    QList<ClaudeCardList::Card> cards;
    for (const ClaudeAgentCard &a : agents)
        cards.append(asCards ? ClaudeCardList::Card{a.card(now, kDoingChars), a.card(now, a.doing.size())}
                             : ClaudeCardList::Card{a.row(now)});
    m_list->setCards(cards, asCards ? ClaudeCardList::Form::Cards : ClaudeCardList::Form::Lines);
}
