// Claude context meter — contract: spec.md here.

#include "../../_support/srcgrep.h"
#include "../../_support/xdg_guard.h"

#include "claudeintegration.h"
#include "claudestatuswidgets.h"
#include "claudetabtracker.h"
#include "config.h"

#include <gtest/gtest.h>

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>

#include <unistd.h>

#include <string>

#ifndef ANTS_CLAUDESTATUSWIDGETS_SOURCES
#  error "ANTS_CLAUDESTATUSWIDGETS_SOURCES compile definition required"
#endif
#ifndef ANTS_CLAUDEINTEGRATION_SOURCES
#  error "ANTS_CLAUDEINTEGRATION_SOURCES compile definition required"
#endif
#ifndef SRC_CLAUDETABTRACKER_CPP_PATH
#  error "SRC_CLAUDETABTRACKER_CPP_PATH compile definition required"
#endif

namespace {

// The usage figures of a real Opus session (2026-10-01), where input_tokens
// alone is 2.
QString writeTranscript(const QTemporaryDir &tmp) {
    QString path = tmp.path() + "/ctx.jsonl";
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly)) return {};
    f.write(R"({"type":"assistant","message":{"stop_reason":"end_turn","usage":)"
            R"({"input_tokens":2,"cache_creation_input_tokens":153,)"
            R"("cache_read_input_tokens":456634,"output_tokens":338},)"
            R"("content":[{"type":"text","text":"x"}]}})");
    f.close();
    return path;
}

}  // namespace

// INV-1
TEST(ClaudeContextMeter, Inv1TokensSumAllThreeFields) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const auto snap = ClaudeIntegration::parseTranscriptTail(writeTranscript(tmp), false);
    EXPECT_EQ(snap.contextTokens, 457127);   // + output_tokens 338
}

// INV-7 (ANTS-5631) — a compact boundary newer than every usage event is
// the reading: its compactMetadata.postTokens. The record shapes are a
// real auto-compact's (2026-10-13), trimmed to the fields read here.
TEST(ClaudeContextMeter, Inv7CompactBoundaryIsTheNewestReading) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString path = tmp.path() + "/compact.jsonl";
    const QByteArray before =
        R"({"type":"assistant","message":{"stop_reason":"end_turn","usage":)"
        R"({"input_tokens":2,"cache_creation_input_tokens":1000,)"
        R"("cache_read_input_tokens":300511,"output_tokens":40}}})" "\n"
        R"({"type":"system","subtype":"compact_boundary","compactMetadata":)"
        R"({"trigger":"auto","preTokens":301513,"postTokens":24450}})" "\n"
        R"({"type":"user","isCompactSummary":true,"message":{"role":"user",)"
        R"("content":"summary"}})" "\n";
    {
        QFile f(path);
        ASSERT_TRUE(f.open(QIODevice::WriteOnly));
        f.write(before);
    }
    EXPECT_EQ(ClaudeIntegration::parseTranscriptTail(path, false).contextTokens,
              24450)
        << "the pre-compact figure survived the compact";

    // The first reply after the compact is newer again, so it wins.
    {
        QFile f(path);
        ASSERT_TRUE(f.open(QIODevice::Append));
        f.write(R"({"type":"assistant","message":{"stop_reason":"end_turn",)"
                R"("usage":{"input_tokens":2,"cache_creation_input_tokens":55096,)"
                R"("cache_read_input_tokens":32986,"output_tokens":315}}})" "\n");
    }
    EXPECT_EQ(ClaudeIntegration::parseTranscriptTail(path, false).contextTokens,
              88399);   // + output_tokens 315
}

