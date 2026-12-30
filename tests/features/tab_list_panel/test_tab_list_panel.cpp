// ANTS-5645 — the side tab list panel. Contract: spec.md beside this file.
// INV-1..5 drive the widget offscreen; INV-6 round-trips Config in a temp
// XDG_CONFIG_HOME; INV-7 and the setTabLabel half of INV-1 read the
// MainWindow sources (a MainWindow cannot be built headless here).

#include "sidepanel.h"
#include "tablistpanel.h"
#include "config.h"

#include "../../_support/xdg_guard.h"
#include "../../_support/srcgrep.h"

#include <QAbstractItemDelegate>
#include <QImage>
#include <QLineEdit>
#include <QPainter>
#include <QSplitter>
#include <QStyleOptionViewItem>
#include <QTemporaryDir>
#include <QTest>
#include <QTreeWidget>
#include <QWidget>

#include <gtest/gtest.h>

#include <regex>

namespace {

using Glyph = ClaudeTabIndicator::Glyph;

// The first two palette entries, so the expected header names come from
// the same table the panel reads.
QColor paletteColor(int i) { return ColoredTabBar::palette().at(i).color; }
QString paletteName(int i) { return ColoredTabBar::palette().at(i).name; }

struct Pages {
    QWidget a, b, c, d;
};

// Every tab row in display order: (title, page).
QVector<QTreeWidgetItem *> tabRows(QTreeWidget *tree) {
    QVector<QTreeWidgetItem *> rows;
    for (int i = 0; i < tree->topLevelItemCount(); ++i) {
        QTreeWidgetItem *top = tree->topLevelItem(i);
        if (top->childCount() == 0 && top->flags() & Qt::ItemIsSelectable) {
            rows << top;
            continue;
        }
        for (int j = 0; j < top->childCount(); ++j)
            rows << top->child(j);
    }
    return rows;
}

// Shown at a fixed size so the rows have real rectangles to click.
struct ShownPanel {
    TabListPanel panel;
    ShownPanel() {
        panel.resize(300, 300);
        panel.show();
        QCoreApplication::processEvents();
    }
};

}  // namespace

TEST(TabListPanel, Inv1OneRowPerTabWithTheWholeTitle) {
    Pages p;
    const QString longTitle =
        QStringLiteral("A project name far longer than the thirty-character tab cut");
    TabListPanel panel;
    panel.setEntries({{&p.a, longTitle, QColor(), Glyph::None},
                      {&p.b, QStringLiteral("Second"), QColor(), Glyph::None}},
                     &p.a);
    const auto rows = tabRows(panel.treeForTest());
    ASSERT_EQ(rows.size(), 2);
    EXPECT_EQ(rows.at(0)->text(0), longTitle);
    EXPECT_EQ(rows.at(1)->text(0), QStringLiteral("Second"));
}

TEST(TabListPanel, Inv1MainWindowCutsLabelsOnlyInSetTabLabel) {
    const std::string src = ants_test::slurpMainWindow();
    ASSERT_FALSE(src.empty());
    const std::string body = ants_test::slurpFunctionBody(src, "void MainWindow::setTabLabel(");
    ASSERT_FALSE(body.empty()) << "MainWindow::setTabLabel is missing";
    EXPECT_NE(body.find("left(27)"), std::string::npos);
    EXPECT_NE(body.find("m_tabFullTitles[w] = full;"), std::string::npos)
        << "setTabLabel must keep the whole title, not the cut one";
    // Every other cut would hand the panel a shortened title.
    std::size_t count = 0;
    for (std::size_t at = src.find("left(27)"); at != std::string::npos;
         at = src.find("left(27)", at + 1))
        ++count;
    EXPECT_EQ(count, 1u) << "a tab label is cut outside setTabLabel";
}

TEST(TabListPanel, Inv2GroupsByColourInFirstTabOrderUncolouredLast) {
    Pages p;
    TabListPanel panel;
    panel.setEntries({{&p.a, QStringLiteral("a"), QColor(), Glyph::None},
                      {&p.b, QStringLiteral("b"), paletteColor(1), Glyph::None},
                      {&p.c, QStringLiteral("c"), paletteColor(0), Glyph::None},
                      {&p.d, QStringLiteral("d"), paletteColor(1), Glyph::None}},
                     &p.a);
    QTreeWidget *tree = panel.treeForTest();
    ASSERT_EQ(tree->topLevelItemCount(), 3);
    EXPECT_EQ(tree->topLevelItem(0)->text(0), paletteName(1));
    EXPECT_EQ(tree->topLevelItem(1)->text(0), paletteName(0));
    EXPECT_EQ(tree->topLevelItem(2)->text(0), QStringLiteral("No colour"));
    ASSERT_EQ(tree->topLevelItem(0)->childCount(), 2);
    EXPECT_EQ(tree->topLevelItem(0)->child(0)->text(0), QStringLiteral("b"));
    EXPECT_EQ(tree->topLevelItem(0)->child(1)->text(0), QStringLiteral("d"));
    EXPECT_EQ(tree->topLevelItem(2)->child(0)->text(0), QStringLiteral("a"));
    for (int i = 0; i < tree->topLevelItemCount(); ++i)
        EXPECT_FALSE(tree->topLevelItem(i)->flags() & Qt::ItemIsSelectable);
}

TEST(TabListPanel, Inv2NoColourAnywhereMeansNoHeaders) {
    Pages p;
    TabListPanel panel;
    panel.setEntries({{&p.a, QStringLiteral("a"), QColor(), Glyph::None},
                      {&p.b, QStringLiteral("b"), QColor(), Glyph::None}},
                     &p.a);
    QTreeWidget *tree = panel.treeForTest();
    ASSERT_EQ(tree->topLevelItemCount(), 2);
    EXPECT_EQ(tree->topLevelItem(0)->childCount(), 0);
    EXPECT_EQ(tree->topLevelItem(0)->text(0), QStringLiteral("a"));
}

TEST(TabListPanel, Inv2HeaderNames) {
    EXPECT_EQ(TabListPanel::groupName(paletteColor(0)), paletteName(0));
    EXPECT_EQ(TabListPanel::groupName(QColor(1, 2, 3)), QStringLiteral("Custom colour"));
    EXPECT_EQ(TabListPanel::groupName(QColor()), QStringLiteral("No colour"));
}

