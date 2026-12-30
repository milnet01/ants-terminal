#include "claudewaitingpage.h"

#include <QDateTime>
#include <QLabel>
#include <QVBoxLayout>

#include <algorithm>
#include <utility>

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
        if (QObject *terminal = m_waiting.value(i).tab.terminal) emit chosen(terminal);
    });
    connect(m_list, &ClaudeCardList::answered, this, [this](int i, const QString &answer) {
        const Waiting &w = m_waiting.at(i);
        m_click = Click{w.tab.terminal, w.wait.what, answer};
        refresh();
    });
}

void ClaudeWaitingPage::setThemeColors(const QColor &background, const QColor &text) {
    m_list->setThemeColors(this, background, text);
}

void ClaudeWaitingPage::refresh() {
    readThenShow([reader = m_reader, tabs = m_idle()] {
        QList<Waiting> waiting;
        for (const ClaudeIdleTab &tab : tabs)
            if (const auto wait = tab.wait ? tab.wait : reader->read(tab.chat)) waiting.append({tab, *wait});
        std::stable_sort(waiting.begin(), waiting.end(), [](const Waiting &a, const Waiting &b) {
            return a.wait.sinceMs < b.wait.sinceMs;
        });
        return waiting;
    }, [this](const QList<Waiting> &waiting) {
        m_waiting = waiting;
        draw();
        settleClick();
    });
}

void ClaudeWaitingPage::settleClick() {
    if (!m_click) return;
    const Click click = *std::exchange(m_click, std::nullopt);
    const bool stands = std::any_of(m_waiting.cbegin(), m_waiting.cend(), [&click](const Waiting &w) {
        return w.tab.terminal && w.tab.terminal == click.terminal && w.wait.what == click.question
               && w.wait.answers.contains(click.answer);
    });
    if (stands) emit answered(click.terminal, click.answer);
    else emit lapsed();
}

void ClaudeWaitingPage::noteSent(QObject *terminal) {
    m_sent.insert(terminal, QDateTime::currentMSecsSinceEpoch());
    draw();
}

void ClaudeWaitingPage::draw() {
    m_heading->setText(m_waiting.isEmpty() ? tr("No tab is waiting for you")
                                           : tr("Tabs waiting for you: %1").arg(m_waiting.size()));
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    QList<ClaudeCardList::Card> cards;
    for (const Waiting &w : std::as_const(m_waiting)) {
        QString first = w.tab.name;
        if (w.wait.sinceMs > 0)
            first += QStringLiteral(" · ")
                     + claudecachereport::durationText(qMax<qint64>(0, now - w.wait.sinceMs));
        // Claude's chat shows the answer a moment later. A question asked since is a new one.
        const bool sent = w.wait.sinceMs <= m_sent.value(w.tab.terminal, -1);
        cards.append({first + QLatin1Char('\n') + w.wait.what, tr("Click to go to this tab"),
                      sent ? QStringList() : w.wait.answers,
                      QString::number(quintptr(w.tab.terminal.data())) + w.wait.what});
    }
    m_list->setCards(cards);
}
