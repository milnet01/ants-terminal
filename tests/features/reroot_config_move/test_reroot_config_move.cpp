// Feature-conformance test for ANTS-7887 — a rerooted project's saved
// terminal state follows it. Contract: tests/features/reroot_config_move/spec.md,
// which points at docs/specs/ANTS-7887-reroot-config-move.md.
//
// INV-1 and INV-2 drive RoadmapMigrateVerb::reroot on a store in a
// QTemporaryDir, as tests/features/roadmap_migrate_verb does. INV-3 to INV-7
// and INV-9 drive ConfigMove directly. INV-8 is a source scrape of the
// startup fold's function plus a behavioural leg on ClaudeIntegration.

#include <gtest/gtest.h>

#include "../../_support/srcgrep.h"
#include "../../_support/xdg_guard.h"
#include "claudeintegration.h"
#include "config.h"
#include "configmove.h"
#include "roadmapmigrateverb.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>

#include <sys/wait.h>
#include <unistd.h>

#include <string>

#ifndef ANTS_SRC_DIR
#  error "ANTS_SRC_DIR compile definition required"
#endif

namespace {

bool writeFile(const QString &path, const QByteArray &bytes) {
    if (!QDir().mkpath(QFileInfo(path).absolutePath())) return false;
    QFile f(path);
    return f.open(QIODevice::WriteOnly | QIODevice::Truncate)
           && f.write(bytes) == bytes.size();
}

QByteArray demoRoadmap() {
    return "<!-- ants-roadmap-format: 1 -->\n\n# Demo — Roadmap\n\n## Work\n\n"
           "- \xF0\x9F\x93\x8B [DEMO-0001] **An open item.**\n"
           "  Layman: A thing.\n  Kind: implement.\n  Source: test.\n";
}

// A canonical project root holding a ROADMAP.md, or empty on failure.
QString makeProjectRoot(const QTemporaryDir &dir, const QString &leaf) {
    const QString root = dir.filePath(leaf);
    if (!writeFile(root + QStringLiteral("/ROADMAP.md"), demoRoadmap())) return QString();
    return QFileInfo(root).canonicalFilePath();
}

// Registers a project at dir/old and returns its canonical root.
QString registerDemo(const QTemporaryDir &dir, const QString &storePath) {
    const QString root = makeProjectRoot(dir, QStringLiteral("old"));
    RoadmapMigrateVerb::Request r;
    r.projectRoot = root;
    r.projectName = QStringLiteral("Demo");
    r.exportSlug  = QStringLiteral("demo");
    r.changedAt   = QStringLiteral("2026-08-06T10:00:00Z");
    if (root.isEmpty() || !RoadmapMigrateVerb::run(storePath, r).value(QStringLiteral("ok")).toBool())
        return QString();
    return root;
}

// Moves dir/old to dir/moved and returns the moved tree's canonical root.
QString moveTree(const QTemporaryDir &dir, const QString &oldRoot) {
    const QString moved = dir.filePath(QStringLiteral("moved"));
    if (!QDir().rename(oldRoot, moved)) return QString();
    return QFileInfo(moved).canonicalFilePath();
}

RoadmapMigrateVerb::RerootRequest rerootReq(const QString &newRoot, const QString &moveDir) {
    RoadmapMigrateVerb::RerootRequest r;
    r.newRoot       = newRoot;
    r.exportSlug    = QStringLiteral("demo");
    r.configMoveDir = moveDir;
    return r;
}

QStringList dirEntries(const QString &dir) {
    return QDir(dir).entryList(QDir::Files | QDir::System | QDir::Hidden, QDir::Name);
}

QJsonObject bucket(double lifetime, const QJsonObject &monthly,
                   const QString &since, const QString &updated) {
    return QJsonObject{{QStringLiteral("lifetime"), lifetime},
                       {QStringLiteral("monthly"), monthly},
                       {QStringLiteral("since"), since},
                       {QStringLiteral("updated"), updated}};
}

QByteArray request(const QString &from, const QString &to) {
    return QJsonDocument(QJsonObject{{QStringLiteral("format"), QStringLiteral("ants-config-move/1")},
                                     {QStringLiteral("from"), from},
                                     {QStringLiteral("to"), to}})
        .toJson(QJsonDocument::Compact);
}

// A pid no process holds: a child that has already been reaped.
qint64 deadPid() {
    const pid_t pid = ::fork();
    if (pid == 0) ::_exit(0);
    int status = 0;
    ::waitpid(pid, &status, 0);
    return pid;
}

}  // namespace

