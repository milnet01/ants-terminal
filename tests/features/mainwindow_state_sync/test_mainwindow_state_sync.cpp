// The window's state follows what changed — see spec.md. ANTS-6636.
// Source-scrape of the MainWindow sources, comments stripped.

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"

#include <regex>
#include <string>

namespace {

std::string source() {
    return ants_test::stripComments(ants_test::slurpMainWindow());
}

std::string body(const std::string &signature) {
    return ants_test::slurpFunctionBody(source(), signature);
}

bool has(const std::string &hay, const std::string &needle) {
    return hay.find(needle) != std::string::npos;
}

}  // namespace

// INV-1
TEST(MainwindowStateSync, PromotedPaneKeepsTheCurrentTab) {
    const std::string b = body("void MainWindow::cleanupEmptySplitters(");
    ASSERT_FALSE(b.empty()) << "cleanupEmptySplitters not found";
    const std::size_t saved = b.find("m_tabWidget->currentWidget()");
    const std::size_t removed = b.find("replaceTabPage(*m_tabWidget, tabIdx");
    const std::size_t restored = b.find("m_tabWidget->setCurrentWidget(");
    ASSERT_NE(removed, std::string::npos);
    ASSERT_NE(saved, std::string::npos)
        << "INV-1: the current tab is not recorded before the promotion";
    ASSERT_NE(restored, std::string::npos)
        << "INV-1: the current tab is not restored after the promotion";
    EXPECT_LT(saved, removed);
    EXPECT_LT(removed, restored);
    EXPECT_FALSE(has(b, "setCurrentIndex(tabIdx)"))
        << "INV-1: a shell exiting in a background tab switches the user to it";
}

// INV-2
TEST(MainwindowStateSync, ThemeReloadRebuildsThePalette) {
    const std::string w = ants_test::regionBetween(
        source(), "\"Reload &User Themes\"", "\"Themes reloaded\"");
    ASSERT_FALSE(w.empty()) << "Reload User Themes handler not found";
    const std::size_t added = w.find("addThemeActions(themesMenu)");
    const std::size_t rebuilt = w.find("rebuildCommandPalette()");
    ASSERT_NE(added, std::string::npos);
    ASSERT_NE(rebuilt, std::string::npos)
        << "INV-2: the palette keeps the old theme proxies after a reload";
    EXPECT_LT(added, rebuilt);
}

// INV-3
TEST(MainwindowStateSync, AutoProfileCacheGenerationIsPerWindow) {
    const std::string b = body("void MainWindow::checkAutoProfileRules(");
    ASSERT_FALSE(b.empty()) << "checkAutoProfileRules not found";
    EXPECT_TRUE(has(b, "m_autoProfileRulesGenSeen"))
        << "INV-3: the last-seen rules generation is not per window";
    EXPECT_TRUE(has(b, "currentGen != m_autoProfileRulesGenSeen"))
        << "INV-3: the generation is not compared with the window's member";
    // The only statics allowed: the property name and the pattern caches. Any
    // other one, however its type is spelled, is state two windows share.
    const std::regex other(
        R"(\bstatic\s+(?!constexpr char kAutoProfileProperty|QHash<QString, QRegularExpression>|QSet<QString> s_warnedInvalid))");
    EXPECT_FALSE(std::regex_search(b, other))
        << "INV-3: a shared last-seen generation makes two windows clear the "
           "caches on every tick";
}

// INV-4
TEST(MainwindowStateSync, ColourSchemeSignalAlwaysConnected) {
    const std::string ctor = body("MainWindow::MainWindow(bool quakeMode");
    ASSERT_FALSE(ctor.empty()) << "MainWindow constructor not found";
    EXPECT_TRUE(has(ctor, "&QStyleHints::colorSchemeChanged"));
    EXPECT_FALSE(has(ctor, "autoColorScheme()"))
        << "INV-4: the signal is wired only when the setting was on at start";
    const std::string slot = body("void MainWindow::onSystemColorSchemeChanged(");
    EXPECT_TRUE(has(slot, "if (!m_config.autoColorScheme()) return;"))
        << "INV-4: the slot must check the setting itself";
}

