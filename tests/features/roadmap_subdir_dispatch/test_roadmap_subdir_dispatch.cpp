// Feature-conformance test for ANTS-4884 — the store-vs-markdown dispatch
// resolves the project from a subdirectory. See
// tests/features/roadmap_subdir_dispatch/spec.md.
//
// Both dispatchers ask readProjectByRoot(), which keys a project on its
// canonical ROOT. Handed caller_cwd from a subdirectory the lookup matches
// nothing, the dispatcher reads "not migrated", and the verb silently takes the
// markdown path — against a file that is an output of the store.

#include "../../_support/xdg_guard.h"

#include "remotecontrol.h"
#include "roadmapmigrate.h"
#include "roadmapmigrateload.h"
#include "roadmapmigrateverb.h"
#include "roadmapstore.h"

#include <gtest/gtest.h>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QString>
#include <QTemporaryDir>

#include <memory>

namespace {

// ants-v1 throughout, which is the one dialect migratedProject() serves from
// the store — a mixed file would take the markdown path at the root too and the
// subdirectory case would prove nothing.
const char *kRoadmap =
    "# Demo Roadmap\n"
    "\n"
    "## To Do\n"
    "\n"
    "- \xF0\x9F\x93\x8B [DEMO-0001] **A seed bullet.**\n"
    "  Layman: A thing.\n"
    "  Kind: chore.\n"
    "  Source: seed.\n";

bool writeFile(const QString &path, const QByteArray &body) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return false;
    const bool ok = (f.write(body) == body.size());
    f.close();
    return ok;
}

// NEVER default-construct RoadmapStore: defaultPath() resolves the developer's
// REAL store under XDG_DATA_HOME. XdgGuard redirects that first.
bool migrate(const QString &root) {
    auto store = std::make_unique<RoadmapStore>(
        RoadmapStore::defaultPath(), RoadmapStore::kDefaultHistoryCapBytes,
        RoadmapStore::Access::Bulk);
    QString err;
    if (!store->open(&err)) {
        ADD_FAILURE() << "store open: " << err.toStdString();
        return false;
    }
    const auto disc = RoadmapMigrate::findRoadmaps(root, &err);
    if (!disc) {
        ADD_FAILURE() << "findRoadmaps: " << err.toStdString();
        return false;
    }
    const auto plan = RoadmapMigrate::planFrom(*disc, QStringLiteral("Demo"),
                                               QStringLiteral("demo"));
    RoadmapMigrateLoad::Options opts;
    opts.changedAt   = QStringLiteral("2026-09-06T10:00:00Z");
    opts.projectRoot = root;
    const auto out = RoadmapMigrateLoad::load(*store, plan, opts);
    if (!out.ok) {
        ADD_FAILURE() << "migration load: " << out.error.toStdString();
        return false;
    }
    return true;
}

// Writes the fixture and returns the CANONICAL root. The .git is what lets the
// ancestor walk leave the subdirectory at all: with no repo boundary
// repoBoundedAncestors returns the caller's own directory and the subdirectory
// case cannot arise.
QString seedProject(ants_test::XdgGuard &guard, const QTemporaryDir &tmp) {
    guard.setEnv("XDG_DATA_HOME",
                 QDir(tmp.path()).filePath(QStringLiteral("xdg")).toUtf8());
    const QString raw = QDir(tmp.path()).filePath(QStringLiteral("proj"));
    if (!writeFile(raw + QStringLiteral("/ROADMAP.md"), QByteArray(kRoadmap)))
        return QString();
    if (!writeFile(raw + QStringLiteral("/.roadmap-counter"), QByteArray("1\n")))
        return QString();
    if (!QDir().mkpath(raw + QStringLiteral("/.git")))
        return QString();
    if (!QDir().mkpath(raw + QStringLiteral("/sub")))
        return QString();
    return QFileInfo(raw).canonicalFilePath();
}

// A linked worktree at `wtRaw` as git writes one: its `.git` file names the
// administrative dir, and that dir's `gitdir` file names the `.git` back.
bool linkWorktree(const QString &wtRaw, const QString &adminDir) {
    return QDir().mkpath(adminDir)
        && writeFile(wtRaw + QStringLiteral("/.git"),
                     (QStringLiteral("gitdir: ") + adminDir + QLatin1Char('\n')).toUtf8())
        && writeFile(adminDir + QStringLiteral("/gitdir"),
                     (wtRaw + QStringLiteral("/.git\n")).toUtf8());
}

