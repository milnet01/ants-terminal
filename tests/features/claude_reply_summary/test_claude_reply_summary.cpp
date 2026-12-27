// Feature-conformance test for the last-reply summary — see spec.md.

#include "claudereply.h"

#include <gtest/gtest.h>

#include <QJsonArray>
#include <QJsonObject>

namespace {

constexpr qint64 kT0 = 1'767'000'000'000;

// One part of a reply, with a million output tokens, so its cost is the
// model's price per million.
QJsonObject reply(const QString &id, const QString &model = "claude-opus-5-5") {
    return {{"type", "assistant"},
            {"message", QJsonObject{{"id", id}, {"model", model},
                                    {"usage", QJsonObject{{"cache_read_input_tokens", 1},
                                                          {"output_tokens", 1'000'000}}}}}};
}

QJsonObject result(bool failed, const QJsonObject &toolUseResult = {}) {
    return {{"type", "user"},
            {"message", QJsonObject{{"content", QJsonArray{QJsonObject{
                                         {"type", "tool_result"}, {"is_error", failed}}}}}},
            {"toolUseResult", toolUseResult}};
}

QJsonObject edited(const QString &path) {
    return result(false, {{"filePath", path}, {"structuredPatch", QJsonArray{}}});
}

QJsonObject turnOver(qint64 tookMs) {
    return {{"type", "system"}, {"subtype", "turn_duration"}, {"durationMs", tookMs}};
}

std::optional<ClaudeReply> newest(const QList<QJsonObject> &events) {
    ClaudeRequestAccum acc;
    qint64 at = kT0;
    for (const QJsonObject &ev : events) ClaudeRequestTracker::foldEvent(acc, ev, at += 1000);
    return ClaudeReply::newest(acc.requests);
}

}  // namespace

