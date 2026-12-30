#pragma once

// ANTS-7844 — Claude Code updates before each session started in an Ants
// tab. The `claude` wrapper (packaging/claude-wrapper/claude, built in as
// :/claude-wrapper/claude) runs `claude update`, then the real claude. Ants
// writes it at start; each tab reaches it through tabEnv().
// Contract: tests/features/claude_update_wrapper/spec.md.

#include <QByteArray>
#include <QList>
#include <QString>

// ANTS-7225 — the wrapper also loads Ants's add-on (packaging/claude-mod, built
// in as :/claude-mod/) into each session. Contract:
// docs/specs/ANTS-7225-secret-masking-mod.md.

namespace ClaudeUpdateWrapper {

// <data>/ants-terminal/claude-wrapper, where installForTabs() writes it.
QString defaultDir();

// Writes the wrapper to dir/claude, mode 0755, unless an identical copy is
// already there. True when dir/claude is the built-in wrapper afterwards.
bool install(const QString &dir);

// Writes the add-on's files under dir, leaving identical copies alone. The one
// that makes it loadable, hooks/hooks.json, is written last. The wrapper looks
// for the folder `claude-mod` beside its own.
bool installMod(const QString &dir);

// Startup: install() into defaultDir(), installMod() beside it, and export ANTS_CLAUDE_WRAPPER_DIR,
// which tabEnv() reads. Does nothing under Flatpak, whose host shell does not
// receive the terminal's environment.
void installForTabs();

// What a tab's shell gets on top of the terminal's environment while
// ANTS_CLAUDE_WRAPPER_DIR names a folder: PATH with that folder first, and an
// exported bash function `claude` that runs the wrapper, so a startup file
// that reorders PATH does not bypass it. Empty when the variable is unset or
// holds a ':' (it could not be a PATH entry).
QList<QByteArray> tabEnv();

}  // namespace ClaudeUpdateWrapper
