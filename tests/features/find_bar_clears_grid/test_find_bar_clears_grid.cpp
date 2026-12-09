// ANTS-7300 — the find bar keeps every row in view. Contract: spec.md
// beside this file. Drives a real widget offscreen.

#include "terminalgrid.h"
#include "terminalwidget.h"
#include "vtparser.h"

#include <QCoreApplication>
#include <QImage>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPushButton>

#include <gtest/gtest.h>

#include <string>

namespace {

// A widget whose top row holds NEEDLE, with the find bar open on it.
struct Harness {
    TerminalWidget w;
    VtParser parser{[this](const VtAction &a) { w.grid()->processAction(a); }};
    QWidget *bar = nullptr;
    QLabel *label = nullptr;
    QSize cell;

    Harness() {
        w.resize(w.sizeForGrid(40, 12));
        w.show();
        QCoreApplication::processEvents();
        w.forceRecalcSize();
        cell = w.sizeForGrid(1, 1) - w.sizeForGrid(0, 0);
        // The cursor goes far from the top row, so only the match is drawn there.
        const std::string text = "NEEDLE\x1b[10;1H";
        parser.feed(text.data(), static_cast<int>(text.size()));

        QKeyEvent press(QEvent::KeyPress, Qt::Key_F,
                        Qt::ControlModifier | Qt::ShiftModifier);
        QCoreApplication::sendEvent(&w, &press);
        bar = w.findChild<QWidget *>(QStringLiteral("searchBar"));
        if (!bar) return;
        QLineEdit *input = bar->findChild<QLineEdit *>();
        QPushButton *regex = nullptr;
        for (QPushButton *b : bar->findChildren<QPushButton *>())
            if (b->text() == QStringLiteral(".*")) regex = b;
        for (QLabel *l : bar->findChildren<QLabel *>())
            if (l->text().contains(QLatin1Char('/'))) label = l;
        if (!input || !regex || !label) return;
        input->setText(QStringLiteral("NEEDLE"));
        regex->toggle();  // regex mode scans at once, with no debounce
        QCoreApplication::processEvents();
    }

    // The first pixel row below the bar.
    int belowBar() const { return bar->geometry().bottom() + 1; }
};

}  // namespace

TEST(FindBarClearsGrid, Inv1TopRowMatchIsDrawnBelowTheBar) {
    Harness h;
    ASSERT_TRUE(h.bar && h.label) << "search bar widgets not found";
    ASSERT_TRUE(h.bar->isVisible());
    ASSERT_EQ(h.label->text(), QStringLiteral("1/1"));

    const QImage img = h.w.grab().toImage();
    const QRgb bg = img.pixel(1, img.height() - 2);
    const int x0 = h.w.padding();
    const int x1 = x0 + 6 * h.cell.width();
    const int y0 = h.belowBar();
    const int y1 = y0 + h.cell.height() + h.w.padding();
    bool ink = false;
    for (int y = y0; y < y1 && !ink; ++y)
        for (int x = x0; x < x1 && !ink; ++x)
            ink = img.pixel(x, y) != bg;
    EXPECT_TRUE(ink) << "the top row's match is hidden under the find bar";
}

TEST(FindBarClearsGrid, Inv2DoubleClickOnTheDrawnMatchSelectsIt) {
    Harness h;
    ASSERT_TRUE(h.bar && h.label) << "search bar widgets not found";
    // Where the top row is drawn: the first inked pixel row below the bar.
    const QImage img = h.w.grab().toImage();
    const QRgb bg = img.pixel(1, img.height() - 2);
    int inkY = -1;
    for (int y = h.belowBar(); y < img.height() && inkY < 0; ++y)
        for (int dx = 0; dx < 2 * h.cell.width() && inkY < 0; ++dx)
            if (img.pixel(h.w.padding() + dx, y) != bg) inkY = y;
    ASSERT_GE(inkY, 0) << "nothing is drawn below the bar";
    const QPointF at(h.w.padding() + h.cell.width() * 3 / 2, inkY + 2);
    for (QEvent::Type t : {QEvent::MouseButtonPress, QEvent::MouseButtonRelease,
                           QEvent::MouseButtonDblClick, QEvent::MouseButtonRelease}) {
        QMouseEvent ev(t, at, h.w.mapToGlobal(at), Qt::LeftButton,
                       t == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::LeftButton,
                       Qt::NoModifier);
        QCoreApplication::sendEvent(&h.w, &ev);
    }
    EXPECT_EQ(h.w.selectedText().trimmed(), QStringLiteral("NEEDLE"));
}
