#pragma once

// Asks Claude Code sessions to do something through Ants's add-on
// (packaging/claude-mod/hooks/requests.js), so nothing is typed into a terminal.
// Contracts: tests/features/claude_compact_button/spec.md (ANTS-7212) and
// tests/features/claude_mcp_reconnect/spec.md (ANTS-6727).

#include <QString>

#include <sys/types.h>

namespace ClaudeAddon {

// The file every session's add-on listens to, one request per line.
QString requestsPath();

// Asks the session `sessionId` to compact its chat. False when that is no
// session id or the file cannot be written.
bool askToCompact(const QString &sessionId);

// Asks every session to start the Ants MCP server again. False when the file
// cannot be written.
bool askToReconnect();

// Whether the add-on in the Claude Code process `claudePid` listens to that
// file: its `tail` runs as a child of the process.
bool hears(pid_t claudePid);

// How many sessions of this user listen to it.
int listeners();

}  // namespace ClaudeAddon
