// Focus-redirect menu/popup guard — source-grep regression test.
// See spec.md for the full contract.
//
// Why source-grep: the behavior is driven by a QApplication::focusChanged
// handler that cannot be exercised headlessly without a full QWidget event
// loop + simulated cursor positions. The invariants the spec cares about
// are "this early-return guard MUST exist", which a regex check on
// mainwindow.cpp and dialogfocus.h locks in cheaply.

#include <cstdio>
#include <regex>
#include <string>
#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"

#ifndef ANTS_MAINWINDOW_SOURCES
#error "ANTS_MAINWINDOW_SOURCES compile definition required"
#endif
#ifndef DIALOGFOCUS_H
#error "DIALOGFOCUS_H compile definition required"
#endif


// Balanced-brace scanner — see command_mark_gutter/test_command_mark_gutter.cpp
// for the rationale. std::regex's backtracking executor blows the stack on
// mainwindow.cpp (~4000+ lines), so we don't use multiline regex to extract
// function bodies. Linear scan, constant stack.
static std::string extractBlockAfter(const std::string &src, const std::string &needle) {
    auto needlePos = src.find(needle);
    if (needlePos == std::string::npos) return {};
    auto bracePos = src.find('{', needlePos);
    if (bracePos == std::string::npos) return {};
    int depth = 1;
    size_t i = bracePos + 1;
    for (; i < src.size() && depth > 0; ++i) {
        char c = src[i];
        if (c == '{') ++depth;
        else if (c == '}') --depth;
    }
    if (depth != 0) return {};
    return src.substr(bracePos, i - bracePos);
}

TEST(FocusRedirectMenuGuard, Main) {
    const std::string mw = ants_test::stripComments(ants_test::slurpMainWindow());
    int failures = 0;
    auto fail = [&](const char *msg) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        ++failures;
    };

    // ANTS-7409 — the constructor hands focusChanged to redirectChromeFocus,
    // which asks two dialogfocus.h helpers at queue time and again inside
    // its QTimer::singleShot fire path.
    const std::string ctor = extractBlockAfter(mw, "MainWindow::MainWindow(bool quakeMode");
    if (ctor.find("&QApplication::focusChanged") == std::string::npos ||
        ctor.find("redirectChromeFocus(now)") == std::string::npos)
        fail("the constructor no longer connects focusChanged to redirectChromeFocus");
    const std::string outerBlock = extractBlockAfter(
        mw, "void MainWindow::redirectChromeFocus(QWidget *now)");
    if (outerBlock.empty()) {
        fail("mainwindow.cpp missing redirectChromeFocus — the redirect handler "
             "has been removed or renamed; adjust this test if the refactor was intentional");
        if (failures) { FAIL(); } else { return; }
    }
    auto singleShotPos = outerBlock.find("QTimer::singleShot");
    if (singleShotPos == std::string::npos) {
        fail("redirectChromeFocus missing QTimer::singleShot fire-time block");
        if (failures) { FAIL(); } else { return; }
    }
    const std::string queueTimePart = outerBlock.substr(0, singleShotPos);
    const std::string fireTimePart  = outerBlock.substr(singleShotPos);

    const std::string hdr = ants_test::slurpFile(DIALOGFOCUS_H);
    const std::string menuEngaged = extractBlockAfter(hdr, "inline bool menuEngaged()");
    const std::string dialogWalk = extractBlockAfter(hdr, "inline bool visibleDialogBesides(");

    // INV-1 + INV-2: menuEngaged() checks the open popup and the QMenu /
    // QMenuBar ancestor under the cursor; the queue-time part calls it.
    if (menuEngaged.find("QApplication::activePopupWidget()") == std::string::npos)
        fail("INV-1: menuEngaged() must return true while a popup is open — removing this "
             "re-opens the menubar hover-flash reported 2026-04-19");
    std::regex menuHoverGuard(
        R"(widgetAt\s*\(\s*QCursor::pos\s*\(\s*\)\s*\)[\s\S]{0,400}?inherits\s*\(\s*\"QMenu(Bar)?\")");
    if (!std::regex_search(menuEngaged, menuHoverGuard))
        fail("INV-2: menuEngaged() must return true when the widget under "
             "QCursor::pos() has a QMenu/QMenuBar ancestor");
    if (queueTimePart.find("dialogfocus::menuEngaged()") == std::string::npos)
        fail("INV-1/INV-2: the queue-time redirect must early-return on menuEngaged()");

    // INV-3 + INV-4: the same check again at fire time.
    if (fireTimePart.find("dialogfocus::menuEngaged()") == std::string::npos)
        fail("INV-3/INV-4: the fire-time QTimer::singleShot block must re-check "
             "menuEngaged() — a menu may open between queue and fire");

    // INV-6: the visible-dialog walk, asked at queue time (and at fire time,
    // INV-5).
    std::regex visibleDialogWalk(
        R"(topLevelWidgets\s*\(\s*\)[\s\S]{0,400}?isVisible[\s\S]{0,400}?inherits\s*\(\s*\"QDialog\")");
    if (!std::regex_search(dialogWalk, visibleDialogWalk))
        fail("INV-6: visibleDialogBesides() must walk topLevelWidgets() for a visible QDialog");
    if (queueTimePart.find("dialogfocus::visibleDialogBesides(") == std::string::npos)
        fail("INV-6: the queue-time redirect must early-return on a visible dialog — "
             "without this, the paste-confirmation dialog's Paste button swallows "
             "mouse clicks (2026-04-19)");
    if (fireTimePart.find("dialogfocus::visibleDialogBesides(") == std::string::npos)
        fail("INV-5: the fire-time block must re-check for a visible dialog");

    // INV-5 — existing guards preserved. Each of these has its own reason-
    // in-comments history; if someone deletes them, the audit/test layer
    // must alert.
    if (outerBlock.find("QApplication::activeModalWidget()") == std::string::npos)
        fail("INV-5: activeModalWidget guard removed — modal-dialog focus will be hijacked");
    if (outerBlock.find("qobject_cast<QAbstractButton") == std::string::npos)
        fail("INV-5: QAbstractButton guard removed — re-opens the 2026-04-18 "
             "Review-Changes click-swallow regression");
    if (outerBlock.find("QApplication::mouseButtons()") == std::string::npos)
        fail("INV-5: mouseButtons-down guard removed — re-opens button-click race");
    if (outerBlock.find("inherits(\"QDialog\")") == std::string::npos)
        fail("INV-5: parent-chain QDialog skip removed — dialog internal focus will be hijacked");
    if (outerBlock.find("CommandPalette") == std::string::npos)
        fail("INV-5: parent-chain CommandPalette skip removed");
    if (outerBlock.find("inherits(\"QMenu\")") == std::string::npos ||
        outerBlock.find("inherits(\"QMenuBar\")") == std::string::npos)
        fail("INV-5: parent-chain QMenu/QMenuBar skip removed");
    for (const char *input : {"QLineEdit", "QTextEdit", "QPlainTextEdit"}) {
        if (outerBlock.find(std::string("qobject_cast<") + input + " *>(w)") ==
                std::string::npos) {
            std::fprintf(stderr, "  missing: %s\n", input);
            fail("INV-5: parent-chain text-input skip removed");
        }
    }

    if (failures > 0) {
        std::fprintf(stderr, "\n%d invariant(s) failed — see spec.md for context\n", failures);
        FAIL();
    }
    std::printf("OK: all focus-redirect menu/popup guards present\n");
    return;
}

