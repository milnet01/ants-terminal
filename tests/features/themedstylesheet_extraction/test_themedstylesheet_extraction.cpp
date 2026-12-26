// Feature-conformance test for ANTS-1147 (0.7.74) —
// themedstylesheet extracted from mainwindow.cpp into
// src/themedstylesheet.{cpp,h}. Hybrid harness: source-grep for
// INVs 1-7, unit-level helper tests for INV-8.
//
// Links against src/themedstylesheet.cpp + src/themes.cpp + Qt6::Core
// + Qt6::Gui (for QColor) so INV-8 can call the pure helpers
// directly without instantiating any QWidget.

#include <cstdio>
#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"
#include <string>

#include <QAbstractItemView>
#include <QCheckBox>
#include <QColor>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFont>
#include <QFontMetrics>
#include <QImage>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMenuBar>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRadioButton>
#include <QRegularExpression>
#include <QSpinBox>
#include <QStatusBar>
#include <QString>
#include <QStyle>
#include <QStyleOptionButton>
#include <QStyleOptionMenuItem>
#include <QStyleOptionTab>
#include <QStyleOptionToolButton>
#include <QStyleOptionViewItem>
#include <QTabBar>
#include <QTableWidget>
#include <QTextBrowser>
#include <QTextEdit>
#include <QToolButton>
#include <QTreeWidget>

#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <memory>

#include "themedstylesheet.h"
#include "themes.h"

#ifndef ANTS_MAINWINDOW_SOURCES
#error "ANTS_MAINWINDOW_SOURCES compile definition required"
#endif
#ifndef SRC_MAINWINDOW_H_PATH
#error "SRC_MAINWINDOW_H_PATH compile definition required"
#endif
#ifndef SRC_THEMEDSTYLESHEET_CPP_PATH
#error "SRC_THEMEDSTYLESHEET_CPP_PATH compile definition required"
#endif
#ifndef SRC_THEMEDSTYLESHEET_H_PATH
#error "SRC_THEMEDSTYLESHEET_H_PATH compile definition required"
#endif

namespace {


bool contains(const std::string &hay, const std::string &needle) {
    return hay.find(needle) != std::string::npos;
}

bool containsQ(const QString &hay, const char *needle) {
    return hay.contains(QString::fromUtf8(needle));
}

void fail(const char *label, const std::string &why) {
    ADD_FAILURE() << "[" << label << "] " << why;
}

std::size_t lineCount(const std::string &text) {
    std::size_t n = 0;
    for (char c : text) if (c == '\n') ++n;
    return n + (text.empty() ? 0 : 1);
}

}  // namespace

