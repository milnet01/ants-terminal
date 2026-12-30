// Feature-conformance test for ANTS-4909 — a worker's tab in a real window.
// Contract: docs/specs/ANTS-4909-colony-spawn.md (pointer: spec.md here).

#include "../../_support/linked_worktree.h"
#include "../../_support/xdg_guard.h"

#include "colonyqueue.h"
#include "colonyspawn.h"
#include "mainwindow.h"
#include "remotecontrol.h"
#include "roadmapstore.h"
#include "sessionmanager.h"
#include "terminalgrid.h"
#include "terminalwidget.h"

#include <gtest/gtest.h>

#include <QApplication>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTabWidget>
#include <QTemporaryDir>

#include <functional>

namespace {

using ants_test::addLinkedWorktree;
using ants_test::writeTextFile;

std::string dump(const QJsonObject &o) {
    return QJsonDocument(o).toJson(QJsonDocument::Compact).toStdString();
}
std::string code(const QJsonObject &r) {
    return r.value(QStringLiteral("code")).toString().toStdString();
}

// Runs the event loop until `done` holds; false after ten seconds.
bool waitUntil(const std::function<bool()> &done) {
    QElapsedTimer t;
    t.start();
    while (!done()) {
        if (t.elapsed() > 10000)
            return false;
        QApplication::processEvents(QEventLoop::AllEvents, 20);
    }
    return true;
}

// A registered project with two queued items, DEMO-0001 and DEMO-0002, and
// linked worktrees A to D. The process's own folders are inside `tmp`.
struct Sandbox {
    QTemporaryDir tmp;
    ants_test::XdgGuard guard;
    QString main, a, b, c, d;

    QString started() const { return tmp.filePath(QStringLiteral("started")); }

