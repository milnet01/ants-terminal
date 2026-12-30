// ANTS-7206 — the prompt-cache countdown pill. Contract: spec.md here.

#include "../../_support/srcgrep.h"
#include "../../_support/xdg_guard.h"

#include "claudecachereport.h"
#include "claudeintegration.h"
#include "clauderequests.h"
#include "claudestatuswidgets.h"
#include "claudetabtracker.h"
#include "statusinfowindow.h"
#include "terminalwidget.h"

#include <gtest/gtest.h>

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLocale>
#include <QProgressBar>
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
const QJsonObject kTurnOver{{"type", "system"}, {"subtype", "turn_duration"}};
const QJsonObject kCompacted{{"type", "system"}, {"subtype", "compact_boundary"}};
const QJsonObject kCompactedIdle{
    {"type", "system"}, {"subtype", "informational"}, {"tag", "compacted_while_away"}};

const QJsonObject kToolResult{
    {"type", "user"}, {"message", QJsonObject{{"content", QJsonArray{QJsonObject{{"type", "tool_result"}}}}}}};

QJsonObject prompt(const QJsonValue &content) {
    return {{"type", "user"}, {"message", QJsonObject{{"content", content}}}};
}

QJsonObject withModel(QJsonObject ev, const QString &model) {
    QJsonObject message = ev.value("message").toObject();
    message.insert("model", model);
    ev.insert("message", message);
    return ev;
}

// The requests of `events`, each paired with its minute.
QList<ClaudeRequest> fold(const QList<std::pair<int, QJsonObject>> &events) {
    ClaudeRequestAccum acc;
    for (const auto &[minute, ev] : events)
        ClaudeRequestTracker::foldEvent(acc, ev, kT0 + minute * kMinute);
    return acc.requests;
}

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

