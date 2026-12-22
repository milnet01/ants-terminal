// Feature-conformance test for ANTS-1357 idempotent-read cache.
// See tests/features/mcp_idempotent_read_cache/spec.md.

#include <gtest/gtest.h>

#include "claudeintegration.h"
#include "../../_support/srcgrep.h"

#include <QElapsedTimer>
#include <QJsonObject>
#include <QString>
#include <QStringLiteral>
#include <QTest>

namespace {

QJsonObject argsA() {
    QJsonObject o;
    o[QStringLiteral("caller_cwd")] = QStringLiteral("/proj/a");
    return o;
}

QJsonObject argsB() {
    QJsonObject o;
    o[QStringLiteral("caller_cwd")] = QStringLiteral("/proj/b");
    return o;
}

// Under the 100 ms TTL: a run that took less cannot have expired any entry, so
// its hits and misses are the cache's doing and not the machine's load.
constexpr qint64 kFreshMs = 90;
constexpr int kFreshAttempts = 200;

}  // namespace

// INV-2 (ANTS-5090) — the TTL is measured on a monotonic clock, so a
// wall-clock step backward cannot keep an entry fresh. A clock step cannot
// be staged from a test, so this is a source scrape.
TEST(McpIdempotentReadCache, TtlUsesTheMonotonicClock) {
    const std::string cpp = ants_test::slurpClaudeIntegration();
    const std::string get = ants_test::slurpFunctionBody(
        cpp, "QString ClaudeIntegration::tryGetIdempotentReadCache(");
    const std::string put = ants_test::slurpFunctionBody(
        cpp, "void ClaudeIntegration::maybeInsertIdempotentReadCache(");
    ASSERT_FALSE(get.empty()) << "tryGetIdempotentReadCache definition not found";
    ASSERT_FALSE(put.empty()) << "maybeInsertIdempotentReadCache definition not found";
    EXPECT_NE(get.find("monotonicNowMs()"), std::string::npos)
        << "the TTL check does not read the monotonic clock";
    EXPECT_EQ(get.find("currentMSecsSinceEpoch"), std::string::npos)
        << "the TTL check still reads the wall clock";
    EXPECT_NE(put.find("IdempotentReadEntry{monotonicNowMs(),"), std::string::npos)
        << "the cache stamp is not taken from the monotonic clock";
}

// INV-1 — hit returns the same response bytes put.
TEST(McpIdempotentReadCache, HitWithinTtl) {
    for (int attempt = 0; attempt < kFreshAttempts; ++attempt) {
        ClaudeIntegration ci;
        QElapsedTimer age;
        age.start();
        ci.putIdempotentReadCacheForTest(
            QStringLiteral("tab_list"), argsA(), QStringLiteral("RESP"));
        const QString hit = ci.tryGetIdempotentReadCacheForTest(
            QStringLiteral("tab_list"), argsA());
        if (age.elapsed() >= kFreshMs) continue;
        EXPECT_EQ(hit, QStringLiteral("RESP"));
        EXPECT_EQ(ci.idempotentReadCacheSizeForTest(), 1);
        return;
    }
    FAIL() << "no attempt finished inside the TTL";
}

// INV-2 — past 100 ms TTL, tryGet returns empty (miss).
TEST(McpIdempotentReadCache, MissAfterTtl) {
    ClaudeIntegration ci;
    ci.putIdempotentReadCacheForTest(
        QStringLiteral("tab_list"), argsA(), QStringLiteral("RESP"));
    // Widened from 120 ms (post-test-audit 2026-05-18): a 20 ms slack
    // past the 100 ms TTL is too tight on a loaded CI runner where
    // QTest::qWait's "at least N ms" guarantee can land barely above
    // the threshold due to scheduler jitter. 350 ms is generous and
    // still keeps the test under half a second.
    QTest::qWait(350);
    const QString hit = ci.tryGetIdempotentReadCacheForTest(
        QStringLiteral("tab_list"), argsA());
    EXPECT_TRUE(hit.isEmpty()) << "expected miss past TTL";
}

// INV-9 — different args produce different cache keys.
TEST(McpIdempotentReadCache, MissOnDifferentArgs) {
    ClaudeIntegration ci;
    ci.putIdempotentReadCacheForTest(
        QStringLiteral("tab_list"), argsA(), QStringLiteral("RESP_A"));
    const QString hitB = ci.tryGetIdempotentReadCacheForTest(
        QStringLiteral("tab_list"), argsB());
    EXPECT_TRUE(hitB.isEmpty());
    EXPECT_EQ(ci.idempotentReadCacheSizeForTest(), 1);
}

// INV-4 — non-allowlisted tool never inserts.
TEST(McpIdempotentReadCache, NonAllowlistedNotInserted) {
    ClaudeIntegration ci;
    ci.putIdempotentReadCacheForTest(
        QStringLiteral("workspace_search"), argsA(),
        QStringLiteral("RESP"));
    EXPECT_EQ(ci.idempotentReadCacheSizeForTest(), 0);
    const QString hit = ci.tryGetIdempotentReadCacheForTest(
        QStringLiteral("workspace_search"), argsA());
    EXPECT_TRUE(hit.isEmpty());
}