TEST(TabListPanel, Inv3ClickSwitchesAndCurrentIsSelected) {
    Pages p;
    ShownPanel s;
    s.panel.setEntries({{&p.a, QStringLiteral("a"), QColor(), Glyph::None},
                        {&p.b, QStringLiteral("b"), QColor(), Glyph::None}},
                       &p.b);
    QTreeWidget *tree = s.panel.treeForTest();
    const auto rows = tabRows(tree);
    ASSERT_EQ(rows.size(), 2);
    EXPECT_EQ(tree->currentItem(), rows.at(1));

    QVector<QWidget *> activated;
    QObject::connect(&s.panel, &TabListPanel::tabActivated,
                     [&activated](QWidget *page) { activated << page; });
    const QRect row = tree->visualItemRect(rows.at(0));
    QTest::mouseClick(tree->viewport(), Qt::LeftButton, {},
                      QPoint(row.left() + 20, row.center().y()));
    ASSERT_EQ(activated.size(), 1) << "one click must switch exactly once";
    EXPECT_EQ(activated.at(0), &p.a);
    emit tree->itemActivated(rows.at(1), 0);
    ASSERT_EQ(activated.size(), 2);
    EXPECT_EQ(activated.at(1), &p.b);
}

// ANTS-5717 — the rows are rebuilt whenever any tab's title or colour
// changes. A rebuild between press and release must not
// lose the click: the switch happens on the press.
TEST(TabListPanel, Inv3ARebuildMidClickStillSwitches) {
    Pages p;
    ShownPanel s;
    s.panel.setEntries({{&p.a, QStringLiteral("a"), QColor(), Glyph::None},
                        {&p.b, QStringLiteral("b"), QColor(), Glyph::None}},
                       &p.b);
    QTreeWidget *tree = s.panel.treeForTest();
    QVector<QWidget *> activated;
    QObject::connect(&s.panel, &TabListPanel::tabActivated,
                     [&activated](QWidget *page) { activated << page; });

    const QRect row = tree->visualItemRect(tabRows(tree).at(0));
    const QPoint at(row.left() + 20, row.center().y());
    QTest::mousePress(tree->viewport(), Qt::LeftButton, {}, at);
    // Another tab's title changes while the button is down.
    s.panel.setEntries({{&p.a, QStringLiteral("a"), QColor(), Glyph::None},
                        {&p.b, QStringLiteral("b2"), QColor(), Glyph::None}},
                       &p.b);
    QTest::mouseRelease(tree->viewport(), Qt::LeftButton, {}, at);
    ASSERT_EQ(activated.size(), 1) << "the click was lost to a rebuild";
    EXPECT_EQ(activated.at(0), &p.a);
}

// ANTS-5717 — a right-button press opens the menu; it does not switch.
TEST(TabListPanel, Inv3RightPressDoesNotSwitch) {
    Pages p;
    ShownPanel s;
    s.panel.setEntries({{&p.a, QStringLiteral("a"), QColor(), Glyph::None},
                        {&p.b, QStringLiteral("b"), QColor(), Glyph::None}},
                       &p.b);
    QTreeWidget *tree = s.panel.treeForTest();
    QVector<QWidget *> activated;
    QObject::connect(&s.panel, &TabListPanel::tabActivated,
                     [&activated](QWidget *page) { activated << page; });
    const QRect row = tree->visualItemRect(tabRows(tree).at(0));
    QTest::mouseClick(tree->viewport(), Qt::RightButton, {},
                      QPoint(row.left() + 20, row.center().y()));
    EXPECT_TRUE(activated.isEmpty());
}

TEST(TabListPanel, Inv4StateIsNamedInWords) {
    Pages p;
    TabListPanel panel;
    panel.setEntries({{&p.a, QStringLiteral("a"), QColor(), Glyph::AwaitingInput},
                      {&p.b, QStringLiteral("b"), QColor(), Glyph::None}},
                     &p.a);
    const auto rows = tabRows(panel.treeForTest());
    ASSERT_EQ(rows.size(), 2);
    const QString label = TabListPanel::stateLabel(Glyph::AwaitingInput);
    ASSERT_FALSE(label.isEmpty());
    EXPECT_TRUE(rows.at(0)->toolTip(0).contains(label));
    EXPECT_TRUE(rows.at(0)->data(0, Qt::AccessibleTextRole).toString().contains(label));
    EXPECT_TRUE(TabListPanel::stateLabel(Glyph::None).isEmpty());
    EXPECT_FALSE(rows.at(1)->toolTip(0).contains(QStringLiteral("Claude")));
}

TEST(TabListPanel, Inv5FontFollowsTheGivenSize) {
    Pages p;
    TabListPanel panel;
    panel.setFontPointSize(22);
    panel.setEntries({{&p.a, QStringLiteral("a"), QColor(), Glyph::None}}, &p.a);
    EXPECT_EQ(panel.treeForTest()->font().pointSize(), 22);

    // The MainWindow passes the terminal font size, on a zoom and on show.
    const std::string src = ants_test::stripComments(ants_test::slurpMainWindow());
    EXPECT_NE(ants_test::slurpFunctionBody(src, "void MainWindow::applyFontSizeToAll(")
                  .find("m_tabListPanel->setFontPointSize(size)"),
              std::string::npos) << "a zoom does not reach the panel";
    EXPECT_NE(ants_test::slurpFunctionBody(src, "void MainWindow::applyTabListPanelConfig(")
                  .find("setFontPointSize(m_config.fontSize())"),
              std::string::npos) << "a shown panel does not take the terminal font size";

    // INV-8: the current tab's row is painted bold.
    const std::string panelSrc = ants_test::stripComments(
        ants_test::slurpFile(SRC_DIR "/tablistpanel.cpp"));
    EXPECT_TRUE(std::regex_search(panelSrc, std::regex(R"(setBold\(\s*current\s*\))")))
        << "the current row is not bold";
}

