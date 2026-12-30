#pragma once

// ANTS-7212 — asks a Claude Code session to compact its chat, through Ants's
// add-on (packaging/claude-mod/hooks/compact.js), so nothing is typed into the
// terminal. Contract: tests/features/claude_compact_button/spec.md.

#include <QString>

#include <sys/types.h>

namespace ClaudeCompact {

// The file every session's add-on listens to: one session id per line.
QString requestsPath();

// Adds `sessionId` to that file. False when it is not a session id or the file
// cannot be written.
bool request(const QString &sessionId);

// Whether the add-on in the Claude Code process `claudePid` listens to that
// file: its `tail` runs as a child of the process.
bool hears(pid_t claudePid);

}  // namespace ClaudeCompact
