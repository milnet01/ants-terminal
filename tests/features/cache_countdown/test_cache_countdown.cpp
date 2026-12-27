// ANTS-7206 — the prompt-cache countdown pill. Contract: spec.md here.

#include "../../_support/srcgrep.h"
#include "../../_support/xdg_guard.h"

#include "claudeintegration.h"
#include "clauderequests.h"
#include "claudestatuswidgets.h"
#include "claudetabtracker.h"
#include "terminalwidget.h"

#include <gtest/gtest.h>

#include <QCoreApplication>
#include <QDateTime>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLocale>
#include <QStatusBar>
#include <QTemporaryDir>
#include <QThread>

#include <string>

namespace {

constexpr qint64 kMinute = 60 * 1000;
constexpr qint64 kT0 = 1'798'309'446'000;   // any fixed moment

struct Usage {
    int read = 0;
    int written1h = 0;
    int written5m = 0;
    int fresh = 0;
};

QJsonObject reply(const QString &id, const Usage &u, const QString &requested = {}) {
    QJsonObject ev{
        {"type", "assistant"},
        {"message", QJsonObject{
            {"id", id},
            {"stop_reason", "end_turn"},
            {"usage", QJsonObject{
                {"input_tokens", u.fresh},
                {"cache_read_input_tokens", u.read},
                {"cache_creation_input_tokens", u.written1h + u.written5m},
                {"cache_creation", QJsonObject{
                    {"ephemeral_1h_input_tokens", u.written1h},
                    {"ephemeral_5m_input_tokens", u.written5m}}}}}}}};
    if (!requested.isEmpty()) ev.insert("promptCacheRequested", requested);
    return ev;
}

const QJsonObject kSent{{"type", "api-request"}};

ClaudeRequest endingAt(qint64 endsMs) {
    ClaudeRequest r;
    r.cacheLifetimeMs = 60 * kMinute;
    r.startedMs = endsMs - r.cacheLifetimeMs;
    r.cacheReadTokens = 124937;
    r.cacheWrittenTokens = 29195;
    r.newTokens = 4;
    return r;
}

}  // namespace

// INV-1
TEST(CacheCountdown, Inv1OneRequestPerReply) {
    ClaudeRequestAccum acc;
    const Usage u{.read = 100, .written1h = 20, .fresh = 3};
    ClaudeRequestTracker::foldEvent(acc, reply("a", u), kT0);
    ClaudeRequestTracker::foldEvent(acc, reply("a", u), kT0 + 5000);
    ASSERT_EQ(acc.requests.size(), 1) << "one reply, written as two records";
    EXPECT_EQ(acc.requests.constLast().startedMs, kT0);

    ClaudeRequestTracker::foldEvent(acc, reply("made-by-claude-code", {}), kT0 + 6000);
    EXPECT_EQ(acc.requests.size(), 1) << "a record with no usage is no request";

    ClaudeRequestTracker::foldEvent(acc, reply("b", u), kT0 + 7000);
    ASSERT_EQ(acc.requests.size(), 2);
    EXPECT_EQ(acc.requests.constLast().cacheReadTokens, 100);
    EXPECT_EQ(acc.requests.constLast().cacheWrittenTokens, 20);
    EXPECT_EQ(acc.requests.constLast().newTokens, 3);
}

// INV-2
TEST(CacheCountdown, Inv2StartsWhenItWasSent) {
    ClaudeRequestAccum acc;
    const Usage u{.read = 100};
    ClaudeRequestTracker::foldEvent(acc, kSent, kT0);
    ClaudeRequestTracker::foldEvent(acc, reply("a", u), kT0 + 9000);
    ASSERT_EQ(acc.requests.size(), 1);
    EXPECT_EQ(acc.requests.constLast().startedMs, kT0);

    ClaudeRequestTracker::foldEvent(acc, reply("b", u), kT0 + 20000);
    EXPECT_EQ(acc.requests.constLast().startedMs, kT0 + 20000)
        << "an api-request record counts for one reply only";

    ClaudeRequestTracker::foldEvent(acc, kSent, kT0 + 40000);
    ClaudeRequestTracker::foldEvent(acc, reply("c", u), kT0 + 30000);
    EXPECT_EQ(acc.requests.constLast().startedMs, kT0 + 30000)
        << "a request cannot start after its own reply";
}