TEST(TabListPanel, Inv6ConfigKeysRoundTrip) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    guard.setEnv("XDG_CONFIG_HOME", tmp.path().toUtf8());
    {
        Config c;
        EXPECT_FALSE(c.tabListPanel());
        EXPECT_FALSE(c.tabListPanelHidesTabBar());
        EXPECT_EQ(c.tabListPanelWidth(), 280);
        EXPECT_FALSE(c.tabListPanelOnRight());
        c.setTabListPanel(true);
        c.setTabListPanelHidesTabBar(true);
        c.setTabListPanelWidth(400);
        c.setTabListPanelOnRight(true);
    }
    Config again;
    EXPECT_TRUE(again.tabListPanel());
    EXPECT_TRUE(again.tabListPanelHidesTabBar());
    EXPECT_EQ(again.tabListPanelWidth(), 400);
    EXPECT_TRUE(again.tabListPanelOnRight());
}

// ANTS-6743 — the panel moves between the splitter's ends, keeping its
// width, and only the terminal side stretches.
TEST(TabListPanel, Inv14PanelSitsLeftOrRight) {
    QSplitter splitter(Qt::Horizontal);
    auto *panel = new TabListPanel(&splitter);
    auto *terminal = new QWidget(&splitter);
    splitter.addWidget(panel);
    splitter.addWidget(terminal);
    splitter.resize(1000, 400);
    splitter.show();
    QCoreApplication::processEvents();

    for (bool right : {true, false, true}) {
        sidepanel::arrange(&splitter, terminal, {{panel, right, 300}});
        QCoreApplication::processEvents();
        ASSERT_EQ(splitter.count(), 2);
        const int at = splitter.indexOf(panel);
        EXPECT_EQ(at, right ? 1 : 0);
        EXPECT_EQ(splitter.indexOf(terminal), right ? 0 : 1);
        EXPECT_EQ(splitter.sizes().value(at), 300) << "right=" << right;
        // Widening the window widens the terminal, not the panel.
        splitter.resize(1200, 400);
        QCoreApplication::processEvents();
        EXPECT_EQ(splitter.sizes().value(at), 300) << "the panel stretched";
        splitter.resize(1000, 400);
        QCoreApplication::processEvents();
    }
}

TEST(TabListPanel, Inv14MainWindowPlacesThePanelFromConfig) {
    const std::string src = ants_test::slurpMainWindow();
    ASSERT_FALSE(src.empty());
    EXPECT_NE(ants_test::slurpFunctionBody(src, "void MainWindow::applyTabListPanelConfig(")
                  .find("arrangeSidePanels();"), std::string::npos);
    const std::string arrange =
        ants_test::slurpFunctionBody(src, "void MainWindow::arrangeSidePanels(");
    EXPECT_NE(arrange.find("sidepanel::arrange("), std::string::npos);
    EXPECT_NE(arrange.find("tabListPanelOnRight()"), std::string::npos)
        << "the side setting does not reach the splitter";
    EXPECT_NE(ants_test::slurpFunctionBody(src, "void MainWindow::saveSidePanelWidths(")
                  .find("indexOf(panel)"), std::string::npos)
        << "the saved width is not read from the panel's own slot";

    // The View menu's side and sort actions store the key and apply it.
    EXPECT_TRUE(std::regex_search(
        src, std::regex(R"(setTabListPanelOnRight\(on\);\s*applyTabListPanelConfig\(\);)")))
        << "\"Tab List on the Right\" does not set and apply the side";
    EXPECT_TRUE(std::regex_search(
        src, std::regex(R"(setTabListPanelSort\([^;]*\);\s*applyTabListPanelConfig\(\);)")))
        << "\"Tab List Sort\" does not set and apply the order";
}

// ANTS-5659 — a new tab brought the hidden tab bar back: four sites set
// its visibility from the tab count alone. One function now decides.
TEST(TabListPanel, Inv11OneFunctionDecidesTheTabBar) {
    const std::string src = ants_test::stripComments(ants_test::slurpMainWindow());
    ASSERT_FALSE(src.empty());
    const auto count = [&](const std::string &needle) {
        int n = 0;
        for (size_t at = src.find(needle); at != std::string::npos; at = src.find(needle, at + 1))
            ++n;
        return n;
    };
    const std::regex barShownOrHidden(
        R"((?:tabBar\(\)|m_coloredTabBar)\s*->\s*(?:setVisible|setHidden|show|hide)\s*\(|setTabBarAutoHide\s*\()");
    EXPECT_EQ(std::distance(std::sregex_iterator(src.begin(), src.end(), barShownOrHidden),
                            std::sregex_iterator()), 1)
        << "the tab bar's visibility is set outside updateTabBarVisibility()";
    const std::string body =
        ants_test::slurpFunctionBody(src, "void MainWindow::updateTabBarVisibility(");
    ASSERT_FALSE(body.empty());
    EXPECT_NE(body.find("setVisible("), std::string::npos);
    EXPECT_NE(body.find("count() > 1"), std::string::npos) << "one tab needs no bar";
    EXPECT_NE(body.find("tabListPanelHidesTabBar()"), std::string::npos)
        << "the side list's hide setting is ignored";
    // The definition, plus openShellTab, restoreSessions, performTabClose
    // and applyTabListPanelConfig.
    EXPECT_GE(count("updateTabBarVisibility()"), 5) << "a tab-count site does not call it";
}

TEST(TabListPanel, Inv7BothReloadPathsApplyThePanel) {
    const std::string src = ants_test::slurpMainWindow();
    ASSERT_FALSE(src.empty());
    const std::string reload =
        ants_test::slurpFunctionBody(src, "void MainWindow::onConfigFileChanged(");
    ASSERT_FALSE(reload.empty());
    EXPECT_NE(reload.find("reapplyConfig()"), std::string::npos);
    const std::string dialog =
        ants_test::slurpFunctionBody(src, "&SettingsDialog::settingsChanged, this, [this]()");
    ASSERT_FALSE(dialog.empty());
    EXPECT_NE(dialog.find("reapplyConfig()"), std::string::npos);
    const std::string shared =
        ants_test::slurpFunctionBody(src, "void MainWindow::reapplyConfig(");
    ASSERT_FALSE(shared.empty());
    EXPECT_NE(shared.find("applyTabListPanelConfig()"), std::string::npos);
}

// ---------------------------------------------------------------- INV-8 -----
// ANTS-5650 — the row's background is its Claude state colour, and the name
// stays readable under hover and selection.

