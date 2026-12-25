// ANTS-5311 — ants-mcpd usage snapshots. Contract:
// docs/specs/ANTS-5311-mcpd-usage-snapshots.md § 3 (see spec.md beside this).
//
// Every case works in a QTemporaryDir. Liveness is flock(2) on a lock file, and
// flock treats two open() calls in one process as two holders, so a test
// "holding" a writer's lock is an honest stand-in for a live ants-mcpd.

#include "../../_support/srcgrep.h"
#include "../../_support/xdg_guard.h"
#include "../standalone_mcp_server/mcpd_session.h"

#include "claudeintegration.h"
#include "mcpprojection.h"
#include "remotecontrol.h"
#include "tokenusageengine.h"

#include <gtest/gtest.h>

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QSaveFile>
#include <QTimeZone>

#include <atomic>
#include <limits>
#include <thread>

#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

using namespace TokenUsageEngine;

// Above Linux's largest possible pid, so no process can ever hold it.
constexpr int kDeadPid = 4194305;

namespace {

ToolCounter counter(int n, qint64 in, qint64 out) {
    ToolCounter c;
    c.nCalls = n;
    c.bytesIn = in;
    c.bytesOut = out;
    return c;
}

// Writes <stem>.json from the real serialiser, and <stem>.lock when asked.
void writeSnapshot(const QString &dir, const QString &stem,
                   const QHash<QString, ToolCounter> &tools,
                   const QHash<QString, qint64> &bytesByRoot, bool withLock = true) {
    QDir().mkpath(dir);
    QFile f(dir + QLatin1Char('/') + stem + QStringLiteral(".json"));
    ASSERT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
    f.write(QJsonDocument(snapshotToJson(tools, bytesByRoot, 1, 1, 2)).toJson());
    f.close();
    if (withLock) {
        QFile l(dir + QLatin1Char('/') + stem + QStringLiteral(".lock"));
        ASSERT_TRUE(l.open(QIODevice::WriteOnly));
    }
}

void writeRaw(const QString &path, const QByteArray &bytes) {
    QFile f(path);
    ASSERT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
    f.write(bytes);
}

// Holds <stem>.lock the way a live writer does. Returns the fd (close it to
// "exit").
int holdLock(const QString &dir, const QString &stem) {
    const QByteArray p = (dir + QLatin1Char('/') + stem + QStringLiteral(".lock")).toLocal8Bit();
    const int fd = ::open(p.constData(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    EXPECT_GE(fd, 0);
    EXPECT_EQ(::flock(fd, LOCK_EX | LOCK_NB), 0);
    return fd;
}

bool exists(const QString &dir, const QString &name) {
    return QFileInfo::exists(dir + QLatin1Char('/') + name);
}

}  // namespace

// INV-1
TEST(McpdUsageSnapshots, RoundTrip) {
    ToolCounter a;
    a.nCalls = 3; a.bytesIn = 11; a.bytesOut = 12; a.wrapBytes = 13;
    a.durationUsMin = 14; a.durationUsMax = 15; a.durationUsSum = 16;
    a.failedCalls = 17; a.failedBytesIn = 18; a.failedBytesOut = 19;
    const QHash<QString, ToolCounter> tools{{QStringLiteral("read_region"), a},
                                            {QStringLiteral("file_outline"), counter(1, 2, 3)}};
    const QHash<QString, qint64> roots{{QStringLiteral("/p/a"), 40}, {QStringLiteral("/p/b"), 7}};

    QHash<QString, ToolCounter> t2;
    QHash<QString, qint64> r2;
    QString why;
    ASSERT_TRUE(snapshotFromJson(snapshotToJson(tools, roots, 9, 10, 11), &t2, &r2, &why))
        << why.toStdString();
    ASSERT_EQ(t2.size(), 2);
    const ToolCounter b = t2.value(QStringLiteral("read_region"));
    EXPECT_EQ(b.nCalls, 3);        EXPECT_EQ(b.bytesIn, 11);
    EXPECT_EQ(b.bytesOut, 12);     EXPECT_EQ(b.wrapBytes, 13);
    EXPECT_EQ(b.durationUsMin, 14); EXPECT_EQ(b.durationUsMax, 15);
    EXPECT_EQ(b.durationUsSum, 16); EXPECT_EQ(b.failedCalls, 17);
    EXPECT_EQ(b.failedBytesIn, 18); EXPECT_EQ(b.failedBytesOut, 19);
    EXPECT_EQ(r2, roots);
}

// INV-2
TEST(McpdUsageSnapshots, LiveSnapshotNotClaimed) {
    QTemporaryDir tmp;
    const QString dir = tmp.path();
    writeSnapshot(dir, QStringLiteral("13-13"), {{QStringLiteral("read_region"), counter(1, 10, 10)}}, {});
    const int fd = holdLock(dir, QStringLiteral("13-13"));

    PeerUsage dead;
    QList<int> locks;
    const PeerUsage all = readPeerSnapshots(dir, true, &dead, &locks);
    EXPECT_EQ(all.sessions, 1);
    EXPECT_EQ(dead.sessions, 0) << "a live writer's snapshot was claimed";
    releaseClaimed(dir, dead, locks);
    EXPECT_TRUE(exists(dir, QStringLiteral("13-13.json")));
    EXPECT_TRUE(exists(dir, QStringLiteral("13-13.lock")));
    ::close(fd);
}

// INV-3
TEST(McpdUsageSnapshots, DeadSnapshotFoldsOnce) {
    QTemporaryDir tmp;
    const QString dir = tmp.path();
    writeSnapshot(dir, QStringLiteral("14-14"), {{QStringLiteral("read_region"), counter(2, 100, 0)}},
                  {{QStringLiteral("/r"), 40}});

    QJsonObject monthly, byProject;
    qint64 lifetime = 0;
    for (int round = 0; round < 2; ++round) {
        PeerUsage dead;
        QList<int> locks;
        readPeerSnapshots(dir, true, &dead, &locks);
        const bool changed = foldPeerUsage(dead, monthly, lifetime, byProject,
                                           QStringLiteral("2026-09"),
                                           QStringLiteral("2026-09-26T10:00:00"));
        releaseClaimed(dir, dead, locks);
        if (round == 0) {
            EXPECT_EQ(dead.sessions, 1);
            EXPECT_TRUE(changed);
        } else {
            EXPECT_EQ(dead.sessions, 0) << "a folded snapshot was claimed again";
            EXPECT_FALSE(changed);
        }
    }
    EXPECT_EQ(lifetime, (2 * 8192 - 100) / kCharsPerToken);
    EXPECT_EQ(static_cast<qint64>(byProject.value(QStringLiteral("/r")).toObject()
                                      .value(QStringLiteral("lifetime")).toDouble()),
              40 / kCharsPerToken);
    EXPECT_FALSE(exists(dir, QStringLiteral("14-14.json")));
    EXPECT_FALSE(exists(dir, QStringLiteral("14-14.lock")));
}

// INV-4 — a live net-negative and a dead net-positive snapshot on one tool, and
// one root whose byte counts are not multiples of kCharsPerToken. A figure
// derived over merged counters, or bytes divided after summing, moves here.
TEST(McpdUsageSnapshots, FoldPreservesDisplayedTotals) {
    QTemporaryDir tmp;
    const QString dir = tmp.path();
    writeSnapshot(dir, QStringLiteral("1-1"), {{QStringLiteral("read_region"), counter(1, 20000, 0)}},
                  {{QStringLiteral("/r"), 10}});
    const int fd = holdLock(dir, QStringLiteral("1-1"));
    writeSnapshot(dir, QStringLiteral("2-2"), {{QStringLiteral("read_region"), counter(2, 100, 0)}},
                  {{QStringLiteral("/r"), 7}});

    QJsonObject monthly, byProject;
    qint64 lifetime = 0;
    const auto rootLife = [&] {
        return static_cast<qint64>(byProject.value(QStringLiteral("/r")).toObject()
                                       .value(QStringLiteral("lifetime")).toDouble());
    };
    const PeerUsage before = readPeerSnapshots(dir, false, nullptr, nullptr);
    const qint64 globalBefore = lifetime + before.savedTokens;
    const qint64 rootBefore = rootLife() + before.savedTokensByProject.value(QStringLiteral("/r"));

    PeerUsage dead;
    QList<int> locks;
    readPeerSnapshots(dir, true, &dead, &locks);
    ASSERT_EQ(dead.sessions, 1);
    foldPeerUsage(dead, monthly, lifetime, byProject, QStringLiteral("2026-09"),
                  QStringLiteral("2026-09-26T10:00:00"));
    releaseClaimed(dir, dead, locks);

    const PeerUsage after = readPeerSnapshots(dir, false, nullptr, nullptr);
    EXPECT_EQ(lifetime + after.savedTokens, globalBefore)
        << "the global displayed total moved at the fold";
    EXPECT_EQ(rootLife() + after.savedTokensByProject.value(QStringLiteral("/r")), rootBefore)
        << "the per-project displayed total moved at the fold";
    EXPECT_EQ(globalBefore, (2 * 8192 - 100) / kCharsPerToken);
    ::close(fd);
}

// INV-5
TEST(McpdUsageSnapshots, LoneLockAge) {
    QTemporaryDir tmp;
    const QString dir = tmp.path();
    writeRaw(dir + QStringLiteral("/3-3.lock"), QByteArray());
    writeRaw(dir + QStringLiteral("/4-4.lock"), QByteArray());
    {
        QFile old(dir + QStringLiteral("/4-4.lock"));
        ASSERT_TRUE(old.open(QIODevice::ReadWrite));
        ASSERT_TRUE(old.setFileTime(QDateTime::currentDateTime().addSecs(-120),
                                    QFileDevice::FileModificationTime));
    }
    PeerUsage dead;
    QList<int> locks;
    const PeerUsage all = readPeerSnapshots(dir, true, &dead, &locks);
    releaseClaimed(dir, dead, locks);
    EXPECT_EQ(all.sessions, 0);
    EXPECT_EQ(dead.sessions, 0);
    EXPECT_TRUE(exists(dir, QStringLiteral("3-3.lock"))) << "a young lone lock was swept";
    EXPECT_FALSE(exists(dir, QStringLiteral("4-4.lock"))) << "an old lone lock was left";
}

// INV-6
TEST(McpdUsageSnapshots, TokenUsageIncludesPeers) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    guard.setEnv("XDG_DATA_HOME", tmp.path().toUtf8());
    const QString dir = peerSnapshotDir();
    ASSERT_TRUE(dir.startsWith(tmp.path())) << "refusing to write outside the sandbox: "
                                            << dir.toStdString();
    writeSnapshot(dir, QStringLiteral("15-15"), {{QStringLiteral("read_region"), counter(3, 30, 30)}}, {});

    ClaudeIntegration ci;
    RemoteControl rc(nullptr);
    const QJsonObject resp = rc.cmdTokenUsage(QJsonObject{}, &ci).object();
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(resp).toJson().toStdString();
    const QJsonObject mcpd = resp.value(QStringLiteral("mcpd")).toObject();
    EXPECT_EQ(mcpd.value(QStringLiteral("calls")).toInt(), 3);
    EXPECT_EQ(mcpd.value(QStringLiteral("sessions")).toInt(), 1);
    EXPECT_EQ(mcpd.value(QStringLiteral("total_saved")).toInteger(),
              (3 * 8192 - 60) / kCharsPerToken);
    // The terminal's own session is untouched by peers (ANTS-1284's identity).
    EXPECT_EQ(resp.value(QStringLiteral("total_saved")).toInteger(), 0);
    EXPECT_TRUE(resp.value(QStringLiteral("calls")).toArray().isEmpty());
}

// INV-7
TEST(McpdUsageSnapshots, UntrustedFilesSkipped) {
    QTemporaryDir tmp;
    const QString dir = tmp.path();
    writeRaw(dir + QStringLiteral("/5-5.json"), "{");
    writeRaw(dir + QStringLiteral("/6-6.json"), QByteArray(qsizetype{300} * 1024, ' '));
    QTemporaryDir elsewhere;
    writeSnapshot(elsewhere.path(), QStringLiteral("x"),
                  {{QStringLiteral("read_region"), counter(1, 1, 1)}}, {}, false);
    ASSERT_TRUE(QFile::link(elsewhere.path() + QStringLiteral("/x.json"),
                            dir + QStringLiteral("/7-7.json")));
    QJsonObject wrongFormat = snapshotToJson({}, {}, 1, 1, 1);
    wrongFormat[QStringLiteral("format")] = 2;
    writeRaw(dir + QStringLiteral("/8-8.json"), QJsonDocument(wrongFormat).toJson());
    writeSnapshot(dir, QStringLiteral("9-9"), {{QStringLiteral("read_region"), counter(-1, 1, 1)}}, {},
                  false);
    QHash<QString, qint64> tooMany;
    for (int i = 0; i < 65; ++i) tooMany.insert(QStringLiteral("/r%1").arg(i), 1);
    writeSnapshot(dir, QStringLiteral("10-10"), {}, tooMany, false);

    PeerUsage dead;
    QList<int> locks;
    const PeerUsage all = readPeerSnapshots(dir, true, &dead, &locks);
    releaseClaimed(dir, dead, locks);
    EXPECT_EQ(all.sessions, 0);
    EXPECT_EQ(all.savedTokens, 0);
    EXPECT_EQ(dead.sessions, 0);
    EXPECT_EQ(all.skipped.size(), 6) << all.skipped.join(QLatin1Char('\n')).toStdString();
    for (const char *f : {"5-5.json", "6-6.json", "7-7.json", "8-8.json", "9-9.json", "10-10.json"})
        EXPECT_TRUE(exists(dir, QLatin1String(f))) << f << " was removed";
}

// INV-8 — a regression guard: holds before ANTS-5311 (prove red by moving
// recordDispatch ahead of the forward branch).
TEST(McpdUsageSnapshots, ForwardedCallNotInSnapshot) {
    const QByteArray call =
        R"({"jsonrpc":"2.0","id":7,"method":"tools/call","params":{"name":"tab_list","arguments":{}}})";
    {
        ClaudeIntegration ci;
        ci.setForwarder({QStringLiteral("tab_list")},
            [](const QByteArray &, const ClaudeIntegration::ForwardReplyFn &onReply,
               const ClaudeIntegration::ForwardFailFn &) {
                onReply(R"({"jsonrpc":"2.0","id":7,"result":{}})");
            });
        QByteArray line;
        McpReplyChannel out([&line](const QByteArray &l) { line = l; }, [] {},
                            [] { return true; });
        ci.handleMcpLine(call, &out);
        EXPECT_EQ(ci.tokenUsageReport(true).toolsCalled, 0)
            << "an answered forward was counted by the helper";
        EXPECT_TRUE(snapshotToJson(ci.tokenUsageCounters(), {}, 1, 1, 1)
                        .value(QStringLiteral("tools")).toObject().isEmpty());
    }
    {
        ClaudeIntegration ci;
        ci.setForwarder({QStringLiteral("tab_list")},
            [](const QByteArray &, const ClaudeIntegration::ForwardReplyFn &,
               const ClaudeIntegration::ForwardFailFn &onFail) {
                onFail(QStringLiteral(R"({"ok":false,"code":"no_terminal","error":"x"})"));
            });
        QByteArray line;
        McpReplyChannel out([&line](const QByteArray &l) { line = l; }, [] {},
                            [] { return true; });
        ci.handleMcpLine(call, &out);
        EXPECT_EQ(ci.tokenUsageCounters().value(QStringLiteral("tab_list")).failedCalls, 1)
            << "a failed forward was not counted as a failed call";
    }
}

// INV-9 — a regression guard: holds before ANTS-5311 (prove red by adding a
// second m_config.save()).
TEST(McpdUsageSnapshots, SingleConfigSave) {
    // ANTS-1677 INV-3 — MainWindow spans its source list.
    // ANTS-7410 — the session fold saves through foldDeadPeers(dirty).
    const std::string mw = ants_test::slurpMainWindow();
    const std::string fold =
        ants_test::slurpFunctionBody(mw, "void MainWindow::foldTokenSavingsIntoConfig() {");
    ASSERT_FALSE(fold.empty());
    EXPECT_EQ(ants_test::countOccurrences(fold, "m_config.save()"), 0u);
    EXPECT_NE(fold.find("foldDeadPeers(dirty);"), std::string::npos);
    const std::string peers =
        ants_test::slurpFunctionBody(mw, "void MainWindow::foldDeadPeers(bool configChanged) {");
    ASSERT_FALSE(peers.empty());
    EXPECT_EQ(ants_test::countOccurrences(peers, "m_config.save()"), 1u);
}

// INV-15 (ANTS-7015, ANTS-7945) — a claim whose fold no save wrote is
// returned, not released: its files survive, and the next reader claims both
// the lock-held snapshot and this process's renamed one again. Before the
// return, a second reader here leaves the renamed claim alone (INV-10).
TEST(McpdUsageSnapshots, Ants7015ReturnedClaimIsKept) {
    QTemporaryDir tmp;
    const QString dir = tmp.path();
    writeSnapshot(dir, QStringLiteral("18-18"), {{QStringLiteral("read_region"), counter(2, 100, 0)}}, {});
    writeSnapshot(dir, QStringLiteral("19-19"), {{QStringLiteral("read_region"), counter(1, 1, 1)}}, {},
                  /*withLock=*/false);
    const QString renamed = QStringLiteral("19-19.claimed-%1").arg(QCoreApplication::applicationPid());

    PeerUsage deadA, deadB;
    QList<int> locksA, locksB;
    readPeerSnapshots(dir, true, &deadA, &locksA);
    ASSERT_EQ(deadA.sessions, 2);
    PeerUsage deadHeld;
    QList<int> locksHeld;
    readPeerSnapshots(dir, true, &deadHeld, &locksHeld);
    EXPECT_EQ(deadHeld.sessions, 0) << "a claim this process still holds was taken twice";
    returnClaimed(dir, deadA, locksA);
    EXPECT_TRUE(exists(dir, QStringLiteral("18-18.json")));
    EXPECT_TRUE(exists(dir, QStringLiteral("18-18.lock")));
    EXPECT_TRUE(exists(dir, renamed));
    // A read that claims nothing counts both, and leaves them to be claimed.
    EXPECT_EQ(readPeerSnapshots(dir, false, nullptr, nullptr).calls, deadA.calls);
    readPeerSnapshots(dir, true, &deadB, &locksB);
    EXPECT_EQ(deadB.stems, (QStringList{QStringLiteral("18-18"), QStringLiteral("19-19")}))
        << "a returned claim was not claimed again";
    EXPECT_EQ(deadB.calls, deadA.calls);
    releaseClaimed(dir, deadB, locksB);
    EXPECT_FALSE(exists(dir, renamed));
}

// INV-15 (ANTS-7015) — MainWindow releases claimed snapshots only through
// settleClaimedPeers, which returns them when the save did not write.
TEST(McpdUsageSnapshots, Ants7015ReleaseWaitsForTheSave) {
    const std::string mw = ants_test::slurpMainWindow();
    for (const char *fold : {"void MainWindow::foldTokenSavingsIntoConfig() {",
                             "void MainWindow::foldDeadPeers(bool configChanged) {"}) {
        const std::string body = ants_test::slurpFunctionBody(mw, fold);
        ASSERT_FALSE(body.empty()) << fold;
        EXPECT_EQ(body.find("releaseClaimed("), std::string::npos)
            << fold << " releases the claims whatever the save did";
    }
    // ANTS-7410 — the session fold claims through foldDeadPeers, which settles.
    EXPECT_NE(ants_test::slurpFunctionBody(mw, "void MainWindow::foldDeadPeers(bool configChanged) {")
                  .find("settleClaimedPeers(saved,"),
              std::string::npos);
    const std::string settle =
        ants_test::slurpFunctionBody(mw, "void MainWindow::settleClaimedPeers(");
    ASSERT_FALSE(settle.empty());
    EXPECT_NE(settle.find("if (saved)"), std::string::npos);
    EXPECT_NE(settle.find("returnClaimed(peerDir, dead, locks)"), std::string::npos);
    EXPECT_NE(settle.find("setClaudeTokensSavedLifetime(before."), std::string::npos)
        << "a fold whose save failed is not undone";
}

// ANTS-7331 — a burst of snapshot renames folds and refreshes the
// chip at most four times a second: the watcher starts a throttle timer when
// it is idle, and only the timer's timeout folds.
TEST(McpdUsageSnapshots, Ants7331RenameBurstIsThrottled) {
    const std::string mw = ants_test::slurpMainWindow();
    const std::string watch = ants_test::regionBetween(
        mw, "m_peerUsageWatcher = new QFileSystemWatcher", "foldDeadPeers();   // snapshots left");
    ASSERT_FALSE(watch.empty()) << "the peer watcher's set-up was not found";
    EXPECT_NE(watch.find("if (!m_peerFoldThrottle.isActive()) m_peerFoldThrottle.start();"),
              std::string::npos)
        << "each rename still folds at once";
    EXPECT_NE(watch.find("connect(&m_peerFoldThrottle, &QTimer::timeout"), std::string::npos)
        << "nothing folds when the throttle fires";
}

// INV-10
TEST(McpdUsageSnapshots, ConcurrentClaimOnce) {
    QTemporaryDir tmp;
    const QString dir = tmp.path();
    writeSnapshot(dir, QStringLiteral("11-11"), {{QStringLiteral("read_region"), counter(1, 1, 1)}}, {});
    writeSnapshot(dir, QStringLiteral("12-12"), {{QStringLiteral("read_region"), counter(1, 1, 1)}}, {},
                  /*withLock=*/false);

    PeerUsage deadA, deadB, deadC;
    QList<int> locksA, locksB, locksC;
    readPeerSnapshots(dir, true, &deadA, &locksA);
    readPeerSnapshots(dir, true, &deadB, &locksB);
    EXPECT_EQ(deadA.sessions, 2);
    EXPECT_EQ(deadB.sessions, 0) << "a second reader claimed what the first holds";
    releaseClaimed(dir, deadB, locksB);
    releaseClaimed(dir, deadA, locksA);
    readPeerSnapshots(dir, true, &deadC, &locksC);
    EXPECT_EQ(deadC.sessions, 0) << "a released snapshot was claimed again";
    releaseClaimed(dir, deadC, locksC);
    EXPECT_TRUE(QDir(dir).entryList(QDir::Files).isEmpty())
        << QDir(dir).entryList(QDir::Files).join(QLatin1Char(' ')).toStdString();
}

// INV-14 (ANTS-6638) — a `<stem>.claimed-<pid>` left by a reader that died
// before releaseClaimed is adopted and folded once; one whose pid is alive
// is left alone.
TEST(McpdUsageSnapshots, Ants6638OrphanedClaimAdopted) {
    QTemporaryDir tmp;
    const QString dir = tmp.path();
    const QString orphan = QStringLiteral("16-16.claimed-%1").arg(kDeadPid);
    const QString live = QStringLiteral("17-17.claimed-%1").arg(::getppid());
    writeSnapshot(dir, QStringLiteral("16-16"), {{QStringLiteral("read_region"), counter(2, 100, 0)}},
                  {}, /*withLock=*/false);
    writeSnapshot(dir, QStringLiteral("17-17"), {{QStringLiteral("read_region"), counter(1, 1, 1)}},
                  {}, /*withLock=*/false);
    ASSERT_TRUE(QFile::rename(dir + QStringLiteral("/16-16.json"), dir + QLatin1Char('/') + orphan));
    ASSERT_TRUE(QFile::rename(dir + QStringLiteral("/17-17.json"), dir + QLatin1Char('/') + live));

    PeerUsage deadA, deadB;
    QList<int> locksA, locksB;
    readPeerSnapshots(dir, true, &deadA, &locksA);
    EXPECT_EQ(deadA.sessions, 1) << "the dead claimant's snapshot was not adopted";
    EXPECT_EQ(deadA.stems, QStringList{QStringLiteral("16-16")});
    releaseClaimed(dir, deadA, locksA);
    EXPECT_EQ(QDir(dir).entryList(QDir::Files), QStringList{live});
    readPeerSnapshots(dir, true, &deadB, &locksB);
    EXPECT_EQ(deadB.sessions, 0) << "an adopted claim was folded again";
    releaseClaimed(dir, deadB, locksB);
}

// ANTS-7287 (LD715) — an orphaned claim that fails to read is named in
// skipped, as a .json that fails to read is, and is left as found.
TEST(McpdUsageSnapshots, Ants7287UnreadableOrphanIsSkipped) {
    QTemporaryDir tmp;
    const QString dir = tmp.path();
    const QString orphan = QStringLiteral("20-20.claimed-%1").arg(kDeadPid);
    writeRaw(dir + QLatin1Char('/') + orphan, "not json");

    PeerUsage dead;
    QList<int> locks;
    const PeerUsage all = readPeerSnapshots(dir, true, &dead, &locks);
    releaseClaimed(dir, dead, locks);
    EXPECT_EQ(dead.sessions, 0);
    ASSERT_EQ(all.skipped.size(), 1) << all.skipped.join(" | ").toStdString();
    EXPECT_TRUE(all.skipped.first().startsWith(orphan + QStringLiteral(": ")))
        << all.skipped.first().toStdString();
    EXPECT_TRUE(exists(dir, orphan)) << "the unreadable claim was not put back";
}

// ANTS-7287 (LD714) — a claimed snapshot is counted from one read in both
// totals. A thread keeps replacing the json, so the file changes between a
// first read and the read made under the lock; the totals must still agree.
TEST(McpdUsageSnapshots, Ants7287ClaimedTotalsAgreeWithAll) {
    QTemporaryDir tmp;
    const QString dir = tmp.path();
    writeSnapshot(dir, QStringLiteral("21-21"), {{QStringLiteral("read_region"), counter(1, 1, 1)}}, {});
    const QByteArray one = QJsonDocument(snapshotToJson(
        {{QStringLiteral("read_region"), counter(1, 1, 1)}}, {}, 1, 1, 2)).toJson();
    const QByteArray two = QJsonDocument(snapshotToJson(
        {{QStringLiteral("read_region"), counter(2, 1, 1)}}, {}, 1, 1, 2)).toJson();

    std::atomic<bool> stop{false};
    std::thread writer([&] {
        for (int i = 0; !stop.load(); ++i) {
            QSaveFile f(dir + QStringLiteral("/21-21.json"));
            if (!f.open(QIODevice::WriteOnly)) continue;
            f.write(i % 2 ? two : one);
            f.commit();
        }
    });
    int claimed = 0, mismatches = 0;
    for (int round = 0; round < 3000 && mismatches == 0; ++round) {
        PeerUsage dead;
        QList<int> locks;
        const PeerUsage all = readPeerSnapshots(dir, true, &dead, &locks);
        if (dead.sessions == 1) {
            ++claimed;
            if (all.calls != dead.calls) ++mismatches;
        }
        returnClaimed(dir, dead, locks);
    }
    stop = true;
    writer.join();
    ASSERT_GT(claimed, 0) << "no round claimed the snapshot, so nothing was compared";
    EXPECT_EQ(mismatches, 0) << "all and dead counted different reads of one snapshot";
}

// INV-11 (ANTS-5262) — through ants-mcpd, token_usage's session fields are
// the calling ants-mcpd's own; the terminal's move to terminal_session, and
// every other field and the JSON-RPC frame pass unchanged.
namespace {
QByteArray replyLine(const QJsonObject &env) {
    QJsonObject text;
    text["type"] = QStringLiteral("text");
    text["text"] = QString::fromUtf8(QJsonDocument(env).toJson(QJsonDocument::Compact));
    QJsonObject result;
    result["content"] = QJsonArray{text};
    QJsonObject rpc;
    rpc["jsonrpc"] = QStringLiteral("2.0");
    rpc["id"] = 7;
    rpc["result"] = result;
    return QJsonDocument(rpc).toJson(QJsonDocument::Compact) + '\n';
}
QJsonObject envOf(const QByteArray &line) {
    const QJsonObject rpc = QJsonDocument::fromJson(line).object();
    EXPECT_EQ(rpc.value(QStringLiteral("id")).toInt(), 7);
    const QString text = rpc.value(QStringLiteral("result")).toObject()
        .value(QStringLiteral("content")).toArray().at(0).toObject()
        .value(QStringLiteral("text")).toString();
    return QJsonDocument::fromJson(text.toUtf8()).object();
}
Snapshot localSession() {
    Snapshot s;
    s.sinceUnixMs = 1000;
    s.toolsCalled = 3;
    s.totalSaved = 500;
    ToolReport r;
    r.tool = QStringLiteral("read_region");
    r.nCalls = 3;
    r.estTokensSaved = 500;
    s.calls.append(r);
    return s;
}
}  // namespace

TEST(McpdUsageSnapshots, Ants5262ForwardedReplyCarriesCallerSession) {
    Snapshot terminal;
    terminal.toolsCalled = 2;
    terminal.totalSaved = 99;
    ToolReport t;
    t.tool = QStringLiteral("tab_list");
    terminal.calls.append(t);
    QJsonObject env = sessionFieldsJson(terminal);
    env["ok"] = true;
    env["month_saved"] = 5;
    env["mcpd"] = QJsonObject{{QStringLiteral("calls"), 38}};

    const QByteArray out = overlaySessionOnReply(replyLine(env), localSession());
    ASSERT_TRUE(out.endsWith('\n'));
    const QJsonObject got = envOf(out);
    EXPECT_EQ(got.value(QStringLiteral("tools_called")).toInt(), 3);
    EXPECT_EQ(got.value(QStringLiteral("total_saved")).toInteger(), 500);
    EXPECT_EQ(got.value(QStringLiteral("since_unix_ms")).toInteger(), 1000);
    const QJsonArray calls = got.value(QStringLiteral("calls")).toArray();
    ASSERT_EQ(calls.size(), 1);
    EXPECT_EQ(calls.at(0).toObject().value(QStringLiteral("tool")).toString(),
              QStringLiteral("read_region"));
    EXPECT_EQ(got.value(QStringLiteral("month_saved")).toInt(), 5);
    EXPECT_EQ(got.value(QStringLiteral("mcpd")).toObject()
                  .value(QStringLiteral("calls")).toInt(), 38);
    const QJsonObject ts = got.value(QStringLiteral("terminal_session")).toObject();
    EXPECT_EQ(ts.value(QStringLiteral("tools_called")).toInt(), 2);
    EXPECT_EQ(ts.value(QStringLiteral("total_saved")).toInteger(), 99);
}

TEST(McpdUsageSnapshots, Ants5262OtherRepliesPassUnchanged) {
    // fields= dropped every session field: nothing to replace, nothing added.
    QJsonObject projected;
    projected["ok"] = true;
    projected["mcpd"] = QJsonObject{{QStringLiteral("calls"), 4}};
    const QByteArray p = replyLine(projected);
    EXPECT_EQ(overlaySessionOnReply(p, localSession()), p);
    // A refusal is the terminal's answer, not a report.
    QJsonObject refused;
    refused["ok"] = false;
    refused["tools_called"] = 2;
    const QByteArray r = replyLine(refused);
    EXPECT_EQ(overlaySessionOnReply(r, localSession()), r);
    // Not a tool result at all.
    const QByteArray junk("{\"jsonrpc\":\"2.0\",\"id\":7,\"error\":{\"code\":-1}}\n");
    EXPECT_EQ(overlaySessionOnReply(junk, localSession()), junk);
    EXPECT_EQ(overlaySessionOnReply(QByteArray("not json\n"), localSession()),
              QByteArray("not json\n"));
}

// INV-12 (ANTS-6850) — a caller's fields, compact and encoding narrow its own
// session, not the terminal's. The terminal narrows before ants-mcpd sees the
// reply, so ants-mcpd forwards the request whole and narrows after the overlay.
namespace {
QByteArray usageRequest(const QJsonObject &args) {
    QJsonObject params;
    params["name"] = QStringLiteral("token_usage");
    params["arguments"] = args;
    QJsonObject rpc;
    rpc["jsonrpc"] = QStringLiteral("2.0");
    rpc["id"] = 7;
    rpc["method"] = QStringLiteral("tools/call");
    rpc["params"] = params;
    return QJsonDocument(rpc).toJson(QJsonDocument::Compact) + '\n';
}
// The terminal's dispatcher, as far as token_usage goes: it narrows its own
// envelope by the forwarded request's fields and compact.
QByteArray terminalAnswers(const QByteArray &request, const QJsonObject &env) {
    const QJsonObject args = QJsonDocument::fromJson(request).object()
        .value(QStringLiteral("params")).toObject()
        .value(QStringLiteral("arguments")).toObject();
    QString text = QString::fromUtf8(QJsonDocument(env).toJson(QJsonDocument::Compact));
    if (args.value(QStringLiteral("fields")).isArray())
        text = mcp::projectFields(text, args.value(QStringLiteral("fields")).toArray());
    if (args.value(QStringLiteral("compact")).toBool())
        text = mcp::compactEnvelope(text);
    return replyLine(QJsonDocument::fromJson(text.toUtf8()).object());
}
QJsonObject throughMcpd(const QJsonObject &callerArgs, const Snapshot &terminal) {
    QJsonObject env = sessionFieldsJson(terminal);
    env["ok"] = true;
    env["mcpd"] = QJsonObject{{QStringLiteral("calls"), 38}};
    env["snapshots_skipped"] = QJsonArray{};  // empty, so compaction drops it
    Snapshot local = localSession();
    local.totalWrapBytes = 419;
    // tabularize packs only an array it shrinks, which one row does not.
    for (const char *tool : {"trace", "spec_query"}) {
        ToolReport r;
        r.tool = QString::fromUtf8(tool);
        local.calls.append(r);
    }
    const QByteArray forwarded = wholeReportRequest(usageRequest(callerArgs));
    return envOf(narrowForCaller(
        overlaySessionOnReply(terminalAnswers(forwarded, env), local), callerArgs));
}
QString firstTool(const QJsonObject &env) {
    return env.value(QStringLiteral("calls")).toArray().at(0).toObject()
        .value(QStringLiteral("tool")).toString();
}
}  // namespace

TEST(McpdUsageSnapshots, Ants6850NarrowingKeepsCallerSession) {
    Snapshot terminal;
    ToolReport t;
    t.tool = QStringLiteral("token_usage");
    terminal.calls.append(t);

    const QJsonObject projected = throughMcpd(
        QJsonObject{{QStringLiteral("fields"),
                     QJsonArray{QStringLiteral("calls"), QStringLiteral("total_wrap_bytes"),
                                QStringLiteral("mcpd")}}},
        terminal);
    EXPECT_EQ(firstTool(projected), QStringLiteral("read_region"));
    EXPECT_EQ(projected.value(QStringLiteral("total_wrap_bytes")).toInteger(), 419);
    EXPECT_EQ(projected.value(QStringLiteral("mcpd")).toObject()
                  .value(QStringLiteral("calls")).toInt(), 38);
    EXPECT_FALSE(projected.contains(QStringLiteral("since"))) << "fields= was not applied";

    // compact drops the terminal's empty calls[]; the caller's is not empty.
    const QJsonObject compacted = throughMcpd(
        QJsonObject{{QStringLiteral("compact"), true}}, Snapshot{});
    EXPECT_EQ(firstTool(compacted), QStringLiteral("read_region"));
    EXPECT_FALSE(compacted.contains(QStringLiteral("snapshots_skipped")))
        << "compact was not applied";

    // ...but a field the caller named stays, empty or not.
    const QByteArray empty =
        R"({"id":7,"result":{"content":[{"text":"{\"calls\":[]}"}]}})";
    EXPECT_TRUE(envOf(narrowForCaller(empty, QJsonObject{
                          {QStringLiteral("fields"), QJsonArray{QStringLiteral("calls")}},
                          {QStringLiteral("compact"), true}}))
                    .contains(QStringLiteral("calls")));

    const QJsonObject tabular = throughMcpd(
        QJsonObject{{QStringLiteral("encoding"), QStringLiteral("tabular")}}, terminal);
    EXPECT_TRUE(tabular.value(QStringLiteral("calls")).toObject()
                    .contains(QStringLiteral("__rows__")));
}

