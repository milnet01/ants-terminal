// Feature-conformance test for ANTS-5516 — roadmap_query mode:"ledger".
// Contract: tests/features/roadmap_ledger/spec.md
//
// The pure half only: which in-progress items are stale, which commit
// subjects name no id, and which tag is the newest release. The verb that
// gathers store rows and git output is exercised end to end, not here.
#include <gtest/gtest.h>

#include "roadmapledger.h"
#include "gitwrap.h"   // ANTS-7245 — the commit half's failure reason

#include <QDate>

using RoadmapLedger::InProgressItem;

TEST(RoadmapLedger, StaleIsAtLeastStaleDaysUntouchedOldestFirstUndatedFirst) {
    const QDate today(2026, 10, 21);
    const QVector<InProgressItem> items = {
        {QStringLiteral("ANTS-1"), QStringLiteral("fresh"),    QStringLiteral("2026-10-08")},  // 13 days
        {QStringLiteral("ANTS-2"), QStringLiteral("boundary"), QStringLiteral("2026-10-07")},  // 14 days
        {QStringLiteral("ANTS-3"), QStringLiteral("old"),      QStringLiteral("2026-09-01")},
        {QStringLiteral("ANTS-4"), QStringLiteral("undated"),  QString()},
    };
    const auto stale = RoadmapLedger::staleInProgress(items, today, 14);
    ASSERT_EQ(3, stale.size());
    EXPECT_EQ(QStringLiteral("ANTS-4"), stale.at(0).id);
    EXPECT_EQ(-1, stale.at(0).days);
    EXPECT_EQ(QStringLiteral("ANTS-3"), stale.at(1).id);
    EXPECT_EQ(50, stale.at(1).days);
    EXPECT_EQ(QStringLiteral("ANTS-2"), stale.at(2).id);
    EXPECT_EQ(14, stale.at(2).days);
}

TEST(RoadmapLedger, CommitsWithoutIdMatchTheWholeIdOnly) {
    // RoadmapLedger::kLogFormat: one NUL-ended record a commit.
    // ANTS-7184 — an id in the body counts as well as one in the subject.
    QByteArray log;
    for (const char *record : {"a1\t2026-10-01\tANTS-5507: changelog_query lint\t\n",
                               "b2\t2026-10-01\tRoadmap: close ANTS-4945 (resolved by ANTS-5098)\t\n",
                               "c3\t2026-10-01\tCLAUDE.md: other sessions' requests move up\tNo id here.\n",
                               "d4\t2026-10-01\tXANTS-12 is another project's id\t\n",
                               "e5\t2026-10-01\tFix ANTS-12a typo\t\n",
                               "f6\t2026-10-01\tTidy the release notes\tPart of ANTS-7184.\n"})
        log.append(record).append('\0');
    const auto rows = RoadmapLedger::commitsWithoutId(log, QStringLiteral("ANTS"));
    ASSERT_EQ(3, rows.size());
    EXPECT_EQ(QStringLiteral("c3"), rows.at(0).sha);
    EXPECT_EQ(QStringLiteral("CLAUDE.md: other sessions' requests move up"), rows.at(0).subject);
    EXPECT_EQ(QStringLiteral("d4"), rows.at(1).sha);
    EXPECT_EQ(QStringLiteral("e5"), rows.at(2).sha);
}

// ANTS-7868 — each cited id with its first and last commit date and count;
// one commit naming an id twice counts once.
TEST(RoadmapLedger, Ants7868CitedIdsCarryFirstLastAndCount) {
    QByteArray log;
    for (const char *record : {"a1\t2026-12-03\tANTS-12: later\tSee ANTS-12 again.\n",
                               "b2\t2026-11-20\tANTS-7 and ANTS-12\t\n",
                               "c3\t2026-12-01\tNo id\t\n",
                               "d4\t2026-11-25\tXANTS-9 is not ours\t\n"})
        log.append(record).append('\0');
    const auto ids = RoadmapLedger::citedIds(log, QStringLiteral("ANTS"));
    ASSERT_EQ(2, ids.size());
    EXPECT_EQ(QStringLiteral("ANTS-7"), ids.at(0).id);
    EXPECT_EQ(1, ids.at(0).commits);
    EXPECT_EQ(QStringLiteral("ANTS-12"), ids.at(1).id);
    EXPECT_EQ(2, ids.at(1).commits);
    EXPECT_EQ(QStringLiteral("2026-11-20"), ids.at(1).first);
    EXPECT_EQ(QStringLiteral("2026-12-03"), ids.at(1).last);
    EXPECT_TRUE(RoadmapLedger::citedIds(log, QString()).isEmpty());
    EXPECT_EQ(QStringLiteral("2026-11-20"), RoadmapLedger::oldestDate(log));
    EXPECT_TRUE(RoadmapLedger::oldestDate(QByteArray()).isEmpty());
}

TEST(RoadmapLedger, NewestStableTagComparesNumbersAndSkipsSuffixes) {
    const QByteArray refs = "v0.7.99\nv0.7.114\nv0.8.0-rc1\nnightly\nv0.7.2\n";
    EXPECT_EQ(QStringLiteral("v0.7.114"), RoadmapLedger::newestStableTag(refs));
    EXPECT_TRUE(RoadmapLedger::newestStableTag("nightly\n").isEmpty());
}

// ANTS-7245 — a git log that never started, or was stopped, writes no stderr,
// so the reply's reason came back empty ("git log failed: "). Each way a run
// can fail now names itself.
TEST(RoadmapLedger, Ants7245GitFailureAlwaysHasAReason) {
    GitWrap::Result notStarted;                       // started = false
    EXPECT_EQ(GitWrap::failureReason(notStarted), QStringLiteral("did not start"));

    GitWrap::Result stopped;
    stopped.started = true; stopped.timedOut = true;
    EXPECT_TRUE(GitWrap::failureReason(stopped).contains(QStringLiteral("time limit")));

    GitWrap::Result crashed;
    crashed.started = true; crashed.crashed = true;
    EXPECT_EQ(GitWrap::failureReason(crashed), QStringLiteral("crashed"));

    GitWrap::Result quiet;
    quiet.started = true; quiet.exitCode = 128;
    EXPECT_EQ(GitWrap::failureReason(quiet), QStringLiteral("exit 128"));

    GitWrap::Result said = quiet;
    said.stderrTail = "fatal: bad revision 'v9..HEAD'\n";
    EXPECT_EQ(GitWrap::failureReason(said),
              QStringLiteral("exit 128: fatal: bad revision 'v9..HEAD'"));
}

// A synthesised id counts as an id, and is not the plain id of its number.
TEST(RoadmapLedger, Ants5874SynthesisedIdsCount) {
    QByteArray log;
    for (const char *record : {"a1\t2026-12-01\tDEMO-S0001: one\t\n",
                               "b2\t2026-12-02\tDEMO-0001: two\t\n"})
        log.append(record).append('\0');
    EXPECT_TRUE(RoadmapLedger::commitsWithoutId(log, QStringLiteral("DEMO")).isEmpty());
    const auto ids = RoadmapLedger::citedIds(log, QStringLiteral("DEMO"));
    ASSERT_EQ(2, ids.size());
    EXPECT_EQ(QStringLiteral("DEMO-0001"), ids.at(0).id);
    EXPECT_EQ(QStringLiteral("DEMO-S0001"), ids.at(1).id);
}
