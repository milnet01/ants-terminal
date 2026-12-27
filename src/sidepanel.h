// What the panels beside the terminal tabs share: their place in the window's
// splitter and their colours.

#pragma once

#include <QColor>
#include <QList>

class QAbstractScrollArea;
class QSplitter;
class QWidget;

namespace sidepanel {

struct Place {
    QWidget *panel;
    bool right;   // of the tabs, else left
    int width;    // in pixels
};

// ANTS-6743 — puts each panel at its end of `splitter` with its width, a later
// one outside an earlier one. `main` takes the rest and is the only one to
// stretch. Give every panel that shows, in one call.
void arrange(QSplitter *splitter, QWidget *main, const QList<Place> &places);

// An opaque background and the text colour, for `panel` and the `list` that
// fills it. Under the window's translucent background an unfilled panel shows
// the desktop.
void setColours(QWidget *panel, QAbstractScrollArea *list, const QColor &background,
                const QColor &text);

}  // namespace sidepanel
