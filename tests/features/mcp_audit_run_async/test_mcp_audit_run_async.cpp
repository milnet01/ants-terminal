// Feature-conformance test for ANTS-3396 — opt-in async audit_run +
// audit_poll. See tests/features/mcp_audit_run_async/spec.md.
//
// Two layers: (1) source-grep that the wiring is present in mainwindow /
// claudeintegration; (2) behavioural coverage of the bounded job registry
// on a live ClaudeIntegration instance (the registry methods are pure
// QHash/QMutex, so no event loop is needed).

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"
#include <QDateTime>
#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <string>
#include "auditrunner.h"
#include "claudeintegration.h"
#include "../../_support/testfiles.h"

#ifndef ANTS_MAINWINDOW_SOURCES
#  error "ANTS_MAINWINDOW_SOURCES compile definition required"
#endif
#ifndef ANTS_CLAUDEINTEGRATION_SOURCES
#  error "ANTS_CLAUDEINTEGRATION_SOURCES compile definition required"
#endif

namespace {

std::string mainwindowSrc() {
    return ants_test::slurpMainWindow();
}
std::string ciSrc() {
    return ants_test::slurpClaudeIntegration();
}
// Whitespace-insensitive containment — robust against column-alignment
// spacing in the source (e.g. the `return C::Required;` table).
std::string squash(const std::string &s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s)
        if (c != ' ' && c != '\t' && c != '\n' && c != '\r') out.push_back(c);
    return out;
}
bool hasWs(const std::string &hay, const char *needle) {
    return squash(hay).find(squash(needle)) != std::string::npos;
}

// A terminal "done" AuditJob with a cache path + counts.
ClaudeIntegration::AuditJob doneJob(const QString &cache, int raw, int act) {
    ClaudeIntegration::AuditJob j;
    j.status = QStringLiteral("done");
    j.done   = QJsonObject{{QStringLiteral("cache_path"), cache},
                           {QStringLiteral("total_raw"), raw},
                           {QStringLiteral("total_actionable"), act}};
    return j;
}

}  // namespace

// ---- INV-1 — synchronous path replies later, async branch is opt-in ------
//
// ANTS-2132 § 2.8, INV-16. Scoped to the audit_run registration: a whole-file
// search stays green on indie_review_dispatch's own join whatever audit_run
// does.

TEST(McpAuditRunAsync, Inv1SyncPathUnchanged) {
    const std::string mw = mainwindowSrc();
    // ANTS-6221 — the audit_run registration hands every call to runAuditRun.
    const std::string body =
        ants_test::slurpFunctionBody(mw, "void runAuditRun(");
    ASSERT_FALSE(body.empty()) << "runAuditRun (the audit_run handler) not found";

    // The async branch is gated on the per-call arg (default false).
    const size_t asyncAt = body.find("QStringLiteral(\"async\")).toBool()");
    ASSERT_NE(asyncAt, std::string::npos)
        << "async branch must be guarded by args(\"async\").toBool()";
    // Each branch starts its own worker; the synchronous one is the second.
    const size_t asyncStart = body.find("startAuditWorker(", asyncAt);
    const size_t syncStart = asyncStart == std::string::npos
        ? std::string::npos : body.find("startAuditWorker(", asyncStart + 1);
    ASSERT_NE(syncStart, std::string::npos)
        << "audit_run must start a worker in each branch";
    EXPECT_NE(body.find("reply(", syncStart), std::string::npos)
        << "the synchronous branch's completion never replies";

    // ANTS-6882 — both branches start the worker through one helper, which
    // connects the completion each branch hands it.
    const std::string helper =
        ants_test::slurpFunctionBody(mw, "void startAuditWorker(");
    ASSERT_FALSE(helper.empty()) << "startAuditWorker not found";
    EXPECT_TRUE(hasWs(helper, "connect(worker, &QThread::finished, ci,"))
        << "the worker connects no completion slot, so nothing replies";
    EXPECT_EQ((body + helper).find("wait()"), std::string::npos)
        << "audit_run joins its worker on the GUI thread (INV-16)";
}

// ---- INV-2 — async branch returns a handle without joining ---------------

TEST(McpAuditRunAsync, Inv2AsyncBranchNoJoin) {
    const std::string mw = mainwindowSrc();
    EXPECT_TRUE(ants_test::contains(mw, "auditJobRegister(canon, startedMs)"))
        << "async branch registers a job keyed by the canonical root";
    EXPECT_TRUE(hasWs(mw, "env[\"async\"] = true;"))
        << "async envelope carries async:true";
    EXPECT_TRUE(hasWs(mw, "env[\"poll_with\"] = QStringLiteral(\"audit_poll\")"))
        << "async envelope points the caller at audit_poll";
    EXPECT_TRUE(hasWs(mw, "env[\"status\"] = QStringLiteral(\"running\")"))
        << "async envelope reports status:running";
}

