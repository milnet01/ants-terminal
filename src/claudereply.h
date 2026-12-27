// A one-line summary of Claude's last reply for the status bar: time taken,
// files edited, tool calls that failed, and cost (ANTS-7216).

#pragma once

#include <QList>
#include <QString>
#include <QStringList>

#include <optional>

#include "clauderequests.h"

struct ClaudeReply {
    qint64      endedMs = 0;
    qint64      tookMs = 0;          // 0 for unknown
    QStringList editedFiles = {};         // each once, in the order first edited
    int         failedCalls = 0;
    std::optional<double> costUsd = {};   // none where a request could not be priced
    bool        fromOldest = false;  // it begins at the oldest request that was read

    // The newest turn Claude finished; an interrupted one does not count.
    static std::optional<ClaudeReply> newest(const QList<ClaudeRequest> &requests);

    // "2m 14s · 3 files · 1 error · $0.42", leaving out what is zero or unknown.
    QString face() const;
    // The same in words, naming the files; those under `projectDir` without it.
    // `cut`: the transcript is longer than the part that was read.
    QString tooltip(const QString &projectDir, qint64 nowMs, bool cut = false) const;
};
