// ANTS-4908 TU 31/31 — the `colony` verb: who holds which queued roadmap item.
// Contract: docs/specs/ANTS-4908-colony-work-queue.md § 2.3.
//
// Thin by design: the rules are ColonyQueue's (src/colonyqueue.h). This file
// resolves the caller to a project and a role, checks the role may use the op,
// and reads the clock once.

#include "remotecontrol.h"
#include "remotecontrol_internal.h"

#include "colonyqueue.h"
#include "gitrepo.h"
#include "mcprefusal.h"
#include "projectsettings.h"   // repoRootOf
#include "resolvedroot.h"
#include "roadmapstore.h"

#include <QDateTime>
#include <QDir>
#include <QStringList>

using namespace rcdetail;  // ANTS-3833

namespace rcdetail {

ColonyCaller colonyCaller(const QString &cwd) {
    ColonyCaller c;
    c.cwd = cwd;
    c.root = GitRepo::rootOf(cwd);
    if (!c.root.isEmpty())
        c.mainRoot = GitRepo::linkedMainCheckout(c.root);
    return c;
}

std::optional<qint64> colonyProject(const RoadmapStore &store, const ColonyCaller &caller,
                                    const QString &verb, QJsonObject *refusal) {
    // A worker's folder inside its checkout is the same folder in the main one.
    const QString place = caller.isWorker()
        ? QDir(caller.mainRoot).filePath(QDir(caller.root).relativeFilePath(caller.cwd))
        : caller.cwd;
    QString err;
    auto project = store.projectIdContaining(ProjectSettings::repoRootOf(place), &err);
    if (!project && err.isEmpty() && caller.isWorker())   // a folder only this branch has
        project = store.projectIdContaining(caller.mainRoot, &err);
    if (project)
        return project;
    *refusal = !err.isEmpty()
        ? mcp::refusal(QStringLiteral("store_failed"),
                       QStringLiteral("%1: %2. Nothing changed; call again.").arg(verb, err))
        : mcp::refusal(QStringLiteral("project_not_registered"),
                       QStringLiteral("%1: \"%2\" is in no project the roadmap store holds. Run "
                                      "roadmap_migrate in the main checkout first.")
                           .arg(verb, caller.cwd));
    return std::nullopt;
}

}  // namespace rcdetail

namespace {

QJsonDocument refuse(const char *code, const QString &message) {
    return QJsonDocument(mcp::refusal(QLatin1String(code), QStringLiteral("colony: ") + message));
}

}  // namespace

QJsonDocument RemoteControl::cmdColony(const QJsonObject &req) {
    QJsonObject refusal;
    const QString cwd =
        ants::requiredCallerCwd(m_roots, req, QStringLiteral("colony"), &refusal);
    if (cwd.isEmpty())
        return QJsonDocument(refusal);

    const QString op = req.value(QStringLiteral("op")).toString(QStringLiteral("list"));
    static const QStringList kOrchestratorOps{QStringLiteral("queue"), QStringLiteral("remove")};
    static const QStringList kWorkerOps{QStringLiteral("claim"), QStringLiteral("heartbeat"),
                                        QStringLiteral("report")};
    static const QStringList kSharedOps{QStringLiteral("release"), QStringLiteral("list")};
    if (!(kOrchestratorOps + kWorkerOps + kSharedOps).contains(op))
        return refuse("bad_mode",
                      QStringLiteral("unknown op \"%1\" — expected list, queue, claim, heartbeat, "
                                     "report, release or remove").arg(op));

    // A worker is a caller in a linked git worktree. Its task belongs to the
    // main checkout's project, and its root names it as owner.
    const ColonyCaller caller = colonyCaller(cwd);
    const bool worker = caller.isWorker();
    if (worker && kOrchestratorOps.contains(op))
        return refuse("worktree_write",
                      QStringLiteral("\"%1\" is the orchestrator's; a worker leaves the queue "
                                     "to it. Nothing changed.").arg(op));
    if (!worker && kWorkerOps.contains(op))
        return refuse("not_a_worktree",
                      QStringLiteral("\"%1\" is a worker's: call it from the task's own git "
                                     "worktree. Nothing changed.").arg(op));

    // A number here would read as an absent id, and claim takes any task then.
    for (const char *key : {"id", "reason"})
        if (const QJsonValue v = req.value(QLatin1String(key)); !v.isUndefined() && !v.isString())
            return refuse("bad_args",
                          QStringLiteral("\"%1\" must be a string").arg(QLatin1String(key)));
    const QString id = req.value(QStringLiteral("id")).toString();
    if (id.isEmpty() && op != QLatin1String("list") && op != QLatin1String("claim"))
        return refuse("missing_field", QStringLiteral("\"%1\" needs \"id\"").arg(op));

    QString err;
    RoadmapStore store(RoadmapStore::defaultPath());
    if (!store.open(&err))
        return refuse("store_failed",
                      QStringLiteral("cannot open the roadmap store: %1. Nothing changed; call "
                                     "again.").arg(err));
    const auto project = colonyProject(store, caller, QStringLiteral("colony"), &refusal);
    if (!project)
        return QJsonDocument(refusal);

    const QString owner = worker ? QFileInfo(caller.root).canonicalFilePath() : QString();
    const QDateTime now = QDateTime::currentDateTimeUtc();
    QJsonObject reply;
    if (op == QLatin1String("queue"))
        reply = ColonyQueue::queue(store, *project, id, req.value(QStringLiteral("lane")), now);
    else if (op == QLatin1String("claim"))
        reply = ColonyQueue::claim(store, *project, owner, id, now);
    else if (op == QLatin1String("heartbeat"))
        reply = ColonyQueue::heartbeat(store, *project, owner, id, now);
    else if (op == QLatin1String("report"))
        reply = ColonyQueue::report(store, *project, owner, id, req);
    else if (op == QLatin1String("release"))
        reply = ColonyQueue::release(store, *project, owner, id,
                                     req.value(QStringLiteral("reason")).toString(), now);
    else if (op == QLatin1String("remove"))
        reply = ColonyQueue::remove(store, *project, id);
    else
        reply = ColonyQueue::list(store, *project, id, now);
    return QJsonDocument(reply);
}