QString subOf(const QString &root) {
    return QFileInfo(QDir(root).filePath(QStringLiteral("sub"))).canonicalFilePath();
}

}  // namespace

// ----------------------------------------------------------------- INV-1 ----

TEST(RoadmapSubdirDispatch, Inv1ReadFromASubdirectoryIsServedFromTheStore) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = seedProject(guard, tmp);
    ASSERT_FALSE(root.isEmpty());
    ASSERT_TRUE(migrate(root));

    // `source` is served from m_roadmapCacheSource, a PER-INSTANCE cache keyed
    // on the roadmap's path and mtime — not on caller_cwd. So the control and
    // the subject need separate RemoteControls: run through one and the root
    // call fills the cache with "store" and the subdirectory call reads it back
    // without re-deriving anything, which passes this case while the defect is
    // live.
    QJsonObject req;
    req[QStringLiteral("caller_cwd")] = subOf(root);
    RemoteControl subject(nullptr);
    const QJsonObject inSub = subject.cmdRoadmapQueryForTest(req).object();
    ASSERT_TRUE(inSub.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(inSub).toJson().toStdString();

    // The control, on its own instance: from the root this project IS served
    // from the store. Without it a fixture that never reached the store at all
    // would fail the assertion below for an unrelated reason.
    QJsonObject rootReq;
    rootReq[QStringLiteral("caller_cwd")] = root;
    RemoteControl control(nullptr);
    const QJsonObject atRoot = control.cmdRoadmapQueryForTest(rootReq).object();
    ASSERT_TRUE(atRoot.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(atRoot).toJson().toStdString();
    ASSERT_EQ(atRoot.value(QStringLiteral("source")).toString(),
              QStringLiteral("store"))
        << "fixture is not store-served at the root, so the subdirectory case "
           "proves nothing: " << QJsonDocument(atRoot).toJson().toStdString();

    EXPECT_EQ(inSub.value(QStringLiteral("source")).toString(),
              QStringLiteral("store"))
        << "the dispatch was asked by caller_cwd, matched no project row, and "
           "read the markdown file the store renders";
}

// ----------------------------------------------------------------- INV-2 ----
//
// The write side, which is the damaging half: ROADMAP.md is an output of the
// store, so a markdown splice from a subdirectory writes an item the store
// never sees and the next store render discards it.
//
// `line` is the discriminator, as it is for ANTS-4493's INV-3: only the
// markdown splice reports the line it wrote at.

TEST(RoadmapSubdirDispatch, Inv2WriteFromASubdirectoryGoesThroughTheStore) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = seedProject(guard, tmp);
    ASSERT_FALSE(root.isEmpty());
    ASSERT_TRUE(migrate(root));

    QJsonObject req;
    req[QStringLiteral("caller_cwd")] = subOf(root);
    req[QStringLiteral("section")]    = QStringLiteral("to-do");
    req[QStringLiteral("status")]     = QStringLiteral("planned");
    req[QStringLiteral("headline")]   = QStringLiteral("An append from a subdirectory.");
    // Required, not decoration: the render's gate refuses a project whose open
    // items carry no Layman line.
    req[QStringLiteral("layman")]     = QStringLiteral("A plain-language line.");
    req[QStringLiteral("kind")]       = QStringLiteral("chore");
    req[QStringLiteral("source")]     = QStringLiteral("ants-4884-test");

    RemoteControl rc(nullptr);
    const QJsonObject resp = rc.cmdRoadmapLogAppendForTest(req).object();
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(resp).toJson().toStdString();

    EXPECT_FALSE(resp.contains(QStringLiteral("line")))
        << "the append spliced the markdown file instead of writing to the "
           "store: " << QJsonDocument(resp).toJson().toStdString();
    // And the item is in the store.
    RoadmapStore store(RoadmapStore::defaultPath(),
                       RoadmapStore::kDefaultHistoryCapBytes,
                       RoadmapStore::Access::Interactive);
    QString err;
    ASSERT_TRUE(store.open(&err)) << err.toStdString();
    const auto pid = store.projectIdForRoot(root, &err);
    ASSERT_TRUE(pid) << err.toStdString();
    EXPECT_TRUE(store.findItem(*pid, resp.value(QStringLiteral("id")).toString(),
                               &err))
        << QJsonDocument(resp).toJson().toStdString();
}

// ----------------------------------------------------------------- INV-3 ----
//
// The resolution is additive. A caller with no roadmap at or above it resolves
// to itself, so it refuses exactly as it did before rather than answering with
// some other project's roadmap.

