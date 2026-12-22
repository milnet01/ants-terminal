#pragma once

// Moving terminal panes between a tab and a QSplitter, for Split and Close
// Pane. Contract: tests/features/split_keeps_tabs/spec.md.

#include "coloredtabbar.h"

#include <QIcon>
#include <QSignalBlocker>
#include <QSplitter>

#include <functional>

namespace panemove {

// Puts `page` in tab `index`'s place, keeping its label, tooltip, icon and
// colour. The caller sets the current tab afterwards.
// `movePanes` reparents the panes. The tab comes out first: QTabWidget drops
// a tab by itself when its page is reparented, so removing it afterwards
// would take out the next tab instead.
inline void replaceTabPage(ColoredTabWidget &tabs, int index, QWidget *page,
                           const std::function<void()> &movePanes) {
    const QString label = tabs.tabText(index);
    const QString toolTip = tabs.tabToolTip(index);
    const QIcon icon = tabs.tabIcon(index);
    const QColor colour = tabs.coloredTabBar()->tabColor(index);
    {
        // Removing the current tab makes its neighbour current for a moment,
        // and MainWindow would wake that tab's shell.
        const QSignalBlocker quiet(tabs);
        tabs.removeTab(index);
    }
    movePanes();
    tabs.insertTab(index, page, icon, label);
    tabs.setTabToolTip(index, toolTip);
    if (colour.isValid()) tabs.coloredTabBar()->setTabColor(index, colour);
}

// Puts `pane` into `splitter` and shows it: a pane that was on screen before
// stays hidden after the move otherwise.
inline void insertPane(QSplitter &splitter, int index, QWidget *pane) {
    splitter.insertWidget(index, pane);
    pane->show();
}

}  // namespace panemove
