// ANTS-1284 — implementation. See header and docs/specs/ANTS-1284-token-usage-mcp-telemetry-tool.md.

#include "tokenusageengine.h"

#include "mcpprojection.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMutex>
#include <QRegularExpression>
#include <QSet>
#include <QStandardPaths>
#include <QStringList>
#include <QTimeZone>

#include <cerrno>
#include <fcntl.h>
#include <signal.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <limits>

namespace TokenUsageEngine {

namespace {

// Per-tool baselines (bytes/call) — the estimated cost of doing the
// same work via Bash + Read instead of the MCP tool. See spec § 2.4
// for the anchors behind each number. Adding an entry here is a
// one-line change that flows directly through estTokensSaved math.
const QHash<QString, qint64> &baselineTable() {
    static const QHash<QString, qint64> kBaselines = {
        {QStringLiteral("roadmap_query"),  594000},   // ROADMAP.md size
        {QStringLiteral("verify_changes"),   8192},   // skill 4.1 KiB + ~4 KiB bash overhead
        // ANTS-3361 — the read/search verbs each REPLACE a full-file Read
        // or a grep, so they carry a real saving the meter previously
        // credited at ~0 (no baseline → estTokensSaved 0). Unlike
        // roadmap_query's exact file size, these are DELIBERATELY
        // CONSERVATIVE per-call estimates of the naive alternative's cost
        // (a modest source file / grep output) — a rough order-of-magnitude
        // model, matching the metric's existing precision. Under-shooting is
        // intentional: the estTokensSaved floor-at-0 (see buildReport)
        // means a call whose own output exceeds the baseline credits 0
        // rather than over-claiming, so we bias low and never inflate the
        // "tokens saved" headline. A precise per-call baseline (file size
        // threaded from each verb) is the larger cross-verb estimation task
        // tracked separately; these constants are the proportionate fix.
        {QStringLiteral("file_outline"),     8192},   // vs a full-file Read
        {QStringLiteral("read_region"),      8192},   // vs Read-ing the file to slice it
        {QStringLiteral("read_regions"),    12288},   // multiple slices / files
        {QStringLiteral("workspace_search"), 4096},   // vs grep -r output
        {QStringLiteral("codebase_index"),  12288},   // vs a project-wide grep/find
        {QStringLiteral("find_definition"),  4096},   // vs multi-grep for a def
        {QStringLiteral("find_sources"),     4096},   // vs multi-grep for callers
        {QStringLiteral("find_caller"),      4096},   // vs multi-grep for callers
        {QStringLiteral("build_status"),     3072},   // vs reading build-log tail
    };
    return kBaselines;
}

}  // namespace

Tracker::Tracker() {
    m_sinceUnixMs = QDateTime::currentMSecsSinceEpoch();
}

void Tracker::recordCall(const QString &toolName,
                         qint64         bytesIn,
                         qint64         bytesOut,
                         qint64         wrapBytes,
                         qint64         durationUs,
                         bool           success) {
    auto &c = m_counters[toolName];
    // ANTS-1432 — failed-call branch is mutually exclusive with the
    // success accumulator. We deliberately do NOT update nCalls /
    // durations / wrapBytes on failure: those are "what did this
    // tool cost when it worked" metrics; mixing failure bytes into
    // estTokensSaved arithmetic would muddy the saved figure.
    if (!success) {
        c.failedCalls    += 1;
        c.failedBytesIn  += bytesIn;
        c.failedBytesOut += bytesOut;
        return;
    }
    // ANTS-1355 INV-4: sentinel handling for min/max — overwrite
    // unconditionally on the first record, then min/max thereafter.
    if (c.nCalls == 0) {
        c.durationUsMin = durationUs;
        c.durationUsMax = durationUs;
    } else {
        if (durationUs < c.durationUsMin) c.durationUsMin = durationUs;
        if (durationUs > c.durationUsMax) c.durationUsMax = durationUs;
    }
    c.nCalls        += 1;
    c.bytesIn       += bytesIn;
    c.bytesOut      += bytesOut;
    c.wrapBytes     += wrapBytes;
    c.durationUsSum += durationUs;
}

void Tracker::reset() {
    m_counters.clear();
    m_sinceUnixMs = m_clock ? m_clock() : QDateTime::currentMSecsSinceEpoch();
}

qint64 Tracker::baselineFor(const QString &toolName) {
    const auto &t = baselineTable();
    auto it = t.find(toolName);
    return it == t.end() ? 0 : it.value();
}

Snapshot Tracker::buildReport(bool includeZero) const {
    Snapshot snap;
    snap.sinceUnixMs = m_sinceUnixMs;
    snap.toolsCalled = m_counters.size();

    QList<ToolReport> all;
    all.reserve(m_counters.size());
    for (auto it = m_counters.cbegin(); it != m_counters.cend(); ++it) {
        ToolReport r;
        r.tool          = it.key();
        r.nCalls        = it.value().nCalls;
        r.bytesIn       = it.value().bytesIn;
        r.bytesOut      = it.value().bytesOut;
        // ANTS-1355 v2 fields.
        r.wrapBytes     = it.value().wrapBytes;
        r.durationUsMin = it.value().durationUsMin;
        r.durationUsMax = it.value().durationUsMax;
        r.durationUsMean = (it.value().nCalls > 0)
            ? (it.value().durationUsSum / it.value().nCalls)
            : 0;
        // ANTS-1432 v3 fields.
        r.failedCalls    = it.value().failedCalls;
        r.failedBytesIn  = it.value().failedBytesIn;
        r.failedBytesOut = it.value().failedBytesOut;

        const qint64 baseline = baselineFor(r.tool);
        // Per-call baseline × n_calls is the modelled "would-have-spent"
        // cost; subtract observed wire bytes for the same period; floor
        // at 0 per INV-4 (negative would mean response exceeded model).
        const qint64 totalBaseline = baseline * r.nCalls;
        const qint64 totalActual   = r.bytesIn + r.bytesOut;
        const qint64 savedBytes    = std::max<qint64>(0, totalBaseline - totalActual);
        r.estTokensSaved = savedBytes / kCharsPerToken;

        snap.totalSaved        += r.estTokensSaved;
        snap.totalWrapBytes    += r.wrapBytes;     // ANTS-1355 — across ALL tools
        // ANTS-1432 — sum across ALL tools (even ones filtered out
        // of calls[] by include_zero) so the envelope summary stays
        // truthful regardless of the include_zero filter.
        snap.totalFailedBytes  += r.failedBytesIn + r.failedBytesOut;
        all.append(r);
    }

    // Sort by estTokensSaved desc, tiebreak by tool name asc — stable
    // ordering matters for the consumer (deterministic for tests, and
    // for diffing successive reports).
    std::sort(all.begin(), all.end(),
              [](const ToolReport &a, const ToolReport &b) {
        if (a.estTokensSaved != b.estTokensSaved) {
            return a.estTokensSaved > b.estTokensSaved;
        }
        return a.tool < b.tool;
    });

    if (includeZero) {
        snap.calls = std::move(all);
    } else {
        snap.calls.reserve(all.size());
        for (auto &r : all) {
            // ANTS-1432 — also retain tools with only failed calls
            // (estTokensSaved == 0 but failedCalls > 0). Surfacing
            // failure-only tools is the whole point of the metric.
            if (r.estTokensSaved > 0 || r.failedCalls > 0) {
                snap.calls.append(std::move(r));
            }
        }
    }
    return snap;
}

qint64 Tracker::totalSaved() const {
    // ANTS-5104 — buildReport(false).totalSaved without the per-tool list or
    // the sort: the same floor-at-0 arithmetic, summed.
    return totalSavedOf(m_counters);
}

qint64 totalSavedOf(const QHash<QString, ToolCounter> &counters) {
    qint64 total = 0;
    for (auto it = counters.cbegin(); it != counters.cend(); ++it) {
        const qint64 saved = Tracker::baselineFor(it.key()) * it.value().nCalls
                             - (it.value().bytesIn + it.value().bytesOut);
        if (saved > 0) total += saved / kCharsPerToken;
    }
    return total;
}

// ---- ANTS-3572 pure persistence helpers ---------------------------------

QJsonObject foldMonthlyBucket(QJsonObject monthly, const QString &monthKey,
                              qint64 add, int keepMonths) {
    // Values are stored as JSON numbers (double), exact-integer to 2^53 —
    // far beyond any real token total (INV-9).
    const qint64 prev = static_cast<qint64>(monthly.value(monthKey).toDouble(0));
    monthly[monthKey] = static_cast<double>(prev + add);

    // Retain only the keepMonths lexicographically-greatest keys. QJsonObject
    // keys() is ascending, so the oldest are at the front (INV-4).
    if (keepMonths > 0 && monthly.size() > keepMonths) {
        const QStringList keys = monthly.keys();  // ascending
        const int drop = monthly.size() - keepMonths;
        for (int i = 0; i < drop; ++i) monthly.remove(keys.at(i));
    }
    return monthly;
}

// ANTS-3579 — see header. Folds one root; does NOT evict (pruneProjectBuckets does).
QJsonObject foldProjectBucket(QJsonObject byProject, const QString &root,
                              qint64 addTokens, const QString &monthKey,
                              const QString &nowIso, int keepMonths) {
    QJsonObject bucket = byProject.value(root).toObject();
    const qint64 prevLife = static_cast<qint64>(
        bucket.value(QStringLiteral("lifetime")).toDouble(0));
    bucket[QStringLiteral("lifetime")] =
        static_cast<double>(prevLife + addTokens);
    bucket[QStringLiteral("monthly")] = foldMonthlyBucket(
        bucket.value(QStringLiteral("monthly")).toObject(), monthKey, addTokens,
        keepMonths);
    if (bucket.value(QStringLiteral("since")).toString().isEmpty())
        bucket[QStringLiteral("since")] = nowIso.left(10);  // date portion
    bucket[QStringLiteral("updated")] = nowIso;
    byProject[root] = bucket;
    return byProject;
}

// ANTS-3579 — evict to keepProjects roots, oldest `updated` first; ties broken by
// root string (larger evicted first) so the result is a pure function of the map.
QJsonObject pruneProjectBuckets(QJsonObject byProject, int keepProjects) {
    if (keepProjects <= 0 || byProject.size() <= keepProjects) return byProject;
    QStringList roots = byProject.keys();
    std::sort(roots.begin(), roots.end(),
              [&](const QString &a, const QString &b) {
                  const QString ua = byProject.value(a).toObject()
                                         .value(QStringLiteral("updated")).toString();
                  const QString ub = byProject.value(b).toObject()
                                         .value(QStringLiteral("updated")).toString();
                  if (ua != ub) return ua < ub;  // oldest updated evicted first
                  return a > b;                  // tie: larger root evicted first
              });
    const int drop = byProject.size() - keepProjects;
    for (int i = 0; i < drop; ++i) byProject.remove(roots.at(i));
    return byProject;
}

qint64 sumYear(const QJsonObject &monthly, const QString &yearPrefix) {
    qint64 sum = 0;
    for (auto it = monthly.begin(); it != monthly.end(); ++it) {
        if (it.key().startsWith(yearPrefix))
            sum += static_cast<qint64>(it.value().toDouble(0));
    }
    return sum;
}

QString humanizeCount(qint64 n) {
    if (n < 1000) return QString::number(n);
    double v;
    QLatin1Char suffix('K');
    if (n < 1000000) {
        v = n / 1000.0;
    } else if (n < 1000000000) {
        v = n / 1000000.0;
        suffix = QLatin1Char('M');
    } else {
        v = n / 1000000000.0;
        suffix = QLatin1Char('B');
    }
    QString s = QString::number(v, 'f', 1);
    // ANTS-5104 — a value that rounds up to 1000 belongs to the next unit:
    // 999,950 reads "1M", not "1000K".
    if (s == QLatin1String("1000.0") && suffix != QLatin1Char('B')) {
        s = QStringLiteral("1.0");
        suffix = QLatin1Char(suffix == QLatin1Char('K') ? 'M' : 'B');
    }
    if (s.endsWith(QLatin1String(".0"))) s.chop(2);  // "1.0K" → "1K"
    return s + suffix;
}

// ---- ANTS-5311 — ants-mcpd usage snapshots --------------------------------

namespace {

constexpr qint64 kMaxSnapshotBytes = qint64{256} * 1024;   // § 2.6
constexpr qint64 kLoneLockAgeSecs  = 60;           // § 2.5
constexpr int    kSnapshotFormat   = 1;

// The snapshot format: n_calls (an int) and then each qint64 counter, keyed
// beside the field it names so the two cannot drift.
constexpr const char *kNCallsKey = "n_calls";
struct CounterKey { const char *key; qint64 ToolCounter::*field; };
constexpr CounterKey kCounterKeys[] = {
    {"bytes_in",         &ToolCounter::bytesIn},
    {"bytes_out",        &ToolCounter::bytesOut},
    {"wrap_bytes",       &ToolCounter::wrapBytes},
    {"duration_us_min",  &ToolCounter::durationUsMin},
    {"duration_us_max",  &ToolCounter::durationUsMax},
    {"duration_us_sum",  &ToolCounter::durationUsSum},
    {"failed_calls",     &ToolCounter::failedCalls},
    {"failed_bytes_in",  &ToolCounter::failedBytesIn},
    {"failed_bytes_out", &ToolCounter::failedBytesOut}};

// One snapshot's own figures (§ 2.3): derived from that file alone.
void addSnapshotTo(PeerUsage &u, const QString &stem,
                   const QHash<QString, ToolCounter> &tools,
                   const QHash<QString, qint64> &bytesByRoot) {
    u.savedTokens += totalSavedOf(tools);
    for (auto it = bytesByRoot.cbegin(); it != bytesByRoot.cend(); ++it)
        u.savedTokensByProject[it.key()] += it.value() / kCharsPerToken;
    for (const ToolCounter &c : tools) {
        u.calls += c.nCalls;
        u.failedCalls += c.failedCalls;
    }
    ++u.sessions;
    u.stems.append(stem);
}

// § 2.6 — read one file as untrusted input. Empty `why` on success.
bool readSnapshotFile(const QString &path, QHash<QString, ToolCounter> *tools,
                      QHash<QString, qint64> *bytesByRoot, QString *why) {
    // ANTS-6457 — the checks run on the open descriptor, so nothing can be
    // swapped in between them and the read. O_NONBLOCK keeps a FIFO from
    // hanging the open.
    const int fd = ::open(QFile::encodeName(path).constData(),
                          O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        *why = errno == ELOOP ? QStringLiteral("a symlink") : QStringLiteral("unreadable");
        return false;
    }
    const auto refuse = [&](const QString &reason) {
        ::close(fd);
        *why = reason;
        return false;
    };
    struct stat st{};
    if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode))
        return refuse(QStringLiteral("not a regular file"));
    if (st.st_size > kMaxSnapshotBytes)
        return refuse(QStringLiteral("over %1 KiB").arg(kMaxSnapshotBytes / 1024));
    QFile f;
    if (!f.open(fd, QIODevice::ReadOnly, QFileDevice::AutoCloseHandle))
        return refuse(QStringLiteral("unreadable"));
    QJsonParseError pe;
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isObject()) {
        *why = QStringLiteral("not a JSON object");
        return false;
    }
    return snapshotFromJson(doc.object(), tools, bytesByRoot, why);
}

