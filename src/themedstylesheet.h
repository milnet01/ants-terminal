#pragma once

// themedstylesheet — pure-function QSS builders extracted from
// MainWindow::applyTheme by ANTS-1147 (Bundle G Tier 3, sibling
// to ANTS-1146's ClaudeStatusBarController carve-out). See
// docs/specs/ANTS-1147-extract-themedstylesheet-mainwindow-cpp.md for the full design rationale, the
// three-call-site chip-helper consolidation, and the
// updateStatusBar cache-and-compare optimization shape.
//
// Each helper is `(Theme, ...args) → QString` — stateless, no I/O,
// no widget instantiation. Side effects (qApp->setStyleSheet,
// dialog re-polish, setBackgroundFill, palette/update calls) stay
// in MainWindow.

#include <QString>

#include "themes.h"

class QColor;

namespace themedstylesheet {

// The big app-level cascade applied via qApp->setStyleSheet.
// Covers QMainWindow / QMenu* / QStatusBar / QTabBar / dialog
// chrome / QPushButton / QLineEdit / QCheckBox / QComboBox /
// QSpinBox / QGroupBox / QListWidget / QHeaderView / QScrollBar /
// QToolTip / QProgressBar. It deliberately has no QTabBar close-button
// image rule (ANTS-5082: this comment used to describe a data-URI SVG
// glyph that Qt6's QSS never rendered; see the implementation comment).
QString buildAppStylesheet(const Theme &theme);

// The theme's textSecondary as live text on bgSecondary: unselected tab names
// and the status bar. Its lightness moves where the theme's own is under 4.5:1.
// ColoredTabBar must be given this same colour, because it limits a tab's
// colour wash by the contrast of the name drawn over it.
QColor mutedText(const Theme &theme);

// The theme's textSecondary as the text of a switched-off control, at least
// 3:1 on bgSecondary and bgPrimary.
QColor disabledText(const Theme &theme);

// Per-widget templates — each takes only the data its QSS needs.
QString buildMenuBarStylesheet(const Theme &theme);
QString buildStatusMessageStylesheet(const Theme &theme);
QString buildStatusProcessStylesheet(const Theme &theme);
QString buildGitSeparatorStylesheet(const Theme &theme);

// Chip stylesheet shared by m_statusGitBranch and
// m_repoVisibilityLabel. The only delta between the two pre-1147
// inlined templates was the left margin (4 px on the branch
// chip, 0 on the repo-visibility chip), so the helper takes it
// as a parameter. Foreground colour comes from the caller —
// branch chip picks green/amber by primary-branch flag, the
// visibility chip picks green/amber by Public/Private. The chip moves that
// colour's lightness where the theme's own is under 4.5:1. Different
// policies, same QSS shape.
QString buildChipStylesheet(const Theme &theme, const QColor &fgColor, int leftMarginPx);

}  // namespace themedstylesheet