// INV-3
TEST(CacheCountdown, Inv3LifetimeFollowsTheWrites) {
    const auto lifetimes = [](const QList<QJsonObject> &events) {
        ClaudeRequestAccum acc;
        for (const QJsonObject &ev : events) ClaudeRequestTracker::foldEvent(acc, ev, kT0);
        QList<qint64> minutes;
        for (const ClaudeRequest &r : std::as_const(acc.requests))
            minutes << r.cacheLifetimeMs / kMinute;
        return minutes;
    };
    EXPECT_EQ(lifetimes({reply("a", {.written1h = 9}), reply("b", {.read = 9}),
                         reply("c", {.written5m = 9}), reply("d", {.read = 9}),
                         reply("e", {.written1h = 9, .written5m = 1})}),
              (QList<qint64>{60, 60, 5, 5, 5}));
    EXPECT_EQ(lifetimes({reply("a", {.read = 9}, "1h")}), QList<qint64>{60});
    EXPECT_EQ(lifetimes({reply("a", {.read = 9}), reply("b", {.read = 9}, "1h")}),
              (QList<qint64>{5, 60})) << "only a write's lifetime carries forward";
}

// INV-4
TEST(CacheCountdown, Inv4CountsFromTheNewestCachedRequest) {
    ClaudeRequestAccum acc;
    EXPECT_FALSE(ClaudeRequestTracker::newestCached(acc.requests).has_value());
    ClaudeRequestTracker::foldEvent(acc, reply("a", {.written1h = 9}), kT0);
    ClaudeRequestTracker::foldEvent(acc, reply("b", {.read = 9}), kT0 + 1000);
    ClaudeRequestTracker::foldEvent(acc, reply("c", {.fresh = 9}), kT0 + 2000);
    ASSERT_EQ(acc.requests.size(), 3);
    const auto newest = ClaudeRequestTracker::newestCached(acc.requests);
    ASSERT_TRUE(newest.has_value());
    EXPECT_EQ(newest->id, "b") << "a read restarts the time; an uncached request does not";

    ClaudeRequestTracker::foldEvent(
        acc, {{"type", "system"}, {"subtype", "compact_boundary"}}, kT0 + 3000);
    EXPECT_FALSE(ClaudeRequestTracker::newestCached(acc.requests).has_value())
        << "the cache holds the chat as it was before the compaction";
    ClaudeRequestTracker::foldEvent(acc, reply("d", {.written1h = 9}), kT0 + 4000);
    ASSERT_TRUE(ClaudeRequestTracker::newestCached(acc.requests).has_value());
    EXPECT_EQ(ClaudeRequestTracker::newestCached(acc.requests)->id, "d");
}

// INV-5
TEST(CacheCountdown, Inv5TextAtTheEdges) {
    const ClaudeRequest r = endingAt(kT0);
    EXPECT_EQ(cacheCountdownText(r, kT0 - 52 * kMinute - 1), "Cache 52 min");
    EXPECT_EQ(cacheCountdownText(r, kT0 - kMinute), "Cache 1 min");
    EXPECT_EQ(cacheCountdownText(r, kT0 - kMinute + 1), "Cache <1 min");
    EXPECT_EQ(cacheCountdownText(r, kT0 - 1), "Cache <1 min");
    EXPECT_EQ(cacheCountdownText(r, kT0), "Cache cold");
}

// INV-6
TEST(CacheCountdown, Inv6TooltipNamesTheSplit) {
    const ClaudeRequest r = endingAt(kT0);
    const QString ends = QLocale().toString(
        QDateTime::fromMSecsSinceEpoch(kT0).time(), QLocale::ShortFormat);
    const QString warm = cacheCountdownTooltip(r, kT0 - 1);
    EXPECT_TRUE(warm.contains("stays warm until " + ends)) << warm.toStdString();
    for (const char *part : {"81%", "Read from the cache: 124,937 tokens",
                             "Written to the cache: 29,195 tokens", "Not cached: 4 tokens"})
        EXPECT_TRUE(warm.contains(part)) << part << " in " << warm.toStdString();
    const QString cold = cacheCountdownTooltip(r, kT0);
    EXPECT_TRUE(cold.contains("went cold at " + ends)) << cold.toStdString();
    const QString nextDay = cacheCountdownTooltip(r, kT0 + 24 * 60 * kMinute);
    EXPECT_TRUE(nextDay.contains("went cold at " + QLocale().toString(
        QDateTime::fromMSecsSinceEpoch(kT0), QLocale::ShortFormat)))
        << "another day's time needs its date: " << nextDay.toStdString();
    EXPECT_EQ(ClaudeRequest{}.hitPercent(), 0);
}

