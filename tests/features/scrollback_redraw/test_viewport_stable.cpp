// Feature-conformance test for spec.md §Viewport-stable contract.
//
// When the user has scrolled up in history and new content streams in, what
// they see at each viewport row does not change. Driven on a real headless
// TerminalWidget, so the anchoring under test is the widget's own.
//
// The bug this test catches (user report, 2026-04-15): the view shifted up
// under a scrolled-up reader while Claude Code streamed output.

#include "../../_support/widgetfeed.h"

#include <string>

namespace {

void expectStable(int scrollLines, const std::string &preStream) {
    ants_test::FedWidget h;
    std::string fill;
    for (int i = 0; i < 200; ++i) fill += "pre-" + std::to_string(i) + "\r\n";
    h.feed(fill);
    h.scrollUp(scrollLines);
    const std::string before = h.viewport();

    if (!preStream.empty()) h.feed(preStream);
    // More lines than the screen holds, so the screen scrolls through.
    const int streamed = h.w.grid()->rows() + 16;
    for (int i = 0; i < streamed; ++i)
        h.feed("post-" + std::to_string(i) + "\r\n");

    EXPECT_EQ(h.viewport(), before) << "scrolled up " << scrollLines;
}

}  // namespace

TEST(ScrollbackRedraw, ViewportStablePauseOnlyOffset1) { expectStable(1, ""); }
TEST(ScrollbackRedraw, ViewportStablePauseOnlyOffset12) { expectStable(12, ""); }
TEST(ScrollbackRedraw, ViewportStablePauseOnlyOffset50) { expectStable(50, ""); }
TEST(ScrollbackRedraw, ViewportStablePauseOnlyOffset120) { expectStable(120, ""); }

// With a pre-stream clear the CSI-clear suppression window arms too. Only
// deep-scroll cases: the clear wipes on-screen content a shallow scroll shows.
TEST(ScrollbackRedraw, ViewportStableCsi0jClearOffset50) {
    expectStable(50, "\x1b[H\x1b[0J");
}
TEST(ScrollbackRedraw, ViewportStableCsi0jClearOffset120) {
    expectStable(120, "\x1b[H\x1b[0J");
}

TEST(ScrollbackRedraw, ViewportStableControlOffset24) { expectStable(24, ""); }
