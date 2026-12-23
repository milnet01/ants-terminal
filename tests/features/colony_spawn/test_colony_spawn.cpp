// Feature-conformance test for ANTS-4909 — whether a worker's tab may be opened,
// and what is typed into it.
// Contract: docs/specs/ANTS-4909-colony-spawn.md (pointer: spec.md here).

#include "../../_support/linked_worktree.h"

#include "colonyqueue.h"
#include "colonyspawn.h"
#include "roadmapstore.h"

#include <gtest/gtest.h>

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QProcessEnvironment>
#include <QStringList>
#include <QTemporaryDir>

#include <memory>

namespace {

using ants_test::addLinkedWorktree;
using ants_test::writeTextFile;

std::string dump(const QJsonObject &o) {
    return QJsonDocument(o).toJson(QJsonDocument::Compact).toStdString();
}

// A project of four planned items, DEMO-0001 up, all but the last queued; its
// main checkout, and linked worktrees A, B and C of it.
struct Fixture {
    QTemporaryDir dir;
    std::unique_ptr<RoadmapStore> store;
    qint64 project = 0;
    QString main, a, b, c;

    bool init() {
        const QString root = dir.filePath(QStringLiteral("proj"));
        if (!dir.isValid() || !QDir().mkpath(root + QStringLiteral("/.git")))
            return false;
        main = QFileInfo(root).canonicalFilePath();
        a = addLinkedWorktree(main, dir.filePath(QStringLiteral("work/A")));
        b = addLinkedWorktree(main, dir.filePath(QStringLiteral("work/B")));
        c = addLinkedWorktree(main, dir.filePath(QStringLiteral("work/C")));
        if (a.isEmpty() || b.isEmpty() || c.isEmpty())
            return false;

        QString err;
        store = std::make_unique<RoadmapStore>(dir.filePath(QStringLiteral("store.sqlite")));
        const bool opened = store->open(&err);
        project = opened ? store->registerProject(main, QStringLiteral("Demo"),
                                                  QStringLiteral("demo"), &err).value_or(0) : 0;
        const auto section = store->addSection(project, QStringLiteral("work"),
                                               QStringLiteral("Work"), 2, 0, std::nullopt, &err);
        for (int i = 1; section && i <= 4; ++i) {
            if (!put(*section, i, QStringLiteral("planned")))
                return false;
            if (i < 4)
                ColonyQueue::queue(*store, project, itemId(i),
                                   QJsonArray{QStringLiteral("src/foo.cpp")},
                                   QDateTime::currentDateTimeUtc());
        }
        EXPECT_TRUE(section) << err.toStdString();
        return section.has_value();
    }
    static QString itemId(int n) {
        return QStringLiteral("DEMO-%1").arg(n, 4, 10, QLatin1Char('0'));
    }
    bool put(qint64 section, int n, const QString &status, const QString &id = {}) {
        RoadmapStore::ItemWrite w;
        w.projectId = project;
        w.sectionId = section;
        w.position = n;
        w.id = id.isEmpty() ? itemId(n) : id;
        w.status = status;
        w.headline = QStringLiteral("Item %1.").arg(n);
        w.kind = QStringLiteral("implement");
        w.source = QStringLiteral("test");
        QString err;
        const bool done = store->putItem(w, &err).has_value();
        EXPECT_TRUE(done) << err.toStdString();
        return done;
    }

    // One shell in the main checkout, as the orchestrator's own tab is.
    ColonySpawn::Facts facts(QStringList more = {}, int cap = 2) const {
        return {main, QStringList{main} + more, QStringLiteral("/bin/bash"), cap};
    }
    ColonySpawn::Plan plan(const QString &cwd, const ColonySpawn::Facts &f,
                           const QString &prompt = QStringLiteral("Read the brief."),
                           const QString &id = itemId(1)) const {
        return ColonySpawn::plan(*store, project, {id, cwd, prompt}, f);
    }
    std::string code(const QString &cwd, const ColonySpawn::Facts &f) const {
        return codeOf(plan(cwd, f));
    }
    std::string promptCode(const QString &prompt, const char *shell = "/bin/bash") const {
        ColonySpawn::Facts f = facts();
        f.shell = QLatin1String(shell);
        return codeOf(plan(a, f, prompt));
    }
    // The refusal's code; empty for a tab that may be opened. A refused plan
    // must hold nothing to type.
    static std::string codeOf(const ColonySpawn::Plan &p) {
        if (p.refusal.isEmpty())
            return {};
        EXPECT_TRUE(p.command.isEmpty()) << dump(p.refusal);
        return p.refusal.value(QStringLiteral("code")).toString().toStdString();
    }
};

}  // namespace