// Non-blocking exclusive lock on `path`, never creating it. The fd, or -1 when
// the lock is held elsewhere or the file is gone.
int tryLock(const QString &path) {
    const QByteArray p = QFile::encodeName(path);
    const int fd = ::open(p.constData(), O_RDWR | O_CLOEXEC);
    if (fd < 0) return -1;
    if (::flock(fd, LOCK_EX | LOCK_NB) != 0) { ::close(fd); return -1; }
    return fd;
}

// The suffix this process gives a dead peer's snapshot while it folds it.
QString claimedSuffix() {
    return QStringLiteral(".claimed-%1").arg(QCoreApplication::applicationPid());
}

// ANTS-7945 — paths of this process's renamed claims that returnClaimed gave
// back. Only these may be adopted by its own next claim: a claim another
// reader here still holds is not in the set (INV-10).
QMutex g_returnedMutex;
QSet<QString> g_returnedClaims;

bool isReturnedClaim(const QString &path) {
    const QMutexLocker lock(&g_returnedMutex);
    return g_returnedClaims.contains(path);
}

bool takeReturnedClaim(const QString &path) {
    const QMutexLocker lock(&g_returnedMutex);
    return g_returnedClaims.remove(path);
}

void markClaimReturned(const QString &path) {
    const QMutexLocker lock(&g_returnedMutex);
    g_returnedClaims.insert(path);
}

}  // namespace