TEST(McpdUsageSnapshots, Ants6850ForwardsTheWholeReport) {
    const QJsonObject args{{QStringLiteral("fields"), QJsonArray{QStringLiteral("calls")}},
                           {QStringLiteral("compact"), true},
                           {QStringLiteral("encoding"), QStringLiteral("tabular")},
                           {QStringLiteral("reset"), true},
                           {QStringLiteral("include_zero"), true}};
    const QJsonObject rpc = QJsonDocument::fromJson(
        wholeReportRequest(usageRequest(args))).object();
    EXPECT_EQ(rpc.value(QStringLiteral("id")).toInt(), 7);
    const QJsonObject params = rpc.value(QStringLiteral("params")).toObject();
    EXPECT_EQ(params.value(QStringLiteral("name")).toString(), QStringLiteral("token_usage"));
    const QJsonObject sent = params.value(QStringLiteral("arguments")).toObject();
    EXPECT_FALSE(sent.contains(QStringLiteral("fields")));
    EXPECT_FALSE(sent.contains(QStringLiteral("encoding")));
    ASSERT_TRUE(sent.value(QStringLiteral("compact")).isBool());
    EXPECT_FALSE(sent.value(QStringLiteral("compact")).toBool());
    EXPECT_TRUE(sent.value(QStringLiteral("reset")).toBool());
    EXPECT_TRUE(sent.value(QStringLiteral("include_zero")).toBool());
    // Not a tool call: unchanged, as is a reply that is not a tool result.
    const QByteArray junk("not json\n");
    EXPECT_EQ(wholeReportRequest(junk), junk);
    EXPECT_EQ(narrowForCaller(junk, args), junk);
}

