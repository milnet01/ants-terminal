// ANTS-7301 — a selected list row keeps its text under the pointer.
// Contract: spec.md beside this file.

#include "themedstylesheet.h"
#include "themes.h"

#include <QApplication>
#include <QHoverEvent>
#include <QImage>
#include <QListWidget>
#include <QSet>

#include <gtest/gtest.h>

namespace {

struct AppSheet {
    QString previous = qApp->styleSheet();
    AppSheet() {
        qApp->setStyleSheet(themedstylesheet::buildAppStylesheet(
            Themes::byName(QStringLiteral("Dark"))));
    }
    ~AppSheet() { qApp->setStyleSheet(previous); }
};

// The distinct colours inside a row: one means no text shows.
int coloursIn(const QImage &img, QRect r) {
    QSet<QRgb> seen;
    for (int y = r.top(); y <= r.bottom(); ++y)
        for (int x = r.left(); x <= r.right(); ++x) seen.insert(img.pixel(x, y));
    return static_cast<int>(seen.size());
}

}  // namespace

TEST(ListRowHoverText, Inv1SelectedRowUnderThePointerShowsItsText) {
    AppSheet sheet;
    QListWidget list;
    list.addItems({QStringLiteral("WWWWWWWW selected"), QStringLiteral("other")});
    list.resize(300, 120);
    list.show();
    QApplication::processEvents();
    list.setCurrentRow(0);
    QWidget *vp = list.viewport();
    vp->setAttribute(Qt::WA_Hover);
    const QRect row = list.visualItemRect(list.item(0));
    const QPointF at = row.center();
    QHoverEvent enter(QEvent::HoverEnter, at, at, QPointF(-1, -1));
    QApplication::sendEvent(vp, &enter);
    QHoverEvent move(QEvent::HoverMove, at, at, QPointF(-1, -1));
    QApplication::sendEvent(vp, &move);
    QApplication::processEvents();

    const QImage img = vp->grab().toImage();
    const qreal dpr = img.devicePixelRatio();
    const QRect px(row.topLeft() * dpr, row.size() * dpr);
    EXPECT_GT(coloursIn(img, px.adjusted(2, 2, -2, -2)), 1)
        << "the selected row's text has the hover background's colour";
}