namespace {

const QColor kDarkBg(0x1e, 0x1e, 0x2e);
const QColor kDarkText(0xcd, 0xd6, 0xf4);
const QColor kLightBg(0xef, 0xf1, 0xf5);

const Glyph kAllGlyphs[] = {Glyph::None,     Glyph::Idle,      Glyph::Thinking,
                            Glyph::ToolUse,  Glyph::Bash,      Glyph::Planning,
                            Glyph::Auditing, Glyph::Compacting, Glyph::AwaitingInput,
                            Glyph::Background};

// INV-4 — every Claude state has words, not only a colour.
TEST(TabListPanel, Inv4EveryStateHasALabel) {
    for (Glyph g : kAllGlyphs) {
        if (g == Glyph::None) continue;
        EXPECT_FALSE(TabListPanel::stateLabel(g).isEmpty())
            << "glyph " << static_cast<int>(g) << " has no state label";
    }
}

// Paints one row through the tree's own delegate, as the view would.
QImage paintRow(TabListPanel &panel, QTreeWidgetItem *row, QStyle::State extra) {
    QTreeWidget *tree = panel.treeForTest();
    const QModelIndex index = tree->indexFromItem(row);
    QStyleOptionViewItem opt;
    opt.initFrom(tree->viewport());
    opt.widget = tree;
    opt.rect = QRect(0, 0, 400, 32);
    opt.state |= QStyle::State_Enabled | QStyle::State_Active | extra;
    QImage img(opt.rect.size(), QImage::Format_ARGB32);
    img.fill(Qt::magenta);
    QPainter p(&img);
    tree->itemDelegateForIndex(index)->paint(&p, opt, index);
    return img;
}

}  // namespace

TEST(TabListPanel, Inv8FillIsTheStateColourOrThePanelBackground) {
    for (const QColor &bg : {kDarkBg, kLightBg}) {
        EXPECT_EQ(TabListPanel::rowPaint(Glyph::None, bg, false, false).fill, bg);
        for (Glyph g : kAllGlyphs) {
            if (g == Glyph::None) continue;
            EXPECT_EQ(TabListPanel::rowPaint(g, bg, false, false).fill,
                      ClaudeTabIndicator::color(g))
                << TabListPanel::stateLabel(g).toStdString();
        }
    }
}

TEST(TabListPanel, Inv8NameReadableOnEveryFillHoveredOrNot) {
    for (const QColor &bg : {kDarkBg, kLightBg}) {
        for (Glyph g : kAllGlyphs) {
            const auto rest = TabListPanel::rowPaint(g, bg, false, false);
            const auto hover = TabListPanel::rowPaint(g, bg, true, false);
            const std::string what = TabListPanel::stateLabel(g).toStdString();
            EXPECT_GE(ClaudeTabIndicator::contrastRatio(rest.ink, rest.fill), 4.5) << what;
            EXPECT_GE(ClaudeTabIndicator::contrastRatio(hover.ink, hover.fill), 4.5) << what;
            EXPECT_NE(hover.fill, rest.fill) << "hover must show: " << what;
        }
    }
}

// The reported bug: the app style sheet's item rules gave a hovered,
// selected row its background colour for both fill and text. These are
// those two rules, from src/themedstylesheet.cpp, with the theme filled in.
TEST(TabListPanel, Inv8HoveredCurrentRowStillShowsItsName) {
    Pages p;
    TabListPanel panel;
    panel.setThemeColors(kDarkBg, kDarkText);
    panel.setStyleSheet(QStringLiteral(
        "QTreeWidget { background-color: %1; color: %2;"
        "  selection-background-color: #89b4fa; selection-color: %1; }"
        "QTreeWidget::item:hover { background: %1; }")
                            .arg(kDarkBg.name(), kDarkText.name()));
    const QString title = QStringLiteral("A long tab name that runs well past the stripe");
    panel.setEntries({{&p.a, title, paletteColor(0), Glyph::Thinking}}, &p.a);
    const auto rows = tabRows(panel.treeForTest());
    ASSERT_EQ(rows.size(), 1);

    const QImage img = paintRow(panel, rows.at(0),
                                QStyle::State_Selected | QStyle::State_MouseOver);
    const auto want = TabListPanel::rowPaint(Glyph::Thinking, kDarkBg, true, false);
    // Measured against the row's own painted background, past the text.
    const QColor painted(img.pixel(380, img.height() / 2));
    int inkish = 0;
    for (int x = 80; x < 300; ++x)
        for (int y = 0; y < img.height(); ++y)
            if (ClaudeTabIndicator::contrastRatio(QColor(img.pixel(x, y)), painted) > 3.0)
                ++inkish;
    EXPECT_GT(inkish, 20) << "the name is not visible on a hovered current row";
    EXPECT_EQ(QColor(img.pixel(380, img.height() / 2)), want.fill)
        << "the row's background is not its hovered state colour";
    EXPECT_EQ(QColor(img.pixel(1, img.height() / 2)).rgb(), paletteColor(0).rgb())
        << "the tab colour stripe is missing";
}

// ANTS-5658 — at rest a state row fades from its state colour, under the
// name, into the panel background; hovered, it is one colour.
TEST(TabListPanel, Inv8RestingRowFadesIntoTheBackground) {
    for (const QColor &bg : {kDarkBg, kLightBg}) {
        for (Glyph g : kAllGlyphs) {
            const auto rest = TabListPanel::rowPaint(g, bg, false, false);
            const auto hover = TabListPanel::rowPaint(g, bg, true, false);
            const std::string what = TabListPanel::stateLabel(g).toStdString();
            EXPECT_EQ(rest.fade, bg) << what;
            EXPECT_EQ(hover.fade, hover.fill) << "hover must be one colour: " << what;
        }
    }
}

