#include "colonyqueue.h"

#include "mcprefusal.h"
#include "roadmapparse.h"   // foldId
#include "roadmapstore.h"
#include "shellutils.h"     // hasControlChar

#include <QJsonArray>
#include <QSet>

#include <algorithm>
#include <optional>
#include <tuple>
#include <utility>

namespace ColonyQueue {
namespace {

using Row = RoadmapStore::ColonyRow;

constexpr QLatin1String kQueued("queued");
constexpr QLatin1String kClaimed("claimed");
constexpr QLatin1String kReported("reported");

// Room a queued record keeps free for the owner and heartbeat a claim adds. A
// queued task too large to claim would stop every worker behind it.
constexpr int kClaimReserveBytes = 8 * 1024;

QJsonObject refuse(const char *code, const QString &message) {
    return mcp::refusal(QLatin1String(code), QStringLiteral("colony: ") + message);
}

QJsonObject storeFailed(const QString &why) {
    return refuse("store_failed",
                  QStringLiteral("the roadmap store could not be used: %1. Nothing changed; "
                                 "call again.").arg(why));
}

QString stamp(const QDateTime &t) { return t.toUTC().toString(Qt::ISODate); }

QString text(const QJsonObject &o, const char *key) {
    return o.value(QLatin1String(key)).toString();
}

bool isClosed(const QString &status) {
    return status == QLatin1String("shipped") || status == QLatin1String("dropped");
}

bool heldBy(const Row &row, const QString &owner) {
    return text(row.record, "state") == kClaimed && text(row.record, "owner") == owner;
}

qint64 heartbeatAge(const QJsonObject &record, const QDateTime &now) {
    return QDateTime::fromString(text(record, "heartbeat_at"), Qt::ISODate).secsTo(now);
}

// The store transaction one writing op runs in. Any return before commit()
// rolls back.
class Tx {
public:
    explicit Tx(RoadmapStore &store) : m_store(store), m_open(store.begin(&m_error)) {}
    ~Tx() { if (m_open) m_store.rollback(); }
    Tx(const Tx &) = delete;
    Tx &operator=(const Tx &) = delete;

    bool open() const { return m_open; }
    QString error() const { return m_error; }