// ---- INV-3 — registry running → done / error, with fallbacks -------------

TEST(McpAuditRunAsync, Inv3RegistryRunningThenDone) {
    ClaudeIntegration ci;
    const qint64 now = QDateTime::currentMSecsSinceEpoch();

    const QString rootA = QStringLiteral("/root/a");
    const QString jobId = ci.auditJobRegister(rootA, now);
    ASSERT_EQ(jobId, QStringLiteral("audit-1"));

    // Before completion → running (with a liveness elapsed_ms).
    QJsonObject running = ci.auditJobPollEnvelope(jobId, rootA);
    EXPECT_TRUE(running.value(QStringLiteral("ok")).toBool());
    EXPECT_EQ(running.value(QStringLiteral("status")).toString(),
              QStringLiteral("running"));
    EXPECT_TRUE(running.contains(QStringLiteral("elapsed_ms")));

    // Flip to done → cache_path + compact counts + read_full_with.
    ci.auditJobComplete(jobId, doneJob(QStringLiteral("/root/a/.audit_cache/x.sarif"),
                                       142, 9));
    QJsonObject done = ci.auditJobPollEnvelope(jobId, rootA);
    EXPECT_EQ(done.value(QStringLiteral("status")).toString(),
              QStringLiteral("done"));
    EXPECT_EQ(done.value(QStringLiteral("cache_path")).toString(),
              QStringLiteral("/root/a/.audit_cache/x.sarif"));
    EXPECT_EQ(done.value(QStringLiteral("total_raw")).toInt(), 142);
    EXPECT_EQ(done.value(QStringLiteral("total_actionable")).toInt(), 9);
    EXPECT_EQ(done.value(QStringLiteral("read_full_with")).toString(),
              QStringLiteral("last_audit_summary"));

    // Idempotent re-poll of a done entry.
    EXPECT_EQ(ci.auditJobPollEnvelope(jobId, rootA).value(QStringLiteral("status"))
                  .toString(), QStringLiteral("done"));

    // Cross-root scoping — the same job_id from a DIFFERENT project root
    // reads as `expired`, never leaking the cache_path.
    QJsonObject crossRoot =
        ci.auditJobPollEnvelope(jobId, QStringLiteral("/root/other"));
    EXPECT_EQ(crossRoot.value(QStringLiteral("status")).toString(),
              QStringLiteral("expired"));
    EXPECT_FALSE(crossRoot.contains(QStringLiteral("cache_path")));

    // Error path — status:"error", carries the run's code.
    const QString rootB = QStringLiteral("/root/b");
    const QString errId = ci.auditJobRegister(rootB, now);
    ClaudeIntegration::AuditJob err;
    err.status = QStringLiteral("error");
    err.code   = QStringLiteral("tool_spawn_failed");
    err.error  = QStringLiteral("cppcheck not found");
    ci.auditJobComplete(errId, err);
    QJsonObject errEnv = ci.auditJobPollEnvelope(errId, rootB);
    EXPECT_TRUE(errEnv.value(QStringLiteral("ok")).toBool())
        << "poll itself succeeds; the job outcome lives in status";
    EXPECT_EQ(errEnv.value(QStringLiteral("status")).toString(),
              QStringLiteral("error"));
    EXPECT_EQ(errEnv.value(QStringLiteral("code")).toString(),
              QStringLiteral("tool_spawn_failed"));
}

// ---- INV-3 (ANTS-6221) — the poll's done reply carries the sync fields ---
//
// The async poll used to build its own, shorter envelope, so a background
// sweep reported less than one that waited (no by_tool, sarif_path, delta,
// top_findings, …). Both replies now build from AuditRunner::doneEnvelope.
TEST(McpAuditRunAsync, Inv3DoneCarriesTheSyncFields) {
    AuditRunner::RunResult r;
    AuditRunner::ToolResult t;
    t.status       = QStringLiteral("ok");
    t.wholeProject = true;
    r.byTool.insert(QStringLiteral("ruff"), t);
    r.totalRaw   = 3;
    r.sarifPath  = QStringLiteral("/tmp/run.sarif");  // cachePath left empty
    r.topFindings.append(QJsonObject{{QStringLiteral("rule"), QStringLiteral("r1")}});
    r.delta = QJsonObject{{QStringLiteral("added_count"), 1}};

    ClaudeIntegration ci;
    const QString root = QStringLiteral("/root/s");
    const QString id = ci.auditJobRegister(root, QDateTime::currentMSecsSinceEpoch());
    ClaudeIntegration::AuditJob term;
    term.status = QStringLiteral("done");
    term.done   = AuditRunner::doneEnvelope(r);
    ci.auditJobComplete(id, term);
    const QJsonObject poll = ci.auditJobPollEnvelope(id, root);

    const QJsonObject sync = AuditRunner::doneEnvelope(r);
    ASSERT_TRUE(sync.contains(QStringLiteral("by_tool")));
    for (auto it = sync.constBegin(); it != sync.constEnd(); ++it)
        EXPECT_EQ(poll.value(it.key()), it.value())
            << "the poll's done reply lacks or changes " << it.key().toStdString();
    // The poll contract's two additions.
    EXPECT_EQ(poll.value(QStringLiteral("cache_path")).toString(),
              QStringLiteral("/tmp/run.sarif"))
        << "a failed cache write falls back to the /tmp SARIF";
    EXPECT_TRUE(poll.value(QStringLiteral("incomplete_tools")).isArray())
        << "the poll names incomplete_tools even when it is empty";
    EXPECT_FALSE(sync.contains(QStringLiteral("incomplete_tools")))
        << "the sync reply omits an empty incomplete_tools";
}