// ANTS-6378 — wrap_bytes is the frame alone. The scrub replaces each open
// tag with attributes by a shorter sentinel, so a payload quoting wrapped
// output comes out smaller than it went in; out minus raw then went negative.
TEST(McpdUsageSnapshots, Ants6378WrapBytesIsTheFrame) {
    QString payload;
    for (int i = 0; i < 20; ++i)
        payload += QStringLiteral("<ants_mcp_data tool=\"read_region\">quoted</ants_mcp_data>\n");
    ClaudeIntegration::McpCallContext ctx;
    ctx.toolName    = QStringLiteral("spec_query");
    ctx.toolHandled = true;
    const auto reply = ClaudeIntegration::transformReply(ctx, payload);
    EXPECT_EQ(reply.wrapBytes,
              ClaudeIntegration::wrapMcpData(ctx.toolName, QString()).toUtf8().size())
        << "wrap_bytes " << reply.wrapBytes;
}

// ANTS-6378 — a snapshot written before the fix may hold a negative
// wrap_bytes. It reads as 0, and the file's other counts are kept.
TEST(McpdUsageSnapshots, Ants6378NegativeWrapBytesKeepsTheFile) {
    QJsonObject o = snapshotToJson({{QStringLiteral("spec_query"), counter(1, 2, 3)},
                                    {QStringLiteral("read_region"), counter(4, 5, 6)}},
                                   {}, 9, 10, 11);
    QJsonObject tools = o.value(QStringLiteral("tools")).toObject();
    QJsonObject bad = tools.value(QStringLiteral("spec_query")).toObject();
    bad[QStringLiteral("wrap_bytes")] = -40;
    tools[QStringLiteral("spec_query")] = bad;
    o[QStringLiteral("tools")] = tools;

    QHash<QString, ToolCounter> t;
    QHash<QString, qint64> r;
    QString why;
    ASSERT_TRUE(snapshotFromJson(o, &t, &r, &why)) << why.toStdString();
    EXPECT_EQ(t.value(QStringLiteral("spec_query")).wrapBytes, 0);
    EXPECT_EQ(t.value(QStringLiteral("spec_query")).nCalls, 1);
    EXPECT_EQ(t.value(QStringLiteral("read_region")).nCalls, 4);
}

