// ANTS-7883 — a fresh Claude Code session started with the selected text.
// See spec.md.

#include "claudefreshstart.h"
#include "claudeintegration.h"

#include <gtest/gtest.h>

#include <QCoreApplication>
#include <QDeadlineTimer>
#include <QFile>
#include <QObject>
#include <QStringList>
#include <QTemporaryDir>
#include <QThread>

#include <unistd.h>
#include "../../_support/testfiles.h"

using ClaudeFreshStart::Session;

namespace {

// A tab whose Claude Code record the test sets by hand.
struct FakeTab {
    Session now{QStringLiteral("old"), true};
    QStringList log;
    QObject owner;

    void run(int timeoutMs = 5000) {
        ClaudeFreshStart::run(&owner, {
            .type = [this](const QByteArray &k) { log << QStringLiteral("type:") + QString::fromUtf8(k); },
            .submit = [this](const QString &t) { log << QStringLiteral("submit:") + t; },
            .session = [this] { return now; },
            .failed = [this](const QString &) { log << QStringLiteral("failed"); },
        }, QStringLiteral("resume"), /*pollMs=*/5, timeoutMs);
    }
};

void pump(int ms) {
    const QDeadlineTimer deadline(ms);
    while (!deadline.hasExpired()) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        QThread::msleep(1);
    }
}

const QString kCleared = QStringLiteral("type:/clear\r");

}  // namespace

TEST(ClaudeFreshStart, Inv1PromptWaitsForAnIdleNewSession) {
    FakeTab tab;
    tab.run();
    pump(40);
    EXPECT_EQ(tab.log, QStringList{kCleared}) << "sent into the old session";
    tab.now = {QStringLiteral("new"), false};
    pump(40);
    EXPECT_EQ(tab.log, QStringList{kCleared}) << "sent before the new session was idle";
    tab.now.idle = true;
    pump(40);
    EXPECT_EQ(tab.log, (QStringList{kCleared, QStringLiteral("submit:resume")}));
}

TEST(ClaudeFreshStart, Inv2NoNewSessionSendsNothing) {
    FakeTab tab;
    tab.run(/*timeoutMs=*/30);
    pump(120);
    EXPECT_EQ(tab.log, (QStringList{kCleared, QStringLiteral("failed")}));
}

TEST(ClaudeFreshStart, Inv3UnreadableOrBusySessionIsNotCleared) {
    for (const Session &s : {Session{}, Session{QStringLiteral("old"), false}}) {
        FakeTab tab;
        tab.now = s;
        tab.run();
        pump(20);
        EXPECT_EQ(tab.log, QStringList{QStringLiteral("failed")});
    }
}

TEST(ClaudeFreshStart, Inv4PromptDropsTheSharedMargin) {
    EXPECT_EQ(ClaudeFreshStart::promptFrom(
                  QStringLiteral("\n  Resume:   \n\n    - step one\n  end  \n")),
              QStringLiteral("Resume:\n\n  - step one\nend"));
    EXPECT_TRUE(ClaudeFreshStart::promptFrom(QStringLiteral("  \n \n")).isEmpty());
}

TEST(ClaudeFreshStart, Inv5RecordIsReadFromTheProcessesOwnFile) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const pid_t pid = ::getpid();
    const auto record = [&](const QByteArray &json) {
        return ants_test::writeFile(
            QStringLiteral("%1/%2.json").arg(dir.path()).arg(pid), json);
    };
    EXPECT_TRUE(ClaudeIntegration::recordedSession(pid, dir.path()).id.isEmpty());
    ASSERT_TRUE(record(R"({"sessionId":"abc-1","status":"idle"})"));
    const auto idle = ClaudeIntegration::recordedSession(pid, dir.path());
    EXPECT_EQ(idle.id, QStringLiteral("abc-1"));
    EXPECT_TRUE(idle.idle);
    ASSERT_TRUE(record(R"({"sessionId":"abc-1","status":"dreaming"})"));
    EXPECT_FALSE(ClaudeIntegration::recordedSession(pid, dir.path()).idle);
}
