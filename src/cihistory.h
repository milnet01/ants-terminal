#pragma once

// ci_report (ANTS-6399) — every network and process call the verb makes: `gh`,
// through HostExec so a Flatpak build runs the host's. Contract:
// docs/specs/ANTS-6399-ci-report-verb.md § 4.5. CiReport::analyse() reads what
// this gathers.

#include <QDateTime>
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QString>

#include <algorithm>
#include <functional>

namespace CiHistory {

struct Options {
    // ANTS-6722 — owner/name for every gh call; empty leaves gh's own pick.
    QString repo;
    int days = 30;
    QString workflow;              // keep runs of this workflow name only
    QDateTime now = QDateTime::currentDateTimeUtc();
    int callCap = 300;
    int deadlineMs = 120 * 1000;
    int perCallMs = 20 * 1000;
    // The jobs calls stop with this much of either limit left, so the calls
    // after them (cache usage, annotations, logs) still run.
    int reserveCalls = 30;
    int reserveMs = 30 * 1000;
    int runLimit = 200;
    int maxLogs = 10;
    qint64 maxLogBytes = qint64(2) * 1024 * 1024;
    // ANTS-7357 — completed attempts' jobs from earlier fetches, by jobsKey.
    // A completed attempt's jobs never change, so these are not fetched again.
    QJsonObject keptJobs;
};

struct Result {
    QString refusal;               // "", "runner_missing" or "github_unavailable"
    QString stderrTail;            // github_unavailable: the last 2 000 characters
    QString repo;                  // owner/name
    QJsonObject history;           // CiReport::analyse()'s input
    QString truncatedReason;       // "", "deadline", "call_cap" or "run_limit"
    QJsonArray fetchErrors;        // [{call, exit_code, reason?}]; reason: not_started, timeout or incomplete_pages
    // False when a jobs call failed, an attempt's pages ran out, or a limit
    // stopped the jobs calls before every attempt was read: the
    // findings that need jobs may be wrong, so the report must not save.
    bool jobsComplete = true;
    // ANTS-7357 — the completed attempts' jobs to keep for the next fetch:
    // this fetch's and keptJobs' whose runs gh run list still returned.
    QJsonObject jobsToKeep;
};

// A `gh run list` row's run id, and its attempt (1 when absent).
inline qint64 runIdOf(const QJsonObject &run) {
    return qint64(run.value(QStringLiteral("databaseId")).toDouble());
}
inline int attemptOf(const QJsonObject &run) {
    return std::max(1, run.value(QStringLiteral("attempt")).toInt(1));
}
// The `history.jobs` key of one run attempt, "<runId>/<attempt>": the
// contract between fetch() and CiReport::analyse().
inline QString jobsKey(qint64 runId, int attempt) {
    return QStringLiteral("%1/%2").arg(runId).arg(attempt);
}

// Given the history before logs, the jobs whose logs a finding would read.
using LogPicker = std::function<QList<qint64>(const QJsonObject &history)>;

Result fetch(const QString &root, const Options &opts, const LogPicker &pickLogs);

// ANTS-5706 — op:"checks": one commit's check runs, and a base ref's beside
// them. Exactly one of `pr` and `ref` is set.
struct ChecksQuery {
    QString repo;                  // owner/name; empty leaves gh's own pick
    int pr = 0;                    // a pull request number
    QString ref;                   // a branch, tag or SHA
    QString base;                  // compare with this ref; empty: a PR's base branch
};

struct ChecksResult {
    QString refusal;               // "", "runner_missing" or "github_unavailable"
    QString stderrTail;
    QString ref;                   // the ref read: a PR's head SHA, else `ref`
    QString baseRef;               // "" when nothing is compared
    QJsonObject head, base;        // the check-runs API replies
};

// At most three `gh` calls: `pr view` for a PR, then one check-runs page each
// for the head and the base. Any of them failing refuses.
ChecksResult fetchChecks(const QString &root, const ChecksQuery &query);

}  // namespace CiHistory
