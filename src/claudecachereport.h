// What the status bar says about a chat's prompt cache beyond the countdown:
// the table of turns, why a request missed, and idle compaction (ANTS-7217,
// 7226, 7227, 7228). ClaudeRequestTracker works out the figures; this words
// them, and reads Claude Code's settings files for idleCompactionEnabled().

#pragma once

#include <QColor>
#include <QList>
#include <QString>

#include "clauderequests.h"

namespace claudecachereport {

struct Colours {
    QColor good, middling, poor;
};

// The time of day, with the date where that is not the day of `nowMs`.
QString clockText(qint64 ms, qint64 nowMs);
// "45s", "2m 14s", "1h 34m".
QString durationText(qint64 ms);
// "124,937", whatever the system locale.
QString groupedCount(qint64 n);

// "" where the newest turn missed nothing.
QString missNote(const QList<ClaudeRequest> &requests);
// When Claude Code may compact the chat by itself, "" where it will not.
QString idleCompactionNote(const QList<ClaudeRequest> &requests, qint64 nowMs);
// What a big chat whose cache went cold is best done with.
QString coldAdvice(qint64 tokens);
// The hover text after it did.
QString compactedIdleNote(const ClaudeRequest &last, qint64 nowMs);
// "" for none. `atLeast`: the transcript is longer than the part that was read.
QString compactionsNote(int count, bool atLeast);
// The newest turns first, as rich text; "" for no turn.
QString turnTable(const QList<ClaudeRequest> &requests, qint64 nowMs, const Colours &colours);

// Whether Claude Code's settings leave idle compaction on for `projectDir`.
bool idleCompactionEnabled(const QString &projectDir);

}  // namespace claudecachereport