TEST(ThemedstylesheetExtraction, Main) {

    const std::string mw     = ants_test::slurpMainWindow();
    const std::string mwH    = ants_test::slurpFile(SRC_MAINWINDOW_H_PATH);
    const std::string tssCpp = ants_test::slurpFile(SRC_THEMEDSTYLESHEET_CPP_PATH);
    const std::string tssH   = ants_test::slurpFile(SRC_THEMEDSTYLESHEET_H_PATH);

    if (mw.empty())  { fail("setup", "mainwindow.cpp not readable"); return; }
    if (mwH.empty()) { fail("setup", "mainwindow.h not readable"); return; }

    // INV-1 — six public-helper signatures byte-for-byte.
    if (tssH.empty())
        { fail("INV-1", "src/themedstylesheet.h not present — extraction not done"); return; }
    if (!contains(tssH, "namespace themedstylesheet"))
        { fail("INV-1", "themedstylesheet.h missing `namespace themedstylesheet`"); }
    static const char *kSignatures[] = {
        "QString buildAppStylesheet(const Theme &theme);",
        "QString buildMenuBarStylesheet(const Theme &theme);",
        "QString buildStatusMessageStylesheet(const Theme &theme);",
        "QString buildStatusProcessStylesheet(const Theme &theme);",
        "QString buildGitSeparatorStylesheet(const Theme &theme);",
        "QString buildChipStylesheet(const Theme &theme, const QColor &fgColor, int leftMarginPx);",
    };
    for (const char *sig : kSignatures) {
        if (!contains(tssH, sig))
            { fail("INV-1", std::string("themedstylesheet.h missing signature `") + sig + "`"); }
    }

    // INV-2 — migrated QSS selectors byte-for-byte in the new TU.
    // (QProgressBar::chunk excluded — non-distinctive vs claudestatuswidgets.cpp.)
    if (tssCpp.empty())
        { fail("INV-2", "src/themedstylesheet.cpp not present — extraction not done"); return; }
    // NB: the QTabBar::close-button data-URI SVG markers were removed in
    // ANTS-2098 — that QSS rule never rendered (Qt6 QSS can't load a
    // `data:` image) and was deleted; the close glyph is now a themed
    // QToolButton drawn by ColoredTabBar, not a stylesheet image.
    static const char *kQssMarkers[] = {
        "QMainWindow {",
        "QMenuBar::item:hover",
        "QMenuBar::item:selected",
        "QTabBar::tab:selected",
        "QPushButton:hover:enabled",
        "QDialog {",
        "QListWidget#commandPaletteList",
        "QScrollBar:vertical",
        "QToolTip {",
        "border-radius: 3px",
        "font-weight: 600",
    };
    for (const char *m : kQssMarkers) {
        if (!contains(tssCpp, m))
            { fail("INV-2", std::string("themedstylesheet.cpp missing QSS marker `") + m + "`"); }
    }

    // INV-3 — distinctive QSS markers no longer present in mainwindow.cpp.
    static const char *kRemovedFromMw[] = {
        "data:image/svg+xml;utf8",
        "QListWidget#commandPaletteList::item:selected",
        "QPushButton:hover:enabled",
    };
    for (const char *m : kRemovedFromMw) {
        if (contains(mw, m))
            { fail("INV-3", std::string("mainwindow.cpp still contains migrated QSS marker `") + m + "`"); }
    }

    // INV-4 — applyTheme calls each of the six helpers.
    static const char *kHelperCalls[] = {
        "themedstylesheet::buildAppStylesheet(",
        "themedstylesheet::buildMenuBarStylesheet(",
        "themedstylesheet::buildStatusMessageStylesheet(",
        "themedstylesheet::buildStatusProcessStylesheet(",
        "themedstylesheet::buildGitSeparatorStylesheet(",
        "themedstylesheet::buildChipStylesheet(",
    };
    const std::string applyTheme =
        ants_test::slurpFunctionBody(mw, "void MainWindow::applyTheme(");
    if (applyTheme.empty()) fail("INV-4", "MainWindow::applyTheme not found");
    for (const char *c : kHelperCalls) {
        if (!contains(applyTheme, c))
            { fail("INV-4", std::string("applyTheme missing call to `") + c + "`"); }
    }

    // INV-9 — the tab bar limits a tab's colour wash by the same text colour
    // the stylesheet draws the name in.
    if (!contains(applyTheme, "setTabTextColors(themedstylesheet::mutedText(theme),"))
        { fail("INV-9", "applyTheme gives the tab bar another resting text colour"); }

    // INV-5 — showRepoBadges reuses buildChipStylesheet. The
    // function definition + a buildChipStylesheet call inside it.
    {
        const auto sigPos = mw.find("void MainWindow::showRepoBadges(");
        if (sigPos == std::string::npos)
            { fail("INV-5", "mainwindow.cpp missing MainWindow::showRepoBadges"); return; }
        const auto nextDef = mw.find("\nvoid MainWindow::", sigPos + 1);
        const std::string body = mw.substr(sigPos,
            nextDef == std::string::npos ? std::string::npos : nextDef - sigPos);
        if (!contains(body, "themedstylesheet::buildChipStylesheet("))
            { fail("INV-5", "showRepoBadges no longer reuses buildChipStylesheet"); }
    }

    // INV-6 — cache-and-compare guard locked in.
    // ANTS-1147 debt-sweep: m_lastBranchChipPrimary + m_lastBranchChipTheme
    // were write-only when the spec landed; deleted in the post-1147 sweep
    // since the QSS string already encodes (theme × primary × margin)
    // and the cache compare uses only the string. INV-6 now asserts the
    // two surviving members.
    static const char *kCacheMembers[] = {
        "m_lastBranchChipValid",
        "m_lastBranchChipQss",
    };
    for (const char *m : kCacheMembers) {
        if (!contains(mwH, m))
            { fail("INV-6", std::string("mainwindow.h missing cache member `") + m + "`"); }
    }
    {
        const auto sigPos = mw.find("void MainWindow::updateStatusBar(");
        if (sigPos == std::string::npos)
            { fail("INV-6", "mainwindow.cpp missing MainWindow::updateStatusBar"); return; }
        const auto nextDef = mw.find("\nvoid MainWindow::", sigPos + 1);
        const std::string body = mw.substr(sigPos,
            nextDef == std::string::npos ? std::string::npos : nextDef - sigPos);
        if (!contains(body, "themedstylesheet::buildChipStylesheet("))
            { fail("INV-6", "updateStatusBar does not call themedstylesheet::buildChipStylesheet"); }
        if (!contains(body, "newQss != m_lastBranchChipQss"))
            { fail("INV-6", "updateStatusBar missing string-comparison guard `newQss != m_lastBranchChipQss`"); }
        if (!contains(body, "m_lastBranchChipValid = true"))
            { fail("INV-6", "updateStatusBar missing `m_lastBranchChipValid = true` post-update"); }
    }

    // INV-7 — one-sided LoC floor on the new file.
    const std::size_t tssLoc = lineCount(tssCpp);
    if (tssLoc < 200)
        { fail("INV-7",
            "themedstylesheet.cpp has only " + std::to_string(tssLoc) +
            " lines; sanity floor is 200"); }

    // INV-8 — unit-level helper tests. Direct calls into the
    // pure functions; assert structural substrings.
    // Copy, not a reference: Themes::byName returns a ref into the stable
    // static table (non-dangling), but GCC's -Wdangling-reference heuristic
    // false-positives on `const T& = func_returning_ref(arg)`. Theme is a
    // small value struct, so a copy is free here and keeps the build clean.
    const Theme theme = Themes::byName(QStringLiteral("dark"));
    {
        const QString app = themedstylesheet::buildAppStylesheet(theme);
        if (!containsQ(app, "QMainWindow { background-color:"))
            { fail("INV-8", "buildAppStylesheet missing QMainWindow rule"); }
        if (!containsQ(app, "QPushButton:hover:enabled"))
            { fail("INV-8", "buildAppStylesheet missing QPushButton:hover:enabled rule"); }
        // (No tab-close data-URI assertion — that QSS rule was removed in
        // ANTS-2098; it never rendered, the close glyph is a themed
        // QToolButton drawn by ColoredTabBar now.)
    }
    {
        const QString chip4 =
            themedstylesheet::buildChipStylesheet(theme, QColor("#00ff00"), 4);
        if (!containsQ(chip4, "color: #00ff00"))
            { fail("INV-8", "buildChipStylesheet didn't render fgColor `#00ff00`"); }
        if (!containsQ(chip4, "margin: 2px 6px 2px 4px"))
            { fail("INV-8", "buildChipStylesheet didn't render leftMarginPx=4"); }
        if (!containsQ(chip4, "border-radius: 3px"))
            { fail("INV-8", "buildChipStylesheet missing border-radius"); }
        if (!containsQ(chip4, "font-weight: 600"))
            { fail("INV-8", "buildChipStylesheet missing font-weight: 600"); }
    }
    {
        const QString chip0 =
            themedstylesheet::buildChipStylesheet(theme, QColor("#ff0000"), 0);
        if (!containsQ(chip0, "margin: 2px 6px 2px 0"))
            { fail("INV-8", "buildChipStylesheet didn't render leftMarginPx=0 (visibility-badge variant)"); }
    }

    std::fprintf(stderr,
        "OK — themedstylesheet extraction INVs hold "
        "(themedstylesheet.cpp = %zu LoC).\n",
        tssLoc);
}

