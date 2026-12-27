// A scrolling list of cards for a page of the Claude panel: some lines of plain
// text each, wrapped to the width. Labels, not a list view: a view cuts off a
// card that wraps.

#pragma once

#include <QList>
#include <QScrollArea>
#include <QString>
#include <QStringList>

class QLabel;
class QVBoxLayout;

class ClaudeCardList : public QScrollArea {
    Q_OBJECT
public:
    struct Card {
        QString     text;
        QString     toolTip = {};
        QStringList answers = {};   // a button each
        QString     asker = {};     // whose they are: another asker gets new buttons
    };
    enum class Form { Cards, Lines };   // Lines: one each, cut to the width

    // `clickable`: a click, or Enter on a card reached with Tab, emits chosen().
    ClaudeCardList(const QString &accessibleName, bool clickable, QWidget *parent = nullptr);

    // For ClaudePanelPage::setThemeColors; `page` is the page this fills.
    void setThemeColors(QWidget *page, const QColor &background, const QColor &text);
    void setCards(const QList<Card> &cards, Form form = Form::Cards);

signals:
    void chosen(int index);
    void answered(int index, const QString &answer);

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    struct Shown {
        QWidget    *card = nullptr;      // what a click or Enter chooses
        QLabel     *text = nullptr;      // in Lines, the card itself
        QWidget    *answers = nullptr;   // their buttons; null for none
        QStringList offered = {};
        QString     asker = {};
    };
    Shown newCard(Form form);
    void offer(qsizetype index, const Card &card);

    bool m_clickable;
    Form m_form = Form::Cards;
    QObject *m_pressed = nullptr;      // the card a click began on
    QVBoxLayout *m_layout = nullptr;   // the cards, then a stretch
    QList<Shown> m_shown;
};
