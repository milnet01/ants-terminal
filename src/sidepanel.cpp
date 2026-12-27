#include "sidepanel.h"

#include <QAbstractScrollArea>
#include <QPalette>
#include <QSplitter>

void sidepanel::arrange(QSplitter *splitter, QWidget *main, const QList<Place> &places) {
    int left = splitter->width();
    for (const Place &p : places) {
        // insertWidget moves a widget the splitter already holds.
        splitter->insertWidget(p.right ? splitter->count() - 1 : 0, p.panel);
        left -= p.width;
    }
    QList<int> sizes(splitter->count(), 0);
    for (const Place &p : places) sizes[splitter->indexOf(p.panel)] = p.width;
    sizes[splitter->indexOf(main)] = qMax(1, left);
    for (int i = 0; i < splitter->count(); ++i)
        splitter->setStretchFactor(i, splitter->widget(i) == main ? 1 : 0);
    splitter->setSizes(sizes);
}

void sidepanel::setColours(QWidget *panel, QAbstractScrollArea *list, const QColor &background,
                           const QColor &text) {
    QPalette pal = list->palette();
    for (auto role : {QPalette::Base, QPalette::Window, QPalette::AlternateBase})
        pal.setColor(role, background);
    pal.setColor(QPalette::Text, text);
    pal.setColor(QPalette::WindowText, text);
    list->setPalette(pal);
    list->viewport()->setAutoFillBackground(true);
    panel->setPalette(pal);
    panel->setAutoFillBackground(true);
}
