#include "clauderequests.h"
#include "sessioncostverb.h"

#include <QJsonArray>
#include <QJsonObject>

#include <algorithm>
#include <numeric>

namespace {

constexpr qint64 kFiveMinutesMs = 5 * 60 * 1000;
constexpr qint64 kOneHourMs = 60 * 60 * 1000;
constexpr qint64 kIdleCompactionLeadMs = 6 * 60 * 1000;   // before the cache lapses
constexpr qint64 kIdleCompactionTokens = 200'000;
constexpr qint64 kSmallCacheTokens = 10'000;   // too little to miss

// The lifetime of the cache entries `usage` says were written, 0 for none.
qint64 writtenLifetime(const QJsonObject &usage) {
    const QJsonObject written = usage.value(QStringLiteral("cache_creation")).toObject();
    // Writes of both lifetimes: the shorter one lapses first.
    if (written.value(QStringLiteral("ephemeral_5m_input_tokens")).toInteger() > 0)
        return kFiveMinutesMs;
    if (written.value(QStringLiteral("ephemeral_1h_input_tokens")).toInteger() > 0)
        return kOneHourMs;
    return 0;
}

// The lifetime `record` says its request asked for.
qint64 requestedLifetime(const QJsonObject &record) {
    return record.value(QStringLiteral("promptCacheRequested")).toString() == QLatin1String("1h")
               ? kOneHourMs : kFiveMinutesMs;
}

// Whether a `user` record is a message to Claude rather than a tool's result.
bool isPrompt(const QJsonObject &record) {
    if (record.value(QStringLiteral("isMeta")).toBool()) return false;
    const QJsonValue content =
        record.value(QStringLiteral("message")).toObject().value(QStringLiteral("content"));
    if (content.isString()) return true;
    const QJsonArray blocks = content.toArray();
    return std::any_of(blocks.cbegin(), blocks.cend(), [](const QJsonValue &b) {
        return b.toObject().value(QStringLiteral("type")).toString() == QLatin1String("text");
    }) && std::none_of(blocks.cbegin(), blocks.cend(), [](const QJsonValue &b) {
        return b.toObject().value(QStringLiteral("type")).toString() == QLatin1String("tool_result");
    });
}

// Note on `last`, the request that made the call, what a tool's result says.
void foldToolResult(ClaudeRequest &last, const QJsonObject &record) {
    for (const QJsonValue &b : record.value(QStringLiteral("message")).toObject()
                                   .value(QStringLiteral("content")).toArray())
        if (b.toObject().value(QStringLiteral("is_error")).toBool()) ++last.failedCalls;
    // Edit and Write answer with the file and its changes; Read has no patch.
    const QJsonObject result = record.value(QStringLiteral("toolUseResult")).toObject();
    const QString path = result.value(QStringLiteral("filePath")).toString();
    if (!path.isEmpty() && result.contains(QStringLiteral("structuredPatch"))
        && !last.editedFiles.contains(path))
        last.editedFiles.append(path);
}

int percentRead(qint64 read, qint64 written, qint64 fresh) {
    const qint64 input = read + written + fresh;
    return input > 0 ? static_cast<int>(read * 100 / input) : 0;
}

}  // namespace

int ClaudeRequest::hitPercent() const {
    return percentRead(cacheReadTokens, cacheWrittenTokens, newTokens);
}

int ClaudeCacheTurn::hitPercent() const {
    return percentRead(cacheReadTokens, cacheWrittenTokens, newTokens);
}

ClaudeRequestTracker::ClaudeRequestTracker(QObject *parent)
    : ClaudeTranscriptTrackerOf(parent) {}

std::optional<ClaudeRequest> ClaudeRequestTracker::newestCached(
        const QList<ClaudeRequest> &requests) {
    for (auto it = requests.crbegin(); it != requests.crend() && it->compactionsAfter == 0; ++it)
        if (it->usedCache()) return *it;
    return std::nullopt;
}

int ClaudeRequestTracker::compactions(const QList<ClaudeRequest> &requests) {
    return std::accumulate(requests.cbegin(), requests.cend(), 0,
        [](int sum, const ClaudeRequest &r) { return sum + r.compactionsAfter; });
}

ClaudeCacheMiss ClaudeRequestTracker::missAt(const QList<ClaudeRequest> &requests, qsizetype i) {
    if (i <= 0 || i >= requests.size()) return ClaudeCacheMiss::None;
    const ClaudeRequest &before = requests.at(i - 1);
    const ClaudeRequest &now = requests.at(i);
    const qint64 cached = before.cacheReadTokens + before.cacheWrittenTokens;
    if (cached < kSmallCacheTokens || now.cacheReadTokens * 2 >= cached)
        return ClaudeCacheMiss::None;
    if (before.compactionsAfter > 0) return ClaudeCacheMiss::Compacted;
    if (now.model != before.model) return ClaudeCacheMiss::ModelChanged;
    if (now.startedMs >= before.startedMs + before.cacheLifetimeMs) return ClaudeCacheMiss::Lapsed;
    return ClaudeCacheMiss::PromptChanged;
}

