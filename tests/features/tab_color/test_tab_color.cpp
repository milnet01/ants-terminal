// Feature test for the ColoredTabBar storage contract (spec.md §1-5).
// Exercises the round-trip behaviour of setTabColor / tabColor across
// insert, move (drag-reorder), and remove — the three operations
// where an index-keyed MainWindow-side map would go stale but the
// QTabBar::tabData backing survives correctly. §5 covers cross-session
// persistence (colour survives app restart) via Config's tab_groups
// key, keyed by per-tab UUID.
//
// Needs QApplication because QTabBar internally instantiates widgets.
// Runs under the "offscreen" QPA platform so no display server is
// required on CI. Points XDG_CONFIG_HOME at a QTemporaryDir so Config's
// writes stay out of the real user config and out of other runs.

#include "coloredtabbar.h"
#include "config.h"

#include "../../_support/xdg_guard.h"
#include "../../_support/srcgrep.h"  // ANTS-1374 — picker source-grep

#include <QApplication>
#include <QColor>
#include <QFile>
#include <QJsonArray>
#include <QJsonObject>
#include <QSet>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QUuid>
#include <QWidget>

#include <cstdio>
#include <gtest/gtest.h>

namespace {

const QColor kRed(0xF3, 0x8B, 0xA8);
const QColor kGreen(0xA6, 0xE3, 0xA1);
const QColor kBlue(0x89, 0xB4, 0xFA);

#define CHECK(cond, msg)                                                       \
    do {                                                                       \
        if (!(cond)) {                                                         \
            std::fprintf(stderr, "FAIL [%s]: %s (line %d)\n",                  \
                         __FUNCTION__, msg, __LINE__);                         \
            ++failures;                                                        \
        }                                                                     \
    } while (0)

// spec §4: setTabColor / tabColor round-trip.
int runRoundTrip() {
    int failures = 0;
    ColoredTabBar bar;
    bar.addTab("A");
    bar.addTab("B");
    bar.addTab("C");

    CHECK(!bar.tabColor(0).isValid(), "new tab starts with no colour");
    CHECK(!bar.tabColor(1).isValid(), "new tab starts with no colour");

    bar.setTabColor(0, kRed);
    bar.setTabColor(1, kGreen);
    CHECK(bar.tabColor(0) == kRed,   "tab 0 colour round-trips");
    CHECK(bar.tabColor(1) == kGreen, "tab 1 colour round-trips");
    CHECK(!bar.tabColor(2).isValid(), "tab 2 remains uncoloured");

    // Clear via invalid colour.
    bar.setTabColor(0, QColor());
    CHECK(!bar.tabColor(0).isValid(), "invalid QColor clears the slot");
    CHECK(bar.tabColor(1) == kGreen,  "clearing tab 0 doesn't touch tab 1");

    // Out-of-range is a no-op, not a crash.
    bar.setTabColor(99, kBlue);
    bar.setTabColor(-1, kBlue);
    CHECK(!bar.tabColor(99).isValid(), "out-of-range get returns invalid");
    CHECK(!bar.tabColor(-1).isValid(), "out-of-range get returns invalid");

    return failures;
}

// spec §2: colour follows the tab through drag-reorder (moveTab).
int runReorderSurvives() {
    int failures = 0;
    ColoredTabBar bar;
    bar.addTab("A");
    bar.addTab("B");
    bar.addTab("C");
    bar.setTabColor(0, kRed);
    bar.setTabColor(1, kGreen);
    bar.setTabColor(2, kBlue);

    // Move tab 0 to position 2 (simulates user dragging A past B and C).
    // QTabBar handles its per-tab data automatically; the colour should
    // end up at the new position, not at the old one.
    bar.moveTab(0, 2);

    CHECK(bar.tabText(0) == "B",     "post-move: position 0 holds B");
    CHECK(bar.tabText(1) == "C",     "post-move: position 1 holds C");
    CHECK(bar.tabText(2) == "A",     "post-move: position 2 holds A");
    CHECK(bar.tabColor(0) == kGreen, "colour follows B to position 0");
    CHECK(bar.tabColor(1) == kBlue,  "colour follows C to position 1");
    CHECK(bar.tabColor(2) == kRed,   "colour follows A to position 2");

    return failures;
}

// spec §3: colour metadata auto-drops on removeTab.
int runRemoveCleansUp() {
    int failures = 0;
    ColoredTabBar bar;
    bar.addTab("A");
    bar.addTab("B");
    bar.addTab("C");
    bar.setTabColor(0, kRed);
    bar.setTabColor(1, kGreen);
    bar.setTabColor(2, kBlue);

    bar.removeTab(1);  // close the middle tab

    CHECK(bar.count() == 2,          "count decremented");
    CHECK(bar.tabText(0) == "A",     "remaining: position 0 is A");
    CHECK(bar.tabText(1) == "C",     "remaining: position 1 is C");
    CHECK(bar.tabColor(0) == kRed,   "A keeps its colour");
    CHECK(bar.tabColor(1) == kBlue,  "C shifts down with its colour");

    // Insert a new tab at the former B slot — must NOT inherit B's
    // stale colour (proves the old index-keyed map would leak here).
    bar.insertTab(1, "B'");
    CHECK(bar.count() == 3,           "insert grew count");
    CHECK(bar.tabText(1) == "B'",     "new tab at position 1");
    CHECK(!bar.tabColor(1).isValid(), "new tab starts uncoloured "
                                      "(no leak from removed B)");
    CHECK(bar.tabColor(0) == kRed,    "A's colour still intact");
    CHECK(bar.tabColor(2) == kBlue,   "C's colour still intact");

    return failures;
}

// spec §5: colour persists across "app restart" via Config::tabGroups().
//
// The user-visible bug the round-trip guards: "I set a tab's colour,
// closed ants-terminal, re-opened, and the colour was gone." Storage
// was previously only in QTabBar::tabData (alive for the process
// lifetime, zero-initialised on start). The fix keys a JSON map by the
// tab's UUID (m_tabSessionIds) and persists it under the `tab_groups`
// config key, which this test drives directly without needing a live
// MainWindow.
int runPersistenceRoundTrip() {
    int failures = 0;

    // A fresh UUID per run so we don't collide with any leftover state
    // from previous test runs in the same ~/.qttest/ directory.
    const QString tabIdA = QUuid::createUuid().toString(QUuid::WithoutBraces);
    const QString tabIdB = QUuid::createUuid().toString(QUuid::WithoutBraces);

    // --- "Session 1": set colours, persist them via Config ---
    {
        Config cfg;
        QJsonObject groups = cfg.tabGroups();
        groups[tabIdA] = kRed.name(QColor::HexArgb);
        groups[tabIdB] = kGreen.name(QColor::HexArgb);
        cfg.setTabGroups(groups);
    }

    // --- "Session 2": brand-new Config instance reads from disk ---
    {
        Config cfg2;
        const QJsonObject groups = cfg2.tabGroups();
        CHECK(groups.contains(tabIdA),
              "UUID A present after Config reload");
        CHECK(groups.contains(tabIdB),
              "UUID B present after Config reload");

        const QColor restoredA(groups.value(tabIdA).toString());
        const QColor restoredB(groups.value(tabIdB).toString());
        CHECK(restoredA == kRed,   "tab A colour round-trips through Config");
        CHECK(restoredB == kGreen, "tab B colour round-trips through Config");

        // Drive the restore path: mirror what
        // MainWindow::applyPersistedTabColor does — read hex, parse,
        // apply to the bar. Proves the persistence format is directly
        // consumable by the in-memory tab bar.
        ColoredTabBar bar;
        bar.addTab("A");
        bar.addTab("B");
        bar.setTabColor(0, QColor(groups.value(tabIdA).toString()));
        bar.setTabColor(1, QColor(groups.value(tabIdB).toString()));
        CHECK(bar.tabColor(0) == kRed,
              "bar receives persisted A colour after reload");
        CHECK(bar.tabColor(1) == kGreen,
              "bar receives persisted B colour after reload");
    }

    // --- Clearing a colour removes the entry (no orphan accumulation) ---
    {
        Config cfg3;
        QJsonObject groups = cfg3.tabGroups();
        groups.remove(tabIdA);
        cfg3.setTabGroups(groups);
    }
    {
        Config cfg4;
        const QJsonObject groups = cfg4.tabGroups();
        CHECK(!groups.contains(tabIdA),
              "cleared UUID A is absent, not empty-string");
        CHECK(groups.contains(tabIdB),
              "clearing A does not touch B");
    }

    // Cleanup so ~/.qttest state doesn't grow unbounded across runs.
    {
        Config cfg5;
        QJsonObject groups = cfg5.tabGroups();
        groups.remove(tabIdB);
        cfg5.setTabGroups(groups);
    }

    return failures;
}

// ANTS-1374: source-grep contract for the tab-colour PICKER menu
// (MainWindow::showTabColorMenu). The runtime tests above cover the
// ColoredTabBar / Config storage the picker feeds; the picker menu
// itself needs a full MainWindow to drive at runtime (spec §Out of
// scope), so its palette size + custom-colour surface is locked here by
// reading mainwindow.cpp source — the same approach as help_about_menu.
int runPickerMenuSourceContract() {
    int failures = 0;
    const std::string src = ants_test::slurpMainWindow();
    CHECK(!src.empty(), "the MainWindow sources are readable");
    const std::string body =
        ants_test::slurpFunctionBody(src, "MainWindow::showTabColorMenu");
    CHECK(!body.empty(), "showTabColorMenu body located");

    // Part 1 — palette expanded from 7 to the full Catppuccin accent row.
    // ANTS-5238 moved the list into ColoredTabBar::palette(), shared with
    // View > Give Each Tab a Different Colour, so the size is read at run
    // time and the menu is held to building from that list.
    // ANTS-4689 raised the floor from 14. A floor only locks what it names, so
    // it moves with the palette.
    CHECK(ColoredTabBar::palette().size() >= 25,
          "picker palette has >= 25 named colour swatches "
          "(ANTS-1374 part 1; neutrals added by ANTS-4689)");
    CHECK(body.find("ColoredTabBar::palette()") != std::string::npos,
          "the picker builds its swatches from ColoredTabBar::palette()");

    // Part 2 — a "Custom" entry opens QColorDialog for an arbitrary per-tab
    // colour, persisted through the SAME persistTabColor path as the presets
    // (so a custom pick survives restart + drag-reorder identically).
    CHECK(body.find("Custom") != std::string::npos,
          "picker offers a Custom colour entry (ANTS-1374 part 2)");
    CHECK(body.find("QColorDialog::getColor") != std::string::npos,
          "custom entry opens QColorDialog");
    CHECK(body.find("persistTabColor") != std::string::npos,
          "picker persists choices via persistTabColor");

    // §5: a closed tab's entry is pruned from tab_groups.
    const std::string close = ants_test::stripComments(
        ants_test::slurpFunctionBody(src, "void MainWindow::performTabClose("));
    const std::size_t removed = close.find("groups.remove(tabId)");
    CHECK(removed != std::string::npos &&
              close.find("m_config.setTabGroups(groups)", removed) != std::string::npos,
          "closing a tab no longer removes its UUID from tab_groups");
    return failures;
}

// ANTS-5238 — View > Give Each Tab a Different Colour.
int runDistinctColours() {
    int failures = 0;
    const auto &pal = ColoredTabBar::palette();
    auto familyOf = [&pal](const QColor &c) {
        for (const auto &e : pal)
            if (e.color.rgb() == c.rgb()) return e.family;
        return -1;
    };

    // Every palette colour once before any repeats.
    const QList<QColor> first = ColoredTabBar::distinctColors(pal.size());
    QSet<QRgb> seen;
    for (const QColor &c : first) seen.insert(c.rgb());
    CHECK(first.size() == pal.size() && seen.size() == pal.size(),
          "the first palette-size tabs each get a different colour");

    // Neighbours never share a family, including across the wrap.
    const QList<QColor> many = ColoredTabBar::distinctColors(3 * pal.size() + 1);
    int clashes = 0;
    for (int i = 1; i < many.size(); ++i) {
        const int a = familyOf(many.at(i - 1)), b = familyOf(many.at(i));
        CHECK(a >= 0 && b >= 0, "every colour handed out is a palette colour");
        if (a == b) ++clashes;
    }
    CHECK(clashes == 0, "neighbouring tabs are in different colour families");
    CHECK(ColoredTabBar::distinctColors(0).isEmpty(), "no tabs, no colours");

    // The menu action is wired to the method that applies it.
    const std::string src = ants_test::slurpMainWindow();
    CHECK(src.find("Give Each Tab a &Different Colour") != std::string::npos,
          "View menu offers the action");
    const std::string body = ants_test::stripComments(
        ants_test::slurpFunctionBody(src, "void MainWindow::colorTabsDistinctly("));
    CHECK(body.find("ColoredTabBar::distinctColors") != std::string::npos
              && body.find("putTabColor(") != std::string::npos,
          "the action colours every tab and stores it like a manual pick");
    // ANTS-7333 — one config save for the whole batch, after the loop.
    auto count = [](const std::string &s, const char *needle) {
        int n = 0;
        for (size_t at = s.find(needle); at != std::string::npos; at = s.find(needle, at + 1)) ++n;
        return n;
    };
    CHECK(count(body, "m_config.setTabColors(") == 1
              && body.find("m_config.setTabColors(") > body.rfind("putTabColor(")
              && count(body, "persistTabColor(") == 0
              && count(body, "setTabGroups(") == 0
              && count(body, "saveTabColorSequence(") == 0,
          "the action saves config.json once, not once or twice per tab");
    const std::string setter = ants_test::stripComments(ants_test::slurpFunctionBody(
        SRC_CONFIG_CPP_PATH, "void Config::setTabColors("));
    CHECK(count(setter, "save()") == 1, "setTabColors saves once");

    // Both keys land behind that save, and a fresh Config reads them back.
    const QString id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    const QJsonArray seq{kRed.name(QColor::HexArgb), QString()};
    {
        Config cfg;
        QJsonObject groups = cfg.tabGroups();
        groups[id] = kBlue.name(QColor::HexArgb);
        cfg.setTabColors(groups, seq);
    }
    {
        Config cfg;
        CHECK(QColor(cfg.tabGroups().value(id).toString()) == kBlue,
              "setTabColors stores tab_groups");
        CHECK(cfg.tabColorSequence() == seq, "setTabColors stores tab_color_sequence");
        QJsonObject groups = cfg.tabGroups();
        groups.remove(id);
        cfg.setTabColors(groups, QJsonArray());
    }
    return failures;
}

}  // namespace

