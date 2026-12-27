#include "claudepanel.h"

#include <QDateTime>
#include <QLabel>
#include <QScrollArea>
#include <QVBoxLayout>

#include "elidedlabel.h"
#include "futurecallback.h"
#include "sidepanel.h"

ClaudePanel::ClaudePanel(std::function<Chat()> chat, QWidget *parent)
    : QWidget(parent), m_chat(std::move(chat)) {
    setObjectName(QStringLiteral("claudePanel"));
    m_heading = new QLabel(this);
    m_heading->setObjectName(QStringLiteral("claudePanelHeading"));
    m_heading->setContentsMargins(8, 6, 8, 2);
    m_heading->setWordWrap(true);
    m_heading->setText(tr("Reading…"));   // until the first read ends
    // Labels, not a list view: a view cuts off a card that wraps.
    m_scroll = new QScrollArea(this);
    m_scroll->setAccessibleName(tr("Helper agents"));
    m_scroll->setFrameShape(QFrame::NoFrame);
    m_scroll->setWidgetResizable(true);
    m_scroll->setFocusPolicy(Qt::NoFocus);   // a click leaves the keyboard with the terminal
    m_scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    auto *content = new QWidget;
    content->setObjectName(QStringLiteral("claudePanelAgents"));
    m_layout = new QVBoxLayout(content);
    m_layout->setContentsMargins(6, 4, 6, 4);
    m_layout->setSpacing(6);
    m_layout->addStretch(1);
    m_scroll->setWidget(content);
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    layout->addWidget(m_heading);
    layout->addWidget(m_scroll, 1);
    m_timer.setInterval(2000);
    connect(&m_timer, &QTimer::timeout, this, &ClaudePanel::refresh);
}

void ClaudePanel::setThemeColors(const QColor &background, const QColor &text) {
    sidepanel::setColours(this, m_scroll, background, text);
    m_scroll->widget()->setStyleSheet(QStringLiteral(
        "QWidget#claudePanelAgents { background: %1; }"
        "QLabel#claudeAgentCard { border: 1px solid rgba(%2, %3, %4, 70); border-radius: 4px; padding: 4px; }")
            .arg(background.name()).arg(text.red()).arg(text.green()).arg(text.blue()));
}

void ClaudePanel::setFontPointSize(int points) {
    if (points <= 0) return;
    QFont f = font();
    f.setPointSize(points);
    m_scroll->widget()->setFont(f);
    f.setBold(true);
    m_heading->setFont(f);
}

void ClaudePanel::showEvent(QShowEvent *event) {
    QWidget::showEvent(event);
    refresh();
    m_timer.start();
}

void ClaudePanel::hideEvent(QHideEvent *event) {
    m_timer.stop();
    m_askAgain = false;
    QWidget::hideEvent(event);
}

void ClaudePanel::refresh() {
    if (m_reading) {
        m_askAgain = true;
        return;
    }
    m_reading = true;
    m_askAgain = false;
    const Chat chat = m_chat();
    const auto cards = runOnGlobalPool([reader = m_reader, chat] {
        return reader->read(chat.transcript, chat.tasks);
    });
    onFutureFinished(cards, this, [this, chat](const QFuture<QList<ClaudeAgentCard>> &read) {
        m_reading = false;
        // Asked again meanwhile: the tab may have changed, so this is not shown.
        if (m_askAgain) refresh();
        else showCards(chat.transcript, read.result());
    });
}

void ClaudePanel::showCards(const QString &transcript, const QList<ClaudeAgentCard> &cards) {
    // More than this and each agent gets one line instead of a card.
    constexpr qsizetype kMostCards = 6;
    // A long command would push the other cards out of sight.
    constexpr qsizetype kDoingChars = 90;
    m_heading->setText(transcript.isEmpty() ? tr("No Claude chat in this tab")
                       : cards.isEmpty()    ? tr("No helper agents running in the background")
                                            : tr("Helper agents running: %1").arg(cards.size()));
    // The labels are kept and rewritten, so the list does not jump while it is
    // read; the two forms need labels of their own.
    const bool asCards = cards.size() <= kMostCards;
    const qsizetype kept = asCards == m_asCards ? qMin(cards.size(), m_labels.size()) : 0;
    m_asCards = asCards;
    while (m_labels.size() > kept) delete m_labels.takeLast();
    while (m_labels.size() < cards.size()) {
        QLabel *label = asCards ? new QLabel : new ElidedLabel;
        label->setTextFormat(Qt::PlainText);
        label->setWordWrap(asCards);
        if (asCards) label->setObjectName(QStringLiteral("claudeAgentCard"));
        label->setAlignment(Qt::AlignTop | Qt::AlignLeft);
        m_layout->insertWidget(int(m_labels.size()), label);
        m_labels.append(label);
    }
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    for (qsizetype i = 0; i < cards.size(); ++i) {
        const ClaudeAgentCard &card = cards.at(i);
        if (!asCards) {
            static_cast<ElidedLabel *>(m_labels.at(i))->setFullText(card.row(now));
            continue;
        }
        m_labels.at(i)->setText(card.card(now, kDoingChars));
        m_labels.at(i)->setToolTip(QStringLiteral("<qt>%1</qt>").arg(
            card.card(now, card.doing.size()).toHtmlEscaped().replace(QLatin1Char('\n'),
                                                                     QStringLiteral("<br>"))));
    }
}
