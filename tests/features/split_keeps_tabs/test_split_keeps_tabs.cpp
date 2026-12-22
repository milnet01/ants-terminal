// Splitting or closing a pane keeps every tab and pane — see spec.md.
// ANTS-5642.

#include "coloredtabbar.h"
#include "panemove.h"

#include "../../_support/app_sheet.h"
#include "../../_support/srcgrep.h"

#include <QApplication>
#include <QIcon>
#include <QImage>
#include <QPixmap>
#include <QSplitter>
#include <QWidget>

#include <gtest/gtest.h>

#include <memory>
#include <string>

namespace {

const QColor kGreen(0xA6, 0xE3, 0xA1);

// Three named tabs, shown, each page having been current once, as a tab a
// user has visited is.
struct Tabs {
    ColoredTabWidget w;
    QWidget *a = new QWidget, *b = new QWidget, *c = new QWidget;
    Tabs() {
        w.resize(600, 300);
        w.addTab(a, QStringLiteral("A"));
        w.addTab(b, QStringLiteral("B"));
        w.addTab(c, QStringLiteral("C"));
        w.show();
        for (int i = 2; i >= 0; --i) w.setCurrentIndex(i);
    }
};

}  // namespace

// INV-1
TEST(SplitKeepsTabs, SplittingATabKeepsItsNeighbours) {
    Tabs t;
    t.w.coloredTabBar()->setTabColor(0, kGreen);
    QPixmap dot(8, 8);
    dot.fill(Qt::green);
    t.w.setTabIcon(0, QIcon(dot));
    t.w.setTabToolTip(0, QStringLiteral("full title"));
    // MainWindow wakes a sleeping tab when it becomes current.
    QList<QWidget *> visited;
    QObject::connect(&t.w, &QTabWidget::currentChanged, &t.w,
                     [&](int i) { visited << t.w.widget(i); });
    auto *split = new QSplitter(Qt::Vertical);
    auto *added = new QWidget;
    panemove::replaceTabPage(t.w, 0, split, [&] {
        panemove::insertPane(*split, 0, t.a);
        split->addWidget(added);
    });
    t.w.setCurrentIndex(0);
    EXPECT_EQ(visited, QList<QWidget *>{split}) << "a neighbour was visited on the way";
    ASSERT_EQ(t.w.count(), 3) << "a neighbouring tab was dropped";
    EXPECT_EQ(t.w.widget(0), split);
    EXPECT_EQ(t.w.widget(1), t.b);
    EXPECT_EQ(t.w.widget(2), t.c);
    EXPECT_EQ(t.w.tabText(0), QStringLiteral("A"));
    EXPECT_FALSE(t.w.tabIcon(0).isNull());
    EXPECT_EQ(t.w.tabToolTip(0), QStringLiteral("full title"));
    EXPECT_EQ(t.w.coloredTabBar()->tabColor(0), kGreen);
    EXPECT_FALSE(t.w.coloredTabBar()->tabColor(1).isValid());
}

// INV-1, the way back
TEST(SplitKeepsTabs, ClosingAPaneKeepsTheNeighbours) {
    Tabs t;
    auto *split = new QSplitter(Qt::Vertical);
    auto *pane = new QWidget;
    split->addWidget(pane);
    t.w.insertTab(1, split, QStringLiteral("S"));
    ASSERT_EQ(t.w.count(), 4);
    panemove::replaceTabPage(t.w, 1, pane, [&] {
        pane->setParent(nullptr);
        split->setParent(nullptr);
    });
    const std::unique_ptr<QSplitter> emptied(split);
    ASSERT_EQ(t.w.count(), 4) << "a neighbouring tab was dropped";
    EXPECT_EQ(t.w.widget(0), t.a);
    EXPECT_EQ(t.w.widget(1), pane);
    EXPECT_EQ(t.w.widget(2), t.b);
    EXPECT_EQ(t.w.widget(3), t.c);
    EXPECT_EQ(t.w.tabText(1), QStringLiteral("S"));
    t.w.setCurrentIndex(1);
    EXPECT_TRUE(pane->isVisible());
}

// INV-2
TEST(SplitKeepsTabs, TheFirstPaneStaysVisible) {
    Tabs t;
    auto *split = new QSplitter(Qt::Vertical);
    auto *added = new QWidget;
    panemove::replaceTabPage(t.w, 0, split, [&] {
        panemove::insertPane(*split, 0, t.a);
        split->addWidget(added);
    });
    t.w.setCurrentIndex(0);
    EXPECT_TRUE(t.a->isVisible()) << "the pane that was there is hidden";
    EXPECT_TRUE(added->isVisible());

    // A second split, the other way, nests the first pane once more.
    auto *nested = new QSplitter(Qt::Horizontal);
    split->insertWidget(0, nested);
    panemove::insertPane(*nested, 0, t.a);
    EXPECT_TRUE(t.a->isVisible()) << "a nested split hides the pane it moves";
}

// INV-3
TEST(SplitKeepsTabs, MainWindowMovesPanesOnlyThisWay) {
    const std::string src = ants_test::stripComments(ants_test::slurpMainWindow());
    for (const char *sig : {"void MainWindow::splitCurrentPane(",
                            "void MainWindow::cleanupEmptySplitters("}) {
        const std::string b = ants_test::slurpFunctionBody(src, sig);
        ASSERT_FALSE(b.empty()) << sig << " not found";
        EXPECT_NE(b.find("panemove::replaceTabPage("), std::string::npos) << sig;
        EXPECT_NE(b.find("panemove::insertPane("), std::string::npos) << sig;
        EXPECT_EQ(b.find("removeTab("), std::string::npos) << sig;
    }
}

// INV-4
TEST(SplitKeepsTabs, NoLineBesideTheTabs) {
    const ants_test::AppSheet sheet;
    Tabs t;
    QApplication::processEvents();
    const QImage shot = t.w.grab().toImage();
    const int bottom = t.w.tabBar()->geometry().bottom();
    const int x = shot.width() - 10;
    ASSERT_GT(x, t.w.tabBar()->tabRect(2).right() + 10);
    const QRgb plain = shot.pixel(x, bottom / 2);
    for (int y = 0; y <= bottom; ++y)
        EXPECT_EQ(shot.pixel(x, y), plain) << "a line at row " << y;
}