namespace {

// WCAG 2.1 contrast ratio between two colours.
double contrastRatio(const QColor &a, const QColor &b) {
    const auto lin = [](int c) {
        const double v = c / 255.0;
        return v <= 0.03928 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4);
    };
    const auto lum = [&](const QColor &c) {
        return 0.2126 * lin(c.red()) + 0.7152 * lin(c.green())
             + 0.0722 * lin(c.blue());
    };
    const double la = lum(a), lb = lum(b);
    return (std::max(la, lb) + 0.05) / (std::min(la, lb) + 0.05);
}

// The text colour a `selector { … }` rule sets, or an invalid colour.
QColor ruleTextColour(const QString &qss, const QString &selector) {
    const QRegularExpression rule(
        QRegularExpression::escape(selector) + QStringLiteral("\\s*\\{([^}]*)\\}"));
    const QString body = rule.match(qss).captured(1);
    const QRegularExpression colour(
        QStringLiteral("(?:^|;)\\s*color:\\s*(#[0-9a-fA-F]{6})"));
    return QColor(colour.match(body).captured(1));
}

}  // namespace

// ANTS-5576 — a highlighted menu-bar entry stays readable. In every built-in
// theme, each highlight state names its own text colour, and that colour reads
// at 4.5:1 or better against the highlight, in both stylesheets that style it.
TEST(ThemedstylesheetExtraction, Ants5576MenuBarHighlightTextIsReadable) {
    for (const Theme &theme : Themes::all()) {
        const QString builders[] = {
            themedstylesheet::buildMenuBarStylesheet(theme),
            themedstylesheet::buildAppStylesheet(theme),
        };
        for (const QString &qss : builders) {
            for (const char *state : {"hover", "selected", "pressed"}) {
                const QString selector =
                    QStringLiteral("QMenuBar::item:") + QLatin1String(state);
                const QColor text = ruleTextColour(qss, selector);
                ASSERT_TRUE(text.isValid())
                    << theme.name.toStdString() << ": " << selector.toStdString()
                    << " sets no text colour";
                EXPECT_GE(contrastRatio(text, theme.accent), 4.5)
                    << theme.name.toStdString() << ": " << selector.toStdString()
                    << " text " << text.name().toStdString() << " on highlight "
                    << theme.accent.name().toStdString();
            }
        }
    }
}