// ANTS-6288 — an n_calls too large for an int marks the file corrupt rather
// than wrapping negative and subtracting from the totals.
TEST(McpdUsageSnapshots, Ants6288OversizedCallCountIsCorrupt) {
    QJsonObject o = snapshotToJson({{QStringLiteral("spec_query"), counter(1, 2, 3)}},
                                   {}, 9, 10, 11);
    QJsonObject tools = o.value(QStringLiteral("tools")).toObject();
    QJsonObject bad = tools.value(QStringLiteral("spec_query")).toObject();
    bad[QStringLiteral("n_calls")] = double(qint64{std::numeric_limits<int>::max()} + 1);
    tools[QStringLiteral("spec_query")] = bad;
    o[QStringLiteral("tools")] = tools;

    QHash<QString, ToolCounter> t;
    QHash<QString, qint64> r;
    QString why;
    EXPECT_FALSE(snapshotFromJson(o, &t, &r, &why))
        << "n_calls read as " << t.value(QStringLiteral("spec_query")).nCalls;
    EXPECT_TRUE(why.contains(QStringLiteral("n_calls"))) << why.toStdString();
}

// ANTS-8080 — two counters near the top of a qint64 would overflow their sum.
TEST(McpdUsageSnapshots, Ants8080HugeCountersAreCorrupt) {
    const QJsonObject o = snapshotToJson(
        {{QStringLiteral("spec_query"), counter(1, 9'000'000'000'000'000'000, 1)}}, {}, 9, 10, 11);
    QHash<QString, ToolCounter> t;
    QHash<QString, qint64> r;
    QString why;
    EXPECT_FALSE(snapshotFromJson(o, &t, &r, &why));
    EXPECT_TRUE(why.contains(QStringLiteral("too large"))) << why.toStdString();
}

