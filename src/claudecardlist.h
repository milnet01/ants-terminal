// A scrolling list of cards for a page of the Claude panel: some lines of plain
// text each, wrapped to the width. Labels, not a list view: a view cuts off a
// card that wraps.

#pragma once

#include <QList>
#include <QScrollArea>
#include <QString>

class QLabel;
class QVBoxLayout;

class ClaudeCardList : public QScrollArea {
    Q_OBJECT
public:
    struct Card {
        QString text;
        QString toolTip = {};
    };
    enum class Form { Cards, Lines };   // Lines: one each, cut to the width

    // `clickable`: a click, or Enter on a card reached with Tab, emits chosen().
    ClaudeCardList(const QString &accessibleName, bool clickable, QWidget *parent = nullptr);

    // For ClaudePanelPage::setThemeColors; `page` is the page this fills.
    void setThemeColors(QWidget *page, const QColor &background, const QColor &text);
    void setCards(const QList<Card> &cards, Form form = Form::Cards);

signals:
    void chosen(int index);

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    bool m_clickable;
    Form m_form = Form::Cards;
    QVBoxLayout *m_layout = nullptr;   // the labels, then a stretch
    QList<QLabel *> m_labels;          // one per card
};