// INV-5 (ANTS-6989)
TEST(MainwindowStateSync, TurningAutoColourSchemeOnAppliesItNow) {
    const std::string reapply = body("void MainWindow::reapplyConfig(");
    ASSERT_FALSE(reapply.empty()) << "reapplyConfig not found";
    const std::size_t check =
        reapply.find("if (m_config.autoColorScheme() != m_autoColorSchemeSeen)");
    ASSERT_NE(check, std::string::npos)
        << "INV-5: reapplyConfig must notice the setting changed";
    EXPECT_TRUE(std::regex_search(reapply, std::regex(
        R"(if \(m_config\.autoColorScheme\(\) != m_autoColorSchemeSeen\)\s*\{?\s*onSystemColorSchemeChanged\(\);)")))
        << "INV-5: a changed setting must run the slot at once";
    EXPECT_EQ(ants_test::countOccurrences(reapply, "onSystemColorSchemeChanged("), 1u)
        << "INV-5: a theme picked while the setting stays on is overwritten";
    const std::string slot = body("void MainWindow::onSystemColorSchemeChanged(");
    const std::size_t seen =
        slot.find("m_autoColorSchemeSeen = m_config.autoColorScheme();");
    ASSERT_NE(seen, std::string::npos)
        << "INV-5: the slot must record the setting it saw";
    EXPECT_LT(seen, slot.find("if (!m_config.autoColorScheme()) return;"))
        << "INV-5: the slot records the setting before it returns when off";
}

// INV-6 (ANTS-7258)
TEST(MainwindowStateSync, ZoomUsesTheConfigFontBounds) {
    const std::string zoom = body("void MainWindow::changeFontSize(");
    ASSERT_FALSE(zoom.empty()) << "changeFontSize not found";
    EXPECT_TRUE(has(zoom, "Config::kMinFontSize") && has(zoom, "Config::kMaxFontSize"))
        << "INV-6: Zoom clamps to bounds of its own, not Config's";
    const std::string src = source();
    EXPECT_FALSE(has(src, "setFontSize(11)")) << "INV-6: Reset Zoom hard-codes 11";
    EXPECT_TRUE(has(src, "setFontSize(Config::kDefaultFontSize)"))
        << "INV-6: Reset Zoom does not use Config's default size";
}

// INV-7 (ANTS-7258)
TEST(MainwindowStateSync, UpdateDialogTakesTheShownTheme) {
    const std::string b = body("void MainWindow::handleUpdateClicked(");
    ASSERT_FALSE(b.empty()) << "handleUpdateClicked not found";
    EXPECT_FALSE(has(b, "m_config.theme()"))
        << "INV-7: the dialog takes the saved theme, not the one on screen";
    std::size_t shown = 0;
    for (std::size_t p = b.find("UpdateDialog(m_currentTheme"); p != std::string::npos;
         p = b.find("UpdateDialog(m_currentTheme", p + 1))
        ++shown;
    EXPECT_EQ(shown, 2u) << "INV-7: both UpdateDialog constructions take m_currentTheme";
}

// INV-8 (ANTS-7258)
TEST(MainwindowStateSync, AutoProfileIsRememberedPerTerminal) {
    const std::string b = body("void MainWindow::checkAutoProfileRules(");
    ASSERT_FALSE(b.empty()) << "checkAutoProfileRules not found";
    EXPECT_FALSE(has(source(), "m_lastAutoProfile"))
        << "INV-8: one window-wide record keeps a second matching tab unchanged";
    EXPECT_TRUE(has(b, "terminal->property(kAutoProfileProperty)"))
        << "INV-8: the applied profile is not read from the terminal";
    std::size_t sets = 0;
    for (std::size_t p = b.find("terminal->setProperty(kAutoProfileProperty"); p != std::string::npos;
         p = b.find("terminal->setProperty(kAutoProfileProperty", p + 1))
        ++sets;
    EXPECT_EQ(sets, 2u) << "INV-8: the record is set on a match and cleared when none matches";
}