TEST(RoadmapSubdirDispatch, Inv3CallerOutsideAnyProjectStillRefuses) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    guard.setEnv("XDG_DATA_HOME",
                 QDir(tmp.path()).filePath(QStringLiteral("xdg")).toUtf8());
    const QString bare = QDir(tmp.path()).filePath(QStringLiteral("bare"));
    ASSERT_TRUE(QDir().mkpath(bare));

    QJsonObject req;
    req[QStringLiteral("caller_cwd")] =
        QFileInfo(bare).canonicalFilePath();
    RemoteControl rc(nullptr);
    const QJsonObject resp = rc.cmdRoadmapQueryForTest(req).object();

    EXPECT_FALSE(resp.value(QStringLiteral("ok")).toBool())
        << "a directory with no roadmap at or above it answered: "
        << QJsonDocument(resp).toJson().toStdString();
    EXPECT_EQ(resp.value(QStringLiteral("code")).toString(),
              QStringLiteral("no_roadmap_loaded"))
        << QJsonDocument(resp).toJson().toStdString();
}

// --------------------------------------------------------------- ANTS-4887 --
//
// A git WORKTREE of a registered project is a different path with no store row,
// so every roadmap verb fell through to the markdown path — against a
// ROADMAP.md that is generated output. A flip from there returned ok:true with
// write_path "patch": the store would not record it and the next render from
// the main checkout would erase it. Reported by a session using the roadmap as
// the only coordination state between two parallel sessions.
//
// The fixture writes the `.git` FILE git itself writes — `gitdir:
// <main>/.git/worktrees/<name>` — rather than shelling out, which is also how
// the resolution reads it.

TEST(RoadmapSubdirDispatch, Inv4WorktreeResolvesToTheRegisteredMainCheckout) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = seedProject(guard, tmp);
    ASSERT_FALSE(root.isEmpty());
    ASSERT_TRUE(migrate(root));

    // The worktree: its own checkout of the same generated ROADMAP.md, and a
    // `.git` file pointing back into the main checkout's administrative dir.
    const QString wtRaw = QDir(tmp.path()).filePath(QStringLiteral("proj-wt"));
    ASSERT_TRUE(writeFile(wtRaw + QStringLiteral("/ROADMAP.md"),
                          QByteArray(kRoadmap)));
    ASSERT_TRUE(linkWorktree(wtRaw, root + QStringLiteral("/.git/worktrees/proj-wt")));
    const QString wt = QFileInfo(wtRaw).canonicalFilePath();
    ASSERT_FALSE(wt.isEmpty());

    QJsonObject req;
    req[QStringLiteral("caller_cwd")] = wt;
    RemoteControl rc(nullptr);
    const QJsonObject r = rc.cmdRoadmapQueryForTest(req).object();
    ASSERT_TRUE(r.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(r).toJson().toStdString();

    EXPECT_EQ(r.value(QStringLiteral("source")).toString(),
              QStringLiteral("store"))
        << "the worktree was read as an unregistered project of its own, so "
           "the verb parsed a file the store renders";
}

