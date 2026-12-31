// ANTS-6310 TU 28/31 — Project folder resolution for know_how and command_history. The stores
// own the queries and the replies. The know_how schema test checks the
// arguments read here and in knowhowstore.cpp.

#include "remotecontrol.h"

#include "commandledger.h"
#include "knowhowstore.h"
#include "mcprefusal.h"
#include "projectsettings.h"
#include "resolvedroot.h"
#include "roadmapstore.h"

namespace {

QJsonDocument refuse(const char *code, const QString &message) {
    return QJsonDocument(mcp::refusal(QString::fromLatin1(code),
                                      QStringLiteral("know_how: ") + message));
}

}  // namespace

QJsonDocument RemoteControl::cmdCommandHistory(const QJsonObject &req) {
    if (req.value("caller_cwd").toString().trimmed().isEmpty())
        return QJsonDocument(mcp::refusal("caller_cwd_required", "command_history: provide caller_cwd."));
    QJsonObject refusal;
    const QString root = ants::requiredCallerCwd(m_roots, req, QStringLiteral("command_history"), &refusal);
    if (root.isEmpty())
        return QJsonDocument(mcp::refusal("no_project", "command_history: choose an existing project folder."));
    return QJsonDocument(CommandLedger::history(CommandLedger::defaultPath(), root, req));
}

QJsonDocument RemoteControl::cmdKnowHow(const QJsonObject &req) {
    QJsonObject refusal;
    const QString cwd =
        ants::requiredCallerCwd(m_roots, req, QStringLiteral("know_how"), &refusal);
    if (cwd.isEmpty())
        return QJsonDocument(refusal);

    const QString op = req.value(QStringLiteral("op")).toString(QStringLiteral("find"));
    if (!KnowHowStore::isOp(op))
        return refuse("bad_mode",
                      QStringLiteral("unknown op \"%1\": expected find, get, list, add, update, "
                                     "retire or purge").arg(op));

    // § 4.3 — reads open no roadmap store. Deliberately NOT registerProject(),
    // which would register any root it is handed.
    QString author;
    if (KnowHowStore::isWriteOp(op)) {
        RoadmapStore store(RoadmapStore::defaultPath());
        QString err;
        if (!store.open(&err))
            return refuse("io_error",
                          QStringLiteral("cannot open the roadmap store, so the author is "
                                         "unknown: %1").arg(err));
        const auto project = store.projectIdContaining(ProjectSettings::repoRootOf(cwd), &err);
        const auto row = project ? store.readProject(*project, &err) : std::nullopt;
        if (!row)
            return refuse("no_project",
                          QStringLiteral("\"%1\" is not inside a project registered in the "
                                         "roadmap store, so it cannot write. Run roadmap_migrate "
                                         "first.").arg(cwd));
        author = row->exportSlug;
    }
    return QJsonDocument(KnowHowStore(KnowHowStore::defaultPath()).run(op, req, author));
}