// INV-10
TEST(CacheCountdown, Inv10NamesWhyARequestMissed) {
    using Miss = ClaudeCacheMiss;
    const auto missAfter = [](const QList<std::pair<int, QJsonObject>> &events) {
        const QList<ClaudeRequest> r = fold(events);
        return ClaudeRequestTracker::missAt(r, r.size() - 1);
    };
    const QJsonObject big = withModel(reply("a", {.written1h = 100'000}), "opus");
    const auto then = [](int read, const char *model = "opus") {
        return withModel(reply("b", {.read = read, .written1h = 50'000}), model);
    };
    EXPECT_EQ(missAfter({{0, big}}), Miss::None) << "nothing came before it";
    EXPECT_EQ(missAfter({{0, big}, {1, then(100'000)}}), Miss::None);
    EXPECT_EQ(missAfter({{0, big}, {1, then(50'000)}}), Miss::None) << "half is still a read";
    EXPECT_EQ(missAfter({{0, big}, {1, then(49'999)}}), Miss::PromptChanged);
    EXPECT_EQ(missAfter({{0, big}, {59, then(0)}}), Miss::PromptChanged);
    EXPECT_EQ(missAfter({{0, big}, {60, then(0)}}), Miss::Lapsed);
    EXPECT_EQ(missAfter({{0, big}, {61, then(0, "sonnet")}}), Miss::ModelChanged)
        << "each model has a cache of its own, cold or not";
    EXPECT_EQ(missAfter({{0, big}, {1, kCompacted}, {61, then(0, "sonnet")}}), Miss::Compacted);
    EXPECT_EQ(missAfter({{0, reply("a", {.written1h = 9'999})}, {61, reply("b", {.fresh = 9})}}),
              Miss::None) << "too little to miss";

    EXPECT_TRUE(claudecachereport::missNote(fold({{0, big}, {1, then(100'000)}})).isEmpty());
    EXPECT_TRUE(claudecachereport::missNote(fold({{0, big}, {60, then(0)}}))
                    .contains("the cache had gone cold"));
    EXPECT_TRUE(claudecachereport::missNote(fold({{0, big}, {1, kCompacted}, {2, then(0)}}))
                    .contains("read its summary")) << "not the whole chat";
}

// INV-11
TEST(CacheCountdown, Inv11AddsUpEachTurn) {
    const QList<ClaudeRequest> requests =
        fold({{0, reply("a", {.written1h = 40'000, .fresh = 10})},
              {1, reply("b", {.read = 40'000, .written1h = 1'000, .fresh = 5})},
              {2, kTurnOver},
              {90, reply("c", {.written1h = 60'000})}});
    const QList<ClaudeCacheTurn> turns = ClaudeRequestTracker::turns(requests);
    ASSERT_EQ(turns.size(), 2);
    EXPECT_EQ(turns.at(0).requests, 2);
    EXPECT_EQ(turns.at(0).startedMs, kT0);
    EXPECT_EQ(turns.at(0).cacheReadTokens, 40'000);
    EXPECT_EQ(turns.at(0).cacheWrittenTokens, 41'000);
    EXPECT_EQ(turns.at(0).newTokens, 15);
    EXPECT_EQ(turns.at(0).hitPercent(), 49);
    EXPECT_EQ(turns.at(0).miss, ClaudeCacheMiss::None);
    EXPECT_EQ(turns.at(1).requests, 1);
    EXPECT_EQ(turns.at(1).miss, ClaudeCacheMiss::Lapsed);

    const claudecachereport::Colours colours{.good = "#010101", .middling = "#020202", .poor = "#030303"};
    const QString table = claudecachereport::turnTable(requests, kT0, colours);
    EXPECT_LT(table.indexOf("60,000"), table.indexOf("41,000")) << "the newest turn first";
    EXPECT_TRUE(table.contains("<font color='#020202'>49%")) << table.toStdString();
    EXPECT_TRUE(table.contains("<font color='#030303'>0%")) << table.toStdString();
    EXPECT_TRUE(table.contains("the cache had gone cold")) << table.toStdString();
    EXPECT_TRUE(claudecachereport::turnTable({}, kT0, colours).isEmpty());

    QList<std::pair<int, QJsonObject>> many;
    for (int i = 0; i < 25; ++i)
        many << std::pair{i, reply(QString::number(i), {.fresh = 1})} << std::pair{i, kTurnOver};
    EXPECT_EQ(claudecachereport::turnTable(fold(many), kT0, colours).count("<tr>"), 21)
        << "a heading and the newest twenty";
}

// INV-11: an interrupted turn has no turn_duration record.
TEST(CacheCountdown, Inv11APromptStartsATurn) {
    const auto turnsWith = [](const QJsonObject &between) {
        return ClaudeRequestTracker::turns(fold({{0, reply("a", {.written1h = 9})},
                                                 {1, between},
                                                 {2, reply("b", {.read = 9})}})).size();
    };
    EXPECT_EQ(turnsWith(prompt("go on")), 2);
    EXPECT_EQ(turnsWith(prompt(QJsonArray{QJsonObject{{"type", "text"}, {"text", "go on"}}})), 2);
    EXPECT_EQ(turnsWith(kToolResult), 1);
    QJsonObject meta = prompt("added by a hook");
    meta.insert("isMeta", true);
    EXPECT_EQ(turnsWith(meta), 1);
    EXPECT_EQ(ClaudeRequestTracker::turns(fold({{0, reply("a", {.written1h = 9})}, {1, kTurnOver},
                                                {2, prompt("go on")}, {3, reply("b", {.read = 9})}}))
                  .size(), 2);
}

// A time on another day carries its date.
TEST(CacheCountdown, Inv11TimesOnAnotherDayCarryTheDate) {
    const QDateTime at = QDateTime::fromMSecsSinceEpoch(kT0);
    EXPECT_EQ(claudecachereport::clockText(kT0, kT0),
              QLocale().toString(at.time(), QLocale::ShortFormat));
    EXPECT_EQ(claudecachereport::clockText(kT0, kT0 + 24 * 60 * kMinute),
              QLocale().toString(at, QLocale::ShortFormat));
}

// INV-12
TEST(CacheCountdown, Inv12CountsCompactions) {
    const QJsonObject r = reply("a", {.read = 9});
    EXPECT_EQ(ClaudeRequestTracker::compactions(fold({{0, r}, {1, reply("b", {.read = 9})}})), 0);
    EXPECT_EQ(ClaudeRequestTracker::compactions(
                  fold({{0, r}, {1, kCompacted}, {2, reply("b", {.read = 9})}, {3, kCompacted}})), 2);
    EXPECT_EQ(ClaudeRequestTracker::compactions(fold({{0, r}, {1, kCompacted}, {2, kCompacted}})), 2)
        << "with no request between them";
    EXPECT_TRUE(claudecachereport::compactionsNote(0, true).isEmpty());
    EXPECT_TRUE(claudecachereport::compactionsNote(1, false).contains("compacted once"));
    EXPECT_TRUE(claudecachereport::compactionsNote(3, true).contains("at least 3 times"));
}

// INV-13
TEST(CacheCountdown, Inv13SaysWhenAnIdleChatMayBeCompacted) {
    const auto due = [](const QList<std::pair<int, QJsonObject>> &events) {
        return ClaudeRequestTracker::idleCompactionMs(fold(events));
    };
    const QJsonObject large = reply("a", {.read = 150'000, .written1h = 50'000});
    ASSERT_TRUE(due({{0, large}, {1, kTurnOver}}).has_value());
    EXPECT_EQ(*due({{0, large}, {1, kTurnOver}}), kT0 + 54 * kMinute);
    EXPECT_FALSE(due({{0, large}}).has_value()) << "Claude is still working";
    EXPECT_FALSE(due({{0, reply("a", {.written1h = 199'999})}, {1, kTurnOver}}).has_value());
    EXPECT_FALSE(due({{0, reply("a", {.written5m = 200'000})}, {1, kTurnOver}}).has_value());
    EXPECT_FALSE(due({{0, large}, {1, kTurnOver}, {2, kCompacted}}).has_value());

    const QList<ClaudeRequest> idle = fold({{0, large}, {1, kTurnOver}});
    using claudecachereport::idleCompactionNote;
    EXPECT_TRUE(idleCompactionNote(idle, kT0 + 44 * kMinute).contains("in about 10 min"));
    EXPECT_TRUE(idleCompactionNote(idle, kT0 + 54 * kMinute).contains("within a minute"));
    EXPECT_TRUE(idleCompactionNote(idle, kT0 + 56 * kMinute).isEmpty()) << "it did not happen";

    EXPECT_FALSE(fold({{0, large}, {54, kCompacted}}).constLast().compactedIdle);
    const ClaudeRequest done = fold({{0, large}, {54, kCompacted}, {54, kCompactedIdle}}).constLast();
    EXPECT_TRUE(done.compactedIdle);
    EXPECT_EQ(done.compactedAtMs, kT0 + 54 * kMinute);
    EXPECT_FALSE(fold({{0, large}, {54, kCompacted}, {54, kCompactedIdle}, {99, kCompacted}})
                     .constLast().compactedIdle) << "the newest was the user's own";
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

void startPane(TerminalWidget *pane, const QString &folder) {
    ASSERT_TRUE(pane->startShell(folder, "/bin/sh"));
    for (int i = 0; i < 1000 && pane->shellPid() <= 0; ++i) {
        QCoreApplication::processEvents();
        QThread::msleep(5);
    }
    ASSERT_GT(pane->shellPid(), 0);
}

}  // namespace

// INV-13
TEST(CacheCountdown, Inv13FollowsClaudeCodesSettings) {
    QTemporaryDir home;
    ASSERT_TRUE(home.isValid());
    ants_test::XdgGuard guard;
    guard.setEnv("HOME", home.path().toUtf8());
    guard.setEnv("CLAUDE_CONFIG_DIR", "");
    ASSERT_TRUE(QDir(home.path()).mkpath(".claude") && QDir(home.path()).mkpath("p/.claude"));
    const QString project = home.filePath("p");
    using claudecachereport::idleCompactionEnabled;
    EXPECT_TRUE(idleCompactionEnabled(project)) << "on unless a file turns it off";
    writeFile(home.filePath(".claude.json"), R"({"autoCompactEnabled": false})");
    EXPECT_FALSE(idleCompactionEnabled(project));
    writeFile(home.filePath(".claude.json"), "{}");
    writeFile(home.filePath(".claude/settings.json"), R"({"idleCompaction": false})");
    EXPECT_FALSE(idleCompactionEnabled(project));
    writeFile(home.filePath("p/.claude/settings.local.json"), R"({"idleCompaction": true})");
    EXPECT_TRUE(idleCompactionEnabled(project)) << "the project's own file wins";
    EXPECT_FALSE(idleCompactionEnabled(QString()));
}

// INV-7, INV-9
TEST(CacheCountdown, Inv7ShownForTheFocusedClaude) {
    QTemporaryDir home;
    ASSERT_TRUE(home.isValid());
    ants_test::XdgGuard guard;
    guard.setEnv("HOME", home.path().toUtf8());
    guard.setEnv("XDG_CONFIG_HOME", home.filePath("config").toUtf8());
    TerminalWidget plain, claude, other, away;
    for (TerminalWidget *t : {&plain, &claude, &other, &away}) startPane(t, home.path());
    if (HasFatalFailure()) return;
    // 52 and a half minutes left, so the test has 30 s to read "52".
    QJsonObject turnOver = kTurnOver;
    turnOver.insert("durationMs", 5000);
    writeFile(home.filePath("s.jsonl"),
              startedAgo(reply("a", {.read = 81, .written1h = 19}), 7 * kMinute + kMinute / 2)
                  + startedAgo(turnOver, 7 * kMinute));
    // Three seconds left: this one goes cold while the test watches.
    writeFile(home.filePath("o.jsonl"),
              startedAgo(reply("b", {.written1h = 19}), 60 * kMinute - 3000));

    // INV-12, INV-13: compacted twice, the second time by Claude Code itself.
    writeFile(home.filePath("w.jsonl"),
              startedAgo(reply("c", {.written1h = 19}), 90 * kMinute)
                  + startedAgo(kCompacted, 80 * kMinute)
                  + startedAgo(reply("d", {.written1h = 19}), 70 * kMinute)
                  + startedAgo(kCompacted, 16 * kMinute) + startedAgo(kCompactedIdle, 16 * kMinute));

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
    tracker.forceRefreshForTest(away.shellPid(), home.filePath("w.jsonl"));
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
    EXPECT_TRUE(chip->property(statusinfo::kDetailProperty).toString().contains("81%"))
        << "a click on the pill shows the turns (INV-11)";
    const auto *gauge = bar.findChild<QProgressBar *>();
    ASSERT_NE(gauge, nullptr);
    EXPECT_EQ(gauge->format(), "Context %p%");
    const auto *lastReply = bar.findChild<QLabel *>("claudeReplyChip");   // claude_reply_summary INV-6
    ASSERT_NE(lastReply, nullptr);
    EXPECT_FALSE(lastReply->isHidden());
    EXPECT_EQ(lastReply->text(), "5s");
    pane = &away;
    tick();
    EXPECT_TRUE(lastReply->isHidden()) << "no turn of this chat has ended";
    EXPECT_FALSE(chip->isHidden());
    EXPECT_EQ(chip->text(), "Compacted");
    EXPECT_TRUE(chip->toolTip().contains("by itself")) << chip->toolTip().toStdString();
    EXPECT_EQ(gauge->format(), QStringLiteral("Context %p% · 2×"));
    pane = &other;
    tick();
    EXPECT_EQ(chip->text(), "Cache <1 min") << "each Claude pane shows its own";
    // No tick from here on: MainWindow stops its timer in an inactive window.
    for (int i = 0; i < 1000 && chip->text() != "Cache cold"; ++i) {
        QCoreApplication::processEvents();
        QThread::msleep(10);
    }
    EXPECT_EQ(chip->text(), "Cache cold") << "the pill must follow the clock by itself";
    pane = &claude;
    tick();
    EXPECT_FALSE(lastReply->isHidden());
    pane = &plain;
    tick();
    EXPECT_TRUE(chip->isHidden()) << "the other pane's countdown stayed";
    EXPECT_TRUE(chip->toolTip().isEmpty()) << "closes a window open on the other pane's figures";
    EXPECT_TRUE(chip->property(statusinfo::kDetailProperty).toString().isEmpty());
    EXPECT_TRUE(lastReply->isHidden());
}

// claude_compact_button INV-6
TEST(CacheCountdown, Ants7207ABigColdChatSaysWhatToDo) {
    QTemporaryDir home;
    ASSERT_TRUE(home.isValid());
    ants_test::XdgGuard env;
    env.setEnv("HOME", home.path().toUtf8());
    env.setEnv("XDG_CONFIG_HOME", home.path().toUtf8());
    env.unsetEnv("CLAUDE_CONFIG_DIR");
    TerminalWidget big, small, warm;
    for (TerminalWidget *t : {&big, &small, &warm}) startPane(t, home.path());
    if (HasFatalFailure()) return;
    writeFile(home.filePath("big.jsonl"), startedAgo(reply("a", {.written1h = 120000}), 70 * kMinute));
    writeFile(home.filePath("small.jsonl"), startedAgo(reply("a", {.written1h = 90000}), 70 * kMinute));
    writeFile(home.filePath("warm.jsonl"),
              startedAgo(reply("a", {.written1h = 120000}), 7 * kMinute + kMinute / 2));

    ClaudeIntegration integration;
    ClaudeTabTracker tracker;
    QStatusBar bar;
    ClaudeStatusBarController controller(&bar, nullptr);
    controller.attach(&integration, &tracker, nullptr, nullptr);
    TerminalWidget *pane = &big;
    controller.setFocusedTerminalProvider([&] { return pane; });
    controller.applyTheme("Dark");
    tracker.forceRefreshForTest(big.shellPid(), home.filePath("big.jsonl"));
    tracker.forceRefreshForTest(small.shellPid(), home.filePath("small.jsonl"));
    tracker.forceRefreshForTest(warm.shellPid(), home.filePath("warm.jsonl"));
    const auto *chip = bar.findChild<QLabel *>("claudeCacheChip");
    ASSERT_NE(chip, nullptr);
    // Without a tick: MainWindow's stops while the window is in the background.
    EXPECT_EQ(chip->text(), QStringLiteral("Cold · 120K"));
    const auto textIn = [&](TerminalWidget *shown) {
        pane = shown;
        controller.followFocusedPane();
        controller.refreshCacheChip();
        return chip->text();
    };
    EXPECT_EQ(textIn(&big), QStringLiteral("Cold · 120K"));
    EXPECT_TRUE(chip->toolTip().contains("/clear")) << chip->toolTip().toStdString();
    EXPECT_EQ(textIn(&small), "Cache cold");
    EXPECT_FALSE(chip->toolTip().contains("/clear"));
    EXPECT_EQ(textIn(&warm), "Cache 52 min");
    EXPECT_FALSE(chip->toolTip().contains("/clear"));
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
