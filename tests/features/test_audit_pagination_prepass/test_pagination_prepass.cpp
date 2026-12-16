// ANTS-2096 — paginated test_audit_partition must not strip pre-pass
// findings from the cached partition, so a later test_audit_brief on a
// page-2+ chunk still returns its pre_pass_findings.

#include <gtest/gtest.h>

#include "testauditengine.h"
#include "../../_support/srcgrep.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QString>
#include <QTemporaryDir>
#include <QTextStream>

#include <string>

namespace {

bool writeFile(const QString &path, const QString &body) {
    QFileInfo fi(path);
    QDir().mkpath(fi.absolutePath());
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    QTextStream ts(&f); ts << body;
    return true;
}

// A pytest project: pyproject.toml signal file + 8 test files, each
// carrying `time.sleep(` so the `sleep_call` pre-pass pattern hits every
// chunk. chunkSize=4 → two chunks (c-001, c-002), both with findings.
QString scaffoldPytestSuite(const QString &root) {
    writeFile(root + "/pyproject.toml",
              QStringLiteral("[tool.pytest.ini_options]\n"));
    for (int i = 1; i <= 8; ++i) {
        writeFile(root + QStringLiteral("/test_%1.py").arg(i, 3, 10, QLatin1Char('0')),
                  QStringLiteral("import time\n\n\ndef test_thing():\n"
                                 "    time.sleep(1)\n    assert True\n"));
    }
    return root;
}

bool contains(const std::string &hay, const std::string &needle) {
    return hay.find(needle) != std::string::npos;
}

}  // namespace

// INV-1 — brief() on a page-2 chunk still returns its pre_pass_findings.
TEST(TestAuditPaginationPrePass, Inv1Page2BriefKeepsPrePass) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = scaffoldPytestSuite(tmp.path());

    TestAuditEngine::PartitionRequest preq;
    preq.callerCwd  = root;
    preq.scope      = QStringLiteral("auto");
    preq.dimensions = QStringLiteral("auto");
    preq.chunkSize  = 4;
    preq.offset     = 1;   // page two: skip the first chunk
    preq.limit      = 1;   // one chunk per page

    const TestAuditEngine::PartitionResult p = TestAuditEngine::partition(preq);
    ASSERT_TRUE(p.ok) << "partition failed: " << p.error.toStdString();
    ASSERT_EQ(p.framework, QStringLiteral("pytest"));
    ASSERT_EQ(p.chunks.size(), 1) << "offset=1,limit=1 should return one chunk";
    EXPECT_TRUE(p.prePassCached)
        << "page 2+ must flag prePassCached so the envelope omits the map";

    const QString page2ChunkId = p.chunks.first().id;

    TestAuditEngine::BriefRequest breq;
    breq.callerCwd      = root;
    breq.partitionToken = p.partitionToken;
    breq.chunkId        = page2ChunkId;

    const TestAuditEngine::BriefResult b = TestAuditEngine::brief(breq);
    ASSERT_TRUE(b.ok) << "brief failed: " << b.error.toStdString();
    // The regression: pre-fix this came back empty because partition()
    // cleared the cached map for page 2+.
    EXPECT_FALSE(b.prePassFindings.isEmpty())
        << "page-2 chunk " << page2ChunkId.toStdString()
        << " lost its pre_pass_findings (ANTS-2096 regression)";
}

// INV-2 — the envelope still omits the inline pre_pass map for a cached
// (page 2+) result, so ANTS-2070's token-saving holds. Source guard: the
// inline assignment must be gated on !r.prePassCached.
TEST(TestAuditPaginationPrePass, Inv2EnvelopeOmitsCachedMap) {
    const std::string mw = ants_test::slurpMainWindow();
    EXPECT_TRUE(contains(mw,
        "if (!prePassOmittedBySize && !r.prePassCached)"))
        << "INV-2: envelope must omit the inline pre_pass map when "
           "prePassCached (page 2+), not only on the size cap";
}