// ANTS-4690 — a tagged tab's name stays readable through the colour wash:
// 4.5:1 at the bottom of the name, or no worse than on the bare tab where
// the theme itself sits below that. Mocha and Latte, from src/themes.cpp,
// with the app style sheet's tab rules (src/themedstylesheet.cpp).
TEST(TabColor, Ants4690LabelReadableThroughTheWash) {
    struct Theme { QColor bg2, bg1, text1, text2; };
    const Theme themes[] = {
        {QColor(0x18, 0x18, 0x25), QColor(0x1E, 0x1E, 0x2E), QColor(0xCD, 0xD6, 0xF4),
         QColor(0xA6, 0xAD, 0xC8)},
        {QColor(0xE6, 0xE9, 0xEF), QColor(0xEF, 0xF1, 0xF5), QColor(0x4C, 0x4F, 0x69),
         QColor(0x6C, 0x6F, 0x85)},
    };
    for (const Theme &t : themes) {
        for (const ColoredTabBar::PaletteEntry &e : ColoredTabBar::palette()) {
            for (bool selected : {false, true}) {
                // On a parent, as the app sets them on the window: the bar's
                // own style sheet (its close button) would replace them.
                QWidget host;
                host.setStyleSheet(QStringLiteral(
                    "QTabBar { background-color: %1; }"
                    "QTabBar::tab { background-color: %1; color: %3; padding: 6px 16px 6px 22px;"
                    "  border: none; border-bottom: 2px solid transparent; }"
                    "QTabBar::tab:selected { color: %2; border-bottom: 2px solid %2; }")
                                      .arg(t.bg2.name(), t.text1.name(), t.text2.name()));
                ColoredTabBar bar(&host);
                bar.setBackgroundFill(t.bg2);
                bar.setHoverFill(t.bg1);
                bar.setTabTextColors(t.text2, t.text1, QColor(Qt::red));
                bar.addTab(QStringLiteral("Tab name"));
                bar.addTab(QStringLiteral("Other"));
                bar.setCurrentIndex(selected ? 0 : 1);
                bar.setTabColor(0, e.color);
                bar.resize(bar.sizeHint());
                const QImage img = bar.grab().toImage();
                const QRect r = bar.tabRect(0);
                const int labelBottom = r.center().y() + bar.fontMetrics().height() / 2;
                ASSERT_LT(labelBottom, r.bottom());
                const QColor text = selected ? t.text1 : t.text2;
                const QColor under(img.pixel(r.left() + 3, labelBottom));
                const double floor =
                    qMin(4.5, ClaudeTabIndicator::contrastRatio(text, t.bg2)) - 0.05;
                EXPECT_GE(ClaudeTabIndicator::contrastRatio(text, under), floor)
                    << e.name.toStdString() << " on " << t.bg2.name().toStdString()
                    << (selected ? " selected" : " resting") << ", under the name "
                    << under.name().toStdString();
                // The wash still shows below the name.
                const QColor band(img.pixel(r.left() + 3, r.bottom() - 3));
                EXPECT_NE(band.rgb(), t.bg2.rgb()) << "no wash on " << e.name.toStdString();
            }
        }
    }
}

TEST(TabColor, Main) {
    // Config reads and writes a directory of this run's own. Set BEFORE
    // any Config is constructed (its ctor calls load()). Not QStandardPaths
    // test mode: that ignores XDG_CONFIG_HOME and shares ~/.qttest/ with
    // every other process. The guard restores the variable (ANTS-2062).
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ants_test::XdgGuard xdg;
    xdg.setEnv("XDG_CONFIG_HOME", tmp.path().toUtf8());
    int failures = 0;
    failures += runRoundTrip();
    failures += runReorderSurvives();
    failures += runRemoveCleansUp();
    failures += runPersistenceRoundTrip();
    failures += runPickerMenuSourceContract();
    failures += runDistinctColours();

    if (failures == 0) {
        std::printf("tab_color: round-trip + reorder + remove + persist + "
                    "picker-source pass\n");
        return;
    }
    std::fprintf(stderr, "tab_color: %d failure(s)\n", failures);
    FAIL();
}

