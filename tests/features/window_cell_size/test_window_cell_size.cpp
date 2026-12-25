// ANTS-6742 — the window's size in columns × rows. Contract: spec.md beside
// this file. INV-1 round-trips Config in a temp XDG_CONFIG_HOME; INV-2 and
// INV-3 drive a TerminalWidget offscreen; INV-4..7 read the MainWindow and
// SettingsDialog sources (a MainWindow cannot be built headless here).

#include "config.h"
#include "terminalgrid.h"
#include "terminalwidget.h"

#include "../../_support/srcgrep.h"
#include "../../_support/xdg_guard.h"

#include <QCoreApplication>
#include <QTemporaryDir>

#include <gtest/gtest.h>

#include <regex>
#include <string>

namespace {

std::string body(const std::string &src, const char *signature) {
    return ants_test::slurpFunctionBody(src, signature);
}

}  // namespace

TEST(WindowCellSize, Inv1ConfigKeysRoundTripWithinBounds) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    guard.setEnv("XDG_CONFIG_HOME", tmp.path().toUtf8());
    {
        Config c;
        EXPECT_FALSE(c.windowFixedSize());
        EXPECT_EQ(c.windowColumns(), 120);
        EXPECT_EQ(c.windowRows(), 36);
        c.setWindowFixedSize(true);
        c.setWindowColumns(200);
        c.setWindowRows(50);
    }
    {
        Config again;
        EXPECT_TRUE(again.windowFixedSize());
        EXPECT_EQ(again.windowColumns(), 200);
        EXPECT_EQ(again.windowRows(), 50);
        again.setWindowColumns(5);
        again.setWindowRows(100000);
        EXPECT_EQ(again.windowColumns(), 20);
        EXPECT_EQ(again.windowRows(), 500);
        again.setWindowColumns(100000);
        again.setWindowRows(0);
        EXPECT_EQ(again.windowColumns(), 1000);
        EXPECT_EQ(again.windowRows(), 5);
    }
}

TEST(WindowCellSize, Inv2SizeForGridGivesThatGrid) {
    TerminalWidget w;
    w.show();
    QCoreApplication::processEvents();
    for (const auto &[cols, rows] : {std::pair{200, 50}, std::pair{80, 24}, std::pair{133, 41}}) {
        w.resize(w.sizeForGrid(cols, rows));
        QCoreApplication::processEvents();
        w.forceRecalcSize();
        EXPECT_EQ(w.grid()->cols(), cols);
        EXPECT_EQ(w.grid()->rows(), rows);
        // gridForSize is the inverse; a part-cell counts for nothing.
        const QSize px = w.sizeForGrid(cols, rows);
        const QSize cell = w.sizeForGrid(1, 1) - w.sizeForGrid(0, 0);
        EXPECT_EQ(w.gridForSize(px), QSize(cols, rows));
        EXPECT_EQ(w.gridForSize(px + cell - QSize(1, 1)), QSize(cols, rows));
        EXPECT_EQ(w.gridForSize(px + cell), QSize(cols + 1, rows + 1));
    }
}

TEST(WindowCellSize, Inv3OneHelperForTheMargins) {
    const std::string src = ants_test::slurpFile(SRC_TERMINALWIDGET_CPP_PATH);
    ASSERT_FALSE(src.empty());
    const std::string recalc = body(src, "void TerminalWidget::recalcGridSize(");
    const std::string forGrid = body(src, "QSize TerminalWidget::sizeForGrid(");
    const std::string forSize = body(src, "QSize TerminalWidget::gridForSize(");
    ASSERT_FALSE(recalc.empty());
    ASSERT_FALSE(forGrid.empty());
    ASSERT_FALSE(forSize.empty());
    EXPECT_NE(recalc.find("gridForSize("), std::string::npos);
    EXPECT_NE(forGrid.find("gridMargins()"), std::string::npos);
    EXPECT_NE(forSize.find("gridMargins()"), std::string::npos);
    EXPECT_EQ(recalc.find("m_padding"), std::string::npos)
        << "recalcGridSize sums the margins itself again";
}