namespace {

enum class ButtonKind { Push, RoadmapTool, PulsingChip };

// One button of each kind the application stylesheet has rules for, with
// letters large enough that their strokes hold whole pixels of the text colour.
std::unique_ptr<QAbstractButton> styledButton(ButtonKind kind, const QString &sheet) {
    std::unique_ptr<QAbstractButton> button;
    if (kind == ButtonKind::RoadmapTool) {
        button = std::make_unique<QToolButton>();
        button->setObjectName(QStringLiteral("roadmap-contrast-test"));
    } else {
        button = std::make_unique<QPushButton>();
    }
    if (kind == ButtonKind::PulsingChip) {
        button->setObjectName(QStringLiteral("claudeModelStateBtn"));
        button->setProperty("pulse", true);
    }
    QFont font = button->font();
    font.setPixelSize(40);
    font.setBold(true);
    button->setFont(font);
    button->setStyleSheet(sheet);
    button->resize(240, 90);
    button->ensurePolished();
    return button;
}

// Draws the button in one state, through the style that applies the stylesheet.
QImage drawButton(QAbstractButton &button, QStyle::State state) {
    QImage image(button.size(), QImage::Format_RGB32);
    image.fill(Qt::magenta);
    QPainter painter(&image);
    if (qobject_cast<QToolButton *>(&button)) {
        QStyleOptionToolButton opt;
        opt.initFrom(&button);
        opt.state = state;
        opt.text = QStringLiteral("MMM");
        opt.font = button.font();
        opt.subControls = QStyle::SC_ToolButton;
        opt.toolButtonStyle = Qt::ToolButtonTextOnly;
        button.style()->drawComplexControl(QStyle::CC_ToolButton, &opt, &painter, &button);
    } else {
        QStyleOptionButton opt;
        opt.initFrom(&button);
        opt.state = state;
        opt.text = QStringLiteral("MMM");
        button.style()->drawControl(QStyle::CE_PushButton, &opt, &painter, &button);
    }
    return image;
}

// The contrast between the fill and the text inside `area`, both read off the
// drawing. The fill is the pixel halfway down the area's left edge, so the area
// must start left of the text; the text is the pixel that stands out most, as
// smoothed edges fall between.
double drawnTextContrast(const QImage &image, const QRect &area) {
    const QColor fill = image.pixelColor(area.left(), area.center().y());
    double most = 1.0;
    for (int y = area.top(); y <= area.bottom(); ++y)
        for (int x = area.left(); x <= area.right(); ++x)
            most = std::max(most, Themes::contrastRatio(image.pixelColor(x, y), fill));
    return most;
}

}  // namespace