// ANTS-8080 — only a reply that says ok resets this session's figures.
TEST(McpdUsageSnapshots, Ants8080ARefusedResetIsNoReset) {
    EXPECT_TRUE(replyOk(replyLine(QJsonObject{{QStringLiteral("ok"), true}})));
    EXPECT_FALSE(replyOk(replyLine(QJsonObject{{QStringLiteral("ok"), false},
                                               {QStringLiteral("code"), QStringLiteral("rate_limited")}})));
    EXPECT_FALSE(replyOk("{\"jsonrpc\":\"2.0\",\"id\":7,\"error\":{\"code\":-1}}\n"));
}

// INV-13 (ANTS-5776) — raw_side counts the hook's tally rows for one Claude
// process, from the second its session began. Rows from another process, an
// earlier second, a pre-ANTS-5776 row with no ppid and a malformed line count
// nothing.
namespace {
QByteArray tallyRow(qint64 secs, const char *tool, const char *kind, bool warned,
                    bool bypassed, qint64 ppid) {
    QJsonObject o;
    o["ts"] = QDateTime::fromSecsSinceEpoch(secs, QTimeZone::utc()).toString(Qt::ISODate);
    o["tool"] = QString::fromLatin1(tool);
    o["kind"] = QString::fromLatin1(kind);
    o["warned"] = warned;
    o["bypassed"] = bypassed;
    if (ppid > 0) o["ppid"] = ppid;
    return QJsonDocument(o).toJson(QJsonDocument::Compact) + '\n';
}
constexpr qint64 kSessionSec = 1'700'000'000;
constexpr qint64 kClaudePid = 4242;
}  // namespace

