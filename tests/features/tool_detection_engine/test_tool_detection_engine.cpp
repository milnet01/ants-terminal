// Feature-conformance test for ANTS-1286 ToolDetectionEngine.
// See tests/features/tool_detection_engine/spec.md.

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"
#include "../../_support/xdg_guard.h"

#include "tooldetectionengine.h"

#include <QByteArray>
#include <QElapsedTimer>
#include <QFile>
#include <QString>
#include <QTemporaryDir>

#include <string>

#ifndef ANTS_AUDITDIALOG_SOURCES
#error "ANTS_AUDITDIALOG_SOURCES compile definition required"
#endif

namespace TDE = ToolDetectionEngine;

namespace {

bool writeTool(const QString &path) {
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly)) return false;
    f.write("#!/bin/sh\n");
    f.close();
    return f.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner
                            | QFileDevice::ExeOwner);
}

// Restores the default miss TTL however the test leaves.
struct MissTtlGuard {
    explicit MissTtlGuard(qint64 ms) { TDE::setMissTtlMs(ms); }
    ~MissTtlGuard() {
        TDE::setMissTtlMs(-1);
        TDE::clearCache();
    }
};

}  // namespace


// TDE-1
TEST(ToolDetectionEngine, EmptyToolReturnsFalse) {
    TDE::clearCache();
    EXPECT_FALSE(TDE::exists(""));
    EXPECT_TRUE(TDE::resolve("").isEmpty());
    EXPECT_EQ(TDE::cacheSize(), 0) << "empty tool should not populate cache";
}

// TDE-2
TEST(ToolDetectionEngine, KnownToolResolvesAndCaches) {
    TDE::clearCache();
    const int before = TDE::cacheSize();
    const bool ok1 = TDE::exists("sh");
    EXPECT_TRUE(ok1) << "sh must be on PATH for this test";
    const int afterFirst = TDE::cacheSize();
    EXPECT_EQ(afterFirst, before + 1)
        << "first probe should add one cache entry";
    const bool ok2 = TDE::exists("sh");
    EXPECT_TRUE(ok2);
    EXPECT_EQ(TDE::cacheSize(), afterFirst)
        << "repeat probe must not grow the cache (INV-3)";
}

// TDE-3
TEST(ToolDetectionEngine, UnknownToolNegativeCaches) {
    QTemporaryDir bin;
    ASSERT_TRUE(bin.isValid());
    ants_test::XdgGuard scope;  // restores PATH at scope exit
    scope.setEnv("PATH", bin.path().toLocal8Bit() + ":" + qgetenv("PATH"));
    TDE::clearCache();
    const QString fake = "ants-1286-fake-binary-nonsense";
    EXPECT_FALSE(TDE::exists(fake));
    const int afterFirst = TDE::cacheSize();
    EXPECT_EQ(afterFirst, 1) << "unknown tool should still cache the result";
    // Installed now, inside the default miss TTL: the cached miss still answers.
    ASSERT_TRUE(writeTool(bin.path() + "/" + fake));
    EXPECT_FALSE(TDE::exists(fake)) << "a cached miss was probed again";
    EXPECT_EQ(TDE::cacheSize(), afterFirst)
        << "repeat unknown probe must not grow the cache";
    TDE::clearCache();
}

// TDE-4
TEST(ToolDetectionEngine, PathChangeInvalidates) {
    ants_test::XdgGuard scope;  // restores PATH at scope exit
    TDE::clearCache();
    const QString hBefore = TDE::currentPathHash();
    EXPECT_TRUE(TDE::exists("sh"));
    EXPECT_GE(TDE::cacheSize(), 1);
    // Mutate PATH to a path that excludes /usr/bin and /bin.
    scope.setEnv("PATH", "/dev/null");
    const QString hAfter = TDE::currentPathHash();
    EXPECT_NE(hBefore, hAfter) << "PATH change must change hash";
    // Next call sees the new hash and resets the cache.
    EXPECT_FALSE(TDE::exists("sh")) << "a hit cached under the old PATH survived";
    EXPECT_LE(TDE::cacheSize(), 1)
        << "cache should have been reset on PATH change (INV-2)";
}

// TDE-5
TEST(ToolDetectionEngine, ResolveReturnsPath) {
    TDE::clearCache();
    const QString p = TDE::resolve("sh");
    EXPECT_FALSE(p.isEmpty()) << "sh should resolve to a non-empty path";
    EXPECT_TRUE(TDE::exists("sh"));
}

// TDE-6
TEST(ToolDetectionEngine, ClearCacheResets) {
    TDE::clearCache();
    (void)TDE::exists("sh");
    EXPECT_GE(TDE::cacheSize(), 1);
    TDE::clearCache();
    EXPECT_EQ(TDE::cacheSize(), 0) << "INV-11: clearCache must zero the cache";
    (void)TDE::exists("sh");
    EXPECT_GE(TDE::cacheSize(), 1) << "next call should repopulate";
}

