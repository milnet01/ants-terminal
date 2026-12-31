#pragma once

// Asks Claude Code sessions to do something through Ants's add-on
// (packaging/claude-mod/hooks/requests.js), so nothing is typed into a terminal.
// Reads what the add-on tells in return.
// Contracts: tests/features/claude_compact_button/spec.md (ANTS-7212),
// tests/features/claude_mcp_reconnect/spec.md (ANTS-6727),
// tests/features/claude_context_report/spec.md (ANTS-5174) and
// tests/features/claude_repeats/spec.md (ANTS-5164).

#include <QString>

#include <optional>

#include <sys/types.h>

namespace ClaudeAddon {

// The file every session's add-on listens to, one request per line.
QString requestsPath();

// Asks the session `sessionId` to compact its chat. False when that is no
// session id or the file cannot be written.
bool askToCompact(const QString &sessionId);

// Answers the permission question that `token` names (ANTS-8109). The answer is
// one word: "allow", "deny", or "none" where nobody answers it here.
bool answerPermission(const QString &token, const QString &answer);

// Asks every session to start the Ants MCP server again. False when the file
// cannot be written.
bool askToReconnect();

// Asks the session `sessionId` what fills its context. It writes the answer to
// contextAnswerPath(), marked with `ask`, which holds letters and digits only.
// False as for askToCompact().
bool askWhatFillsContext(const QString &sessionId, const QString &ask);
QString contextAnswerPath(const QString &sessionId);

// The size, in tokens, that Claude Code measures the chat `sessionId` against,
// as its add-on reported, or `otherwise` where it has not.
qint64 contextWindow(const QString &sessionId, qint64 otherwise);

// The tool Claude called again and again in the chat `sessionId` with the same
// answer, where the add-on has just said so. Each report is given once.
std::optional<QString> takeRepeatedTool(const QString &sessionId);

// Where the add-on writes about chats. Makes the folder where there is none.
QString contextsDir();

// Deletes old answers and sizes. A chat still in use that lost its size writes
// it again when Claude next starts in it.
void tidyContexts();

// Whether the add-on in the Claude Code process `claudePid` listens to that
// file: its `tail` runs as a child of the process.
bool hears(pid_t claudePid);

// Whether that process runs without the add-on, so that nothing hides secrets
// from Claude (ANTS-8139). It listens anew whenever Claude gets to work, so this
// can tell only after a request that is newer than the process and than the
// add-on's files.
bool isMissing(pid_t claudePid, qint64 processStartMs, qint64 lastRequestMs);

// How many sessions of this user listen to it.
int listeners();

}  // namespace ClaudeAddon