TEST(ColonySpawn, Inv1OnlyTheRootOfTheCallersOwnWorktree) {
    Fixture f;
    ASSERT_TRUE(f.init());

    const auto accepted = f.plan(f.a + QStringLiteral("/"), f.facts());
    EXPECT_TRUE(accepted.refusal.isEmpty()) << dump(accepted.refusal);
    EXPECT_EQ(accepted.cwd, f.a) << "canonical, as the queue stores the owner";

    EXPECT_EQ(f.code(f.main, f.facts()), "not_a_worktree");
    ASSERT_TRUE(QDir().mkpath(f.a + QStringLiteral("/src")));
    EXPECT_EQ(f.code(f.a + QStringLiteral("/src"), f.facts()), "not_a_worktree");
    EXPECT_EQ(f.code(f.dir.path(), f.facts()), "not_a_worktree") << "a plain folder";
    EXPECT_EQ(f.code(f.dir.filePath(QStringLiteral("gone")), f.facts()), "not_a_worktree");
    EXPECT_EQ(f.code(QStringLiteral("work/A"), f.facts()), "not_a_worktree") << "a relative path";

    const QString other = f.dir.filePath(QStringLiteral("other"));
    ASSERT_TRUE(QDir().mkpath(other + QStringLiteral("/.git")));
    const QString theirs = addLinkedWorktree(other, f.dir.filePath(QStringLiteral("work/T")));
    ASSERT_FALSE(theirs.isEmpty());
    EXPECT_EQ(f.code(theirs, f.facts()), "not_a_worktree") << "another project's worktree";

    // It names A's record, which does not name it back.
    const QString liar = f.dir.filePath(QStringLiteral("work/liar"));
    ASSERT_TRUE(writeTextFile(liar + QStringLiteral("/.git"),
                              QStringLiteral("gitdir: %1/.git/worktrees/A\n").arg(f.main)));
    EXPECT_EQ(f.code(liar, f.facts()), "not_a_worktree");

    for (const char *bad : {"/work\n", "/work\x7f", "/work\\"})
        EXPECT_EQ(f.code(f.a + QLatin1String(bad), f.facts()), "bad_cwd") << bad;
}