// INV-9 (ANTS-5682) — records after the newest reply are estimated at four
// bytes a token, from their text alone, until the next reply replaces them.
TEST(ClaudeContextMeter, Inv9EstimatesRecordsAfterTheLastReply) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString path = writeTranscript(tmp);   // 457127 with output
    const QByteArray output(40000, 'a');
    {
        QFile f(path);
        ASSERT_TRUE(f.open(QIODevice::Append));
        // A tool result as Claude Code writes it: the output in the message
        // and again in toolUseResult, which is not sent to the model.
        f.write("\n" R"({"type":"user","message":{"role":"user","content":[)"
                R"({"type":"tool_result","tool_use_id":"t1","content":")"
                + output + R"("}]},"toolUseResult":{"stdout":")" + output
                + R"("}})" "\n");
        // A typed prompt and a text block count; an image does not.
        const QByteArray typed(4000, 'b');
        f.write(R"({"type":"user","message":{"role":"user","content":")" + typed
                + R"("}})" "\n");
        f.write(R"({"type":"user","message":{"role":"user","content":[)"
                R"({"type":"text","text":")" + typed
                + R"("},{"type":"image","source":{"type":"base64","data":")" + output
                + R"("}}]}})" "\n");
    }
    auto snap = ClaudeIntegration::parseTranscriptTail(path, false);
    EXPECT_EQ(snap.contextTokens, 457127 + 12000)
        << "tool output, prompt and text are counted once, at bytes / 4";
    EXPECT_TRUE(snap.contextEstimated);

    // The next reply is the real figure again.
    {
        QFile f(path);
        ASSERT_TRUE(f.open(QIODevice::Append));
        f.write(R"({"type":"assistant","message":{"stop_reason":"end_turn",)"
                R"("usage":{"input_tokens":2,"cache_creation_input_tokens":12000,)"
                R"("cache_read_input_tokens":456634,"output_tokens":100}}})" "\n");
    }
    snap = ClaudeIntegration::parseTranscriptTail(path, false);
    EXPECT_EQ(snap.contextTokens, 468736);
    EXPECT_FALSE(snap.contextEstimated);
}

// INV-10 (ANTS-5731) — the newest usage record is found however much
// non-usage data follows it. The real case (2026-10-16): after a relaunch, a
// long session's last 128 KB held only metadata records, and the meter
// stayed hidden until the next reply.
TEST(ClaudeContextMeter, Inv10UsageFoundPastTrailingMetadata) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString path = writeTranscript(tmp);   // 457127 with output
    {
        QFile f(path);
        ASSERT_TRUE(f.open(QIODevice::Append));
        f.write("\n");
        const QByteArray pad(1500, 'p');
        // About 300 KB: past the 32 KB first window and several doublings.
        for (int i = 0; i < 200; ++i)
            f.write(R"({"type":"attachment","attachment":{"type":"note","text":")"
                    + pad + R"("}})" "\n"
                    R"({"type":"last-prompt","lastPrompt":"look"})" "\n");
    }
    const auto snap = ClaudeIntegration::parseTranscriptTail(path, false);
    EXPECT_EQ(snap.contextTokens, 457127)
        << "the window stopped growing before it reached a usage record";
    EXPECT_FALSE(snap.contextEstimated);

    // The same transcript read the way a relaunched terminal reads it.
    ClaudeIntegration ci;
    ci.parseTranscriptForState(path);
    EXPECT_EQ(ci.contextTokens(), 457127);
}

// INV-8 (ANTS-5683) — clearing the reading zeroes it and tells the meter.
TEST(ClaudeContextMeter, Inv8ClearContextReadingHidesTheMeter) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ClaudeIntegration ci;
    ci.parseTranscriptForState(writeTranscript(tmp));
    ASSERT_EQ(ci.contextTokens(), 457127);
    QSignalSpy spy(&ci, &ClaudeIntegration::contextUpdated);
    ci.clearContextReading();
    EXPECT_EQ(ci.contextTokens(), 0);
    EXPECT_EQ(ci.contextPercent(), 0);
    ASSERT_EQ(spy.count(), 1);
    EXPECT_EQ(spy.takeFirst().at(0).toInt(), 0);
    // Nothing to clear: no signal, so a poll with no Claude stays quiet.
    ci.clearContextReading();
    EXPECT_EQ(spy.count(), 0);
}

