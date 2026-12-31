// ANTS-5172 — the `processes` verb: what a Claude session, or every Ants tab,
// left running, the ports it listens on, and cc-job jobs; and stopping one.
//
// Served by ants-mcpd from /proc and cc-job's own records, so it needs no
// terminal. It holds no state between calls.
// Contract: tests/features/session_processes/spec.md.
#pragma once

#include <QJsonObject>
#include <QString>

#include <sys/types.h>

namespace sessionprocs {

struct Env {
    QString procRoot = QStringLiteral("/proc");
    pid_t self = 0;        // Whose session this is; 0 is this process.
    QString jobDir;        // Empty is cc-job's own rule for its folder.
    QString sessionId;     // The caller's Claude session, for a job's `mine`.
};

// Answers one call. `root` is the caller's project, whose jobs are listed.
QJsonObject serve(const QJsonObject &args, const QString &root, const Env &env = {});

// A command line as shown to a reader: arguments joined by spaces, values that
// look like secrets masked, cut to a length.
QString shownCommand(const QByteArray &cmdline);

}  // namespace sessionprocs