    bool init() {
        for (const auto &[name, folder] : {std::pair{"HOME", "home"}, {"XDG_CONFIG_HOME", "config"},
                                           {"XDG_DATA_HOME", "data"}, {"XDG_STATE_HOME", "state"},
                                           {"XDG_CACHE_HOME", "cache"}, {"XDG_RUNTIME_DIR", "run"}}) {
            const QString path = tmp.filePath(QLatin1String(folder));
            if (!QDir().mkpath(path) || !QFile::setPermissions(path, QFile::ReadOwner
                                            | QFile::WriteOwner | QFile::ExeOwner))
                return false;
            guard.setEnv(name, path.toUtf8());
        }
        for (const char *name : {"ANTS_MCP_SOCKET", "ANTS_CLAUDE_HOOK_SOCKET", "CLAUDE_CONFIG_DIR",
                                 // Run from an Ants tab, the wrapper adds an argument.
                                 "ANTS_CLAUDE_WRAPPER_DIR"})
            guard.unsetEnv(name);   // the window sets its own
        // A shown window asks KWin to place it. No bus here, so the real
        // desktop is never asked.
        guard.setEnv("DBUS_SESSION_BUS_ADDRESS",
                     "unix:path=" + tmp.filePath(QStringLiteral("no-bus")).toUtf8());

        // The stand-in worker: its folder, its argument count, its arguments.
        // The tab's claude wrapper runs `claude update` first.
        const QString claude = tmp.filePath(QStringLiteral("bin/claude"));
        if (!writeTextFile(claude, QStringLiteral("#!/bin/sh\n[ \"$1\" = update ] && exit 0\n"
                                                  "printf '%s|' \"$PWD\" \"$#\" \"$@\" "
                                                  "> '%1.part'\nmv '%1.part' '%1'\n")
                                       .arg(started()))
            || !QFile::setPermissions(claude, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner))
            return false;
        guard.setEnv("PATH", tmp.filePath(QStringLiteral("bin")).toUtf8() + ':' + qgetenv("PATH"));

        // No first-run dialog, no update check over the network.
        if (!writeTextFile(tmp.filePath(QStringLiteral("config/ants-terminal/config.json")),
                           QStringLiteral(R"({"colony_max_workers": 3, "shell_command": "/bin/sh",
                               "session_persistence": true, "ui.welcome_shown": true, "ui.last_seen_version": "9999",
                               "update.check_on_startup": false})")))
            return false;

        if (!QDir().mkpath(tmp.filePath(QStringLiteral("proj/.git"))))
            return false;
        main = QFileInfo(tmp.filePath(QStringLiteral("proj"))).canonicalFilePath();
        const auto worktree = [this](const char *name) {
            return addLinkedWorktree(main, tmp.filePath(QStringLiteral("work/")
                                                        + QLatin1String(name)));
        };
        a = worktree("A");
        b = worktree("B");
        c = worktree("C");
        d = worktree("D");
        return !a.isEmpty() && !b.isEmpty() && !c.isEmpty() && !d.isEmpty() && seedStore();
    }

    bool seedStore() {
        RoadmapStore store(RoadmapStore::defaultPath());
        QString err;
        const bool opened = store.open(&err);
        const auto project = opened ? store.registerProject(main, QStringLiteral("Demo"),
                                                            QStringLiteral("demo"), &err)
                                    : std::nullopt;
        const auto section = project ? store.addSection(*project, QStringLiteral("work"),
                                                        QStringLiteral("Work"), 2, 0,
                                                        std::nullopt, &err)
                                     : std::nullopt;
        bool seeded = section.has_value();
        for (int n = 1; seeded && n <= 2; ++n) {
            RoadmapStore::ItemWrite w;
            w.projectId = *project;
            w.sectionId = *section;
            w.position = n;
            w.id = QStringLiteral("DEMO-000%1").arg(n);
            w.status = QStringLiteral("planned");
            w.headline = QStringLiteral("Item %1.").arg(n);
            w.kind = QStringLiteral("implement");
            w.source = QStringLiteral("test");
            seeded = store.putItem(w, &err).has_value()
                && ColonyQueue::queue(store, *project, w.id,
                                      QJsonArray{QStringLiteral("src/foo.cpp")},
                                      QDateTime::currentDateTimeUtc())
                       .value(QStringLiteral("ok")).toBool();
        }
        EXPECT_TRUE(seeded) << err.toStdString();
        return seeded;
    }
};

QJsonObject spawn(RemoteControl &rc, const QString &caller, const QString &cwd,
                  const char *id = "DEMO-0001") {
    return rc.cmdColonySpawn({{"caller_cwd", caller}, {"id", id}, {"cwd", cwd},
                              {"prompt", "Read the brief; then \"start\"."}}).object();
}

}  // namespace

TEST(ColonySpawnTab, Inv5AWorkerCannotSpawn) {
    Sandbox s;
    ASSERT_TRUE(s.init());
    RemoteControl rc(nullptr);   // refused before a window is needed
    const QJsonObject r = spawn(rc, s.a, s.b);
    EXPECT_EQ(code(r), "worktree_write") << dump(r);
    EXPECT_EQ(code(rc.cmdColonySpawn({{"caller_cwd", s.main}, {"id", "DEMO-0001"},
                                      {"cwd", s.a}}).object()), "missing_field");
}

// One test, because a process restores saved tabs only into its first window.
TEST(ColonySpawnTab, Inv4AndInv6ATabBehindTheUsersOwn) {
    Sandbox s;
    ASSERT_TRUE(s.init());
    {   // Two saved tabs: the current one in the project, the other in C.
        const TerminalGrid empty(24, 80);
        SessionManager::saveSession(QStringLiteral("tab-main"), &empty, s.main);
        SessionManager::saveSession(QStringLiteral("tab-c"), &empty, s.c);
        SessionManager::saveTabOrder({QStringLiteral("tab-main"), QStringLiteral("tab-c")}, 0);
    }
    MainWindow w;
    w.show();
    w.activateWindow();
    auto *tabs = w.findChild<QTabWidget *>();
    ASSERT_TRUE(tabs);
    const auto folders = [&w] { return w.colonySpawnFactsForRemote().shellCwds; };
    ASSERT_TRUE(waitUntil([&] { return tabs->count() == 2 && folders().contains(s.main); }))
        << folders().join(QLatin1Char(' ')).toStdString();
    auto *mine = qobject_cast<TerminalWidget *>(tabs->currentWidget());
    ASSERT_TRUE(mine);
    ASSERT_TRUE(waitUntil([&] { return QApplication::focusWidget() == mine; }));

    // INV-4: a tab restored but not yet shown has no shell; its folder counts.
    auto *restored = qobject_cast<TerminalWidget *>(tabs->widget(1));
    ASSERT_TRUE(restored);
    EXPECT_LE(restored->shellPid(), 0) << "the case needs a sleeping tab";
    EXPECT_TRUE(folders().contains(s.c));

    RemoteControl rc(&w);
    const QJsonObject r = spawn(rc, s.main, s.a);
    ASSERT_TRUE(r.value(QStringLiteral("ok")).toBool()) << dump(r);
    EXPECT_EQ(r.value(QStringLiteral("id")).toString(), QStringLiteral("DEMO-0001"));
    EXPECT_EQ(r.value(QStringLiteral("cwd")).toString(), s.a);
    EXPECT_EQ(r.value(QStringLiteral("index")).toInt(), 2);

    // INV-4: decided before the new shell has moved to its folder.
    EXPECT_EQ(code(spawn(rc, s.main, s.a, "DEMO-0002")), "worktree_busy");

    // INV-6: at once, and still once the worker runs.
    const auto unmoved = [&] {
        return tabs->currentWidget() == mine && QApplication::focusWidget() == mine;
    };
    EXPECT_EQ(tabs->count(), 3);
    EXPECT_TRUE(unmoved());
    ASSERT_TRUE(waitUntil([&] { return QFile::exists(s.started()); })) << "no claude was started";
    EXPECT_TRUE(unmoved());
    QFile said(s.started());
    ASSERT_TRUE(said.open(QIODevice::ReadOnly));    EXPECT_EQ(said.readAll().toStdString(),
              s.a.toStdString() + "|1|Colony task DEMO-0001: Read the brief; then \"start\".|");
    EXPECT_EQ(code(spawn(rc, s.main, s.a, "DEMO-0002")), "worktree_busy") << "once its shell moved";

    // An outer folder that names the clone as its repo_root is the same caller.
    ASSERT_TRUE(writeTextFile(s.tmp.filePath(QStringLiteral(".ants/project.json")),
                              QStringLiteral(R"({"repo_root": "proj"})")));
    EXPECT_EQ(code(spawn(rc, s.tmp.path(), s.a, "DEMO-0002")), "worktree_busy");

    // INV-4: a second window's tab counts, which reaches the cap of three.
    MainWindow second;
    second.newTabForRemote(s.b, QString());
    ASSERT_TRUE(waitUntil([&] { return folders().contains(s.b); }));
    const QJsonObject full = spawn(rc, s.main, s.d, "DEMO-0002");
    EXPECT_EQ(code(full), "worker_limit") << dump(full);
    EXPECT_EQ(full.value(QStringLiteral("open")).toInt(), 3) << dump(full);
}