// ---- INV-4 — bounded registry, eviction, expiry, saturation --------------

TEST(McpAuditRunAsync, Inv4RegistryBoundAndExpiry) {
    ClaudeIntegration ci;
    const qint64 base = QDateTime::currentMSecsSinceEpoch();

    // Register 16 jobs (recent, increasing start times) and flip each to
    // a terminal state so they are all evictable.
    QString firstId;
    QString firstRoot;
    QString secondId;
    for (int i = 0; i < 16; ++i) {
        const QString root = QStringLiteral("/root/%1").arg(i);
        const QString id = ci.auditJobRegister(root, base + i);
        ASSERT_FALSE(id.isEmpty());
        if (i == 0) { firstId = id; firstRoot = root; }
        if (i == 1) secondId = id;
        ci.auditJobComplete(id, doneJob(QStringLiteral("/c/%1.sarif").arg(i), 0, 0));
    }
    // A 17th registration is at the cap → evict the oldest terminal (job 0).
    const QString id17 = ci.auditJobRegister(QStringLiteral("/root/x"),
                                             base + 100);
    ASSERT_FALSE(id17.isEmpty()) << "eviction must make room for a new job";

    // The evicted id now polls `expired` (ok:true, no code, recovery hint).
    QJsonObject expired = ci.auditJobPollEnvelope(firstId, firstRoot);
    EXPECT_TRUE(expired.value(QStringLiteral("ok")).toBool());
    EXPECT_EQ(expired.value(QStringLiteral("status")).toString(),
              QStringLiteral("expired"));
    EXPECT_FALSE(expired.contains(QStringLiteral("code")));
    EXPECT_TRUE(expired.value(QStringLiteral("hint")).toString()
                    .contains(QStringLiteral("last_audit_summary")));

    // Only the oldest goes: the next one still answers.
    EXPECT_EQ(ci.auditJobPollEnvelope(secondId, QStringLiteral("/root/1"))
                  .value(QStringLiteral("status")).toString(),
              QStringLiteral("done"));

    // A never-minted id is also `expired`.
    EXPECT_EQ(ci.auditJobPollEnvelope(QStringLiteral("audit-9999"),
                                      QStringLiteral("/root/0"))
                  .value(QStringLiteral("status")).toString(),
              QStringLiteral("expired"));
}

// ANTS-8080 — the poll gives a busy server's refusal the retry hint the
// synchronous reply gives it.
TEST(McpAuditRunAsync, Ants8080ABusyRefusalSaysWhenToRetry) {
    ClaudeIntegration ci;
    const QString root = QStringLiteral("/root/a");
    for (const QString &code : {QStringLiteral("server_busy"), QStringLiteral("bad_args")}) {
        const QString id = ci.auditJobRegister(root, 1);
        ClaudeIntegration::AuditJob failed;
        failed.status = QStringLiteral("error");
        failed.code = code;
        ci.auditJobComplete(id, failed);
        EXPECT_EQ(ci.auditJobPollEnvelope(id, root).contains(QStringLiteral("retry_after_ms")),
                  code == QStringLiteral("server_busy")) << code.toStdString();
    }
}

