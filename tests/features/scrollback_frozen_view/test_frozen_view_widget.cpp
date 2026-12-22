// spec.md — the scrolled-up viewport does not change while output arrives,
// driven on a real headless TerminalWidget.

#include "../../_support/widgetfeed.h"

#include <string>

namespace {

// Scrollback to scroll into, then a screen of rows this test can name.
void fill(ants_test::FedWidget &h, int history = 100) {
    std::string lines;
    for (int i = 0; i < history; ++i) lines += "old-" + std::to_string(i) + "\r\n";
    h.feed(lines);
    std::string screen;
    for (int r = 0; r < h.w.grid()->rows(); ++r)
        screen += "\x1b[" + std::to_string(r + 1) + ";1H\x1b[Kpre-" + std::to_string(r);
    h.feed(screen);
}

}  // namespace

// Cursor-positioned overwrites and CSI 2J hit screen rows the viewport shows.
TEST(ScrollbackFrozenView, SnapshotStableAcrossOutput) {
    ants_test::FedWidget h;
    fill(h);
    h.scrollUp(3);
    const std::string before = h.viewport();
    ASSERT_NE(before.find("pre-0"), std::string::npos)
        << "the viewport does not overlap the screen: " << before;

    h.feed("\x1b[5;10HOVERWRITE");
    EXPECT_EQ(h.viewport(), before) << "a cursor-positioned overwrite showed through";
    h.feed("\x1b[2J\x1b[H");
    EXPECT_EQ(h.viewport(), before) << "a screen clear showed through";
}

// Line-feed scrolling: more lines than the screen holds, so every row the
// user is reading ends up in scrollback.
TEST(ScrollbackFrozenView, SnapshotStableAcrossLineFeeds) {
    ants_test::FedWidget h;
    fill(h);
    h.scrollUp(3);
    const std::string before = h.viewport();

    std::string post;
    for (int i = 0; i < 50; ++i) post += "\r\npost-" + std::to_string(i);
    h.feed(post);
    EXPECT_EQ(h.viewport(), before);
}

// ANTS-8026 — a few lines, fewer than the screen holds: the viewport still
// covers screen rows, and no line of it may repeat. Also with scrollback at its
// limit, where a push drops the oldest line instead of growing it.
TEST(ScrollbackFrozenView, Ants8026AFewNewLinesDoNotShiftTheView) {
    for (const int history : {100, 1100}) {   // FedWidget keeps 1000 lines
        ants_test::FedWidget h;
        fill(h, history);
        ASSERT_EQ(h.w.grid()->scrollbackSize() == 1000, history > 1000)
            << "scrollback is not full in the case that needs it";
        h.scrollUp(3);
        const std::string before = h.viewport();
        ASSERT_NE(before.find("pre-0"), std::string::npos) << before;
        for (int i = 0; i < 5; ++i) {
            h.feed("\r\npost-" + std::to_string(i));
            EXPECT_EQ(h.viewport(), before)
                << "after line " << i << ", history " << history;
        }
    }
}

// At the bottom a program's paused display (DEC 2026) shows the screen as it
// was, whatever scrolls meanwhile.
TEST(ScrollbackFrozenView, Ants8026APausedDisplayStaysPut) {
    ants_test::FedWidget h;
    fill(h);
    const std::string before = h.viewport();
    h.feed("\x1b[?2026h\r\npost-0\r\npost-1");
    EXPECT_EQ(h.viewport(), before);
    h.feed("\x1b[?2026l");
    EXPECT_NE(h.viewport().find("post-1"), std::string::npos);
}