// ANTS-4953 — a WRITE from a worktree is refused by name, wherever the worktree
// sits. Outside the project it was stopped only by the render's containment
// check, whose message pointed at a path. Inside it (Claude Code's own
// isolation layout, <root>/.claude/worktrees/<name>) nothing stopped it, and the
// render would publish the main roadmap into the worktree's file.
TEST(RoadmapSubdirDispatch, Ants4953WorktreeWriteIsRefusedByName) {
    for (const bool inside : {false, true}) {
        ants_test::XdgGuard guard;
        QTemporaryDir tmp;
        ASSERT_TRUE(tmp.isValid());
        const QString root = seedProject(guard, tmp);
        ASSERT_FALSE(root.isEmpty());
        ASSERT_TRUE(migrate(root));

        const QString wtRaw = inside
            ? root + QStringLiteral("/.claude/worktrees/wt")
            : QDir(tmp.path()).filePath(QStringLiteral("proj-wt"));
        ASSERT_TRUE(writeFile(wtRaw + QStringLiteral("/ROADMAP.md"),
                              QByteArray(kRoadmap)));
        ASSERT_TRUE(linkWorktree(wtRaw, root + QStringLiteral("/.git/worktrees/wt")));
        const QString wt = QFileInfo(wtRaw).canonicalFilePath();
        ASSERT_FALSE(wt.isEmpty());

        QFile mainFile(root + QStringLiteral("/ROADMAP.md"));
        ASSERT_TRUE(mainFile.open(QIODevice::ReadOnly));
        const QByteArray mainBefore = mainFile.readAll();
        mainFile.close();

        QJsonObject req;
        req[QStringLiteral("caller_cwd")] = wt;
        req[QStringLiteral("section")]    = QStringLiteral("to-do");
        req[QStringLiteral("status")]     = QStringLiteral("planned");
        req[QStringLiteral("headline")]   = QStringLiteral("An append from a worktree.");
        req[QStringLiteral("layman")]     = QStringLiteral("A plain-language line.");
        req[QStringLiteral("kind")]       = QStringLiteral("chore");
        req[QStringLiteral("source")]     = QStringLiteral("ants-4953-test");
        RemoteControl rc(nullptr);
        const QJsonObject resp = rc.cmdRoadmapLogAppendForTest(req).object();

        EXPECT_EQ(resp.value(QStringLiteral("code")).toString(),
                  QStringLiteral("worktree_write"))
            << (inside ? "inside" : "outside") << ": "
            << QJsonDocument(resp).toJson().toStdString();
        EXPECT_TRUE(resp.value(QStringLiteral("error")).toString().contains(root))
            << "the refusal must name the main checkout to write from";
        QFile wtFile(wt + QStringLiteral("/ROADMAP.md"));
        ASSERT_TRUE(wtFile.open(QIODevice::ReadOnly));
        EXPECT_EQ(wtFile.readAll(), QByteArray(kRoadmap))
            << "the worktree's file was written";
        ASSERT_TRUE(mainFile.open(QIODevice::ReadOnly));
        EXPECT_EQ(mainFile.readAll(), mainBefore) << "the main file was written";
    }
}

// ANTS-4907 — the two whole-project writers refuse a worktree too. `convert`
// would reload the main checkout's file while the caller pointed at another,
// and `roadmap_migrate` would register a throwaway folder as a project.
TEST(RoadmapSubdirDispatch, Ants4907ConvertAndMigrateRefuseAWorktree) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = seedProject(guard, tmp);
    ASSERT_FALSE(root.isEmpty());
    ASSERT_TRUE(migrate(root));
    const QString wtRaw = QDir(tmp.path()).filePath(QStringLiteral("proj-wt"));
    ASSERT_TRUE(writeFile(wtRaw + QStringLiteral("/ROADMAP.md"), QByteArray(kRoadmap)));
    ASSERT_TRUE(linkWorktree(wtRaw, root + QStringLiteral("/.git/worktrees/wt")));
    const QString wt = QFileInfo(wtRaw).canonicalFilePath();
    ASSERT_FALSE(wt.isEmpty());

    RemoteControl rc(nullptr);
    const QJsonObject convert = rc.cmdRoadmapLogConvertForTest(
        {{QStringLiteral("caller_cwd"), wt}, {QStringLiteral("dry_run"), true}}).object();
    const QJsonObject migrated = rc.cmdRoadmapMigrate(
        {{QStringLiteral("caller_cwd"), wt}}).object();
    for (const QJsonObject &resp : {convert, migrated}) {
        EXPECT_EQ(resp.value(QStringLiteral("code")).toString(),
                  QStringLiteral("worktree_write"))
            << QJsonDocument(resp).toJson().toStdString();
        EXPECT_TRUE(resp.value(QStringLiteral("error")).toString().contains(root))
            << "the refusal must name the main checkout to write from";
    }

    // The way out for a row an older build registered here stays open.
    const QJsonObject dereg = rc.cmdRoadmapMigrate(
        {{QStringLiteral("caller_cwd"), wt},
         {QStringLiteral("op"), QStringLiteral("deregister")},
         {QStringLiteral("dry_run"), true}}).object();
    EXPECT_NE(dereg.value(QStringLiteral("code")).toString(), QStringLiteral("worktree_write"));

    RoadmapStore store(RoadmapStore::defaultPath(), RoadmapStore::kDefaultHistoryCapBytes,
                       RoadmapStore::Access::Interactive);
    ASSERT_TRUE(store.open());
    EXPECT_FALSE(store.readProjectByRoot(wt)) << "the worktree was registered";
    EXPECT_TRUE(store.readProjectByRoot(root)) << "the project's own row went";
}

