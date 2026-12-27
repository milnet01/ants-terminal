#pragma once

// ConfigPaths — the ~/.claude/... and <config>/ants-terminal/hooks/...
// locations this project reads and writes, each named once. <config> is
// $XDG_CONFIG_HOME, or ~/.config when that is unset.
//
// Paths are returned as absolute QStrings. Callers are responsible for
// ensuring the directory exists (QDir::mkpath) before writing.

#include <QDir>
#include <QStandardPaths>
#include <QString>

namespace ConfigPaths {

// The Claude Code configuration root: $CLAUDE_CONFIG_DIR, or ~/.claude when
// that is unset (owned by Claude Code, not this project; we only read + write
// specific files under it). The paths below are written with ~/.claude.
inline QString claudeHome() {
    const QString config = qEnvironmentVariable("CLAUDE_CONFIG_DIR");
    return config.isEmpty() ? QDir::homePath() + QStringLiteral("/.claude")
                            : QDir::cleanPath(config);
}

// ~/.claude.json — Claude Code's own state and user-level MCP servers. It
// sits beside ~/.claude, but inside a $CLAUDE_CONFIG_DIR.
inline QString claudeJson() {
    const QString config = qEnvironmentVariable("CLAUDE_CONFIG_DIR");
    return (config.isEmpty() ? QDir::homePath() : config) + QStringLiteral("/.claude.json");
}

// ~/.claude/projects — per-project transcript subtree (ANTS-7269;
// session_cost and the load hint read it too).
inline QString claudeProjectsDir() {
    return claudeHome() + QStringLiteral("/projects");
}

// ~/.claude/sessions — active-session metadata (one .json per session).
inline QString claudeSessionsDir() {
    return claudeHome() + QStringLiteral("/sessions");
}

// ~/.claude/settings.json — global Claude Code settings (hooks,
// permissions, model, etc.). We merge into this file, never overwrite.
inline QString claudeSettingsJson() {
    return claudeHome() + QStringLiteral("/settings.json");
}

// ~/.claude/projects/<encoded>/memory/MEMORY.md — auto-memory index.
inline QString claudeProjectMemory(const QString &projectEncoded) {
    return claudeProjectsDir() + QLatin1Char('/') + projectEncoded
         + QStringLiteral("/memory/MEMORY.md");
}

// <config>/ants-terminal — this project's own config root, the folder
// Config::configPath() puts config.json in (ANTS-6022). Cleaned, because the
// hook paths below are compared with the ones in ~/.claude/settings.json.
inline QString antsConfigHome() {
    return QDir::cleanPath(QStandardPaths::writableLocation(
               QStandardPaths::ConfigLocation) + QStringLiteral("/ants-terminal"));
}

// <config>/ants-terminal/hooks — directory where we write helper shell
// scripts (e.g. claude-forward.sh for Claude Code hook forwarding).
inline QString antsHooksDir() {
    return antsConfigHome() + QStringLiteral("/hooks");
}

// <config>/ants-terminal/hooks/claude-forward.sh — forwarder script
// invoked by Claude Code hook entries in claudeSettingsJson().
inline QString antsClaudeForwardScript() {
    return antsHooksDir() + QStringLiteral("/claude-forward.sh");
}

// <config>/ants-terminal/hooks/claude-git-context.sh — UserPromptSubmit
// hook script that prints a <git-context> block so Claude Code doesn't
// need to run `git status` via the Bash tool. See
// tests/features/claude_git_context_hook/spec.md.
inline QString antsClaudeGitContextScript() {
    return antsHooksDir() + QStringLiteral("/claude-git-context.sh");
}

// ANTS-5236 — <RuntimeLocation>/ants-terminal, the private directory the
// Claude hook and MCP sockets bind in. Empty when Qt has no runtime location.
// RuntimeLocation is $XDG_RUNTIME_DIR, or Qt's own 0700 fallback under
// tempPath() when that is unset or not the user's at 0700.
inline QString antsRuntimeDir() {
    const QString runtime =
        QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
    if (runtime.isEmpty()) return {};
    return runtime + QStringLiteral("/ants-terminal");
}

}  // namespace ConfigPaths