bool pidIsGone(qint64 pid) {
    return pid > 0 && pid <= std::numeric_limits<pid_t>::max()
           && ::kill(static_cast<pid_t>(pid), 0) != 0 && errno == ESRCH;
}

QString peerSnapshotDir() {
    return QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation)
           + QStringLiteral("/ants-terminal/mcpd-usage");
}

QString rawTallyPath() {
    // The hook writes under $HOME/.cache literally (hooks/_common.sh
    // ants_grep_nudge_dir), not under XDG_CACHE_HOME.
    return QDir::homePath() + QStringLiteral("/.cache/ants-terminal/grep-nudge/count.jsonl");
}

QJsonObject rawSideFromTally(const QString &path, qint64 claudePid,
                             qint64 sinceUnixMs) {
    // The rows' ts has whole seconds, so a row in the session's first second
    // counts.
    const qint64 sinceSec = sinceUnixMs / 1000;
    int searches = 0, reads = 0, nudged = 0, bypassed = 0;
    QJsonObject byTool;
    QFile f(path);
    if (f.open(QIODevice::ReadOnly | QIODevice::Text)) {
        while (!f.atEnd()) {
            const QJsonObject row = QJsonDocument::fromJson(f.readLine()).object();
            if (row.value(QStringLiteral("ppid")).toInteger(-1) != claudePid) continue;
            const QDateTime ts = QDateTime::fromString(
                row.value(QStringLiteral("ts")).toString(), Qt::ISODate);
            if (!ts.isValid() || ts.toSecsSinceEpoch() < sinceSec) continue;
            const QString kind = row.value(QStringLiteral("kind")).toString();
            if (kind == QLatin1String("search")) ++searches;
            else if (kind == QLatin1String("read")) ++reads;
            else continue;
            if (row.value(QStringLiteral("warned")).toBool()) ++nudged;
            if (row.value(QStringLiteral("bypassed")).toBool()) ++bypassed;
            const QString tool = row.value(QStringLiteral("tool")).toString();
            byTool[tool] = byTool.value(tool).toInt() + 1;
        }
    }
    return QJsonObject{{QStringLiteral("searches"), searches},
                       {QStringLiteral("reads"), reads},
                       {QStringLiteral("nudged"), nudged},
                       {QStringLiteral("bypassed"), bypassed},
                       {QStringLiteral("by_tool"), byTool}};
}

