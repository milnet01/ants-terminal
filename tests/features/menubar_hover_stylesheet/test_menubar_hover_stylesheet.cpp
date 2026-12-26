// Menubar opacity & hover-flicker source-grep regression test.
// See spec.md for the full contract (INV-1 through INV-9).

#include <cstdio>
#include <regex>
#include <string>
#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"
#include "opaquemenubar.h"

#include <QAction>
#include <QKeySequence>
#include <QMenu>

#ifndef ANTS_MAINWINDOW_SOURCES
#error "ANTS_MAINWINDOW_SOURCES compile definition required"
#endif

#ifndef SRC_OPAQUEMENUBAR_PATH
#error "SRC_OPAQUEMENUBAR_PATH compile definition required"
#endif

#ifndef SRC_OPAQUEFILL_PATH
#error "SRC_OPAQUEFILL_PATH compile definition required"
#endif

// ANTS-1147 — the app-level QSS (including QMenuBar::item* rules)
// moved into themedstylesheet::buildAppStylesheet. INV-3 / INV-4 /
// INV-6 (the QSS-content checks) now grep this file. Construction-
// site / palette / setBackgroundFill INVs stay rooted in mainwindow.cpp.
#ifndef SRC_THEMEDSTYLESHEET_CPP_PATH
#error "SRC_THEMEDSTYLESHEET_CPP_PATH compile definition required"
#endif