TEST(McpdUsageSnapshots, Ants5776RawSideCountsThisSessionOnly) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("count.jsonl"));
    QFile f(path);
    ASSERT_TRUE(f.open(QIODevice::WriteOnly));
    f.write(tallyRow(kSessionSec, "grep", "search", true, false, kClaudePid));
    f.write(tallyRow(kSessionSec + 100, "cat", "read", false, true, kClaudePid));
    f.write(tallyRow(kSessionSec + 200, "rg", "search", false, false, kClaudePid));
    f.write(tallyRow(kSessionSec + 300, "grep", "search", true, false, 9999));
    f.write(tallyRow(kSessionSec - 1, "grep", "search", true, false, kClaudePid));
    f.write(tallyRow(kSessionSec + 400, "find", "search", true, false, 0));
    f.write("not json\n");
    f.close();

    const QJsonObject raw = rawSideFromTally(path, kClaudePid, kSessionSec * 1000 + 500);
    EXPECT_EQ(raw.value(QStringLiteral("searches")).toInt(), 2);
    EXPECT_EQ(raw.value(QStringLiteral("reads")).toInt(), 1);
    EXPECT_EQ(raw.value(QStringLiteral("nudged")).toInt(), 1);
    EXPECT_EQ(raw.value(QStringLiteral("bypassed")).toInt(), 1);
    const QJsonObject byTool = raw.value(QStringLiteral("by_tool")).toObject();
    EXPECT_EQ(byTool.size(), 3) << QJsonDocument(byTool).toJson().toStdString();
    EXPECT_EQ(byTool.value(QStringLiteral("grep")).toInt(), 1);
    EXPECT_EQ(byTool.value(QStringLiteral("cat")).toInt(), 1);
    EXPECT_EQ(byTool.value(QStringLiteral("rg")).toInt(), 1);

    const QJsonObject none = rawSideFromTally(dir.filePath(QStringLiteral("absent.jsonl")),
                                              kClaudePid, 0);
    EXPECT_EQ(none.value(QStringLiteral("searches")).toInt(-1), 0);
    EXPECT_TRUE(none.value(QStringLiteral("by_tool")).toObject().isEmpty());
}

