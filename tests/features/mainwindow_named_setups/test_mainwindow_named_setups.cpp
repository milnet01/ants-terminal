// ANTS-7409 — the main window's setup, focus and event-filter code is split
// by what it does. Contract: spec.md beside this file.

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"

#include <string>

namespace {

const std::string &mw() {
    static const std::string src = ants_test::stripComments(ants_test::slurpMainWindow());
    return src;
}

std::string body(const char *signature) {
    return ants_test::slurpFunctionBody(mw(), signature);
}

bool has(const std::string &hay, const char *needle) {
    return hay.find(needle) != std::string::npos;
}

}  // namespace

// INV-1
TEST(MainwindowNamedSetups, ClaudeSetupHasItsOwnName) {
    const std::string claude = body("void MainWindow::setupClaudeServices() {");
    ASSERT_FALSE(claude.empty()) << "setupClaudeServices not found";
    EXPECT_TRUE(has(claude, "m_claudeIntegration = new ClaudeIntegration("));
    EXPECT_TRUE(has(claude, "setupClaudeMcpProviders();"));
    const std::string chrome = body("void MainWindow::setupStatusBarChrome() {");
    ASSERT_FALSE(chrome.empty());
    EXPECT_FALSE(has(chrome, "new ClaudeIntegration(")) << "the chrome setup builds Claude again";
    EXPECT_FALSE(has(chrome, "setupClaudeMcpProviders();"));
    const std::string ctor = body("MainWindow::MainWindow(bool quakeMode");
    const auto c = ctor.find("setupClaudeServices();");
    const auto s = ctor.find("setupStatusBarChrome();");
    ASSERT_NE(c, std::string::npos);
    ASSERT_NE(s, std::string::npos);
    EXPECT_LT(c, s);
}

// INV-2
TEST(MainwindowNamedSetups, FocusRedirectIsNamedWithSharedChecks) {
    const std::string ctor = body("MainWindow::MainWindow(bool quakeMode");
    EXPECT_TRUE(has(ctor, "redirectChromeFocus(now)"));
    EXPECT_FALSE(has(ctor, "QApplication::activePopupWidget()"))
        << "the redirect's checks are back inline in the constructor";
    const std::string redirect = body("void MainWindow::redirectChromeFocus(");
    ASSERT_FALSE(redirect.empty()) << "redirectChromeFocus not found";
    const auto shot = redirect.find("QTimer::singleShot");
    ASSERT_NE(shot, std::string::npos);
    const std::string queued = redirect.substr(0, shot), fired = redirect.substr(shot);
    for (const std::string *part : {&queued, &fired}) {
        EXPECT_TRUE(has(*part, "dialogfocus::menuEngaged()"));
        EXPECT_TRUE(has(*part, "dialogfocus::visibleDialogBesides("));
    }
    EXPECT_FALSE(has(mw(), "widgetAt(QCursor::pos())")) << "a menu-under-cursor walk is copied again";
}

// INV-3
TEST(MainwindowNamedSetups, EventFilterDoesItsWork) {
    const std::string filter = body("bool MainWindow::eventFilter(");
    ASSERT_FALSE(filter.empty());
    EXPECT_TRUE(has(filter, "traceFilteredEvent(watched, event);"));
    EXPECT_TRUE(has(filter, "swallowIntraMenuMotion(watched, event)"));
    EXPECT_FALSE(has(filter, "ANTS_LOG(")) << "tracing is back inline";
}

// INV-4
TEST(MainwindowNamedSetups, SnippetIndexSaysSo) {
    EXPECT_TRUE(has(mw(), "auto selectedSnippetIndex = [table]()"));
    EXPECT_FALSE(has(mw(), "selectedSnippet()"));
}
