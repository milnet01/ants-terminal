// ANTS-1284 — in-process MCP token-usage tracker. Counts per-tool
// dispatch byte sizes and reports an est_tokens_saved delta against
// per-tool static baselines. See docs/specs/ANTS-1284-token-usage-mcp-telemetry-tool.md.
//
// Qt6::Core only. Lives in ants_mcpcore_lib (ANTS-4932) alongside
// verifyengine, indiereviewengine, debtsweepengine,
// roadmapfoldin.

#pragma once

#include <QByteArray>
#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QString>

#include <functional>

namespace TokenUsageEngine {

// Adding a field means updating ToolReport below and every list of the
// fields in tokenusageengine.cpp: Tracker::recordCall (the accumulator),
// kCounterKeys (the snapshot format), addCounters (the mcpd accumulator),
// buildReport's ToolReport copy and sessionFieldsJson (the token_usage reply).
struct ToolCounter {
    int    nCalls         = 0;
    qint64 bytesIn        = 0;
    qint64 bytesOut       = 0;
    // ANTS-1355 — v2 accumulators.
    qint64 wrapBytes      = 0;
    qint64 durationUsMin  = 0;  // sentinel "unset" → nCalls==0
    qint64 durationUsMax  = 0;
    qint64 durationUsSum  = 0;  // private; not surfaced (INV-9)
    // ANTS-1432 — failed-call accumulators. Mutually exclusive with
    // the success-path fields above: a single recordCall touches one
    // side or the other, never both.
    qint64 failedCalls    = 0;
    qint64 failedBytesIn  = 0;
    qint64 failedBytesOut = 0;
};

struct ToolReport {
    QString tool;
    int     nCalls         = 0;
    qint64  bytesIn        = 0;
    qint64  bytesOut       = 0;
    // ANTS-1355 — v2 fields.
    qint64  wrapBytes      = 0;
    qint64  durationUsMin  = 0;
    qint64  durationUsMax  = 0;
    qint64  durationUsMean = 0;  // floor(sum / n_calls)
    qint64  estTokensSaved = 0;
    // ANTS-1432 — failed-call fields. Surface waste-on-failure so
    // callers can compute net-token-impact.
    qint64  failedCalls    = 0;
    qint64  failedBytesIn  = 0;
    qint64  failedBytesOut = 0;
};

struct Snapshot {
    qint64           sinceUnixMs    = 0;
    QList<ToolReport> calls;        // sorted by estTokensSaved desc, then tool asc
    qint64           totalSaved     = 0;
    qint64           totalWrapBytes = 0;  // ANTS-1355 — sum across ALL tools
    // ANTS-1432 — Σ(failedBytesIn + failedBytesOut) across ALL tools
    // (includes tools filtered out of `calls[]` by include_zero:false).
    qint64           totalFailedBytes = 0;
    int              toolsCalled    = 0;
};

class Tracker {
public:
    Tracker();

    // ANTS-1355 — v2 signature adds wrapBytes + durationUs. Callers
    // that don't have those values (tests) pass 0.
    // ANTS-1432 — v3 signature adds `success`. Default `true` keeps
    // existing test-helper call sites untouched. Failed calls (false)
    // accumulate into the failed-* fields instead of the success
    // accumulators — see header doc on ToolCounter.
    void recordCall(const QString &toolName,
                    qint64 bytesIn,
                    qint64 bytesOut,
                    qint64 wrapBytes = 0,
                    qint64 durationUs = 0,
                    bool   success    = true);
    void reset();

    Snapshot buildReport(bool includeZero) const;
    // ANTS-5311 — the raw counters, for ants-mcpd's snapshot writer.
    const QHash<QString, ToolCounter> &counters() const { return m_counters; }
    // ANTS-5104 — buildReport(false).totalSaved without building the report.
    qint64 totalSaved() const;

    static qint64 baselineFor(const QString &toolName);