namespace {

// One transcript line, its request started `agoMs` before now.
QByteArray startedAgo(QJsonObject ev, qint64 agoMs) {
    ev.insert("timestamp",
              QDateTime::currentDateTimeUtc().addMSecs(-agoMs).toString(Qt::ISODateWithMs));
    return QJsonDocument(ev).toJson(QJsonDocument::Compact) + "\n";
}

void writeFile(const QString &path, const QByteArray &bytes) {
    QFile f(path);
    ASSERT_TRUE(f.open(QIODevice::WriteOnly));
    f.write(bytes);
}

}  // namespace

// INV-7, INV-9
TEST(CacheCountdown, Inv7ShownForTheFocusedClaude) {
    QTemporaryDir home;
    ASSERT_TRUE(home.isValid());
    ants_test::XdgGuard guard;
    guard.setEnv("HOME", home.path().toUtf8());
    guard.setEnv("XDG_CONFIG_HOME", home.filePath("config").toUtf8());
    TerminalWidget plain, claude, other;
    for (TerminalWidget *t : {&plain, &claude, &other}) {
        ASSERT_TRUE(t->startShell(home.path(), "/bin/sh"));
        for (int i = 0; i < 1000 && t->shellPid() <= 0; ++i) {
            QCoreApplication::processEvents();
            QThread::msleep(5);
        }
        ASSERT_GT(t->shellPid(), 0);
    }
    // 52 and a half minutes left, so the test has 30 s to read "52".
    writeFile(home.filePath("s.jsonl"),
              startedAgo(reply("a", {.read = 81, .written1h = 19}), 7 * kMinute + kMinute / 2));
    // Three seconds left: this one goes cold while the test watches.
    writeFile(home.filePath("o.jsonl"),
              startedAgo(reply("b", {.written1h = 19}), 60 * kMinute - 3000));

    ClaudeIntegration integration;
    ClaudeTabTracker tracker;
    QStatusBar bar;
    ClaudeStatusBarController controller(&bar, nullptr);
    controller.attach(&integration, &tracker, nullptr, nullptr);
    TerminalWidget *pane = &plain;
    controller.setFocusedTerminalProvider([&] { return pane; });
    controller.applyTheme("Dark");
    tracker.forceRefreshForTest(claude.shellPid(), home.filePath("s.jsonl"));
    tracker.forceRefreshForTest(other.shellPid(), home.filePath("o.jsonl"));
    const auto *chip = bar.findChild<QLabel *>("claudeCacheChip");
    ASSERT_NE(chip, nullptr);
    const auto tick = [&] {   // the order MainWindow connects them in (INV-8)
        controller.followFocusedPane();
        controller.refreshCacheChip();
    };
    tick();
    EXPECT_TRUE(chip->isHidden()) << "no Claude in this pane";
    pane = &claude;
    tick();
    EXPECT_FALSE(chip->isHidden());
    EXPECT_EQ(chip->text(), "Cache 52 min");
    EXPECT_TRUE(chip->toolTip().contains("81%")) << chip->toolTip().toStdString();
    pane = &other;
    tick();
    EXPECT_EQ(chip->text(), "Cache <1 min") << "each Claude pane shows its own";
    // No tick from here on: MainWindow stops its timer in an inactive window.
    for (int i = 0; i < 1000 && chip->text() != "Cache cold"; ++i) {
        QCoreApplication::processEvents();
        QThread::msleep(10);
    }
    EXPECT_EQ(chip->text(), "Cache cold") << "the pill must follow the clock by itself";
    pane = &plain;
    tick();
    EXPECT_TRUE(chip->isHidden()) << "the other pane's countdown stayed";
}

// INV-8
TEST(CacheCountdown, Inv8RefreshedOnTickAndTabSwitch) {
    const std::string mw = ants_test::slurpMainWindow();
    const auto onTick = [&mw](const std::string &slot) {
        return mw.find("connect(m_statusTimer, &QTimer::timeout,\n"
                       "            m_claudeStatusBarController,\n"
                       "            &ClaudeStatusBarController::" + slot + ")");
    };
    ASSERT_NE(onTick("followFocusedPane"), std::string::npos);
    ASSERT_NE(onTick("refreshCacheChip"), std::string::npos);
    EXPECT_LT(onTick("followFocusedPane"), onTick("refreshCacheChip"))
        << "the countdown needs to know first whether the pane runs Claude";
    const std::string body = ants_test::stripComments(ants_test::slurpFunctionBody(
        mw, "void MainWindow::refreshStatusBarForActiveTab("));
    const std::string call = "refreshCacheChip();";
    const auto first = body.find(call);
    ASSERT_NE(first, std::string::npos);
    EXPECT_NE(body.find(call, first + 1), std::string::npos)
        << "both the no-terminal branch and the tab switch must refresh it";
}
