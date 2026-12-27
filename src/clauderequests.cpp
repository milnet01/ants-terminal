#include "clauderequests.h"

#include <QJsonObject>

namespace {

constexpr qint64 kFiveMinutesMs = 5 * 60 * 1000;
constexpr qint64 kOneHourMs = 60 * 60 * 1000;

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

}  // namespace

int ClaudeRequest::hitPercent() const {
    const qint64 input = cacheReadTokens + cacheWrittenTokens + newTokens;
    return input > 0 ? static_cast<int>(cacheReadTokens * 100 / input) : 0;
}

ClaudeRequestTracker::ClaudeRequestTracker(QObject *parent)
    : ClaudeTranscriptTrackerOf(parent) {}

std::optional<ClaudeRequest> ClaudeRequestTracker::newestCached(
        const QList<ClaudeRequest> &requests) {
    for (auto it = requests.crbegin(); it != requests.crend() && !it->compactedAfter; ++it)
        if (it->usedCache()) return *it;
    return std::nullopt;
}

void ClaudeRequestTracker::foldEvent(ClaudeRequestAccum &acc, const QJsonObject &ev,
                                     qint64 evMs) {
    const QString type = ev.value(QStringLiteral("type")).toString();
    if (type == QLatin1String("api-request")) {
        acc.sentMs = evMs;
        return;
    }
    if (type == QLatin1String("system")) {
        if (!acc.requests.isEmpty()
            && ev.value(QStringLiteral("subtype")).toString() == QLatin1String("compact_boundary"))
            acc.requests.last().compactedAfter = true;
        return;
    }
    if (type != QLatin1String("assistant")) return;

    const QJsonObject message = ev.value(QStringLiteral("message")).toObject();
    const QJsonObject usage = message.value(QStringLiteral("usage")).toObject();
    ClaudeRequest next;
    next.id = message.value(QStringLiteral("id")).toString();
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

    const bool sameReply = !acc.requests.isEmpty() && !next.id.isEmpty()
                           && acc.requests.constLast().id == next.id;
    if (sameReply) {
        next.startedMs = acc.requests.constLast().startedMs;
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
