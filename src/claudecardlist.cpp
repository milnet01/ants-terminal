#include "claudecardlist.h"

#include <QKeyEvent>
#include <QLabel>
#include <QMouseEvent>
#include <QPushButton>
#include <QVBoxLayout>

#include <algorithm>
#include <utility>

#include "elidedlabel.h"
#include "flowlayout.h"
#include "sidepanel.h"

ClaudeCardList::ClaudeCardList(const QString &accessibleName, bool clickable, QWidget *parent)
    : QScrollArea(parent), m_clickable(clickable) {
    setAccessibleName(accessibleName);
    setFrameShape(QFrame::NoFrame);
    setWidgetResizable(true);
    setFocusPolicy(Qt::NoFocus);   // a click leaves the keyboard with the terminal
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    auto *content = new QWidget;
    content->setObjectName(QStringLiteral("claudeCards"));
    m_layout = new QVBoxLayout(content);
    m_layout->setContentsMargins(6, 4, 6, 4);
    m_layout->setSpacing(6);
    m_layout->addStretch(1);
    setWidget(content);
}

void ClaudeCardList::setThemeColors(QWidget *page, const QColor &background, const QColor &text) {
    sidepanel::setColours(page, this, background, text);
    widget()->setStyleSheet(QStringLiteral(
        "QWidget#claudeCards { background: %1; }"
        "QFrame#claudeCard { border: 1px solid rgba(%2, %3, %4, 70); border-radius: 4px; }"
        "QFrame#claudeCard:focus { border-color: %5; }")
            .arg(background.name()).arg(text.red()).arg(text.green()).arg(text.blue()).arg(text.name()));
}

ClaudeCardList::Shown ClaudeCardList::newCard(Form form) {
    Shown shown;
    shown.text = form == Form::Cards ? new QLabel : new ElidedLabel;
    shown.text->setTextFormat(Qt::PlainText);
    shown.text->setWordWrap(form == Form::Cards);
    shown.text->setAlignment(Qt::AlignTop | Qt::AlignLeft);
    shown.card = shown.text;
    if (form == Form::Cards) {
        auto *card = new QFrame;
        card->setObjectName(QStringLiteral("claudeCard"));
        auto *layout = new QVBoxLayout(card);
        layout->setContentsMargins(5, 5, 5, 5);
        layout->setSpacing(6);
        layout->addWidget(shown.text);
        shown.card = card;
    }
    if (m_clickable) {
        shown.card->setFocusPolicy(Qt::TabFocus);
        shown.card->setCursor(Qt::PointingHandCursor);
        shown.card->installEventFilter(this);
    }
    return shown;
}

void ClaudeCardList::offer(qsizetype index, const Card &card) {
    constexpr qsizetype kMostChars = 40;
    Shown &shown = m_shown[index];
    // A button in use is not replaced, unless its card has become another
    // asker's: the click would answer that one.
    if (shown.offered == card.answers && shown.asker == card.asker) return;
    shown.offered = card.answers;
    shown.asker = card.asker;
    if (shown.answers) {
        shown.answers->hide();
        shown.answers->deleteLater();   // the click that led here can come from it
        shown.answers = nullptr;
    }
    if (card.answers.isEmpty()) return;
    shown.answers = new QWidget;
    auto *row = new FlowLayout(6);
    shown.answers->setLayout(row);
    for (const QString &answer : card.answers) {
        QString text = answer.size() > kMostChars ? answer.first(kMostChars) + QStringLiteral("…") : answer;
        auto *button = new QPushButton(text.replace(QLatin1Char('&'), QLatin1String("&&")));
        if (answer.size() > kMostChars)
            button->setToolTip(QStringLiteral("<qt>%1</qt>").arg(answer.toHtmlEscaped()));
        button->setFocusPolicy(Qt::TabFocus);
        button->setAutoDefault(true);   // else Enter on it passes to the card
        connect(button, &QPushButton::clicked, this, [this, answers = shown.answers, answer] {
            for (qsizetype i = 0; i < m_shown.size(); ++i)
                if (m_shown.at(i).answers == answers) return emit answered(int(i), answer);
        });
        row->addWidget(button);
    }
    shown.card->layout()->addWidget(shown.answers);
}

void ClaudeCardList::setCards(const QList<Card> &cards, Form form) {
    // The cards are kept and rewritten, so the list does not jump while it is
    // read; the two forms need cards of their own.
    const qsizetype kept = form == m_form ? qMin(cards.size(), m_shown.size()) : 0;
    m_form = form;
    while (m_shown.size() > kept) delete m_shown.takeLast().card;
    while (m_shown.size() < cards.size()) {
        m_shown.append(newCard(form));
        m_layout->insertWidget(int(m_shown.size()) - 1, m_shown.last().card);
    }
    for (qsizetype i = 0; i < cards.size(); ++i) {
        if (form == Form::Lines) {
            // Its hover text is its own: the whole line, where it was cut.
            static_cast<ElidedLabel *>(m_shown.at(i).text)->setFullText(cards.at(i).text);
            continue;
        }
        m_shown.at(i).text->setText(cards.at(i).text);
        const QString tip = cards.at(i).toolTip.toHtmlEscaped().replace(QLatin1Char('\n'),
                                                                        QStringLiteral("<br>"));
        // Not on the card, which would lend it to the buttons.
        m_shown.at(i).text->setToolTip(tip.isEmpty() ? tip : QStringLiteral("<qt>%1</qt>").arg(tip));
        offer(i, cards.at(i));
    }
}

bool ClaudeCardList::eventFilter(QObject *watched, QEvent *event) {
    const auto card = std::find_if(m_shown.cbegin(), m_shown.cend(),
                                   [watched](const Shown &s) { return s.card == watched; });
    if (card != m_shown.cend()) {
        bool chose = false;
        // A press that began on a button and slid off it ends here too.
        if (event->type() == QEvent::MouseButtonPress)
            m_pressed = watched;
        else if (event->type() == QEvent::MouseButtonRelease)
            chose = std::exchange(m_pressed, nullptr) == watched
                    && static_cast<QMouseEvent *>(event)->button() == Qt::LeftButton;
        else if (event->type() == QEvent::KeyPress)
            chose = static_cast<QKeyEvent *>(event)->key() == Qt::Key_Return
                    || static_cast<QKeyEvent *>(event)->key() == Qt::Key_Enter;
        if (chose) {
            emit chosen(int(card - m_shown.cbegin()));
            return true;
        }
    }
    return QScrollArea::eventFilter(watched, event);
}