TEST(ColonySpawn, Inv2TheShellSeesClaudeAndOneWord) {
    Fixture f;
    ASSERT_TRUE(f.init());
    const QString bin = f.dir.filePath(QStringLiteral("bin"));
    const QString fake = bin + QStringLiteral("/claude");
    ASSERT_TRUE(writeTextFile(fake, QStringLiteral("#!/bin/sh\nprintf '%s|' \"$#\" \"$@\"\n")));
    ASSERT_TRUE(QFile::setPermissions(fake, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("PATH"), bin + QLatin1Char(':') + env.value(QStringLiteral("PATH")));

    for (const char *prompt : {"It's a 'quoted' word", "$(touch pwned) ${HOME}", "`touch pwned`",
                               "a; touch pwned", "a & b | c > pwned", "'''", "!! #x ~ *",
                               "--dangerously-skip-permissions", "update", "/clear"}) {
        const QString text = QString::fromUtf8(prompt);
        // The id as the store holds it, however the caller typed it.
        const auto p = f.plan(f.a, f.facts(), text, QStringLiteral("demo-0001"));
        ASSERT_TRUE(p.refusal.isEmpty()) << dump(p.refusal);
        EXPECT_EQ(p.id, Fixture::itemId(1));
        ASSERT_TRUE(p.command.endsWith(QLatin1Char('\n')));
        ASSERT_EQ(p.command.count(QLatin1Char('\n')), 1);

        QProcess sh;
        sh.setProcessEnvironment(env);
        sh.setWorkingDirectory(f.dir.path());
        sh.start(QStringLiteral("sh"), {QStringLiteral("-c"), p.command});
        ASSERT_TRUE(sh.waitForFinished(10000)) << prompt;
        EXPECT_EQ(QString::fromUtf8(sh.readAllStandardOutput()),
                  QStringLiteral("1|Colony task DEMO-0001: %1|").arg(text));
        EXPECT_TRUE(sh.readAllStandardError().isEmpty()) << prompt;
    }
    EXPECT_FALSE(QFile::exists(f.dir.filePath(QStringLiteral("pwned"))));

    // Refused under every shell: a startup file may hand over to fish.
    for (const char *shell : {"/bin/bash", "/usr/bin/fish"}) {
        EXPECT_EQ(f.promptCode(QStringLiteral("back\\slash"), shell), "bad_args") << shell;
        EXPECT_EQ(f.promptCode(QStringLiteral("plain"), shell), "") << shell;
    }
    EXPECT_EQ(f.promptCode(QStringLiteral("plain"), "/bin/tcsh"), "unsupported_shell");
}

TEST(ColonySpawn, Inv3ABadPromptIsRefusedNotCleaned) {
    Fixture f;
    ASSERT_TRUE(f.init());
    for (const char *bad : {"", "one\ntwo", "one\rtwo", "tab\there", "esc\x1b[A", "del\x7f",
                            "c1\xc2\x85", "naïve"})
        EXPECT_EQ(f.promptCode(QString::fromUtf8(bad)), "bad_args") << "'" << bad << "'";

    // The cap is on the typed line: a quote is typed as four bytes.
    const QString fits = QString(ColonySpawn::kLineMaxBytes - 100, QLatin1Char('x'));
    EXPECT_EQ(f.promptCode(fits), "");
    EXPECT_EQ(f.promptCode(fits + QString(100, QLatin1Char('x'))), "bad_args");
    EXPECT_EQ(f.promptCode(QString(ColonySpawn::kLineMaxBytes / 4, QLatin1Char('\''))), "bad_args");

    // The stored id is typed too, and a store may hold an odd one.
    const auto pk = f.store->findItem(f.project, Fixture::itemId(1));
    ASSERT_TRUE(pk);
    const auto section = f.store->readItem(*pk)->sectionId;
    const QString odd = QStringLiteral("DEMO-\x7f\x7f");
    ASSERT_TRUE(f.put(section, 9, QStringLiteral("planned"), odd));
    ASSERT_TRUE(ColonyQueue::queue(*f.store, f.project, odd,
                                   QJsonArray{QStringLiteral("src/foo.cpp")},
                                   QDateTime::currentDateTimeUtc())
                    .value(QStringLiteral("ok")).toBool());
    EXPECT_EQ(Fixture::codeOf(f.plan(f.a, f.facts(), QStringLiteral("Go."), odd)), "bad_args");
}

TEST(ColonySpawn, Inv4TheCapCountsThisProjectsWorktreeShells) {
    Fixture f;
    ASSERT_TRUE(f.init());
    ASSERT_TRUE(QDir().mkpath(f.b + QStringLiteral("/src/deep")));
    const QString inB = f.b + QStringLiteral("/src/deep");

    EXPECT_EQ(f.code(f.a, f.facts({f.b})), "") << "one of two";
    EXPECT_EQ(f.code(f.a, f.facts({f.b, inB, f.b})), "") << "one worktree counts once";
    EXPECT_EQ(f.code(f.b, f.facts({inB})), "worktree_busy") << "a shell below the root";
    ASSERT_TRUE(QDir().mkpath(inB + QStringLiteral("/clone/.git")));
    EXPECT_EQ(f.code(f.b, f.facts({inB + QStringLiteral("/clone")})), "worktree_busy")
        << "a shell in a repository inside the worktree";

    const auto full = f.plan(f.a, f.facts({inB, f.c}));
    EXPECT_EQ(Fixture::codeOf(full), "worker_limit");
    EXPECT_EQ(full.refusal.value(QStringLiteral("limit")).toInt(), 2);
    EXPECT_EQ(full.refusal.value(QStringLiteral("open")).toInt(), 2);
    EXPECT_EQ(f.code(f.b, f.facts({f.b, f.c})), "worktree_busy") << "busy is decided first";

    // Another project's worktrees, and plain folders, are not this one's.
    const QString other = f.dir.filePath(QStringLiteral("other"));
    ASSERT_TRUE(QDir().mkpath(other + QStringLiteral("/.git")));
    const QString t1 = addLinkedWorktree(other, f.dir.filePath(QStringLiteral("work/T1")));
    const QString t2 = addLinkedWorktree(other, f.dir.filePath(QStringLiteral("work/T2")));
    EXPECT_EQ(f.code(f.a, f.facts({t1, t2, f.dir.path(), QStringLiteral("/")})), "");

    EXPECT_EQ(f.code(f.a, f.facts({}, 0)), "worker_limit") << "0 turns it off";
    EXPECT_EQ(f.code(f.a, f.facts({f.a}, 0)), "worker_limit");
}

TEST(ColonySpawn, Inv5OnlyAQueuedTask) {
    Fixture f;
    ASSERT_TRUE(f.init());
    const auto code = [&f](const QString &id) {
        return Fixture::codeOf(f.plan(f.a, f.facts(), QStringLiteral("Go."), id));
    };
    EXPECT_EQ(code(Fixture::itemId(1)), "");
    EXPECT_EQ(code(Fixture::itemId(4)), "not_queued") << "never queued";
    EXPECT_EQ(code(QStringLiteral("DEMO-0099")), "bullet_not_found");
    EXPECT_EQ(code({}), "missing_field");

    const QDateTime now = QDateTime::currentDateTimeUtc();
    ColonyQueue::claim(*f.store, f.project, f.b, Fixture::itemId(1), now);
    EXPECT_EQ(code(Fixture::itemId(1)), "not_queued") << "claimed";
    ColonyQueue::report(*f.store, f.project, f.b, Fixture::itemId(1),
                        {{"outcome", "blocked"}, {"summary", "Stuck."}});
    EXPECT_EQ(code(Fixture::itemId(1)), "not_queued") << "reported";

    const auto pk = f.store->findItem(f.project, Fixture::itemId(2));
    ASSERT_TRUE(pk);
    ASSERT_TRUE(f.store->setItemField(*pk, QStringLiteral("status"), QStringLiteral("shipped")));
    EXPECT_EQ(code(Fixture::itemId(2)), "item_closed");
}
