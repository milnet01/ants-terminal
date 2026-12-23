// Feature-conformance test for spec.md — asserts that a main-screen
// CSI 2J + repaint does not grow scrollback by more than rows + slack.
//
// Links against ants_vt_lib (terminalgrid + vtparser) — white-box test
// in the sense that it builds against the same source objects the
// application does, but exercises them only through public API.
//
// ANTS-1217 Phase 2: migrated to GoogleTest TEST() blocks under Suite
// ScrollbackRedraw.

#include "terminalgrid.h"
#include "vtparser.h"

#include <gtest/gtest.h>
#include <cstdio>
#include <string>

namespace {

// Phase count of lines printed before/after CSI 2J. Must be > rows so
// the screen fills and scrollback actually grows during phase 1 — if
// L1 <= rows, nothing ever pushes to scrollback and the invariant
// would pass trivially.
constexpr int kRows = 24;
constexpr int kCols = 80;
constexpr int kLinesPerPhase = 100;   // L1 = L2 = 100, both > kRows.

int runScenario(const char *scenarioName, const char *clearSeq, bool repaintIdenticalContent) {
    TerminalGrid grid(kRows, kCols);
    grid.setCsiClearRedrawWindowMsForTest(3600000);  // no load stall closes it
    VtParser parser([&grid](const VtAction &a) { grid.processAction(a); });

    auto feed = [&](const std::string &s) {
        parser.feed(s.data(), static_cast<int>(s.size()));
    };

    // Phase 1 — initial paint. Fills screen and pushes (L1 - rows) lines
    // into scrollback via the usual newLine → scrollUp path.
    for (int i = 0; i < kLinesPerPhase; ++i) {
        feed("phase1 line " + std::to_string(i) + "\r\n");
    }
    const int sbAfterPhase1 = grid.scrollbackSize();

    // Phase 2 — simulate a TUI repaint. `clearSeq` is the erase-and-home
    // sequence under test — the canonical pattern is `CSI 2J; CSI H`, but
    // some TUIs use equivalent-effect variants like `CSI H; CSI 0J` which
    // produces the same post-state and therefore must suppress the same way.
    // Without the suppression window, each newline during this phase pushes
    // a line to scrollback, doubling it.
    feed(clearSeq);
    for (int i = 0; i < kLinesPerPhase; ++i) {
        if (repaintIdenticalContent)
            feed("phase1 line " + std::to_string(i) + "\r\n");  // same as phase 1
        else
            feed("phase2 line " + std::to_string(i) + "\r\n");  // diverged content
    }
    const int sbAfterPhase2 = grid.scrollbackSize();

    const int growth = sbAfterPhase2 - sbAfterPhase1;
    const int threshold = kRows + 10;   // see spec.md §Invariant

    std::fprintf(stderr,
                 "[%s] scrollback: phase1=%d  phase2=%d  growth=%d  threshold=%d  %s\n",
                 scenarioName, sbAfterPhase1, sbAfterPhase2, growth, threshold,
                 (growth <= threshold ? "PASS" : "FAIL"));

    if (growth > threshold) {
        std::fprintf(stderr,
                     "  FAIL: main-screen CSI 2J repaint was NOT suppressed — "
                     "scrollback grew by %d lines across the repaint burst, "
                     "indicating each newline during the repaint pushed to "
                     "scrollback. See spec.md §Contract.\n",
                     growth);
        return 1;
    }
    return 0;
}

}  // namespace