// INV-1 — a real reroot queues exactly one move, from the stored root.
TEST(RerootConfigMove, Inv1ARealRerootQueuesOneMove) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString storePath = dir.filePath(QStringLiteral("store.sqlite"));
    const QString moveDir = dir.filePath(QStringLiteral("config-moves"));
    const QString oldRoot = registerDemo(dir, storePath);
    ASSERT_FALSE(oldRoot.isEmpty());
    const QString moved = moveTree(dir, oldRoot);
    ASSERT_FALSE(moved.isEmpty());

    const QJsonObject env = RoadmapMigrateVerb::reroot(storePath, rerootReq(moved, moveDir));
    ASSERT_TRUE(env.value(QStringLiteral("rerooted")).toBool())
        << QJsonDocument(env).toJson().toStdString();
    EXPECT_TRUE(env.value(QStringLiteral("config_move_queued")).toBool())
        << QJsonDocument(env).toJson().toStdString();

    const QStringList files = dirEntries(moveDir);
    ASSERT_EQ(files.size(), 1) << files.join(QLatin1Char(' ')).toStdString();
    EXPECT_TRUE(files.first().endsWith(QLatin1String(".json")));
    QFile f(QDir(moveDir).filePath(files.first()));
    ASSERT_TRUE(f.open(QIODevice::ReadOnly));
    const QJsonObject o = QJsonDocument::fromJson(f.readAll()).object();
    EXPECT_EQ(o.value(QStringLiteral("from")).toString(),
              env.value(QStringLiteral("previous_root")).toString());
    EXPECT_EQ(o.value(QStringLiteral("to")).toString(),
              env.value(QStringLiteral("project_root")).toString());
    EXPECT_EQ(o.value(QStringLiteral("from")).toString(), oldRoot);
}

// INV-1 — a reroot whose roots nest is not queued, and the reply says why.
TEST(RerootConfigMove, Inv1ANestedRerootReportsNotQueued) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString storePath = dir.filePath(QStringLiteral("store.sqlite"));
    const QString moveDir = dir.filePath(QStringLiteral("config-moves"));
    const QString oldRoot = registerDemo(dir, storePath);
    ASSERT_FALSE(oldRoot.isEmpty());
    const QString inner = makeProjectRoot(dir, QStringLiteral("old/sub"));
    ASSERT_FALSE(inner.isEmpty());

    RoadmapMigrateVerb::RerootRequest r = rerootReq(inner, moveDir);
    r.confirm = true;   // the old root still exists around the new one
    const QJsonObject env = RoadmapMigrateVerb::reroot(storePath, r);
    ASSERT_TRUE(env.value(QStringLiteral("rerooted")).toBool())
        << QJsonDocument(env).toJson().toStdString();
    EXPECT_TRUE(env.contains(QStringLiteral("config_move_queued")));
    EXPECT_FALSE(env.value(QStringLiteral("config_move_queued")).toBool());
    EXPECT_FALSE(env.value(QStringLiteral("config_move_error")).toString().isEmpty());
    EXPECT_TRUE(dirEntries(moveDir).isEmpty()) << dirEntries(moveDir).join(QLatin1Char(' ')).toStdString();
}

