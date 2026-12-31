// Read-only inventory of Claude Code's startup files (ANTS-5173).
#pragma once

#include <QJsonObject>

namespace SessionLoad {
// Read from a worker thread. A truncated report has only partial totals or checks.
// managedDir locates the machine-wide policy and instructions.
QJsonObject run(const QString &cwd, const QString &managedDir = QStringLiteral("/etc/claude-code"));

// Rich text for the Context window, with local links and escaped labels.
QString summary(const QJsonObject &report);
}
