// ANTS-7427 — the helpers more than one claudestatuswidgets translation unit
// uses, in `namespace claudestatuswidgetsdetail`. The rules are ANTS-3833
// § 2.3's, applied by docs/specs/ANTS-1677-large-file-decomposition.md § 2.4:
// a definition stays in a .cpp, so the source scrapes that read the class
// still see its text.
//
// INV-11: included ONLY by the files listed in ANTS_CLAUDESTATUSWIDGETS_SOURCES.

#pragma once
#include "claudetabtracker.h"    // ClaudeTabTracker::ShellState

class QWidget;
class TerminalWidget;

namespace claudestatuswidgetsdetail {

void showRecommendTip(QWidget *chip);
ClaudeTabTracker::ShellState shellStateOf(const ClaudeTabTracker *tracker,
                                          const TerminalWidget *term);
bool userTypedModelRecently(const TerminalWidget *term);

}  // namespace claudestatuswidgetsdetail
