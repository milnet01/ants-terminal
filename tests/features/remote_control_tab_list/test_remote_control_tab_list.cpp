// Feature-conformance test for tests/features/remote_control_tab_list/spec.md.
//
// Source-grep harness — verifies the `tab-list` verb is registered,
// `MainWindow::tabsAsJson` is wired, and the per-tab JSON shape
// includes the six expected keys. Behavioural drive of `tabsAsJson`
// would require a real MainWindow + tab widget tree; out-of-scope for
// the v1 source-grep tier.
//
// Exit 0 = all 7 invariants hold.

#include <string>


#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"
#ifndef SRC_REMOTECONTROL_H_PATH
#error "SRC_REMOTECONTROL_H_PATH compile definition required"
#endif
#ifndef ANTS_RC_SOURCES
#error "ANTS_RC_SOURCES compile definition required"
#endif
#ifndef SRC_MAINWINDOW_H_PATH
#error "SRC_MAINWINDOW_H_PATH compile definition required"
#endif
#ifndef ANTS_MAINWINDOW_SOURCES
#error "ANTS_MAINWINDOW_SOURCES compile definition required"
#endif

namespace {


bool contains(const std::string &hay, const char *needle) {
    return hay.find(needle) != std::string::npos;
}

int fail(const char *label, const char *why) {
    ADD_FAILURE_AT(__FILE__, __LINE__) << "[" << label << "] " << why;
    return 1;
}

}  // namespace

static int runMain() {
    const std::string rcHdr = ants_test::slurpFile(SRC_REMOTECONTROL_H_PATH);
    const std::string rcSrc = ants_test::slurpRemoteControl();
    const std::string mwHdr = ants_test::slurpFile(SRC_MAINWINDOW_H_PATH);
    const std::string mwSrc = ants_test::slurpMainWindow();

    if (rcHdr.empty()) fail("INV-2", "remotecontrol.h not readable");
    if (rcSrc.empty()) fail("INV-2", "remotecontrol.cpp not readable");
    if (mwHdr.empty()) fail("INV-3", "mainwindow.h not readable");
    if (mwSrc.empty()) fail("INV-3", "mainwindow.cpp not readable");

    // INV-1: dispatch registers tab-list.
    if (!contains(rcSrc, "QLatin1String(\"tab-list\")"))
        fail("INV-1", "dispatch missing tab-list branch");

    // INV-2: cmdTabList declared + defined.
    if (!contains(rcHdr, "cmdTabList"))
        fail("INV-2", "cmdTabList not declared in remotecontrol.h");
    if (!contains(rcSrc, "RemoteControl::cmdTabList"))
        fail("INV-2", "cmdTabList handler body missing");

    // INV-3: tabsAsJson declared + defined.
    if (!contains(mwHdr, "tabsAsJson"))
        fail("INV-3", "tabsAsJson not declared in mainwindow.h");
    if (!contains(mwSrc, "MainWindow::tabsAsJson"))
        fail("INV-3", "tabsAsJson body missing");

    // INV-4..6, INV-8 are read from the two functions themselves.
    const std::string tj = ants_test::slurpFunctionBody(
        ants_test::stripComments(mwSrc), "QJsonArray MainWindow::tabsAsJson(");
    const std::string tlv = ants_test::slurpFunctionBody(
        ants_test::stripComments(rcSrc), "RemoteControl::cmdTabList(");

    // INV-4: per-tab JSON includes the six expected keys.
    const char *expectedKeys[] = {
        "\"index\"",
        "\"title\"",
        "\"cwd\"",
        "\"shell_pid\"",
        "\"claude_running\"",
        "\"color\"",
    };
    for (const char *k : expectedKeys) {
        if (!contains(tj, k))
            fail("INV-4", k);
    }

    // INV-5: claude_running consults ClaudeTabTracker::shellState(pid)
    // and compares against ClaudeState::NotRunning. Match the call
    // shape rather than the exact text, so a future style tweak that
    // splits the comparison across lines doesn't break the invariant.
    if (!contains(tj, "m_claudeTabTracker->shellState"))
        fail("INV-5",
                    "tabsAsJson must consult m_claudeTabTracker->shellState");
    if (!contains(tj, "ClaudeState::NotRunning"))
        fail("INV-5",
                    "tabsAsJson must compare against ClaudeState::NotRunning");

    // INV-8 (ANTS-1865): tabsAsJson also emits the per-tab Claude glyph
    // state so the dot/prompt state is programmatically verifiable.
    if (!contains(tj, "\"claude_state\""))
        fail("INV-8", "tabsAsJson must emit claude_state");
    if (!contains(tj, "\"awaiting_input\""))
        fail("INV-8", "tabsAsJson must emit awaiting_input");
    // ANTS-7840 — both through the resolver that colours the tab.
    if (!contains(tj, "t[\"claude_state\"] = claudestate::stateName(resolved)") ||
        !contains(tj, "claudestate::display(resolved) == claudestate::Display::AwaitingInput"))
        fail("INV-8", "claude_state / awaiting_input must agree with the tab colour");

    // INV-6: response envelope includes both ok:true and tabs.
    if (!contains(tlv, "out[\"tabs\"] = m_main->tabsAsJson()"))
        fail("INV-6",
                    "cmdTabList must return tabs via tabsAsJson()");
    if (!contains(tlv, "out[\"ok\"] = true"))
        fail("INV-6", "cmdTabList must set ok:true");

    // INV-7: tabListForRemote untouched (the existing ls surface).
    // We don't compare line-by-line; we just confirm the function still
    // exists in mainwindow.cpp — the regression we'd want to catch is
    // accidental deletion / merge into tabsAsJson.
    if (!contains(mwSrc, "MainWindow::tabListForRemote"))
        fail("INV-7",
                    "tabListForRemote must remain (additive, not replacing)");

    std::puts("OK remote_control_tab_list: 8/8 invariants");
    return 0;
}

TEST(RemoteControlTabList, Main) {
    ASSERT_EQ(0, runMain());
}
