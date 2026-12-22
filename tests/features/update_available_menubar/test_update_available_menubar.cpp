// Feature-conformance test for tests/features/update_available_menubar/spec.md.
//
// Locks ANTS-1124 — the update-available indicator moves from the
// status bar to a top-level menu-bar QAction added after the Help
// menu. Source-grep only (the change is a wiring swap with no
// new behaviour).
//
// Exit 0 = all invariants hold.

#include <cstdio>
#include <regex>
#include <string>
#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"

namespace {


bool contains(const std::string &hay, const std::string &needle) {
    return hay.find(needle) != std::string::npos;
}

void fail(const char *label, const char *why) {
    ADD_FAILURE_AT(__FILE__, __LINE__) << "[" << label << "] " << why;
}

}  // namespace

TEST(UpdateAvailableMenubar, Main) {
    const std::string header = ants_test::slurpFile(MAINWINDOW_H);
    const std::string source = ants_test::slurpMainWindow();
    if (header.empty()) fail("setup", "mainwindow.h not readable");
    if (source.empty()) fail("setup", "mainwindow.cpp not readable");

    // INV-1: the QLabel member is gone from the header.
    if (contains(header, "QLabel *m_updateAvailableLabel"))
        fail("INV-1",
            "stale QLabel *m_updateAvailableLabel still declared in mainwindow.h");

    // INV-2: the QAction member is declared.
    if (!contains(header, "QAction *m_updateAvailableAction"))
        fail("INV-2",
            "QAction *m_updateAvailableAction not declared in mainwindow.h");

    // INV-3: no `m_updateAvailableLabel` identifier survives anywhere
    // in mainwindow.cpp. Broader than INV-1 — catches stray ->show()
    // / ->setText() calls that could outlive a partial rename.
    if (contains(source, "m_updateAvailableLabel"))
        fail("INV-3",
            "stale m_updateAvailableLabel reference survives in mainwindow.cpp");

    // INV-4: action is added to the menu bar via add/insert. We accept
    // either form, with the action inside that same call's arguments.
    const std::string code = ants_test::stripComments(source);
    if (!std::regex_search(code, std::regex(
            R"(m_menuBar->(addAction|insertAction)\([^;]*m_updateAvailableAction\b)")))
        fail("INV-4",
            "m_updateAvailableAction not added/inserted on m_menuBar");

    // INV-5 / INV-6: visibility toggles on the action, in the update check.
    const std::string check = ants_test::slurpFunctionBody(
        code, "void MainWindow::checkForUpdates(");
    if (!contains(check,
            "m_updateAvailableAction->setVisible(true)"))
        fail("INV-5",
            "m_updateAvailableAction->setVisible(true) missing");
    if (!contains(check,
            "m_updateAvailableAction->setVisible(false)"))
        fail("INV-6",
            "m_updateAvailableAction->setVisible(false) missing");

    // INV-7: triggered signal is connected. We collapse whitespace
    // so a clang-format line wrap between the args doesn't break
    // the literal grep — see F4 cold-eyes review note.
    {
        std::string compact = source;
        for (auto &c : compact) if (c == '\n' || c == '\t') c = ' ';
        // Collapse runs of spaces so "connect(\n    m_..." normalises
        // to "connect( m_...".
        std::string out;
        out.reserve(compact.size());
        bool prevSpace = false;
        for (char c : compact) {
            if (c == ' ') {
                if (!prevSpace) out += c;
                prevSpace = true;
            } else {
                out += c;
                prevSpace = false;
            }
        }
        if (!contains(out, "connect(m_updateAvailableAction") ||
            !contains(out, "&QAction::triggered"))
            fail("INV-7",
                "QAction::triggered not connected on m_updateAvailableAction");
    }

    // INV-8: action starts hidden (avoids a flash of blank "Update
    // available" text on every startup until the 5-s probe settles). Read
    // from the construction step: the update check hides it too.
    if (!contains(ants_test::slurpFunctionBody(
                      code, "void MainWindow::setupStatusBarChrome("),
            "m_updateAvailableAction->setVisible(false)"))
        fail("INV-8",
            "m_updateAvailableAction does not start hidden");

    std::fprintf(stderr,
        "OK — update-available menubar migration INVs hold.\n");
    return;
}