// INV-8 — pollClaudeProcess clears it when Claude exits and when another
// Claude process replaces it. Source scrape: the poll walks /proc for a real
// child named claude, which a unit test cannot stage.
TEST(ClaudeContextMeter, Inv8PollClearsOnExitAndOnNewProcess) {
    const std::string src = ants_test::slurpClaudeIntegration();
    ASSERT_FALSE(src.empty());
    const size_t at = src.find("void ClaudeIntegration::pollClaudeProcess() {");
    ASSERT_NE(at, std::string::npos);
    const std::string body = src.substr(at, src.find("\n}\n", at) - at);

    const size_t gone = body.find("if (!found) {");
    ASSERT_NE(gone, std::string::npos);
    const std::string goneBlock =
        body.substr(gone, body.find("return;", gone) - gone);
    EXPECT_NE(goneBlock.find("clearContextReading();"), std::string::npos)
        << "Claude exited, but the meter keeps its reading";

    const size_t changed = body.find("if (pidChanged) {");
    ASSERT_NE(changed, std::string::npos);
    const std::string changedBlock =
        body.substr(changed, body.find("\n    }\n", changed) - changed);
    EXPECT_NE(changedBlock.find("clearContextReading();"), std::string::npos)
        << "a new Claude process inherits the old session's reading";
}

