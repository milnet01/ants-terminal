// ANTS-7893 — see spec.md.
#include "foldedview.h"
#include "../../_support/widgetfeed.h"

#include <gtest/gtest.h>
#include <QApplication>
#include <QDeadlineTimer>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QWheelEvent>

namespace {

TEST(FoldedView, RowsAndLines) {
    struct Case {
        const char *name;
        int total, rows, bottom;
        std::vector<std::pair<int, int>> hidden;
        std::vector<int> expected;
    };
    for (const auto &c : std::vector<Case>{
             {"plain", 10, 4, 7, {}, {4, 5, 6, 7}},
             {"middle", 9, 5, 8, {{4, 6}}, {2, 3, 6, 7, 8}},
             {"top edge", 9, 4, 8, {{5, 6}}, {4, 6, 7, 8}},
             {"bottom edge", 9, 4, 8, {{6, 8}}, {3, 4, 5, 8}},
             {"at anchor", 12, 4, 8, {{6, 9}}, {2, 3, 4, 5}},
             {"before view", 12, 4, 10, {{1, 6}}, {7, 8, 9, 10}},
             {"adjacent", 9, 4, 8, {{3, 5}, {5, 7}}, {1, 2, 7, 8}},
             {"long", 20, 3, 19, {{2, 18}}, {1, 18, 19}},
             {"short history", 9, 5, 8, {{1, 8}}, {0, 8, -1, -1, -1}},
             {"zero rows", 5, 0, 4, {}, {}},
             {"zero lines", 0, 3, -1, {}, {-1, -1, -1}}}) {
        SCOPED_TRACE(c.name);
        FoldedView view(c.hidden, c.total, c.rows, c.bottom);
        for (int row = 0; row < c.rows; ++row)
            EXPECT_EQ(view.lineAt(row), c.expected[row]) << "row " << row;
        for (int line = 0; line < c.total; ++line) {
            const auto it = std::find(c.expected.begin(), c.expected.end(), line);
            EXPECT_EQ(view.rowOf(line), it == c.expected.end() ? -1 : it - c.expected.begin())
                << "line " << line;
        }
    }
}

constexpr auto command = "\033]133;A\a$ \033]133;B\als\r\n\033]133;C\a"
                         "one\r\nneedle\r\nthree\r\n\033]133;D;0\a\033]133;A\anext";

class FoldedWidget : public testing::Test, public ants_test::FedWidget {
protected:
    void mouse(QEvent::Type type, int row, int col) {
        const QPointF at = w.cellRectForTest(row, col).center();
        QMouseEvent event(type, at, w.mapToGlobal(at),
                          type == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton,
                          type == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::LeftButton,
                          Qt::NoModifier);
        QApplication::sendEvent(&w, &event);
    }

