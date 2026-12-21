// ProcessDrain keeps a bounded slice of a child's output — see spec.md.
// ANTS-6497.

#include "processdrain.h"

#include <QElapsedTimer>
#include <QProcess>
#include <QString>
#include <QStringList>

#include <gtest/gtest.h>

namespace {

bool startSh(QProcess &p, const QString &script) {
    p.setProcessChannelMode(QProcess::MergedChannels);
    p.start(QStringLiteral("/bin/sh"), {QStringLiteral("-c"), script});
    return p.waitForStarted(5000);
}

// 3 MB of 'a': far past any cap below.
const QString kBigBody = QStringLiteral("head -c 3000000 /dev/zero | tr '\\0' a");

}  // namespace

// INV-1
TEST(ProcessDrain, ShortOutputIsKeptWhole) {
    QProcess p;
    ASSERT_TRUE(startSh(p, QStringLiteral("printf hello")));
    const auto r = ProcessDrain::run(p, 10000, 100, ProcessDrain::Keep::Tail);
    EXPECT_EQ(r.bytes, QByteArray("hello"));
    EXPECT_FALSE(r.truncated);
    EXPECT_FALSE(r.timedOut);
}

// INV-2
TEST(ProcessDrain, TailKeepsTheLastBytes) {
    QProcess p;
    ASSERT_TRUE(startSh(p, kBigBody + QStringLiteral("; printf END")));
    const auto r = ProcessDrain::run(p, 30000, 1000, ProcessDrain::Keep::Tail);
    EXPECT_EQ(r.bytes.size(), 1000);
    EXPECT_TRUE(r.bytes.endsWith("aEND"));
    EXPECT_TRUE(r.truncated);
    EXPECT_FALSE(r.timedOut);
}

// INV-3
TEST(ProcessDrain, HeadKeepsTheFirstBytesAndRunsToTheEnd) {
    QProcess p;
    ASSERT_TRUE(startSh(p, QStringLiteral("printf START; ") + kBigBody + QStringLiteral("; exit 3")));
    const auto r = ProcessDrain::run(p, 30000, 1000, ProcessDrain::Keep::Head);
    EXPECT_EQ(r.bytes.size(), 1000);
    EXPECT_TRUE(r.bytes.startsWith("STARTa"));
    EXPECT_TRUE(r.truncated);
    EXPECT_EQ(p.exitCode(), 3) << "the child was stopped before it finished";
}

// INV-4
TEST(ProcessDrain, PastTheDeadlineTheProcessIsKilled) {
    QProcess p;
    ASSERT_TRUE(startSh(p, QStringLiteral("exec sleep 30")));
    QElapsedTimer clock;
    clock.start();
    const auto r = ProcessDrain::run(p, 300, 100, ProcessDrain::Keep::Tail);
    EXPECT_TRUE(r.timedOut);
    EXPECT_LT(clock.elapsed(), 5000);
    EXPECT_EQ(p.state(), QProcess::NotRunning);
}

// INV-5 (ANTS-7450) — a negative cap keeps every byte, as GitWrap's does.
// Red on the parent commit: the cap was clamped to 0 and bytes.size() was 0.
TEST(ProcessDrain, NegativeCapKeepsEverythingHead) {
    QProcess p;
    ASSERT_TRUE(startSh(p, kBigBody));
    const auto r = ProcessDrain::run(p, 30000, -1, ProcessDrain::Keep::Head);
    EXPECT_EQ(r.bytes.size(), 3000000);
    EXPECT_FALSE(r.truncated);
}

TEST(ProcessDrain, NegativeCapKeepsEverythingTail) {
    QProcess p;
    ASSERT_TRUE(startSh(p, kBigBody));
    const auto r = ProcessDrain::run(p, 30000, -1, ProcessDrain::Keep::Tail);
    EXPECT_EQ(r.bytes.size(), 3000000);
    EXPECT_FALSE(r.truncated);
}

// INV-6 (ANTS-7450) — with a terminate grace the child gets SIGTERM first
// and a stderr cap also drains stderr.
TEST(ProcessDrain, TermGraceStopsTheChildAndStderrIsCapped) {
    QProcess p;
    p.setProcessChannelMode(QProcess::SeparateChannels);
    p.start(QStringLiteral("/bin/sh"),
            {QStringLiteral("-c"), QStringLiteral("echo abcdefgh >&2; exec sleep 30")});
    ASSERT_TRUE(p.waitForStarted(5000));
    const auto r = ProcessDrain::run(p, 400, 100, ProcessDrain::Keep::Head, 200, 4);
    EXPECT_TRUE(r.timedOut);
    EXPECT_EQ(p.state(), QProcess::NotRunning);
    EXPECT_EQ(r.stderrBytes, QByteArray("abcd"));
}

// INV-7 (ANTS-7996) — the streaming run hands every read of stdout to the
// sink, in order, and keeps none of it itself.
TEST(ProcessDrain, StreamHandsEveryReadToTheSink) {
    QProcess p;
    ASSERT_TRUE(startSh(p, kBigBody + QStringLiteral("; printf END")));
    QByteArray seen;
    const auto r = ProcessDrain::run(p, 30000, [&](const QByteArray &chunk) {
        seen.append(chunk);
        return false;
    }, {});
    EXPECT_EQ(seen.size(), 3000003);
    EXPECT_TRUE(seen.endsWith("END"));
    EXPECT_TRUE(r.bytes.isEmpty());
    EXPECT_FALSE(r.timedOut);
}

// INV-7 — a sink that returns true stops the child well before the deadline,
// is not called again, and the run does not count as timed out.
TEST(ProcessDrain, SinkStopEndsTheChild) {
    QProcess p;
    ASSERT_TRUE(startSh(p, QStringLiteral("printf go; exec sleep 30")));
    int calls = 0;
    QElapsedTimer clock;
    clock.start();
    const auto r = ProcessDrain::run(p, 30000, [&](const QByteArray &) {
        ++calls;
        return true;
    }, {.termGraceMs = 200, .postKillWaitMs = 200, .readSliceMs = 50});
    EXPECT_LT(clock.elapsed(), 5000);
    EXPECT_EQ(calls, 1);
    EXPECT_FALSE(r.timedOut);
    EXPECT_EQ(p.state(), QProcess::NotRunning);
}