// ───────────────────────────────────────────────────────────────────
// ANTS-5126 — a partition run without the pre-pass. The dialog's panel
// refresh needs only the chunk set and the token, and the pre-pass (which
// reads and regex-scans every file in every chunk) is where partition's
// cost is: ~430 ms against the ~50 ms ANTS-1397 § 6 allows for a
// GUI-thread call. Skipping it must change nothing else.
// ───────────────────────────────────────────────────────────────────

// INV-3 — skipping the pre-pass yields the same chunk set and the same
// token. The dialog derives the token on the refresh path and dispatches
// against it later; a different token there would strand every brief.
TEST(TestAuditPaginationPrePass, Inv3NoPrePassKeepsChunksAndToken) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = scaffoldPytestSuite(tmp.path());

    TestAuditEngine::PartitionRequest base;
    base.callerCwd  = root;
    base.scope      = QStringLiteral("auto");
    base.dimensions = QStringLiteral("auto");
    base.chunkSize  = 4;

    const TestAuditEngine::PartitionResult withPre =
        TestAuditEngine::partition(base);
    ASSERT_TRUE(withPre.ok) << withPre.error.toStdString();

    TestAuditEngine::PartitionRequest lean = base;
    lean.prePass = false;
    const TestAuditEngine::PartitionResult noPre =
        TestAuditEngine::partition(lean);
    ASSERT_TRUE(noPre.ok) << noPre.error.toStdString();

    EXPECT_EQ(noPre.partitionToken, withPre.partitionToken)
        << "a pre-pass-free partition must derive the same token";
    ASSERT_EQ(noPre.chunks.size(), withPre.chunks.size())
        << "a pre-pass-free partition must produce the same chunk set";
    for (int i = 0; i < noPre.chunks.size(); ++i) {
        EXPECT_EQ(noPre.chunks[i].id, withPre.chunks[i].id);
        EXPECT_EQ(noPre.chunks[i].paths, withPre.chunks[i].paths);
    }
    EXPECT_EQ(noPre.framework, withPre.framework);
    EXPECT_TRUE(noPre.prePassFindingsByChunk.isEmpty())
        << "the pre-pass was asked to be skipped but ran anyway";
    EXPECT_FALSE(withPre.prePassFindingsByChunk.isEmpty())
        << "fixture no longer produces pre-pass findings — test is vacuous";
}

// INV-4 — a pre-pass-free partition seeds the cache but must not displace
// an entry already there. It has to seed: synthesis looks the partition up
// by token, and the dialog's panel refresh is what seeds it on open. It
// must not displace: test_audit_brief serves each chunk's findings out of
// this cache, so replacing a full entry with a lean one would empty every
// brief — the ANTS-2096 failure reached by another route.
TEST(TestAuditPaginationPrePass, Inv4NoPrePassDoesNotPoisonTheBriefCache) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = scaffoldPytestSuite(tmp.path());

    TestAuditEngine::PartitionRequest base;
    base.callerCwd  = root;
    base.scope      = QStringLiteral("auto");
    base.dimensions = QStringLiteral("auto");
    base.chunkSize  = 4;

    const TestAuditEngine::PartitionResult withPre =
        TestAuditEngine::partition(base);
    ASSERT_TRUE(withPre.ok) << withPre.error.toStdString();
    ASSERT_FALSE(withPre.chunks.isEmpty());
    const QString chunkId = withPre.chunks.first().id;

    // The panel refresh the dialog runs, after the dispatch path cached.
    TestAuditEngine::PartitionRequest lean = base;
    lean.prePass = false;
    const TestAuditEngine::PartitionResult noPre =
        TestAuditEngine::partition(lean);
    ASSERT_TRUE(noPre.ok) << noPre.error.toStdString();

    TestAuditEngine::BriefRequest breq;
    breq.callerCwd      = root;
    breq.partitionToken = withPre.partitionToken;
    breq.chunkId        = chunkId;

    const TestAuditEngine::BriefResult b = TestAuditEngine::brief(breq);
    ASSERT_TRUE(b.ok) << "brief failed: " << b.error.toStdString();
    EXPECT_FALSE(b.prePassFindings.isEmpty())
        << "a pre-pass-free partition displaced the cached one, so chunk "
        << chunkId.toStdString() << " lost its pre_pass_findings";
}