// TDE-7 — INV-1: cache hits perform zero I/O.
TEST(ToolDetectionEngine, RepeatProbesAreFree) {
    QTemporaryDir bin;
    ASSERT_TRUE(bin.isValid());
    ants_test::XdgGuard scope;  // restores PATH at scope exit
    scope.setEnv("PATH", bin.path().toLocal8Bit() + ":" + qgetenv("PATH"));
    const QString tool = QStringLiteral("ants-1286-then-removed");
    ASSERT_TRUE(writeTool(bin.path() + "/" + tool));
    TDE::clearCache();
    ASSERT_TRUE(TDE::exists(tool));  // warm
    // Gone from disk: only a probe that does no I/O still finds it.
    ASSERT_TRUE(QFile::remove(bin.path() + "/" + tool));
    int hits = 0;
    QElapsedTimer t;
    t.start();
    for (int i = 0; i < 1000; ++i) {
        hits += TDE::exists(tool) ? 1 : 0;
    }
    const qint64 elapsedMs = t.elapsed();
    TDE::clearCache();
    EXPECT_EQ(hits, 1000) << "a repeat probe went back to the disk (INV-1)";
    // 200 ms ceiling, not 50 ms: 1000 cache hits are microseconds of real
    // work, but a loaded CI runner / sanitiser build can stretch the
    // wall-clock window well past 50 ms without any I/O actually
    // happening, flaking the INV-1 (zero-I/O) proxy (ANTS-1613).
    EXPECT_LT(elapsedMs, 200)
        << "1000 cache-hit probes should complete well under 200 ms; got "
        << elapsedMs << " ms (INV-1)";
}

// TDE-9 — ANTS-5110: a cached miss expires, so a tool installed while the
// terminal runs is found without a restart. A hit still never re-probes.
TEST(ToolDetectionEngine, MissExpiresSoInstalledToolIsFound) {
    QTemporaryDir bin;
    ASSERT_TRUE(bin.isValid());
    ants_test::XdgGuard scope;  // restores PATH at scope exit
    scope.setEnv("PATH", bin.path().toLocal8Bit() + ":" + qgetenv("PATH"));
    TDE::clearCache();
    const MissTtlGuard ttl(0);
    const QString tool = QStringLiteral("ants-5110-installed-later");
    EXPECT_FALSE(TDE::exists(tool));

    ASSERT_TRUE(writeTool(bin.path() + "/" + tool));

    EXPECT_TRUE(TDE::exists(tool)) << "a not-found result was cached for good";
}

// TDE-8 — INV-8 source-grep: AuditDialog::toolExists delegates.
TEST(ToolDetectionEngine, AuditDialogToolExistsDelegates) {
    const std::string ad = ants_test::slurpAuditDialog();
    ASSERT_FALSE(ad.empty());
    const auto pos = ad.find("bool AuditDialog::toolExists(");
    ASSERT_NE(pos, std::string::npos)
        << "AuditDialog::toolExists definition not found";
    const auto end = ad.find("\n}\n", pos);
    ASSERT_NE(end, std::string::npos);
    const std::string body = ad.substr(pos, end - pos);

    EXPECT_NE(body.find("ToolDetectionEngine::exists"), std::string::npos)
        << "INV-8: toolExists must delegate to ToolDetectionEngine::exists";
    EXPECT_EQ(body.find("QProcess"), std::string::npos)
        << "INV-7: no QProcess should remain in toolExists body";
    EXPECT_EQ(body.find("\"which\""), std::string::npos)
        << "INV-7: no \"which\" subprocess call should remain";
}

// TDE-10 — INV-3 (ANTS-6632): a miss's age is read from a monotonic clock,
// so a wall-clock step back cannot keep it cached past its TTL. A source
// scrape, as a test cannot move the system clock.
TEST(ToolDetectionEngine, MissAgeUsesAMonotonicClock) {
    const std::string here = __FILE__;
    const std::string src = ants_test::stripComments(ants_test::slurpFile(
        here.substr(0, here.rfind('/')) + "/../../../src/tooldetectionengine.cpp"));
    ASSERT_FALSE(src.empty());
    for (const char *wall : {"currentMSecsSinceEpoch", "currentSecsSinceEpoch",
                             "system_clock", "currentDateTime", "toMSecsSinceEpoch"})
        EXPECT_EQ(src.find(wall), std::string::npos)
            << "the miss TTL is measured on the wall clock: " << wall;
    const std::string resolve = ants_test::slurpFunctionBody(
        src, "QString resolve(const QString &tool)");
    ASSERT_FALSE(resolve.empty());
    EXPECT_NE(resolve.find("now = steadyNowMs()"), std::string::npos)
        << "resolve() does not age a miss by the monotonic clock";
    EXPECT_NE(ants_test::slurpFunctionBody(src, "qint64 steadyNowMs()")
                  .find("steady_clock"), std::string::npos);
}