QString cleanClientTag(const QString &raw) {
    // By code point, so a character outside the BMP is neither taken for two
    // non-printing halves nor cut in half by the cap.
    QList<uint> kept;
    for (const uint cp : raw.toUcs4()) {
        if (QChar::isPrint(cp) && QChar::category(cp) != QChar::Separator_Line
            && QChar::category(cp) != QChar::Separator_Paragraph)
            kept.append(cp);
    }
    const QString s = QString::fromUcs4(reinterpret_cast<const char32_t *>(kept.constData()),
                                        kept.size()).trimmed();
    const QList<uint> points = s.toUcs4().mid(0, kMaxClientTagChars);
    return QString::fromUcs4(reinterpret_cast<const char32_t *>(points.constData()),
                             points.size());
}

QJsonObject snapshotToJson(const QHash<QString, ToolCounter> &tools,
                           const QHash<QString, qint64> &savedBytesByProject,
                           qint64 pid, qint64 startedMs, qint64 updatedMs,
                           qint64 parentPid, const QString &clientTag) {
    QJsonObject t;
    for (auto it = tools.cbegin(); it != tools.cend(); ++it) {
        const ToolCounter &c = it.value();
        QJsonObject o;
        o[QLatin1String(kNCallsKey)] = c.nCalls;
        for (const CounterKey &k : kCounterKeys)
            o[QLatin1String(k.key)] = double(c.*k.field);
        t[it.key()] = o;
    }
    QJsonObject roots;
    for (auto it = savedBytesByProject.cbegin(); it != savedBytesByProject.cend(); ++it)
        roots[it.key()] = double(it.value());
    QJsonObject out;
    out[QStringLiteral("format")]                 = kSnapshotFormat;
    out[QStringLiteral("pid")]                    = double(pid);
    out[QStringLiteral("started_unix_ms")]        = double(startedMs);
    out[QStringLiteral("updated_unix_ms")]        = double(updatedMs);
    out[QStringLiteral("tools")]                  = t;
    out[QStringLiteral("saved_bytes_by_project")] = roots;
    // ANTS-7802 — for outside readers (docs/mcpd-usage-snapshot.md). Added
    // keys, so the format number stays; snapshotFromJson ignores them.
    out[QStringLiteral("est_tokens_saved")] = double(totalSavedOf(tools));
    if (parentPid > 0)
        out[QStringLiteral("parent_pid")] = double(parentPid);
    if (const QString tag = cleanClientTag(clientTag); !tag.isEmpty())
        out[QStringLiteral("client_tag")] = tag;
    return out;
}