// INV-1, INV-2
TEST(ClaudeReplySummary, Inv1AddsUpTheNewestFinishedTurn) {
    const QList<QJsonObject> finished{
        reply("a"), edited("/p/old.cpp"), turnOver(9000),
        reply("b"), edited("/p/a.cpp"), result(true),
        reply("c"), edited("/p/a.cpp"), edited("/p/b.cpp"),
        result(false, {{"filePath", "/p/read.cpp"}}), turnOver(134'000)};
    EXPECT_FALSE(newest({reply("a"), edited("/p/a.cpp")}).has_value()) << "still working";

    for (const QList<QJsonObject> &events : {finished, finished + QList<QJsonObject>{reply("d"), result(true)}}) {
        const std::optional<ClaudeReply> r = newest(events);
        ASSERT_TRUE(r.has_value());
        EXPECT_EQ(r->tookMs, 134'000);
        EXPECT_EQ(r->endedMs, kT0 + 11'000);
        EXPECT_EQ(r->editedFiles, (QStringList{"/p/a.cpp", "/p/b.cpp"}));
        EXPECT_EQ(r->failedCalls, 1);
        ASSERT_TRUE(r->costUsd.has_value());
        EXPECT_NEAR(*r->costUsd, 40.0, 0.01) << "two requests";
    }
}

// INV-1: a prompt inside the time taken does not cut the reply short; an
// interrupted turn before it stays out.
TEST(ClaudeReplySummary, Inv1CoversTheTimeTaken) {
    const QJsonObject prompt{{"type", "user"}, {"message", QJsonObject{{"content", "go on"}}}};
    const auto r = newest({reply("x"), edited("/p/interrupted.cpp"), prompt,
                           reply("a"), edited("/p/a.cpp"), prompt,
                           reply("b"), edited("/p/b.cpp"), turnOver(6000)});
    ASSERT_TRUE(r.has_value());
    EXPECT_EQ(r->editedFiles, (QStringList{"/p/a.cpp", "/p/b.cpp"}));
}

// INV-1: a turn that failed before its first request leaves the last reply alone.
TEST(ClaudeReplySummary, Inv1ATurnWithNoRequestChangesNothing) {
    const QJsonObject prompt{{"type", "user"}, {"message", QJsonObject{{"content", "go on"}}}};
    const auto r = newest({reply("a"), turnOver(134'000), prompt, turnOver(500)});
    ASSERT_TRUE(r.has_value());
    EXPECT_EQ(r->tookMs, 134'000);
    EXPECT_FALSE(newest({reply("a"), prompt, turnOver(500)}).has_value()) << "it was interrupted";
}

// INV-2: Claude Code can run a tool before the reply that asked for it is complete.
TEST(ClaudeReplySummary, Inv2ResultsBetweenPartsOfOneReplyCount) {
    const auto r = newest({reply("a"), edited("/p/a.cpp"), result(true), reply("a"), turnOver(1000)});
    ASSERT_TRUE(r.has_value());
    EXPECT_EQ(r->editedFiles.size(), 1);
    EXPECT_EQ(r->failedCalls, 1);
    EXPECT_NEAR(r->costUsd.value_or(0), 20.0, 0.01) << "one request, not two";
}

// INV-3
TEST(ClaudeReplySummary, Inv3CostNeedsAPriceForEveryRequest) {
    const auto r = newest({reply("a"), reply("b", "no-such-model"), reply("c"), turnOver(1000)});
    ASSERT_TRUE(r.has_value());
    EXPECT_FALSE(r->costUsd.has_value());
    EXPECT_FALSE(r->face().contains('$'));
    EXPECT_TRUE(r->tooltip({}, kT0).contains("cost: unknown"));
}

// INV-4
TEST(ClaudeReplySummary, Inv4LeavesOutWhatIsZero) {
    EXPECT_EQ((ClaudeReply{.tookMs = 134'999, .editedFiles = {"a", "b", "c"}, .failedCalls = 1,
                           .costUsd = 0.421}.face()),
              QStringLiteral("2m 14s · 3 files · 1 error · $0.42"));
    EXPECT_EQ((ClaudeReply{.tookMs = 59'999, .editedFiles = {"a"}, .costUsd = 0.004}.face()),
              QStringLiteral("59s · 1 file · <$0.01"));
    EXPECT_EQ((ClaudeReply{.tookMs = 12'817'616, .failedCalls = 2}.face()),
              QStringLiteral("3h 33m · 2 errors"));
    EXPECT_TRUE((ClaudeReply{.costUsd = 0.0}.face().isEmpty()));
}

// INV-5
TEST(ClaudeReplySummary, Inv5NamesTheFiles) {
    const ClaudeReply r{.endedMs = kT0, .tookMs = 1000,
                        .editedFiles = {"/home/p/src/a.cpp", "/home/pq/b.cpp"}};
    const QString tip = r.tooltip("/home/p", kT0);
    EXPECT_TRUE(tip.contains("Files it edited: 2\nsrc/a.cpp\n/home/pq/b.cpp")) << tip.toStdString();
    EXPECT_TRUE(r.tooltip({}, kT0).contains("/home/p/src/a.cpp"));
    EXPECT_TRUE((ClaudeReply{.endedMs = kT0}.tooltip({}, kT0).contains("no files")));

    const auto fresh = newest({reply("a"), turnOver(1000), reply("b"), turnOver(1000)});
    const auto oldest = newest({reply("a"), turnOver(1000)});
    ASSERT_TRUE(fresh && oldest);
    EXPECT_FALSE(fresh->tooltip({}, kT0, true).contains("may be missing"));
    EXPECT_FALSE(oldest->tooltip({}, kT0, false).contains("may be missing"));
    EXPECT_TRUE(oldest->tooltip({}, kT0, true).contains("may be missing"));

    ClaudeReply many{.endedMs = kT0};
    for (int i = 1; i <= 23; ++i) many.editedFiles << QStringLiteral("/f%1.").arg(i);
    const QString manyTip = many.tooltip({}, kT0);
    EXPECT_TRUE(manyTip.contains("/f20.") && !manyTip.contains("/f21."));
    EXPECT_TRUE(manyTip.contains("and 3 more"));
}
