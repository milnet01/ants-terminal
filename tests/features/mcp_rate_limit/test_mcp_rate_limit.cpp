// ANTS-1356 — feature-conformance test for per-tool MCP rate-limit.
// Pure-function tests against ClaudeIntegration::rateLimitCheck with
// synthetic nowMs + source-greps against claudeintegration.cpp for
// dispatcher-wiring invariants.

#include "../../_support/srcgrep.h"

#include "claudeintegration.h"

#include <gtest/gtest.h>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QString>
#include <QStringLiteral>
#include <QTemporaryDir>

namespace {

const QString kCwdA = QStringLiteral("/proj/a");
const QString kCwdB = QStringLiteral("/proj/b");

class RateLimitTestFixture : public ::testing::Test {
protected:
    void TearDown() override {
        // Defensive: a test that leaves the override active would
        // poison its neighbours. Always reset.
        ClaudeIntegration::resetRateLimitCapsForTest();
    }
};

}  // namespace

// INV-1 — under-cap accepts.
TEST_F(RateLimitTestFixture, Inv1UnderCapAccepts) {
    ClaudeIntegration ci;
    EXPECT_EQ(ci.rateLimitCheck(QStringLiteral("roadmap_query"),
                                kCwdA, /*nowMs=*/1000), 0);
    EXPECT_EQ(ci.rateLimitBucketDepthForTest(
        QStringLiteral("roadmap_query"), kCwdA), 1);
}

// INV-2 — at-cap refuses with positive retry_after_ms.
TEST_F(RateLimitTestFixture, Inv2AtCapRefuses) {
    ClaudeIntegration ci;
    // Drive the Expensive tier (10/min) for a tight loop.
    const QString tool = QStringLiteral("audit_run");
    for (int i = 0; i < 10; ++i) {
        ASSERT_EQ(ci.rateLimitCheck(tool, kCwdA, /*nowMs=*/1000 + i), 0)
            << "call " << i << " of 10 should accept";
    }
    // 11th call at nowMs=1010 should refuse with retry_after_ms =
    // (1000 + 60000) - 1010 = 59990.
    const qint64 retry = ci.rateLimitCheck(tool, kCwdA, /*nowMs=*/1010);
    EXPECT_GT(retry, 0);
    EXPECT_EQ(retry, qint64{59990});
}