TEST(TabListPanel, Inv8PaintedRowIsAGradientWithAWiderStripe) {
    Pages p;
    TabListPanel panel;
    panel.setThemeColors(kDarkBg, kDarkText);
    const QString name = QStringLiteral("Ants Terminal");
    panel.setEntries({{&p.a, name, paletteColor(0), Glyph::Thinking},
                      {&p.b, QStringLiteral("y"), paletteColor(0), Glyph::None}},
                     &p.b);
    const auto rows = tabRows(panel.treeForTest());
    ASSERT_EQ(rows.size(), 2);
    const auto want = TabListPanel::rowPaint(Glyph::Thinking, kDarkBg, false, false);

    const QImage rest = paintRow(panel, rows.at(0), {});
    const int mid = rest.height() / 2;
    // 32px row: the ANTS-5650 stripe was max(5, 32/4) = 8px; now 11px.
    EXPECT_EQ(QColor(rest.pixel(10, mid)).rgb(), paletteColor(0).rgb())
        << "the stripe is not 3px wider";
    EXPECT_NE(QColor(rest.pixel(11, mid)).rgb(), paletteColor(0).rgb());
    const auto near = [](const QColor &a, const QColor &b) {
        return qAbs(a.red() - b.red()) <= 8 && qAbs(a.green() - b.green()) <= 8 &&
               qAbs(a.blue() - b.blue()) <= 8;
    };
    EXPECT_TRUE(near(QColor(rest.pixel(12, mid)), want.fill)) << "left end is not the state colour";
    EXPECT_TRUE(near(QColor(rest.pixel(399, mid)), want.fade)) << "right end is not the fade colour";
    EXPECT_FALSE(near(QColor(rest.pixel(12, mid)), QColor(rest.pixel(399, mid))))
        << "the resting row is one flat colour";
    // The name sits on the state colour: no fade until it ends. The stripe
    // is 11px and the pad max(6, 32/4) = 8px, so the name starts at 19.
    const int nameEnd = 19 + QFontMetrics(panel.treeForTest()->viewport()->font())
                                 .horizontalAdvance(name);
    ASSERT_LT(nameEnd, 380);
    EXPECT_EQ(QColor(rest.pixel(nameEnd - 1, 1)), want.fill) << "the fade starts under the name";
    EXPECT_FALSE(near(QColor(rest.pixel((nameEnd + 399) / 2, 1)), want.fill))
        << "nothing fades after the name";

    const QImage hover = paintRow(panel, rows.at(0), QStyle::State_MouseOver);
    const auto hoverWant = TabListPanel::rowPaint(Glyph::Thinking, kDarkBg, true, false);
    EXPECT_EQ(QColor(hover.pixel(12, mid)), hoverWant.fill);
    EXPECT_EQ(QColor(hover.pixel(399, mid)), hoverWant.fill) << "hover is not a full fill";
}

// ANTS-5660 — the current tab has no outline: its row fades from the state
// colour into the inverse of the panel background; hovered, one colour.
TEST(TabListPanel, Inv8CurrentRowFadesIntoTheInverseBackground) {
    for (const QColor &bg : {kDarkBg, kLightBg}) {
        const QColor inverse(255 - bg.red(), 255 - bg.green(), 255 - bg.blue());
        for (Glyph g : kAllGlyphs) {
            const std::string what = TabListPanel::stateLabel(g).toStdString();
            const auto cur = TabListPanel::rowPaint(g, bg, false, true);
            EXPECT_EQ(cur.fill, TabListPanel::rowPaint(g, bg, false, false).fill) << what;
            EXPECT_EQ(cur.fade, inverse) << what;
            EXPECT_GE(ClaudeTabIndicator::contrastRatio(cur.ink, cur.fill), 4.5) << what;
            const auto hover = TabListPanel::rowPaint(g, bg, true, true);
            EXPECT_EQ(hover.fade, hover.fill) << "hover must be one colour: " << what;
        }
    }
}

TEST(TabListPanel, Inv8PaintedCurrentRowHasNoOutline) {
    Pages p;
    TabListPanel panel;
    panel.setThemeColors(kDarkBg, kDarkText);
    panel.setEntries({{&p.a, QStringLiteral("Ants Terminal"), paletteColor(0), Glyph::Thinking}},
                     &p.a);
    const auto rows = tabRows(panel.treeForTest());
    ASSERT_EQ(rows.size(), 1);
    const auto want = TabListPanel::rowPaint(Glyph::Thinking, kDarkBg, false, true);
    const QImage img = paintRow(panel, rows.at(0), QStyle::State_Selected);
    // Where the outline ran: just inside the top edge, past the stripe.
    EXPECT_EQ(QColor(img.pixel(14, 1)), want.fill) << "the current row is still outlined";
    const QColor right(img.pixel(399, img.height() / 2));
    EXPECT_LE(qAbs(right.red() - want.fade.red()) + qAbs(right.green() - want.fade.green()) +
                  qAbs(right.blue() - want.fade.blue()),
              24)
        << "the right end is not the inverse background, it is " << right.name().toStdString();
}

// ---------------------------------------------------------------- INV-9 -----
// The tab bar's Rename edited over the tab bar, which the panel can hide.

namespace {

QLineEdit *openEditor(TabListPanel &panel, QTreeWidgetItem *row) {
    return qobject_cast<QLineEdit *>(
        panel.treeForTest()->indexWidget(panel.treeForTest()->indexFromItem(row)));
}

void closeEditor(TabListPanel &panel, QLineEdit *editor,
                 QAbstractItemDelegate::EndEditHint hint) {
    QAbstractItemDelegate *d = panel.treeForTest()->itemDelegate();
    if (hint != QAbstractItemDelegate::RevertModelCache) emit d->commitData(editor);
    emit d->closeEditor(editor, hint);
}

}  // namespace

TEST(TabListPanel, Inv9RightClickOnATabRowAsksForTheMenu) {
    Pages p;
    TabListPanel panel;
    panel.resize(300, 300);
    panel.show();
    panel.setEntries({{&p.a, QStringLiteral("a"), paletteColor(0), Glyph::None}}, &p.a);
    QTreeWidget *tree = panel.treeForTest();
    QVector<QWidget *> asked;
    QObject::connect(&panel, &TabListPanel::tabContextMenuRequested,
                     [&asked](QWidget *page) { asked << page; });

    QTreeWidgetItem *header = tree->topLevelItem(0);
    emit tree->customContextMenuRequested(tree->visualItemRect(header).center());
    EXPECT_TRUE(asked.isEmpty()) << "a header asked for a tab menu";

    emit tree->customContextMenuRequested(tree->visualItemRect(tabRows(tree).at(0)).center());
    ASSERT_EQ(asked.size(), 1);
    EXPECT_EQ(asked.at(0), &p.a);
}