// INV-2 — a dry run, an unchanged reroot and a refusal queue nothing.
TEST(RerootConfigMove, Inv2NothingElseQueuesOne) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString storePath = dir.filePath(QStringLiteral("store.sqlite"));
    const QString moveDir = dir.filePath(QStringLiteral("config-moves"));
    const QString oldRoot = registerDemo(dir, storePath);
    ASSERT_FALSE(oldRoot.isEmpty());

    // confirm_required: the old root still exists, and a copy sits elsewhere.
    const QString copy = makeProjectRoot(dir, QStringLiteral("copy"));
    ASSERT_FALSE(copy.isEmpty());
    const QJsonObject refused = RoadmapMigrateVerb::reroot(storePath, rerootReq(copy, moveDir));
    EXPECT_EQ(refused.value(QStringLiteral("code")).toString(), QStringLiteral("confirm_required"));
    EXPECT_FALSE(refused.contains(QStringLiteral("config_move_queued")));

    // unchanged: rerooting onto the stored root.
    const QJsonObject same = RoadmapMigrateVerb::reroot(storePath, rerootReq(oldRoot, moveDir));
    EXPECT_TRUE(same.value(QStringLiteral("unchanged")).toBool());
    EXPECT_FALSE(same.contains(QStringLiteral("config_move_queued")));

    // dry run of a real move.
    const QString moved = moveTree(dir, oldRoot);
    ASSERT_FALSE(moved.isEmpty());
    RoadmapMigrateVerb::RerootRequest dry = rerootReq(moved, moveDir);
    dry.dryRun = true;
    const QJsonObject preview = RoadmapMigrateVerb::reroot(storePath, dry);
    EXPECT_TRUE(preview.value(QStringLiteral("dry_run")).toBool());
    EXPECT_FALSE(preview.contains(QStringLiteral("config_move_queued")));

    EXPECT_TRUE(dirEntries(moveDir).isEmpty()) << dirEntries(moveDir).join(QLatin1Char(' ')).toStdString();
}

// INV-3 — a bucket merges into an existing one rather than replacing it.
TEST(RerootConfigMove, Inv3ABucketMergesNotReplaces) {
    ConfigMove::Maps m;
    m.tokensByProject[QStringLiteral("/p/a")] = bucket(
        10, {{QStringLiteral("2026-11"), 4}, {QStringLiteral("2026-12"), 6}},
        QStringLiteral("2026-10-01"), QStringLiteral("2026-12-01T00:00:00"));
    m.tokensByProject[QStringLiteral("/q/a")] = bucket(
        5, {{QStringLiteral("2026-12"), 5}},
        QStringLiteral("2026-11-15"), QStringLiteral("2026-12-07T00:00:00"));

    EXPECT_TRUE(ConfigMove::apply(m, QStringLiteral("/p/a"), QStringLiteral("/q/a")));
    EXPECT_FALSE(m.tokensByProject.contains(QStringLiteral("/p/a")));
    const QJsonObject to = m.tokensByProject.value(QStringLiteral("/q/a")).toObject();
    EXPECT_EQ(to.value(QStringLiteral("lifetime")).toDouble(), 15);
    const QJsonObject monthly = to.value(QStringLiteral("monthly")).toObject();
    EXPECT_EQ(monthly.value(QStringLiteral("2026-11")).toDouble(), 4);
    EXPECT_EQ(monthly.value(QStringLiteral("2026-12")).toDouble(), 11);
    EXPECT_EQ(to.value(QStringLiteral("since")).toString(), QStringLiteral("2026-10-01"));
    EXPECT_EQ(to.value(QStringLiteral("updated")).toString(), QStringLiteral("2026-12-07T00:00:00"));
}

// INV-4 — both maps move by path, not by string prefix.
TEST(RerootConfigMove, Inv4BothMapsMoveByPath) {
    ConfigMove::Maps m;
    const QJsonObject state{{QStringLiteral("tab"), 1}};
    m.roadmapViewState[QStringLiteral("/p/a/ROADMAP.md")] = state;
    m.roadmapViewState[QStringLiteral("/p/a/docs/ROADMAP.md")] = state;
    m.roadmapViewState[QStringLiteral("/p/a-old/ROADMAP.md")] = state;
    m.tokensByProject[QStringLiteral("/p/a/sub")] = bucket(1, {}, QString(), QString());
    m.tokensByProject[QStringLiteral("/p/a-old")] = bucket(2, {}, QString(), QString());

    EXPECT_TRUE(ConfigMove::apply(m, QStringLiteral("/p/a"), QStringLiteral("/q/a")));
    EXPECT_EQ(QStringList(m.roadmapViewState.keys()),
              (QStringList{QStringLiteral("/p/a-old/ROADMAP.md"),
                           QStringLiteral("/q/a/ROADMAP.md"),
                           QStringLiteral("/q/a/docs/ROADMAP.md")}));
    EXPECT_EQ(QStringList(m.tokensByProject.keys()),
              (QStringList{QStringLiteral("/p/a-old"), QStringLiteral("/q/a/sub")}));
}

