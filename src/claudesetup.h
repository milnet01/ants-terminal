// ANTS-5558 — the one-click setup actions the welcome dialog and Settings
// share: the Claude Code hooks, registering ants-mcpd with Claude Code, the
// optional CLAUDE.md note, and shell integration. Free functions with no
// widget or dialog in them, so the two surfaces cannot drift apart.
// Contract: docs/specs/ANTS-5558-welcome-dialog.md § 2.3 to § 2.6.

#pragma once

#include <QList>
#include <QString>
#include <QStringList>

#include <cstdint>
#include <functional>

class QJsonObject;
class QObject;

namespace ants::claude_setup {

enum class State : std::uint8_t { Installed, Partial, Missing, Unavailable };

struct Status {
    State   state = State::Missing;
    QString detail;
};

struct Outcome {
    bool    ok = false;
    QString message;
};

// Changes one of Claude Code's settings files, keeping the rest of it and its
// layout. Refuses a file that is not JSON, or that another writer holds.
Outcome editClaudeSettings(const QString &settingsPath,
                           const std::function<void(QJsonObject &settings)> &change);

// The `claude` program: on PATH, else ~/.local/bin/claude when executable
// (where Anthropic's installer puts it), else empty.
QString claudeProgram();
// Claude Code is present when claudeProgram() is not empty or ~/.claude.json,
// which only Claude Code writes, exists.
bool claudeCodeDetected();
// The one-line install command the welcome dialog runs in a new tab
// (spec § 2.8): Anthropic's installer, then Claude Code for its sign-in.
QString claudeInstallCommand();

// The status-bar hooks (formerly SettingsDialog::installClaudeHooks).
Status  statusHooksStatus();
Outcome installStatusHooks();

// ANTS-5236 § 2.3 — the forwarder script's text. It sends to
// $ANTS_CLAUDE_HOOK_SOCKET and to nothing else (ANTS-5587).
QString statusHookScript();
// Rewrite an installed forwarder whose bytes are stale. Never creates it.
Outcome refreshStatusHookScript();

// The git-context UserPromptSubmit hook.
Status  gitContextStatus();
Outcome installGitContextHook();

// ANTS-6708 — the ants-*.sh hook pack (hooks/ in the source tree), copied
// into ~/.claude/hooks/ with its entries merged into ~/.claude/settings.json,
// as tools/install-hooks.sh does. `packDirs` is the search list for the
// pack, defaulting to defaultHookPackDirs(). The status also reports any
// settings.json hook whose script file is missing, whoever installed it.
QStringList defaultHookPackDirs();
Status  hookPackStatus(const QStringList &packDirs);
Outcome installHookPack(const QStringList &packDirs);

// Registering ants-mcpd with Claude Code at user scope.
// The command to register: {$APPIMAGE, "--mcpd"} when `appImage` is set,
// else {the ants-mcpd beside `appDir`, else on PATH}. Empty when none.
QStringList mcpLaunchCommand(const QString &appImage, const QString &appDir);
// The ants-mcpd this process can run itself: the one beside it, else on PATH.
// Empty when none.
QString ownMcpd();
// The `claude` argv lists to run, in order: a `mcp remove --scope user ants`
// first when a user registration exists, then `mcp add --scope user ants --`.
QList<QStringList> mcpRegistrationCommands(const QStringList &launch,
                                           bool alreadyRegistered);
Status  mcpStatus();
// ANTS-7387 — runs those commands in turn without blocking: each is a
// QProcess owned by `owner`, allowed 30 s. `done` gets the outcome once, on
// the owner's thread; it is never called if `owner` is destroyed first.
void registerMcp(QObject *owner, const std::function<void(const Outcome &)> &done);

// The optional note in ~/.claude/CLAUDE.md, between its begin/end markers.
QString defaultClaudeMdPath();
QString claudeMdNoteText();
Status  claudeMdNoteStatus(const QString &path);
Outcome installClaudeMdNote(const QString &path);
Outcome removeClaudeMdNote(const QString &path);

// Shell integration (OSC 133). `scriptDirs` is the search list for
// ants-osc133.<shell>, defaulting to defaultShellScriptDirs().
QStringList defaultShellScriptDirs();
QString     shellIntegrationPreview(const QStringList &scriptDirs);
Status      shellIntegrationStatus(const QStringList &scriptDirs);
Outcome     installShellIntegration(const QStringList &scriptDirs);

}  // namespace ants::claude_setup