TEST(TabListPanel, Inv9RenameEditsTheRowAndSendsAChangedName) {
    Pages p;
    const QString longTitle =
        QStringLiteral("A project name far longer than the thirty-character tab cut");
    TabListPanel panel;
    panel.resize(300, 300);
    panel.show();
    panel.setEntries({{&p.a, QStringLiteral("a"), QColor(), Glyph::None},
                      {&p.b, longTitle, QColor(), Glyph::None}},
                     &p.a);
    QVector<QPair<QWidget *, QString>> renamed;
    QObject::connect(&panel, &TabListPanel::tabRenamed,
                     [&renamed](QWidget *page, const QString &n) { renamed.append({page, n}); });

    ASSERT_TRUE(panel.startRename(&p.b));
    QTreeWidgetItem *row = tabRows(panel.treeForTest()).at(1);
    QLineEdit *editor = openEditor(panel, row);
    ASSERT_NE(editor, nullptr) << "no editor opened on the row";
    EXPECT_EQ(editor->text(), longTitle);

    // A refresh while typing must not delete the row under the editor.
    panel.setEntries({{&p.a, QStringLiteral("a"), QColor(), Glyph::Thinking},
                      {&p.b, longTitle, QColor(), Glyph::None}},
                     &p.a);
    ASSERT_EQ(tabRows(panel.treeForTest()).at(1), row);
    ASSERT_EQ(openEditor(panel, row), editor);

    editor->setText(QStringLiteral("Build"));
    closeEditor(panel, editor, QAbstractItemDelegate::SubmitModelCache);
    ASSERT_EQ(renamed.size(), 1);
    EXPECT_EQ(renamed.at(0).first, &p.b);
    EXPECT_EQ(renamed.at(0).second, QStringLiteral("Build"));
    // The refresh that arrived during the edit is applied once it closes.
    EXPECT_TRUE(tabRows(panel.treeForTest()).at(0)->toolTip(0).contains(
        QStringLiteral("Claude thinking")));
}

TEST(TabListPanel, Inv9EscapeSendsNothingAndKeepsTheTitle) {
    Pages p;
    TabListPanel panel;
    panel.resize(300, 300);
    panel.show();
    panel.setEntries({{&p.a, QStringLiteral("a"), QColor(), Glyph::None}}, &p.a);
    int renamed = 0;
    QObject::connect(&panel, &TabListPanel::tabRenamed, [&renamed] { ++renamed; });

    ASSERT_TRUE(panel.startRename(&p.a));
    QLineEdit *editor = openEditor(panel, tabRows(panel.treeForTest()).at(0));
    ASSERT_NE(editor, nullptr);
    editor->setText(QStringLiteral("typed then abandoned"));
    closeEditor(panel, editor, QAbstractItemDelegate::RevertModelCache);
    EXPECT_EQ(renamed, 0);
    EXPECT_EQ(tabRows(panel.treeForTest()).at(0)->text(0), QStringLiteral("a"));
    EXPECT_FALSE(panel.startRename(&p.b)) << "a page with no row opened an editor";
}

TEST(TabListPanel, Inv9MainWindowRoutesThePanelMenuAndRename) {
    const std::string src = ants_test::slurpMainWindow();
    ASSERT_FALSE(src.empty());
    const std::string apply =
        ants_test::slurpFunctionBody(src, "void MainWindow::applyTabListPanelConfig(");
    ASSERT_FALSE(apply.empty());
    EXPECT_NE(apply.find("showTabColorMenu(i, true)"), std::string::npos);
    const size_t renamed = apply.find("&TabListPanel::tabRenamed");
    ASSERT_NE(renamed, std::string::npos);
    EXPECT_NE(apply.find("setTabTitleForRemote(", renamed), std::string::npos);
    const std::string menu =
        ants_test::slurpFunctionBody(src, "void MainWindow::showTabColorMenu(");
    ASSERT_FALSE(menu.empty());
    EXPECT_NE(menu.find("startRename("), std::string::npos);
}

// --------------------------------------------------------------- INV-10 -----

namespace {

QStringList rowTitles(QTreeWidget *tree) {
    QStringList out;
    for (QTreeWidgetItem *row : tabRows(tree)) out << row->text(0);
    return out;
}

// Tab order: "tab 10", "Beta", "alpha", "Tab 2"; b and d share a colour.
void setMixedEntries(TabListPanel &panel, Pages &p) {
    panel.setEntries({{&p.a, QStringLiteral("tab 10"), QColor(), Glyph::None},
                      {&p.b, QStringLiteral("Beta"), paletteColor(0), Glyph::None},
                      {&p.c, QStringLiteral("alpha"), QColor(), Glyph::None},
                      {&p.d, QStringLiteral("Tab 2"), paletteColor(0), Glyph::None}},
                     &p.a);
}

}  // namespace

TEST(TabListPanel, Inv10SortKeysParseWithColourAsTheFallback) {
    using S = TabListPanel::SortMode;
    EXPECT_EQ(TabListPanel::sortModeFromKey(QStringLiteral("colour")), S::ByColour);
    EXPECT_EQ(TabListPanel::sortModeFromKey(QStringLiteral("colour_az")), S::ByColourAZ);
    EXPECT_EQ(TabListPanel::sortModeFromKey(QStringLiteral("az")), S::AZ);
    EXPECT_EQ(TabListPanel::sortModeFromKey(QStringLiteral("tab_order")), S::TabOrder);
    EXPECT_EQ(TabListPanel::sortModeFromKey(QStringLiteral("nonsense")), S::ByColour);
    EXPECT_EQ(TabListPanel::sortModeFromKey(QString()), S::ByColour);
    for (S m : {S::ByColour, S::ByColourAZ, S::AZ, S::TabOrder})
        EXPECT_EQ(TabListPanel::sortModeFromKey(TabListPanel::sortModeKey(m)), m);
}