    void wheel(int angle) {
        const QPointF at = w.rect().center();
        QWheelEvent event(at, w.mapToGlobal(at), {}, QPoint(0, angle), Qt::NoButton,
                          Qt::NoModifier, Qt::NoScrollPhase, false);
        QApplication::sendEvent(&w, &event);
        const QDeadlineTimer limit(3000);
        while (w.smoothScrollRunningForTest() && !limit.hasExpired())
            QApplication::processEvents(QEventLoop::AllEvents, 10);
        ASSERT_FALSE(w.smoothScrollRunningForTest()) << "wheel did not settle";
    }
};

TEST_F(FoldedWidget, PromptFollowsBar) {
    feed(command);
    w.toggleFoldAt(0);
    EXPECT_EQ(w.accessibleText(), QStringLiteral("$ ls\nnext"));
    const auto cell = w.cellRectForTest(1, 0);
    EXPECT_EQ(w.accessibleOffsetAt(cell.center()), 5);
    EXPECT_EQ(w.accessibleRectForOffset(5), cell);
    EXPECT_EQ(w.accessibleCaretOffset(), 9);
}

TEST_F(FoldedWidget, ClickAndCopy) {
    feed(command);
    w.toggleFoldAt(0);
    mouse(QEvent::MouseButtonDblClick, 1, 2);
    mouse(QEvent::MouseButtonRelease, 1, 2);
    EXPECT_EQ(w.selectedText(), QStringLiteral("next"));
    feed("\033[?1000h\033[?1006h");
    QByteArray report;
    w.setPtyCaptureForTest([&](const QByteArray &data) { report += data; });
    mouse(QEvent::MouseButtonPress, 1, 2);
    EXPECT_EQ(report, QByteArray("\033[<0;3;5M")) << "application needs the grid row";
}

TEST_F(FoldedWidget, SelectionIncludesOutput) {
    feed(command);
    w.toggleFoldAt(0);
    mouse(QEvent::MouseButtonPress, 0, 2);
    mouse(QEvent::MouseMove, 1, 3);
    mouse(QEvent::MouseButtonRelease, 1, 3);
    EXPECT_EQ(w.selectedText(), QStringLiteral("ls\none\nneedle\nthree\nnext"));
}

TEST_F(FoldedWidget, ClickBelowTheTextClears) {
    feed(command);
    w.toggleFoldAt(0);
    mouse(QEvent::MouseButtonDblClick, 1, 2);
    mouse(QEvent::MouseButtonRelease, 1, 2);
    ASSERT_EQ(w.selectedText(), QStringLiteral("next"));
    mouse(QEvent::MouseButtonPress, w.grid()->rows() - 1, 2);
    EXPECT_EQ(w.selectedText(), QString());
}

TEST_F(FoldedWidget, WheelCrossesBlock) {
    // Deliver the pending initial resize before the wheel pumps events.
    QCoreApplication::sendPostedEvents(&w, QEvent::MetaCall);
    w.grid()->resize(4, 40);
    feed(std::string("a\r\nb\r\nc\r\nd\r\ne\r\nf\r\n") + command);
    w.toggleFoldAt(0);
    EXPECT_EQ(w.firstVisibleGlobalLine(), 4);
    EXPECT_EQ(viewport(), "e\nf\n$ ls\nnext");
    wheel(40);
    EXPECT_EQ(w.scrollOffset(), 4) << viewport() << " rows " << w.grid()->rows();
    EXPECT_EQ(w.firstVisibleGlobalLine(), 3);
    EXPECT_EQ(viewport(), "d\ne\nf\n$ ls");
    wheel(-40);
    EXPECT_EQ(w.scrollOffset(), 0);
    EXPECT_EQ(w.firstVisibleGlobalLine(), 4);
}

TEST_F(FoldedWidget, PromptStaysPut) {
    w.grid()->resize(5, 40);
    feed(std::string("a\r\nb\r\nc\r\n") + command + "\r\nx\r\ny\r\nz\r\nend");
    scrollUp(5);
    ASSERT_EQ(w.firstVisibleGlobalLine(), 2);
    w.toggleFoldAt(0);
    EXPECT_EQ(w.firstVisibleGlobalLine(), 2);
    EXPECT_EQ(viewport(), "c\n$ ls\nnext\nx\ny");
    w.toggleFoldAt(0);
    EXPECT_EQ(w.scrollOffset(), 5);
    EXPECT_EQ(w.firstVisibleGlobalLine(), 2);
}

TEST_F(FoldedWidget, ScrollBarAndPages) {
    w.grid()->resize(4, 40);
    feed(std::string("a\r\nb\r\nc\r\nd\r\ne\r\nf\r\n") + command);
    w.toggleFoldAt(0);
    auto *bar = w.findChild<QScrollBar *>();
    ASSERT_NE(bar, nullptr);
    ASSERT_EQ(bar->maximum(), 4);
    for (int pos : {3, 2, 1, 0, 1, 2, 3, 4}) {
        bar->setValue(pos);
        EXPECT_EQ(bar->value(), pos);
        EXPECT_EQ(w.firstVisibleGlobalLine(), pos);
    }
    for (int key : {Qt::Key_PageUp, Qt::Key_PageDown, Qt::Key_Home, Qt::Key_End}) {
        QKeyEvent event(QEvent::KeyPress, key, Qt::ShiftModifier);
        QApplication::sendEvent(&w, &event);
        const bool up = key == Qt::Key_PageUp || key == Qt::Key_Home;
        EXPECT_EQ(w.scrollOffset(), up ? 7 : 0) << "key " << key;
        EXPECT_EQ(bar->value(), up ? 0 : 4) << "key " << key;
    }
}

TEST_F(FoldedWidget, BookmarkOpensBlock) {
    feed(command);
    feed("\033[3;1H");
    w.toggleBookmark();
    feed("\033[5;5H");
    w.toggleFoldAt(0);
    ASSERT_TRUE(w.grid()->promptRegions().at(0).folded);
    w.nextBookmark();
    EXPECT_FALSE(w.grid()->promptRegions()[0].folded);
}

TEST_F(FoldedWidget, AlternateScreenAndClear) {
    w.grid()->resize(4, 40);
    feed(command);
    w.toggleFoldAt(0);
    EXPECT_EQ(viewport(), "$ ls\nnext");
    feed("\033[?1049halt\r\nrow");
    EXPECT_EQ(viewport(), "alt\nrow");
    feed("\033[?1049l");
    EXPECT_EQ(viewport(), "$ ls\nnext");
    w.clearScrollback();
    EXPECT_EQ(viewport(), "one\nneedle\nthree\nnext");
}

TEST_F(FoldedWidget, FoldedDamage) {
    feed(command);
    w.toggleFoldAt(0);
    w.takeOutputDamageForTest();
    feed("!");
    EXPECT_EQ(w.takeOutputDamageForTest(), QRegion(w.rect()));
    w.toggleFoldAt(0);
    feed("?");
    EXPECT_NE(w.takeOutputDamageForTest(), QRegion(w.rect()));
}

TEST_F(FoldedWidget, SearchOpensBlock) {
    QKeyEvent find(QEvent::KeyPress, Qt::Key_F, Qt::ControlModifier | Qt::ShiftModifier);
    QApplication::sendEvent(&w, &find);
    feed(command);
    w.toggleFoldAt(0);
    ASSERT_TRUE(w.grid()->promptRegions().at(0).folded);
    auto *input = w.findChild<QLineEdit *>();
    ASSERT_NE(input, nullptr);
    input->setText(QStringLiteral("needle"));
    QKeyEvent enter(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
    QApplication::sendEvent(input, &enter);
    ASSERT_EQ(w.currentSearchMatchForTest(), 0);
    EXPECT_FALSE(w.grid()->promptRegions()[0].folded);
    EXPECT_TRUE(w.accessibleText().contains(QStringLiteral("needle")));
}

TEST_F(FoldedWidget, CursorMovesWithPrompt) {
    feed(command);
    w.toggleFoldAt(0);
    const auto before = w.grab().toImage();
    feed("\033[?25l");
    const auto after = w.grab().toImage();
    const auto mapped = w.cellRectForTest(1, 4);
    const auto old = w.cellRectForTest(4, 4);
    EXPECT_EQ(w.inputMethodQuery(Qt::ImCursorRectangle).toRect(), mapped);
    EXPECT_NE(before.copy(mapped), after.copy(mapped)) << "cursor missing beside next";
    EXPECT_EQ(before.copy(old), after.copy(old)) << "cursor left on grid row";
}

TEST_F(FoldedWidget, CursorInsideOutput) {
    feed(command);
    w.toggleFoldAt(0);
    feed("\033[3;1H");
    EXPECT_EQ(viewport(), "$ ls\nneedle\nnext");
    EXPECT_EQ(w.inputMethodQuery(Qt::ImCursorRectangle).toRect(), w.cellRectForTest(1, 0));
}

TEST_F(FoldedWidget, PlainView) {
    feed(command);
    EXPECT_EQ(w.accessibleText(), QStringLiteral("$ ls\none\nneedle\nthree\nnext"));
    EXPECT_EQ(w.firstVisibleGlobalLine(), 0);
    mouse(QEvent::MouseButtonDblClick, 2, 2);
    EXPECT_EQ(w.selectedText(), QStringLiteral("needle"));
}

TEST_F(FoldedWidget, NarrowPrompt) {
    w.resize(w.sizeForGrid(20, 8));
    feed(std::string("\033[48;2;255;0;0m") + command);
    const auto point = w.cellRectForTest(0, 2).topLeft() + QPoint(1, 1);
    const auto promptRed = [&] {
        const QColor pixel = w.grab().toImage().pixelColor(point);
        return pixel.red() - pixel.green();
    };
    ASSERT_GT(promptRed(), 0);
    w.toggleFoldAt(0);
    EXPECT_GT(promptRed(), 0) << "the summary covered the command";
}

TEST_F(FoldedWidget, LastHiddenRowReappears) {
    feed("\033]133;A\a$ \033]133;B\als\r\n\033]133;C\aone\r\n\033]133;D;0\a\033]133;A\anext");
    w.toggleFoldAt(0);
    feed("\033[6;1H");
    w.takeOutputDamageForTest();
    feed("\033[2;1H");
    EXPECT_EQ(viewport(), "$ ls\none\nnext");
    EXPECT_EQ(w.takeOutputDamageForTest(), QRegion(w.rect())) << "next moved back down";
    feed("x");
    EXPECT_NE(w.takeOutputDamageForTest(), QRegion(w.rect())) << "the rows have settled";
}

} // namespace
