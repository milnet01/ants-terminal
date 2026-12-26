// ANTS-1708 — fingerprint-keyed false-positive ledger. See auditfpledger.h.

#include "auditfpledger.h"

#include "auditcachedir.h"
#include "secureio.h"
#include "configbackup.h"  // ConfigWriteLock — ANTS-1989
#include "pathvalidation.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>

#include <utility>

namespace ants {
namespace auditfp {

namespace {

QString ledgerPath(const QString &projectPath) {
    return AuditCacheDir::path(projectPath) + QStringLiteral("/learned-fp.jsonl");
}

// Drop a leading `<path>:<line>[:<col>]:` location prefix. The descriptive
// remainder is what stays stable across line shifts. Anchored at start; only
// the first such prefix is removed.
QString stripLocation(const QString &message) {
    static const QRegularExpression re(
        QStringLiteral(R"(^\s*\S+?:\d+(?::\d+)?:\s*)"));
    QString trimmed = message.trimmed();
    const QRegularExpressionMatch m = re.match(trimmed);
    if (m.hasMatch()) return trimmed.mid(m.capturedLength()).trimmed();
    return trimmed;
}

QString hash16(const QString &text) {
    return QString::fromLatin1(
        QCryptographicHash::hash(text.toUtf8(), QCryptographicHash::Sha256)
            .toHex()
            .left(16));
}

// The places a dismissal covers once `added` joins it. `held` empty covers
// every place already. `added` empty names none, so it changes nothing: a
// repeat whose code is not known must not make the dismissal permanent.
QStringList mergedContexts(const QStringList &held, const QStringList &added) {
    if (held.isEmpty()) return {};
    QStringList out = held;
    for (const QString &c : added)
        if (!out.contains(c)) out.append(c);
    return out;
}

}  // namespace

bool Entry::isValid() const {
    static const QRegularExpression hex(QStringLiteral("^[0-9a-f]{16}$"));
    return hex.match(fingerprint).hasMatch();
}

QString computeFingerprint(const QString &file,
                           const QString &checkId,
                           const QString &message) {
    // ANTS-4452 — multi-arg .arg() substitutes in ONE pass, so a literal
    // "%2"/"%3" inside `file` is never re-read as a placeholder. The
    // chained single-arg form is the one that would be, which is the
    // opposite of what this comment used to say. Mirrors computeDedup.
    return hash16(QString(QStringLiteral("%1|%2|%3"))
                      .arg(file, checkId, stripLocation(message)));
}

QList<Entry> loadEntries(const QString &projectPath) {
    QList<Entry> out;
    const QString path = ledgerPath(projectPath);
    QFileInfo fi(path);
    if (!fi.exists() || !fi.isFile()) return out;

    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return out;
    const QByteArray bytes = f.readAll();
    f.close();

    QHash<QString, qsizetype> positions;
    const QList<QByteArray> lines = bytes.split('\n');
    for (const QByteArray &rawLine : lines) {
        const QByteArray line = rawLine.trimmed();
        if (line.isEmpty() || line.startsWith('#')) continue;

        const QJsonDocument doc = QJsonDocument::fromJson(line);
        if (!doc.isObject()) continue;
        const QJsonObject o = doc.object();

        Entry e;
        e.fingerprint = o.value(QStringLiteral("fingerprint")).toString();
        e.rule        = o.value(QStringLiteral("rule")).toString();
        e.reason      = o.value(QStringLiteral("reason")).toString();
        e.timestamp   = o.value(QStringLiteral("timestamp")).toString();
        const QJsonArray contexts = o.value(QStringLiteral("contexts")).toArray();
        for (const QJsonValue &c : contexts) e.contexts.append(c.toString());
        if (!e.isValid()) continue;

        const auto seen = positions.constFind(e.fingerprint);
        if (o.value(QStringLiteral("revoked")).toBool()) {
            // Blanked, then swept below: removing here would shift the
            // positions of every later entry.
            if (seen != positions.constEnd()) {
                out[*seen].fingerprint.clear();
                positions.erase(seen);
            }
            continue;
        }
        if (seen != positions.constEnd()) {
            out[*seen] = e;
        } else {
            positions.insert(e.fingerprint, out.size());
            out.append(e);
        }
    }
    out.removeIf([](const Entry &e) { return e.fingerprint.isEmpty(); });
    return out;
}

Ledger Ledger::load(const QString &projectPath) {
    Ledger ledger(projectPath);
    const QList<Entry> entries = loadEntries(projectPath);
    for (const Entry &e : entries) ledger.add(e.fingerprint, e.contexts);
    return ledger;
}

void Ledger::add(const QString &fingerprint, const QStringList &contexts) {
    const auto held = m_contexts.find(fingerprint);
    if (held == m_contexts.end())
        m_contexts.insert(fingerprint, contexts);
    else
        *held = mergedContexts(*held, contexts);
}

bool Ledger::hides(const QString &file, const QString &checkId,
                   const QString &message, const QString &context) const {
    if (m_contexts.isEmpty()) return false;   // no hash per finding
    const auto held =
        m_contexts.constFind(computeFingerprint(file, checkId, message));
    if (held == m_contexts.constEnd()) return false;
    return held->isEmpty() || held->contains(context);
}

QString Ledger::contextAt(const QString &file, int line) const {
    if (m_root.isEmpty() || file.isEmpty() || line <= 0) return {};
    const QString path = QDir(m_root).absoluteFilePath(file);
    QFile inside;   // a tool may name a file outside the project
    if (!PathValidation::openInsideProject(inside, m_root, path)) return {};
    const QStringList lines = m_files.lines(path);
    if (line > lines.size()) return {};
    QStringList shown;
    for (qsizetype i = line - 2; i <= line; ++i)
        shown.append(lines.value(i).trimmed());
    const QString code = shown.join(QLatin1Char('\n'));
    // Blank lines, or a file past AuditLineCache's size limit, tell nothing.
    if (code.trimmed().isEmpty()) return {};
    return hash16(code);
}

namespace {

// ANTS-5603 — decide each request against `stored`, updating it as it goes so
// a repeat inside the batch behaves as it would across calls. Returns the rows
// to append, as one buffer.
QByteArray planRecords(QList<Entry> stored, const QList<RecordRequest> &requests,
                       QList<RecordResult> *results) {
    QHash<QString, qsizetype> positions;
    for (qsizetype i = 0; i < stored.size(); ++i)
        positions.insert(stored.at(i).fingerprint, i);

    QByteArray rows;
    for (const RecordRequest &request : requests) {
        Entry e = request.entry;
        if (e.timestamp.isEmpty())
            e.timestamp = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);

        RecordResult result;
        const auto at = positions.constFind(e.fingerprint);
        if (request.revoke) {
            if (at == positions.constEnd()) {
                result.outcome = RecordOutcome::NotRecorded;
                result.entry = e;
                results->append(result);
                continue;
            }
            e.rule = stored.at(*at).rule;
            result.outcome = RecordOutcome::Revoked;
            positions.erase(at);
        } else if (at != positions.constEnd()) {
            const Entry &held = stored.at(*at);
            const bool newReason = request.replaceReason
                && !e.reason.isEmpty() && held.reason != e.reason;
            const QStringList contexts = mergedContexts(held.contexts, e.contexts);
            if (!newReason && contexts == held.contexts) {
                result.outcome = RecordOutcome::AlreadyRecorded;
                result.entry = held;
                results->append(result);
                continue;
            }
            // The finding keeps the rule it was recorded under: a fingerprint
            // alone does not prove a new one.
            e.rule = held.rule;
            e.contexts = contexts;
            if (!newReason && !held.reason.isEmpty()) e.reason = held.reason;
            result.outcome = newReason ? RecordOutcome::ReasonReplaced
                                       : RecordOutcome::Recorded;
            stored[*at] = e;
        } else {
            result.outcome = RecordOutcome::Recorded;
            positions.insert(e.fingerprint, stored.size());
            stored.append(e);
        }
        result.entry = e;
        results->append(result);

        QJsonObject o;
        o[QStringLiteral("fingerprint")] = e.fingerprint;
        o[QStringLiteral("rule")]        = e.rule;
        o[QStringLiteral("reason")]      = e.reason;
        o[QStringLiteral("timestamp")]   = e.timestamp;
        if (!e.contexts.isEmpty())
            o[QStringLiteral("contexts")] = QJsonArray::fromStringList(e.contexts);
        if (request.revoke) o[QStringLiteral("revoked")] = true;
        // ANTS-1824 — one write() for record + newline. The file is opened
        // O_APPEND, so a single write lands atomically at EOF; the pre-fix
        // two-call form let a concurrent CC session's append interleave
        // between the JSON and its terminating '\n', corrupting the JSONL.
        rows += QJsonDocument(o).toJson(QJsonDocument::Compact) + '\n';
    }
    return rows;
}

}  // namespace

bool appendEntry(const QString &projectPath, Entry e) {
    return recordEntries(projectPath, {RecordRequest{std::move(e)}}).has_value();
}

std::optional<QList<RecordResult>> recordEntries(
    const QString &projectPath, const QList<RecordRequest> &requests,
    bool dryRun) {
    if (projectPath.isEmpty()) return std::nullopt;
    for (const RecordRequest &r : requests)
        if (!r.entry.isValid()) return std::nullopt;

    QList<RecordResult> results;
    if (dryRun) {
        planRecords(loadEntries(projectPath), requests, &results);
        return results;
    }

    const QString dir = AuditCacheDir::path(projectPath);
    if (!ensurePrivateDir(dir)) return std::nullopt;  // ANTS-1988 — 0700 cache dir
    const QString path = ledgerPath(projectPath);

    // ANTS-1989 — hold the lock across the dedup-check AND the append, so a
    // concurrent CC session can't pass the same dedup gate before we append and
    // end up writing a duplicate row. The lock spans the read-modify-write that
    // the dedup makes implicit.
    ConfigWriteLock lock(path);

    // Dedup against what's already on disk — a learned FP only needs one row.
    const QByteArray rows =
        planRecords(loadEntries(projectPath), requests, &results);
    if (rows.isEmpty()) return results;

    QFile f(path);
    const bool fresh = !QFileInfo::exists(path) || QFileInfo(path).size() == 0;
    if (!f.open(QIODevice::WriteOnly | QIODevice::Append)) return std::nullopt;
    if (fresh) {
        // Unlike the auto-fix log (ANTS-5151), a ledger that cannot be
        // made private is still written: it holds fingerprints, rule ids
        // and reasons, no source text.
        if (!setOwnerOnlyPerms(f))
            warnNotOwnerOnly(path, "audit false-positive ledger");
        f.write("# ants-audit learned false positives (JSONL, ANTS-1708). "
                "Keyed by line-independent content fingerprint.\n");
    }

    const bool wrote = f.write(rows) == rows.size();
    f.close();
    if (!wrote) return std::nullopt;
    return results;
}

}  // namespace auditfp
}  // namespace ants
