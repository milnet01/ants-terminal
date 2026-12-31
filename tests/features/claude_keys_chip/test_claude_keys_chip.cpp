// ANTS-8139 — the status bar's "Keys not hidden" pill. Contract: spec.md here.

#include "../../_support/testfiles.h"
#include "../../_support/window_sandbox.h"

#include "claudeaddon.h"
#include "claudeintegration.h"
#include "claudestatuswidgets.h"
#include "claudetabtracker.h"
#include "terminalwidget.h"

#include <gtest/gtest.h>

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLabel>
#include <QProcess>
#include <QRegularExpression>
#include <QStatusBar>

#include <memory>

#include <unistd.h>

namespace {

const QString kChat = QStringLiteral("c17cfddc-0438-4f68-b104-d728c37aedc9");

class ClaudeKeysChip : public ::testing::Test {
protected:
    void SetUp() override {
        ASSERT_TRUE(m_box.init());
        m_bar = std::make_unique<QStatusBar>();
        m_controller = std::make_unique<ClaudeStatusBarController>(m_bar.get(), nullptr);
        m_controller->applyTheme(QStringLiteral("Dark"));
        m_chip = m_bar->findChild<QLabel *>(QStringLiteral("claudeKeysChip"));
        ASSERT_NE(m_chip, nullptr);
    }
    bool shownFor(pid_t claude, bool missing, qint64 nowMs) {
        m_controller->warnOfMissingAddon(claude, kChat, missing, nowMs);
        return !m_chip->isHidden();
    }

    ants_test::WindowSandbox m_box;
    std::unique_ptr<QStatusBar> m_bar;
    std::unique_ptr<ClaudeStatusBarController> m_controller;
    QLabel *m_chip = nullptr;
};

}  // namespace

TEST_F(ClaudeKeysChip, Inv1MissingOnlyAfterWorkInSilence) {
    // This process stands in for Claude.
    const pid_t me = ::getpid();
    const qint64 started = 1000000;
    EXPECT_TRUE(ClaudeAddon::isMissing(me, started, started + 1)) << "it was never installed";
    EXPECT_FALSE(ClaudeAddon::isMissing(me, started, started)) << "a resumed chat's old request";
    EXPECT_FALSE(ClaudeAddon::isMissing(0, started, started + 1));

    const QString mod = QFileInfo(ClaudeAddon::requestsPath()).path() + QStringLiteral("/claude-mod");
    ASSERT_TRUE(ants_test::writeFile(mod + "/hooks/register.js", "x"));
    const qint64 installed = QFileInfo(mod + "/hooks/register.js").lastModified().toMSecsSinceEpoch();
    EXPECT_FALSE(ClaudeAddon::isMissing(me, started, installed)) << "it was loading then";
    EXPECT_TRUE(ClaudeAddon::isMissing(me, started, installed + 1));

    QProcess tail;
    tail.start(QStringLiteral("tail"), {"-q", "-n", "0", "-F", mod + "/../session-requests"});
    ASSERT_TRUE(tail.waitForStarted());
    EXPECT_TRUE(ants_test::waitUntil([&] { return !ClaudeAddon::isMissing(me, started, installed + 1); }));
    tail.kill();
    tail.waitForFinished();
}

TEST_F(ClaudeKeysChip, Inv1HeardThroughALinkedFolder) {
    const QString data = m_box.tmp.filePath(QStringLiteral("data"));
    ASSERT_TRUE(QDir().mkpath(data + "/ants-terminal"));
    const QString link = m_box.tmp.filePath(QStringLiteral("linked"));
    ASSERT_TRUE(QFile::link(data, link));
    m_box.guard.setEnv("XDG_DATA_HOME", link.toUtf8());
    for (const QString &folder : {data, link}) {
        QProcess tail;
        tail.start(QStringLiteral("tail"),
                   {"-q", "-n", "0", "-F", folder + "/ants-terminal/claude-mod/../session-requests"});
        ASSERT_TRUE(tail.waitForStarted());
        EXPECT_TRUE(ants_test::waitUntil([] { return ClaudeAddon::hears(::getpid()); })) << folder.toStdString();
        tail.kill();
        tail.waitForFinished();
    }
}

TEST_F(ClaudeKeysChip, Inv2SaysSoOnceItIsSure) {
    qint64 now = 1000000;
    EXPECT_FALSE(shownFor(7, false, now));
    EXPECT_FALSE(shownFor(7, true, now));
    EXPECT_FALSE(shownFor(7, true, now + 9999));
    EXPECT_FALSE(shownFor(8, true, now + 10000)) << "another tab's Claude";
    EXPECT_TRUE(shownFor(7, true, now + 10000));
    EXPECT_FALSE(shownFor(7, false, now + 12000));
    EXPECT_EQ(m_chip->toolTip(), QString());
    EXPECT_FALSE(shownFor(7, true, now + 14000)) << "it was heard in between";
}