// INV-9
TEST(ThemedstylesheetExtraction, Ants7885ButtonTextIsReadableInEveryState) {
    constexpr QStyle::State kOn = QStyle::State_Enabled;
    const struct {
        const char *name;
        QStyle::State state;
        double floor;
    } states[] = {
        {"normal", kOn, 4.5},
        {"hover", kOn | QStyle::State_MouseOver, 4.5},
        {"pressed by mouse", kOn | QStyle::State_MouseOver | QStyle::State_Sunken, 4.5},
        {"pressed by keyboard", kOn | QStyle::State_Sunken, 4.5},
        {"checked", kOn | QStyle::State_On, 4.5},
        {"checked, hover", kOn | QStyle::State_On | QStyle::State_MouseOver, 4.5},
        {"checked, pressed by mouse",
         kOn | QStyle::State_On | QStyle::State_MouseOver | QStyle::State_Sunken, 4.5},
        // WCAG 1.4.3 exempts a disabled control; the user asked for 3:1.
        {"disabled", QStyle::State_None, 3.0},
    };
    const struct {
        const char *name;
        ButtonKind kind;
    } kinds[] = {
        {"push button", ButtonKind::Push},
        {"roadmap tool button", ButtonKind::RoadmapTool},
        {"pulsing model chip", ButtonKind::PulsingChip},
    };
    int measured = 0;
    for (const Theme &theme : Themes::all()) {
        if (theme.isUserTheme) continue;
        const QString sheet = themedstylesheet::buildAppStylesheet(theme);
        for (const auto &kind : kinds) {
            const auto button = styledButton(kind.kind, sheet);
            for (const auto &s : states) {
                const QImage image = drawButton(*button, s.state);
                // 6 px clears the border and its rounded corners.
                const double ratio =
                    drawnTextContrast(image, image.rect().adjusted(6, 6, -6, -6));
                ++measured;
                EXPECT_GE(ratio, s.floor) << theme.name.toStdString() << ": "
                                          << kind.name << ", " << s.name;
            }
        }
    }
    EXPECT_GT(measured, 0) << "no built-in theme was measured";
}

namespace {

// The spaces leave bare fill at the left of the text.
const QString kSampleText = QStringLiteral("  MMM  ");
const QSize kSampleSize(300, 90);

QFont sampleFont() {
    QFont font;
    font.setPixelSize(40);
    font.setBold(true);
    return font;
}

// A strip across the middle of a sample, from left of its letters to
// `right`: only the row or the selection itself shows there.
QRect middleStrip(int right) {
    return QRect(QPoint(22, kSampleSize.height() / 2 - 10),
                 QPoint(right, kSampleSize.height() / 2 + 9));
}

void applySheet(QWidget &w, const QString &sheet) {
    w.setStyleSheet(sheet);
    w.setFont(sampleFont());
    w.resize(kSampleSize);
    w.ensurePolished();
}

// Draws one item of `w` in `state` through the style that applies the
// stylesheet. `opt` arrives with its type's own fields set.
template <typename Option>
QImage drawItem(QWidget &w, QStyle::ControlElement element, Option opt,
                QStyle::State state) {
    opt.initFrom(&w);
    opt.state = QStyle::State_Enabled | QStyle::State_Active | state;
    opt.rect = QRect(QPoint(0, 0), kSampleSize);
    opt.fontMetrics = QFontMetrics(sampleFont());
    opt.text = kSampleText;
    QImage image(kSampleSize, QImage::Format_RGB32);
    image.fill(Qt::magenta);
    QPainter painter(&image);
    painter.setFont(sampleFont());
    w.style()->drawControl(element, &opt, &painter, &w);
    painter.end();
    return image;
}

template <typename Option>
double itemContrast(QWidget &w, QStyle::ControlElement element, const Option &opt,
                    QStyle::State state) {
    return drawnTextContrast(drawItem(w, element, opt, state), middleStrip(250));
}

// Measures the text a field shows selected: the pixel that stands out most
// from `highlight`, inside the block painted in it. 0 when nothing is.
double selectionContrast(QWidget &field, const QColor &highlight) {
    QImage image(kSampleSize, QImage::Format_RGB32);
    image.fill(Qt::magenta);
    field.render(&image);
    QRect block;
    for (int y = 0; y < image.height(); ++y)
        for (int x = 0; x < image.width(); ++x)
            if (image.pixelColor(x, y) == highlight) block |= QRect(x, y, 1, 1);
    double most = 0;
    for (int y = block.top(); y <= block.bottom(); ++y)
        for (int x = block.left(); x <= block.right(); ++x)
            most = std::max(most, Themes::contrastRatio(image.pixelColor(x, y), highlight));
    return most;
}

}  // namespace

