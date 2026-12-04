// Remote-control `select-window` — source-grep regression test.
// See spec.md.

#include <cstdio>
#include <regex>
#include <string>


#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"
#ifndef ANTS_RC_SOURCES
#error "ANTS_RC_SOURCES compile definition required"
#endif
#ifndef SRC_MAINWINDOW_H_PATH
#error "SRC_MAINWINDOW_H_PATH compile definition required"
#endif
#ifndef ANTS_MAINWINDOW_SOURCES
#error "ANTS_MAINWINDOW_SOURCES compile definition required"
#endif


static int runMain() {
    const std::string rc  = ants_test::slurpRemoteControl();
    const std::string mwh = ants_test::slurpFile(SRC_MAINWINDOW_H_PATH);
    const std::string mwc = ants_test::slurpMainWindow();

    int failures = 0;
    auto fail = [&](const char *msg) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        ++failures;
    };

    // INV-1: dispatch routes "select-window" to cmdSelectWindow.
    std::regex routeSel(
        R"(cmd\s*==\s*QLatin1String\s*\(\s*"select-window"\s*\)[\s\S]{0,200}?cmdSelectWindow)");
    if (!std::regex_search(rc, routeSel)) {
        fail("INV-1: dispatch must route \"select-window\" to cmdSelectWindow");
    }

    // INV-2 + INV-3: cmdSelectWindow validates tab via isDouble and rejects missing.
    size_t swPos = rc.find("RemoteControl::cmdSelectWindow");
    if (swPos == std::string::npos) {
        fail("INV-2a: RemoteControl::cmdSelectWindow definition missing");
    } else {
        std::string body = ants_test::slurpFunctionBody(
            rc, "RemoteControl::cmdSelectWindow");
        if (body.find("isDouble()") == std::string::npos) {
            fail("INV-3: cmdSelectWindow must validate `tab` via isDouble() — "
                 "toInt()-based check silently accepts string-typed input as tab 0");
        }
        if (body.find("missing or non-integer") == std::string::npos) {
            fail("INV-2b: cmdSelectWindow must emit a 'missing or non-integer \"tab\"' "
                 "error when tab is absent — no implicit default-to-active, caller "
                 "always spells out which tab they mean");
        }
        if (body.find("selectTabForRemote") == std::string::npos) {
            fail("INV-2c: cmdSelectWindow must delegate to MainWindow::selectTabForRemote");
        }
    }

    // INV-4: selectTabForRemote(int) public, non-const, returns bool.
    std::regex sig(R"(bool\s+selectTabForRemote\s*\(\s*int\s+\w+\s*\)\s*;)");
    if (!std::regex_search(mwh, sig)) {
        fail("INV-4: MainWindow::selectTabForRemote(int) declaration missing "
             "from mainwindow.h — must return bool (false on out-of-range), non-const");
    }

    // INV-5 + INV-6: implementation calls setFocus + bounds-checks via count().
    size_t impl = mwc.find("MainWindow::selectTabForRemote");
    if (impl == std::string::npos) {
        fail("INV-5a: MainWindow::selectTabForRemote definition missing");
    } else {
        std::string body = ants_test::slurpFunctionBody(
            mwc, "MainWindow::selectTabForRemote");
        if (body.find("setFocus(") == std::string::npos) {
            fail("INV-5b: selectTabForRemote must call setFocus on the new active "
                 "terminal — without it, follow-up send-text calls hit a stale "
                 "focus owner (menubar, dialog button, search bar)");
        }
        if (body.find("count()") == std::string::npos) {
            fail("INV-6: selectTabForRemote must bounds-check against m_tabWidget->count() "
                 "and return false on out-of-range — dispatch layer renders that as "
                 "the no-tab-at-index error envelope");
        }
    }

    if (failures > 0) {
        std::fprintf(stderr, "\n%d invariant(s) failed — see spec.md for context\n", failures);
        return 1;
    }
    std::printf("OK: remote-control `select-window` invariants present\n");
    return 0;
}

TEST(RemoteControlSelectWindow, Main) {
    ASSERT_EQ(0, runMain());
}