// INV-5 — applying a move twice equals applying it once.
TEST(RerootConfigMove, Inv5ApplyingTwiceEqualsOnce) {
    ConfigMove::Maps m;
    m.tokensByProject[QStringLiteral("/p/a")] = bucket(
        10, {{QStringLiteral("2026-12"), 6}}, QStringLiteral("2026-10-01"),
        QStringLiteral("2026-12-01T00:00:00"));
    m.tokensByProject[QStringLiteral("/q/a")] = bucket(
        5, {{QStringLiteral("2026-12"), 5}}, QStringLiteral("2026-11-15"),
        QStringLiteral("2026-12-07T00:00:00"));
    m.roadmapViewState[QStringLiteral("/p/a/ROADMAP.md")] = QJsonObject{{QStringLiteral("t"), 1}};

    ASSERT_TRUE(ConfigMove::apply(m, QStringLiteral("/p/a"), QStringLiteral("/q/a")));
    const QJsonObject tokensOnce = m.tokensByProject, viewOnce = m.roadmapViewState;
    EXPECT_FALSE(ConfigMove::apply(m, QStringLiteral("/p/a"), QStringLiteral("/q/a")));
    EXPECT_EQ(m.tokensByProject, tokensOnce);
    EXPECT_EQ(m.roadmapViewState, viewOnce);
}

// INV-6 — one terminal applies a request, once.
TEST(RerootConfigMove, Inv6OneTerminalAppliesARequestOnce) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString d = dir.path();
    ASSERT_TRUE(writeFile(d + QStringLiteral("/1000-1.json"),
                          request(QStringLiteral("/p/a"), QStringLiteral("/q/a"))));

    // The first claimer is this (live) process, so the second cannot adopt
    // its claim as a dead one's.
    const qint64 self = ::getpid();
    const QString selfClaim = QStringLiteral("1000-1.claimed-") + QString::number(self);
    const QList<ConfigMove::Request> first = ConfigMove::claim(d, self);
    ASSERT_EQ(first.size(), 1);
    EXPECT_EQ(first.first().from, QStringLiteral("/p/a"));
    EXPECT_EQ(first.first().to, QStringLiteral("/q/a"));
    EXPECT_TRUE(ConfigMove::claim(d, 222).isEmpty()) << "a second terminal claimed it too";

    // A failed save keeps the claim under the claimer's pid.
    ConfigMove::settle(first, false);
    EXPECT_EQ(dirEntries(d), QStringList{selfClaim});

    // A claim whose pid is gone is adopted; a live claimer's is not.
    const QString dead = QString::number(deadPid());
    ASSERT_TRUE(QFile::rename(d + QLatin1Char('/') + selfClaim,
                              d + QStringLiteral("/1000-1.claimed-") + dead));
    ASSERT_TRUE(writeFile(d + QStringLiteral("/2000-1.claimed-") + QString::number(self),
                          request(QStringLiteral("/p/b"), QStringLiteral("/q/b"))));
    const QList<ConfigMove::Request> adopted = ConfigMove::claim(d, 333);
    ASSERT_EQ(adopted.size(), 1);
    EXPECT_EQ(adopted.first().from, QStringLiteral("/p/a"));

    ConfigMove::settle(adopted, true);
    EXPECT_EQ(dirEntries(d),
              QStringList{QStringLiteral("2000-1.claimed-") + QString::number(self)});
}

// INV-6, ANTS-8083 — a claim under this process's pid that it never made is a
// crashed terminal's, and is adopted once.
TEST(RerootConfigMove, Inv6AdoptsACrashedClaimWithOurPid) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString d = dir.path();
    const qint64 self = ::getpid();
    ASSERT_TRUE(writeFile(d + QStringLiteral("/3000-1.claimed-") + QString::number(self),
                          request(QStringLiteral("/p/c"), QStringLiteral("/q/c"))));
    EXPECT_EQ(ConfigMove::claim(d, self).size(), 1);
    EXPECT_TRUE(ConfigMove::claim(d, self).isEmpty()) << "its own claim, applied twice";
}