TEST(MenubarHoverStylesheet, Main) {
    const std::string mw = ants_test::slurpMainWindow();
    const std::string tss = ants_test::slurpFile(SRC_THEMEDSTYLESHEET_CPP_PATH);
    int failures = 0;
    auto fail = [&](const char *msg) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        ++failures;
    };

    // INV-1: autoFillBackground(true) on the menubar.
    if (mw.find("m_menuBar->setAutoFillBackground(true)") == std::string::npos) {
        fail("INV-1: m_menuBar->setAutoFillBackground(true) missing — "
             "required so QMenuBar paints an opaque background under a "
             "WA_TranslucentBackground parent");
    }

    // INV-2: WA_StyledBackground on the menubar.
    std::regex styledBg(
        R"(m_menuBar->setAttribute\s*\(\s*Qt::WA_StyledBackground\s*,\s*true\s*\))");
    if (!std::regex_search(mw, styledBg)) {
        fail("INV-2: Qt::WA_StyledBackground on m_menuBar missing — QSS "
             "background-color will not paint reliably under a translucent parent");
    }

    // INV-3: QMenuBar::item:hover stylesheet rule with a non-transparent
    // background. Without it, the closed-menu hover flash returns (the
    // one-frame :hover-before-:selected gap on Breeze / Fusion).
    // ANTS-1147 — rule moved from mainwindow.cpp to
    // themedstylesheet::buildAppStylesheet (and the per-widget
    // buildMenuBarStylesheet); search the new TU.
    std::regex hoverRule(
        R"(QMenuBar::item:hover\s*\{\s*background-color:\s*%\d+\s*;)");
    if (!std::regex_search(tss, hoverRule)) {
        fail("INV-3: QSS block is missing a QMenuBar::item:hover rule "
             "in themedstylesheet.cpp — re-opens the closed-menu "
             "one-frame hover flash (2026-04-20 original report). The "
             "dropdown-flicker co-regression is fixed by "
             "WA_OpaquePaintEvent on the menubar, not by dropping this rule.");
    }

    // INV-3b: WA_OpaquePaintEvent set on m_menuBar at construction.
    // The menubar's autoFillBackground + QSS fully cover every pixel on
    // every paint, so marking it opaque-on-paint stops Qt from
    // invalidating the translucent parent's compositor region under it.
    // Without this, each mouse-move over the menubar item owning an
    // open dropdown damages the popup above the menubar on KWin. The
    // terminal_partial_update_mode test covers a related but separate
    // dropdown-flicker cause (the TerminalWidget QOpenGLWidget base
    // class that drove ~60 Hz full-window UpdateRequests on MainWindow);
    // that fix is orthogonal, so we assert the menubar attribute here.
    if (mw.find("m_menuBar->setAttribute(Qt::WA_OpaquePaintEvent, true)")
            == std::string::npos) {
        fail("INV-3b: m_menuBar->setAttribute(Qt::WA_OpaquePaintEvent, true) "
             "missing from construction site — reopens the "
             "mouse-move-over-menubar compositor damage that flickers the "
             "open dropdown popup on KWin");
    }

    // INV-4: QMenuBar::item base rule (0.6.43) still present.
    // ANTS-1147 — rule moved to themedstylesheet::buildAppStylesheet.
    std::regex baseItemRule(
        R"(QMenuBar::item\s*\{\s*background-color:\s*transparent)");
    if (!std::regex_search(tss, baseItemRule)) {
        fail("INV-4: QMenuBar::item base rule removed from "
             "themedstylesheet.cpp — Qt will fall back to native "
             "rendering for the non-selected state (0.6.43 regression)");
    }

    // INV-4b (ANTS-7454): the QMenuBar rules are written once, in the shared
    // builder both stylesheets use — a second copy could drift from the first.
    {
        int hoverRules = 0;
        for (auto it = std::sregex_iterator(tss.begin(), tss.end(), hoverRule);
             it != std::sregex_iterator(); ++it)
            ++hoverRules;
        if (hoverRules != 1) {
            fail("INV-4b: QMenuBar::item:hover rule must appear exactly once in "
                 "themedstylesheet.cpp (shared menuBarRules builder)");
        }
    }

    // INV-5: setNativeMenuBar(false).
    if (mw.find("m_menuBar->setNativeMenuBar(false)") == std::string::npos) {
        fail("INV-5: setNativeMenuBar(false) missing — a global-menu DE "
             "integration would hide the menubar inside our frameless window");
    }

    // INV-6 (negative): do NOT port the QMenuBar::item transparent-
    // background base rule into QMenu::item. The dropdown is a
    // separate top-level popup with its own (non-translucent) window;
    // adding a transparent-base rule there introduced visible redraws
    // as the current item shifted rows on mouse move. If you're
    // tempted to add parallelism with the QMenuBar rule, re-read the
    // 2026-04-20 user report first.
    std::regex qmenuTransparentBase(
        R"(QMenu::item\s*\{\s*background-color:\s*transparent)");
    if (std::regex_search(tss, qmenuTransparentBase)) {
        fail("INV-6 (neg): QMenu::item must NOT have an explicit "
             "transparent-background base rule in themedstylesheet.cpp — "
             "it re-opens the dropdown-redraw flicker reported "
             "2026-04-20");
    }

    // INV-7 (0.7.25): applyTheme must install a palette fill AND a
    // widget-local stylesheet on the menubar. NOT load-bearing for
    // the strip's opacity any more (that's INV-8) — kept for
    // child-widget theme propagation and to scope the ::item rules
    // on the menubar itself rather than relying on the top-level
    // cascade reaching it.
    std::regex menubarPalette(
        R"(m_menuBar->setPalette\b)");
    if (!std::regex_search(mw, menubarPalette)) {
        fail("INV-7: m_menuBar->setPalette(...) missing from applyTheme — "
             "palette propagates colors to child widgets the menubar "
             "polishes (dropdown arrows, etc.)");
    }
    std::regex menubarStyleSheet(
        R"(m_menuBar->setStyleSheet\s*\()");
    if (!std::regex_search(mw, menubarStyleSheet)) {
        fail("INV-7: m_menuBar->setStyleSheet(...) missing from applyTheme — "
             "widget-local QSS scopes the ::item :hover/:selected/:pressed "
             "rules on the menubar itself rather than relying on the top-"
             "level cascade");
    }

    // INV-8 (0.7.26): m_menuBar must be an OpaqueMenuBar instance,
    // and applyTheme must call setBackgroundFill(theme.bgSecondary)
    // on it. OpaqueMenuBar's paintEvent fillRect is the ONLY path
    // that produces an opaque background on KWin + Breeze + Qt 6
    // under WA_TranslucentBackground + WA_OpaquePaintEvent. Reverting
    // to a bare `new QMenuBar(...)` re-opens the 2026-04-25 user
    // report ("I can clearly see my desktop background behind it")
    // even with every prior INV in place.
    std::regex opaqueCtor(
        R"(m_menuBar\s*=\s*new\s+OpaqueMenuBar\s*\()");
    if (!std::regex_search(mw, opaqueCtor)) {
        fail("INV-8: m_menuBar must be constructed as `new OpaqueMenuBar(...)` "
             "— a bare QMenuBar paints transparent under "
             "WA_TranslucentBackground + WA_OpaquePaintEvent on KWin/Breeze, "
             "showing the desktop wallpaper through the menubar strip");
    }
    std::regex backgroundFillCall(
        R"(m_menuBar->setBackgroundFill\s*\()");
    if (!std::regex_search(mw, backgroundFillCall)) {
        fail("INV-8: applyTheme must call m_menuBar->setBackgroundFill(...) "
             "with the theme's bgSecondary — without it the OpaqueMenuBar "
             "paintEvent has no color to fill with and falls back to "
             "transparent (the bug this fix addresses)");
    }

    // INV-7 / INV-8: applyTheme itself hands the bar the theme's secondary
    // background, so a theme change repaints it.
    const std::string apply = ants_test::slurpFunctionBody(
        ants_test::stripComments(mw), "void MainWindow::applyTheme(");
    if (apply.find("m_menuBar->setBackgroundFill(theme.bgSecondary);") ==
            std::string::npos) {
        fail("INV-8: applyTheme must call "
             "m_menuBar->setBackgroundFill(theme.bgSecondary)");
    }
    if (!std::regex_search(apply, std::regex(
            R"(p\.setColor\(QPalette::Window, theme\.bgSecondary\);[\s\S]{0,200}?m_menuBar->setPalette\(p\);)"))) {
        fail("INV-7: applyTheme must give the menubar a palette whose window "
             "colour is theme.bgSecondary");
    }

    // Closing-the-loop check: confirm src/opaquemenubar.h actually
    // overrides paintEvent and calls the shared fill (paintOpaqueFill,
    // src/opaquefill.h) before QMenuBar::paintEvent, and that the
    // shared fill is a CompositionMode_Source fillRect. Without these,
    // INV-8's construction-site checks above would pass on a no-op
    // subclass and the bug would re-emerge silently.
    const std::string omb = ants_test::slurpFile(SRC_OPAQUEMENUBAR_PATH);
    const std::string fillH = ants_test::slurpFile(SRC_OPAQUEFILL_PATH);
    const auto fillCall = omb.find("paintOpaqueFill(this");
    const auto baseCall = omb.find("QMenuBar::paintEvent(");
    if (omb.find("paintEvent") == std::string::npos ||
        fillCall == std::string::npos || baseCall == std::string::npos ||
        fillCall >= baseCall) {
        fail("INV-8: src/opaquemenubar.h must override paintEvent and call "
             "paintOpaqueFill(this, ...) before QMenuBar::paintEvent — "
             "that's the actual opaque-paint mechanism. A no-op subclass "
             "would pass the construction-site checks but still show the "
             "desktop through the menubar.");
    }
    if (fillH.find("fillRect") == std::string::npos ||
        fillH.find("CompositionMode_Source") == std::string::npos) {
        fail("INV-8: src/opaquefill.h's paintOpaqueFill must fillRect with "
             "CompositionMode_Source — any other mode blends with the "
             "wallpaper the compositor left in the bar's pixels.");
    }

    if (failures > 0) {
        std::fprintf(stderr, "\n%d invariant(s) failed — see spec.md for context\n", failures);
        FAIL();
    }
    std::printf("OK: menubar hover stylesheet invariants present\n");
    return;
}

// INV-9 (ANTS-6813)
TEST(MenubarHoverStylesheet, AccessKeysCanBeTurnedOff) {
    OpaqueMenuBar bar;
    const QAction *file = bar.addMenu(QStringLiteral("&File"))->menuAction();
    const QAction *settings = bar.addMenu(QStringLiteral("S&ettings"))->menuAction();
    const QAction *notice = bar.addAction(QStringLiteral("Update &now"));
    const auto key = [](const QAction *a) { return QKeySequence::mnemonic(a->text()); };
    ASSERT_FALSE(key(file).isEmpty());

    bar.setAccessKeys(false);
    EXPECT_TRUE(key(file).isEmpty()) << "Alt+F still opens the File menu";
    EXPECT_TRUE(key(settings).isEmpty());
    EXPECT_EQ(settings->text(), QStringLiteral("Settings"));
    EXPECT_EQ(notice->text(), QStringLiteral("Update &now")) << "not a menu";
    bar.setAccessKeys(false);

    bar.setAccessKeys(true);
    EXPECT_EQ(key(file), QKeySequence(Qt::ALT | Qt::Key_F));
    EXPECT_EQ(settings->text(), QStringLiteral("S&ettings"));
}
