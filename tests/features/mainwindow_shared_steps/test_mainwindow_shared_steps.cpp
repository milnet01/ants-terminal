// ANTS-7410 — the main window's tab lookup, pane teardown and peer fold each
// have one copy. Contract: spec.md beside this file.

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"

#include <string>
#include "../../_support/testfiles.h"

namespace {

const std::string &mw() {
    static const std::string src = ants_test::stripComments(ants_test::slurpMainWindow());
    return src;
}

std::string body(const char *signature) {
    return ants_test::slurpFunctionBody(mw(), signature);
}

}  // namespace

// INV-1
TEST(MainwindowSharedSteps, OneTabLookup) {
    const std::string connect = body("void MainWindow::connectTerminal(");
    ASSERT_FALSE(connect.empty()) << "connectTerminal not found";
    EXPECT_FALSE(ants_test::contains(connect, "isAncestorOf(terminal)")) << "a hand-written tab walk is back";
    EXPECT_GE(ants_test::countOccurrences(connect, "tabPageOf(m_tabWidget, terminal)"), 3u);
}

// INV-2
TEST(MainwindowSharedSteps, OnePaneTeardown) {
    const std::string remove = body("void MainWindow::removePane(");
    ASSERT_FALSE(remove.empty()) << "removePane not found";
    const auto release = remove.find("releaseTerminalShell(pane)");
    const auto del = remove.find("pane->deleteLater()");
    ASSERT_NE(release, std::string::npos);
    ASSERT_NE(del, std::string::npos);
    EXPECT_LT(release, del);
    EXPECT_TRUE(ants_test::contains(remove, "firePluginTabEvent(false,"));
    EXPECT_TRUE(ants_test::contains(remove, "cleanupEmptySplitters("));
    for (const char *sig : {"void MainWindow::closeFocusedPane(", "void MainWindow::connectTerminal("}) {
        const std::string b = body(sig);
        EXPECT_TRUE(ants_test::contains(b, "removePane(")) << sig;
        EXPECT_FALSE(ants_test::contains(b, "releaseTerminalShell(")) << sig << " tears a pane down itself";
    }
}

// INV-3
TEST(MainwindowSharedSteps, OnePeerFold) {
    const std::string fold = body("void MainWindow::foldTokenSavingsIntoConfig(");
    ASSERT_FALSE(fold.empty());
    EXPECT_FALSE(ants_test::contains(fold, "readPeerSnapshots(")) << "the claim steps are copied again";
    EXPECT_FALSE(ants_test::contains(fold, "m_config.save()"));
    EXPECT_TRUE(ants_test::contains(fold, "foldDeadPeers(dirty);"));
    const std::string peers = body("void MainWindow::foldDeadPeers(");
    EXPECT_EQ(ants_test::countOccurrences(peers, "m_config.save()"), 1u);
    EXPECT_TRUE(ants_test::contains(peers, "settleClaimedPeers(saved,"));
}
