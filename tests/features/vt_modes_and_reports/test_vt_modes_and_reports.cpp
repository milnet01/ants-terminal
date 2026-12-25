// Insert mode (IRM), newline mode (LNM), the screen alignment pattern (DECALN)
// and the terminal-parameters report. See spec.md.

#include "terminalgrid.h"
#include "vtparser.h"

#include <gtest/gtest.h>

#include <string>

namespace {

struct Screen {
    TerminalGrid grid{4, 8};
    VtParser parser{[this](const VtAction &a) { grid.processAction(a); }};
    void feed(const std::string &s) { parser.feed(s.data(), static_cast<int>(s.size())); }
    std::string row(int r) const {
        QString out;
        for (const Cell &c : grid.screenRowCells(r))
            if (!c.isWideCont) out += QString::fromUcs4(reinterpret_cast<const char32_t *>(&c.codepoint), 1);
        return out.toStdString();
    }
};

}  // namespace

// INV-1
TEST(VtModes, APrintedCharacterPushesTheLineAlong) {
    ASSERT_TRUE(TerminalGrid::ensureUtf8CType());
    Screen s;
    s.feed("abcdef\r\x1b[4hXY");
    EXPECT_EQ(s.row(0), "XYabcdef");
    EXPECT_EQ(s.grid.cursorCol(), 2);
    s.feed("Z");   // the f passes the last column
    EXPECT_EQ(s.row(0), "XYZabcde");
    s.feed("\xe4\xb8\xad");   // a wide character pushes two cells
    EXPECT_EQ(s.row(0), "XYZ\xe4\xb8\xad" "abc");
    s.feed("\x1b[4lQ");
    EXPECT_EQ(s.row(0), "XYZ\xe4\xb8\xad" "Qbc");
}

// INV-1
TEST(VtModes, OnlyTheAnsiModeStartsItAndEachResetEndsIt) {
    for (const char *off : {"\x1b[?4h", "\x1b[4h\x1b[!p", "\x1b[4h\x1b" "c"}) {
        Screen s;
        s.feed(off);
        s.feed("abc\rX");
        EXPECT_EQ(s.row(0), "Xbc     ") << "after " << off + 1;
    }
}

// INV-2
TEST(VtModes, TheAlignmentPatternFillsTheScreen) {
    Screen s;
    s.feed("text\x1b[2;3r\x1b[3;4H\x1b[1;31m\x1b#8");
    for (int r = 0; r < 4; ++r) {
        EXPECT_EQ(s.row(r), "EEEEEEEE");
        for (const Cell &c : s.grid.screenRowCells(r)) {
            EXPECT_FALSE(c.attrs.bold);
            EXPECT_EQ(c.attrs.fg, s.grid.defaultFg());
        }
    }
    EXPECT_EQ(s.grid.cursorRow(), 0);
    EXPECT_EQ(s.grid.cursorCol(), 0);
    EXPECT_EQ(s.grid.scrollTop(), 0);
    EXPECT_EQ(s.grid.scrollBottom(), 3);
}

// INV-3
TEST(VtModes, NewlineModeReturnsTheCursorToo) {
    Screen s;
    s.feed("ab\ncd\x1b[20h\nef\x1b[20l\ng");
    EXPECT_EQ(s.row(0), "ab      ");
    EXPECT_EQ(s.row(1), "  cd    ");
    EXPECT_EQ(s.row(2), "ef      ");
    EXPECT_EQ(s.row(3), "  g     ");
    s.feed("\x1b[20h");
    EXPECT_TRUE(s.grid.newLineMode());
    s.feed("\x1b" "c");
    EXPECT_FALSE(s.grid.newLineMode());
}

// INV-4
TEST(VtModes, TerminalParametersAreReported) {
    Screen s;
    std::string replies;
    s.grid.setResponseCallback([&replies](const std::string &r) { replies += r; });
    s.feed("\x1b[x\x1b[1x\x1b[2x");
    EXPECT_EQ(replies, "\x1b[2;1;1;128;128;1;0x\x1b[3;1;1;128;128;1;0x");
    replies.clear();
    s.feed("\x1b[=c");
    EXPECT_EQ(replies, "\x1bP!|00000000\x1b\\");
}

// INV-5
TEST(VtModes, UpAndDownStopAtTheScrollRegion) {
    Screen s;
    s.feed("\x1b[2;3r");   // rows 1 and 2, counted from 0
    const auto from = [&s](const char *start, const char *move) {
        s.feed(std::string("\x1b[") + start + "H\x1b[" + move);
        return s.grid.cursorRow();
    };
    EXPECT_EQ(from("2;1", "9B"), 2);
    EXPECT_EQ(from("2;1", "9E"), 2);
    EXPECT_EQ(from("1;1", "9B"), 2);
    EXPECT_EQ(from("3;1", "9A"), 1);
    EXPECT_EQ(from("4;1", "9F"), 1);
    EXPECT_EQ(from("4;1", "9B"), 3) << "it started below the region";
    EXPECT_EQ(from("1;1", "9A"), 0) << "it started above the region";
}

// INV-6
TEST(VtModes, TheColumnSwitchClearsOnlyWhereAllowed) {
    for (const char *change : {"\x1b[?3l", "\x1b[?3h"}) {
        Screen s;
        s.feed("keep\x1b[2;3r\x1b[2;2H");
        s.feed(change);
        EXPECT_EQ(s.row(0), "keep    ");
        EXPECT_EQ(s.grid.cursorCol(), 1);
        s.feed(std::string("\x1b[?40h") + change);
        EXPECT_EQ(s.row(0), "        ");
        EXPECT_EQ(s.grid.cursorRow(), 0);
        EXPECT_EQ(s.grid.cursorCol(), 0);
        EXPECT_EQ(s.grid.scrollBottom(), 3);
        EXPECT_EQ(s.grid.cols(), 8);
    }
}