// A petabyte, or a millennium in microseconds is past it too: no real count
// comes near, and thousands of these still add up inside a qint64.
constexpr qint64 kMaxSnapshotCounter = 1'000'000'000'000'000;

bool snapshotFromJson(const QJsonObject &o, QHash<QString, ToolCounter> *tools,
                      QHash<QString, qint64> *savedBytesByProject, QString *why) {
    tools->clear();
    savedBytesByProject->clear();
    if (o.value(QStringLiteral("format")).toInt(-1) != kSnapshotFormat) {
        *why = QStringLiteral("format is not %1").arg(kSnapshotFormat);
        return false;
    }
    const QJsonObject t = o.value(QStringLiteral("tools")).toObject();
    const QJsonObject roots = o.value(QStringLiteral("saved_bytes_by_project")).toObject();
    if (t.size() > kMaxPeerTools) {
        *why = QStringLiteral("more than %1 tools").arg(kMaxPeerTools);
        return false;
    }
    if (roots.size() > kMaxPeerProjects) {
        *why = QStringLiteral("more than %1 projects").arg(kMaxPeerProjects);
        return false;
    }
    for (auto it = t.constBegin(); it != t.constEnd(); ++it) {
        const QJsonObject c = it.value().toObject();
        ToolCounter tc;
        const qint64 n = c.value(QLatin1String(kNCallsKey)).toInteger();
        if (n < 0 || n > std::numeric_limits<int>::max()) {   // ANTS-6288
            *why = QStringLiteral("n_calls out of range for %1").arg(it.key());
            return false;
        }
        tc.nCalls = int(n);
        for (const CounterKey &k : kCounterKeys) {
            qint64 v = c.value(QLatin1String(k.key)).toInteger();
            // ANTS-6378 — builds before the fix could record a negative
            // wrap_bytes. It reads as 0 so the file's other counts survive;
            // any other negative counter still marks the file corrupt.
            if (v < 0 && k.field == &ToolCounter::wrapBytes)
                v = 0;
            if (v < 0 || v > kMaxSnapshotCounter) {
                *why = QStringLiteral("%1 %2 for %3")
                           .arg(v < 0 ? QStringLiteral("negative") : QStringLiteral("too large a"),
                                QLatin1String(k.key), it.key());
                return false;
            }
            tc.*k.field = v;
        }
        tools->insert(it.key(), tc);
    }
    for (auto it = roots.constBegin(); it != roots.constEnd(); ++it) {
        const qint64 v = it.value().toInteger();
        if (v < 0 || v > kMaxSnapshotCounter) {
            *why = QStringLiteral("bytes out of range for %1").arg(it.key());
            return false;
        }
        savedBytesByProject->insert(it.key(), v);
    }
    why->clear();
    return true;
}