// INV-9
TEST(ThemedstylesheetExtraction, Ants7885HighlightedAndMutedTextIsReadable) {
    constexpr QStyle::State kSelected = QStyle::State_Selected;
    constexpr QStyle::State kHover = QStyle::State_MouseOver;
    int measured = 0;
    for (const Theme &theme : Themes::all()) {
        if (theme.isUserTheme) continue;
        const QString sheet = themedstylesheet::buildAppStylesheet(theme);
        const auto check = [&](const char *what, double ratio) {
            ++measured;
            EXPECT_GE(ratio, 4.5) << theme.name.toStdString() << ": " << what;
        };

        QMenuBar menuBar;
        applySheet(menuBar, sheet);
        QStyleOptionMenuItem entry;
        entry.menuItemType = QStyleOptionMenuItem::Normal;
        entry.font = sampleFont();
        check("menu bar, hover",
              itemContrast(menuBar, QStyle::CE_MenuBarItem, entry, kHover));
        check("menu bar, selected",
              itemContrast(menuBar, QStyle::CE_MenuBarItem, entry, kSelected));
        check("menu bar, pressed",
              itemContrast(menuBar, QStyle::CE_MenuBarItem, entry,
                           kSelected | QStyle::State_Sunken));
        QMenu menu;
        applySheet(menu, sheet);
        check("menu, selected",
              itemContrast(menu, QStyle::CE_MenuItem, entry, kSelected));

        QTabBar tabs;
        applySheet(tabs, sheet);
        QStyleOptionTab tab;
        tab.shape = QTabBar::RoundedNorth;
        check("tab, selected", itemContrast(tabs, QStyle::CE_TabBarTab, tab, kSelected));
        check("tab, hover", itemContrast(tabs, QStyle::CE_TabBarTab, tab, kHover));
        check("tab, selected and hover",
              itemContrast(tabs, QStyle::CE_TabBarTab, tab, kSelected | kHover));

        check("tab, not selected",
              itemContrast(tabs, QStyle::CE_TabBarTab, tab, QStyle::State_None));
        // The line under the selected tab, which no other tab has, against the
        // tab's fill. 3:1 is WCAG 1.4.11's figure for a mark that is not text.
        const auto lineContrast = [&](QStyle::State state) {
            const QImage image = drawItem(tabs, QStyle::CE_TabBarTab, tab, state);
            return Themes::contrastRatio(
                image.pixelColor(image.width() / 2, image.height() - 2),
                image.pixelColor(image.width() / 2, 10));
        };
        EXPECT_GE(lineContrast(kSelected), 3.0)
            << theme.name.toStdString() << ": the selected tab's line is faint";
        EXPECT_DOUBLE_EQ(lineContrast(QStyle::State_None), 1.0)
            << theme.name.toStdString() << ": an unselected tab has a line too";

        QStatusBar status;
        status.setSizeGripEnabled(false);
        applySheet(status, sheet);
        status.showMessage(kSampleText);
        QImage statusImage(kSampleSize, QImage::Format_RGB32);
        statusImage.fill(Qt::magenta);
        status.render(&statusImage);
        check("status bar", drawnTextContrast(statusImage, middleStrip(150)));
        // The sheet starts "color: #rrggbb;".
        const QColor program(themedstylesheet::buildStatusProcessStylesheet(theme).mid(7, 7));
        check("status bar, program name", Themes::contrastRatio(program, theme.bgSecondary));
        // The badges: branch, Public and Private, Broadcast.
        for (const int i : {1, 2, 3}) {
            const QColor badge = ruleTextColour(
                themedstylesheet::buildChipStylesheet(theme, theme.ansi[i], 0),
                QStringLiteral("QLabel"));
            check("status bar badge", Themes::contrastRatio(badge, theme.bgSecondary));
        }

        QListWidget list;
        QTreeWidget tree;
        QTableWidget table;
        QListWidget palette;
        palette.setObjectName(QStringLiteral("commandPaletteList"));
        QComboBox combo;
        for (QWidget *w : {static_cast<QWidget *>(&list), static_cast<QWidget *>(&tree),
                           static_cast<QWidget *>(&table), static_cast<QWidget *>(&palette),
                           static_cast<QWidget *>(&combo)})
            applySheet(*w, sheet);
        QStyleOptionViewItem row;
        row.features = QStyleOptionViewItem::HasDisplay;
        row.showDecorationSelected = true;
        row.displayAlignment = Qt::AlignVCenter | Qt::AlignLeft;
        row.font = sampleFont();
        const struct {
            const char *name;
            QWidget *view;
            bool hoverFill;  // the stylesheet gives a hovered row its own fill
        } views[] = {
            {"list row", &list, true},
            {"tree row", &tree, true},
            {"table row", &table, true},
            {"command palette row", &palette, true},
            {"combo box row", combo.view(), false},
        };
        for (const auto &v : views) {
            SCOPED_TRACE(v.name);
            check("selected", itemContrast(*v.view, QStyle::CE_ItemViewItem, row, kSelected));
            check("selected and hover",
                  itemContrast(*v.view, QStyle::CE_ItemViewItem, row, kSelected | kHover));
            if (v.hoverFill)
                check("hover", itemContrast(*v.view, QStyle::CE_ItemViewItem, row, kHover));
        }

        QLineEdit line;
        QLineEdit paletteInput;
        paletteInput.setObjectName(QStringLiteral("commandPaletteInput"));
        for (QLineEdit *field : {&line, &paletteInput}) {
            applySheet(*field, sheet);
            field->setText(kSampleText);
            field->selectAll();
        }
        check("line edit selection", selectionContrast(line, theme.accent));
        check("command palette input selection", selectionContrast(paletteInput, theme.accent));

        QTextEdit text;
        applySheet(text, sheet);
        text.setPlainText(kSampleText);
        text.selectAll();
        check("text edit selection", selectionContrast(text, theme.accent));
        QPlainTextEdit plain;
        applySheet(plain, sheet);
        plain.setPlainText(kSampleText);
        plain.selectAll();
        check("plain text selection", selectionContrast(plain, theme.accent));
        QTextBrowser browser;
        applySheet(browser, sheet);
        browser.setPlainText(kSampleText);
        browser.selectAll();
        check("text browser selection", selectionContrast(browser, theme.accent));

        QSpinBox spin;
        applySheet(spin, sheet);
        spin.setValue(88);
        spin.selectAll();
        check("number box selection", selectionContrast(spin, theme.accent));
        QDoubleSpinBox decimal;
        applySheet(decimal, sheet);
        decimal.setValue(88);
        decimal.selectAll();
        check("decimal box selection", selectionContrast(decimal, theme.accent));
    }
    EXPECT_GT(measured, 0) << "no built-in theme was measured";
}

// INV-10 (ANTS-7047)
TEST(ThemedstylesheetExtraction, Ants7047ADisabledFieldLooksDisabled) {
    const QString sheet = themedstylesheet::buildAppStylesheet(
        Themes::byName(QStringLiteral("Dark")));
    QComboBox combo;
    combo.addItem(kSampleText);
    QSpinBox spin;
    spin.setValue(88);
    QDoubleSpinBox decimal;
    decimal.setValue(88);
    QCheckBox check(kSampleText);
    QRadioButton radio(kSampleText);
    for (QWidget *w : std::initializer_list<QWidget *>{&combo, &spin, &decimal, &check, &radio}) {
        applySheet(*w, sheet);
        const QImage on = w->grab().toImage();
        w->setEnabled(false);
        EXPECT_NE(w->grab().toImage(), on)
            << w->metaObject()->className() << " looks the same enabled and disabled";
    }
}