TEST_F(ClaudeKeysChip, Inv3SaysWhatToDo) {
    shownFor(7, true, 1);
    ASSERT_TRUE(shownFor(7, true, 10001));
    EXPECT_EQ(m_chip->text(), QStringLiteral("Keys not hidden"));
    for (const QString &part : {"claude --resume " + kChat, QStringLiteral("Settings → General")})
        EXPECT_TRUE(m_chip->toolTip().contains(part)) << part.toStdString();
    EXPECT_EQ(m_chip->accessibleDescription(), m_chip->toolTip());
}

TEST_F(ClaudeKeysChip, Inv4AsksAboutTheFocusedChat) {
    m_box.guard.unsetEnv("CLAUDE_CONFIG_DIR");
    // A shell with a stand-in Claude that has no add-on.
    const QString claude = m_box.tmp.filePath(QStringLiteral("claude"));
    ASSERT_TRUE(QFile::link(QStringLiteral("/usr/bin/sleep"), claude));
    const QString shell = m_box.tmp.filePath(QStringLiteral("shell"));
    ASSERT_TRUE(ants_test::writeFile(shell, "#!/bin/sh\n'" + claude.toUtf8() + "' 60 &\nwait\n"));
    ASSERT_TRUE(QFile::setPermissions(shell, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
    ClaudeIntegration integration;
    ClaudeTabTracker tracker;
    TerminalWidget pane;
    ASSERT_TRUE(pane.startShell(m_box.tmp.path(), shell));
    ASSERT_TRUE(ants_test::waitUntil([&] { return pane.shellPid() > 0; }));
    tracker.trackShell(pane.shellPid());
    ASSERT_TRUE(ants_test::waitUntil([&] { return tracker.claudePid(pane.shellPid()) > 0; }));
    const pid_t pid = tracker.claudePid(pane.shellPid());

    const QString chat = m_box.tmp.filePath(kChat + QStringLiteral(".jsonl"));
    const QByteArray sent = QDateTime::currentDateTimeUtc().addSecs(1).toString(Qt::ISODateWithMs).toUtf8();
    const QByteArray reply = R"({"type":"assistant","timestamp":")" + sent
        + R"(","message":{"id":"a","stop_reason":"end_turn","usage":{"input_tokens":1,"cache_creation_input_tokens":9}}})"
        + "\n";
    ASSERT_TRUE(ants_test::writeFile(chat, reply));
    m_controller->attach(&integration, &tracker, nullptr, nullptr);
    m_controller->setFocusedTerminalProvider([&] { return &pane; });
    const auto shownOnTick = [&] {
        // As if it had been missing for long enough.
        m_controller->warnOfMissingAddon(pid, kChat, false, 0);
        m_controller->warnOfMissingAddon(pid, kChat, true, QDateTime::currentMSecsSinceEpoch() - 10000);
        m_controller->followFocusedPane();
        m_controller->refreshCacheChip();
        return !m_chip->isHidden();
    };
    QString folder = pane.shellCwd();
    folder.replace(QRegularExpression(QStringLiteral("[^A-Za-z0-9]")), QStringLiteral("-"));
    ASSERT_TRUE(ants_test::writeFile(m_box.tmp.filePath("home/.claude/projects/" + folder + "/other.jsonl"), reply));
    ASSERT_FALSE(integration.activeSessionPath(pane.shellCwd()).isEmpty());
    ASSERT_TRUE(tracker.transcriptPath(pane.shellPid()).isEmpty());
    EXPECT_FALSE(shownOnTick()) << "that may be another tab's chat";
    tracker.forceRefreshForTest(pane.shellPid(), chat);
    EXPECT_TRUE(shownOnTick());
    // What Claude Code says of itself outranks the tracker's guess.
    const auto recordChat = [&](const QString &id) {
        return ants_test::writeFile(m_box.tmp.filePath(QStringLiteral("home/.claude/sessions/%1.json").arg(pid)),
                                    R"({"sessionId":")" + id + R"("})");
    };
    ASSERT_TRUE(recordChat(QStringLiteral("f437ba4c-7556-4b48-85ea-faf614592950")));
    EXPECT_FALSE(shownOnTick()) << "the tracker is bound to another tab's chat";
    ASSERT_TRUE(recordChat(kChat));
    EXPECT_TRUE(shownOnTick());
    m_controller->resetForTabSwitch();
    EXPECT_TRUE(m_chip->isHidden()) << "the next tab is another chat";
    EXPECT_TRUE(shownOnTick());

    const QString config = m_box.tmp.filePath(QStringLiteral("config/ants-terminal/config.json"));
    ASSERT_TRUE(ants_test::writeFile(config, R"({"claude.mask_secrets": false})"));
    ASSERT_TRUE(QFile::setPermissions(config, QFile::ReadOwner | QFile::WriteOwner));
    EXPECT_FALSE(shownOnTick());
}