void addCounters(QHash<QString, ToolCounter> &into,
                 const QHash<QString, ToolCounter> &from) {
    for (auto it = from.cbegin(); it != from.cend(); ++it) {
        ToolCounter &a = into[it.key()];
        const ToolCounter &b = it.value();
        if (b.nCalls > 0) {
            a.durationUsMin = a.nCalls > 0 ? std::min(a.durationUsMin, b.durationUsMin)
                                           : b.durationUsMin;
            a.durationUsMax = std::max(a.durationUsMax, b.durationUsMax);
        }
        a.nCalls         += b.nCalls;
        a.bytesIn        += b.bytesIn;
        a.bytesOut       += b.bytesOut;
        a.wrapBytes      += b.wrapBytes;
        a.durationUsSum  += b.durationUsSum;
        a.failedCalls    += b.failedCalls;
        a.failedBytesIn  += b.failedBytesIn;
        a.failedBytesOut += b.failedBytesOut;
    }
}

PeerUsage readPeerSnapshots(const QString &dir, bool claimDead,
                            PeerUsage *dead, QList<int> *heldLocks) {
    static const QRegularExpression rxJson(QStringLiteral("^([0-9]+-[0-9]+)\\.json$"));
    static const QRegularExpression rxLock(QStringLiteral("^([0-9]+-[0-9]+)\\.lock$"));
    static const QRegularExpression rxClaimed(
        QStringLiteral("^([0-9]+-[0-9]+)\\.claimed-([0-9]+)$"));
    PeerUsage all;
    const QDir d(dir);
    const QStringList names = d.entryList(QDir::Files | QDir::System | QDir::Hidden,
                                          QDir::Name);
    const QSet<QString> present(names.cbegin(), names.cend());
    const QString suffix = claimedSuffix();

    for (const QString &name : names) {
        // A lone lock (§ 2.5): a writer between its lock and its first write,
        // or one that died there. Only an old one whose lock is free is removed.
        if (const auto lm = rxLock.match(name); lm.hasMatch()) {
            if (!claimDead || present.contains(lm.captured(1) + QStringLiteral(".json")))
                continue;
            const QString path = d.filePath(name);
            if (QFileInfo(path).lastModified().secsTo(QDateTime::currentDateTime())
                    <= kLoneLockAgeSecs)
                continue;
            if (const int fd = tryLock(path); fd >= 0) {
                QFile::remove(path);
                ::close(fd);
            }
            continue;
        }
        // ANTS-6638 — a claim left by a reader that died between its rename
        // and releaseClaimed. Renamed to this reader's suffix, so one reader
        // adopts it; a crash after the save folds it again, as § 5 accepts.
        if (const auto cm = rxClaimed.match(name); cm.hasMatch()) {
            const qint64 pid = cm.captured(2).toLongLong();
            const bool own = pid == QCoreApplication::applicationPid();
            const QString stem = cm.captured(1);
            if (!claimDead || !dead || !heldLocks) {
                // A read that claims nothing still counts what this process
                // gave back: no total holds it yet.
                const QString path = d.filePath(name);
                QHash<QString, ToolCounter> tools;
                QHash<QString, qint64> bytes;
                QString why;
                if (own && isReturnedClaim(path) && readSnapshotFile(path, &tools, &bytes, &why))
                    addSnapshotTo(all, stem, tools, bytes);
                continue;
            }
            const QString orphan = d.filePath(name);   // == claimed when own
            const QString claimed = d.filePath(stem + suffix);
            if (own) {
                // ANTS-7945 — this process's own claim, only once
                // returnClaimed gave it back; taking it unmarks it (INV-10).
                if (!takeReturnedClaim(claimed)) continue;
            } else if (!pidIsGone(pid) || !QFile::rename(orphan, claimed)) {
                continue;   // its reader lives, or another reader adopted it
            }
            QHash<QString, ToolCounter> tools;
            QHash<QString, qint64> bytes;
            QString why;
            if (!readSnapshotFile(claimed, &tools, &bytes, &why)) {
                // Leave it as found: an orphan keeps its name, and an own
                // claim stays returned while its file is there.
                if (!own) QFile::rename(claimed, orphan);
                else if (QFileInfo::exists(claimed)) markClaimReturned(claimed);
                all.skipped.append(name + QStringLiteral(": ") + why);  // ANTS-7287
                continue;
            }
            addSnapshotTo(all, stem, tools, bytes);
            addSnapshotTo(*dead, stem, tools, bytes);
            continue;
        }
        const auto jm = rxJson.match(name);
        if (!jm.hasMatch()) continue;
        const QString stem = jm.captured(1);
        const QString path = d.filePath(name);

        QHash<QString, ToolCounter> tools;
        QHash<QString, qint64> bytes;
        QString why;
        if (!readSnapshotFile(path, &tools, &bytes, &why)) {
            all.skipped.append(name + QStringLiteral(": ") + why);
            continue;
        }
        // ANTS-7287 — a claimed stem is counted in `all` from the read `dead`
        // takes, so the two totals agree; otherwise from the first read.
        if (claimDead && dead && heldLocks) {
            QHash<QString, ToolCounter> claimedTools;
            QHash<QString, qint64> claimedBytes;
            const QString lockPath = d.filePath(stem + QStringLiteral(".lock"));
            if (QFileInfo::exists(lockPath)) {
                // INV-10 — re-read under the lock: another reader may have
                // released (and unlinked) this stem since the first read.
                if (const int fd = tryLock(lockPath); fd >= 0) {  // else live, or claimed elsewhere
                    if (readSnapshotFile(path, &claimedTools, &claimedBytes, &why)) {
                        heldLocks->append(fd);
                        addSnapshotTo(*dead, stem, claimedTools, claimedBytes);
                        tools = claimedTools;
                        bytes = claimedBytes;
                    } else {
                        ::close(fd);
                    }
                }
            } else {
                // No lock file: dead. Claimed by an atomic rename, so only the
                // reader whose rename wins folds it.
                const QString claimed = d.filePath(stem + suffix);
                if (QFile::rename(path, claimed)) {
                    if (readSnapshotFile(claimed, &claimedTools, &claimedBytes, &why)) {
                        addSnapshotTo(*dead, stem, claimedTools, claimedBytes);
                        tools = claimedTools;
                        bytes = claimedBytes;
                    } else {
                        QFile::rename(claimed, path);  // put it back as found
                    }
                }
            }
        }
        addSnapshotTo(all, stem, tools, bytes);
    }
    return all;
}