// INV-3 — cap enforcement + LRU eviction.
TEST(McpIdempotentReadCache, LruEvictionAtCap) {
    for (int attempt = 0; attempt < kFreshAttempts; ++attempt) {
        ClaudeIntegration ci;
        QElapsedTimer age;
        age.start();
        // Insert 33 entries under one allowlisted tool with distinct args.
        // Cap is 32 (claudeintegration.h kIdempotentReadCacheCap).
        for (int i = 0; i < 33; ++i) {
            QJsonObject o;
            o[QStringLiteral("caller_cwd")] =
                QStringLiteral("/proj/%1").arg(i);
            ci.putIdempotentReadCacheForTest(
                QStringLiteral("tab_list"), o,
                QStringLiteral("R%1").arg(i));
        }
        QJsonObject zeroArgs;
        zeroArgs[QStringLiteral("caller_cwd")] = QStringLiteral("/proj/0");
        const QString missZero = ci.tryGetIdempotentReadCacheForTest(
            QStringLiteral("tab_list"), zeroArgs);
        QJsonObject lastArgs;
        lastArgs[QStringLiteral("caller_cwd")] =
            QStringLiteral("/proj/32");
        const QString hitLast = ci.tryGetIdempotentReadCacheForTest(
            QStringLiteral("tab_list"), lastArgs);
        if (age.elapsed() >= kFreshMs) continue;
        EXPECT_EQ(ci.idempotentReadCacheSizeForTest(), 32);
        // The first-inserted entry (i=0) must have been evicted.
        EXPECT_TRUE(missZero.isEmpty()) << "oldest entry must be evicted";
        // The last-inserted (i=32) is present.
        EXPECT_EQ(hitLast, QStringLiteral("R32"));
        return;
    }
    FAIL() << "no attempt finished inside the TTL";
}

// INV-5(a) — empty responses are not cached.
TEST(McpIdempotentReadCache, EmptyResponseNotInserted) {
    ClaudeIntegration ci;
    ci.putIdempotentReadCacheForTest(
        QStringLiteral("tab_list"), argsA(), QString());
    EXPECT_EQ(ci.idempotentReadCacheSizeForTest(), 0);
}

// INV-5(b) — kMcpRcUnavailable literal is not cached.
TEST(McpIdempotentReadCache, RcUnavailableNotInserted) {
    ClaudeIntegration ci;
    ci.putIdempotentReadCacheForTest(
        QStringLiteral("tab_list"), argsA(),
        QString::fromUtf8(ClaudeIntegration::kMcpRcUnavailable));
    EXPECT_EQ(ci.idempotentReadCacheSizeForTest(), 0);
}

// LRU bump: re-hitting an entry moves it to MRU front, so it survives
// later evictions that would have removed it.
TEST(McpIdempotentReadCache, HitBumpsToMru) {
    for (int attempt = 0; attempt < kFreshAttempts; ++attempt) {
        ClaudeIntegration ci;
        QElapsedTimer age;
        age.start();
        // Insert "anchor" (i=0) first.
        QJsonObject anchor;
        anchor[QStringLiteral("caller_cwd")] = QStringLiteral("/proj/0");
        ci.putIdempotentReadCacheForTest(
            QStringLiteral("tab_list"), anchor,
            QStringLiteral("ANCHOR"));
        // Insert 31 more (total 32 = cap).
        for (int i = 1; i < 32; ++i) {
            QJsonObject o;
            o[QStringLiteral("caller_cwd")] =
                QStringLiteral("/proj/%1").arg(i);
            ci.putIdempotentReadCacheForTest(
                QStringLiteral("tab_list"), o,
                QStringLiteral("R%1").arg(i));
        }
        // Hit the anchor — moves it to MRU front.
        const QString anchorHit = ci.tryGetIdempotentReadCacheForTest(
            QStringLiteral("tab_list"), anchor);
        // Insert one more — should evict the LRU (i=1), not the anchor.
        QJsonObject extra;
        extra[QStringLiteral("caller_cwd")] = QStringLiteral("/proj/99");
        ci.putIdempotentReadCacheForTest(
            QStringLiteral("tab_list"), extra,
            QStringLiteral("EXTRA"));
        const QString anchorStillHit =
            ci.tryGetIdempotentReadCacheForTest(
                QStringLiteral("tab_list"), anchor);
        QJsonObject oldest;
        oldest[QStringLiteral("caller_cwd")] = QStringLiteral("/proj/1");
        const QString oldestMiss = ci.tryGetIdempotentReadCacheForTest(
            QStringLiteral("tab_list"), oldest);
        if (age.elapsed() >= kFreshMs) continue;
        EXPECT_EQ(anchorHit, QStringLiteral("ANCHOR"));
        EXPECT_EQ(anchorStillHit, QStringLiteral("ANCHOR"))
            << "MRU bump should have protected anchor from eviction";
        EXPECT_TRUE(oldestMiss.isEmpty())
            << "LRU (after the anchor bump) was i=1, must be evicted";
        return;
    }
    FAIL() << "no attempt finished inside the TTL";
}
