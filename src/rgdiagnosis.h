#pragma once

// ANTS-4650 — one owner of the "why did ripgrep not start?" answer, shared by
// the three verbs that spawn it (workspace_search, cited_by,
// co_change_family).
//
// Why it exists. One fixed message ("is ripgrep installed?") can name only one
// cause, while a missing rg and a failed spawn need different repairs. The
// wrong one sends the reader to raw grep, the cost workspace_search exists to
// remove.
//
// The evidence is gathered at the spawn site and passed in rather than
// classified there, so the branches are testable without making ripgrep
// vanish — and so this stays out of remotecontrol_internal.h, which
// tests/features/rc_tu_split INV-5 keeps out of the test tree.

#include <QString>

namespace RgDiagnosis {

// Everything known about a spawn that did not start.
struct StartFailure {
    QString exePath;                  // resolved rg; EMPTY means not on PATH
    QString workingDir;
    bool    workingDirExists = true;
    bool    stillStarting    = false; // wait expired, process still Starting
    QString errorString;              // QProcess::errorString()
    QString pathEnv;                  // the PATH actually searched
    int     startTimeoutMs   = 0;
};

// One sentence naming the cause and the repair it implies. Four causes, four
// different repairs: two that read alike are two of which one gets the wrong
// one.
QString explain(const StartFailure &f);

}  // namespace RgDiagnosis