TEST(TabListPanel, Inv10AZListsEveryRowWithNoHeaders) {
    Pages p;
    TabListPanel panel;
    panel.setSortMode(TabListPanel::SortMode::AZ);
    setMixedEntries(panel, p);
    QTreeWidget *tree = panel.treeForTest();
    ASSERT_EQ(tree->topLevelItemCount(), 4) << "A–Z has no colour headers";
    // Case ignored; numbers in number order.
    EXPECT_EQ(rowTitles(tree), (QStringList{"alpha", "Beta", "Tab 2", "tab 10"}));
}

TEST(TabListPanel, Inv10AZKeepsTabOrderBetweenEqualNames) {
    Pages p;
    TabListPanel panel;
    panel.setSortMode(TabListPanel::SortMode::AZ);
    panel.setEntries({{&p.a, QStringLiteral("same"), QColor(), Glyph::None},
                      {&p.b, QStringLiteral("Same"), QColor(), Glyph::None},
                      {&p.c, QStringLiteral("same"), QColor(), Glyph::None}},
                     &p.a);
    const auto rows = tabRows(panel.treeForTest());
    ASSERT_EQ(rows.size(), 3);
    EXPECT_EQ(rows.at(0)->data(0, Qt::UserRole + 1).value<QObject *>(), &p.a);
    EXPECT_EQ(rows.at(1)->data(0, Qt::UserRole + 1).value<QObject *>(), &p.b);
    EXPECT_EQ(rows.at(2)->data(0, Qt::UserRole + 1).value<QObject *>(), &p.c);
}

TEST(TabListPanel, Inv10TabOrderListsEveryRowWithNoHeaders) {
    Pages p;
    TabListPanel panel;
    panel.setSortMode(TabListPanel::SortMode::TabOrder);
    setMixedEntries(panel, p);
    QTreeWidget *tree = panel.treeForTest();
    ASSERT_EQ(tree->topLevelItemCount(), 4);
    EXPECT_EQ(rowTitles(tree), (QStringList{"tab 10", "Beta", "alpha", "Tab 2"}));
}

TEST(TabListPanel, Inv10ColourAZSortsInsideEachGroup) {
    Pages p;
    TabListPanel panel;
    panel.setSortMode(TabListPanel::SortMode::ByColourAZ);
    setMixedEntries(panel, p);
    QTreeWidget *tree = panel.treeForTest();
    ASSERT_EQ(tree->topLevelItemCount(), 2);
    EXPECT_EQ(tree->topLevelItem(0)->text(0), paletteName(0));
    EXPECT_EQ(tree->topLevelItem(1)->text(0), QStringLiteral("No colour"));
    EXPECT_EQ(rowTitles(tree), (QStringList{"Beta", "Tab 2", "alpha", "tab 10"}));
}

TEST(TabListPanel, Inv10ColourIsTheDefaultAndKeepsTabOrderInsideGroups) {
    Pages p;
    TabListPanel panel;
    setMixedEntries(panel, p);
    EXPECT_EQ(rowTitles(panel.treeForTest()),
              (QStringList{"Beta", "Tab 2", "tab 10", "alpha"}));
}

TEST(TabListPanel, Inv10ChangingTheModeRebuildsTheRows) {
    Pages p;
    TabListPanel panel;
    setMixedEntries(panel, p);
    panel.setSortMode(TabListPanel::SortMode::AZ);
    EXPECT_EQ(rowTitles(panel.treeForTest()),
              (QStringList{"alpha", "Beta", "Tab 2", "tab 10"}));
}

TEST(TabListPanel, Inv10SortKeyRoundTripsThroughConfig) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    guard.setEnv("XDG_CONFIG_HOME", tmp.path().toUtf8());
    {
        Config c;
        EXPECT_EQ(c.tabListPanelSort(), QStringLiteral("colour"));
        c.setTabListPanelSort(QStringLiteral("az"));
    }
    Config again;
    EXPECT_EQ(again.tabListPanelSort(), QStringLiteral("az"));
}

TEST(TabListPanel, Inv10ReloadPassesTheSortToThePanel) {
    const std::string src = ants_test::slurpMainWindow();
    ASSERT_FALSE(src.empty());
    const std::string apply =
        ants_test::slurpFunctionBody(src, "void MainWindow::applyTabListPanelConfig(");
    ASSERT_FALSE(apply.empty());
    EXPECT_NE(apply.find("setSortMode("), std::string::npos);
    EXPECT_NE(apply.find("tabListPanelSort()"), std::string::npos);
}

// --------------------------------------------------------------- INV-12 -----
// ANTS-5709 — a close mark on each tab row, clicked with a real mouse.

TEST(TabListPanel, Inv12CloseMarkClosesAndDoesNotSwitch) {
    Pages p;
    ShownPanel s;
    s.panel.setEntries({{&p.a, QStringLiteral("a"), QColor(), Glyph::None},
                        {&p.b, QStringLiteral("b"), QColor(), Glyph::None}},
                       &p.a);
    QTreeWidget *tree = s.panel.treeForTest();
    const auto rows = tabRows(tree);
    ASSERT_EQ(rows.size(), 2);
    QVector<QWidget *> closed, activated;
    QObject::connect(&s.panel, &TabListPanel::tabCloseRequested,
                     [&closed](QWidget *page) { closed << page; });
    QObject::connect(&s.panel, &TabListPanel::tabActivated,
                     [&activated](QWidget *page) { activated << page; });

    const QRect row = tree->visualItemRect(rows.at(1));
    ASSERT_TRUE(row.isValid());
    const QRect mark = TabListPanel::closeButtonRect(row);
    ASSERT_TRUE(row.contains(mark)) << "the close mark lies outside its row";
    QTest::mouseClick(tree->viewport(), Qt::LeftButton, {}, mark.center());
    ASSERT_EQ(closed.size(), 1);
    EXPECT_EQ(closed.at(0), &p.b);
    EXPECT_TRUE(activated.isEmpty()) << "a click on the close mark also switched tabs";

    // The rest of the row still switches, and closes nothing.
    QTest::mouseClick(tree->viewport(), Qt::LeftButton, {},
                      QPoint(row.left() + 20, row.center().y()));
    EXPECT_EQ(closed.size(), 1);
    ASSERT_EQ(activated.size(), 1);
    EXPECT_EQ(activated.at(0), &p.b);
}

