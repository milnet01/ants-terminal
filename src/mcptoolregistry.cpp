// ANTS-4932 § 2.3 — the project-scoped MCP verb registrations, moved here
// from MainWindow::setupClaudeMcpProviders(). See mcptoolregistry.h.
//
// Every handler here reads tab state only through host.roots, whose
// providers marshal their own reads and may be called from any thread
// (rootprovider.h); caller_cwd_info reports the tab it resolves that way.
// A handler that needs any other tab or terminal state has to be registered
// by the terminal instead and named in terminalScopedVerbNames() — INV-2
// and INV-4 check both halves.

#include "mcptoolregistry.h"

#include "auditrunner.h"      // ANTS-1351 — server-side audit runner
#include "claudeintegration.h"
#include "guithread.h"
#include "pathvalidation.h"
#include "remotecontrol.h"
#include "remotecontrolgate.h"
#include "rootprovider.h"
#include "sessioncostverb.h"  // ANTS-4937 — mcp_trace agent
#include "testauditengine.h"  // ANTS-1397 — test_audit_* trio engine
#include "workerthread.h"
#ifdef ANTS_LUA_PLUGINS
#include "luaengine.h"        // ANTS-2093 — project_query
#endif

#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QScopeGuard>
#include <QThread>

#include <exception>

