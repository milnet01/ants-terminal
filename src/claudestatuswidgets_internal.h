// ANTS-7427 — the helpers more than one claudestatuswidgets translation unit
// uses, in `namespace claudestatuswidgetsdetail`. The rules are ANTS-3833
// § 2.3's, applied by docs/specs/ANTS-1677-large-file-decomposition.md § 2.4:
// a definition stays in a .cpp, so the source scrapes that read the class
// still see its text.
//
// INV-11: included ONLY by the files listed in ANTS_CLAUDESTATUSWIDGETS_SOURCES.

#pragma once
#include "claudeintegration.h"   // ClaudeState
#include "claudetabtracker.h"    // ClaudeTabTracker::ShellState
#include "modelrecommender.h"    // ModelRecommender::Tier

#include <QHash>
#include <QString>
#include <QStringList>

#include <sys/types.h>

class Config;
class QWidget;
class TerminalWidget;

namespace claudestatuswidgetsdetail {

QStringList dropOldestKeys(QHash<QString, qint64> &stamps, qsizetype max);
const Config &cachedConfig();
void showRecommendTip(QWidget *chip);
bool inActiveTurn(const ClaudeTabTracker *tracker, pid_t pid);
ClaudeTabTracker::ShellState shellStateOf(const ClaudeTabTracker *tracker,
                                          const TerminalWidget *term);
bool busyForModelSwitch(const ClaudeTabTracker::ShellState &ss);
bool userTypedModelRecently(const TerminalWidget *term);
ModelRecommender::Tier homeTierFromConfig();
QString claudeStateName(ClaudeState s);
QString tierTitle(ModelRecommender::Tier tier);

}  // namespace claudestatuswidgetsdetail
