// Feature-conformance test for spec.md — ANTS-1333. Asserts the
// scrollback hyperlink deque stays length-locked to the scrollback
// row deque through TerminalGrid::resize() width-change reflow.
//
// Exit 0 = all invariants hold. Non-zero = regression.

#include "terminalgrid.h"
#include "vtparser.h"

#include <clocale>
#include <cstdio>
#include <gtest/gtest.h>
#include <string>

namespace {

constexpr int kRows = 24;
constexpr int kCols = 80;

struct Harness {
    TerminalGrid grid{kRows, kCols};
    VtParser parser{[this](const VtAction &a) { grid.processAction(a); }};
    void feed(const std::string &s) {
        parser.feed(s.data(), static_cast<int>(s.size()));
    }
};

std::string cup(int row, int col) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "\033[%d;%dH", row + 1, col + 1);
    return buf;
}

std::string osc8Link(const std::string &url, const std::string &label) {
    return "\033]8;;" + url + "\x07" + label + "\033]8;;\x07";
}

// ANTS-5204 — spans are stored only for lines that have any, so lockstep
// means: no more span lists than lines, and every span starts on the first
// cell of its own link label ("abcdefghij" in every case below).
bool dequesLockstep(const TerminalGrid &g) {
    if (g.scrollbackHyperlinkEntryCount() > g.scrollbackSize()) return false;
    for (int i = 0; i < g.scrollbackSize(); ++i) {
        const auto &cells = g.scrollbackLine(i);
        for (const auto &sp : g.scrollbackHyperlinks(i)) {
            if (sp.startCol < 0 || sp.startCol >= static_cast<int>(cells.size())
                || cells[sp.startCol].codepoint != 'a')
                return false;
        }
    }
    return true;
}

void fail(const char *label, const char *detail){
    std::fprintf(stderr, "FAIL [%s]: %s\n", label, detail);
    ADD_FAILURE() << label << ": " << detail;
}

// Push N rows into scrollback. Each row gets a hyperlink at col 5,
// then we feed kRows LFs so the row scrolls off the top into
// scrollback. LF at the bottom of the scroll region triggers
// scrollUp(1), which pushes screen row 0 (with its committed
// hyperlinks) into m_scrollback + m_scrollbackHyperlinks.
void seedScrollback(Harness &h, int rows) {
    for (int i = 0; i < rows; ++i) {
        // Home + pad to col 5 + drop hyperlink wrapping "abcdefghij".
        h.feed("\033[H");
        h.feed("     ");
        h.feed(osc8Link("https://row" + std::to_string(i) + ".example/",
                        "abcdefghij"));  // 10 chars at cols 5..14
        // kRows LFs drive cursor past the bottom; the kRows-th LF
        // triggers scrollUp(1) pushing the row containing our
        // hyperlink (originally row 0) into scrollback.
        for (int j = 0; j < kRows; ++j) h.feed("\n");
    }
}

}  // namespace