TEST(RoadmapSubdirDispatch, Inv4WorktreeOfAProjectWithNoRoadmapIsUnchanged) {
    // The redirect must hold only where the main checkout really is the
    // project. Point the back-reference at a directory that holds no roadmap
    // and the worktree must answer for itself, exactly as before.
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    guard.setEnv("XDG_DATA_HOME",
                 QDir(tmp.path()).filePath(QStringLiteral("xdg")).toUtf8());

    const QString bare = QDir(tmp.path()).filePath(QStringLiteral("bare-main"));

    const QString wtRaw = QDir(tmp.path()).filePath(QStringLiteral("wt"));
    ASSERT_TRUE(writeFile(wtRaw + QStringLiteral("/ROADMAP.md"),
                          QByteArray(kRoadmap)));
    ASSERT_TRUE(linkWorktree(wtRaw, bare + QStringLiteral("/.git/worktrees/wt")));
    const QString wt = QFileInfo(wtRaw).canonicalFilePath();

    QJsonObject req;
    req[QStringLiteral("caller_cwd")] = wt;
    RemoteControl rc(nullptr);
    const QJsonObject r = rc.cmdRoadmapQueryForTest(req).object();

    // It answers from its own file rather than being redirected to a root that
    // has nothing to answer with.
    EXPECT_TRUE(r.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(r).toJson().toStdString();
    EXPECT_EQ(r.value(QStringLiteral("source")).toString(),
              QStringLiteral("markdown"));
}

// ANTS-6643 — a `.git` file only claims to be a worktree. One unpacked from an
// archive can name a real project's worktree dir; git's back-reference in
// that dir names a different `.git`, so the folder answers for itself.
TEST(RoadmapSubdirDispatch, Ants6643ForeignGitFileIsNotAWorktree) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = seedProject(guard, tmp);
    ASSERT_FALSE(root.isEmpty());
    ASSERT_TRUE(migrate(root));
    const QString admin = root + QStringLiteral("/.git/worktrees/proj-wt");
    ASSERT_TRUE(linkWorktree(QDir(tmp.path()).filePath(QStringLiteral("proj-wt")), admin));

    const QString foreignRaw = QDir(tmp.path()).filePath(QStringLiteral("unpacked"));
    ASSERT_TRUE(writeFile(foreignRaw + QStringLiteral("/ROADMAP.md"), QByteArray(kRoadmap)));
    ASSERT_TRUE(writeFile(foreignRaw + QStringLiteral("/.git"),
                          (QStringLiteral("gitdir: ") + admin + QLatin1Char('\n')).toUtf8()));
    const QString foreign = QFileInfo(foreignRaw).canonicalFilePath();
    ASSERT_FALSE(foreign.isEmpty());

    QJsonObject req;
    req[QStringLiteral("caller_cwd")] = foreign;
    RemoteControl rc(nullptr);
    const QJsonObject r = rc.cmdRoadmapQueryForTest(req).object();
    ASSERT_TRUE(r.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(r).toJson().toStdString();
    EXPECT_EQ(r.value(QStringLiteral("source")).toString(), QStringLiteral("markdown"))
        << "a .git file whose worktree dir names another .git was read as that "
           "project's worktree, so its writes would key to that project's store";
}

// --------------------------------------------------------------- ANTS-4885 --
//
// `source` is served from m_roadmapCacheSource, derived per cache FILL from
// the filling caller's own project resolution, and the cache is keyed on the
// roadmap's path and mtime — not on caller_cwd. Two callers resolving to
// different projects over one file therefore shared an entry, and the second
// was told the first's backend.
//
// That was reachable while the dispatch was keyed on caller_cwd: a root call
// and a subdirectory call resolved differently over the same file. Since
// ANTS-4884 both resolve to the same project, so one instance answering both
// must now agree. This is the case that says so, on ONE RemoteControl —
// INV-1 above deliberately uses two, to keep the cache out of its measurement.

TEST(RoadmapSubdirDispatch, Ants4885OneInstanceAgreesAcrossRootAndSubdirectory) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = seedProject(guard, tmp);
    ASSERT_FALSE(root.isEmpty());
    ASSERT_TRUE(migrate(root));

    RemoteControl rc(nullptr);

    QJsonObject subReq;
    subReq[QStringLiteral("caller_cwd")] = subOf(root);
    const QJsonObject a = rc.cmdRoadmapQueryForTest(subReq).object();
    ASSERT_TRUE(a.value(QStringLiteral("ok")).toBool());

    QJsonObject rootReq;
    rootReq[QStringLiteral("caller_cwd")] = root;
    const QJsonObject b = rc.cmdRoadmapQueryForTest(rootReq).object();
    ASSERT_TRUE(b.value(QStringLiteral("ok")).toBool());

    EXPECT_EQ(a.value(QStringLiteral("source")).toString(),
              QStringLiteral("store"));
    EXPECT_EQ(a.value(QStringLiteral("source")).toString(),
              b.value(QStringLiteral("source")).toString())
        << "one instance reported two backends for one roadmap file";
}

