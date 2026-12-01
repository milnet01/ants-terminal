// The cursor stays on its own line through a width change — see spec.md.
// ANTS-1220.

#include "terminalgrid.h"
#include "vtparser.h"

#include <clocale>
#include <gtest/gtest.h>
#include <string>

namespace {

struct Harness {
    TerminalGrid grid;
    VtParser parser;
    Harness(int rows, int cols)
        : grid(rows, cols),
          parser([this](const VtAction &a) { grid.processAction(a); }) {}
    void feed(const std::string &s) {
        parser.feed(s.data(), static_cast<int>(s.size()));
    }
    // Twelve 90-character lines, each ended by CR LF.
    void longLines() {
        for (int i = 0; i < 12; ++i) feed(std::string(90, 'x') + "\r\n");
    }
};

std::string rowText(const TerminalGrid &g, int row, int n) {
    std::string out;
    for (int c = 0; c < n; ++c)
        out += static_cast<char>(g.cellAt(row, c).codepoint);
    return out;
}

}  // namespace

// INV-1
TEST(ReflowCursorFollowsLine, NarrowingKeepsCursorOnItsLine) {
    std::setlocale(LC_CTYPE, "");
    Harness h(20, 100);
    h.longLines();
    h.feed("> prompt");
    ASSERT_EQ(h.grid.cursorRow(), 12);
    h.grid.resize(20, 60);
    ASSERT_EQ(rowText(h.grid, 19, 8), "> prompt");
    EXPECT_EQ(h.grid.cursorRow(), 19);
    EXPECT_EQ(h.grid.cursorCol(), 8);
}

// INV-2
TEST(ReflowCursorFollowsLine, WideningKeepsCursorOnItsLine) {
    std::setlocale(LC_CTYPE, "");
    Harness h(10, 20);
    h.feed(std::string(25, 'a') + "\r\n> p");
    ASSERT_EQ(h.grid.cursorRow(), 2);
    h.grid.resize(10, 40);
    ASSERT_EQ(rowText(h.grid, 1, 3), "> p");
    EXPECT_EQ(h.grid.cursorRow(), 1);
    EXPECT_EQ(h.grid.cursorCol(), 3);
}

// INV-3
TEST(ReflowCursorFollowsLine, CursorInsideWrappedLineKeepsItsOffset) {
    std::setlocale(LC_CTYPE, "");
    Harness h(5, 10);
    h.feed(std::string(15, 'a'));
    ASSERT_EQ(h.grid.cursorRow(), 1);
    ASSERT_EQ(h.grid.cursorCol(), 5);
    h.grid.resize(5, 20);
    EXPECT_EQ(h.grid.cursorRow(), 0);
    EXPECT_EQ(h.grid.cursorCol(), 15);
}

// INV-4
TEST(ReflowCursorFollowsLine, RedrawFromCursorLeavesNoOldFrame) {
    std::setlocale(LC_CTYPE, "");
    Harness h(20, 100);
    h.longLines();
    h.feed("F1\r\nF2\r\nF3");
    h.grid.resize(20, 60);
    h.feed("\r\x1b[2K\x1b[1A\x1b[2K\x1b[1A\x1b[2K");
    h.feed("G1\r\nG2\r\nG3");
    for (int r = 0; r < 20; ++r)
        EXPECT_NE(rowText(h.grid, r, 1), "F") << "old frame row left at " << r;
    EXPECT_EQ(rowText(h.grid, 17, 2), "G1");
    EXPECT_EQ(rowText(h.grid, 18, 2), "G2");
    EXPECT_EQ(rowText(h.grid, 19, 2), "G3");
}

// INV-6
TEST(ReflowCursorFollowsLine, CursorOnEmptyLineKeepsThatLine) {
    std::setlocale(LC_CTYPE, "");
    Harness h(20, 100);
    h.longLines();
    ASSERT_EQ(h.grid.cursorRow(), 12);
    h.grid.resize(20, 60);
    EXPECT_EQ(h.grid.cursorRow(), 19);
    EXPECT_EQ(h.grid.cursorCol(), 0);
    EXPECT_EQ(rowText(h.grid, 19, 1), " ");
    EXPECT_EQ(rowText(h.grid, 18, 1), "x");
}

// INV-5
TEST(ReflowCursorFollowsLine, SavedMainScreenCursorFollowsItsLine) {
    std::setlocale(LC_CTYPE, "");
    Harness h(20, 100);
    h.longLines();
    h.feed("> prompt");
    h.feed("\x1b[?1049h");
    h.grid.resize(20, 60);
    h.feed("\x1b[?1049l");
    ASSERT_EQ(rowText(h.grid, 19, 8), "> prompt");
    EXPECT_EQ(h.grid.cursorRow(), 19);
    EXPECT_EQ(h.grid.cursorCol(), 8);
}