// INV-2
TEST(ClaudeContextMeter, Inv2PercentAgainstWindow) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ClaudeIntegration ci;
    EXPECT_EQ(ci.contextWindowTokens(), 1'000'000);
    QSignalSpy spy(&ci, &ClaudeIntegration::contextUpdated);
    ci.parseTranscriptForState(writeTranscript(tmp));
    EXPECT_EQ(ci.contextTokens(), 457127);
    EXPECT_EQ(ci.contextPercent(), 45);   // 457127 * 100 / 1,000,000
    ASSERT_GE(spy.count(), 1);

    spy.clear();
    ci.setContextWindowTokens(500'000);
    EXPECT_EQ(ci.contextPercent(), 91);
    ASSERT_EQ(spy.count(), 1);
    EXPECT_EQ(spy.takeFirst().at(0).toInt(), 91);

    ci.setContextWindowTokens(200'000);
    EXPECT_EQ(ci.contextPercent(), 100);  // capped
}

// INV-3
TEST(ClaudeContextMeter, Inv3ConfigDefaultAndClamp) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ants_test::XdgGuard g;
    g.setTestMode(false);   // test mode would ignore XDG_CONFIG_HOME
    g.setEnv("XDG_CONFIG_HOME", tmp.path().toLocal8Bit());
    {
        Config cfg;
        EXPECT_EQ(cfg.claudeContextWindowTokens(), 1'000'000);
        cfg.setClaudeContextWindowTokens(250'000);
    }
    {
        Config cfg;
        EXPECT_EQ(cfg.claudeContextWindowTokens(), 250'000);
        cfg.setClaudeContextWindowTokens(5);
        EXPECT_EQ(cfg.claudeContextWindowTokens(), 10'000);
        cfg.setClaudeContextWindowTokens(2'000'000'000);
        EXPECT_EQ(cfg.claudeContextWindowTokens(), 10'000'000);
    }
}

// INV-4
TEST(ClaudeContextMeter, Inv4TooltipNamesTheNumbers) {
    const QString low = contextMeterTooltip(456789, 1'000'000, 45);
    EXPECT_TRUE(low.contains(QStringLiteral("456,789"))) << low.toStdString();
    EXPECT_TRUE(low.contains(QStringLiteral("1,000,000"))) << low.toStdString();
    EXPECT_TRUE(low.contains(QStringLiteral("45%"))) << low.toStdString();
    EXPECT_FALSE(low.contains(QStringLiteral("/compact"))) << low.toStdString();
    const QString high = contextMeterTooltip(850000, 1'000'000, 85);
    EXPECT_TRUE(high.contains(QStringLiteral("/compact"))) << high.toStdString();
    // ANTS-5682 — an estimate says so; an exact figure does not.
    EXPECT_FALSE(low.contains(QStringLiteral("Estimated"))) << low.toStdString();
    const QString est = contextMeterTooltip(456789, 1'000'000, 45, true);
    EXPECT_TRUE(est.contains(QStringLiteral("Estimated"))) << est.toStdString();
    // ANTS-5174 — the setting plays no part where Claude Code gave the window.
    EXPECT_TRUE(low.contains(QStringLiteral("Settings"))) << low.toStdString();
    EXPECT_FALSE(contextMeterTooltip(1, 400'000, 0, false, true).contains(QStringLiteral("Settings")));
}

// INV-5 — the handler keys visibility on the token count.
TEST(ClaudeContextMeter, Inv5ShownOnTokensNotPercent) {
    const std::string src = ants_test::slurpClaudeStatusWidgets();
    ASSERT_FALSE(src.empty());
    const size_t at = src.find("&ClaudeIntegration::contextUpdated");
    ASSERT_NE(at, std::string::npos);
    const std::string handler = src.substr(at, src.find("});", at) - at);
    EXPECT_NE(handler.find("contextTokens() <= 0"), std::string::npos)
        << "the meter must hide on no tokens, not on a 0% reading";
    EXPECT_EQ(handler.find("percent <= 0"), std::string::npos)
        << "a small session rounds to 0% and must still show";
}

// INV-5 — apply() hides the meter on Display::Hidden, so its visible path
// must re-show it. Otherwise the meter stays gone after a brief state blip
// until the next contextUpdated, which needs a new assistant reply
// (ANTS-5630).
TEST(ClaudeContextMeter, Inv5ShownAgainAfterHidden) {
    const std::string src = ants_test::slurpClaudeStatusWidgets();
    ASSERT_FALSE(src.empty());
    const size_t at = src.find("void ClaudeStatusBarController::apply() {");
    ASSERT_NE(at, std::string::npos);
    const std::string body = src.substr(at, src.find("\n}\n", at) - at);
    const size_t hidden = body.find("if (d == claudestate::Display::Hidden)");
    ASSERT_NE(hidden, std::string::npos);
    const size_t visible = body.find("return;", hidden);
    ASSERT_NE(visible, std::string::npos);
    const std::string rest = body.substr(visible);
    EXPECT_NE(rest.find("contextTokens() > 0"), std::string::npos)
        << "the visible path must check for a known token count";
    EXPECT_NE(rest.find("m_contextBar->show()"), std::string::npos)
        << "the visible path must re-show the meter it hid";
}

// INV-6 — size, weight and outline.
TEST(ClaudeContextMeter, Inv6ReadableMeter) {
    const std::string src = ants_test::slurpClaudeStatusWidgets();
    ASSERT_FALSE(src.empty());
    EXPECT_NE(src.find("new OutlinedProgressBar(m_statusBar)"), std::string::npos);
    EXPECT_NE(src.find("setFormat(QStringLiteral(\"Context %p%\"))"), std::string::npos);
    const std::string bar = ants_test::slurpFile(SRC_OUTLINEDPROGRESSBAR_H_PATH);
    EXPECT_NE(bar.find("setBold(true)"), std::string::npos);
    EXPECT_NE(bar.find("setPixelSize(13)"), std::string::npos);
    EXPECT_NE(bar.find("strokePath"), std::string::npos)
        << "the text needs a dark outline drawn under it";
    EXPECT_NE(src.find("setFixedSize(160, 22)"), std::string::npos);
}

// INV-11 — the tracker keeps each shell's reading, and a parse with no
// usage does not erase it.
TEST(ClaudeContextMeter, Inv11TrackerKeepsEachShellsReading) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ClaudeTabTracker tracker;
    constexpr pid_t kShell = 424242;   // never a real child: the test seam
    tracker.forceRefreshForTest(kShell, writeTranscript(tmp));
    EXPECT_EQ(tracker.shellState(kShell).contextTokens, 457127);
    EXPECT_FALSE(tracker.shellState(kShell).contextEstimated);

    // A transcript whose tail carries no usage keeps the last reading.
    const QString quiet = tmp.path() + "/quiet.jsonl";
    QFile f(quiet);
    ASSERT_TRUE(f.open(QIODevice::WriteOnly));
    f.write(R"({"type":"user","message":{"role":"user","content":"hi"}})" "\n");
    f.close();
    tracker.forceRefreshForTest(kShell, quiet);
    EXPECT_EQ(tracker.shellState(kShell).contextTokens, 457127);

    // Another shell has none of its own.
    EXPECT_LE(tracker.shellState(kShell + 1).contextTokens, 0);
}

// INV-11 — Claude exiting clears the shell's reading. Source scrape:
// detectClaudeChild walks /proc for a real child, which a test cannot stage.
TEST(ClaudeContextMeter, Inv11TrackerClearsOnExit) {
    const std::string src = ants_test::slurpFile(SRC_CLAUDETABTRACKER_CPP_PATH);
    ASSERT_FALSE(src.empty());
    const size_t at = src.find("void ClaudeTabTracker::detectClaudeChild(");
    ASSERT_NE(at, std::string::npos);
    const size_t gone = src.find("if (found == 0) {", at);
    ASSERT_NE(gone, std::string::npos);
    const std::string block = src.substr(gone, src.find("return;", gone) - gone);
    EXPECT_NE(block.find("contextTokens = -1;"), std::string::npos)
        << "Claude exited, but the tab keeps its reading";
}

// INV-12
TEST(ClaudeContextMeter, Inv12SeedSetsTheReading) {
    ClaudeIntegration ci;
    QSignalSpy spy(&ci, &ClaudeIntegration::contextUpdated);
    ci.seedContextReading(250'000, true);
    EXPECT_EQ(ci.contextTokens(), 250'000);
    EXPECT_TRUE(ci.contextEstimated());
    EXPECT_EQ(ci.contextPercent(), 25);
    ASSERT_EQ(spy.count(), 1);
    EXPECT_EQ(spy.takeFirst().at(0).toInt(), 25);
    ci.seedContextReading(0, false);
    EXPECT_EQ(ci.contextTokens(), 250'000);
    EXPECT_EQ(spy.count(), 0);
}

// INV-13 — the tab switch seeds the meter from the tracker after
// setShellPid, and only when the integration has no reading of its own.
TEST(ClaudeContextMeter, Inv13TabSwitchSeedsFromTheTracker) {
    const std::string mw = ants_test::slurpMainWindow();
    const size_t at = mw.find("void MainWindow::refreshStatusBarForActiveTab() {");
    ASSERT_NE(at, std::string::npos);
    const std::string body = mw.substr(at, mw.find("\n}\n", at) - at);
    const size_t set = body.find("m_claudeIntegration->setShellPid(t->shellPid());");
    ASSERT_NE(set, std::string::npos);
    const size_t seed = body.find("seedContextReading(", set);
    EXPECT_NE(seed, std::string::npos) << "no seed after setShellPid";
    const size_t guard = body.find("contextTokens() <= 0", set);
    EXPECT_TRUE(guard != std::string::npos && guard < seed)
        << "the seed must not overwrite a reading the integration already has";
}

// INV-14 (ANTS-6751) — /clear starts a new session, and a new transcript,
// under the same Claude PID. The focused tab's integration follows the id in
// ~/.claude/sessions/<pid>.json, as the tab tracker does (ANTS-6747), so the
// meter reads the new session and not the one that was cleared.
//
// Staged with a real child named claude (a symlink to sleep), whose parent
// is this process, so this process stands in for the tab's shell.
TEST(ClaudeContextMeter, Inv14MeterFollowsTheSessionAfterClear) {
    const QString sleepBin = QStandardPaths::findExecutable(QStringLiteral("sleep"));
    if (sleepBin.isEmpty()) GTEST_SKIP() << "no sleep on PATH";
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ants_test::XdgGuard envGuard;
    envGuard.setEnv("HOME", tmp.path().toUtf8());

    const QString cwd = tmp.path() + "/work/proj";
    ASSERT_TRUE(QDir().mkpath(cwd));
    ASSERT_TRUE(QDir().mkpath(tmp.path() + "/bin"));
    const QString fakeClaude = tmp.path() + "/bin/claude";
    ASSERT_TRUE(QFile::link(sleepBin, fakeClaude));
    QProcess proc;
    proc.setProgram(fakeClaude);
    proc.setArguments({QStringLiteral("60")});
    proc.setWorkingDirectory(cwd);
    proc.start();
    ASSERT_TRUE(proc.waitForStarted(3000));
    const auto stopProc = qScopeGuard([&]() {
        proc.kill();
        proc.waitForFinished(3000);
    });
    const pid_t child = static_cast<pid_t>(proc.processId());
    // Its own argv[0]: before the exec the child still shows this binary's
    // argv, which also contains "claude" (ANTS-7973).
    const QByteArray argv0 = QFile::encodeName(fakeClaude) + '\0';
    ASSERT_TRUE(QTest::qWaitFor([&]() {
        QFile f(QStringLiteral("/proc/%1/cmdline").arg(child));
        return f.open(QIODevice::ReadOnly) && f.readAll().startsWith(argv0);
    }, 3000));

    const QString projDir = tmp.path() + "/.claude/projects/" +
        ClaudeIntegration::encodeProjectPath(QFileInfo(cwd).canonicalFilePath());
    ASSERT_TRUE(QDir().mkpath(projDir));
    const QByteArray ts =
        QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs).toUtf8();
    const auto reply = [&](const QString &path, int cacheRead) {
        QFile f(path);
        ASSERT_TRUE(f.open(QIODevice::WriteOnly));
        f.write(R"({"type":"assistant","timestamp":")" + ts +
                R"(","message":{"stop_reason":"end_turn","usage":{"input_tokens":0,)"
                R"("cache_creation_input_tokens":0,"cache_read_input_tokens":)" +
                QByteArray::number(cacheRead) +
                R"(,"output_tokens":0},"content":[{"type":"text","text":"x"}]}})" "\n");
    };
    reply(projDir + "/old-session.jsonl", 400000);

    ClaudeIntegration ci;
    ci.setShellPid(::getpid());
    ASSERT_TRUE(QTest::qWaitFor([&]() { return ci.contextTokens() == 400000; }, 8000))
        << "setup: the first transcript never bound; tokens=" << ci.contextTokens();

    const QString newId = QStringLiteral("0a1b2c3d-1111-2222-3333-444455556666");
    reply(projDir + "/" + newId + ".jsonl", 9000);
    ASSERT_TRUE(QDir().mkpath(tmp.path() + "/.claude/sessions"));
    {
        QFile f(tmp.path() + QStringLiteral("/.claude/sessions/%1.json").arg(child));
        ASSERT_TRUE(f.open(QIODevice::WriteOnly));
        f.write("{\"sessionId\":\"" + newId.toUtf8() + "\"}");
    }
    // Poll now rather than waiting out the 2 s timer.
    ASSERT_TRUE(QMetaObject::invokeMethod(&ci, "pollClaudeProcess", Qt::DirectConnection));
    EXPECT_TRUE(QTest::qWaitFor([&]() { return ci.contextTokens() == 9000; }, 8000))
        << "the meter still reads the cleared session: tokens=" << ci.contextTokens();
}