// ANTS-8072 — a ROADMAP.md that is a symlink out of the project is not found,
// so no verb reads or rewrites its target.
TEST(RoadmapSubdirDispatch, Ants8072RoadmapSymlinkOutOfTheProjectIsIgnored) {
    ants_test::XdgGuard guard;
    QTemporaryDir outside, tmp;
    ASSERT_TRUE(outside.isValid() && tmp.isValid());
    guard.setEnv("XDG_DATA_HOME",
                 QDir(tmp.path()).filePath(QStringLiteral("xdg")).toUtf8());
    const QString victim = QDir(outside.path()).filePath(QStringLiteral("victim.md"));
    ASSERT_TRUE(writeFile(victim, QByteArray(kRoadmap)));
    ASSERT_TRUE(QFile::link(victim, QDir(tmp.path()).filePath(QStringLiteral("ROADMAP.md"))));

    QJsonObject req;
    req[QStringLiteral("caller_cwd")] = QFileInfo(tmp.path()).canonicalFilePath();
    RemoteControl rc(nullptr);
    const QJsonObject resp = rc.cmdRoadmapQueryForTest(req).object();
    EXPECT_EQ(resp.value(QStringLiteral("code")).toString(),
              QStringLiteral("no_roadmap_loaded"))
        << QJsonDocument(resp).toJson().toStdString();
}

// ANTS-8083 — a refused init leaves no skeleton, and roadmap_exists says how a
// file outside the root is registered.
TEST(RoadmapSubdirDispatch, Ants8083InitRefusals) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    // The project root must not be under the temp folder, which the verb
    // refuses before it writes anything.
    QTemporaryDir here(QDir::currentPath() + QStringLiteral("/ants8083-XXXXXX"));
    ASSERT_TRUE(tmp.isValid() && here.isValid());
    const QString root = QFileInfo(here.path()).canonicalFilePath();
    if (RoadmapMigrateVerb::isTransientRoot(root))
        GTEST_SKIP() << "the test runs from a temporary folder";
    // A repository of its own, so no roadmap above the build folder is seen.
    ASSERT_TRUE(QDir(root).mkpath(QStringLiteral(".git")));
    guard.setEnv("XDG_DATA_HOME", tmp.path().toLocal8Bit());
    const QString other = QFileInfo(tmp.path()).canonicalFilePath() + QStringLiteral("/other");
    ASSERT_TRUE(writeFile(other + QStringLiteral("/ROADMAP.md"), QByteArray(kRoadmap)));
    RoadmapMigrateVerb::Request taken;
    taken.projectRoot = other;
    taken.projectName = QStringLiteral("other");
    taken.exportSlug  = QStringLiteral("taken");
    taken.changedAt   = QStringLiteral("2026-12-01T00:00:00Z");
    taken.backup      = false;
    ASSERT_TRUE(RoadmapMigrateVerb::run(RoadmapStore::defaultPath(), taken)
                    .value(QStringLiteral("ok")).toBool());

    QJsonObject req{{QStringLiteral("caller_cwd"), root},
                    {QStringLiteral("op"), QStringLiteral("init")},
                    {QStringLiteral("export_slug"), QStringLiteral("taken")},
                    {QStringLiteral("backup"), false}};
    RemoteControl rc(nullptr);
    const QJsonObject refused = rc.cmdRoadmapMigrate(req).object();
    EXPECT_EQ(refused.value(QStringLiteral("code")).toString(), QStringLiteral("slug_collision"))
        << QJsonDocument(refused).toJson().toStdString();
    EXPECT_FALSE(QFileInfo::exists(root + QStringLiteral("/ROADMAP.md")));

    ASSERT_TRUE(writeFile(root + QStringLiteral("/docs/ROADMAP.md"), QByteArray(kRoadmap)));
    const QJsonObject exists = rc.cmdRoadmapMigrate(req).object();
    EXPECT_EQ(exists.value(QStringLiteral("code")).toString(), QStringLiteral("roadmap_exists"));
    EXPECT_TRUE(exists.value(QStringLiteral("error")).toString()
                    .contains(QStringLiteral("project_settings")));
}