// INV-6 — requests apply oldest first, so a chain a -> b -> c lands on c.
TEST(RerootConfigMove, Inv6ClaimsOldestFirst) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString d = dir.path();
    ASSERT_TRUE(writeFile(d + QStringLiteral("/900-7.json"), request(QStringLiteral("/a"), QStringLiteral("/b"))));
    ASSERT_TRUE(writeFile(d + QStringLiteral("/1000-3.json"), request(QStringLiteral("/b"), QStringLiteral("/c"))));
    const QList<ConfigMove::Request> got = ConfigMove::claim(d, 111);
    ASSERT_EQ(got.size(), 2);
    EXPECT_EQ(got.at(0).from, QStringLiteral("/a")) << "900 sorts before 1000 by number, not by text";
    EXPECT_EQ(got.at(1).from, QStringLiteral("/b"));
}

// INV-7 — untrusted requests apply nothing and are deleted.
TEST(RerootConfigMove, Inv7UntrustedRequestsApplyNothing) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString d = dir.path() + QStringLiteral("/moves");
    ASSERT_TRUE(QDir().mkpath(d));
    const QString target = dir.filePath(QStringLiteral("target.json"));
    ASSERT_TRUE(writeFile(target, request(QStringLiteral("/p/a"), QStringLiteral("/q/a"))));
    ASSERT_TRUE(QFile::link(target, d + QStringLiteral("/1-1.json")));   // a symlink
    QByteArray big = request(QStringLiteral("/p/a"), QStringLiteral("/q/a"));
    big.append(QByteArray(5 * 1024, ' '));
    ASSERT_TRUE(writeFile(d + QStringLiteral("/2-1.json"), big));        // 5 KiB
    ASSERT_TRUE(writeFile(d + QStringLiteral("/3-1.json"),
        QJsonDocument(QJsonObject{{QStringLiteral("format"), QStringLiteral("ants-config-move/2")},
                                  {QStringLiteral("from"), QStringLiteral("/p/a")},
                                  {QStringLiteral("to"), QStringLiteral("/q/a")}}).toJson()));
    ASSERT_TRUE(writeFile(d + QStringLiteral("/4-1.json"),
                          request(QStringLiteral("/p/a"), QStringLiteral("q/a"))));     // relative
    ASSERT_TRUE(writeFile(d + QStringLiteral("/5-1.json"),
                          request(QStringLiteral("/p/a"), QStringLiteral("/p/a"))));    // equal
    ASSERT_TRUE(writeFile(d + QStringLiteral("/6-1.json"),
                          request(QStringLiteral("/p/a"), QStringLiteral("/p/a/b"))));  // under
    ASSERT_TRUE(writeFile(d + QStringLiteral("/7-1.json"),
        QJsonDocument(QJsonObject{{QStringLiteral("format"), QStringLiteral("ants-config-move/1")},
                                  {QStringLiteral("from"), QStringLiteral("/p/a")},
                                  {QStringLiteral("to"), QStringLiteral("/q/a")},
                                  {QStringLiteral("extra"), 1}}).toJson()));            // extra field

    EXPECT_TRUE(ConfigMove::claim(d, 111).isEmpty());
    EXPECT_TRUE(dirEntries(d).isEmpty()) << dirEntries(d).join(QLatin1Char(' ')).toStdString();
    EXPECT_TRUE(QFileInfo::exists(target)) << "deleting the symlink must not delete its target";
}

// A writer that died between its .tmp and its rename leaves a file claim()
// clears once it is old; a fresh one may still be renamed.
TEST(RerootConfigMove, StaleTempFilesAreCleared) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString d = dir.path();
    const QString stale = d + QStringLiteral("/1-1.json.tmp");
    const QString fresh = d + QStringLiteral("/2-1.json.tmp");
    ASSERT_TRUE(writeFile(stale, "{"));
    ASSERT_TRUE(writeFile(fresh, "{"));
    QFile f(stale);
    ASSERT_TRUE(f.open(QIODevice::ReadWrite));
    ASSERT_TRUE(f.setFileTime(QDateTime::currentDateTime().addSecs(-3600),
                              QFileDevice::FileModificationTime));
    f.close();
    EXPECT_TRUE(ConfigMove::claim(d, 111).isEmpty());
    EXPECT_EQ(dirEntries(d), QStringList{QStringLiteral("2-1.json.tmp")});
}

