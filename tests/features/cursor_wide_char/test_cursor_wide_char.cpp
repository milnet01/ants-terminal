// ANTS-4286 — the cursor on a double-width character. Contract: spec.md.

#include "../../_support/widgetfeed.h"

#include <QCoreApplication>
#include <QEvent>
#include <QFocusEvent>
#include <QImage>
#include <QPaintEvent>
#include <QRegion>

#include <gtest/gtest.h>

#include <algorithm>
#include <string>

namespace {

constexpr int kGlowPx = 4;   // TerminalWidget::kCursorGlowPx

struct CursorWidget : ants_test::FedWidget {
    void focus(bool on) {
        QFocusEvent e(on ? QEvent::FocusIn : QEvent::FocusOut);
        QCoreApplication::sendEvent(&w, &e);
    }
    QImage render() {
        QImage img(w.size(), QImage::Format_RGB32);
        w.render(&img);
        return img;
    }
    int cellWidth() const { return (w.sizeForGrid(1, 1) - w.sizeForGrid(0, 0)).width(); }
    QRect cursorCell() const { return w.accessibleRectForOffset(w.accessibleCaretOffset()); }

    // The bounding box of the pixels the cursor changes.
    QRect cursorExtent() {
        const QImage shown = render();
        feed("\x1b[?25l");
        const QImage hidden = render();
        feed("\x1b[?25h");
        QRect box;
        for (int y = 0; y < shown.height(); ++y)
            for (int x = 0; x < shown.width(); ++x)
                if (shown.pixel(x, y) != hidden.pixel(x, y)) box |= QRect(x, y, 1, 1);
        return box;
    }
};

// Collects what the widget is asked to repaint.
struct PaintSpy : QObject {
    QRegion painted;
    bool eventFilter(QObject *, QEvent *e) override {
        if (e->type() == QEvent::Paint) painted += static_cast<QPaintEvent *>(e)->region();
        return false;
    }
};

const std::string kWide = "\xE4\xB8\xAD\r";   // one wide character, cursor on it

}  // namespace

TEST(CursorWideChar, Inv1EveryShapeSpansTwoCells) {
    CursorWidget t;
    t.feed(kWide);
    const int left = t.cursorCell().left();
    const int twoCells = left + 2 * t.cellWidth() - 1;

    t.focus(true);
    t.feed("\x1b[2 q");
    EXPECT_EQ(t.cursorExtent().right(), twoCells + kGlowPx) << "glow";
    const QImage block = t.render();
    const int top = t.cursorCell().top();
    EXPECT_EQ(block.pixel(twoCells, top), block.pixel(left, top)) << "block";

    t.feed("\x1b[4 q");
    const QImage line = t.render();
    const int bottom = top + t.cursorCell().height() - 1;
    EXPECT_EQ(line.pixel(twoCells, bottom), line.pixel(left, bottom)) << "underline";

    t.focus(false);
    EXPECT_GE(t.cursorExtent().right(), twoCells - 1) << "outline";
}

TEST(CursorWideChar, Inv1ANarrowCharacterKeepsOneCell) {
    CursorWidget t;
    t.feed("ab\r\x1b[2 q");
    t.focus(true);
    EXPECT_EQ(t.cursorExtent().right(),
              t.cursorCell().left() + t.cellWidth() - 1 + kGlowPx);
}

TEST(CursorWideChar, Inv2TheCharacterKeepsItsFont) {
    const auto cell = [](const char *text, const char *after) {
        CursorWidget t;
        t.focus(true);
        t.feed(std::string("\x1b[2 q") + text + "\x1b[0m\r" + after);
        return t.render().copy(t.cursorCell());
    };
    for (const char *style : {"\x1b[1mM", "\x1b[3mM"}) {
        ASSERT_NE(cell(style, "\x1b[?25l"), cell("M", "\x1b[?25l"))
            << "precondition: this font draws no such style";
        EXPECT_NE(cell(style, ""), cell("M", ""))
            << "the character under the cursor lost its style: " << (style + 1);
    }
}

TEST(CursorWideChar, Inv3ABlinkRepaintsTheWholeCursor) {
    CursorWidget t;
    t.w.show();
    t.feed(kWide);
    for (int i = 0; i < 5; ++i) QCoreApplication::processEvents();
    t.w.repaint();
    PaintSpy spy;
    t.w.installEventFilter(&spy);
    ASSERT_TRUE(QMetaObject::invokeMethod(&t.w, "blinkCursor", Qt::DirectConnection));
    QCoreApplication::sendPostedEvents(&t.w, QEvent::UpdateRequest);
    QCoreApplication::processEvents();
    ASSERT_FALSE(spy.painted.isEmpty());
    const QRect box = spy.painted.boundingRect();
    EXPECT_LT(box.width(), t.w.width()) << "a full repaint proves nothing";
    EXPECT_GE(box.right(), t.cursorCell().left() + 2 * t.cellWidth() - 1 + kGlowPx);
}