    // Writes the record and ends the transaction; `reply` on success.
    QJsonObject save(qint64 itemPk, const QJsonObject &record, QJsonObject reply) {
        const qsizetype bytes = RoadmapStore::canonicalJson(record).toUtf8().size();
        if (bytes == 0)
            return refuse("bad_args", QStringLiteral("the text is not valid Unicode; nothing "
                                                     "changed"));
        const int cap = text(record, "state") == kQueued ? kRecordMaxBytes - kClaimReserveBytes
                                                         : kRecordMaxBytes;
        if (bytes > cap)
            return refuse("too_large", QStringLiteral("the task's record would pass %1 bytes; "
                                                      "nothing changed").arg(cap));
        if (!m_store.setColonyRecord(itemPk, record, &m_error) || !m_store.commit(&m_error))
            return storeFailed(m_error);
        m_open = false;
        return reply;
    }

private:
    RoadmapStore &m_store;
    QString m_error;   // before m_open, whose initialiser fills it
    bool m_open;
};

// One item and its record, which is empty when it has none. Fills `refusal` and
// returns nullopt when the id names no item or the store fails.
std::optional<Row> find(const RoadmapStore &store, qint64 projectId, const QString &id,
                        QJsonObject *refusal) {
    if (id.isEmpty()) {   // which colonyRows() reads as every record
        *refusal = refuse("missing_field", QStringLiteral("this op needs \"id\""));
        return std::nullopt;
    }
    QString err;
    const auto rows = store.colonyRows(projectId, id, &err);
    if (rows && !rows->isEmpty())
        return rows->first();
    const auto pk = rows ? store.findItem(projectId, id, &err) : std::nullopt;
    if (!pk) {
        *refusal = err.isEmpty()
            ? refuse("bullet_not_found", QStringLiteral("no roadmap item %1").arg(id))
            : storeFailed(err);
        return std::nullopt;
    }
    const auto item = store.readItem(*pk, &err);
    if (!item) {
        *refusal = storeFailed(err);
        return std::nullopt;
    }
    return Row{*pk, item->id, item->status, item->headline, {}};
}

QJsonObject notQueued(const QString &id, const char *why) {
    return refuse("not_queued", QStringLiteral("%1 %2").arg(id, QLatin1String(why)));
}

QJsonObject itemClosed(const Row &row) {
    return refuse("item_closed", QStringLiteral("%1 is %2 on the roadmap").arg(row.id, row.status));
}

QJsonObject claimHeld(const Row &row, const QString &message) {
    QJsonObject r = refuse("claim_held", message);
    r[QStringLiteral("held_id")] = row.id;
    r[QStringLiteral("owner")]   = row.record.value(QLatin1String("owner"));
    return r;
}

QJsonObject claimLost(const QString &id) {
    return refuse("claim_lost", QStringLiteral("this worktree does not hold %1. Stop work on "
                                               "it; nothing changed.").arg(id));
}

// An empty string when `lane` is a valid list of project-relative paths.
QString laneError(const QJsonValue &lane) {
    const QJsonArray paths = lane.toArray();
    if (paths.isEmpty() || paths.size() > kLaneMaxPaths)
        return QStringLiteral("\"lane\" must be a list of 1 to %1 paths").arg(kLaneMaxPaths);
    for (const auto &v : paths) {
        QString path = v.toString();
        const bool control = hasControlChar(path);
        if (path.endsWith(QLatin1Char('/')))
            path.chop(1);   // a folder
        const QStringList segments = path.split(QLatin1Char('/'));
        const bool badSegment = std::any_of(segments.cbegin(), segments.cend(),
                                            [](const QString &s) {
            return s.isEmpty() || s == QLatin1String(".") || s == QLatin1String("..");
        });
        if (control || badSegment)
            return QStringLiteral("\"%1\" in \"lane\" is not a project-relative path")
                .arg(v.toString());
    }
    return {};
}

bool isText(const QJsonValue &v) { return !v.toString().isEmpty(); }

// The two shapes of ~/.claude/standards/unchecked-changes.md § 6, with no other
// key: whoever merges branches on `kind`.
bool isDeclaration(const QJsonValue &v) {
    const QJsonObject o = v.toObject();
    const QStringList keyList = o.keys();
    const QSet<QString> keys(keyList.cbegin(), keyList.cend());
    if (text(o, "kind") == QLatin1String("name"))
        return keys == QSet<QString>{QStringLiteral("kind"), QStringLiteral("old"),
                                     QStringLiteral("new"), QStringLiteral("language")}
            && isText(o.value(QLatin1String("old"))) && isText(o.value(QLatin1String("new")))
            && isText(o.value(QLatin1String("language")));
    if (text(o, "kind") != QLatin1String("behaviour"))
        return false;
    const QJsonArray sites = o.value(QLatin1String("sites")).toArray();
    return keys == QSet<QString>{QStringLiteral("kind"), QStringLiteral("sites"),
                                 QStringLiteral("reader"), QStringLiteral("language")}
        && !sites.isEmpty() && std::all_of(sites.cbegin(), sites.cend(), isText)
        && isText(o.value(QLatin1String("reader")))
        && o.value(QLatin1String("language")).isNull();
}

// The report to store, or a refusal when a field is missing or malformed.
std::optional<QJsonObject> readReport(const QJsonObject &request, QJsonObject *refusal) {
    const QString outcome = text(request, "outcome");
    if (outcome != QLatin1String("done") && outcome != QLatin1String("blocked")
        && outcome != QLatin1String("failed")) {
        *refusal = refuse("bad_args", QStringLiteral("\"outcome\" must be done, blocked or failed"));
        return std::nullopt;
    }
    const QString summary = text(request, "summary");
    const QString commit = text(request, "commit");
    const QJsonValue changes = request.value(QLatin1String("changes"));
    if (summary.isEmpty()
        || (outcome == QLatin1String("done") && (commit.isEmpty() || !changes.isArray()))) {
        *refusal = refuse("missing_field",
                          QStringLiteral("a report needs \"summary\"; outcome \"done\" also needs "
                                         "\"commit\" and \"changes\" ([] declares nothing)"));
        return std::nullopt;
    }
    const QJsonArray declared = changes.toArray();
    if ((!changes.isUndefined() && !changes.isArray())
        || !std::all_of(declared.cbegin(), declared.cend(), isDeclaration)) {
        *refusal = refuse("bad_args",
                          QStringLiteral("each \"changes\" entry is {kind:\"name\", old, new, "
                                         "language} or {kind:\"behaviour\", sites, reader, "
                                         "language:null}"));
        return std::nullopt;
    }
    QJsonObject r{{QStringLiteral("outcome"), outcome}, {QStringLiteral("summary"), summary}};
    if (!commit.isEmpty())
        r[QStringLiteral("commit")] = commit;
    if (changes.isArray())
        r[QStringLiteral("changes")] = declared;
    return r;
}

QJsonObject claimReply(const Row &row, bool resumed) {
    QJsonObject r{{QStringLiteral("ok"), true},
                  {QStringLiteral("id"), row.id},
                  {QStringLiteral("headline"), row.headline}};
    for (const char *key : {"lane", "attempts", "failure"}) {
        const QLatin1String k(key);
        if (row.record.contains(k))
            r[k] = row.record.value(k);
    }
    if (resumed)
        r[QStringLiteral("resumed")] = true;
    return r;
}

// Queue order: longest queued first, then by id: its prefix, then its number.
// Under one prefix the shorter id is the lower number.
bool queuedBefore(const Row &a, const Row &b) {
    const auto key = [](const Row &r) {
        return std::make_tuple(text(r.record, "queued_at"),
                               r.id.left(r.id.lastIndexOf(QLatin1Char('-'))), r.id.size(), r.id);
    };
    return key(a) < key(b);
}

}  // namespace

QJsonObject queue(RoadmapStore &store, qint64 projectId, const QString &id,
                  const QJsonValue &lane, const QDateTime &now) {
    if (const QString why = laneError(lane); !why.isEmpty())
        return refuse("bad_args", why);
    Tx tx(store);
    if (!tx.open())
        return storeFailed(tx.error());
    QJsonObject refusal;
    auto row = find(store, projectId, id, &refusal);
    if (!row)
        return refusal;
    if (isClosed(row->status))
        return itemClosed(*row);
    if (!row->record.isEmpty() && text(row->record, "state") != kQueued)
        return claimHeld(*row, QStringLiteral("%1 is %2; release it first")
                                   .arg(row->id, text(row->record, "state")));
    QJsonObject &rec = row->record;
    rec[QStringLiteral("state")]     = kQueued;
    rec[QStringLiteral("lane")]      = lane;
    rec[QStringLiteral("queued_at")] = stamp(now);
    rec[QStringLiteral("attempts")]  = rec.value(QLatin1String("attempts")).toInt();
    return tx.save(row->itemPk, rec, {{QStringLiteral("ok"), true},
                                      {QStringLiteral("id"), row->id},
                                      {QStringLiteral("state"), kQueued}});
}

QJsonObject claim(RoadmapStore &store, qint64 projectId, const QString &owner,
                  const QString &id, const QDateTime &now) {
    Tx tx(store);
    if (!tx.open())
        return storeFailed(tx.error());
    QString err;
    const auto rows = store.colonyRows(projectId, {}, &err);
    if (!rows)
        return storeFailed(err);

    const auto held = std::find_if(rows->cbegin(), rows->cend(),
                                   [&](const Row &r) { return heldBy(r, owner); });
    if (held != rows->cend()) {
        if (id.isEmpty() || RoadmapParse::foldId(id) == RoadmapParse::foldId(held->id))
            return claimReply(*held, true);
        return claimHeld(*held, QStringLiteral("this worktree already holds %1").arg(held->id));
    }

    std::optional<Row> row;
    if (id.isEmpty()) {
        for (const Row &r : *rows)
            if (text(r.record, "state") == kQueued && !isClosed(r.status)
                && (!row || queuedBefore(r, *row)))
                row = r;
        if (!row)
            return {{QStringLiteral("ok"), true}, {QStringLiteral("empty"), true}};
    } else {
        QJsonObject refusal;
        row = find(store, projectId, id, &refusal);
        if (!row)
            return refusal;
        if (isClosed(row->status))
            return itemClosed(*row);
        if (row->record.isEmpty())
            return notQueued(row->id, "is not in the queue");
        if (text(row->record, "state") == kClaimed)
            return claimHeld(*row, QStringLiteral("another worker holds %1").arg(row->id));
        if (text(row->record, "state") == kReported)
            return notQueued(row->id, "is reported and waits for the orchestrator");
    }
    QJsonObject &rec = row->record;
    rec[QStringLiteral("state")]        = kClaimed;
    rec[QStringLiteral("owner")]        = owner;
    rec[QStringLiteral("heartbeat_at")] = stamp(now);
    rec[QStringLiteral("attempts")]     = rec.value(QLatin1String("attempts")).toInt() + 1;
    return tx.save(row->itemPk, rec, claimReply(*row, false));
}

QJsonObject heartbeat(RoadmapStore &store, qint64 projectId, const QString &owner,
                      const QString &id, const QDateTime &now) {
    Tx tx(store);
    if (!tx.open())
        return storeFailed(tx.error());
    QJsonObject refusal;
    auto row = find(store, projectId, id, &refusal);
    if (!row)
        return refusal;
    if (!heldBy(*row, owner))
        return claimLost(row->id);
    // A negative age is a clock set back: renew, or the claim would read as
    // fresh until the clock caught up.
    const qint64 age = heartbeatAge(row->record, now);
    const bool renew = age < 0 || age >= kHeartbeatMinSec;
    const QJsonObject reply{{QStringLiteral("ok"), true},
                            {QStringLiteral("id"), row->id},
                            {QStringLiteral("renewed"), renew}};
    if (!renew)
        return reply;
    row->record[QStringLiteral("heartbeat_at")] = stamp(now);
    return tx.save(row->itemPk, row->record, reply);
}

QJsonObject report(RoadmapStore &store, qint64 projectId, const QString &owner,
                   const QString &id, const QJsonObject &request) {
    QJsonObject refusal;
    const auto outcome = readReport(request, &refusal);
    if (!outcome)
        return refusal;
    Tx tx(store);
    if (!tx.open())
        return storeFailed(tx.error());
    auto row = find(store, projectId, id, &refusal);
    if (!row)
        return refusal;
    if (!heldBy(*row, owner))
        return claimLost(row->id);
    row->record[QStringLiteral("state")]  = kReported;
    row->record[QStringLiteral("report")] = *outcome;
    return tx.save(row->itemPk, row->record, {{QStringLiteral("ok"), true},
                                              {QStringLiteral("id"), row->id},
                                              {QStringLiteral("state"), kReported}});
}

QJsonObject release(RoadmapStore &store, qint64 projectId, const QString &owner,
                    const QString &id, const QString &reason, const QDateTime &now) {
    Tx tx(store);
    if (!tx.open())
        return storeFailed(tx.error());
    QJsonObject refusal;
    auto row = find(store, projectId, id, &refusal);
    if (!row)
        return refusal;
    if (!owner.isEmpty() && !heldBy(*row, owner))
        return claimLost(row->id);
    if (row->record.isEmpty())
        return notQueued(row->id, "is not in the queue");
    QJsonObject &rec = row->record;
    for (const char *key : {"owner", "heartbeat_at", "report"})
        rec.remove(QLatin1String(key));
    rec[QStringLiteral("state")]     = kQueued;
    rec[QStringLiteral("queued_at")] = stamp(now);
    if (!reason.isEmpty())
        rec[QStringLiteral("failure")] = reason;
    return tx.save(row->itemPk, rec, {{QStringLiteral("ok"), true},
                                      {QStringLiteral("id"), row->id},
                                      {QStringLiteral("state"), kQueued}});
}

QJsonObject remove(RoadmapStore &store, qint64 projectId, const QString &id) {
    Tx tx(store);
    if (!tx.open())
        return storeFailed(tx.error());
    QJsonObject refusal;
    const auto row = find(store, projectId, id, &refusal);
    if (!row)
        return refusal;
    if (row->record.isEmpty())
        return notQueued(row->id, "is not in the queue");
    if (text(row->record, "state") == kClaimed)
        return claimHeld(*row, QStringLiteral("%1 is claimed; release it first").arg(row->id));
    return tx.save(row->itemPk, {}, {{QStringLiteral("ok"), true},
                                     {QStringLiteral("id"), row->id},
                                     {QStringLiteral("removed"), true}});
}

QJsonObject requireQueued(const RoadmapStore &store, qint64 projectId, const QString &id,
                          QString *storedId) {
    QJsonObject refusal;
    const auto row = find(store, projectId, id, &refusal);
    if (!row)
        return refusal;
    if (isClosed(row->status))
        return itemClosed(*row);
    if (row->record.isEmpty())
        return notQueued(row->id, "is not in the queue");
    const QString state = text(row->record, "state");
    if (state == kReported)
        return notQueued(row->id, "is reported and waits for the orchestrator");
    if (state != kQueued)
        return notQueued(row->id, "is claimed by a worker");
    *storedId = row->id;
    return {};
}

QJsonObject list(RoadmapStore &store, qint64 projectId, const QString &id,
                 const QDateTime &now) {
    const auto summary = [&now](const Row &row) {
        QJsonObject o{{QStringLiteral("id"), row.id},
                      {QStringLiteral("headline"), row.headline},
                      {QStringLiteral("status"), row.status},
                      {QStringLiteral("state"), row.record.value(QLatin1String("state"))},
                      {QStringLiteral("attempts"), row.record.value(QLatin1String("attempts"))}};
        if (row.record.contains(QLatin1String("owner")))
            o[QStringLiteral("owner")] = row.record.value(QLatin1String("owner"));
        if (text(row.record, "state") == kClaimed) {
            const qint64 age = heartbeatAge(row.record, now);
            o[QStringLiteral("heartbeat_age_sec")] = age;
            o[QStringLiteral("stale")] = age > kStaleAfterSec;
        }
        const QJsonObject rep = row.record.value(QLatin1String("report")).toObject();
        if (!rep.isEmpty())
            o[QStringLiteral("outcome")] = rep.value(QLatin1String("outcome"));
        return o;
    };

    if (!id.isEmpty()) {
        QJsonObject refusal;
        const auto row = find(store, projectId, id, &refusal);
        if (!row)
            return refusal;
        if (row->record.isEmpty())
            return notQueued(row->id, "is not in the queue");
        QJsonObject reply = summary(*row);
        reply[QStringLiteral("ok")]     = true;
        reply[QStringLiteral("record")] = row->record;
        return reply;
    }

    QString err;
    auto rows = store.colonyRows(projectId, {}, &err);
    if (!rows)
        return storeFailed(err);
    std::sort(rows->begin(), rows->end(), queuedBefore);
    QJsonArray tasks;
    QJsonObject counts{{kQueued, 0}, {kClaimed, 0}, {kReported, 0}};
    for (const Row &row : std::as_const(*rows)) {
        tasks.append(summary(row));
        const QString state = text(row.record, "state");
        counts[state] = counts.value(state).toInt() + 1;
    }
    return {{QStringLiteral("ok"), true},
            {QStringLiteral("tasks"), tasks},
            {QStringLiteral("counts"), counts}};
}

}  // namespace ColonyQueue