TEST(McpdUsageSnapshots, Ants5776OverlayAddsRawSide) {
    const QJsonObject raw{{QStringLiteral("searches"), 4}};
    QJsonObject env = sessionFieldsJson(Snapshot{});
    env["ok"] = true;
    const QJsonObject got = envOf(overlaySessionOnReply(replyLine(env), localSession(), raw));
    EXPECT_EQ(got.value(QStringLiteral("raw_side")).toObject(), raw);
    // A reply the overlay leaves alone gains nothing.
    QJsonObject refused;
    refused["ok"] = false;
    refused["tools_called"] = 2;
    const QByteArray r = replyLine(refused);
    EXPECT_EQ(overlaySessionOnReply(r, localSession(), raw), r);
}

// ANTS-7802 — what an outside program reads, from a real ants-mcpd. The
// contract is docs/mcpd-usage-snapshot.md.
namespace {

// Runs one call in a helper whose ANTS_CLIENT_TAG is `tag`, lets it exit, and
// returns the snapshot it left.
QJsonObject snapshotAfterOneCall(const QString &tag) {
    QTemporaryDir project;
    QTemporaryDir data;
    writeRaw(project.filePath(QStringLiteral("a.cpp")), "int one() { return 1; }\n");
    {
        ants_test::McpdSession s(project.path(), project.filePath(QStringLiteral("no.sock")),
                                 {{QStringLiteral("XDG_DATA_HOME"), data.path()},
                                  {QStringLiteral("ANTS_CLIENT_TAG"), tag}});
        EXPECT_TRUE(s.started());
        s.call(QStringLiteral("file_outline"),
               QJsonObject{{"path", "a.cpp"}, {"caller_cwd", project.path()}});
        EXPECT_TRUE(s.closeInputAndDrain());
    }
    const QDir dir(data.path() + QStringLiteral("/ants-terminal/mcpd-usage"));
    const QStringList names = dir.entryList({QStringLiteral("*.json")}, QDir::Files);
    EXPECT_EQ(names.size(), 1);
    if (names.size() != 1) return {};
    QFile f(dir.filePath(names.first()));
    EXPECT_TRUE(f.open(QIODevice::ReadOnly));
    return QJsonDocument::fromJson(f.readAll()).object();
}

}  // namespace

