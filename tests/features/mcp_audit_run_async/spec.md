# Feature test — ANTS-3396 opt-in async `audit_run` + `audit_poll`

Contract mirror of `docs/specs/ANTS-3396-opt-async-audit-run-job.md` in test-anchor form. Label
`features` (added to the `test_claude` bundle).

Wiring is verified by source-grep against the `audit_run` handler
(`runAuditRun`, `src/mcptoolregistry.cpp`) and the `ClaudeIntegration`
sources; the job-registry behaviour is
exercised directly against a `ClaudeIntegration` instance (the registry
methods are pure QHash/QMutex — no event loop needed).

| INV | Test | What it pins |
|-----|------|--------------|
| 1 | `Inv1SyncPathUnchanged` | scoped to `runAuditRun`, the `audit_run` handler, and `startAuditWorker`, the helper both its branches start their worker through (ANTS-6882): no `wait()` in either, each branch calls the helper, the helper connects a `QThread::finished` completion slot, and the synchronous branch's completion replies, so it replies later instead of joining (ANTS-2132 § 2.8, INV-16). The async branch is guarded by `args...("async").toBool()`. |
| 2 | `Inv2AsyncBranchNoJoin` | the async branch returns `{ok, async:true, job_id, status:"running", poll_with:"audit_poll"}` without a `wait()` between register and return. |
| 3 | `Inv3RegistryRunningThenDone` | `auditJobRegister` → poll `running`; `auditJobComplete` (done) → poll `done` with `cache_path` + counts; error → `status:"error"`; cache-write failure falls back to `r.sarifPath`. |
| 3 | `Inv3DoneCarriesTheSyncFields` | (ANTS-6221) the poll's `done` reply carries every field `AuditRunner::doneEnvelope` builds for the synchronous reply, plus `incomplete_tools` always and the `sarif_path` fallback for `cache_path`. |
| 4 | `Inv4RegistryBoundAndExpiry` | ≥ 16 terminal jobs → size ≤ 16, oldest evicted, evicted id polls `expired` with a `last_audit_summary` hint; all-running saturation → `auditJobRegister` returns empty (→ `too_many_jobs`). |
| 5 | `Inv5QueuedCompletionAndGuardDismiss` | the completion uses `Qt::QueuedConnection`; the async branch calls `inFlightGuard.dismiss()`; the registry is mutated under `m_auditJobsMutex`. |
| 8 | `Inv8RefusalWiring` | `audit_poll` registered `Required` in `callerCwdContractFor`; `bad_args` on missing `job_id`; `too_many_jobs` literal on the async saturation path. |
| 9 | `Inv9NoNewConfigKey` | neither path reads a new `claude.*` config key. |
| 10 | `Inv10WorkerFreesItself` | (ANTS-5080) `startAuditWorker` connects the worker's `QThread::finished` to its own `QObject::deleteLater`, and the completion slot whose context is `ClaudeIntegration` does not touch `worker`. Before this the worker was freed only inside that slot, so a `ClaudeIntegration` destroyed mid-sweep severed the connection and the thread was never freed. |

The full async→poll→done cycle against a real sweep is CI-gated (skipped
when the toolchain is absent) and is not part of this unconditional
source-grep + registry-bound coverage.

ANTS-8074: an exception escaping the audit worker becomes a `handler_failed`
result (`Ants8074WorkerExceptionBecomesARefusal`).

ANTS-8080: a `server_busy` job polls with the synchronous reply's
`retry_after_ms` (`Ants8080ABusyRefusalSaysWhenToRetry`), and
`verbInFlightTryAcquire` answers a held slot with how long its run has been
going (`Ants8080AHeldSlotSaysHowLong`).