// ANTS-7367 — a full partition reuses a cached pre-pass for the same token,
// but never a lean one: the dialog's panel refresh seeds the cache without a
// pre-pass, and a dispatch after it still needs every chunk's findings.
TEST(TestAuditPaginationPrePass, Ants7367LeanCacheIsNotReusedForAPrePass) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = scaffoldPytestSuite(tmp.path());

    TestAuditEngine::PartitionRequest base;
    base.callerCwd  = root;
    base.scope      = QStringLiteral("auto");
    base.dimensions = QStringLiteral("auto");
    base.chunkSize  = 4;

    TestAuditEngine::PartitionRequest lean = base;
    lean.prePass = false;
    const TestAuditEngine::PartitionResult noPre = TestAuditEngine::partition(lean);
    ASSERT_TRUE(noPre.ok) << noPre.error.toStdString();

    const TestAuditEngine::PartitionResult withPre = TestAuditEngine::partition(base);
    ASSERT_TRUE(withPre.ok) << withPre.error.toStdString();
    EXPECT_EQ(withPre.partitionToken, noPre.partitionToken);
    EXPECT_FALSE(withPre.prePassFindingsByChunk.isEmpty())
        << "the full partition reused the lean cache entry and lost its findings";

    // A second full call, served from the cache, returns the same findings.
    const TestAuditEngine::PartitionResult again = TestAuditEngine::partition(base);
    EXPECT_EQ(again.prePassFindingsByChunk, withPre.prePassFindingsByChunk);
    ASSERT_EQ(again.chunks.size(), withPre.chunks.size());
    for (int i = 0; i < again.chunks.size(); ++i)
        EXPECT_EQ(again.chunks[i].prePassDimensions, withPre.chunks[i].prePassDimensions);
}

// ANTS-5102 — the pre-pass reads each test file up to a cap (about 1 MiB),
// not whole: a hit inside the cap is still reported, one past it is not.
TEST(TestAuditPaginationPrePass, Ants5102PrePassReadIsCapped) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = tmp.path();
    writeFile(root + "/pyproject.toml", QStringLiteral("[tool.pytest.ini_options]\n"));
    QString body = QStringLiteral("import time, datetime\n\n\ndef test_big():\n"
                                  "    time.sleep(1)\n");
    body.reserve(1400 * 1024);
    while (body.size() < 1300 * 1024) body += QStringLiteral("    x = 1\n");
    body += QStringLiteral("    datetime.now()\n");
    writeFile(root + "/test_big.py", body);

    TestAuditEngine::PartitionRequest preq;
    preq.callerCwd  = root;
    preq.scope      = QStringLiteral("auto");
    preq.dimensions = QStringLiteral("auto");
    const TestAuditEngine::PartitionResult p = TestAuditEngine::partition(preq);
    ASSERT_TRUE(p.ok) << p.error.toStdString();

    bool sawSleep = false, sawNow = false;
    for (auto it = p.prePassFindingsByChunk.cbegin();
         it != p.prePassFindingsByChunk.cend(); ++it)
        for (const QJsonValue &v : it.value()) {
            const QString id = v.toObject().value(QStringLiteral("pattern_id")).toString();
            sawSleep = sawSleep || id == QLatin1String("sleep_call");
            sawNow   = sawNow   || id == QLatin1String("datetime_now");
        }
    EXPECT_TRUE(sawSleep) << "a hit inside the cap is still reported";
    EXPECT_FALSE(sawNow) << "a hit past the 1 MiB cap must not be read";
}

