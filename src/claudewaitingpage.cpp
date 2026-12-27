#include "claudewaitingpage.h"

#include <QDateTime>
#include <QLabel>
#include <QVBoxLayout>

#include <algorithm>

#include "claudecachereport.h"
#include "claudecardlist.h"

ClaudeWaitingPage::ClaudeWaitingPage(std::function<QList<ClaudeIdleTab>()> idle, QWidget *parent)
    : ClaudePanelPage(parent), m_idle(std::move(idle)) {
    m_heading = newHeading();
    m_list = new ClaudeCardList(tr("Tabs waiting for you"), /*clickable=*/true);
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    layout->addWidget(m_heading);
    layout->addWidget(m_list, 1);
    connect(m_list, &ClaudeCardList::chosen, this, [this](int i) {
        if (QObject *terminal = m_terminals.value(i)) emit chosen(terminal);
    });
}

void ClaudeWaitingPage::setThemeColors(const QColor &background, const QColor &text) {
    m_list->setThemeColors(this, background, text);
}

void ClaudeWaitingPage::refresh() {
    readThenShow([reader = m_reader, tabs = m_idle()] {
        QList<Waiting> waiting;
        for (const ClaudeIdleTab &tab : tabs)
            if (const auto wait = reader->read(tab.chat)) waiting.append({tab, *wait});
        std::stable_sort(waiting.begin(), waiting.end(), [](const Waiting &a, const Waiting &b) {
            return a.wait.sinceMs < b.wait.sinceMs;
        });
        return waiting;
    }, [this](const QList<Waiting> &waiting) { showWaiting(waiting); });
}

void ClaudeWaitingPage::showWaiting(const QList<Waiting> &waiting) {
    m_heading->setText(waiting.isEmpty() ? tr("No tab is waiting for you")
                                         : tr("Tabs waiting for you: %1").arg(waiting.size()));
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    m_terminals.clear();
    QList<ClaudeCardList::Card> cards;
    for (const Waiting &w : waiting) {
        m_terminals.append(w.tab.terminal);
        QString first = w.tab.name;
        if (w.wait.sinceMs > 0)
            first += QStringLiteral(" · ")
                     + claudecachereport::durationText(qMax<qint64>(0, now - w.wait.sinceMs));
        cards.append({first + QLatin1Char('\n') + w.wait.what, tr("Click to go to this tab")});
    }
    m_list->setCards(cards);
}
