// The API requests a Claude Code session made, read from its transcript, and
// how long the prompt cache they left behind stays warm (ANTS-7206). From the
// same list: how often the chat was compacted (ANTS-7217), why a request missed
// the cache (ANTS-7226), the figures per turn (ANTS-7227), when Claude Code
// may compact an idle chat by itself (ANTS-7228), and what each request edited,
// failed at and cost (ANTS-7216).

#pragma once

#include <QList>
#include <QString>
#include <QStringList>

#include <memory>
#include <optional>

#include "claudetranscripttracker.h"
#include "claudetranscriptwalker.h"

namespace SessionCost { struct Prices; }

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
    QString model;               // message.model
    int     turn = 0;            // requests answering one prompt share it
    qint64  turnEndedMs = 0;     // when Claude finished its turn with this request, 0: it did not
    qint64  turnMs = 0;          // how long that turn took, 0 for unknown
    QStringList editedFiles;     // what the Edit and Write calls after it changed
    int     failedCalls = 0;     // the tool calls after it that failed
    std::optional<double> costUsd;   // at the price file's prices; none where it has none
    int     compactionsAfter = 0;   // times the chat was compacted before the next one
    bool    compactedIdle = false;  // Claude Code did the newest by itself, while idle
    qint64  compactedAtMs = 0;      // when the newest was

    bool usedCache() const { return cacheReadTokens + cacheWrittenTokens > 0; }
    // Share of the input that came from the cache, 0 to 100, rounded down.
    int hitPercent() const;

    friend bool operator==(const ClaudeRequest &, const ClaudeRequest &) = default;
};

// Why a request read back less than half of the cache it should have found.
enum class ClaudeCacheMiss { None, Compacted, ModelChanged, Lapsed, PromptChanged };

// The requests of one turn, added up.
struct ClaudeCacheTurn {
    qint64 startedMs = 0;
    int    requests = 0;
    qint64 cacheReadTokens = 0;
    qint64 cacheWrittenTokens = 0;
    qint64 newTokens = 0;
    ClaudeCacheMiss miss = ClaudeCacheMiss::None;   // its newest miss

    int hitPercent() const;
};

struct ClaudeRequestAccum {
    QList<ClaudeRequest> requests;   // oldest first
    qint64 sentMs = 0;               // a request sent, its reply not seen yet
    qint64 writtenLifetimeMs = 0;    // the lifetime the newest cache write asked for
    int turn = 0;                    // the turn the next request belongs to
    std::shared_ptr<const SessionCost::Prices> prices;   // read again for each turn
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

    static int compactions(const QList<ClaudeRequest> &requests);
    static ClaudeCacheMiss missAt(const QList<ClaudeRequest> &requests, qsizetype i);
    // Oldest first.
    static QList<ClaudeCacheTurn> turns(const QList<ClaudeRequest> &requests);
    // About when Claude Code compacts the chat by itself if nothing is sent:
    // none unless the turn is over, the cache lasts an hour and the chat is
    // large. Measured on Claude Code 2.1.335 to 2.1.358, which do not state the
    // rule: 146 such compactions came 54 minutes after the last reply, each on a
    // chat of about 200,000 tokens or more. Some chats that fit are left alone.
    static std::optional<qint64> idleCompactionMs(const QList<ClaudeRequest> &requests);

    // Fold one transcript event into `acc`; one cold walk feeds every kind of
    // tracker (ClaudeTranscriptTracker::primeColdWalk).
    static void foldEvent(ClaudeRequestAccum &acc, const QJsonObject &ev, qint64 evMs);

protected:
    QList<ClaudeRequest> parse(const QString &path, ClaudeTranscript::Cursor &cursor,
                               ClaudeRequestAccum &acc) const override;
    bool sameRow(const ClaudeRequest &a, const ClaudeRequest &b) const override;
};