// Stronger Ink-overflow-repaint scenario: emits the exact byte-sequence the
// ink/ansi-escapes `clearTerminal` constant produces when Ink's
// renderInteractiveFrame decides a frame is overflowing
// (ink/build/ink.js:705 shouldClearTerminal=true):
//
//   CSI 2J   CSI 3J   CSI H   <fullStaticOutput + output>
//
// Two invariants this scenario pins down, beyond the existing
// "scrollback must not grow by L2 lines":
//   (a) Pre-existing scrollback from phase 1 must NOT be wiped — the
//       CSI 3J in this pattern is Ink's frame-reset marker, NOT the user
//       asking to delete their conversation history.
//   (b) The subsequent replay (phase 2 content) must not duplicate into
//       scrollback even though the mode-3 clear historically bypassed the
//       suppression window.
static int runInkOverflowScenario() {
    TerminalGrid grid(kRows, kCols);
    grid.setCsiClearRedrawWindowMsForTest(3600000);  // no load stall closes it
    VtParser parser([&grid](const VtAction &a) { grid.processAction(a); });

    auto feed = [&](const std::string &s) {
        parser.feed(s.data(), static_cast<int>(s.size()));
    };

    // Phase 1 — natural streaming output. Produces kLinesPerPhase - kRows
    // lines of scrollback the user expects to be able to scroll up to read.
    for (int i = 0; i < kLinesPerPhase; ++i) {
        feed("transcript line " + std::to_string(i) + "\r\n");
    }
    const int sbAfterPhase1 = grid.scrollbackSize();

    // Phase 2 — Ink's overflow-repaint: CSI 2J CSI 3J CSI H + full replay.
    // This is the exact byte-burst ink/ansi-escapes clearTerminal emits.
    feed("\x1b[2J\x1b[3J\x1b[H");
    for (int i = 0; i < kLinesPerPhase; ++i) {
        feed("transcript line " + std::to_string(i) + "\r\n");
    }
    const int sbAfterPhase2 = grid.scrollbackSize();

    const int growth = sbAfterPhase2 - sbAfterPhase1;
    const int threshold = kRows + 10;

    int failures = 0;

    // Invariant (a): scrollback must not have been wiped.
    if (sbAfterPhase2 < sbAfterPhase1 - kRows) {
        std::fprintf(stderr,
                     "[ink-overflow-repaint] FAIL: scrollback was wiped — "
                     "phase1=%d phase2=%d (Ink CSI 3J was treated as "
                     "user clear-scrollback instead of frame-reset).\n",
                     sbAfterPhase1, sbAfterPhase2);
        ADD_FAILURE();
        ++failures;
    }
    // Invariant (b): no duplication — growth stays bounded.
    if (growth > threshold) {
        std::fprintf(stderr,
                     "[ink-overflow-repaint] FAIL: scrollback grew by %d "
                     "lines across the Ink repaint (threshold %d) — the "
                     "replay duplicated into scrollback.\n",
                     growth, threshold);
        ADD_FAILURE();
        ++failures;
    }
    if (failures == 0) {
        std::fprintf(stderr,
                     "[ink-overflow-repaint] phase1=%d phase2=%d growth=%d "
                     "threshold=%d PASS\n",
                     sbAfterPhase1, sbAfterPhase2, growth, threshold);
    }
    return failures;
}

// The `clear` command on xterm-256color (via ncurses with E3 capability)
// emits `\E[H\E[2J\E[3J` — same 2J/3J pair as Ink's overflow-repaint but
// with `\E[H` emitted FIRST. Disambiguator: at the time 3J arrives, the
// cursor is at (0,0) for `clear` (H ran first), but is at its pre-clear
// position for Ink (H comes after 3J). This scenario pins that `clear`
// wipes scrollback as the user expects, even though the byte-level
// 2J/3J pair within the Ink-window is otherwise identical.
static int runUserClearScenario() {
    TerminalGrid grid(kRows, kCols);
    grid.setCsiClearRedrawWindowMsForTest(3600000);  // no load stall closes it
    VtParser parser([&grid](const VtAction &a) { grid.processAction(a); });

    auto feed = [&](const std::string &s) {
        parser.feed(s.data(), static_cast<int>(s.size()));
    };

    for (int i = 0; i < kLinesPerPhase; ++i) {
        feed("pre-clear line " + std::to_string(i) + "\r\n");
    }
    const int sbBefore = grid.scrollbackSize();
    if (sbBefore == 0) {
        std::fprintf(stderr, "[user-clear] FAIL: setup didn't populate scrollback\n");
        return 1;
    }

    // Exact bytes `clear` emits on TERM=xterm-256color (verified via
    // `clear | od -c`): cursor-home, erase-display, clear-scrollback.
    feed("\x1b[H\x1b[2J\x1b[3J");
    const int sbAfter = grid.scrollbackSize();

    if (sbAfter != 0) {
        std::fprintf(stderr,
                     "[user-clear] FAIL: scrollback=%d after `clear` "
                     "(\\E[H\\E[2J\\E[3J) — user-initiated clear was "
                     "misclassified as Ink-overflow-repaint.\n",
                     sbAfter);
        return 1;
    }
    // ANTS-8048 — `clear && make`: what follows is kept from its first line.
    for (int i = 0; i < kLinesPerPhase; ++i) feed("post-clear line " + std::to_string(i) + "\r\n");
    const int kept = grid.scrollbackSize();
    if (kept != kLinesPerPhase - kRows + 1) {
        std::fprintf(stderr, "[user-clear] FAIL: %d of %d scrolled lines kept after `clear`\n",
                     kept, kLinesPerPhase - kRows + 1);
        return 1;
    }
    std::fprintf(stderr, "[user-clear] sb=%d → 0  PASS\n", sbBefore);
    return 0;
}