// INV-3 — post-window allowed again.
TEST_F(RateLimitTestFixture, Inv3PostWindowAccepts) {
    ClaudeIntegration ci;
    const QString tool = QStringLiteral("audit_run");
    for (int i = 0; i < 10; ++i) {
        ASSERT_EQ(ci.rateLimitCheck(tool, kCwdA, /*nowMs=*/1000 + i), 0);
    }
    // Refused at nowMs=1010.
    EXPECT_GT(ci.rateLimitCheck(tool, kCwdA, /*nowMs=*/1010), 0);
    // Jump past the window — at nowMs=61'010 the prune threshold is
    // 1010, which drops every entry (ts < 1010 for all 10). The
    // bucket empties; INV-6 reset path fires; fresh entry inserted.
    EXPECT_EQ(ci.rateLimitCheck(tool, kCwdA, /*nowMs=*/61'010), 0);
    EXPECT_EQ(ci.rateLimitBucketDepthForTest(tool, kCwdA), 1);
}

// INV-4 — ControlPlane never refuses + map not grown.
TEST_F(RateLimitTestFixture, Inv4ControlPlaneUncapped) {
    ClaudeIntegration ci;
    const QString tool = QStringLiteral("get_session_info");
    for (int i = 0; i < 200; ++i) {
        EXPECT_EQ(ci.rateLimitCheck(tool, kCwdA, /*nowMs=*/1000 + i), 0)
            << "ControlPlane call " << i << " should never refuse";
    }
    EXPECT_EQ(ci.rateLimitBucketCountForTest(), 0)
        << "ControlPlane tools must not populate m_rateLimitBuckets";
}

// INV-5 — cache-hit gate. Source-grep proves rateLimitCheck runs
// before the cache lookup; behavioural side: a tools/call answered from
// the cache still spends quota.
TEST_F(RateLimitTestFixture, Inv5CacheHitsConsume) {
    const std::string cc = ants_test::slurpClaudeIntegration();
    ASSERT_FALSE(cc.empty());

    // ANTS-3681 / ANTS-6223 — the whole tools/call handler, brace-matched,
    // rather than a byte window.
    const std::string region = ants_test::slurpFunctionBody(
        cc, "void ClaudeIntegration::mcpToolsCall(");
    ASSERT_FALSE(region.empty());

    const auto rateLimitPos = region.find("rateLimitCheck(toolName");
    const auto cachePos     = region.find("isIdempotentReadTool(toolName)");
    ASSERT_NE(rateLimitPos, std::string::npos);
    ASSERT_NE(cachePos, std::string::npos);
    EXPECT_LT(rateLimitPos, cachePos)
        << "INV-5: rateLimitCheck must run before the cache lookup; "
           "found rateLimitCheck at " << rateLimitPos
        << " and isIdempotentReadTool at " << cachePos;

    ClaudeIntegration::setRateLimitCapsForTest(/*cheap=*/3,
                                               /*expensive=*/2);
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QByteArray request = QJsonDocument(QJsonObject{
        {"jsonrpc", "2.0"}, {"id", 1}, {"method", "tools/call"},
        {"params", QJsonObject{
             {"name", "last_audit_summary"},
             {"arguments", QJsonObject{{"caller_cwd", tmp.path()}}}}}})
        .toJson(QJsonDocument::Compact);
    // The cache entry is short-lived, so a slow run is tried again: the
    // fourth reply only proves something when the first three hit it.
    bool cached = false;
    QByteArray fourth;
    for (int attempt = 0; attempt < 50 && !cached; ++attempt) {
        ClaudeIntegration ci;
        int ran = 0;
        ci.registerToolProvider(
            QStringLiteral("last_audit_summary"),
            ClaudeIntegration::CallerCwdContract::Required,
            ClaudeIntegration::ToolHandler([&ran](const QJsonObject &) {
                ++ran;
                return QStringLiteral("{\"ok\":true}");
            }));
        const auto call = [&] {
            QByteArray line;
            McpReplyChannel out([&line](const QByteArray &l) { line = l; }, [] {},
                                [] { return true; });
            ci.handleMcpLine(request, &out);
            return line;
        };
        for (int i = 0; i < 3; ++i) call();
        fourth = call();
        cached = ran == 1;
    }
    ASSERT_TRUE(cached) << "INV-5 precondition: the calls never hit the cache";
    EXPECT_TRUE(fourth.contains("rate_limited"))
        << "INV-5: a cache hit did not spend quota: " << fourth.toStdString();
}

// INV-6 — empty buckets auto-pruned.
TEST_F(RateLimitTestFixture, Inv6EmptyBucketsAutoPruned) {
    ClaudeIntegration ci;
    const QString tool = QStringLiteral("roadmap_query");
    EXPECT_EQ(ci.rateLimitBucketCountForTest(), 0);
    EXPECT_EQ(ci.rateLimitCheck(tool, kCwdA, /*nowMs=*/1000), 0);
    EXPECT_EQ(ci.rateLimitBucketCountForTest(), 1);
    // Jump past the window — next check prunes the bucket; the
    // incoming call still pushes a fresh entry, so the count is 1
    // (not 0). To observe true count=0, we'd need to call check on
    // a DIFFERENT key after the original expired. Probe that path:
    EXPECT_EQ(ci.rateLimitCheck(QStringLiteral("tab_list"),
                                kCwdA, /*nowMs=*/61'001), 0);
    // tab_list bucket exists. roadmap_query is stale but only
    // pruned on access — count remains 2 until accessed.
    EXPECT_GE(ci.rateLimitBucketCountForTest(), 1);
    // Access roadmap_query again past the window — its bucket is
    // pruned (entire queue) then refilled with one fresh entry.
    EXPECT_EQ(ci.rateLimitCheck(tool, kCwdA, /*nowMs=*/61'500), 0);
    EXPECT_EQ(ci.rateLimitBucketDepthForTest(tool, kCwdA), 1)
        << "INV-6: stale entries pruned; only the fresh one remains";
}

// INV-7 — map cap LRU eviction.
TEST_F(RateLimitTestFixture, Inv7MapCapEviction) {
    ClaudeIntegration ci;
    // Fill the map to kRateLimitMapCap = 256 with distinct cwds.
    for (int i = 0; i < 256; ++i) {
        const QString cwd = QStringLiteral("/proj/%1").arg(i);
        ASSERT_EQ(ci.rateLimitCheck(QStringLiteral("roadmap_query"),
                                    cwd, /*nowMs=*/1000 + i), 0);
    }
    EXPECT_EQ(ci.rateLimitBucketCountForTest(), 256);

    // 257th distinct key — must evict one.
    ASSERT_EQ(ci.rateLimitCheck(QStringLiteral("roadmap_query"),
                                QStringLiteral("/proj/overflow"),
                                /*nowMs=*/2000), 0);
    EXPECT_EQ(ci.rateLimitBucketCountForTest(), 256)
        << "INV-7: map size must not exceed kRateLimitMapCap";
    // The oldest most-recent-timestamp was for /proj/0 at nowMs=1000.
    // It should have been evicted.
    EXPECT_EQ(ci.rateLimitBucketDepthForTest(
        QStringLiteral("roadmap_query"),
        QStringLiteral("/proj/0")), 0)
        << "INV-7: /proj/0 (oldest most-recent) must be the eviction";
}

// INV-8 — per-(tool, cwd) isolation.
TEST_F(RateLimitTestFixture, Inv8PerToolCwdIsolation) {
    ClaudeIntegration::setRateLimitCapsForTest(/*cheap=*/60,
                                               /*expensive=*/2);
    ClaudeIntegration ci;
    const QString tool = QStringLiteral("audit_run");
    EXPECT_EQ(ci.rateLimitCheck(tool, kCwdA, /*nowMs=*/1000), 0);
    EXPECT_EQ(ci.rateLimitCheck(tool, kCwdA, /*nowMs=*/1001), 0);
    EXPECT_GT(ci.rateLimitCheck(tool, kCwdA, /*nowMs=*/1002), 0)
        << "/proj/a bucket at cap";
    EXPECT_EQ(ci.rateLimitCheck(tool, kCwdB, /*nowMs=*/1002), 0)
        << "/proj/b bucket is independent";
    EXPECT_EQ(ci.rateLimitCheck(tool, kCwdB, /*nowMs=*/1003), 0);
    EXPECT_GT(ci.rateLimitCheck(tool, kCwdB, /*nowMs=*/1004), 0);
}

// INV-9 — caller-cwd-less buckets share.
TEST_F(RateLimitTestFixture, Inv9EmptyCwdSharesBucket) {
    ClaudeIntegration::setRateLimitCapsForTest(/*cheap=*/2,
                                               /*expensive=*/10);
    ClaudeIntegration ci;
    const QString tool = QStringLiteral("tab_list");
    const QString emptyCwd;
    EXPECT_EQ(ci.rateLimitCheck(tool, emptyCwd, /*nowMs=*/1000), 0);
    EXPECT_EQ(ci.rateLimitCheck(tool, emptyCwd, /*nowMs=*/1001), 0);
    EXPECT_GT(ci.rateLimitCheck(tool, emptyCwd, /*nowMs=*/1002), 0)
        << "INV-9: two empty-cwd calls share the same bucket";
}

// INV-10 — refusal routed through recordDispatch (source-grep).
TEST_F(RateLimitTestFixture, Inv10RefusalRoutedThroughDispatch) {
    const std::string cc = ants_test::slurpClaudeIntegration();
    ASSERT_FALSE(cc.empty());
    // dispatchResult variable must be declared and set on the
    // rate-limit branch + passed to recordDispatch.
    EXPECT_NE(cc.find("QString dispatchResult"),
              std::string::npos);
    // ANTS-7422 — the rate-limit block refuses through refuse(), which
    // sets dispatchResult from the envelope's code.
    const std::string block = ants_test::regionBetween(
        cc, "env[\"code\"]            = QStringLiteral(\"rate_limited\")", "}\n");
    EXPECT_NE(block.find("refuse(env);"), std::string::npos);
    EXPECT_NE(ants_test::regionBetween(
                  cc, "const auto refuse = [&](const QJsonObject &env) {", "};")
                  .find("dispatchResult = env.value(QStringLiteral(\"code\"))"),
              std::string::npos);
    // ANTS-2132 — the response pipeline moved into
    // ClaudeIntegration::finishToolDispatch, which dedented it. The contract
    // was never the indentation: it is the ADJACENCY, that recordDispatch's
    // last argument is dispatchResult and haveResult is set immediately
    // after it. Matched on that instead, so a future re-indent cannot make
    // this guard silently stop guarding.
    const std::string tail = "dispatchResult);";
    const size_t rd = cc.find(tail);
    ASSERT_NE(rd, std::string::npos);
    const size_t next = cc.find_first_not_of(" \t\n", rd + tail.size());
    ASSERT_NE(next, std::string::npos);
    EXPECT_EQ(cc.compare(next, 10, "haveResult"), 0)
        << "haveResult must be set immediately after recordDispatch";
}

// INV-11 — refusal envelope shape (source-grep).
TEST_F(RateLimitTestFixture, Inv11EnvelopeShape) {
    const std::string cc = ants_test::slurpClaudeIntegration();
    ASSERT_FALSE(cc.empty());
    // The refusal envelope sets ok=false, code="rate_limited",
    // retry_after_ms, and an error string in that block.
    const auto rateLimitStart = cc.find(
        "// ANTS-1356 — per-tool sliding-window rate-limit.");
    ASSERT_NE(rateLimitStart, std::string::npos);
    // ANTS-3681 — the brace-matched refusal block that follows the
    // comment. (The comment itself holds a `{...}`, so it cannot be the
    // brace anchor.)
    const std::string region = ants_test::slurpFunctionBody(
        cc.substr(rateLimitStart), "if (!toolHandled && toolKnown)");
    ASSERT_FALSE(region.empty());
    EXPECT_NE(region.find("env[\"ok\"]              = false"),
              std::string::npos);
    EXPECT_NE(region.find("\"rate_limited\""), std::string::npos);
    EXPECT_NE(region.find("env[\"retry_after_ms\"]"), std::string::npos);
    EXPECT_NE(region.find("env[\"error\"]"), std::string::npos);
}

// INV-12 — caller_cwd_required runs before rate-limit (source-grep).
TEST_F(RateLimitTestFixture, Inv12OrderVsCallerCwdRequired) {
    const std::string cc = ants_test::slurpClaudeIntegration();
    ASSERT_FALSE(cc.empty());
    // ANTS-6223 — the whole tools/call handler; each anchor's FIRST
    // occurrence in it is what is ordered.
    const std::string region = ants_test::slurpFunctionBody(
        cc, "void ClaudeIntegration::mcpToolsCall(");
    ASSERT_FALSE(region.empty());
    const auto cwdRequired =
        region.find("CallerCwdContract::Required &&");
    const auto rateLimit = region.find("// ANTS-1356 — per-tool");
    ASSERT_NE(cwdRequired, std::string::npos);
    ASSERT_NE(rateLimit, std::string::npos);
    EXPECT_LT(cwdRequired, rateLimit)
        << "INV-12: caller_cwd_required check must precede rate-limit";
}

// INV-13 — tier classification source-grep. Confirms each
// expected tool appears in the classification function within
// the correct tier's surrounding context.
TEST_F(RateLimitTestFixture, Inv13TierClassification) {
    const std::string cc = ants_test::slurpClaudeIntegration();
    ASSERT_FALSE(cc.empty());
    // Isolate the rateLimitClassFor function body. The unqualified
    // identifier matches a call-site in handleMcpRequest first; use the
    // qualified name + parameter list to anchor to the definition.
    const std::string classBody =
        ants_test::slurpFunctionBody(cc,
            "ClaudeIntegration::rateLimitClassFor(const QString &toolName)");
    ASSERT_FALSE(classBody.empty());

    // ControlPlane list — exactly five tools, each on a line that
    // also returns R::ControlPlane.
    const std::string cp[] = {
        "\"get_session_info\")",
        "\"token_usage\")",
        "\"tool_info\")",
        "\"mcp_trace\")",
        "\"caller_cwd_info\")"};
    for (const auto &needle : cp) {
        const auto pos = classBody.find(needle);
        ASSERT_NE(pos, std::string::npos)
            << "INV-13: ControlPlane allowlist must include " << needle;
        // Same line must return R::ControlPlane.
        const auto lineEnd = classBody.find('\n', pos);
        const std::string line = classBody.substr(pos, lineEnd - pos);
        EXPECT_NE(line.find("R::ControlPlane"), std::string::npos)
            << "INV-13: " << needle
            << " must map to R::ControlPlane; found line: " << line;
    }

    // Exactly those five: a sixth uncapped tool is a change to the contract.
    EXPECT_EQ(ants_test::countOccurrences(ants_test::stripComments(classBody),
                                          "return R::ControlPlane"), 5)
        << "INV-13: ControlPlane tools must be exactly five";

    // Expensive list spot-check.
    // ANTS-1629 + ANTS-1643 — the brief-assembly verbs
    // (cold_eyes_brief, test_audit_brief) moved out of Expensive into
    // BriefAssembly (30/min). Sibling partition / corroborate /
    // dispatch verbs stay Expensive.
    for (const char *needle : {"\"cold_eyes_brief\")", "\"test_audit_brief\")"}) {
        const auto pos = classBody.find(needle);
        ASSERT_NE(pos, std::string::npos) << "INV-13: tier list missing " << needle;
        const auto lineEnd = classBody.find('\n', pos);
        EXPECT_NE(classBody.substr(pos, lineEnd - pos).find("R::BriefAssembly"),
                  std::string::npos)
            << "INV-13: " << needle << " must map to R::BriefAssembly";
    }
    const std::string exp[] = {
        "\"audit_run\")",
        "\"verify_changes\")",
        "\"indie_review_partition\")",
        "\"test_audit_partition\")"};
    for (const auto &needle : exp) {
        const auto pos = classBody.find(needle);
        ASSERT_NE(pos, std::string::npos)
            << "INV-13: Expensive list missing " << needle;
        const auto lineEnd = classBody.find('\n', pos);
        const std::string line = classBody.substr(pos, lineEnd - pos);
        EXPECT_NE(line.find("R::Expensive"), std::string::npos)
            << "INV-13: " << needle
            << " must map to R::Expensive; found line: " << line;
    }

    // ANTS-1629 + ANTS-1643 — BriefAssembly tier (30/min). Two
    // tenants: cold_eyes_brief (1629), test_audit_brief (1643).
    // Each must map to R::BriefAssembly.
    const std::string briefAssembly[] = {
        "\"cold_eyes_brief\")",
        "\"test_audit_brief\")"};
    for (const auto &needle : briefAssembly) {
        const auto pos = classBody.find(needle);
        ASSERT_NE(pos, std::string::npos)
            << "INV-13 (ANTS-1629/1643): BriefAssembly list missing "
            << needle;
        const auto lineEnd = classBody.find('\n', pos);
        const std::string line = classBody.substr(pos, lineEnd - pos);
        EXPECT_NE(line.find("R::BriefAssembly"), std::string::npos)
            << "INV-13 (ANTS-1629/1643): " << needle
            << " must map to R::BriefAssembly; found line: " << line;
    }
}

// INV-14 — test-only cap override round-trip.
TEST_F(RateLimitTestFixture, Inv14TestOverrideRoundTrip) {
    ClaudeIntegration ci;
    // With default caps (60), 60 Cheap calls accept.
    for (int i = 0; i < 60; ++i) {
        ASSERT_EQ(ci.rateLimitCheck(QStringLiteral("tab_list"),
                                    kCwdA, /*nowMs=*/1000 + i), 0);
    }
    EXPECT_GT(ci.rateLimitCheck(QStringLiteral("tab_list"),
                                kCwdA, /*nowMs=*/1060), 0);

    // Override Cheap cap to 3 — now the third call to a fresh key
    // fits, the fourth refuses.
    ClaudeIntegration::setRateLimitCapsForTest(/*cheap=*/3,
                                               /*expensive=*/2);
    ClaudeIntegration ci2;
    const QString tool = QStringLiteral("tab_list");
    for (int i = 0; i < 3; ++i) {
        ASSERT_EQ(ci2.rateLimitCheck(tool, kCwdA, /*nowMs=*/2000 + i), 0);
    }
    EXPECT_GT(ci2.rateLimitCheck(tool, kCwdA, /*nowMs=*/2003), 0)
        << "INV-14: override applied — 4th call at cap=3 refuses";

    // Reset restores defaults — 60-call ceiling again on a fresh
    // instance.
    ClaudeIntegration::resetRateLimitCapsForTest();
    ClaudeIntegration ci3;
    for (int i = 0; i < 60; ++i) {
        ASSERT_EQ(ci3.rateLimitCheck(QStringLiteral("tab_list"),
                                     kCwdA, /*nowMs=*/3000 + i), 0)
            << "INV-14: reset restored default 60 cap; call " << i
            << " should accept";
    }
}

// INV-15 — probe accessors return correct values at each stage.
TEST_F(RateLimitTestFixture, Inv15ProbeAccessors) {
    ClaudeIntegration ci;
    EXPECT_EQ(ci.rateLimitBucketCountForTest(), 0);
    EXPECT_EQ(ci.rateLimitBucketDepthForTest(
        QStringLiteral("roadmap_query"), kCwdA), 0);

    EXPECT_EQ(ci.rateLimitCheck(QStringLiteral("roadmap_query"),
                                kCwdA, /*nowMs=*/1000), 0);
    EXPECT_EQ(ci.rateLimitBucketCountForTest(), 1);
    EXPECT_EQ(ci.rateLimitBucketDepthForTest(
        QStringLiteral("roadmap_query"), kCwdA), 1);

    // After expiry + re-call, depth is 1 (fresh entry, stale pruned).
    EXPECT_EQ(ci.rateLimitCheck(QStringLiteral("roadmap_query"),
                                kCwdA, /*nowMs=*/61'500), 0);
    EXPECT_EQ(ci.rateLimitBucketDepthForTest(
        QStringLiteral("roadmap_query"), kCwdA), 1);
    EXPECT_EQ(ci.rateLimitBucketCountForTest(), 1);
}

// INV-16 — monotonic clock declared at TU scope.
TEST_F(RateLimitTestFixture, Inv16MonotonicClockDeclared) {
    const std::string cc = ants_test::slurpClaudeIntegration();
    ASSERT_FALSE(cc.empty());
    // ANTS-6717 — in an anonymous namespace, so no `static`.
    EXPECT_NE(cc.find("namespace {\nQElapsedTimer s_rateLimitClock;"),
              std::string::npos);
    EXPECT_NE(cc.find("s_rateLimitClock.start();"),
              std::string::npos);
    EXPECT_NE(cc.find("s_rateLimitClock.elapsed()"),
              std::string::npos);
}

// ANTS-1629 INV-17 — BriefAssembly tier accepts 30 calls and refuses
// the 31st. Drives `cold_eyes_brief` (the only BriefAssembly tenant
// at registration time) and proves a canonical /cold-eyes Phase-2
// fan-out of 12-16 briefs fits comfortably under the new cap.
TEST_F(RateLimitTestFixture, Inv17BriefAssemblyCapAt30) {
    ClaudeIntegration ci;
    const QString tool = QStringLiteral("cold_eyes_brief");
    // 30 calls within the window must all accept.
    for (int i = 0; i < 30; ++i) {
        ASSERT_EQ(ci.rateLimitCheck(tool, kCwdA, /*nowMs=*/1000 + i), 0)
            << "INV-17: call " << i << " of 30 in BriefAssembly tier "
               "must accept";
    }
    // The 31st within the window must refuse with a positive
    // retry_after_ms.
    const qint64 retry = ci.rateLimitCheck(tool, kCwdA, /*nowMs=*/1030);
    EXPECT_GT(retry, 0)
        << "INV-17: 31st call must refuse (BriefAssembly cap is 30/min)";
    // Sanity: the refusal points at a positive remaining-window value
    // bounded above by kRateLimitWindowMs.
    EXPECT_LE(retry, qint64{60'000});
}

// ANTS-1643 INV-17b — test_audit_brief lands in the same 30-cap
// BriefAssembly tier as cold_eyes_brief.
// Functional proof that the sibling-fan-out pattern works at 30
// before the orchestration report lands.
TEST_F(RateLimitTestFixture, Inv17bBriefAssemblyCoversSiblings) {
    ClaudeIntegration ci;
    const QString siblings[] = {
        QStringLiteral("test_audit_brief"),
    };
    qint64 base = 10'000;
    for (const QString &tool : siblings) {
        // 30 calls within the window must all accept on a per-tool
        // (per-bucket) basis — sibling tools don't share a bucket.
        for (int i = 0; i < 30; ++i) {
            ASSERT_EQ(ci.rateLimitCheck(tool, kCwdA, base + i), 0)
                << "INV-17b: " << tool.toStdString()
                << " call " << i << " of 30 must accept";
        }
        // 31st must refuse.
        EXPECT_GT(ci.rateLimitCheck(tool, kCwdA, base + 30), 0)
            << "INV-17b: " << tool.toStdString()
            << " 31st call must refuse";
        base += 100'000;  // jump windows so per-tool buckets don't
                          // pollute the next sibling
    }
}

// ANTS-1629 INV-18 — 3-arg test-cap-override setter drives the
// BriefAssembly tier independently of Cheap / Expensive. Confirms
// the new override slot reads back through rateLimitTierFor.
TEST_F(RateLimitTestFixture, Inv18BriefAssemblyOverride) {
    ClaudeIntegration::setRateLimitCapsForTest(/*cheap=*/100,
                                               /*briefAssembly=*/4,
                                               /*expensive=*/100);
    ClaudeIntegration ci;
    const QString tool = QStringLiteral("cold_eyes_brief");
    // First four must accept under the synthetic cap of 4.
    for (int i = 0; i < 4; ++i) {
        ASSERT_EQ(ci.rateLimitCheck(tool, kCwdA, /*nowMs=*/5000 + i), 0)
            << "INV-18: override cap=4 must allow first 4; call " << i;
    }
    // Fifth must refuse.
    EXPECT_GT(ci.rateLimitCheck(tool, kCwdA, /*nowMs=*/5004), 0)
        << "INV-18: 5th call must refuse under override cap=4";

    // Sibling tier (Cheap=100) still honours its own cap on the
    // same instance — confirms the override doesn't leak across tiers.
    const QString cheapTool = QStringLiteral("tab_list");
    for (int i = 0; i < 100; ++i) {
        ASSERT_EQ(ci.rateLimitCheck(cheapTool, kCwdA,
                                    /*nowMs=*/6000 + i), 0)
            << "INV-18: Cheap tier honours its own (overridden) cap=100";
    }
}

// INV-20 (ANTS-6626) — a cap of 0 refuses every call, the first of a window
// included, and leaves no bucket behind.
TEST_F(RateLimitTestFixture, Inv20CapOfZeroRefusesTheFirstCall) {
    ClaudeIntegration::setRateLimitCapsForTest(/*cheap=*/0, /*briefAssembly=*/0,
                                               /*expensive=*/0);
    ClaudeIntegration ci;
    for (const char *tool : {"tab_list", "cold_eyes_brief", "audit_run"}) {
        EXPECT_GT(ci.rateLimitCheck(QString::fromLatin1(tool), kCwdA, /*nowMs=*/1000), 0)
            << tool << ": the first call under a cap of 0 was accepted";
    }
    EXPECT_EQ(ci.rateLimitBucketCountForTest(), 0);
}

// INV-21 (ANTS-6626) — the two-argument override clears an earlier
// BriefAssembly override, so a test never inherits another test's cap.
TEST_F(RateLimitTestFixture, Inv21TwoArgOverrideClearsBriefAssembly) {
    ClaudeIntegration::setRateLimitCapsForTest(/*cheap=*/5, /*briefAssembly=*/1,
                                               /*expensive=*/5);
    ClaudeIntegration::setRateLimitCapsForTest(/*cheap=*/5, /*expensive=*/5);
    EXPECT_EQ(ClaudeIntegration::rateLimitTierFor(
                  ClaudeIntegration::RateLimitClass::BriefAssembly).capPerWindow,
              30)
        << "the BriefAssembly cap of 1 survived the two-argument override";
}

// INV-22 (ANTS-7306) — roadmap_query has its own SharedLookup tier. Parallel
// helpers share one caller_cwd and so one bucket; seven of them each keep the
// Cheap rate of 60 a minute, and the cap of 480 still refuses past that.
TEST_F(RateLimitTestFixture, Inv22RoadmapQuerySevenHelpersWithinBudget) {
    ClaudeIntegration ci;
    const QString tool = QStringLiteral("roadmap_query");
    for (int i = 0; i < 480; ++i) {
        ASSERT_EQ(ci.rateLimitCheck(tool, kCwdA, /*nowMs=*/1000 + i), 0)
            << "INV-22: call " << i << " of seven helpers' minute was refused";
    }
    EXPECT_GT(ci.rateLimitCheck(tool, kCwdA, /*nowMs=*/1480), 0)
        << "INV-22: the SharedLookup cap of 480 must still refuse";
    // Its siblings stay Cheap: the 61st tab_list call of a minute refuses.
    for (int i = 0; i < 60; ++i)
        ASSERT_EQ(ci.rateLimitCheck(QStringLiteral("tab_list"), kCwdA, 1000 + i), 0);
    EXPECT_GT(ci.rateLimitCheck(QStringLiteral("tab_list"), kCwdA, 1060), 0);
}

// INV-23 (ANTS-7815) — sixteen review lanes of one project share each
// code-reading verb's bucket, so those verbs have the SharedLookup cap.
TEST_F(RateLimitTestFixture, Inv23CodeLookupsFitParallelLanes) {
    for (const char *verb : {"workspace_search", "read_region", "read_regions", "read_spill",
                             "file_outline", "find_definition", "find_caller", "trace"})
        EXPECT_EQ(ClaudeIntegration::rateLimitClassFor(QLatin1String(verb)),
                  ClaudeIntegration::RateLimitClass::SharedLookup) << verb;
    ClaudeIntegration ci;
    for (int i = 0; i < 480; ++i)
        ASSERT_EQ(ci.rateLimitCheck(QStringLiteral("workspace_search"), kCwdA, 1000 + i), 0)
            << "INV-23: call " << i << " of 480 must accept";
    EXPECT_GT(ci.rateLimitCheck(QStringLiteral("workspace_search"), kCwdA, 1480), 0);
}

// ANTS-5090 INV-19 — the canonical bucket key is memoised per raw
// caller_cwd for 30 s, so repeat calls skip the stat on the GUI thread.
// Observed through a symlink retargeted between calls: inside the memo
// window the call still counts toward the old target's bucket; past it
// the key is resolved again.
TEST_F(RateLimitTestFixture, Inv19CallerKeyMemoised) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString dirA = tmp.path() + QStringLiteral("/a");
    const QString dirB = tmp.path() + QStringLiteral("/b");
    ASSERT_TRUE(QDir().mkpath(dirA));
    ASSERT_TRUE(QDir().mkpath(dirB));
    const QString link = tmp.path() + QStringLiteral("/link");
    ASSERT_TRUE(QFile::link(dirA, link));
    const QString canonA = QFileInfo(dirA).canonicalFilePath();
    const QString canonB = QFileInfo(dirB).canonicalFilePath();
    const QString tool = QStringLiteral("roadmap_query");

    ClaudeIntegration ci;
    ASSERT_EQ(ci.rateLimitCheck(tool, link, /*nowMs=*/1000), 0);
    EXPECT_EQ(ci.rateLimitBucketDepthForTest(tool, canonA), 1);

    ASSERT_TRUE(QFile::remove(link));
    ASSERT_TRUE(QFile::link(dirB, link));
    ASSERT_EQ(ci.rateLimitCheck(tool, link, /*nowMs=*/2000), 0);
    EXPECT_EQ(ci.rateLimitBucketDepthForTest(tool, canonA), 2)
        << "INV-19: inside the memo window the key is not re-resolved";
    EXPECT_EQ(ci.rateLimitBucketDepthForTest(tool, canonB), 0);

    ASSERT_EQ(ci.rateLimitCheck(tool, link, /*nowMs=*/1000 + 30'000), 0);
    EXPECT_EQ(ci.rateLimitBucketDepthForTest(tool, canonB), 1)
        << "INV-19: past the memo window the key is resolved again";
}

// ANTS-7826 — the refusal says the budget is shared by everything calling
// the tool from one folder, and how to need fewer calls. Thirteen parallel
// agents read it as a per-caller limit.
TEST_F(RateLimitTestFixture, Ants7826RefusalSaysTheBudgetIsShared) {
    const ClaudeIntegration::RateLimitTier tier =
        ClaudeIntegration::rateLimitTierFor(ClaudeIntegration::RateLimitClass::SharedLookup);
    const QString msg =
        ClaudeIntegration::rateLimitMessage(QStringLiteral("roadmap_query"), tier, 1234);
    EXPECT_TRUE(msg.contains(QStringLiteral("shared by every session and agent")))
        << msg.toStdString();
    EXPECT_TRUE(msg.contains(QStringLiteral("ids:["))) << "names a way to need fewer calls: "
                                                    << msg.toStdString();
    EXPECT_TRUE(msg.contains(QStringLiteral("retry_after_ms=1234"))) << msg.toStdString();

    const std::string cc = ants_test::slurpClaudeIntegration();
    EXPECT_NE(cc.find("env[\"error\"] = rateLimitMessage(toolName, tier, retryAfter)"),
              std::string::npos)
        << "the dispatcher's refusal must use the tested message";
}

// INV-19 — the per-caller_cwd key memo is capped, and cleared when full.
TEST_F(RateLimitTestFixture, Inv19KeyMemoClearedWhenFull) {
    ClaudeIntegration ci;
    const QString tool = QStringLiteral("roadmap_query");
    const int cap = ClaudeIntegration::callerKeyMemoCapForTest();
    for (int i = 0; i < cap; ++i)
        ci.rateLimitCheck(tool, QStringLiteral("/proj/memo%1").arg(i), /*nowMs=*/1000);
    EXPECT_EQ(ci.callerKeyMemoSizeForTest(), cap);
    ci.rateLimitCheck(tool, QStringLiteral("/proj/one-more"), /*nowMs=*/1000);
    EXPECT_EQ(ci.callerKeyMemoSizeForTest(), 1);
}