TEST(WindowCellSize, Inv4ResizeMovesTheTerminalShareOnly) {
    const std::string src = ants_test::slurpMainWindow();
    const std::string fn = body(src, "void MainWindow::resizeToCells(");
    ASSERT_FALSE(fn.empty());
    EXPECT_TRUE(std::regex_search(ants_test::stripComments(fn),
                    std::regex(R"(if\s*\(\s*m_quakeMode[^)]*\)\s*return;)")))
        << "quake mode is resized";
    EXPECT_NE(fn.find("m_tabWidget->currentWidget()"), std::string::npos)
        << "a split tab is sized by its focused pane";
    EXPECT_NE(fn.find("sizeForGrid(cols, rows) - area->size()"), std::string::npos)
        << "the window is not resized by the terminal area's difference";
}

TEST(WindowCellSize, Inv5FixedSizeAppliesOnShowAndOnlyWhenChanged) {
    const std::string src = ants_test::slurpMainWindow();
    EXPECT_NE(body(src, "void MainWindow::showEvent(").find("applyFixedWindowSize(true)"),
              std::string::npos);
    // Both reload paths run reapplyConfig, which applies it.
    EXPECT_NE(body(src, "void MainWindow::reapplyConfig(").find("applyFixedWindowSize(false)"),
              std::string::npos);
    EXPECT_NE(body(src, "void MainWindow::onConfigFileChanged(").find("reapplyConfig()"),
              std::string::npos);
    EXPECT_NE(body(src, "&SettingsDialog::settingsChanged, this, [this]()")
                  .find("reapplyConfig()"),
              std::string::npos);
    const std::string apply = body(src, "void MainWindow::applyFixedWindowSize(");
    ASSERT_FALSE(apply.empty());
    EXPECT_NE(apply.find("want == m_appliedFixedSize"), std::string::npos)
        << "an unrelated setting would resize the window";
}

TEST(WindowCellSize, Inv6MenuAndSettingsControls) {
    const std::string src = ants_test::slurpMainWindow();
    EXPECT_NE(src.find("\"&Resize Window...\""), std::string::npos);
    EXPECT_NE(src.find("&MainWindow::showResizeWindowDialog"), std::string::npos);
    const std::string ask = body(src, "void MainWindow::showResizeWindowDialog(");
    EXPECT_NE(ask.find("gridForSize(area->size())"), std::string::npos)
        << "the dialog starts at the focused pane's size";
    EXPECT_NE(ask.find("m_tabWidget->currentWidget()"), std::string::npos);
    EXPECT_NE(ask.find("cols->setValue(now.width())"), std::string::npos)
        << "the columns box does not start at the current size";
    EXPECT_NE(ask.find("rows->setValue(now.height())"), std::string::npos)
        << "the rows box does not start at the current size";
    EXPECT_EQ(ants_test::countOccurrences(ants_test::stripComments(ask), "resizeToCells("), 1u)
        << "the dialog resizes once";
    const std::string dialog =
        ants_test::slurpFile(SRC_SETTINGSDIALOG_CPP_PATH);
    ASSERT_FALSE(dialog.empty());
    const std::string load = body(dialog, "void SettingsDialog::loadSettings(");
    const std::string save = body(dialog, "QJsonObject SettingsDialog::formValues(");
    EXPECT_NE(load.find("windowFixedSize()"), std::string::npos);
    EXPECT_NE(load.find("windowColumns()"), std::string::npos);
    EXPECT_NE(load.find("windowRows()"), std::string::npos);
    EXPECT_NE(save.find("setWindowFixedSize("), std::string::npos);
    EXPECT_NE(save.find("setWindowColumns("), std::string::npos);
    EXPECT_NE(save.find("setWindowRows("), std::string::npos);
}

TEST(WindowCellSize, Inv7AShortfallIsReported) {
    const std::string src = ants_test::slurpMainWindow();
    const std::string fn = body(src, "void MainWindow::resizeToCells(");
    ASSERT_FALSE(fn.empty());
    // resize() stops at minimumSize(); the report predicts the same stop.
    EXPECT_NE(fn.find("expandedTo(minimumSize())"), std::string::npos);
    EXPECT_NE(fn.find("showStatusMessage("), std::string::npos)
        << "a size the window cannot reach is not reported";
}