    qint64 sinceUnixMs() const { return m_sinceUnixMs; }
    // Test-only. reset() reads the time from `clock` instead of the wall clock.
    void setClockForTest(std::function<qint64()> clock) { m_clock = std::move(clock); }

private:
    QHash<QString, ToolCounter> m_counters;
    qint64                       m_sinceUnixMs = 0;
    std::function<qint64()>      m_clock;
};

// ANTS-3572 — pure persistence helpers for the tokens-saved aggregate
// (status-bar chip + monthly / YTD / all-time). Kept here (Qt6::Core, no
// Widgets) so they are unit-testable without a MainWindow; the fold/write
// side that consumes them lives on MainWindow. See docs/specs/ANTS-3572-mcp-tokens-saved-status-bar.md.

// ANTS-3579 — chars-per-token divisor, promoted from the tokenusageengine.cpp
// anonymous namespace to a public constexpr so the per-project display path
// (claudestatuswidgets.cpp) and its tests reference it by symbol rather than a
// bare `/ 4` literal.
constexpr qint64 kCharsPerToken = 4;  // ~Anthropic BPE order-of-magnitude

// Saved-token retention, shared by both fold paths (MainWindow's session fold
// and foldPeerUsage's snapshot fold), so the two cannot disagree.
constexpr int kKeepMonths   = 24;   // foldMonthlyBucket's keepMonths
constexpr int kKeepProjects = 64;   // pruneProjectBuckets' keepProjects

// Add `add` to monthly[monthKey] (values are JSON numbers, exact-integer to
// 2^53), then retain only the `keepMonths` lexicographically-greatest keys
// ("YYYY-MM" collates chronologically). Returns the updated, pruned map.
QJsonObject foldMonthlyBucket(QJsonObject monthly, const QString &monthKey,
                              qint64 add, int keepMonths);

// ANTS-3579 — per-project persistence helpers for the tokens-saved pill's
// `claude.tokens_saved_by_project` map. See docs/specs/ANTS-3579-scope-tokens-saved-status-bar.md § 2.5.
//
// Fold ONE project's `addTokens` into byProject[root]: lifetime += addTokens,
// monthly via foldMonthlyBucket(...,keepMonths), stamp `since` = nowIso.left(10)
// (date portion) if absent, set `updated` = nowIso. Does NOT evict roots — that
// is pruneProjectBuckets, a separate single pass, so eviction is independent of
// the order roots are folded (INV-5b, M-2).
QJsonObject foldProjectBucket(QJsonObject byProject, const QString &root,
                              qint64 addTokens, const QString &monthKey,
                              const QString &nowIso, int keepMonths);

// Retain only the `keepProjects` roots with the newest `updated` datetime; ties
// broken by root string (larger evicted first) so the result is a pure function
// of the whole map. Call ONCE after the fold loop.
QJsonObject pruneProjectBuckets(QJsonObject byProject, int keepProjects);

// Sum of buckets whose key starts with `yearPrefix` (e.g. "2026") — the
// year-to-date total over the retained monthly map.
qint64 sumYear(const QJsonObject &monthly, const QString &yearPrefix);

// "820" / "1K" / "12.4K" / "1.2M" / "1B" — one decimal, trailing ".0"
// trimmed. UI-agnostic so the chip and any other surface share one format.
QString humanizeCount(qint64 n);

// ---- ANTS-5311 — ants-mcpd usage snapshots --------------------------------
// Each ants-mcpd writes its own counters to a snapshot file; the terminal reads
// every snapshot for display and folds one into config once its writer exits.
// Contract: docs/specs/ANTS-5311-mcpd-usage-snapshots.md.

// The floor-at-0 saving of one counter set, in tokens — Tracker::totalSaved()'s
// arithmetic, callable on a snapshot's counters alone.
qint64 totalSavedOf(const QHash<QString, ToolCounter> &counters);

// § 2.6 — what one snapshot may contribute. ClaudeIntegration's
// kMaxTokenProjects, the writer's cap, is defined from kMaxPeerProjects.
constexpr int kMaxPeerProjects = 64;
constexpr int kMaxPeerTools    = 512;

// GenericDataLocation + "/ants-terminal/mcpd-usage".
QString peerSnapshotDir();

QJsonObject snapshotToJson(const QHash<QString, ToolCounter> &tools,
                           const QHash<QString, qint64> &savedBytesByProject,
                           qint64 pid, qint64 startedMs, qint64 updatedMs,
                           qint64 parentPid = 0, const QString &clientTag = {});
// ANTS-7802 — a launcher's ANTS_CLIENT_TAG as the snapshot carries it: control
// and other non-printing characters removed, ends trimmed, at most
// kMaxClientTagChars characters.
constexpr int kMaxClientTagChars = 128;
QString cleanClientTag(const QString &raw);
// The inverse, with § 2.6's checks. False and `why` set on any rejection.
bool snapshotFromJson(const QJsonObject &o, QHash<QString, ToolCounter> *tools,
                      QHash<QString, qint64> *savedBytesByProject, QString *why);
// Field-wise sum; min/max combine. Used by the writer's accumulator.
void addCounters(QHash<QString, ToolCounter> &into,
                 const QHash<QString, ToolCounter> &from);

// The peer total. Every figure is a sum of per-snapshot figures, each derived
// from that snapshot alone, so removing one snapshot removes exactly its own
// addends (§ 2.3, INV-4).
struct PeerUsage {
    qint64 savedTokens = 0;                       // Σ each snapshot's totalSavedOf()
    QHash<QString, qint64> savedTokensByProject;  // Σ each snapshot's bytes / kCharsPerToken
    qint64 calls = 0;                             // Σ n_calls
    qint64 failedCalls = 0;                       // Σ failed_calls
    int sessions = 0;                             // snapshots summed
    QStringList stems;                            // their stems
    QStringList skipped;                          // "<file>: <reason>"
};
// Read every snapshot in `dir`. With `claimDead`, each snapshot whose writer
// has exited is ALSO summed into `dead`, its lock held in `heldLocks` until
// releaseClaimed().
PeerUsage readPeerSnapshots(const QString &dir, bool claimDead,
                            PeerUsage *dead, QList<int> *heldLocks);
// Unlinks each claimed snapshot's files and closes the held locks.
void releaseClaimed(const QString &dir, const PeerUsage &dead,
                    const QList<int> &heldLocks);
// ANTS-7015 — for a fold no save wrote: closes the held locks, so the next
// claim takes those snapshots again. A renamed claim stays
// `<stem>.claimed-<pid>` and is marked returned, so this process's next
// claim adopts it (ANTS-7945). Touches no file, so the directory watcher sees
// no event.
void returnClaimed(const QString &dir, const PeerUsage &dead,
                   const QList<int> &heldLocks);
// True when no process has this pid, so a `.claimed-<pid>` file it left may be
// adopted (ANTS-5311 INV-14; ConfigMove reuses the rule). A reused pid reads
// as alive, which only delays adopting its claim.
bool pidIsGone(qint64 pid);
// Folds `dead` into the three config values through foldMonthlyBucket /
// foldProjectBucket / pruneProjectBuckets. Pure. True when a value changed.
bool foldPeerUsage(const PeerUsage &dead, QJsonObject &monthly, qint64 &lifetime,
                   QJsonObject &byProject, const QString &month,
                   const QString &nowIso);

// token_usage's session fields for one tracker: since, since_unix_ms,
// tools_called, total_saved, total_wrap_bytes, total_failed_bytes, calls.
QJsonObject sessionFieldsJson(const Snapshot &snap);

// ANTS-5262 — ants-mcpd's rewrite of a forwarded token_usage reply line.
// Each session field present in the terminal's ok envelope is replaced by
// `local`'s, and the terminal's own tools_called / total_saved move to
// `terminal_session`. ANTS-5776 — a non-empty `rawSide` is added as
// `raw_side` to a reply the overlay changed. Any other line is returned
// unchanged.
QByteArray overlaySessionOnReply(const QByteArray &replyLine,
                                 const Snapshot &local,
                                 const QJsonObject &rawSide = {});

// ANTS-5776 — the Ants Bash hook's tally of raw source searches and reads,
// ~/.cache/ants-terminal/grep-nudge/count.jsonl (ANTS-2141 § 2.4).
QString rawTallyPath();

// ANTS-5776 — {searches, reads, nudged, bypassed, by_tool} over the tally
// rows whose ppid is `claudePid` and whose ts falls in or after the second of
// `sinceUnixMs`. A missing file or a bad row counts nothing.
QJsonObject rawSideFromTally(const QString &path, qint64 claudePid,
                             qint64 sinceUnixMs);

// ANTS-6850 — the terminal narrows a reply before ants-mcpd sees it, and a
// narrowed reply hides the fields the overlay replaces. So ants-mcpd forwards
// token_usage as this request line: `fields` and `encoding` removed, and
// compact:false.
QByteArray wholeReportRequest(const QByteArray &requestLine);

// Whether a tool reply's envelope says `ok`.
bool replyOk(const QByteArray &replyLine);

// ANTS-6850 — then applies the caller's `fields`, `compact` and `encoding`
// to the overlaid reply, in the dispatcher's order. Any line that is not a
// tool result is returned unchanged.
QByteArray narrowForCaller(const QByteArray &replyLine,
                           const QJsonObject &callerArgs);

}  // namespace TokenUsageEngine
