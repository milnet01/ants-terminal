#pragma once

// session_returns (ANTS-4746) — the seam below the handler: the helper-agent
// returns a session's transcript holds, so a fan-out outlives a compaction.
// Contract: tests/features/session_returns/spec.md. Its own translation unit
// so a test links it without RemoteControl (docs/standards/mcp-tools.md).

#include <QJsonObject>
#include <QString>
#include <QStringList>

namespace SessionReturns {

inline constexpr int kDefaultMaxBytes = 16000;
inline constexpr int kMaxMaxBytes = 100000;
// Bytes of a return's first line shown in the list.
inline constexpr int kFirstLineBytes = 200;

// mode "digest" reads the newest main session or the one named by session.
// Otherwise without `index`, the list of returns; with it, that return's text from byte
// `offset`, at most `max_bytes` of it. The transcript is found from `cwd` as
// session_cost finds it; no argument is a path.
QJsonObject run(const QStringList &projectsDirs, const QString &cwd,
                const QJsonObject &args, qint64 nowMs);

}  // namespace SessionReturns
