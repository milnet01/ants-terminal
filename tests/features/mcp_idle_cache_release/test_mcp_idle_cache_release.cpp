// ANTS-5208 — an idle shared-lane worker frees RemoteControl's parse caches.
// See tests/features/mcp_idle_cache_release/spec.md.

#include <gtest/gtest.h>

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QThread>

#include <atomic>
#include <memory>

#include "../../_support/srcgrep.h"
#include "claudeintegration.h"
#include "remotecontrol.h"
#include "roadmapparse.h"
#include "rootprovider.h"

namespace {

// An ants-v1 roadmap, padded past RemoteControl::kRoadmapMinParseableSize.
QByteArray roadmapDoc() {
    QByteArray b = "# Roadmap\n\n";
    for (int i = 0; i < 30; ++i)
        b += "Padding to clear the minimum-parseable-size gate. \n";
    b += "\n## Section One\n\n"
         "- \xF0\x9F\x93\x8B [TEST-0001] **First headline.**\n"
         "  A body.\n"
         "- \xE2\x9C\x85 [TEST-0002] **Second headline.**\n"
         "  Another body.\n";
    return b;
}

QStringList idsOf(const QJsonObject &resp) {
    QStringList ids;
    for (const auto &v : resp.value(QStringLiteral("bullets")).toArray())
        ids << v.toObject().value(QStringLiteral("id")).toString();
    return ids;
}

bool waitFor(const std::function<bool()> &done, int ms = 5000) {
    QElapsedTimer t;
    t.start();
    while (!done() && t.elapsed() < ms) {
        QCoreApplication::processEvents();
        QThread::msleep(5);
    }
    return done();
}

}  // namespace