TEST(McpdUsageSnapshots, Ants7802SnapshotNamesItsClientAndSavings) {
    const QString tag = QStringLiteral("  5f0c\n\x1b[31m-uuid\t") + QString(200, QLatin1Char('x'));
    const QJsonObject o = snapshotAfterOneCall(tag);
    ASSERT_FALSE(o.isEmpty());
    EXPECT_EQ(o.value(QStringLiteral("format")).toInt(), 1);
    EXPECT_EQ(o.value(QStringLiteral("parent_pid")).toInteger(),
              QCoreApplication::applicationPid());
    const QString expected = (QStringLiteral("  5f0c[31m-uuid") + QString(200, QLatin1Char('x')))
                                 .trimmed().left(128);
    EXPECT_EQ(o.value(QStringLiteral("client_tag")).toString(), expected);

    QHash<QString, ToolCounter> tools;
    QHash<QString, qint64> roots;
    QString why;
    ASSERT_TRUE(snapshotFromJson(o, &tools, &roots, &why)) << why.toStdString();
    EXPECT_GT(o.value(QStringLiteral("est_tokens_saved")).toInteger(), 0);
    EXPECT_EQ(o.value(QStringLiteral("est_tokens_saved")).toInteger(), totalSavedOf(tools));
}

TEST(McpdUsageSnapshots, Ants7802NoClientTagNoKey) {
    const QJsonObject o = snapshotAfterOneCall(QString());
    ASSERT_FALSE(o.isEmpty());
    EXPECT_FALSE(o.contains(QStringLiteral("client_tag")));
}
