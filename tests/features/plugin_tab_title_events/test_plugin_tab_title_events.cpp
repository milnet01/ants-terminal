// Plugins hear title changes, new tabs and closed tabs — see spec.md.
// ANTS-4272. Source-scrape of the MainWindow sources.

#include <string>

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"
#include "../../_support/testfiles.h"

namespace {

std::string body(const char *signature) {
    return ants_test::slurpFunctionBody(ants_test::slurpMainWindow(),
                                        signature);
}

}  // namespace

// INV-1
TEST(PluginTabTitleEvents, TitleChangeFires) {
    const std::string b = body("void MainWindow::connectTerminal(");
    ASSERT_FALSE(b.empty()) << "connectTerminal not found";
    const std::string handler = ants_test::slurpFunctionBody(
        ants_test::stripComments(b), "&TerminalWidget::titleChanged");
    const std::size_t fire =
        handler.find("fireEvent(PluginEvent::TitleChanged, title)");
    ASSERT_NE(fire, std::string::npos)
        << "the titleChanged handler no longer tells the plugins";
    // At the lambda's own depth: inside no branch, the pinned-label one
    // included.
    int depth = 0;
    for (std::size_t i = 0; i < fire; ++i)
        depth += handler[i] == '{' ? 1 : handler[i] == '}' ? -1 : 0;
    EXPECT_EQ(depth, 1) << "a pinned tab's title change no longer reaches the plugins";
}

// INV-2
TEST(PluginTabTitleEvents, NewTabsAndPanesFireCreated) {
    for (const char *sig : {"TerminalWidget *MainWindow::openShellTab(",
                            "void MainWindow::splitCurrentPane(",
                            "void MainWindow::restoreSessions("}) {
        const std::string b = body(sig);
        ASSERT_FALSE(b.empty()) << sig << " not found";
        EXPECT_TRUE(ants_test::contains(b, "firePluginTabEvent(true,")) << sig;
    }
    for (const char *sig : {"void MainWindow::newTab()",
                            "int MainWindow::newTabForRemote("}) {
        EXPECT_TRUE(ants_test::contains(body(sig), "openShellTab(")) << sig;
    }
    // A restored tab's index is read after the default tab is removed.
    const std::string r = body("void MainWindow::restoreSessions(");
    const std::size_t removed = r.find("m_tabWidget->removeTab(0)");
    const std::size_t fired = r.find("firePluginTabEvent(true,");
    ASSERT_NE(removed, std::string::npos);
    ASSERT_NE(fired, std::string::npos);
    EXPECT_LT(removed, fired);
}

// INV-3
TEST(PluginTabTitleEvents, ClosedTabsAndPanesFireClosed) {
    for (const char *sig : {"void MainWindow::performTabClose(",
                            "void MainWindow::removePane("}) {
        const std::string b = body(sig);
        ASSERT_FALSE(b.empty()) << sig << " not found";
        EXPECT_TRUE(ants_test::contains(b, "firePluginTabEvent(false,")) << sig;
    }
    // ANTS-7410 — a closed pane, by shortcut or shell exit, goes through
    // removePane.
    for (const char *sig : {"void MainWindow::closeFocusedPane(",
                            "void MainWindow::connectTerminal("}) {
        const std::string b = body(sig);
        ASSERT_FALSE(b.empty()) << sig << " not found";
        EXPECT_TRUE(ants_test::contains(b, "removePane(")) << sig;
    }
}

// INV-4
TEST(PluginTabTitleEvents, TabEventPayload) {
    const std::string b = body("void MainWindow::firePluginTabEvent(");
    ASSERT_FALSE(b.empty()) << "firePluginTabEvent not found";
    EXPECT_TRUE(ants_test::contains(b, "PluginEvent::TabCreated"));
    EXPECT_TRUE(ants_test::contains(b, "PluginEvent::TabClosed"));
    EXPECT_TRUE(ants_test::contains(b, "\"index=%1&split=%2\""));
}