// INV-8 — moves apply after the startup peer fold, which the constructor runs
// through setupClaudeServices().
TEST(RerootConfigMove, Inv8MovesApplyAfterTheStartupPeerFold) {
    const std::string src = ants_test::slurpFile(std::string(ANTS_SRC_DIR) + "/mainwindow.cpp");
    const auto start = src.find("void MainWindow::setupClaudeServices() {");
    ASSERT_NE(start, std::string::npos);
    const auto end = src.find("\n}\n", start);
    ASSERT_NE(end, std::string::npos);
    const std::string body = src.substr(start, end - start);
    const auto lastFold = body.rfind("foldDeadPeers();");
    ASSERT_NE(lastFold, std::string::npos);
    // Two calls after it: the watcher's, and the startup one for requests
    // left while no terminal ran. Only the watcher's would wait for an event.
    const auto firstMove = body.find("applyConfigMoves();", lastFold);
    ASSERT_NE(firstMove, std::string::npos) << "no applyConfigMoves() after the startup fold";
    EXPECT_NE(body.find("applyConfigMoves();", firstMove + 1), std::string::npos)
        << "only the watcher applies moves; requests queued before the start wait";
    EXPECT_EQ(body.find("applyConfigMoves();"), firstMove)
        << "a move applied before the startup fold lets a dead helper recreate the old bucket";
}

// INV-8 — the live per-project counter follows the move.
TEST(RerootConfigMove, Inv8TheLiveCounterFollows) {
    ClaudeIntegration ci;
    ci.addSessionSavedBytesForTest(QStringLiteral("/p/a"), 100);
    ci.addSessionSavedBytesForTest(QStringLiteral("/q/a"), 7);
    ci.moveSessionProject(QStringLiteral("/p/a"), QStringLiteral("/q/a"));
    EXPECT_EQ(ci.sessionSavedBytesForProject(QStringLiteral("/q/a")), 107);
    EXPECT_EQ(ci.sessionSavedBytesForProject(QStringLiteral("/p/a")), 0);
    EXPECT_FALSE(ci.sessionSavedBytesByProject().contains(QStringLiteral("/p/a")));
}

// INV-9 — only the two maps change.
TEST(RerootConfigMove, Inv9OnlyTheTwoMapsChange) {
    QTemporaryDir home;
    ASSERT_TRUE(home.isValid());
    ants_test::XdgGuard g;
    g.setEnv("XDG_CONFIG_HOME", home.path().toUtf8());
    Config config = Config::defaults();
    QJsonObject raw = config.rawData();
    raw[QStringLiteral("audit_rule_pack_trust")] = QJsonObject{{QStringLiteral("/p/a"), QStringLiteral("abc")}};
    raw[QStringLiteral("claude_project_dirs")] = QJsonArray{QStringLiteral("/p/a")};
    raw[QStringLiteral("claude.tokens_saved_by_project")] =
        QJsonObject{{QStringLiteral("/p/a"), bucket(3, {}, QString(), QString())}};
    config.setRawData(raw);
    const QByteArray trustBefore = QJsonDocument(config.rawData().value(QStringLiteral("audit_rule_pack_trust")).toObject()).toJson();
    const QByteArray dirsBefore = QJsonDocument(config.rawData().value(QStringLiteral("claude_project_dirs")).toArray()).toJson();

    EXPECT_TRUE(ConfigMove::applyToConfig(config, QStringLiteral("/p/a"), QStringLiteral("/q/a")));
    EXPECT_TRUE(config.claudeTokensSavedByProject().contains(QStringLiteral("/q/a")));
    EXPECT_EQ(QJsonDocument(config.rawData().value(QStringLiteral("audit_rule_pack_trust")).toObject()).toJson(), trustBefore);
    EXPECT_EQ(QJsonDocument(config.rawData().value(QStringLiteral("claude_project_dirs")).toArray()).toJson(), dirsBefore);
}
