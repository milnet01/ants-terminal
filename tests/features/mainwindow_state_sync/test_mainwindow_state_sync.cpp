// The window's state follows what changed — see spec.md. ANTS-6636.
// Source-scrape of the MainWindow sources, comments stripped.

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"

#include <regex>
#include <string>
#include "../../_support/testfiles.h"

namespace {

std::string source() {
    return ants_test::stripComments(ants_test::slurpMainWindow());
}

std::string body(const std::string &signature) {
    return ants_test::slurpFunctionBody(source(), signature);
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
    EXPECT_FALSE(ants_test::contains(b, "setCurrentIndex(tabIdx)"))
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
    EXPECT_TRUE(ants_test::contains(b, "m_autoProfileRulesGenSeen"))
        << "INV-3: the last-seen rules generation is not per window";
    EXPECT_TRUE(ants_test::contains(b, "currentGen != m_autoProfileRulesGenSeen"))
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
    EXPECT_TRUE(ants_test::contains(ctor, "&QStyleHints::colorSchemeChanged"));
    EXPECT_FALSE(ants_test::contains(ctor, "autoColorScheme()"))
        << "INV-4: the signal is wired only when the setting was on at start";
    const std::string slot = body("void MainWindow::onSystemColorSchemeChanged(");
    EXPECT_TRUE(ants_test::contains(slot, "if (!m_config.autoColorScheme()) return;"))
        << "INV-4: the slot must check the setting itself";
}

// INV-5 (ANTS-6989, ANTS-7047)
TEST(MainwindowStateSync, ChangedAutoThemesApplyNow) {
    const std::string reapply = body("void MainWindow::reapplyConfig(");
    ASSERT_FALSE(reapply.empty()) << "reapplyConfig not found";
    EXPECT_TRUE(ants_test::contains(reapply, "if (autoThemes() != m_autoThemesSeen) onSystemColorSchemeChanged();"))
        << "INV-5: a changed setting, Dark or Light theme must run the slot at once";
    EXPECT_EQ(ants_test::countOccurrences(reapply, "onSystemColorSchemeChanged("), 1u)
        << "INV-5: an unrelated config.json edit overwrites an auto-profile's theme";
    const std::string themes = body("QStringList MainWindow::autoThemes(");
    EXPECT_TRUE(ants_test::contains(themes, "m_config.darkTheme()") && ants_test::contains(themes, "m_config.lightTheme()"));
    const std::string slot = body("void MainWindow::onSystemColorSchemeChanged(");
    const std::size_t seen = slot.find("m_autoThemesSeen = autoThemes();");
    ASSERT_NE(seen, std::string::npos) << "INV-5: the slot must record what it applied";
    EXPECT_LT(seen, slot.find("if (!m_config.autoColorScheme()) return;"))
        << "INV-5: the slot records the setting before it returns when off";
    EXPECT_TRUE(ants_test::contains(slot, "retireSettingsDialog();"))
        << "INV-5: a cached Settings window keeps naming the old theme";
    EXPECT_TRUE(std::regex_search(source(), std::regex(
        R"(reapplyConfig\(\);\s*onSystemColorSchemeChanged\(\);)")))
        << "INV-5: Apply in Settings must always run the slot";
}

// INV-6 (ANTS-7258)
TEST(MainwindowStateSync, ZoomUsesTheConfigFontBounds) {
    const std::string zoom = body("void MainWindow::changeFontSize(");
    ASSERT_FALSE(zoom.empty()) << "changeFontSize not found";
    EXPECT_TRUE(ants_test::contains(zoom, "Config::kMinFontSize") && ants_test::contains(zoom, "Config::kMaxFontSize"))
        << "INV-6: Zoom clamps to bounds of its own, not Config's";
    const std::string src = source();
    EXPECT_FALSE(ants_test::contains(src, "setFontSize(11)")) << "INV-6: Reset Zoom hard-codes 11";
    EXPECT_TRUE(ants_test::contains(src, "setFontSize(Config::kDefaultFontSize)"))
        << "INV-6: Reset Zoom does not use Config's default size";
}

// INV-7 (ANTS-7258)
TEST(MainwindowStateSync, UpdateDialogTakesTheShownTheme) {
    const std::string b = body("void MainWindow::handleUpdateClicked(");
    ASSERT_FALSE(b.empty()) << "handleUpdateClicked not found";
    EXPECT_FALSE(ants_test::contains(b, "m_config.theme()"))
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
    EXPECT_FALSE(ants_test::contains(source(), "m_lastAutoProfile"))
        << "INV-8: one window-wide record keeps a second matching tab unchanged";
    EXPECT_TRUE(ants_test::contains(b, "terminal->property(kAutoProfileProperty)"))
        << "INV-8: the applied profile is not read from the terminal";
    std::size_t sets = 0;
    for (std::size_t p = b.find("terminal->setProperty(kAutoProfileProperty"); p != std::string::npos;
         p = b.find("terminal->setProperty(kAutoProfileProperty", p + 1))
        ++sets;
    EXPECT_EQ(sets, 2u) << "INV-8: the record is set on a match and cleared when none matches";
}
