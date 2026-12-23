// Feature-conformance test for ANTS-4908 INV-6 — which caller may use which op
// of the `colony` verb, and whose name a claim carries.
// Contract: docs/specs/ANTS-4908-colony-work-queue.md (pointer: spec.md here).

#include "../../_support/xdg_guard.h"

#include "remotecontrol.h"
#include "roadmapstore.h"

#include <gtest/gtest.h>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QString>
#include <QTemporaryDir>

namespace {

std::string dump(const QJsonObject &o) {
    return QJsonDocument(o).toJson(QJsonDocument::Compact).toStdString();
}
std::string code(const QJsonObject &r) {
    return r.value(QStringLiteral("code")).toString().toStdString();
}

bool writeFile(const QString &path, const QString &text) {
    QDir().mkpath(QFileInfo(path).path());
    QFile f(path);
    return f.open(QIODevice::WriteOnly) && f.write(text.toUtf8()) == text.toUtf8().size();
}

// A registered project with one item, and a linked worktree of it as git
// writes one: each side's file names the other.
struct Sandbox {
    QTemporaryDir tmp;
    ants_test::XdgGuard guard;
    QString root, worktree;

    // A second folder of the same repository, as `git worktree add` makes one.
    QString addWorktree(const QString &name) {
        const QString wt = tmp.filePath(QStringLiteral("proj-colony/") + name);
        const QString admin = root + QStringLiteral("/.git/worktrees/") + name;
        if (!QDir().mkpath(wt + QStringLiteral("/sub/new"))
            || !writeFile(wt + QStringLiteral("/.git"), QStringLiteral("gitdir: %1\n").arg(admin))
            || !writeFile(admin + QStringLiteral("/gitdir"), wt + QStringLiteral("/.git\n")))
            return {};
        return QFileInfo(wt).canonicalFilePath();
    }

    bool init() {
        // Before anything resolves the store's default path.
        guard.setEnv("XDG_DATA_HOME", QDir(tmp.path()).filePath(QStringLiteral("xdg")).toUtf8());
        const QString main = tmp.filePath(QStringLiteral("proj"));
        if (!QDir().mkpath(main + QStringLiteral("/sub")))
            return false;
        root = QFileInfo(main).canonicalFilePath();
        worktree = addWorktree(QStringLiteral("DEMO-0001"));
        if (worktree.isEmpty())
            return false;

        RoadmapStore store(RoadmapStore::defaultPath());
        QString err;
        const bool opened = store.open(&err);
        const auto project = opened ? store.registerProject(root, QStringLiteral("Demo"),
                                                            QStringLiteral("demo"), &err)
                                    : std::nullopt;
        const auto section = project ? store.addSection(*project, QStringLiteral("work"),
                                                        QStringLiteral("Work"), 2, 0,
                                                        std::nullopt, &err)
                                     : std::nullopt;
        if (!section) {
            ADD_FAILURE() << err.toStdString();
            return false;
        }
        RoadmapStore::ItemWrite w;
        w.projectId = *project;
        w.sectionId = *section;
        w.id = QStringLiteral("DEMO-0001");
        w.status = QStringLiteral("planned");
        w.headline = QStringLiteral("An item.");
        w.kind = QStringLiteral("implement");
        w.source = QStringLiteral("test");
        return store.putItem(w, &err).has_value();
    }
};

QJsonObject call(const QString &cwd, const char *op, QJsonObject args = {}) {
    args[QStringLiteral("caller_cwd")] = cwd;
    args[QStringLiteral("op")] = QLatin1String(op);
    RemoteControl rc(nullptr);
    return rc.cmdColony(args).object();
}

const QJsonObject kId{{"id", "DEMO-0001"}};
const QJsonObject kTask{{"id", "DEMO-0001"}, {"lane", QJsonArray{"src/foo.cpp"}}};
const QJsonObject kReport{{"id", "DEMO-0001"}, {"outcome", "blocked"}, {"summary", "Stuck."}};

}  // namespace

