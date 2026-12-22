// ANTS-8013 — ANSI colours come from the theme. Contract: spec.md beside this
// file.

#include "terminalgrid.h"
#include "terminalwidget.h"
#include "themes.h"
#include "vtparser.h"

#include <QCoreApplication>
#include <QImage>
#include <QKeyEvent>

#include <gtest/gtest.h>

#include <string>

namespace {

// Ansi colour n is `base` with n as its blue.
Theme themeOf(int base) {
    Theme t;
    t.textPrimary = QColor(base, 200, 200);
    t.bgPrimary = QColor(base, 10, 10);
    t.cursor = Qt::white;
    for (int i = 0; i < 16; ++i) t.ansi[i] = QColor(base, 100, i);
    return t;
}

void feed(TerminalWidget &w, const std::string &bytes) {
    VtParser parser([&w](const VtAction &a) { w.grid()->processAction(a); });
    parser.feed(bytes.data(), static_cast<int>(bytes.size()));
}

QColor fgAt(const TerminalWidget &w, int row, int col) {
    return const_cast<TerminalWidget &>(w).grid()->screenRowCells(row)[col].attrs.fg;
}

}  // namespace

// INV-1
TEST(TerminalThemeColours, EveryFormOfAnAnsiColourUsesTheTheme) {
    TerminalWidget w;
    const Theme t = themeOf(50);
    w.applyThemeColors(t);
    feed(w, "\x1b[31ma\x1b[91mb\x1b[38;5;3mc\x1b[0;42md\x1b[102me\x1b[48;5;12mf"
            "\x1b[0;4;58;5;6mg");
    const auto &row = w.grid()->screenRowCells(0);
    EXPECT_EQ(QColor(row[0].attrs.fg), t.ansi[1]);
    EXPECT_EQ(QColor(row[1].attrs.fg), t.ansi[9]);
    EXPECT_EQ(QColor(row[2].attrs.fg), t.ansi[3]);
    EXPECT_EQ(QColor(row[3].attrs.bg), t.ansi[2]);
    EXPECT_EQ(QColor(row[4].attrs.bg), t.ansi[10]);
    EXPECT_EQ(QColor(row[5].attrs.bg), t.ansi[12]);
    EXPECT_EQ(QColor(row[6].attrs.underlineColor), t.ansi[6]);
}

// INV-2
TEST(TerminalThemeColours, AThemeChangeRecoloursWhatIsAlreadyPrinted) {
    TerminalWidget w;
    Theme first = themeOf(50);
    first.ansi[9] = first.ansi[1];   // red and bright red look alike
    w.applyThemeColors(first);
    feed(w, "\x1b[34mold\r\n");
    for (int i = 0; i < w.grid()->rows() + 5; ++i) feed(w, "\r\n");
    ASSERT_GT(w.grid()->scrollbackSize(), 0);
    feed(w, "\x1b[H\x1b[31mr\x1b[91mb\x1b[4;58;5;2mu\x1b[0;45mk");
    feed(w, "\x1b[?1049h\x1b[H\x1b[36malt");

    const Theme second = themeOf(150);
    w.applyThemeColors(second);
    EXPECT_EQ(fgAt(w, 0, 0), second.ansi[6]) << "the alternate screen";
    EXPECT_EQ(QColor(w.grid()->scrollbackLine(0)[0].attrs.fg), second.ansi[4]) << "scrollback";
    feed(w, "\x1b[4Gp");
    EXPECT_EQ(fgAt(w, 0, 3), second.ansi[6]) << "the pen in use";
    feed(w, "\x1b[?1049l");
    const auto &row = w.grid()->screenRowCells(0);
    EXPECT_EQ(QColor(row[0].attrs.fg), second.ansi[1]) << "the main screen behind it";
    EXPECT_EQ(QColor(row[1].attrs.fg), second.ansi[9]) << "red and bright red became one colour";
    EXPECT_EQ(QColor(row[2].attrs.underlineColor), second.ansi[2]);
    EXPECT_EQ(QColor(row[3].attrs.bg), second.ansi[5]);
}