// ANTS-6741 — a row under a still mouse keeps its hover colour, and its
// close mark its wash, when another tab's new title rebuilds the rows.
TEST(TabListPanel, Inv8HoverSurvivesARebuild) {
    Pages p;
    ShownPanel s;
    s.panel.setThemeColors(kDarkBg, kDarkText);
    s.panel.setEntries({{&p.a, QStringLiteral("a"), QColor(), Glyph::Thinking},
                        {&p.b, QStringLiteral("b"), QColor(), Glyph::None}},
                       &p.b);
    QTreeWidget *tree = s.panel.treeForTest();
    QWidget *vp = tree->viewport();
    const QRect row = tree->visualItemRect(tabRows(tree).at(0));
    ASSERT_TRUE(row.isValid());
    // Past the name, short of the close mark: at rest the row fades here.
    const QPoint probe(TabListPanel::closeButtonRect(row).left() - 6, row.center().y());
    const QColor hovered = TabListPanel::rowPaint(Glyph::Thinking, kDarkBg, true, false).fill;
    const auto pixel = [&] { return QColor(vp->grab().toImage().pixel(probe)).rgb(); };

    const QPoint at(row.left() + 20, row.center().y());
    QMouseEvent move(QEvent::MouseMove, QPointF(at), vp->mapToGlobal(QPointF(at)), Qt::NoButton,
                     Qt::NoButton, Qt::NoModifier);
    QCoreApplication::sendEvent(vp, &move);
    ASSERT_EQ(pixel(), hovered.rgb()) << "the row under the mouse is not hovered";

    // Another tab's title changes; the mouse does not move.
    s.panel.setEntries({{&p.a, QStringLiteral("a"), QColor(), Glyph::Thinking},
                        {&p.b, QStringLiteral("b2"), QColor(), Glyph::None}},
                       &p.b);
    EXPECT_EQ(pixel(), hovered.rgb()) << "a rebuild dropped the hover colour";
}

// ANTS-8107 — a program can change its state many times a second.
TEST(TabListPanel, Inv12AStateChangeKeepsAClickOnTheCloseMark) {
    Pages p;
    ShownPanel s;
    const QColor colour = paletteColor(0);   // rows under a header
    s.panel.setEntries({{&p.a, QStringLiteral("a"), colour, Glyph::None},
                        {&p.b, QStringLiteral("b"), colour, Glyph::Thinking, QStringLiteral("make: working")}},
                       &p.a);
    QTreeWidget *tree = s.panel.treeForTest();
    QVector<QWidget *> closed;
    QObject::connect(&s.panel, &TabListPanel::tabCloseRequested, [&closed](QWidget *page) { closed << page; });
    const QPoint mark = TabListPanel::closeButtonRect(tree->visualItemRect(tabRows(tree).at(1))).center();
    QTest::mousePress(tree->viewport(), Qt::LeftButton, {}, mark);
    s.panel.setEntries({{&p.a, QStringLiteral("a"), colour, Glyph::Bash},
                        {&p.b, QStringLiteral("b"), colour, Glyph::AwaitingInput, QStringLiteral("make: <b>?")}},
                       &p.a);
    const auto rows = tabRows(tree);
    EXPECT_TRUE(rows.at(0)->toolTip(0).contains(TabListPanel::stateLabel(Glyph::Bash)));
    EXPECT_EQ(rows.at(1)->data(0, Qt::AccessibleTextRole).toString(), "b, make: <b>?");
    EXPECT_FALSE(rows.at(1)->toolTip(0).contains("<b>"));
    QTest::mouseRelease(tree->viewport(), Qt::LeftButton, {}, mark);
    EXPECT_EQ(closed, QVector<QWidget *>{&p.b});
}

TEST(TabListPanel, Inv12HeadersHaveNoCloseMark) {
    Pages p;
    ShownPanel s;
    s.panel.setEntries({{&p.a, QStringLiteral("a"), paletteColor(0), Glyph::None}}, &p.a);
    QTreeWidget *tree = s.panel.treeForTest();
    QTreeWidgetItem *header = tree->topLevelItem(0);
    ASSERT_NE(header, nullptr);
    ASSERT_GT(header->childCount(), 0) << "expected a colour header";
    int closed = 0;
    QObject::connect(&s.panel, &TabListPanel::tabCloseRequested,
                     [&closed](QWidget *) { ++closed; });
    const QRect mark = TabListPanel::closeButtonRect(tree->visualItemRect(header));
    QTest::mouseClick(tree->viewport(), Qt::LeftButton, {}, mark.center());
    EXPECT_EQ(closed, 0);
}

TEST(TabListPanel, Inv12MainWindowClosesThroughCloseTab) {
    const std::string src = ants_test::slurpMainWindow();
    ASSERT_FALSE(src.empty());
    const std::string apply =
        ants_test::slurpFunctionBody(src, "void MainWindow::applyTabListPanelConfig(");
    ASSERT_FALSE(apply.empty());
    const auto at = apply.find("&TabListPanel::tabCloseRequested");
    ASSERT_NE(at, std::string::npos) << "the panel's close request is not connected";
    EXPECT_NE(apply.find("closeTab(", at), std::string::npos)
        << "the panel must close through closeTab, the tab bar's x path";
}

// --------------------------------------------------------------- INV-13 -----

TEST(TabListPanel, Inv13MenuHasCloseAndAColourSubMenu) {
    const std::string src = ants_test::slurpMainWindow();
    ASSERT_FALSE(src.empty());
    const std::string body = ants_test::slurpFunctionBody(src, "void MainWindow::showTabColorMenu(");
    ASSERT_FALSE(body.empty());
    const auto close = body.find("\"Close Tab\"");
    ASSERT_NE(close, std::string::npos) << "the tab menu has no Close Tab item";
    EXPECT_NE(body.find("closeTab(", close), std::string::npos)
        << "Close Tab must call closeTab";
    const auto sub = body.find("addMenu(");
    ASSERT_NE(sub, std::string::npos) << "the colours are not in a sub-menu";
    EXPECT_NE(body.find("\"Colour\"", sub), std::string::npos);
    EXPECT_EQ(body.find("menu.addAction(ce.name)"), std::string::npos)
        << "a colour is still on the top level of the menu";
}