QList<ClaudeCacheTurn> ClaudeRequestTracker::turns(const QList<ClaudeRequest> &requests) {
    QList<ClaudeCacheTurn> out;
    for (qsizetype i = 0; i < requests.size(); ++i) {
        const ClaudeRequest &r = requests.at(i);
        if (i == 0 || r.turn != requests.at(i - 1).turn) out.append({.startedMs = r.startedMs});
        ClaudeCacheTurn &t = out.last();
        ++t.requests;
        t.cacheReadTokens += r.cacheReadTokens;
        t.cacheWrittenTokens += r.cacheWrittenTokens;
        t.newTokens += r.newTokens;
        if (const ClaudeCacheMiss miss = missAt(requests, i); miss != ClaudeCacheMiss::None)
            t.miss = miss;
    }
    return out;
}

std::optional<qint64> ClaudeRequestTracker::idleCompactionMs(const QList<ClaudeRequest> &requests) {
    if (requests.isEmpty()) return std::nullopt;
    const ClaudeRequest &r = requests.constLast();
    if (r.turnEndedMs == 0 || r.compactionsAfter > 0 || r.cacheLifetimeMs != kOneHourMs
        || r.cacheReadTokens + r.cacheWrittenTokens + r.newTokens < kIdleCompactionTokens)
        return std::nullopt;
    return r.startedMs + r.cacheLifetimeMs - kIdleCompactionLeadMs;
}

void ClaudeRequestTracker::foldEvent(ClaudeRequestAccum &acc, const QJsonObject &ev,
                                     qint64 evMs) {
    const QString type = ev.value(QStringLiteral("type")).toString();
    if (type == QLatin1String("api-request")) {
        acc.sentMs = evMs;
        return;
    }
    if (type == QLatin1String("system")) {
        if (acc.requests.isEmpty()) return;
        ClaudeRequest &last = acc.requests.last();
        const QString subtype = ev.value(QStringLiteral("subtype")).toString();
        if (subtype == QLatin1String("compact_boundary")) {
            ++last.compactionsAfter;
            last.compactedIdle = false;
            last.compactedAtMs = evMs;
        } else if (subtype == QLatin1String("turn_duration")) {
            if (last.turn != acc.turn) return;   // of a turn that made no request
            last.turnEndedMs = evMs;
            last.turnMs = ev.value(QStringLiteral("durationMs")).toInteger();
            acc.turn = last.turn + 1;
        } else if (ev.value(QStringLiteral("tag")).toString()
                   == QLatin1String("compacted_while_away")) {
            last.compactedIdle = last.compactionsAfter > 0;
        }
        return;
    }
    if (type == QLatin1String("user")) {
        if (acc.requests.isEmpty()) return;
        // An interrupted turn has no turn_duration, so the next prompt ends it.
        if (isPrompt(ev)) acc.turn = acc.requests.constLast().turn + 1;
        else foldToolResult(acc.requests.last(), ev);
        return;
    }
    if (type != QLatin1String("assistant")) return;

    const QJsonObject message = ev.value(QStringLiteral("message")).toObject();
    const QJsonObject usage = message.value(QStringLiteral("usage")).toObject();
    const QString id = message.value(QStringLiteral("id")).toString();
    const bool sameReply = !acc.requests.isEmpty() && !id.isEmpty()
                           && acc.requests.constLast().id == id;
    ClaudeRequest next;
    if (sameReply) next = acc.requests.constLast();
    else next.turn = acc.turn;
    next.id = id;
    next.model = message.value(QStringLiteral("model")).toString();
    next.cacheReadTokens =
        usage.value(QStringLiteral("cache_read_input_tokens")).toInteger();
    next.cacheWrittenTokens =
        usage.value(QStringLiteral("cache_creation_input_tokens")).toInteger();
    next.newTokens = usage.value(QStringLiteral("input_tokens")).toInteger();
    // Claude Code also writes assistant records that no request produced;
    // their usage is all zero.
    if (!next.usedCache() && next.newTokens == 0) return;

    // A read restarts the lifetime the cache was written with.
    if (const qint64 written = writtenLifetime(usage)) acc.writtenLifetimeMs = written;
    next.cacheLifetimeMs =
        acc.writtenLifetimeMs > 0 ? acc.writtenLifetimeMs : requestedLifetime(ev);

    if (!acc.prices || acc.requests.isEmpty() || acc.requests.constLast().turn != next.turn)
        acc.prices = std::make_shared<const SessionCost::Prices>(
            SessionCost::loadPrices(SessionCost::pricesFile()));
    QSet<QString> unpriced;
    const double usd = SessionCost::requestCost(usage, next.model, *acc.prices, &unpriced);
    next.costUsd = unpriced.isEmpty() ? std::optional(usd) : std::nullopt;

    if (sameReply) {
        acc.requests.last() = next;
        return;
    }
    // A sending time after the reply belongs to another request.
    next.startedMs = acc.sentMs > 0 && acc.sentMs <= evMs ? acc.sentMs : evMs;
    acc.sentMs = 0;
    acc.requests.append(next);
}

QList<ClaudeRequest> ClaudeRequestTracker::parse(const QString &path,
                                                 ClaudeTranscript::Cursor &cursor,
                                                 ClaudeRequestAccum &acc) const {
    ClaudeTranscript::walkFrom(path, cursor, [&acc](const QJsonObject &ev, qint64 evMs) {
        foldEvent(acc, ev, evMs);
    });
    return acc.requests;
}

bool ClaudeRequestTracker::sameRow(const ClaudeRequest &a, const ClaudeRequest &b) const {
    return a == b;
}
