#pragma once

// The `claude plugin` commands the Settings switches run (ANTS-7912's
// ReplyPagesSwitch, ANTS-5570's WorkflowPackSwitch): one command at a time,
// in a QProcess, so the GUI never waits, and the readers for its --json
// listings.

#include <QByteArray>
#include <QList>
#include <QString>
#include <QStringList>

#include <functional>

class QObject;

namespace ants::claude_plugin {

// What a command gave: its exit code (-1 when it did not start, crashed or
// timed out), stdout and stderr.
using Done = std::function<void(int exitCode, const QByteArray &out,
                                const QByteArray &err)>;

// Runs `claude <args>` with claude_setup::claudeProgram(), stopped after
// 180 s; `done` runs on `owner`'s thread once it ends, never after
// `owner` is destroyed. It gets no input, so a question fails instead of
// waiting, and no API-key or Bedrock/Vertex variables, which plugin
// commands do not need (as Hearth runs them, HRTH-0059). An empty
// `workingDir` is Ants' own.
void run(QObject *owner, const QStringList &args, const Done &done,
         const QString &workingDir = {});

struct Listed {
    bool found = false;
    bool enabled = false;
};

// An id in `claude plugin list --json` (one entry per scope); a `scope`
// reads only that scope's entries.
Listed pluginIn(const QByteArray &json, const QString &id, const QString &scope = {});

// Where a plugin is installed: its scope, and the project folder for a
// `project` or `local` one. `claude` uninstalls those only from that folder
// (checked 2026-12-23, Claude Code 2.1.356).
struct Install {
    QString scope;
    QString projectPath;
};
// Each place `claude plugin list --json` lists an id.
QList<Install> pluginInstalls(const QByteArray &json, const QString &id);
// A name in `claude plugin marketplace list --json`.
bool marketplaceIn(const QByteArray &json, const QString &name);
// That marketplace's installLocation, or empty when it is not listed.
QString marketplaceLocation(const QByteArray &json, const QString &name);
// The last line a command printed, for a status line.
QString lastLine(const QByteArray &err, const QByteArray &out);

// Said after each switch: a plugin change reaches only new sessions.
QString reloadNote();

}  // namespace ants::claude_plugin