// INV-1 — releaseIdleCaches drops all three caches; the next query answers
// as before.
TEST(McpIdleCacheRelease, Inv1ReleaseDropsEveryCache) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = QFileInfo(tmp.path()).canonicalFilePath();
    QFile r(root + QStringLiteral("/ROADMAP.md"));
    ASSERT_TRUE(r.open(QIODevice::WriteOnly));
    r.write(roadmapDoc());
    r.close();
    QFile c(root + QStringLiteral("/CHANGELOG.md"));
    ASSERT_TRUE(c.open(QIODevice::WriteOnly));
    c.write("# Changelog\n\n## [Unreleased]\n\n### Added\n\n- **A thing.** (TEST-1)\n");
    c.close();

    RemoteControl rc(nullptr);
    QJsonObject all{{QStringLiteral("caller_cwd"), root},
                    {QStringLiteral("status"), QStringLiteral("all")}};
    QJsonObject section = all;
    section[QStringLiteral("section")] = QStringLiteral("section-one");
    const QJsonObject before = rc.cmdRoadmapQuery(all).object();
    ASSERT_TRUE(before.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(before).toJson().toStdString();
    rc.cmdRoadmapQuery(section);
    const QJsonObject cl = rc.cmdChangelogQuery(
        QJsonObject{{QStringLiteral("caller_cwd"), root}}).object();
    ASSERT_TRUE(cl.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(cl).toJson().toStdString();
    ASSERT_TRUE(rc.roadmapCacheHeldForTest()) << "the roadmap query cached nothing";
    ASSERT_GT(rc.sectionCacheSizeForTest(), 0) << "the section query cached nothing";
    ASSERT_TRUE(rc.changelogCacheHeldForTest()) << "the changelog query cached nothing";

    // Give this thread a parse memo to drop.
    RoadmapParse::parseBullets(QString::fromUtf8(roadmapDoc()));

    rc.releaseIdleCaches();
    EXPECT_FALSE(RoadmapParse::releaseParseMemo()) << "the parse memo was kept";
    EXPECT_FALSE(rc.roadmapCacheHeldForTest()) << "the roadmap cache was kept";
    EXPECT_EQ(rc.sectionCacheSizeForTest(), 0) << "the section cache was kept";
    EXPECT_FALSE(rc.changelogCacheHeldForTest()) << "the changelog cache was kept";

    const QJsonObject after = rc.cmdRoadmapQuery(all).object();
    EXPECT_EQ(idsOf(after), idsOf(before)) << "a query after the release answered differently";
}

// ANTS-7348 — the review-lane partition cache was never released, so an idle
// worker kept the last project's partition.
TEST(McpIdleCacheRelease, Ants7348ReleaseDropsTheLanePartition) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = QFileInfo(tmp.path()).canonicalFilePath();
    ants::ServerCwdRootProvider roots;
    RemoteControl rc(nullptr, nullptr, &roots);
    const QJsonObject reply = rc.cmdColdEyesPartition(
        QJsonObject{{QStringLiteral("caller_cwd"), root}}).object();
    ASSERT_TRUE(reply.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(reply).toJson().toStdString();
    ASSERT_TRUE(rc.coldEyesCacheHeldForTest()) << "the partition query cached nothing";

    rc.releaseIdleCaches();
    EXPECT_FALSE(rc.coldEyesCacheHeldForTest()) << "the partition cache was kept";
}

// INV-2 — a burst of queued shared-lane jobs runs the hook once, after the
// last, on the worker; a bulk-lane job never runs it.
TEST(McpIdleCacheRelease, Inv2SharedLaneRunsHookOnceWhenItDrains) {
    // Declared before the integration: a job still queued at the end runs
    // inside ~ClaudeIntegration's join and must not touch a destroyed local.
    std::atomic<int> hookRuns{0};
    std::atomic<int> jobsDone{0};
    std::atomic<int> jobsDoneAtHook{-1};
    std::atomic<QThread *> hookThread{nullptr};
    std::atomic<QThread *> jobThread{nullptr};
    std::atomic<bool> bulkDone{false};
    std::atomic<bool> release{false};
    std::atomic<int> runsAtSentinel{-1};
    auto owned = std::make_unique<ClaudeIntegration>();
    ClaudeIntegration &ci = *owned;
    ci.setSharedLaneIdleHook([&] {
        hookThread.store(QThread::currentThread());
        jobsDoneAtHook.store(jobsDone.load());
        ++hookRuns;
    });

    // The first job holds the lane until the other two are queued behind it.
    ASSERT_TRUE(ci.postWorkerJob([&] {
        jobThread.store(QThread::currentThread());
        while (!release.load()) QThread::msleep(1);
        ++jobsDone;
    }));
    EXPECT_TRUE(ci.postWorkerJob([&] { ++jobsDone; }));
    EXPECT_TRUE(ci.postWorkerJob([&] { ++jobsDone; }));
    release.store(true);
    ASSERT_TRUE(waitFor([&] { return hookRuns.load() >= 1; })) << "the hook never ran";
    // A later job on the same thread sees every hook the burst ran.
    ASSERT_TRUE(ci.postWorkerJob([&] { runsAtSentinel.store(hookRuns.load()); }));
    ASSERT_TRUE(waitFor([&] { return hookRuns.load() > runsAtSentinel.load()
                                  && runsAtSentinel.load() >= 0; }));
    EXPECT_EQ(runsAtSentinel.load(), 1) << "the hook ran before the queued jobs finished";
    EXPECT_EQ(jobThread.load(), hookThread.load()) << "the hook ran off the shared-lane worker";
    EXPECT_EQ(jobsDoneAtHook.load(), 3) << "the hook ran before the last job";

    const int beforeBulk = hookRuns.load();
    ASSERT_TRUE(ci.postWorkerJob([&] { bulkDone.store(true); },
                                 ClaudeIntegration::DispatchLane::Bulk));
    ASSERT_TRUE(waitFor([&] { return bulkDone.load(); }));
    // Joining the workers waits out anything that follows the bulk job.
    owned.reset();
    EXPECT_EQ(hookRuns.load(), beforeBulk) << "a bulk-lane job ran the hook";
}

// INV-3 — both processes install the hook on their RemoteControl.
TEST(McpIdleCacheRelease, Inv3BothProcessesInstallTheHook) {
    const std::string mcpd = ants_test::stripComments(
        ants_test::slurpFile(ANTS_SOURCE_DIR "/src/mcpdmain.cpp"));
    const std::string mw = ants_test::stripComments(
        ants_test::slurpFile(ANTS_SOURCE_DIR "/src/mainwindow.cpp"));
    for (const auto *src : {&mcpd, &mw}) {
        const char *name = src == &mcpd ? "mcpdmain.cpp" : "mainwindow.cpp";
        const std::string flat = ants_test::squashWhitespace(*src);
        EXPECT_NE(flat.find("setSharedLaneIdleHook("), std::string::npos)
            << name << " installs no shared-lane idle hook";
        EXPECT_NE(flat.find("releaseIdleCaches();"), std::string::npos)
            << name << "'s hook does not release the caches";
    }
}