// INV-2 — scrolled up, the screen shown is a copy the widget holds.
TEST(TerminalThemeColours, AThemeChangeRecoloursTheHeldScreen) {
    TerminalWidget w;
    w.resize(640, 400);
    const Theme first = themeOf(50), second = themeOf(150);
    w.applyThemeColors(first);
    for (int i = 0; i < w.grid()->rows() + 1; ++i) feed(w, "\r\n");
    feed(w, "\x1b[H\x1b[41m          ");
    QKeyEvent up(QEvent::KeyPress, Qt::Key_PageUp, Qt::ShiftModifier);
    QCoreApplication::sendEvent(&w, &up);
    ASSERT_EQ(w.scrollOffset(), 2) << "the view did not scroll up";
    w.applyThemeColors(second);

    const QImage img = w.grab().toImage();
    int before = 0, after = 0;
    for (int y = 0; y < img.height(); ++y)
        for (int x = 0; x < img.width(); ++x) {
            if (img.pixelColor(x, y) == first.ansi[1]) ++before;
            if (img.pixelColor(x, y) == second.ansi[1]) ++after;
        }
    EXPECT_EQ(before, 0);
    EXPECT_GT(after, 0);
}

// INV-2 — padding in an ANSI colour that matches the background is kept.
TEST(TerminalThemeColours, PaddingThatMatchesTheBackgroundIsKept) {
    TerminalWidget w;
    Theme first = themeOf(50);
    first.ansi[0] = first.bgPrimary;
    w.applyThemeColors(first);
    feed(w, "\x1b[40mhi  \x1b[0m\r\n");
    for (int i = 0; i < w.grid()->rows(); ++i) feed(w, "\r\n");
    ASSERT_GT(w.grid()->scrollbackSize(), 0);
    const Theme second = themeOf(150);
    w.applyThemeColors(second);
    const auto &row = w.grid()->scrollbackLine(0);
    ASSERT_GE(row.size(), 4u);
    EXPECT_EQ(QColor(row[3].attrs.bg), second.ansi[0]);
}

// INV-3
TEST(TerminalThemeColours, OtherColoursAreLeftAlone) {
    TerminalWidget w;
    Theme first = themeOf(50);
    first.ansi[7] = first.textPrimary;   // white looks like the default text
    w.applyThemeColors(first);
    // The RGB colour equals ansi[1]; 196 is a colour of the 6x6x6 cube.
    feed(w, "\x1b[38;2;50;100;1mt\x1b[38;5;196mc\x1b[37mw\x1b[39md");
    const QColor cube = fgAt(w, 0, 1);
    EXPECT_EQ(cube, QColor(255, 0, 0));

    const Theme second = themeOf(150);
    w.applyThemeColors(second);
    EXPECT_EQ(fgAt(w, 0, 0), QColor(50, 100, 1));
    EXPECT_EQ(fgAt(w, 0, 1), cube);
    EXPECT_EQ(fgAt(w, 0, 2), second.ansi[7]);
    EXPECT_EQ(fgAt(w, 0, 3), second.textPrimary);
}

// INV-4
TEST(TerminalThemeColours, ResetKeepsTheThemesColours) {
    TerminalWidget w;
    const Theme t = themeOf(50);
    w.applyThemeColors(t);
    feed(w, "\x1b" "c\x1b[31mr");
    EXPECT_EQ(fgAt(w, 0, 0), t.ansi[1]);
}

// INV-5
TEST(TerminalThemeColours, QuietTextReadsInEveryBuiltInTheme) {
    for (const Theme &t : Themes::all()) {
        if (t.isUserTheme) continue;
        EXPECT_GE(Themes::contrastRatio(t.ansi[8], t.bgPrimary), 4.0) << t.name.toStdString();
    }
}