void releaseClaimed(const QString &dir, const PeerUsage &dead,
                    const QList<int> &heldLocks) {
    const QDir d(dir);
    const QString suffix = claimedSuffix();
    for (const QString &stem : dead.stems) {
        QFile::remove(d.filePath(stem + QStringLiteral(".json")));
        QFile::remove(d.filePath(stem + suffix));
        QFile::remove(d.filePath(stem + QStringLiteral(".lock")));
    }
    for (const int fd : heldLocks) ::close(fd);
}

void returnClaimed(const QString &dir, const PeerUsage &dead,
                   const QList<int> &heldLocks) {
    const QDir d(dir);
    const QString suffix = claimedSuffix();
    for (const QString &stem : dead.stems) {
        const QString claimed = d.filePath(stem + suffix);
        if (QFileInfo::exists(claimed)) markClaimReturned(claimed);
    }
    for (const int fd : heldLocks) ::close(fd);
}

bool foldPeerUsage(const PeerUsage &dead, QJsonObject &monthly, qint64 &lifetime,
                   QJsonObject &byProject, const QString &month,
                   const QString &nowIso) {
    bool changed = false;
    if (dead.savedTokens > 0) {
        monthly = foldMonthlyBucket(monthly, month, dead.savedTokens, kKeepMonths);
        lifetime += dead.savedTokens;
        changed = true;
    }
    bool folded = false;
    for (auto it = dead.savedTokensByProject.cbegin();
         it != dead.savedTokensByProject.cend(); ++it) {
        if (it.value() <= 0) continue;
        byProject = foldProjectBucket(byProject, it.key(), it.value(), month, nowIso,
                                      kKeepMonths);
        folded = true;
    }
    if (folded) {
        byProject = pruneProjectBuckets(byProject, kKeepProjects);
        changed = true;
    }
    return changed;
}

QJsonObject sessionFieldsJson(const Snapshot &snap) {
    QJsonObject env;
    env["since"] = QDateTime::fromMSecsSinceEpoch(snap.sinceUnixMs, QTimeZone::utc())
                       .toString(Qt::ISODate);
    env["since_unix_ms"] = snap.sinceUnixMs;
    env["tools_called"]  = snap.toolsCalled;
    env["total_saved"]   = snap.totalSaved;
    // ANTS-1355 — envelope sum across ALL tools (includes those
    // filtered out of `calls[]` by include_zero:false).
    env["total_wrap_bytes"] = snap.totalWrapBytes;
    // ANTS-1432 — Σ(failed_bytes_in + failed_bytes_out) across ALL
    // tools. Net-token-impact for the session is
    //     total_saved - total_failed_bytes / kCharsPerToken.
    env["total_failed_bytes"] = snap.totalFailedBytes;
    QJsonArray calls;
    for (const auto &r : snap.calls) {
        QJsonObject c;
        c["tool"]              = r.tool;
        c["n_calls"]           = r.nCalls;
        c["bytes_in"]          = static_cast<qint64>(r.bytesIn);
        c["bytes_out"]         = static_cast<qint64>(r.bytesOut);
        // ANTS-1355 — wrap-overhead + latency breakdown.
        c["wrap_bytes"]        = static_cast<qint64>(r.wrapBytes);
        c["duration_us_min"]   = static_cast<qint64>(r.durationUsMin);
        c["duration_us_max"]   = static_cast<qint64>(r.durationUsMax);
        c["duration_us_mean"]  = static_cast<qint64>(r.durationUsMean);
        c["est_tokens_saved"]  = static_cast<qint64>(r.estTokensSaved);
        // ANTS-1432 — per-tool failure cost. Zero for tools that
        // have only ever succeeded.
        c["failed_calls"]      = static_cast<qint64>(r.failedCalls);
        c["failed_bytes_in"]   = static_cast<qint64>(r.failedBytesIn);
        c["failed_bytes_out"]  = static_cast<qint64>(r.failedBytesOut);
        calls.append(c);
    }
    env["calls"] = calls;
    return env;
}