TEST(ColonyVerb, Inv6EachOpRefusesTheOtherCaller) {
    Sandbox s;
    ASSERT_TRUE(s.init());
    for (const char *op : {"claim", "heartbeat", "report"})
        EXPECT_EQ(code(call(s.root, op, kReport)), "not_a_worktree") << op;
    for (const char *op : {"queue", "remove"}) {
        const QJsonObject r = call(s.worktree, op, kTask);
        EXPECT_EQ(code(r), "worktree_write") << op;
        // The remedy is the orchestrator, never "pass the main checkout".
        const QString error = r.value(QStringLiteral("error")).toString();
        EXPECT_TRUE(error.contains(QStringLiteral("orchestrator"))) << dump(r);
        EXPECT_FALSE(error.contains(s.root) || error.contains(QStringLiteral("caller_cwd")))
            << dump(r);
    }
    EXPECT_EQ(code(call(s.root, "list", kId)), "not_queued") << "a refused op left a record";
}

TEST(ColonyVerb, Inv6TheOwnerIsTheWorktreeRoot) {
    Sandbox s;
    ASSERT_TRUE(s.init());
    // From a subfolder on both sides; one the main checkout does not have.
    const QJsonObject queued = call(s.root + QStringLiteral("/sub"), "queue", kTask);
    ASSERT_TRUE(queued.value(QStringLiteral("ok")).toBool()) << dump(queued);
    const QJsonObject claimed =
        call(s.worktree + QStringLiteral("/sub/new"), "claim", {{"owner", "/somebody/else"}});
    ASSERT_EQ(claimed.value(QStringLiteral("id")).toString().toStdString(), "DEMO-0001")
        << dump(claimed);

    for (const QString &from : {s.root, s.worktree}) {
        const QJsonObject listed = call(from, "list");
        const QJsonArray tasks = listed.value(QStringLiteral("tasks")).toArray();
        ASSERT_EQ(tasks.size(), 1) << dump(listed);
        EXPECT_EQ(tasks.at(0).toObject().value(QStringLiteral("owner")).toString(), s.worktree)
            << dump(listed);
    }
    const QJsonObject reported = call(s.worktree, "report", kReport);
    EXPECT_TRUE(reported.value(QStringLiteral("ok")).toBool()) << dump(reported);
}

// `release` serves both callers: a worker only for its own claim.
TEST(ColonyVerb, Inv6ReleaseIsTheOwnersOrTheOrchestrators) {
    Sandbox s;
    ASSERT_TRUE(s.init());
    const QString other = s.addWorktree(QStringLiteral("other"));
    ASSERT_FALSE(other.isEmpty());
    const auto claimIt = [&s] {
        return call(s.worktree, "claim").value(QStringLiteral("id")).toString();
    };
    ASSERT_TRUE(call(s.root, "queue", kTask).value(QStringLiteral("ok")).toBool());
    ASSERT_EQ(claimIt(), QStringLiteral("DEMO-0001"));

    EXPECT_EQ(code(call(other, "release", kId)), "claim_lost");
    EXPECT_EQ(call(s.worktree, "release", kId).value(QStringLiteral("state")).toString(),
              QStringLiteral("queued"));
    ASSERT_EQ(claimIt(), QStringLiteral("DEMO-0001"));
    EXPECT_EQ(call(s.root, "release", kId).value(QStringLiteral("state")).toString(),
              QStringLiteral("queued"));
    EXPECT_TRUE(call(s.root, "remove", kId).value(QStringLiteral("removed")).toBool());
}

// A worktree of a repository that holds a second project answers for the
// project whose folder it was called from.
TEST(ColonyVerb, AWorktreeFolderMapsToTheSameFolderOfTheMainCheckout) {
    Sandbox s;
    ASSERT_TRUE(s.init());
    {
        RoadmapStore store(RoadmapStore::defaultPath());
        ASSERT_TRUE(store.open());
        ASSERT_TRUE(store.registerProject(s.root + QStringLiteral("/sub"),
                                          QStringLiteral("Nested"), QStringLiteral("nested")));
    }
    EXPECT_EQ(code(call(s.worktree, "list", kId)), "not_queued");
    EXPECT_EQ(code(call(s.worktree + QStringLiteral("/sub"), "list", kId)), "bullet_not_found");
}

TEST(ColonyVerb, CommonRefusals) {
    Sandbox s;
    ASSERT_TRUE(s.init());
    EXPECT_EQ(code(call(s.root, "queue")), "missing_field");
    EXPECT_EQ(code(call(s.root, "no_such_op")), "bad_mode");
    // Read as no id, this would claim whatever is next.
    EXPECT_EQ(code(call(s.worktree, "claim", {{"id", 1}})), "bad_args");
    const QString outside = s.tmp.filePath(QStringLiteral("other"));
    ASSERT_TRUE(QDir().mkpath(outside));
    EXPECT_EQ(code(call(outside, "list")), "project_not_registered");
}
