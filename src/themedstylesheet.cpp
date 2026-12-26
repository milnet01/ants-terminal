#include "themedstylesheet.h"

#include <QColor>
#include <QString>
#include <QStringLiteral>

// ANTS-1147 — extracted from MainWindow::applyTheme. Pure
// functions; no Qt widget headers needed. See
// docs/specs/ANTS-1147-extract-themedstylesheet-mainwindow-cpp.md for the contract.

namespace themedstylesheet {

namespace {

// The least contrast button, selected and highlighted text may have with the
// fill behind it: WCAG 2.1's figure for ordinary text.
constexpr double kTextContrast = 4.5;

// The least contrast a switched-off control's text may have: clear enough to
// read, faint enough to look switched off (user, 2026-12-23).
constexpr double kDisabledTextContrast = 3.0;

// Text on an accent fill (a hovered button, a selected row, selected text, a
// highlighted menu entry): whichever of the theme's two backgrounds reads
// better there, lightened or darkened where neither reaches the floor.
QColor textOnAccent(const Theme &theme) {
    const bool secondary = Themes::contrastRatio(theme.bgSecondary, theme.accent)
                           >= Themes::contrastRatio(theme.bgPrimary, theme.accent);
    return Themes::readable(secondary ? theme.bgSecondary : theme.bgPrimary,
                            theme.accent, kTextContrast);
}

// The menu bar's rules, shared by the application stylesheet and the
// stylesheet MainWindow sets on the menu bar itself (which wins), so the two
// cannot drift. Placeholders: %1 bar background, %2 text, %3 border,
// %4 accent, %5 highlighted-entry text.
QString menuBarRules(const Theme &theme) {
    return QStringLiteral(
        "QMenuBar { background-color: %1; color: %2; border-bottom: 1px solid %3; }"
        // Explicit base ::item rule prevents Qt from falling back to the
        // native style for the non-selected state. Without it, Qt composites
        // native item drawing under the stylesheet's :selected overlay; on
        // hover transitions the native and stylesheet layers race and the
        // highlight appears to flash (user report 2026-04-19). Transparent
        // background + matching padding makes the non-selected state a no-op
        // so the :selected rule is the only visible state change.
        "QMenuBar::item { background-color: transparent; padding: 4px 10px;"
        "  margin: 0; border-radius: 4px; }"
        // :hover and :selected both map to the same highlight. Qt's
        // QStyleSheetStyle treats them as distinct pseudo-states on
        // QMenuBar::item — Breeze / Fusion hover-flash for one frame
        // before :selected engages, and on that frame only :hover
        // styling applies. Mirroring :selected into :hover removes
        // the one-frame gap (closed-menu hover flash, original
        // 2026-04-20 report). The dropdown-flicker-when-both-apply
        // regression that briefly came up mid-0.7.4 is fixed
        // structurally by Qt::WA_OpaquePaintEvent on the menubar
        // widget (see construction site) — not by dropping this
        // rule.
        "QMenuBar::item:hover { background-color: %4; color: %5; }"
        "QMenuBar::item:selected { background-color: %4; color: %5; }"
        "QMenuBar::item:pressed { background-color: %4; color: %5; }"
    ).arg(theme.bgSecondary.name(),
          theme.textPrimary.name(),
          theme.border.name(),
          theme.accent.name(),
          textOnAccent(theme).name());
}

}  // namespace

QColor mutedText(const Theme &theme) {
    return Themes::readable(theme.textSecondary, theme.bgSecondary, kTextContrast);
}

QColor disabledText(const Theme &theme) {
    // Buttons sit on bgSecondary and text fields on bgPrimary.
    return Themes::readable(
        Themes::readable(theme.textSecondary, theme.bgSecondary, kDisabledTextContrast),
        theme.bgPrimary, kDisabledTextContrast);
}

QString buildAppStylesheet(const Theme &theme) {
    // UI chrome (title bar, menus, tabs, status bar) always uses opaque backgrounds.
    // The `opacity` config key only affects the terminal content area — this is
    // handled in TerminalWidget::paintEvent via m_backgroundOpacity, which
    // drives per-pixel terminal-area fillRect alpha, not Qt's whole-window
    // setWindowOpacity.
    //
    // MainWindow::applyTheme sets this sheet on qApp, so the dialog selectors
    // below reach every popup (Settings, Audit, AI, SSH, Claude*,
    // QMessageBox/QInputDialog/etc.) whatever its parent. Untagged QDialog
    // must therefore stay anchor-selected here and not rely on dialog-local
    // setStyleSheet().
    //
    // Placeholders, filled by the .arg() call at the end in this order:
    //   %1 bgPrimary    %2 bgSecondary    %3 textPrimary    %4 border
    //   %5 accent       %6 disabled text  %7 text on accent
    //   %8 button text on border         %9 muted text on bgSecondary
    // menuBarRules() is joined on, not passed to .arg(): .arg() numbers the
    // placeholders it finds in order, so a gap would hand one the wrong value.
    return QStringLiteral("QMainWindow { background-color: %1; }")
               .arg(theme.bgPrimary.name())
        + menuBarRules(theme)
        + QString(
        "QMenu { background-color: %2; color: %3; border: 1px solid %4; padding: 4px; }"
        // The item's :selected background is a rectangle filling the
        // full item rect (no border-radius). Prior to 0.7.4 the base
        // rule had `border-radius: 4px` on the item — rounded
        // corners force Qt to paint the :selected fill with a clip
        // shape, and the rows outside that clip shape (inside the
        // item's bounding rect but outside the rounded pill) get
        // painted with the menu's background. That compositing path
        // shows a visible flash as the "current item" shifts rows
        // on mouse move — reported 2026-04-20 after the paste-
        // dialog fix exposed the leftover flicker. Dropping the
        // radius means the :selected fill is the whole rect and
        // deselect just repaints the same rect to the menu's
        // background color. No compositing, no flash.
        "QMenu::item { padding: 6px 24px 6px 12px; }"
        "QMenu::item:selected { background-color: %5; color: %7; }"
        "QMenu::separator { height: 1px; background: %4; margin: 4px 8px; }"
        "QStatusBar { background-color: %2; color: %9; border-top: 1px solid %4; }"
        "QTabWidget::pane { border: none; }"
        "QTabBar { background-color: %2; }"
        // The 22 px left padding is ColoredTabBar::kTabLeftPadding, where the
        // Claude dot is centred; tests/features/tab_bar_named_values ties them.
        "QTabBar::tab { background-color: %2; color: %9; padding: 6px 16px 6px 22px;"
        "  border: none; border-bottom: 2px solid transparent; }"
        // User feedback 2026-05-14: round the underline's bottom corners
        // so the active-tab indicator looks softer. 4 px gives a visible
        // but subtle curve at the bar's outer ends without bleeding past
        // the 2 px stroke height.
        "QTabBar::tab:selected { color: %3; border-bottom: 2px solid %5;"
        "  border-bottom-left-radius: 4px; border-bottom-right-radius: 4px; }"
        "QTabBar::tab:hover { background-color: %1; color: %3; }"
        // NB: there is deliberately NO `QTabBar::close-button` image rule
        // here. The data-URI SVG approach used 0.7.32 → 0.7.x NEVER
        // rendered: Qt6's QSS engine loads `image: url(...)` via
        // QPixmap(<path>) which does not accept a `data:` scheme, so the
        // glyph drew nothing AND suppressed the platform fallback, leaving
        // a blank × on every theme (verified headless; ANTS-2098). The
        // close glyph is now drawn by ColoredTabBar, which installs a real
        // themed QToolButton per tab via setTabButton() (the only
        // mechanism that renders + themes
        // reliably). Colours flow through ColoredTabBar::setTabTextColors
        // from MainWindow::applyTheme, not through this stylesheet.
        "QSplitter::handle { background-color: %4; }"
        "QSplitter::handle:horizontal { width: 2px; }"
        "QSplitter::handle:vertical { height: 2px; }"
        "QWidget#commandPalette { background-color: %2; border: 1px solid %4;"
        "  border-radius: 8px; }"
        "QLineEdit#commandPaletteInput { background: %1; color: %3; border: none;"
        "  border-bottom: 1px solid %4; padding: 10px 14px; font-size: 14px;"
        "  border-radius: 0px; }"
        "QListWidget#commandPaletteList { background: %2; color: %3; border: none;"
        "  outline: none; padding: 4px 0; }"
        "QListWidget#commandPaletteList::item { padding: 6px 14px; }"
        "QListWidget#commandPaletteList::item:selected { background-color: %5; color: %7; }"

        // ---- Pop-up / dialog theming ----
        // QMessageBox, QInputDialog, QColorDialog, QFileDialog, and our own
        // QDialog subclasses (Settings/Audit/AI/SSH/Claude*) all cascade from
        // here. Colors match the terminal's active theme.
        "QDialog { background-color: %2; color: %3; }"
        "QLabel { color: %3; background: transparent; }"
        // RoadmapDialog's filter buttons are QToolButtons and take the same
        // look (ANTS-8014): unstyled, they drew in the desktop's palette,
        // white in the AppImage. Picked by object name: title bars, tab strips
        // and search boxes hold tool buttons that must keep their own size.
        "QPushButton, QToolButton[objectName^=\"roadmap-\"] { background-color: %1; color: %3;"
        "  border: 1px solid %4; padding: 6px 14px; border-radius: 4px; min-width: 60px; }"
        "QToolButton[objectName^=\"roadmap-\"]:checked { background-color: %4; color: %8; }"
        "QToolButton[objectName^=\"roadmap-\"]:focus { border-color: %5; }"
        // Status and Kind carry their own arrow in the text.
        "QToolButton[objectName^=\"roadmap-\"]::menu-indicator { image: none; }"
        // The status bar gives a button less height than 6px padding needs,
        // which cut the tails off p and g at a 10 pt desktop font (user,
        // 2026-11-15). 3px leaves the text its full line height.
        // tests/features/status_bar_fixed_slots INV-7.
        "QStatusBar QPushButton { padding: 3px 14px; }"
        // :hover must be gated by :enabled. Without the gate, a disabled
        // button still gets the hover highlight, which advertises it as
        // actionable even though Qt swallows clicks on disabled buttons
        // (QAbstractButton::mousePressEvent early-returns). The Review
        // Changes button on a clean repo is the canonical example: it's
        // visible-but-disabled to tell the user "the repo is clean,"
        // but without this gate the hover highlight lied and made the
        // user think the button should work. See
        // tests/features/review_changes_clickable/spec.md.
        "QPushButton:hover:enabled, QToolButton[objectName^=\"roadmap-\"]:hover:enabled {"
        "  background-color: %5; color: %7; border-color: %5; }"
        // The pointer is still over a pressed button, so without a colour here
        // it would keep the hover text, which is close to this fill.
        "QPushButton:pressed:enabled, QToolButton[objectName^=\"roadmap-\"]:pressed:enabled {"
        "  background-color: %4; color: %8; }"
        "QPushButton:default { border: 1px solid %5; }"
        "QPushButton:disabled, QToolButton[objectName^=\"roadmap-\"]:disabled {"
        "  color: %6; border-color: %4; background-color: %2; }"
        // ANTS-1893 — chip-pulse on the per-tab model+thinking chip
        // (`m_modelStateBtn`). Dynamic `pulse=true` property + style
        // unpolish/polish triggers this rule for 600 ms after an
        // auto-switch fires. %5 = theme.accent so the border follows
        // the active theme. Triple-selector (base + hover + pressed)
        // so the generic QPushButton:hover:enabled rule doesn't override
        // the pulse during the 600 ms window. Same padding 3px 14px
        // as the status-bar button rule = bit-identical interior box =
        // zero text twitch on engage/disengage.
        "QPushButton#claudeModelStateBtn[pulse=\"true\"],"
        "QPushButton#claudeModelStateBtn[pulse=\"true\"]:hover:enabled,"
        "QPushButton#claudeModelStateBtn[pulse=\"true\"]:pressed:enabled {"
        "  background-color: %1;"
        "  color: %3;"
        "  border: 1px solid %5;"
        "  padding: 3px 14px;"
        "  border-radius: 4px; }"
        "QLineEdit { background-color: %1; color: %3; border: 1px solid %4;"
        "  padding: 5px 8px; border-radius: 3px;"
        "  selection-background-color: %5; selection-color: %7; }"
        "QLineEdit:focus { border: 1px solid %5; }"
        "QLineEdit:disabled { color: %6; }"
        "QTextEdit, QPlainTextEdit, QTextBrowser { background-color: %1; color: %3;"
        "  border: 1px solid %4; selection-background-color: %5; selection-color: %7; }"
        "QCheckBox { color: %3; spacing: 6px; background: transparent; }"
        "QCheckBox::indicator { width: 14px; height: 14px; border: 1px solid %4;"
        "  background: %1; border-radius: 3px; }"
        "QCheckBox::indicator:checked { background: %5; border-color: %5; }"
        "QRadioButton { color: %3; spacing: 6px; background: transparent; }"
        "QRadioButton::indicator { width: 14px; height: 14px; border: 1px solid %4;"
        "  background: %1; border-radius: 7px; }"
        "QRadioButton::indicator:checked { background: %5; border-color: %5; }"
        "QComboBox { background-color: %1; color: %3; border: 1px solid %4;"
        "  padding: 4px 8px; border-radius: 3px; min-width: 80px; }"
        "QComboBox:hover { border-color: %5; }"
        "QComboBox::drop-down { border: none; width: 20px; }"
        "QComboBox QAbstractItemView { background-color: %2; color: %3;"
        "  border: 1px solid %4; selection-background-color: %5; selection-color: %7;"
        "  outline: none; }"
        "QSpinBox, QDoubleSpinBox { background-color: %1; color: %3;"
        "  border: 1px solid %4; padding: 4px 6px; border-radius: 3px;"
        // The text field inside a number box takes its colours from here, not
        // from the QLineEdit rule.
        "  selection-background-color: %5; selection-color: %7; }"
        "QSpinBox:focus, QDoubleSpinBox:focus { border-color: %5; }"
        "QCheckBox:disabled, QRadioButton:disabled, QComboBox:disabled,"
        "QSpinBox:disabled, QDoubleSpinBox:disabled { color: %6; }"
        "QGroupBox { color: %3; border: 1px solid %4; border-radius: 4px;"
        "  margin-top: 10px; padding-top: 8px; background: transparent; }"
        "QGroupBox::title { subcontrol-origin: margin; left: 10px;"
        "  padding: 0 4px; color: %3; }"
        // ANTS-5575 — QScrollArea::setWidget turns autoFillBackground on for
        // the content widget, which then paints the platform palette's
        // Window colour (light grey without a desktop theme) under text in
        // the theme's colour. The viewport and that widget paint nothing, so
        // the themed dialog shows through.
        "QScrollArea { background: transparent; }"
        "QScrollArea > QWidget#qt_scrollarea_viewport,"
        "QScrollArea > QWidget#qt_scrollarea_viewport > QWidget"
        "  { background: transparent; }"
        "QListWidget, QTreeView, QTableWidget { background-color: %1; color: %3;"
        "  border: 1px solid %4; selection-background-color: %5; selection-color: %7;"
        "  alternate-background-color: %2; outline: none; }"
        "QListWidget::item:hover, QTreeView::item:hover, QTableWidget::item:hover"
        "  { background: %2; }"
        // ANTS-7301 — after the hover rule, so a selected row under the
        // pointer keeps the selection colours; the hover background is close
        // to the selection's text colour.
        "QListWidget::item:selected, QTreeView::item:selected,"
        "  QTableWidget::item:selected { background: %5; color: %7; }"
        "QHeaderView::section { background-color: %2; color: %3;"
        "  border: 1px solid %4; padding: 4px 8px; }"
        "QScrollBar:vertical { background-color: %2; width: 12px; margin: 0; border: none; }"
        "QScrollBar::handle:vertical { background-color: %4; border-radius: 6px;"
        "  min-height: 20px; margin: 2px; }"
        "QScrollBar::handle:vertical:hover { background-color: %5; }"
        "QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height: 0; border: none; }"
        "QScrollBar::add-page:vertical, QScrollBar::sub-page:vertical { background: transparent; }"
        "QScrollBar:horizontal { background-color: %2; height: 12px; margin: 0; border: none; }"
        "QScrollBar::handle:horizontal { background-color: %4; border-radius: 6px;"
        "  min-width: 20px; margin: 2px; }"
        "QScrollBar::handle:horizontal:hover { background-color: %5; }"
        "QScrollBar::add-line:horizontal, QScrollBar::sub-line:horizontal { width: 0; border: none; }"
        "QScrollBar::add-page:horizontal, QScrollBar::sub-page:horizontal { background: transparent; }"
        "QToolTip { background-color: %2; color: %3; border: 1px solid %4; padding: 4px; }"
        "QProgressBar { background-color: %1; color: %3; border: 1px solid %4;"
        "  border-radius: 3px; text-align: center; }"
        "QProgressBar::chunk { background-color: %5; }"
        "QDialogButtonBox QPushButton { min-width: 80px; }"
    ).arg(theme.bgPrimary.name(),                              // %1
          theme.bgSecondary.name(),                            // %2
          theme.textPrimary.name(),                            // %3
          theme.border.name(),                                 // %4
          theme.accent.name(),                                 // %5
          disabledText(theme).name(),                          // %6
          textOnAccent(theme).name(),                          // %7
          Themes::readable(theme.textPrimary, theme.border,
                           kTextContrast).name(),              // %8
          mutedText(theme).name());                            // %9
}

QString buildMenuBarStylesheet(const Theme &theme) {
    return menuBarRules(theme);
}

QString buildStatusMessageStylesheet(const Theme &theme) {
    return QStringLiteral("color: %1; padding: 0 8px; font-size: 11px;")
        .arg(theme.textPrimary.name());
}

QString buildStatusProcessStylesheet(const Theme &theme) {
    return QStringLiteral("color: %1; padding: 0 8px; font-size: 11px;")
        .arg(Themes::readable(theme.ansi[4], theme.bgSecondary, kTextContrast).name());
}

QString buildGitSeparatorStylesheet(const Theme &theme) {
    // Hard divider between the branch chip and the transient-status slot.
    // textSecondary (not border) because border is often nearly invisible
    // against bgPrimary on low-contrast themes (Gruvbox-dark, Nord, Solarized);
    // textSecondary is the muted-but-readable role that every theme tunes
    // for foreground legibility. Using background-color (not palette) to
    // paint the QFrame::VLine works around Fusion's habit of drawing
    // VLines in the window's palette midlight/dark roles, which also
    // disappear on dark themes.
    return QStringLiteral("QFrame { background-color: %1; border: none; }")
        .arg(theme.textSecondary.name());
}

QString buildChipStylesheet(const Theme &theme, const QColor &fgColor, int leftMarginPx) {
    // Shared chip QSS — three pre-1147 inlined call sites
    // (mainwindow.cpp:applyTheme, updateStatusBar, refreshRepoVisibility)
    // converged on this one helper. The only delta between the two
    // chip variants in the wild is the left margin: 4 px on the
    // branch chip (paired with the git-separator), 0 on the
    // repo-visibility badge (sits flush against the title bar).
    // Foreground colour is the caller's policy (green/amber for
    // primary-vs-feature branch, green/amber for Public/Private, red for
    // Broadcast); only its lightness moves, where the theme's own is hard to
    // read on the chip (user, 2026-12-23).
    //
    // Margin formatting mirrors CSS-spec convention exactly: zero
    // is unit-free (`0`), non-zero carries the `px` suffix
    // (`4px`). Pre-1147 the two inlined templates already used this
    // asymmetry — the helper preserves it to keep the post-extraction
    // QSS byte-identical to either original variant.
    const QString marginLeft = (leftMarginPx == 0)
        ? QStringLiteral("0")
        : QStringLiteral("%1px").arg(leftMarginPx);
    return QStringLiteral(
        "QLabel { color: %1; background: %2; border: 1px solid %3; "
        "border-radius: 3px; padding: 1px 8px; margin: 2px 6px 2px %4; "
        "font-size: 11px; font-weight: 600; }")
        .arg(Themes::readable(fgColor, theme.bgSecondary, kTextContrast).name(),
             theme.bgSecondary.name(),
             theme.border.name(),
             marginLeft);
}

}  // namespace themedstylesheet