// ANTS-6526 — a brief stamps its token for the recheck rate limit. Those
// stamps leave with the partition the cache evicts, so they never outnumber
// the cached partitions.
TEST(TestAuditPaginationPrePass, Ants6526RecheckStampsFollowTheCache) {
    QList<QTemporaryDir *> dirs;
    for (int i = 0; i < 24; ++i) {
        auto *tmp = new QTemporaryDir;
        ASSERT_TRUE(tmp->isValid());
        dirs << tmp;
        TestAuditEngine::PartitionRequest preq;
        preq.callerCwd  = scaffoldPytestSuite(tmp->path());
        preq.scope      = QStringLiteral("auto");
        preq.dimensions = QStringLiteral("auto");
        preq.chunkSize  = 4;
        const TestAuditEngine::PartitionResult p = TestAuditEngine::partition(preq);
        ASSERT_TRUE(p.ok) << p.error.toStdString();
        TestAuditEngine::BriefRequest breq;
        breq.callerCwd      = preq.callerCwd;
        breq.partitionToken = p.partitionToken;
        breq.chunkId        = p.chunks.first().id;
        ASSERT_TRUE(TestAuditEngine::brief(breq).ok);
    }
    EXPECT_LE(TestAuditEngine::internal::recheckStampCount(), 16)
        << "recheck stamps outlived the partitions the cache evicted";
    qDeleteAll(dirs);
}

// ANTS-6543 — every page shares one token, so the cache must hold the whole
// partition: fetching page 2 used to overwrite page 1's chunks.
TEST(TestAuditPaginationPrePass, Ants6543EarlierPageStillBriefsAfterALaterOne) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = scaffoldPytestSuite(tmp.path());

    TestAuditEngine::PartitionRequest preq;
    preq.callerCwd  = root;
    preq.scope      = QStringLiteral("auto");
    preq.dimensions = QStringLiteral("auto");
    preq.chunkSize  = 4;
    preq.limit      = 1;
    const TestAuditEngine::PartitionResult page1 = TestAuditEngine::partition(preq);
    ASSERT_TRUE(page1.ok) << page1.error.toStdString();
    ASSERT_EQ(page1.chunks.size(), 1);
    preq.offset = 1;
    const TestAuditEngine::PartitionResult page2 = TestAuditEngine::partition(preq);
    ASSERT_TRUE(page2.ok) << page2.error.toStdString();
    ASSERT_EQ(page2.partitionToken, page1.partitionToken);

    TestAuditEngine::BriefRequest breq;
    breq.callerCwd      = root;
    breq.partitionToken = page1.partitionToken;
    breq.chunkId        = page1.chunks.first().id;
    const TestAuditEngine::BriefResult b = TestAuditEngine::brief(breq);
    EXPECT_TRUE(b.ok) << "page 1's chunk is gone after fetching page 2: "
                      << b.error.toStdString();
    EXPECT_FALSE(b.prePassFindings.isEmpty()) << "page 1's pre-pass findings were lost";
}

// ANTS-6626 — brief's byte count measures every field the test_audit_brief
// reply carries but byte_count itself, ok and framework_context included.
TEST(TestAuditPaginationPrePass, Ants6626BriefByteCountCoversTheReply) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = scaffoldPytestSuite(tmp.path());
    TestAuditEngine::PartitionRequest preq;
    preq.callerCwd  = root;
    preq.scope      = QStringLiteral("auto");
    preq.dimensions = QStringLiteral("auto");
    preq.chunkSize  = 4;
    const TestAuditEngine::PartitionResult p = TestAuditEngine::partition(preq);
    ASSERT_TRUE(p.ok) << p.error.toStdString();
    ASSERT_FALSE(p.chunks.isEmpty());

    TestAuditEngine::BriefRequest breq;
    breq.callerCwd      = root;
    breq.partitionToken = p.partitionToken;
    breq.chunkId        = p.chunks.first().id;
    const TestAuditEngine::BriefResult b = TestAuditEngine::brief(breq);
    ASSERT_TRUE(b.ok) << b.error.toStdString();
    ASSERT_FALSE(b.frameworkContext.isEmpty());

    // The keys the test_audit_brief handler (src/mcptoolregistry.cpp) writes.
    QJsonObject reply;
    reply["ok"]                    = true;
    reply["chunk_id"]              = b.chunkId;
    reply["source_paths"]          = QJsonArray::fromStringList(b.sourcePaths);
    reply["dimensions"]            = QJsonArray::fromStringList(b.dimensions);
    reply["framework_context"]     = b.frameworkContext;
    reply["pre_pass_findings"]     = b.prePassFindings;
    reply["prior_false_positives"] = b.priorFalsePositives;
    EXPECT_EQ(b.byteCount, QJsonDocument(reply).toJson(QJsonDocument::Compact).size());
}
