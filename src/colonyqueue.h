// ANTS-4908 — the rules of Colony's work queue: which worker holds which roadmap
// item. Contract: docs/specs/ANTS-4908-colony-work-queue.md.
//
// One function per `op` of the `colony` verb, and requireQueued() for
// `colony_spawn`. An op returns the verb's reply: an ok:true object, or an
// mcp::refusal. A writing op reads, decides and writes in
// one store transaction, so two workers never both win one task.
//
// `owner` is the calling worker's worktree root; `now` is UTC. Which caller may
// use which op is the verb's to check (src/remotecontrol_colony.cpp).
#pragma once

#include <QDateTime>
#include <QJsonObject>
#include <QJsonValue>
#include <QString>

class RoadmapStore;

namespace ColonyQueue {

// A claim whose last heartbeat is older than this is shown as stale.
inline constexpr int kStaleAfterSec = 900;
// A heartbeat sooner than this after the last writes nothing: every store write
// makes the other processes re-read their cached roadmap.
inline constexpr int kHeartbeatMinSec = 60;
inline constexpr int kRecordMaxBytes = 64 * 1024;
inline constexpr int kLaneMaxPaths = 500;

// `lane` is the request's value: a list of project-relative paths.
QJsonObject queue(RoadmapStore &store, qint64 projectId, const QString &id,
                  const QJsonValue &lane, const QDateTime &now);
// An empty `id` takes the task queued longest.
QJsonObject claim(RoadmapStore &store, qint64 projectId, const QString &owner,
                  const QString &id, const QDateTime &now);
QJsonObject heartbeat(RoadmapStore &store, qint64 projectId, const QString &owner,
                      const QString &id, const QDateTime &now);
// `request` holds outcome, summary, commit and changes.
QJsonObject report(RoadmapStore &store, qint64 projectId, const QString &owner,
                   const QString &id, const QJsonObject &request);
// An empty `owner` is the orchestrator, who may release a task in any state.
QJsonObject release(RoadmapStore &store, qint64 projectId, const QString &owner,
                    const QString &id, const QString &reason, const QDateTime &now);
QJsonObject remove(RoadmapStore &store, qint64 projectId, const QString &id);
// Reads only. The refusal when `id` is not a task waiting for a worker; empty
// when it is, with the id as the store holds it in `*storedId`.
QJsonObject requireQueued(const RoadmapStore &store, qint64 projectId, const QString &id,
                          QString *storedId);
// An empty `id` lists every record; one gives that record whole.
QJsonObject list(RoadmapStore &store, qint64 projectId, const QString &id,
                 const QDateTime &now);

}  // namespace ColonyQueue