namespace mcp {

namespace {

const char *const kRcUnavailable = ClaudeIntegration::kMcpRcUnavailable;

// ANTS-1833 — resolve+validate the caller_cwd that the inline audit_run /
// indie_review_dispatch handlers use as their in-flight-gate key. A
// non-existent root canonicalises to "" and would collapse every such
// call onto one shared key (one bogus caller blocks real sweeps); the
// dispatcher only enforces non-empty, not is-a-directory. On reject the
// `errOut` is a ready-to-return cwd_bad envelope. Returns true (and
// fills canonOut) only for an existing directory.
bool resolveInflightCallerCwd(const QString &callerCwd, const char *tool,
                              QString *canonOut, QString *errOut) {
    QString canon;
    if (PathValidation::canonicalCallerDir(callerCwd, &canon)
            != PathValidation::CallerDir::Ok) {
        QJsonObject env;
        env[QStringLiteral("ok")]    = false;
        // `cwd_bad` per docs/standards/mcp-error-codes.md: the one code for
        // "caller_cwd does not exist or isn't a directory" (ANTS-7170).
        env[QStringLiteral("code")]  = QStringLiteral("cwd_bad");
        env[QStringLiteral("error")] =
            QStringLiteral("%1: \"caller_cwd\" is not an existing directory")
                .arg(QLatin1String(tool));
        *errOut = QString::fromUtf8(
            QJsonDocument(env).toJson(QJsonDocument::Compact));
        return false;
    }
    *canonOut = std::move(canon);
    return true;
}

// ANTS-1351 — the audit_run arguments, as the engine's request.
AuditRunner::RunRequest auditRunRequest(const QJsonObject &args,
                                        const QString &callerCwd) {
    AuditRunner::RunRequest req;
    req.projectRoot = callerCwd;
    const QJsonArray toolsArr = args.value(
        QStringLiteral("tools")).toArray();
    for (const QJsonValue &v : toolsArr)
        req.tools.append(v.toString());
    req.scope = args.value(QStringLiteral("scope")).toString();
    if (args.value(QStringLiteral("cap_per_tool_seconds"))
            .isDouble()) {
        req.capPerToolSeconds = args.value(
            QStringLiteral("cap_per_tool_seconds")).toInt();
    }
    req.suppressionsMode =
        args.value(QStringLiteral("suppressions")).toString();
    const QJsonArray formatsArr = args.value(
        QStringLiteral("formats")).toArray();
    for (const QJsonValue &v : formatsArr)
        req.formats.append(v.toString());
    if (args.value(QStringLiteral("top_findings_count"))
            .isDouble()) {
        req.topFindingsCount = args.value(
            QStringLiteral("top_findings_count")).toInt();
    }
    // ANTS-1512 — scoped-check mode: narrow the tool's scope
    // to specific paths and/or a specific check set.
    const QJsonArray pathsArr = args.value(
        QStringLiteral("paths")).toArray();
    for (const QJsonValue &v : pathsArr)
        req.paths.append(v.toString());
    const QJsonArray checksArr = args.value(
        QStringLiteral("checks")).toArray();
    for (const QJsonValue &v : checksArr)
        req.checks.append(v.toString());
    // ANTS-3710 — the negative counterpart to `paths`: drop code
    // that is present but not ours (a vendored dependency tree)
    // without also dropping the repo-global tools the way a
    // narrowing `paths` does.
    const QJsonArray exclArr = args.value(
        QStringLiteral("exclude_paths")).toArray();
    for (const QJsonValue &v : exclArr)
        req.excludePaths.append(v.toString());
    // ANTS-1706 — pin this run as the baseline later runs report against.
    req.saveBaseline =
        args.value(QStringLiteral("save_baseline")).toBool();
    // ANTS-1706 — hide findings below this confidence from the reply.
    if (args.value(QStringLiteral("min_confidence")).isDouble())
        req.minConfidence =
            args.value(QStringLiteral("min_confidence")).toInt();
    return req;
}

// ANTS-6882 — runs one audit sweep on a worker thread, then `done` with its
// result, queued on the main thread. Both audit_run branches start theirs here.
// ANTS-2103: the sweep's own QEventLoop must not run on the main thread.
// `done` has ci as its context, so a sweep still running when ci is destroyed
// completes into nothing rather than touching a freed owner (§2.4). ANTS-5080:
// for the same reason the worker frees itself; freeing it inside `done` could
// leave it never freed. The worker is created on the main thread, so its
// deleteLater runs there. `req` is copied: the caller returns before the sweep
// ends.
void startAuditWorker(
        ClaudeIntegration *ci, const AuditRunner::RunRequest &req,
        std::function<void(const AuditRunner::RunResult &)> done) {
    auto result = std::make_shared<AuditRunner::RunResult>();
    QThread *worker = QThread::create(
        [req, result]() {
            // An exception leaving a thread ends the process.
            const auto failed = [&](const QString &what) {
                result->ok = false;
                result->code = QStringLiteral("handler_failed");
                result->error = QStringLiteral("audit_run: internal error (%1)").arg(what);
            };
            try {
                *result = AuditRunner::runAudit(req);
            } catch (const std::exception &e) {
                failed(QString::fromUtf8(e.what()));
            } catch (...) {
                failed(QStringLiteral("unknown exception"));
            }
        });
    QObject::connect(worker, &QThread::finished, worker,
                     &QObject::deleteLater);
    QObject::connect(worker, &QThread::finished, ci,
        [result, done = std::move(done)]() { done(*result); },
        Qt::QueuedConnection);
    startWaitedForAtQuit(worker);
}

// ANTS-1351 — the audit_run handler: the in-flight gate, then the sweep on its
// own worker. The async branch replies with a job handle at once; the
// synchronous one replies from the worker's completion slot (ANTS-2132 § 2.8).
// Both build a finished run's fields with AuditRunner::doneEnvelope.
void runAuditRun(ClaudeIntegration *ci, const QJsonObject &args,
                 const std::function<void(QString)> &reply) {
    const QString callerCwd = args.value(
        QStringLiteral("caller_cwd")).toString();
    // ANTS-1833 — reject a non-existent root before it can
    // collapse the in-flight key (canon would be empty).
    QString canon, badEnv;
    if (!resolveInflightCallerCwd(callerCwd, "audit_run",
                                  &canon, &badEnv)) {
        reply(badEnv);
        return;
    }
    // In-flight gate (INV-11).
    const qint64 existing =
        ci->verbInFlightTryAcquire(
            QStringLiteral("audit_run"), canon);
    if (existing >= 0) {
        QJsonObject env;
        env["ok"]               = false;
        env["code"]             = QStringLiteral("already_running");
        env["error"]            = QStringLiteral(
            "audit_run: a sweep is already in flight for this "
            "project root; retry after it completes");
        env["running_since_ms"] = existing;
        env["retry_after_ms"]   = 5000;  // INV-9 hint
        reply(QString::fromUtf8(
            QJsonDocument(env).toJson(QJsonDocument::Compact)));
        return;
    }
    // RAII: release the in-flight slot on EVERY exit path (including
    // an exception or a future early return), honouring the header's
    // documented guard contract. indie-review-2026-05-21.
    // Non-const: the ANTS-3396 async branch calls dismiss() to hand
    // the slot release to the completion slot.
    auto inFlightGuard = qScopeGuard([ci, &canon] {
        ci->verbInFlightRelease(
            QStringLiteral("audit_run"), canon);
    });
    const AuditRunner::RunRequest req = auditRunRequest(args, callerCwd);
    // ANTS-3396 — opt-in async mode: spawn the sweep detached,
    // register a job, and return a handle immediately so the caller
    // never blocks on the ~60 s MCP transport cap. Default false →
    // the synchronous branch below, which replies with the full
    // result once the sweep ends (ANTS-2132 § 2.8).
    if (args.value(QStringLiteral("async")).toBool()) {
        const qint64 startedMs =
            QDateTime::currentMSecsSinceEpoch();
        const QString jobId =
            ci->auditJobRegister(canon, startedMs);
        if (jobId.isEmpty()) {
            // Registry saturated (all entries running, none
            // evictable). The in-flight guard releases the slot on
            // return; the sync path stays available (INV-8).
            QJsonObject env;
            env["ok"]             = false;
            env["code"]           = QStringLiteral("too_many_jobs");
            env["error"]          = QStringLiteral(
                "audit_run: too many audit jobs in flight; retry "
                "shortly or run synchronously (async:false)");
            env["retry_after_ms"] = 5000;
            reply(QString::fromUtf8(
                QJsonDocument(env).toJson(QJsonDocument::Compact)));
            return;
        }
        // The completion slot now owns the in-flight release
        // (§2.4 / INV-5) — dismiss the sync scope-guard so the slot
        // is NOT freed the moment this handler returns the handle.
        inFlightGuard.dismiss();
        // The registry flip and slot release run on the main thread.
        startAuditWorker(ci, req,
            [ci, jobId, canon](const AuditRunner::RunResult &r) {
                ClaudeIntegration::AuditJob term;
                if (!r.ok) {
                    term.status = QStringLiteral("error");
                    term.code   = r.code;
                    term.error  = r.error;
                } else {
                    term.status = QStringLiteral("done");
                    term.done   = AuditRunner::doneEnvelope(r);
                }
                ci->auditJobComplete(jobId, term);
                ci->verbInFlightRelease(
                    QStringLiteral("audit_run"), canon);
            });
        QJsonObject env;
        env["ok"]            = true;
        env["async"]         = true;
        env["job_id"]        = jobId;
        env["status"]        = QStringLiteral("running");
        env["started_at_ms"] = startedMs;
        env["poll_with"]     = QStringLiteral("audit_poll");
        env["note"]          = QStringLiteral(
            "Sweep running server-side; poll audit_poll {job_id} or "
            "read last_audit_summary when done. Results are written "
            "to .audit_cache regardless of poll.");
        reply(QString::fromUtf8(
            QJsonDocument(env).toJson(QJsonDocument::Compact)));
        return;
    }
    // ANTS-2103 — run the audit on a worker thread so its internal
    // QEventLoop (auditrunner.cpp), which multiplexes the per-tool
    // QProcesses, lives OFF the main thread. Running it synchronously
    // here spun that nested QEventLoop on the GUI/MCP thread, which
    // reentrantly delivered QLocalSocket read-notifications and freed
    // the live MCP socket mid-dispatch -> use-after-free SIGSEGV (the
    // ANTS-2101 write-path guard was necessary but not sufficient; the
    // deeper hazard is pumping the main event loop at all). This
    // realises the INV-9 worker-thread isolation auditrunner.h already
    // documents.
    // ANTS-2132 § 2.8 — and the GUI thread does not join it. The
    // completion slot builds the envelope and replies, so the window
    // keeps painting and MCP traffic keeps flowing for the whole sweep.
    // A second synchronous call for this root now arrives while the
    // sweep runs and is refused already_running by the gate above.
    inFlightGuard.dismiss();
    startAuditWorker(ci, req,
        [ci, canon, reply](const AuditRunner::RunResult &r) {
            ci->verbInFlightRelease(QStringLiteral("audit_run"), canon);
            // Serialise envelope.
            QJsonObject env;
            if (!r.ok) {
                env["ok"]    = false;
                env["code"]  = r.code;
                env["error"] = r.error;
                // ANTS-3612 — the aggregate concurrency cap is transient,
                // so give the caller the same backoff hint the other
                // busy-style refusals carry (already_running,
                // too_many_jobs). Every other engine refusal is a hard
                // input error and gets no retry hint.
                if (r.code == QLatin1String("server_busy"))
                    env["retry_after_ms"] = 5000;
                reply(QString::fromUtf8(
                    QJsonDocument(env).toJson(QJsonDocument::Compact)));
                return;
            }
            env = AuditRunner::doneEnvelope(r);
            env["ok"] = true;
            reply(QString::fromUtf8(
                QJsonDocument(env).toJson(QJsonDocument::Compact)));
        });
}

// ANTS-7425 — the plain forwards to RemoteControl, one rcDelegate
// registration each; registerProjectScopedVerbs calls it first. Defined
// after that function, where the wiring tests look for a shared-list
// registration.
void registerRcForwards(ToolSink &sink, const RemoteControlGetter &rc);

}  // namespace

OffThreadHandler rcDelegate(RemoteControlGetter rc,
                     QJsonDocument (RemoteControl::*fn)(const QJsonObject &),
                     DispatchLane lane) {
    return OffThreadHandler{[rc = std::move(rc), fn](const QJsonObject &args) -> QString {
        RemoteControl *r = rc ? rc() : nullptr;
        if (!r) return QString::fromUtf8(kRcUnavailable);
        return QString::fromUtf8((r->*fn)(args).toJson(QJsonDocument::Compact));
    }, true, lane};
}

QString sourceToString(ants::ResolvedRoot::Source s) {
    using S = ants::ResolvedRoot::Source;
    switch (s) {
        case S::ExplicitMatch: return QStringLiteral("ExplicitMatch");
        case S::EmptyFallback: return QStringLiteral("EmptyFallback");
        case S::NoMatch:       return QStringLiteral("NoMatch");
        case S::Unresolvable:  return QStringLiteral("Unresolvable");
        case S::ServerCwd:     return QStringLiteral("ServerCwd");
    }
    return QStringLiteral("Unresolvable");  // -Wreturn-type
}

const QVector<QString> &terminalScopedVerbNames() {
    // § 2.3 — every handler that reads tab or terminal state. The terminal
    // registers all but get_session_info, which its pipeline answers inline.
    static const QVector<QString> names{
        QStringLiteral("colony_spawn"),
        QStringLiteral("get_cwd"),
        QStringLiteral("get_environment"),
        QStringLiteral("get_last_command"),
        QStringLiteral("get_scrollback"),
        QStringLiteral("get_session_info"),
        QStringLiteral("get_text"),
        QStringLiteral("last_selection"),
        QStringLiteral("recent_errors"),
        QStringLiteral("tab_list"),
        QStringLiteral("token_usage"),
    };
    return names;
}

void registerProjectScopedVerbs(ToolSink &sink, RemoteControlGetter rc,
                                RegistryHost host) {  // NOLINT(performance-unnecessary-value-param): once per process
    // ANTS-7425 — the plain forwards first; every registration below is a
    // handler written here.
    registerRcForwards(sink, rc);

    // ANTS-1351 — audit_run server-side runner. Inline in-flight gate
    // via ClaudeIntegration::verbInFlight* (§ 2.4 of v4 spec) — no
    // class abstraction; two consumers (this verb + indie_review_dispatch,
    // ANTS-1352) don't justify the helper class. ANTS-1397's
    // test_audit_partition was a designed third consumer but was never
    // wired — see that spec's INV-12 (corrected 2026-07-25).
    // caller_cwd is Required (ANTS-1404 contract registered in
    // callerCwdContractFor); dispatcher refuses upstream when absent.
    // ANTS-4682 — STAYS inline on the GUI thread, deliberately (ANTS-2132 § 5),
    // in runAuditRun above. Its job registry
    // is GUI-thread state and it builds its own worker, and the sweep touches
    // the tree: the § 5 hazard is NOT closed for this verb.
    // ANTS-2132 § 2.8 — it registers as a DeferredToolHandler, so the
    // synchronous branch replies from a completion slot instead of joining the
    // sweep on the GUI thread (ANTS-5035).
    sink.registerToolProvider("audit_run",
        ClaudeIntegration::CallerCwdContract::Required,
        [ci = host.ci](const QJsonObject &args,
                       const std::function<void(QString)> &reply) {
            runAuditRun(ci, args, reply);
        });
    // ANTS-3396 — audit_poll: read the in-memory async-audit job
    // registry. Read-only, cheap, never blocks. Required caller_cwd for
    // parity with audit_run (dispatcher refuses caller_cwd_required
    // upstream); under the claude.mcp_enabled master gate.
    // ANTS-4682 — STAYS. Same GUI-thread job registry as audit_run.
    sink.registerToolProvider("audit_poll",
        ClaudeIntegration::CallerCwdContract::Required,
        [=](const QJsonObject &args) -> QString {
            const QString jobId =
                args.value(QStringLiteral("job_id")).toString();
            if (jobId.isEmpty()) {
                QJsonObject env;
                env["ok"]    = false;
                env["code"]  = QStringLiteral("bad_args");
                env["error"] = QStringLiteral(
                    "audit_poll: job_id (non-empty string) is required");
                return QString::fromUtf8(
                    QJsonDocument(env).toJson(QJsonDocument::Compact));
            }
            // Resolve caller_cwd to the same canonical root the async
            // registration keyed on, so a poll only sees its own project's
            // jobs (cwd_bad on an unresolvable root).
            const QString callerCwd = args.value(
                QStringLiteral("caller_cwd")).toString();
            QString canon, badEnv;
            if (!resolveInflightCallerCwd(callerCwd, "audit_poll",
                                          &canon, &badEnv))
                return badEnv;
            const QJsonObject env =
                host.ci->auditJobPollEnvelope(jobId, canon);
            return QString::fromUtf8(
                QJsonDocument(env).toJson(QJsonDocument::Compact));
        });
    // ANTS-1397 — test_audit verb family. All five register the
    // Required caller_cwd contract (the spec's original "Optional"
    // design never shipped; ANTS-1397-test-audit-mcp-trio-skill.md INV-5 was corrected to match
    // this code, 2026-07-25). fold_in delegates to RoadmapFoldIn::*
    // engine entries directly (NOT MCP re-entry — INV-3).
    sink.registerToolProvider("test_audit_partition",
        ClaudeIntegration::CallerCwdContract::Required,
        ClaudeIntegration::OffThreadHandler{[](const QJsonObject &args) -> QString {
            TestAuditEngine::PartitionRequest req;
            req.callerCwd   = args.value(QStringLiteral("caller_cwd")).toString();
            req.scope       = args.value(QStringLiteral("scope")).toString();
            req.dimensions  = args.value(QStringLiteral("dimensions")).toString();
            if (args.value(QStringLiteral("chunk_size")).isDouble())
                req.chunkSize = args.value(QStringLiteral("chunk_size")).toInt();
            if (args.value(QStringLiteral("chunk_byte_budget")).isDouble())   // ANTS-7814
                // Bounded before the cast: a double past qint64 is undefined.
                req.chunkByteBudget = static_cast<qint64>(std::clamp(
                    args.value(QStringLiteral("chunk_byte_budget")).toDouble(), 0.0,
                    static_cast<double>(TestAuditEngine::kChunkByteBudgetMax)));
            if (args.value(QStringLiteral("offset")).isDouble())
                req.offset = args.value(QStringLiteral("offset")).toInt();
            if (args.value(QStringLiteral("limit")).isDouble())
                req.limit = args.value(QStringLiteral("limit")).toInt();
            const auto r = TestAuditEngine::partition(req);
            QJsonObject env;
            if (!r.ok) { env["ok"]=false; env["code"]=r.code; env["error"]=r.error;
                return QString::fromUtf8(QJsonDocument(env).toJson(QJsonDocument::Compact)); }
            env["ok"] = true;
            env["framework"]    = r.framework;
            // ANTS-1623 — polyglot signal. ANTS-7814 — always present, so a
            // caller naming it in `fields` is never told it is unmatched.
            env["additional_frameworks"] = r.additionalFrameworks;
            env["test_globs"]   = QJsonArray::fromStringList(r.testGlobs);
            env["total_files"]  = r.totalFiles;
            env["chunks_count"] = r.chunksCount;
            QJsonArray chunks;
            for (const auto &c : r.chunks) {
                QJsonObject co;
                co["id"]                  = c.id;
                co["paths"]               = QJsonArray::fromStringList(c.paths);
                // ANTS-1487: renamed from `dimension_hints` so callers can't
                // mistake "dimensions the pre-pass grep hit" for "dimensions
                // worth auditing". Full lane list is `dimensions_active` at
                // envelope level.
                co["pre_pass_dimensions"] = QJsonArray::fromStringList(c.prePassDimensions);
                chunks.append(co);
            }
            env["chunks"] = chunks;
            if (r.chunkByteBudget > 0)   // ANTS-4113
                env["chunk_byte_budget"] = static_cast<double>(r.chunkByteBudget);
            env["chunks_closed_by_bytes"] = r.chunksClosedByBytes;   // ANTS-7814
            env["dimensions_active"] = QJsonArray::fromStringList(r.dimensionsActive);
            // ANTS-4111 — a dimension left out of "auto" is reported, not
            // silently absent: a caller seeding from dimensions_active[] can see
            // that the taxonomy is wider than the default and why.
            if (!r.dimensionsSkipped.isEmpty()) {
                env["dimensions_skipped"] =
                    QJsonArray::fromStringList(r.dimensionsSkipped);
                QJsonObject why;
                for (auto it = r.skipReasonPerDimension.constBegin();
                     it != r.skipReasonPerDimension.constEnd(); ++it)
                    why[it.key()] = it.value();
                env["skip_reason_per_dimension"] = why;
            }
            QJsonObject prePass;
            for (auto it = r.prePassFindingsByChunk.constBegin();
                 it != r.prePassFindingsByChunk.constEnd(); ++it) {
                prePass[it.key()] = it.value();
            }
            // ANTS-2070 — the inlined pre-pass map is the envelope's bulk
            // (each chunk caps at 20 findings, but a 35-chunk suite still
            // overflowed the MCP tool-result token cap with 547 findings).
            // When the map would be large, omit it from the wire and flag
            // pre_pass_cached so the caller fetches per-chunk via
            // test_audit_brief — the full map stays in the partition cache
            // for that lookup, and pre_pass_chunk_ids below still advertises
            // which chunks carry findings.
            const QByteArray prePassJson =
                QJsonDocument(prePass).toJson(QJsonDocument::Compact);
            constexpr int kPrePassInlineCapBytes = 24 * 1024;
            const bool prePassOmittedBySize =
                prePassJson.size() > kPrePassInlineCapBytes;
            // ANTS-2096 — a paginated (page 2+) result keeps its pre-pass
            // map in the partition cache for test_audit_brief, but must NOT
            // inline it here: prePassCached signals "fetch per-chunk via
            // brief", so omit the wire map when cached, not only on size.
            if (!prePassOmittedBySize && !r.prePassCached)
                env["pre_pass_findings_by_chunk"] = prePass;
            // ANTS-1489 — echo the chunk-ID keyset at envelope level so
            // callers can decide which per-chunk briefs are worth
            // fetching without descending into the nested map.
            QJsonArray prePassChunkIds;
            for (auto it = r.prePassFindingsByChunk.constBegin();
                 it != r.prePassFindingsByChunk.constEnd(); ++it) {
                if (!it.value().isEmpty()) prePassChunkIds.append(it.key());
            }
            // Stable order — callers may iterate the array directly.
            QStringList idsSorted;
            for (const auto &v : prePassChunkIds) idsSorted.append(v.toString());
            std::sort(idsSorted.begin(), idsSorted.end());
            env["pre_pass_chunk_ids"] = QJsonArray::fromStringList(idsSorted);
            env["pre_pass_cached"] = r.prePassCached || prePassOmittedBySize;
            // ANTS-7871 — always present, like additional_frameworks: an
            // absent field reads as "not checked".
            env["pre_pass_omitted"] = prePassOmittedBySize;
            // ANTS-2070 — how big the omitted map was, so the caller knows to
            // fetch per-chunk via brief.
            if (prePassOmittedBySize)
                env["pre_pass_omitted_bytes"] = prePassJson.size();
            env["partition_token"] = r.partitionToken;
            env["offset"]    = r.offset;
            env["limit"]     = r.limit;
            env["total"]     = r.total;
            env["truncated"] = r.truncated;
            // ANTS-7814 — null on the last page rather than absent, as above.
            env["next_offset"] = r.nextOffset >= 0 ? QJsonValue(r.nextOffset)
                                                   : QJsonValue(QJsonValue::Null);
            env["byte_count"] = r.byteCount;
            return QString::fromUtf8(QJsonDocument(env).toJson(QJsonDocument::Compact));
        }});
    sink.registerToolProvider("test_audit_brief",
        ClaudeIntegration::CallerCwdContract::Required,
        ClaudeIntegration::OffThreadHandler{[](const QJsonObject &args) -> QString {
            TestAuditEngine::BriefRequest req;
            req.callerCwd       = args.value(QStringLiteral("caller_cwd")).toString();
            req.chunkId         = args.value(QStringLiteral("chunk_id")).toString();
            req.partitionToken  = args.value(QStringLiteral("partition_token")).toString();
            const auto r = TestAuditEngine::brief(req);
            QJsonObject env;
            if (!r.ok) { env["ok"]=false; env["code"]=r.code; env["error"]=r.error;
                return QString::fromUtf8(QJsonDocument(env).toJson(QJsonDocument::Compact)); }
            env = TestAuditEngine::briefReply(r);
            env["byte_count"] = r.byteCount;
            return QString::fromUtf8(QJsonDocument(env).toJson(QJsonDocument::Compact));
        }});
#ifdef ANTS_LUA_PLUGINS
    // ANTS-2093 — project_query: run an agent-supplied read-only Lua snippet
    // server-side and return only its result (the code-execution token-saver).
    // Lives entirely in ants_lua_lib (LuaEngine::projectQueryVerb) because
    // ants_core_lib's RemoteControl cannot see LuaEngine; the provider lambda
    // (chrome_lib, which links lua_lib) reads the gate + tuning from Config and
    // delegates. Registered only in ANTS_LUA_PLUGINS builds (verb absent
    // otherwise — clean drop-out, no dead refusal path). See docs/specs/ANTS-2093-sandboxed-server-side-query-verb.md.
    sink.registerToolProvider("project_query",
        ClaudeIntegration::CallerCwdContract::Required,
        ClaudeIntegration::OffThreadHandler{[=](const QJsonObject &args) -> QString {
            // ANTS-4682 — the three Config reads are GUI-thread-owned; the
            // snippet run they parameterise is not, and it walks the project
            // tree. Marshal the reads, run the verb on the worker: that is
            // what re-serialises this verb against the off-thread ones, which
            // is the hazard ANTS-2132 § 5 named and left open.
            const std::optional<ProjectQueryConfig> cfg =
                host.projectQueryConfig ? host.projectQueryConfig()
                                        : std::nullopt;
            // § 2.5 — refuse, never default. A default-constructed Cfg reads
            // the feature's own off switch as false, so the verb would report
            // "project_query is disabled" to a caller who had enabled it.
            if (!cfg) {
                QJsonObject env;
                env[QStringLiteral("ok")]    = false;
                env[QStringLiteral("code")]  = QStringLiteral("gui_read_refused");
                env[QStringLiteral("error")] = QStringLiteral(
                    "project_query: the settings read was refused because the "
                    "dispatcher is shutting down");
                return QString::fromUtf8(
                    QJsonDocument(env).toJson(QJsonDocument::Compact));
            }
            return QString::fromUtf8(QJsonDocument(LuaEngine::projectQueryVerb(
                    args, cfg->enabled, cfg->timeoutMs, cfg->capBytes))
                .toJson(QJsonDocument::Compact));
        }});
#endif

    // ANTS-1352 — indie_review_dispatch. Inline in-flight gate via
    // verbInFlight* (same pattern as audit_run); caller_cwd Required
    // per callerCwdContractFor; rate-limit tier Expensive.
    // ANTS-4682 — STAYS on the GUI thread, deliberately (ANTS-2132 § 5).
    // Unlike audit_run it is a plain handler, not a deferred one, and has no
    // async job mode: it joins its worker with wait(), so the window freezes
    // for the whole review (ANTS-3515).
    sink.registerToolProvider("indie_review_dispatch",
        ClaudeIntegration::CallerCwdContract::Required,
        [=](const QJsonObject &args) -> QString {
            if (!rc()) return QString::fromUtf8(kRcUnavailable);
            const QString callerCwd = args.value(
                QStringLiteral("caller_cwd")).toString();
            // ANTS-1833 — reject a non-existent root before it can
            // collapse the in-flight key (canon would be empty).
            QString canon, badEnv;
            if (!resolveInflightCallerCwd(callerCwd, "indie_review_dispatch",
                                          &canon, &badEnv))
                return badEnv;
            const qint64 existing =
                host.ci->verbInFlightTryAcquire(
                    QStringLiteral("indie_review_dispatch"), canon);
            if (existing >= 0) {
                QJsonObject env;
                env["ok"]               = false;
                env["code"]             = QStringLiteral("already_running");
                env["error"]            = QStringLiteral(
                    "indie_review_dispatch: a sweep is already in flight "
                    "for this project root; retry after it completes");
                env["running_since_ms"] = existing;
                env["retry_after_ms"]   = 30000;
                return QString::fromUtf8(
                    QJsonDocument(env).toJson(QJsonDocument::Compact));
            }
            // RAII: release on every exit path (incl. exception). indie-review-2026-05-21.
            const auto inFlightGuard = qScopeGuard([&, ci = host.ci] {
                ci->verbInFlightRelease(
                    QStringLiteral("indie_review_dispatch"), canon);
            });
            // ANTS-2104 — run the dispatch on a worker thread, exactly like
            // audit_run (ANTS-2103). cmdIndieReviewDispatch -> dispatchLanes
            // spins a local QNetworkAccessManager + QEventLoop (see
            // dispatchLanes in indiereviewdispatcher.cpp); on the main
            // thread that nested loop
            // reentrantly delivers MCP QLocalSocket read-notifications during
            // the multi-minute LLM sweep -> the same use-after-free SIGSEGV
            // class as audit_run. The nam/loop are locals, so they construct
            // on the worker; QThread::wait() is a join (no event pump), so no
            // foreign socket notification fires during the dispatch.
            // ANTS-5024 — the worker gets `canon`, resolved on this thread.
            // wait() parks the GUI thread, so a GUI-thread marshal from the
            // worker is never served and Ants hangs for good.
            QJsonDocument doc;
            {
                QThread *worker = QThread::create(
                    [&]() {
                        doc = rc()->cmdIndieReviewDispatch(args, canon);
                    });
                worker->start();
                worker->wait();
                delete worker;
            }
            QString out = QString::fromUtf8(
                doc.toJson(QJsonDocument::Compact));
            return out;
        });

    // ANTS-1360 — mcp_trace: read a slice of ClaudeIntegration's
    // ring buffer of last tool/call dispatches. Does NOT delegate
    // to RemoteControl — the ring lives inside ClaudeIntegration.
    // ANTS-4682 — STAYS. Reads ClaudeIntegration's trace ring; no project
    // file, so it is outside the § 5 hazard. `agent` also reads that helper's
    // transcript (ANTS-4937), and refuses without a caller_cwd.
    sink.registerToolProvider("mcp_trace",
        ClaudeIntegration::CallerCwdContract::ProcessGlobal,
        [ci = host.ci](const QJsonObject &args) -> QString {
            const quint64 since = static_cast<quint64>(
                args.value("since").toVariant().toLongLong());
            const int limit = args.value("limit").toInt(50);
            // ANTS-4937 — one helper agent's calls.
            const QString agent = args.value("agent").toString();
            QJsonObject refusal;
            QSet<QString> toolUses;
            if (!agent.isEmpty())
                toolUses = SessionCost::agentToolUses(
                    SessionCost::projectsDirs(),
                    args.value("caller_cwd").toString(), agent, &refusal);
            return QString::fromUtf8(
                QJsonDocument(refusal.isEmpty()
                                  ? ci->queryMcpTrace(since, limit,
                                                      agent.isEmpty() ? nullptr : &toolUses)
                                  : refusal)
                    .toJson(QJsonDocument::Compact));
        });

    // ANTS-1400 — caller_cwd_info diagnostic verb. Pure delegation to
    // ants::resolveCallerCwdRoot. No filesystem operations beyond the
    // canonicalisations the helper performs; no shell, no process.
    // The verb is intentionally classified Optional in
    // ClaudeIntegration::callerCwdContractFor so empty caller_cwd is
    // accepted (EmptyFallback is the legitimate "what would happen
    // without it?" question). See docs/specs/ANTS-1400-caller-cwd-info-mcp-diagnostic.md.
    sink.registerToolProvider("caller_cwd_info",
        ClaudeIntegration::CallerCwdContract::Optional,
        ClaudeIntegration::OffThreadHandler{[=](const QJsonObject &args) -> QString {
            const QString callerCwd =
                args.value(QStringLiteral("caller_cwd")).toString();
            const ants::ResolvedRoot rr =
                ants::resolveCallerCwdRoot(host.roots, callerCwd);
            QJsonObject env;
            env["ok"]           = true;
            env["source"]       = sourceToString(rr.source);
            env["resolved_cwd"] = rr.cwd;
            if (rr.tabIndex) env["tab_index"] = *rr.tabIndex;
            // ANTS-7941 — ants-mcpd has no tabs, so NoMatch says nothing
            // about the user's tabs there.
            if (rr.source == ants::ResolvedRoot::Source::NoMatch
                && RcGate::anchorFor(host.roots) == RcGate::Anchor::StartFolder)
                env["note"] = QStringLiteral(
                    "ants-mcpd has no tab list, so any caller_cwd you pass "
                    "reads NoMatch; its mutating verbs anchor on the folder "
                    "this session started in, not on a tab");
            return QString::fromUtf8(
                QJsonDocument(env).toJson(QJsonDocument::Compact));
        }});
}

namespace {

void registerRcForwards(ToolSink &sink, const RemoteControlGetter &rc) {
    // ANTS-1636 — find_sources. Project-scoped topic-to-files
    // discovery; reads under <caller_cwd>/src + <caller_cwd>/tests.
    // Required contract — refuses without caller_cwd at the dispatcher.
    sink.registerToolProvider("find_sources",
        ClaudeIntegration::CallerCwdContract::Required,
        rcDelegate(rc, &RemoteControl::cmdFindSources));

    // ANTS-3368 — co_change_family: every edit site of one settings field.
    sink.registerToolProvider("co_change_family",
        ClaudeIntegration::CallerCwdContract::Required,
        rcDelegate(rc, &RemoteControl::cmdCoChangeFamily));

    // ANTS-1244 surface — the tools below delegate to RemoteControl
    // cmd handlers so the IPC and MCP transports share verb logic.
    // ANTS-3422 — roadmap_query forwards `args` VERBATIM via the
    // shared rcDelegate factory (which passes the whole args object
    // straight to the cmd handler). This retires the hand-maintained
    // per-arg forward allowlist that silently dropped any new
    // verb-specific arg at the MCP boundary — the exact bug that
    // recurred five times (ANTS-1856 id / ANTS-1398
    // include_section_headers / ANTS-1437 mode / ANTS-1586
    // include_body / ANTS-3420 query + max_body_bytes /
    // include_section_etags / section_etag_match). cmdRoadmapQuery
    // already owns every arg's validation and reads each key
    // defensively (empty status→"all", empty section→full-file path,
    // empty/absent id/ids→list path, non-numeric offset/limit→bad_args),
    // so a verbatim forward is behaviour-preserving and no future
    // schema arg can be dropped here again.
    sink.registerToolProvider("roadmap_query",
        ClaudeIntegration::CallerCwdContract::Required,
        rcDelegate(rc, &RemoteControl::cmdRoadmapQuery));
    // ANTS-1424 — roadmap_log: append a new bullet to ROADMAP.md.
    // Required-contract gated at the dispatcher (ANTS-1404), so
    // absent caller_cwd refuses upstream before this lambda runs.
    sink.registerToolProvider("roadmap_log",
        ClaudeIntegration::CallerCwdContract::Required,
        rcDelegate(rc, &RemoteControl::cmdRoadmapLog));
    // ANTS-3855 — roadmap_migrate: the only production entry point into the
    // migration engine. Write op → Required contract (refuses absent
    // caller_cwd upstream, before the handler runs).
    sink.registerToolProvider("roadmap_migrate",
        ClaudeIntegration::CallerCwdContract::Required,
        rcDelegate(rc, &RemoteControl::cmdRoadmapMigrate, ClaudeIntegration::DispatchLane::Bulk));
    // ANTS-4622 — session_message: the cross-session mailbox. Required
    // contract on every op, read included: `inbox` and `ack` resolve the
    // CALLING project from caller_cwd, so an absent one has no mailbox to
    // read rather than a default one.
    sink.registerToolProvider("session_message",
        ClaudeIntegration::CallerCwdContract::Required,
        rcDelegate(rc, &RemoteControl::cmdSessionMessage));
    // ANTS-4908 — colony: which worker session holds which queued item.
    sink.registerToolProvider("colony",
        ClaudeIntegration::CallerCwdContract::Required,
        rcDelegate(rc, &RemoteControl::cmdColony));
    // ANTS-6310 — know_how: how-to facts any project writes and finds. Required
    // on every op: a read needs only a cwd that resolves, a write its project.
    sink.registerToolProvider("know_how",
        ClaudeIntegration::CallerCwdContract::Required,
        rcDelegate(rc, &RemoteControl::cmdKnowHow));
    // ANTS-5299 — run_trace: a review run records its trace-index row.
    // Required on every op, get included: the index lives under the
    // caller's project, and there is no default project to read.
    sink.registerToolProvider("run_trace",
        ClaudeIntegration::CallerCwdContract::Required,
        rcDelegate(rc, &RemoteControl::cmdRunTrace));
    // ANTS-5515 — dependency_inventory: what the project pins, read offline.
    // Required: it reads the caller's tracked files.
    sink.registerToolProvider("dependency_inventory",
        ClaudeIntegration::CallerCwdContract::Required,
        rcDelegate(rc, &RemoteControl::cmdDependencyInventory));

    // ANTS-6399 — ci_report: CI run history through gh. Bulk: a live call
    // holds its worker for up to 120 s.
    sink.registerToolProvider("ci_report",
        ClaudeIntegration::CallerCwdContract::Required,
        rcDelegate(rc, &RemoteControl::cmdCiReport, ClaudeIntegration::DispatchLane::Bulk));

    // ANTS-5347 — github_file: a file of a GitHub repository at a revision.
    // Bulk: it waits on the network, for up to two 20 s calls.
    sink.registerToolProvider("github_file",
        ClaudeIntegration::CallerCwdContract::Required,
        rcDelegate(rc, &RemoteControl::cmdGithubFile, ClaudeIntegration::DispatchLane::Bulk));

    // ANTS-5510 — version_check: lockstep against the project's bump recipe.
    // Required: the recipe and the files it lists resolve against the project.
    sink.registerToolProvider("version_check",
        ClaudeIntegration::CallerCwdContract::Required,
        rcDelegate(rc, &RemoteControl::cmdVersionCheck));
    // ANTS-1108 — version_bump: writes what version_check reads.
    sink.registerToolProvider("version_bump",
        ClaudeIntegration::CallerCwdContract::Required,
        rcDelegate(rc, &RemoteControl::cmdVersionBump));

    // ANTS-5502 — quotation_check: a review's quotations verified in one call.
    // Required: paths resolve against the caller's project root.
    sink.registerToolProvider("quotation_check",
        ClaudeIntegration::CallerCwdContract::Required,
        rcDelegate(rc, &RemoteControl::cmdQuotationCheck));
    sink.registerToolProvider("session_load",
        ClaudeIntegration::CallerCwdContract::Required,
        rcDelegate(rc, &RemoteControl::cmdSessionLoad, ClaudeIntegration::DispatchLane::Read));

    // ANTS-5698 — session_cost: a session's context rent, read from its
    // transcript. Required: the caller's cwd names the transcript folder.
    sink.registerToolProvider("session_cost",
        ClaudeIntegration::CallerCwdContract::Required,
        rcDelegate(rc, &RemoteControl::cmdSessionCost));
    // ANTS-4746 — session_returns: the helper-agent returns in a session's
    // transcript. Required: the caller's cwd names the transcript folder.
    sink.registerToolProvider("session_returns",
        ClaudeIntegration::CallerCwdContract::Required,
        rcDelegate(rc, &RemoteControl::cmdSessionReturns));
    // ANTS-5787 — function_sizes: the longest functions in given paths.
    // Required: paths resolve against the caller's project root.
    sink.registerToolProvider("function_sizes",
        ClaudeIntegration::CallerCwdContract::Required,
        rcDelegate(rc, &RemoteControl::cmdFunctionSizes));
    // ANTS-5602 — source_scrapes: the tests that read a file as text.
    // Required: the path and the test roots resolve against the caller's root.
    sink.registerToolProvider("source_scrapes",
        ClaudeIntegration::CallerCwdContract::Required,
        rcDelegate(rc, &RemoteControl::cmdSourceScrapes));
    // ANTS-5786 — comment_claims: comments whose claims can be checked.
    // Required: paths resolve against the caller's project root.
    sink.registerToolProvider("comment_claims",
        ClaudeIntegration::CallerCwdContract::Required,
        rcDelegate(rc, &RemoteControl::cmdCommentClaims));
    // ANTS-5785 — duplicate_blocks: code written out more than once.
    // Required: paths resolve against the caller's project root.
    sink.registerToolProvider("duplicate_blocks",
        ClaudeIntegration::CallerCwdContract::Required,
        rcDelegate(rc, &RemoteControl::cmdDuplicateBlocks));
    // ANTS-1548 — changelog_log: token-frugal Keep-a-Changelog writer.
    // Write op → Required contract (refuses absent caller_cwd upstream).
    sink.registerToolProvider("changelog_log",
        ClaudeIntegration::CallerCwdContract::Required,
        rcDelegate(rc, &RemoteControl::cmdChangelogLog));
    // ANTS-3533 — changelog_query: read-only structured CHANGELOG reader,
    // the symmetric read side of changelog_log. Required contract (read
    // verb, ANTS-1520). Opts into fields=/compact/etag/offload allowlists.
    sink.registerToolProvider("changelog_query",
        ClaudeIntegration::CallerCwdContract::Required,
        rcDelegate(rc, &RemoteControl::cmdChangelogQuery));
    // ANTS-7344 — the six file readers below run on the Read lane's pool, so
    // one long search does not hold up a read. Each body reads no
    // RemoteControl state but the root provider and two test-only
    // overrides (ANTS-2132 § 2.11, INV-24).
    // ANTS-2144 — off the socket thread: cmdWorkspaceSearch blocks on
    // rg.waitForFinished(), which starved the QLocalSocket notifier and
    // tripped concurrent verbs into a -32000 transport timeout. caller_cwd
    // is Required here, so the off-thread path never reaches the
    // focused-tab fallback.
    sink.registerToolProvider("workspace_search",
        ClaudeIntegration::CallerCwdContract::Required,
        rcDelegate(rc, &RemoteControl::cmdWorkspaceSearch, ClaudeIntegration::DispatchLane::Read));
    // ANTS-3716 — cited_by. Off the socket thread for the same reason
    // workspace_search is, and more so: it runs ONE rg per anchor, up to 64 of
    // them, each blocking on waitForFinished(). caller_cwd is Required, so the
    // off-thread path never reaches the focused-tab fallback.
    sink.registerToolProvider("cited_by",
        ClaudeIntegration::CallerCwdContract::Required,
        rcDelegate(rc, &RemoteControl::cmdCitedBy, ClaudeIntegration::DispatchLane::Read));
    sink.registerToolProvider("file_outline",
        ClaudeIntegration::CallerCwdContract::Required,
        rcDelegate(rc, &RemoteControl::cmdFileOutline, ClaudeIntegration::DispatchLane::Read));
    // ANTS-4398 — mutation_probe. Each mutation runs a full test command, so
    // a batch is seconds-to-minutes; ANTS-2132 dispatches it off the GUI
    // thread, so the window keeps painting for the duration. ANTS-5096 — on
    // the Bulk lane, so the session's other verbs do not queue behind it. It
    // shares no in-memory state with the Shared lane beyond m_roots.
    sink.registerToolProvider("mutation_probe",
        ClaudeIntegration::CallerCwdContract::Required,
        rcDelegate(rc, &RemoteControl::cmdMutationProbe, ClaudeIntegration::DispatchLane::Bulk));
    sink.registerToolProvider("command_history",
        ClaudeIntegration::CallerCwdContract::Required,
        rcDelegate(rc, &RemoteControl::cmdCommandHistory, ClaudeIntegration::DispatchLane::Read));
    // ANTS-1855 — read_log: filter a log file (debug log or caller_cwd path).
    sink.registerToolProvider("read_log",
        ClaudeIntegration::CallerCwdContract::Required,
        rcDelegate(rc, &RemoteControl::cmdReadLog, ClaudeIntegration::DispatchLane::Read));
    // ANTS-2021 — read_region: line-range / symbol-body slice of a project file.
    sink.registerToolProvider("read_region",
        ClaudeIntegration::CallerCwdContract::Required,
        rcDelegate(rc, &RemoteControl::cmdReadRegion, ClaudeIntegration::DispatchLane::Read));
    // ANTS-2219 — read_regions: batched multi-selector read (read-side mirror
    // of apply_edits). Per-item etag → individual 304; shared max_bytes budget.
    sink.registerToolProvider("read_regions",
        ClaudeIntegration::CallerCwdContract::Required,
        rcDelegate(rc, &RemoteControl::cmdReadRegions, ClaudeIntegration::DispatchLane::Read));
    // ANTS-2094 — read_spill: re-read an offloaded result by its handle.
    // caller_cwd Optional — the spill store is global/content-addressed,
    // not project-scoped.
    sink.registerToolProvider("read_spill",
        ClaudeIntegration::CallerCwdContract::Optional,
        rcDelegate(rc, &RemoteControl::cmdReadSpill));
    // ANTS-2022 — apply_edits: atomic-per-file batch of {path, old, new} edits.
    sink.registerToolProvider("apply_edits",
        ClaudeIntegration::CallerCwdContract::Required,
        rcDelegate(rc, &RemoteControl::cmdApplyEdits));
    // ANTS-1637 — codebase_index: pre-computed project structural map.
    sink.registerToolProvider("codebase_index",
        ClaudeIntegration::CallerCwdContract::Required,
        rcDelegate(rc, &RemoteControl::cmdCodebaseIndex));
    // ANTS-2139 — docs_index: pre-computed project documentation map.
    sink.registerToolProvider("docs_index",
        ClaudeIntegration::CallerCwdContract::Required,
        rcDelegate(rc, &RemoteControl::cmdDocsIndex));
    // ANTS-3601 — doc_integrity: deterministic dead-anchor / broken-link / TOC checks.
    sink.registerToolProvider("doc_integrity",
        ClaudeIntegration::CallerCwdContract::Required,
        rcDelegate(rc, &RemoteControl::cmdDocIntegrity));
    // ANTS-3636 — doc_citations: resolve a doc's path:line citations, return the text.
    sink.registerToolProvider("doc_citations",
        ClaudeIntegration::CallerCwdContract::Required,
        rcDelegate(rc, &RemoteControl::cmdDocCitations));
    // ANTS-3661 — doc_symbols: resolve the identifiers a doc asserts exist.
    sink.registerToolProvider("doc_symbols",
        ClaudeIntegration::CallerCwdContract::Required,
        rcDelegate(rc, &RemoteControl::cmdDocSymbols));
    // ANTS-3662 — spec_lint: the greppable half of the spec-format contract.
    sink.registerToolProvider("spec_lint",
        ClaudeIntegration::CallerCwdContract::Required,
        rcDelegate(rc, &RemoteControl::cmdSpecLint));
    // ANTS-4108 — spec_conformance: run a spec's own patterns against the
    // examples beside them (spec_lint's executable sibling).
    sink.registerToolProvider("spec_conformance",
        ClaudeIntegration::CallerCwdContract::Required,
        rcDelegate(rc, &RemoteControl::cmdSpecConformance));
    // ANTS-3660 — doc_dedup: the same passage written twice.
    sink.registerToolProvider("doc_dedup",
        ClaudeIntegration::CallerCwdContract::Required,
        rcDelegate(rc, &RemoteControl::cmdDocDedup));
    // ANTS-3663 — doc_lint: the six deterministic doc checkers in one call.
    sink.registerToolProvider("doc_lint",
        ClaudeIntegration::CallerCwdContract::Required,
        rcDelegate(rc, &RemoteControl::cmdDocLint));
    // ANTS-2161 — project_settings: detect layout + create/update .ants/project.json.
    sink.registerToolProvider("project_settings",
        ClaudeIntegration::CallerCwdContract::Required,
        rcDelegate(rc, &RemoteControl::cmdProjectSettings));
    // ANTS-1961 / ANTS-1962 — cross-session feedback-file read + write.
    sink.registerToolProvider("feedback_query",
        ClaudeIntegration::CallerCwdContract::Required,
        rcDelegate(rc, &RemoteControl::cmdFeedbackQuery));
    sink.registerToolProvider("feedback_log",
        ClaudeIntegration::CallerCwdContract::Required,
        rcDelegate(rc, &RemoteControl::cmdFeedbackLog));
    // ANTS-2129 — audit_falsepos_log: write side of the false-positive ledger.
    sink.registerToolProvider("audit_falsepos_log",
        ClaudeIntegration::CallerCwdContract::Required,
        rcDelegate(rc, &RemoteControl::cmdAuditFalseposLog));
    // ANTS-1713 — audit_dismiss: write side of the fingerprint-keyed
    // learned-FP ledger (ANTS-1708 shipped the ledger + the GUI recording
    // path; this lets a CC session record the verdict it just reasoned to).
    sink.registerToolProvider("audit_dismiss",
        ClaudeIntegration::CallerCwdContract::Required,
        rcDelegate(rc, &RemoteControl::cmdAuditDismiss));
    sink.registerToolProvider("git_state",
        ClaudeIntegration::CallerCwdContract::Required,
        rcDelegate(rc, &RemoteControl::cmdGitState));
    sink.registerToolProvider("subsystem",
        ClaudeIntegration::CallerCwdContract::Required,
        rcDelegate(rc, &RemoteControl::cmdSubsystem));
    sink.registerToolProvider("last_audit_summary",
        ClaudeIntegration::CallerCwdContract::Required,
        rcDelegate(rc, &RemoteControl::cmdLastAuditSummary));

    // ANTS-1309 + ANTS-1308 — spec-aware token-savers. spec_query
    // returns one spec's parsed {title, status, kind, invariants[]};
    // invariant_check scans docs/specs/*.md for specs that mention
    // any path in `files[]` and returns their invariant lists.
    // Both MCP-only.
    sink.registerToolProvider("spec_query",
        ClaudeIntegration::CallerCwdContract::Required,
        rcDelegate(rc, &RemoteControl::cmdSpecQuery));
    // ANTS-1963 — spec_log: write the three recurring spec mutations.
    sink.registerToolProvider("spec_log",
        ClaudeIntegration::CallerCwdContract::Required,
        rcDelegate(rc, &RemoteControl::cmdSpecLog));
    sink.registerToolProvider("invariant_check",
        ClaudeIntegration::CallerCwdContract::Required,
        rcDelegate(rc, &RemoteControl::cmdInvariantCheck));

    // ANTS-1306 + ANTS-1307 — task-start context composers.
    // task_priors bundles matching specs + ROADMAP cards + recent
    // commits + ADRs for a free-text task description; project_conventions
    // returns the task_type-scoped convention subset. Both MCP-only.
    // See docs/specs/ANTS-1306-task-priors-mcp-bundled-context.md and docs/specs/ANTS-1307-project-conventions-mcp-compact.md.
    sink.registerToolProvider("task_priors",
        ClaudeIntegration::CallerCwdContract::Required,
        rcDelegate(rc, &RemoteControl::cmdTaskPriors));
    sink.registerToolProvider("project_conventions",
        ClaudeIntegration::CallerCwdContract::Required,
        rcDelegate(rc, &RemoteControl::cmdProjectConventions));

    // ANTS-1299 + ANTS-1300 — build/test cache MCP tools. Both
    // are op-dispatched (op=read | op=record) and write to
    // <project>/.audit_cache/. MCP-only. See docs/specs/ANTS-1299-build-status-mcp-cached-build.md
    // and docs/specs/ANTS-1300-test-results-mcp-last-test.md.
    sink.registerToolProvider("build_status",
        ClaudeIntegration::CallerCwdContract::Required,
        rcDelegate(rc, &RemoteControl::cmdBuildStatus));
    sink.registerToolProvider("test_results",
        ClaudeIntegration::CallerCwdContract::Required,
        rcDelegate(rc, &RemoteControl::cmdTestResults));

    // ANTS-1302 — focused_test. Runs only the ctest subset touching the
    // changed files (via tests/coverage-map.json), returns the
    // test_results envelope. Expensive (shells out to ctest), MCP-only.
    // See docs/specs/ANTS-1302-focused-test-mcp-run-only.md.
    // ANTS-5096 — on the Bulk lane for the same reason as mutation_probe:
    // a ctest run holds its worker up to timeout_sec (default 300 s).
    sink.registerToolProvider("focused_test",
        ClaudeIntegration::CallerCwdContract::Required,
        rcDelegate(rc, &RemoteControl::cmdFocusedTest, ClaudeIntegration::DispatchLane::Bulk));

    // ANTS-3745 — build_target_for. Which target owns a source, read from
    // CMakeLists.txt, plus the build and ctest lines that follow. Read-only
    // and static — the opposite cost profile to focused_test above, which is
    // why it is its own verb rather than an op on it.
    sink.registerToolProvider("build_target_for",
        ClaudeIntegration::CallerCwdContract::Required,
        rcDelegate(rc, &RemoteControl::cmdBuildTargetFor));

    // ANTS-1303 — find_definition + find_caller. Tree-wide regex symbol
    // scanner (no LSP). Both take {symbol, caller_cwd, lang?,
    // max_results?} and delegate to SymbolQuery via RemoteControl.
    // MCP-only conceptually; also reachable via the IPC dispatch verbs
    // find-definition / find-caller. See docs/specs/ANTS-1303-find-definition-find-caller-mcp.md.
    sink.registerToolProvider("find_definition",
        ClaudeIntegration::CallerCwdContract::Required,
        rcDelegate(rc, &RemoteControl::cmdFindDefinition));
    sink.registerToolProvider("find_caller",
        ClaudeIntegration::CallerCwdContract::Required,
        rcDelegate(rc, &RemoteControl::cmdFindCaller));

    // ANTS-1305 — similar_code. Tree-wide shape matcher: reuses the
    // FileOutline extractor + ranks signatures by token-set Jaccard
    // similarity to a free-text {shape, caller_cwd, lang?, max_results?}
    // query. Delegates to SimilarCode via RemoteControl. MCP-only
    // conceptually; also reachable via the IPC dispatch verb
    // similar-code. See docs/specs/ANTS-1305-similar-code-mcp-pattern-matcher.md.
    sink.registerToolProvider("similar_code",
        ClaudeIntegration::CallerCwdContract::Required,
        rcDelegate(rc, &RemoteControl::cmdSimilarCode));

    // ANTS-1112 — the `indie_review_*` tools. Each handler resolves
    // the project from caller_cwd (CallerCwdContract::Required). Each
    // delegates to RemoteControl's
    // cmdIndieReview* methods, mirroring the ANTS-1253 registry shape.
    // ANTS-7344 — on the Bulk lane: counting every lane's lines can read a
    // whole large tree.
    sink.registerToolProvider("indie_review_partition",
        ClaudeIntegration::CallerCwdContract::Required,
        rcDelegate(rc, &RemoteControl::cmdIndieReviewPartition, ClaudeIntegration::DispatchLane::Bulk));
    sink.registerToolProvider("indie_review_corroborate",
        ClaudeIntegration::CallerCwdContract::Required,
        rcDelegate(rc, &RemoteControl::cmdIndieReviewCorroborate));

    // ANTS-1289 — verify_changes. It shells out to per-gate build/test
    // commands (verifyengine.cpp waitForFinished), which would freeze the GUI
    // for the gate timeout; ANTS-2132 dispatches it off the GUI thread.
    // ANTS-7344 — on its own lane: its trust prompt may wait minutes for the
    // user (ANTS-5464), and no other verb should wait with it.
    sink.registerToolProvider("verify_changes",
        ClaudeIntegration::CallerCwdContract::Required,
        rcDelegate(rc, &RemoteControl::cmdVerifyChanges, ClaudeIntegration::DispatchLane::Verify));

    // ANTS-1319 — cold_eyes_*. Each handler delegates to
    // RemoteControl::cmdColdEyes*.
    sink.registerToolProvider("cold_eyes_partition",
        ClaudeIntegration::CallerCwdContract::Required,
        rcDelegate(rc, &RemoteControl::cmdColdEyesPartition));
    sink.registerToolProvider("cold_eyes_brief",
        ClaudeIntegration::CallerCwdContract::Required,
        rcDelegate(rc, &RemoteControl::cmdColdEyesBrief));

    // ANTS-1283 — session_memory KV.
    sink.registerToolProvider("session_memory",
        ClaudeIntegration::CallerCwdContract::Required,
        rcDelegate(rc, &RemoteControl::cmdSessionMemory));

    // ANTS-1723 — workflow_state: superpowers skill step/phase store.
    sink.registerToolProvider("workflow_state",
        ClaudeIntegration::CallerCwdContract::Required,
        rcDelegate(rc, &RemoteControl::cmdWorkflowState));

    // ANTS-1883 — session_orient: bundle of current_state +
    // project_layout + roadmap_query (section_index, active).
    sink.registerToolProvider("session_orient",
        ClaudeIntegration::CallerCwdContract::Required,
        rcDelegate(rc, &RemoteControl::cmdSessionOrient));

    // ANTS-1430 — project_layout pre-cache.
    sink.registerToolProvider("project_layout",
        ClaudeIntegration::CallerCwdContract::Required,
        rcDelegate(rc, &RemoteControl::cmdProjectLayout));
}

}  // namespace

}  // namespace mcp
