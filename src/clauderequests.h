// The API requests a Claude Code session made, read from its transcript, and
// how long the prompt cache they left behind stays warm (ANTS-7206).

#pragma once

#include <QList>
#include <QString>

#include <optional>

#include "claudetranscripttracker.h"
#include "claudetranscriptwalker.h"

// One request of the main conversation. Claude Code writes a reply as several
// transcript records that share a message id; they make one ClaudeRequest.
struct ClaudeRequest {
    QString id;                  // message.id
    qint64  startedMs = 0;       // when it was sent; the reply's own time when
                                 // the transcript does not record the sending
    qint64  cacheReadTokens = 0;
    qint64  cacheWrittenTokens = 0;
    qint64  newTokens = 0;       // input that neither came from the cache nor
                                 // was written to it
    qint64  cacheLifetimeMs = 0; // how long the cache lasts after this request
    bool    compactedAfter = false; // the chat was compacted before the next one

    bool usedCache() const { return cacheReadTokens + cacheWrittenTokens > 0; }
    // Share of the input that came from the cache, 0 to 100, rounded down.
    int hitPercent() const;

    friend bool operator==(const ClaudeRequest &, const ClaudeRequest &) = default;
};

struct ClaudeRequestAccum {
    QList<ClaudeRequest> requests;   // oldest first
    qint64 sentMs = 0;               // a request sent, its reply not seen yet
    qint64 writtenLifetimeMs = 0;    // the lifetime the newest cache write asked for
};

// The focused transcript's requests, oldest first, from its last
// ClaudeTranscript::kMaxWalkBytes. tasksChanged() fires when one was added or
// its figures moved.
class ClaudeRequestTracker
    : public ClaudeTranscriptTrackerOf<ClaudeRequest, ClaudeRequestAccum> {
    Q_OBJECT

public:
    explicit ClaudeRequestTracker(QObject *parent = nullptr);

    const QList<ClaudeRequest> &requests() const { return tasks(); }
    // The newest request that read or wrote the cache: the one the cache's
    // remaining time counts from. None after a compaction: the cache holds the
    // chat as it was before, so the next request cannot use it.
    static std::optional<ClaudeRequest> newestCached(const QList<ClaudeRequest> &requests);

    // Fold one transcript event into `acc`; one cold walk feeds every kind of
    // tracker (ClaudeTranscriptTracker::primeColdWalk).
    static void foldEvent(ClaudeRequestAccum &acc, const QJsonObject &ev, qint64 evMs);

protected:
    QList<ClaudeRequest> parse(const QString &path, ClaudeTranscript::Cursor &cursor,
                               ClaudeRequestAccum &acc) const override;
    bool sameRow(const ClaudeRequest &a, const ClaudeRequest &b) const override;
};