TEST(ScrollbackHyperlinksReflowLockstep, Main) {
    std::setlocale(LC_CTYPE, "");

    // --- INV-1 (baseline) lockstep before any reflow ---
    {
        Harness h;
        seedScrollback(h, 5);
        if (h.grid.scrollbackSize() < 1)
            fail("baseline seed",
                        "scrollback empty after seeding 5 hyperlinks");
        // At least one seeded row must carry a hyperlink so later
        // assertions can distinguish "spans dropped by reflow" from
        // "seed never put spans in scrollback".
        bool anyBaseline = false;
        for (int i = 0; i < h.grid.scrollbackSize(); ++i) {
            if (!h.grid.scrollbackHyperlinks(i).empty()) {
                anyBaseline = true; break;
            }
        }
        if (!anyBaseline)
            fail("baseline span seed",
                        "seedScrollback didn't actually land any "
                        "hyperlinks in scrollback");
        if (!dequesLockstep(h.grid))
            fail("baseline lockstep",
                        "scrollback hyperlinks deque not locked to "
                        "scrollback length");
    }

    // --- INV-2 — in-place narrow (cols 80 → 60, links at 5..14 fit) ---
    {
        Harness h;
        seedScrollback(h, 5);
        const int sbBefore = h.grid.scrollbackSize();
        h.grid.resize(kRows, 60);
        if (!dequesLockstep(h.grid))
            fail("INV-2 narrow lockstep",
                        "deque drift after in-place narrow reflow");
        // Find any scrollback row whose hyperlinks vector is non-empty —
        // proves spans carried through. (Exact row count can differ
        // since some rows may have hit the slow path.)
        bool anySpan = false;
        for (int i = 0; i < h.grid.scrollbackSize(); ++i) {
            if (!h.grid.scrollbackHyperlinks(i).empty()) { anySpan = true; break; }
        }
        if (!anySpan)
            fail("INV-2 span survival",
                        "no scrollback row carries a hyperlink span "
                        "after in-place narrow; INV-2 requires the "
                        "fast-path rows preserve theirs");
        // Sanity: scrollback row count should be in the same ballpark
        // (no doubling or zeroing).
        if (h.grid.scrollbackSize() < sbBefore / 2 ||
            h.grid.scrollbackSize() > sbBefore * 4)
            fail("INV-2 row count",
                        "post-reflow scrollback size wildly different "
                        "— suggests reflow path took an unexpected branch");
    }

    // --- INV-2 — in-place grow (cols 80 → 100) ---
    {
        Harness h;
        seedScrollback(h, 5);
        h.grid.resize(kRows, 100);
        if (!dequesLockstep(h.grid))
            fail("INV-2 grow lockstep",
                        "deque drift after in-place grow reflow");
        bool anySpan = false;
        for (int i = 0; i < h.grid.scrollbackSize(); ++i) {
            if (!h.grid.scrollbackHyperlinks(i).empty()) { anySpan = true; break; }
        }
        if (!anySpan)
            fail("INV-2 grow span survival",
                        "no scrollback row carries a hyperlink span "
                        "after in-place grow");
    }

    // --- INV-3 — slow rewrap path (cols 80 → 10, content doesn't fit) ---
    {
        Harness h;
        seedScrollback(h, 5);
        h.grid.resize(kRows, 10);
        if (!dequesLockstep(h.grid))
            fail("INV-3 slow-path lockstep",
                        "deque drift after slow rewrap reflow");
        // Slow path drops spans (one empty vector per reflowed row).
        for (int i = 0; i < h.grid.scrollbackSize(); ++i)
            EXPECT_TRUE(h.grid.scrollbackHyperlinks(i).empty())
                << "INV-3 slow-path row " << i << " kept a span";
    }

    // --- INV-2 — a span reaching past the new width is clipped ---
    {
        Harness h;
        // The label's tail is blank, so the line still fits 12 columns.
        h.feed("     " + osc8Link("https://clip.example/", "abcde     "));
        for (int j = 0; j < kRows; ++j) h.feed("\n");
        ASSERT_EQ(h.grid.scrollbackHyperlinks(0).size(), 1u);
        h.grid.resize(kRows, 12);
        ASSERT_EQ(h.grid.scrollbackHyperlinks(0).size(), 1u);
        EXPECT_EQ(h.grid.scrollbackHyperlinks(0)[0].endCol, 11);
    }

    // --- INV-5 — a cap trim keeps the surviving spans on their lines ---
    {
        Harness h;
        h.grid.setMaxScrollback(1000);  // the smallest cap
        seedScrollback(h, 1005);
        ASSERT_EQ(h.grid.scrollbackSize(), 1000);
        ASSERT_EQ(h.grid.scrollbackHyperlinks(0).size(), 1u);
        EXPECT_EQ(h.grid.scrollbackHyperlinks(0)[0].uri, "https://row5.example/");
    }

    // --- INV-4 — screen→scrollback overflow push (rows 24 → 12) ---
    {
        Harness h;
        // Drop a hyperlink on the screen so reducing rows must push
        // it through the overflow path.
        h.feed(cup(0, 0));
        h.feed(osc8Link("https://overflow.example/", "abcdefghij"));
        h.feed(cup(kRows - 1, 0));   // so the rows above must be pushed
        const int sbBefore = h.grid.scrollbackSize();
        h.grid.resize(12, kCols);
        if (!dequesLockstep(h.grid))
            fail("INV-4 overflow lockstep",
                        "deque drift after screen→scrollback overflow push");
        ASSERT_GT(h.grid.scrollbackSize(), sbBefore)
            << "INV-4: expected scrollback to grow on rows shrink";
        // A rows-only shrink moves the line whole, span included.
        EXPECT_EQ(h.grid.scrollbackHyperlinks(sbBefore).size(), 1u);
    }

    // --- INV-4 — a re-wrapped screen row reaches scrollback with no span ---
    {
        Harness h;
        h.feed(cup(0, 0) + osc8Link("https://reflow.example/", "abcdefghij"));
        h.feed(cup(kRows - 1, 0) + "x");
        h.grid.resize(12, 70);
        ASSERT_GT(h.grid.scrollbackSize(), 0);
        EXPECT_EQ(h.grid.scrollbackHyperlinkEntryCount(), 0);
    }

    // --- INV-5 (ANTS-2119 M1) — scrollbackPushed() advances when a width
    // reflow pushes overflow lines into scrollback. The header contract sells
    // it as the authoritative "lines ever pushed" count (get_scrollback's
    // since_cursor diff relies on it); only scrollUp used to increment it, so a
    // resize-reflow silently under-counted and since_cursor dropped those
    // lines. ---
    {
        Harness h;   // 24×80
        // One long logical line spanning ~10 screen rows; no scrollUp yet
        // (10 < 24 rows) so the pre-resize push count is a clean baseline.
        h.feed(cup(0, 0));
        h.feed(std::string(kCols * 10, 'x'));
        const uint64_t pushedBefore = h.grid.scrollbackPushed();
        // Narrow to 20 cols: the content rewraps to ~40 rows > 24, so ~16
        // overflow lines are pushed into scrollback via the reflow path.
        h.grid.resize(kRows, 20);
        if (h.grid.scrollbackPushed() <= pushedBefore)
            fail("INV-5 reflow counter",
                        "scrollbackPushed() must advance when a resize reflow "
                        "pushes overflow lines into scrollback (ANTS-2119 M1)");
    }

    // --- INV-6 (ANTS-2119 M1) — pushScrollbackLine() advances the counter.
    // SessionManager restore uses it to repopulate scrollback; without the
    // increment a restored session reports a stale "ever pushed" count. ---
    {
        Harness h;
        const uint64_t before = h.grid.scrollbackPushed();
        h.grid.pushScrollbackLine(TermLine{});
        h.grid.pushScrollbackLine(TermLine{});
        if (h.grid.scrollbackPushed() != before + 2)
            fail("INV-6 pushScrollbackLine counter",
                        "pushScrollbackLine() must advance scrollbackPushed() "
                        "once per pushed line (ANTS-2119 M1)");
    }

    std::printf("scrollback_hyperlinks_reflow_lockstep: "
                "7 invariants held\n");
}