// Standalone CSI 3J (no recent CSI 2J) must still clear scrollback — this
// is the explicit user-initiated "clear scrollback" semantics. Regression
// guard for the Ink-overflow fix: make sure we didn't break the legitimate
// meaning of mode 3.
static int runStandaloneMode3Scenario() {
    TerminalGrid grid(kRows, kCols);
    grid.setCsiClearRedrawWindowMsForTest(3600000);  // no load stall closes it
    VtParser parser([&grid](const VtAction &a) { grid.processAction(a); });

    auto feed = [&](const std::string &s) {
        parser.feed(s.data(), static_cast<int>(s.size()));
    };

    for (int i = 0; i < kLinesPerPhase; ++i) {
        feed("pre-clear line " + std::to_string(i) + "\r\n");
    }
    const int sbBefore = grid.scrollbackSize();
    if (sbBefore == 0) {
        std::fprintf(stderr, "[standalone-3J] FAIL: setup didn't populate scrollback\n");
        return 1;
    }

    // Standalone CSI 3J — no preceding CSI 2J. User-initiated clear.
    feed("\x1b[3J");
    const int sbAfter = grid.scrollbackSize();

    if (sbAfter != 0) {
        std::fprintf(stderr,
                     "[standalone-3J] FAIL: scrollback=%d after standalone "
                     "CSI 3J — user's clear-scrollback request was ignored.\n",
                     sbAfter);
        return 1;
    }
    std::fprintf(stderr, "[standalone-3J] sb=%d → 0  PASS\n", sbBefore);
    return 0;
}

// Canonical + equivalent-effect variants. Claude Code uses CSI 2J + CSI H;
// some TUIs use CSI H + CSI 0J (same post-state). CSI 1J from bottom-right
// produces the same post-state — guarded for correctness even though no
// real TUI emits that pattern.
TEST(ScrollbackRedraw, IdenticalRepaint2J) {
    EXPECT_EQ(0, runScenario("identical-repaint-2J", "\x1b[2J\x1b[H", /*repaintIdenticalContent=*/true));
}
TEST(ScrollbackRedraw, DivergedRepaint2J) {
    EXPECT_EQ(0, runScenario("diverged-repaint-2J", "\x1b[2J\x1b[H", /*repaintIdenticalContent=*/false));
}
TEST(ScrollbackRedraw, IdenticalRepaint0J) {
    EXPECT_EQ(0, runScenario("identical-repaint-0J", "\x1b[H\x1b[0J", /*repaintIdenticalContent=*/true));
}
TEST(ScrollbackRedraw, IdenticalRepaint1J) {
    EXPECT_EQ(0, runScenario("identical-repaint-1J", "\x1b[24;80H\x1b[1J\x1b[H", /*repaintIdenticalContent=*/true));
}
TEST(ScrollbackRedraw, InkOverflowRepaint) {
    EXPECT_EQ(0, runInkOverflowScenario());
}
TEST(ScrollbackRedraw, StandaloneMode3J) {
    EXPECT_EQ(0, runStandaloneMode3Scenario());
}
TEST(ScrollbackRedraw, UserClear) {
    EXPECT_EQ(0, runUserClearScenario());
}
