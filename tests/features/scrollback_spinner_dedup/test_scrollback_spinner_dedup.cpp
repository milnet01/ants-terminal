// Claude Code's inline spinner redraw leaves scrollback clean — see spec.md.
// ANTS-1188.

#include "terminalgrid.h"
#include "vtparser.h"

#include <clocale>
#include <gtest/gtest.h>
#include <string>
#include <vector>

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
};

std::string text(const std::vector<Cell> &cells) {
    std::string out;
    for (const Cell &c : cells)
        out += c.codepoint < 0x80 ? static_cast<char>(c.codepoint) : '?';
    return out;
}

int scrollbackRowsContaining(const TerminalGrid &g, const std::string &needle) {
    int n = 0;
    for (int i = 0; i < g.scrollbackSize(); ++i)
        if (text(g.scrollbackLine(i)).find(needle) != std::string::npos) ++n;
    return n;
}

// One Ink frame: the spinner line and the prompt line, each ending in a line
// feed (the pty turns LF into CR LF), so the frame spans three lines counting
// the empty one the cursor ends on.
std::string frame(int n) {
    return "\xe2\x9c\xbb Tempering\xe2\x80\xa6 (" + std::to_string(n) + "s)\r\n> \r\n";
}

// Ink's log-update: erase the previous frame line by line upward (CSI 2K,
// CSI 1A), return to column 1 (CSI G), then write the new frame.
std::string inkRedraw(int prevLines, const std::string &next) {
    std::string s;
    for (int i = 0; i < prevLines; ++i) {
        s += "\x1b[2K";
        if (i < prevLines - 1) s += "\x1b[1A";
    }
    return s + "\x1b[G" + next;
}

void fillScreen(Harness &h) {
    for (int i = 0; i < 20; ++i) h.feed("line " + std::to_string(i) + "\r\n");
}

}  // namespace

// INV-1 — twenty spinner frames at the bottom of a full screen leave
// scrollback as the first frame left it, with no spinner row in it.
TEST(ScrollbackSpinnerDedup, InkRedrawAtBottomLeavesHistoryClean) {
    std::setlocale(LC_CTYPE, "");
    Harness h(10, 40);
    fillScreen(h);
    h.feed(frame(0));
    const int afterFirst = h.grid.scrollbackSize();
    for (int n = 1; n <= 20; ++n) h.feed(inkRedraw(3, frame(n)));
    EXPECT_EQ(h.grid.scrollbackSize(), afterFirst);
    EXPECT_EQ(scrollbackRowsContaining(h.grid, "Tempering"), 0);
    EXPECT_NE(text(h.grid.screenLine(7).cells).find("(20s)"), std::string::npos)
        << "live row 7: " << text(h.grid.screenLine(7).cells);
}

// Control — the same frames written with no erase pile up in scrollback, so
// INV-1's assertions can see the defect the item describes.
TEST(ScrollbackSpinnerDedup, FramesWithoutEraseDoPileUp) {
    std::setlocale(LC_CTYPE, "");
    Harness h(10, 40);
    fillScreen(h);
    for (int n = 0; n <= 20; ++n) h.feed(frame(n));
    EXPECT_GE(scrollbackRowsContaining(h.grid, "Tempering"), 10);
}

// INV-2 — plain lines at the bottom of the screen all reach scrollback.
TEST(ScrollbackSpinnerDedup, PlainLinesStillScroll) {
    std::setlocale(LC_CTYPE, "");
    Harness h(10, 40);
    fillScreen(h);
    const int before = h.grid.scrollbackSize();
    for (int i = 1; i <= 5; ++i) h.feed("echo " + std::to_string(i) + "\r\n");
    EXPECT_EQ(h.grid.scrollbackSize(), before + 5);
}
