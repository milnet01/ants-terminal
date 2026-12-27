#include "claudecardlist.h"

#include <QKeyEvent>
#include <QLabel>
#include <QMouseEvent>
#include <QVBoxLayout>

#include "elidedlabel.h"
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
        "QLabel#claudeCard { border: 1px solid rgba(%2, %3, %4, 70); border-radius: 4px; padding: 4px; }"
        "QLabel#claudeCard:focus { border-color: %5; }")
            .arg(background.name()).arg(text.red()).arg(text.green()).arg(text.blue()).arg(text.name()));
}

void ClaudeCardList::setCards(const QList<Card> &cards, Form form) {
    // The labels are kept and rewritten, so the list does not jump while it is
    // read; the two forms need labels of their own.
    const qsizetype kept = form == m_form ? qMin(cards.size(), m_labels.size()) : 0;
    m_form = form;
    while (m_labels.size() > kept) delete m_labels.takeLast();
    while (m_labels.size() < cards.size()) {
        QLabel *label = form == Form::Cards ? new QLabel : new ElidedLabel;
        label->setTextFormat(Qt::PlainText);
        label->setWordWrap(form == Form::Cards);
        if (form == Form::Cards) label->setObjectName(QStringLiteral("claudeCard"));
        label->setAlignment(Qt::AlignTop | Qt::AlignLeft);
        if (m_clickable) {
            label->setFocusPolicy(Qt::TabFocus);
            label->setCursor(Qt::PointingHandCursor);
            label->installEventFilter(this);
        }
        m_layout->insertWidget(int(m_labels.size()), label);
        m_labels.append(label);
    }
    for (qsizetype i = 0; i < cards.size(); ++i) {
        QLabel *label = m_labels.at(i);
        if (form == Form::Lines) {
            // Its hover text is its own: the whole line, where it was cut.
            static_cast<ElidedLabel *>(label)->setFullText(cards.at(i).text);
            continue;
        }
        label->setText(cards.at(i).text);
        const QString tip = cards.at(i).toolTip.toHtmlEscaped().replace(QLatin1Char('\n'),
                                                                        QStringLiteral("<br>"));
        label->setToolTip(tip.isEmpty() ? tip : QStringLiteral("<qt>%1</qt>").arg(tip));
    }
}

bool ClaudeCardList::eventFilter(QObject *watched, QEvent *event) {
    const qsizetype i = m_labels.indexOf(watched);
    if (i >= 0) {
        bool chose = false;
        if (event->type() == QEvent::MouseButtonRelease)
            chose = static_cast<QMouseEvent *>(event)->button() == Qt::LeftButton;
        else if (event->type() == QEvent::KeyPress)
            chose = static_cast<QKeyEvent *>(event)->key() == Qt::Key_Return
                    || static_cast<QKeyEvent *>(event)->key() == Qt::Key_Enter;
        if (chose) {
            emit chosen(int(i));
            return true;
        }
    }
    return QScrollArea::eventFilter(watched, event);
}
