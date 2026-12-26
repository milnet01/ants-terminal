#pragma once

// What the MCP verbs' `gh` calls share: CiHistory's many and GithubFile's one
// or two. The status bar's own repository probe does not use it.
// Runs through HostExec, so a Flatpak build uses the host's `gh`.

#include <QByteArray>
#include <QProcessEnvironment>
#include <QString>
#include <QStringList>

namespace GhCli {

struct Call {
    bool started = false;
    bool timedOut = false;
    int exitCode = -1;   // -1: not started, killed at its time limit, or crashed
    QByteArray out, err;
};

inline constexpr int kStartMs = 5000;   // the longest wait for gh to start

// No prompt, no update notice, no colour.
QProcessEnvironment environment();

// The last 2 000 characters of what a failed call wrote, for `stderr_tail`.
QString errorTail(const Call &c);

// One `gh args` run in `dir`, killed after `budgetMs`.
Call run(const QString &dir, const QStringList &args, int budgetMs);

} // namespace GhCli