// ANTS-8080 — a held slot answers with how long its run has been going, from
// the monotonic clock.
TEST(McpAuditRunAsync, Ants8080AHeldSlotSaysHowLong) {
    ClaudeIntegration ci;
    const QString verb = QStringLiteral("audit_run");
    EXPECT_EQ(ci.verbInFlightTryAcquire(verb, QStringLiteral("/root/a")), -1);
    const qint64 held = ci.verbInFlightTryAcquire(verb, QStringLiteral("/root/a"));
    EXPECT_GE(held, 0);
    EXPECT_LT(held, 60'000) << "a time of day, not a duration";
}

TEST(McpAuditRunAsync, Inv4AllRunningSaturationRefuses) {
    ClaudeIntegration ci;
    const qint64 base = QDateTime::currentMSecsSinceEpoch();
    // 16 RUNNING jobs (never completed) — none evictable.
    for (int i = 0; i < 16; ++i) {
        const QString id = ci.auditJobRegister(
            QStringLiteral("/root/%1").arg(i), base + i);
        ASSERT_FALSE(id.isEmpty());
    }
    // The 17th finds all entries running → empty (caller emits too_many_jobs).
    EXPECT_TRUE(ci.auditJobRegister(QStringLiteral("/root/x"), base + 100)
                    .isEmpty())
        << "a full registry of running jobs must refuse a new registration";
}

// ---- INV-5 — queued completion, guard dismissal, mutex -------------------

TEST(McpAuditRunAsync, Inv5QueuedCompletionAndGuardDismiss) {
    const std::string mw = mainwindowSrc();
    EXPECT_TRUE(ants_test::contains(mw, "Qt::QueuedConnection"))
        << "completion must be a queued post to the main thread";
    EXPECT_TRUE(ants_test::contains(mw, "inFlightGuard.dismiss()"))
        << "async branch must hand the in-flight release to the completion slot";
    EXPECT_TRUE(ants_test::contains(mw, "ci->verbInFlightRelease("))
        << "completion slot releases the in-flight slot";
    const std::string ci = ciSrc();
    EXPECT_TRUE(ants_test::contains(ci, "QMutexLocker lk(&m_auditJobsMutex)"))
        << "registry is mutated only under its mutex";
}

// ---- INV-8 — refusal wiring ----------------------------------------------

TEST(McpAuditRunAsync, Inv8RefusalWiring) {
    const std::string ci = ciSrc();
    EXPECT_TRUE(hasWs(ci,
        "QStringLiteral(\"audit_poll\")) return C::Required"))
        << "audit_poll must be Required in callerCwdContractFor";
    const std::string mw = mainwindowSrc();
    EXPECT_TRUE(ants_test::contains(mw, "\"audit_poll\""))
        << "audit_poll provider must be registered";
    EXPECT_TRUE(ants_test::contains(mw, "QStringLiteral(\"bad_args\")"))
        << "audit_poll must refuse a missing job_id with bad_args";
    EXPECT_TRUE(ants_test::contains(mw, "QStringLiteral(\"too_many_jobs\")"))
        << "async saturation must refuse with too_many_jobs";
}

// ---- INV-9 — no new config/Settings key ----------------------------------

TEST(McpAuditRunAsync, Inv9NoNewConfigKey) {
    const std::string mw = mainwindowSrc();
    // The async / audit_poll paths introduce no new claude.* config read.
    EXPECT_FALSE(ants_test::contains(mw, "claude.audit_async"));
    EXPECT_FALSE(ants_test::contains(mw, "claude.mcp_audit_poll"));
    const std::string ci = ciSrc();
    EXPECT_FALSE(ants_test::contains(ci, "claude.audit_async"));
}

// ---- INV-10 (ANTS-5080) — the async worker frees itself ------------------
//
// The worker used to be deleted only inside the completion slot whose context
// is ClaudeIntegration. Destroying that object mid-sweep severed the
// connection, so the thread was never freed. Scoped to startAuditWorker, which
// creates the worker for both branches (ANTS-6882).
TEST(McpAuditRunAsync, Inv10WorkerFreesItself) {
    const std::string mw = mainwindowSrc();
    const std::string wiring =
        ants_test::slurpFunctionBody(mw, "void startAuditWorker(");
    ASSERT_FALSE(wiring.empty()) << "setup: startAuditWorker was not found";

    EXPECT_TRUE(hasWs(wiring,
        "connect(worker, &QThread::finished, worker, &QObject::deleteLater)"))
        << "INV-10: the async worker must delete itself when it finishes";
    EXPECT_FALSE(ants_test::contains(wiring, "worker->deleteLater()"))
        << "INV-10: the ClaudeIntegration completion slot must not free the worker";
}

TEST(McpAuditRunAsync, Ants8074WorkerExceptionBecomesARefusal) {
    const std::string body = ants_test::stripComments(
        ants_test::slurpFunctionBody(mainwindowSrc(), "void startAuditWorker("));
    ASSERT_FALSE(body.empty()) << "startAuditWorker was not found";
    EXPECT_TRUE(ants_test::contains(body, "try {"));
    EXPECT_TRUE(ants_test::contains(body, "catch (...)"));
    EXPECT_TRUE(ants_test::contains(body, "handler_failed"));
}
