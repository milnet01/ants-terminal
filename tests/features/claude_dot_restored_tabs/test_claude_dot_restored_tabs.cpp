// Feature-conformance test for spec.md — pins the ANTS-1375 fix.
// Source-grep only: behavioural exercise of restoreSessions requires
// a full MainWindow + session-persistence fixture, which is heavier
// than the test_core bundle can carry. The grep here catches a
// regression that re-introduces the missing shell tracking.

#include "../../_support/expect.h"
#include "../../_support/srcgrep.h"

#include <string>

#include <gtest/gtest.h>

#ifndef ANTS_MAINWINDOW_SOURCES
#error "ANTS_MAINWINDOW_SOURCES compile definition required"
#endif

ANTS_TEST_SCOPE();

namespace {

void testWiring() {
    const std::string mwc = ants_test::slurpMainWindow();
    const std::string body =
        ants_test::slurpFunctionBody(mwc, "void MainWindow::wakeRestoredTab(");
    expect(!body.empty(),
           "anchor: MainWindow::wakeRestoredTab body slurped");
    if (body.empty()) return;

    // WI-1 — wakeRestoredTab (ANTS-5225: where restoreSessions hands each
    // restored tab) calls trackTerminalShell after the tab's shell starts.
    // Without this, ClaudeTabTracker::m_shells is missing the
    // restored shell PIDs and shellState() returns NotRunning →
    // no per-tab Claude dot.
    const size_t started = body.find("startShell(");
    const size_t tracked = body.find("trackTerminalShell(");
    expect(tracked != std::string::npos && started != std::string::npos
               && tracked > started,
           "WI-1 wakeRestoredTab calls trackTerminalShell after startShell");
    // trackTerminalShell is what reaches the tab tracker.
    expect(ants_test::slurpFunctionBody(mwc, "void MainWindow::trackTerminalShell(")
                   .find("m_claudeTabTracker->trackShell(") != std::string::npos,
           "WI-1 trackTerminalShell calls ClaudeTabTracker::trackShell");

    // WI-2 — the body still starts shells.
    expect(body.find("startShell(") != std::string::npos,
           "WI-2 wakeRestoredTab still calls startShell");

    // WI-3 (ANTS-5733) — once the shells run, the focused tab's shell
    // PID reaches ClaudeIntegration. The tab is made current before its
    // shell starts, so the tab-switch handler saw PID 0 and stopped the
    // poll; without this the context gauge never appeared after a
    // relaunch until the user switched tabs. Since ANTS-7934 the wake
    // reruns the tab-switch refresh, which sets the PID.
    const size_t start = body.find("startShell(");
    const size_t wire = body.find("refreshStatusBarForActiveTab(");
    expect(wire != std::string::npos && start != std::string::npos
               && wire > start,
           "WI-3 wakeRestoredTab refreshes the status bar after startShell");
    expect(ants_test::slurpFunctionBody(mwc, "void MainWindow::refreshStatusBarForActiveTab(")
                   .find("setShellPid(t->shellPid())") != std::string::npos,
           "WI-3 the status-bar refresh gives ClaudeIntegration the shell PID");
}

int runMain() {
    expect_reset();
    testWiring();
    return expect_finish();
}

}  // namespace

TEST(ClaudeDotRestoredTabs, Main) { ASSERT_EQ(0, runMain()); }