QByteArray overlaySessionOnReply(const QByteArray &replyLine,
                                 const Snapshot &local,
                                 const QJsonObject &rawSide) {
    // token_usage is control-plane, so its text is the bare envelope with no
    // data wrap; fields= may already have dropped some session fields.
    QJsonObject rpc = QJsonDocument::fromJson(replyLine).object();
    QJsonObject result = rpc.value(QStringLiteral("result")).toObject();
    QJsonArray content = result.value(QStringLiteral("content")).toArray();
    QJsonObject text = content.at(0).toObject();
    QJsonObject env = QJsonDocument::fromJson(
        text.value(QStringLiteral("text")).toString().toUtf8()).object();
    if (!env.value(QStringLiteral("ok")).toBool()) return replyLine;

    const QJsonObject mine = sessionFieldsJson(local);
    QJsonObject terminal;
    bool replaced = false;
    for (auto it = mine.constBegin(); it != mine.constEnd(); ++it) {
        if (!env.contains(it.key())) continue;
        if (it.key() == QLatin1String("tools_called") ||
            it.key() == QLatin1String("total_saved"))
            terminal[it.key()] = env.value(it.key());
        env[it.key()] = it.value();
        replaced = true;
    }
    if (!replaced) return replyLine;
    if (!terminal.isEmpty())
        env[QStringLiteral("terminal_session")] = terminal;
    if (!rawSide.isEmpty()) env[QStringLiteral("raw_side")] = rawSide;

    text[QStringLiteral("text")] =
        QString::fromUtf8(QJsonDocument(env).toJson(QJsonDocument::Compact));
    content[0] = text;
    result[QStringLiteral("content")] = content;
    rpc[QStringLiteral("result")] = result;
    return QJsonDocument(rpc).toJson(QJsonDocument::Compact) + '\n';
}

bool replyOk(const QByteArray &replyLine) {
    const QJsonObject result = QJsonDocument::fromJson(replyLine).object()
                                   .value(QStringLiteral("result")).toObject();
    const QString text = result.value(QStringLiteral("content")).toArray().at(0).toObject()
                             .value(QStringLiteral("text")).toString();
    return QJsonDocument::fromJson(text.toUtf8()).object()
        .value(QStringLiteral("ok")).toBool();
}

QByteArray wholeReportRequest(const QByteArray &requestLine) {
    QJsonObject rpc = QJsonDocument::fromJson(requestLine).object();
    QJsonObject params = rpc.value(QStringLiteral("params")).toObject();
    if (params.isEmpty()) return requestLine;
    QJsonObject args = params.value(QStringLiteral("arguments")).toObject();
    args.remove(QStringLiteral("fields"));
    args.remove(QStringLiteral("encoding"));
    args[QStringLiteral("compact")] = false;
    params[QStringLiteral("arguments")] = args;
    rpc[QStringLiteral("params")] = params;
    return QJsonDocument(rpc).toJson(QJsonDocument::Compact) + '\n';
}

QByteArray narrowForCaller(const QByteArray &replyLine, const QJsonObject &callerArgs) {
    QJsonObject rpc = QJsonDocument::fromJson(replyLine).object();
    QJsonObject result = rpc.value(QStringLiteral("result")).toObject();
    QJsonArray content = result.value(QStringLiteral("content")).toArray();
    QJsonObject text = content.at(0).toObject();
    if (!text.value(QStringLiteral("text")).isString()) return replyLine;

    // ClaudeIntegration::transformReply's order: fields, compact, encoding.
    QString body = text.value(QStringLiteral("text")).toString();
    const QJsonValue fields = callerArgs.value(QStringLiteral("fields"));
    if (fields.isArray()) body = mcp::projectFields(body, fields.toArray());
    if (mcp::wantsCompact(QStringLiteral("token_usage"), callerArgs))
        body = mcp::compactEnvelope(body, fields.toArray());
    if (callerArgs.value(QStringLiteral("encoding")).toString() == QLatin1String("tabular"))
        body = mcp::tabularize(body);

    text[QStringLiteral("text")] = body;
    content[0] = text;
    result[QStringLiteral("content")] = content;
    rpc[QStringLiteral("result")] = result;
    return QJsonDocument(rpc).toJson(QJsonDocument::Compact) + '\n';
}

}  // namespace TokenUsageEngine
