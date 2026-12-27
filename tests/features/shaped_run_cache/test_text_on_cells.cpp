// spec.md INV-8 — on a real headless TerminalWidget, at every common font size.

#include "../../_support/widgetfeed.h"

#include <QFontMetricsF>
#include <QImage>

// A row of one repeated character: each cell must look the same.
TEST(ShapedRunCacheWidget, Inv8ARowOfTextStaysOnItsCells) {
    QFont mono(QStringLiteral("monospace"));
    mono.setStyleHint(QFont::Monospace);
    if (const QFontMetricsF fm(mono); fm.horizontalAdvance('H') != fm.horizontalAdvance('M'))
        GTEST_SKIP() << "no fixed-width font is installed (Fedora's package builder)";
    for (int size = 9; size <= 16; ++size) {
        ants_test::FedWidget h;
        h.w.setFontSize(size);
        QImage img(h.w.size(), QImage::Format_ARGB32_Premultiplied);
        h.w.render(&img);   // delivers the resize
        const int cols = h.w.grid()->cols();
        // The cursor is hidden and parked below the row under test.
        h.feed("\x1b[?25l\x1b[2J\x1b[H" + std::string(cols, 'H') + "\r\n\r\n");
        h.w.render(&img);
        const auto cellAt = [&](int c) { return img.copy(h.w.cellRectForTest(0, c)); };
        // Column 0 and the last hold no neighbour's edge on one side.
        const QImage want = cellAt(1);
        for (int c = 2; c < cols - 1; ++c)
            ASSERT_EQ(cellAt(c), want) << "size " << size << ", column " << c;
    }
}
