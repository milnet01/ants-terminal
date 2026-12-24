// ANTS-1436 — pagination + auto-truncate feature test.
// Pure-function tests on PaginationEngine::pageBullets +
// source-scrape on cmdRoadmapQuery wiring.

#include "../../_support/expect.h"
#include "mcpspill.h"
#include "paginationengine.h"
#include "remotecontrol.h"

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QString>
#include <QFile>
#include <QTemporaryDir>

#include <string>

ANTS_TEST_SCOPE();

namespace {


bool contains(const std::string &hay, const std::string &needle) {
    return hay.find(needle) != std::string::npos;
}

// Build N synthetic bullet objects of ~120 B each so they fit comfortably
// under the soft cap individually but a long array breaches it.
QJsonArray makeBullets(int n, int payloadBytes = 100) {
    QJsonArray arr;
    const QString pad(payloadBytes, QLatin1Char('x'));
    for (int i = 0; i < n; ++i) {
        QJsonObject o;
        o["id"]       = QStringLiteral("ANTS-%1").arg(i, 4, 10,
                                                       QLatin1Char('0'));
        o["status"]   = QStringLiteral("📋");
        o["headline"] = pad;
        o["kind"]     = QStringLiteral("test");
        o["lanes"]    = QJsonArray();
        arr.append(o);
    }
    return arr;
}


// Three planned and two shipped bullets, queried through the live verb.
QJsonObject liveQuery(const QJsonObject &extra) {
    QTemporaryDir tmp;
    QFile f(tmp.filePath(QStringLiteral("ROADMAP.md")));
    if (!f.open(QIODevice::WriteOnly)) return {};
    f.write("# Roadmap\n\n## Work\n\n"
            "- \xF0\x9F\x93\x8B [ANTS-9301] **One.**\n"
            "- \xF0\x9F\x93\x8B [ANTS-9302] **Two.**\n"
            "- \xF0\x9F\x93\x8B [ANTS-9303] **Three.**\n"
            "- \xE2\x9C\x85 [ANTS-9304] **Four.**\n"
            "- \xE2\x9C\x85 [ANTS-9305] **Five.**\n");
    f.close();
    RemoteControl rc(nullptr);
    QJsonObject req = extra;
    req[QStringLiteral("caller_cwd")] = tmp.path();
    return rc.cmdRoadmapQuery(req).object();
}

// Puts the process-wide offload settings back; the default is off.
struct OffloadRestore {
    const bool enabled = mcp::offloadDefault();
    const int threshold = mcp::offloadThresholdBytes();
    const int head = mcp::offloadHeadBytes();
    ~OffloadRestore() { mcp::setOffloadConfig(enabled, threshold, head); }
};

}  // namespace

// INV-1 / engine — small array, no caller args, no truncation.
TEST(roadmap_query_pagination, Inv1SmallArrayNoTruncation) {
    const auto arr = makeBullets(5);
    const auto r = PaginationEngine::pageBullets(arr, 0, -1);
    EXPECT_EQ(r.slice.size(), 5);
    EXPECT_EQ(r.offset, 0);
    EXPECT_EQ(r.total, 5);
    EXPECT_FALSE(r.truncated);
    EXPECT_EQ(r.nextOffset, -1);
    EXPECT_FALSE(PaginationEngine::shouldEmitPaginationFields(
        /*offset*/false, /*limit*/false, r.truncated));
}

// INV-2 — explicit limit echoes back.
TEST(roadmap_query_pagination, Inv2ExplicitLimitEchoes) {
    const auto arr = makeBullets(100);
    const auto r = PaginationEngine::pageBullets(arr, 10, 20);
    EXPECT_EQ(r.slice.size(), 20);
    EXPECT_EQ(r.offset, 10);
    EXPECT_EQ(r.limit, 20);
    EXPECT_EQ(r.total, 100);
    EXPECT_TRUE(r.truncated);  // 10+20 = 30 < 100
    EXPECT_EQ(r.nextOffset, 30);
}

// INV-3 — large filtered + no caller limit triggers auto-truncate.
TEST(roadmap_query_pagination, Inv3AutoTruncateOnLargeFiltered) {
    // 500 bullets at ~120 B each = ~60 KB, well over 20 KB cap.
    const auto arr = makeBullets(500);
    const auto r = PaginationEngine::pageBullets(arr, 0, -1);
    EXPECT_LT(r.slice.size(), arr.size());
    EXPECT_TRUE(r.truncated);
    EXPECT_GT(r.nextOffset, 0);
    EXPECT_LT(r.nextOffset, 500);
    // The serialized slice should fit under the cap.
    const auto bytes = QJsonDocument(r.slice).toJson(QJsonDocument::Compact).size();
    EXPECT_LE(bytes, PaginationEngine::kSoftCapBytes
                  - PaginationEngine::kEnvelopeOverheadBytes);
}

// INV-4 — next_offset = offset + slice.length.
TEST(roadmap_query_pagination, Inv4NextOffsetAdvances) {
    const auto arr = makeBullets(50);
    const auto r = PaginationEngine::pageBullets(arr, 5, 10);
    ASSERT_TRUE(r.truncated);
    EXPECT_EQ(r.nextOffset, r.offset + r.slice.size());
}

// INV-5 — offset past end returns empty.
TEST(roadmap_query_pagination, Inv5OffsetPastEndEmpty) {
    const auto arr = makeBullets(10);
    const auto r = PaginationEngine::pageBullets(arr, 100, 5);
    EXPECT_EQ(r.slice.size(), 0);
    EXPECT_EQ(r.offset, 10);  // clamped to total
    EXPECT_EQ(r.total, 10);
    EXPECT_FALSE(r.truncated);
    EXPECT_EQ(r.nextOffset, -1);
}

// INV-9 (ANTS-5651) — an explicit limit is a cap: the limit-bounded page is
// cut to the soft cap like the auto path, with truncated/next_offset, and
// keeps the caller's limit in the echo. Before ANTS-5651 the 400 rows here
// (~70 KB) came back whole and the dispatch offloaded them.
TEST(roadmap_query_pagination, Inv9ExplicitLimitCutToSoftCap) {
    const OffloadRestore restore;
    mcp::setOffloadConfig(true, 16384, 2048);
    const int budget = PaginationEngine::softCapBytes()
                     - PaginationEngine::kEnvelopeOverheadBytes;
    const auto arr = makeBullets(450);
    bool projected = false;
    const auto r = PaginationEngine::pageBullets(
        arr, 0, 400, [&](QJsonArray &) { projected = true; });
    EXPECT_GE(r.slice.size(), 1);
    EXPECT_LT(r.slice.size(), 400);
    EXPECT_EQ(r.limit, 400);
    EXPECT_TRUE(r.truncated);
    EXPECT_EQ(r.nextOffset, r.slice.size());
    EXPECT_LE(QJsonDocument(r.slice).toJson(QJsonDocument::Compact).size(),
              budget);
    EXPECT_FALSE(r.downshifted);   // the lean downshift stays auto-path only
    EXPECT_FALSE(projected);
}

// INV-9 — the cut measures from `offset`, not from the start of the list.
TEST(roadmap_query_pagination, Inv9ExplicitLimitCutFromOffset) {
    const OffloadRestore restore;
    mcp::setOffloadConfig(true, 16384, 2048);
    const auto arr = makeBullets(450);
    const auto r = PaginationEngine::pageBullets(arr, 100, 400);
    ASSERT_GE(r.slice.size(), 1);
    EXPECT_LT(r.slice.size(), 400);
    EXPECT_EQ(r.slice.at(0).toObject().value("id").toString(),
              QStringLiteral("ANTS-0100"));
    EXPECT_TRUE(r.truncated);
    EXPECT_EQ(r.nextOffset, 100 + r.slice.size());
}

// INV-9 — a row larger than the budget still comes back alone (ANTS-5103's
// floor), so next_offset always advances.
TEST(roadmap_query_pagination, Inv9ExplicitLimitKeepsOneOversizedRow) {
    const auto arr = makeBullets(3, /*payloadBytes*/30000);
    const auto r = PaginationEngine::pageBullets(arr, 0, 2);
    EXPECT_EQ(r.slice.size(), 1);
    EXPECT_TRUE(r.truncated);
    EXPECT_EQ(r.nextOffset, 1);
}

// INV-9 clamp — limit above 500 is clamped to 500. Rows small enough that
// 500 fit under the byte cut, so the clamp is what bounds the page.
TEST(roadmap_query_pagination, Inv9LimitClampedTo500) {
    const OffloadRestore restore;
    mcp::setOffloadConfig(true, 16384, 2048);
    QJsonArray arr;
    for (int i = 0; i < 600; ++i) arr.append(i % 10);
    const auto r = PaginationEngine::pageBullets(arr, 0, 9999);
    EXPECT_EQ(r.limit, PaginationEngine::kMaxLimit);
    EXPECT_EQ(r.slice.size(), PaginationEngine::kMaxLimit);
    EXPECT_TRUE(r.truncated);
    EXPECT_EQ(r.nextOffset, PaginationEngine::kMaxLimit);
}

// INV-12 (ANTS-5571) — the auto-sized page fits under the live offload
// threshold. A ~18 KB list sat between the 16 KB default threshold and the
// 20 KB soft cap, so the engine kept it whole and the dispatch offloaded it.
TEST(roadmap_query_pagination, Inv12AutoPageFitsUnderOffloadThreshold) {
    const auto arr = makeBullets(105);   // ~18 KB compact
    const auto fullBytes = QJsonDocument(arr).toJson(QJsonDocument::Compact).size();
    ASSERT_GT(fullBytes, 16384);
    ASSERT_LT(fullBytes, PaginationEngine::kSoftCapBytes
                             - PaginationEngine::kEnvelopeOverheadBytes);

    const OffloadRestore restore;
    mcp::setOffloadConfig(true, 16384, 2048);
    const auto r = PaginationEngine::pageBullets(arr, 0, -1);
    EXPECT_TRUE(r.truncated);
    const auto bytes = QJsonDocument(r.slice).toJson(QJsonDocument::Compact).size();
    EXPECT_LE(bytes + PaginationEngine::kEnvelopeOverheadBytes
                  + PaginationEngine::kOffloadMarginBytes, 16384);

    // A threshold above the soft cap leaves the soft cap in force.
    mcp::setOffloadConfig(true, 1048576, 2048);
    EXPECT_EQ(PaginationEngine::softCapBytes(), PaginationEngine::kSoftCapBytes);
    EXPECT_FALSE(PaginationEngine::pageBullets(arr, 0, -1).truncated);

    mcp::setOffloadConfig(true, 16384, 2048);   // back to the defaults
}

// Edge — single bullet that exceeds budget on its own.
TEST(roadmap_query_pagination, EdgePathologicalBullet) {
    // One bullet with a payload larger than the cap.
    const auto arr = makeBullets(1, /*payloadBytes*/30000);
    const auto r = PaginationEngine::pageBullets(arr, 0, -1);
    // ANTS-5103 — the page carries the oversized bullet rather than none.
    // An empty page reported next_offset == offset, and a caller following
    // next_offset asked for the same page forever.
    EXPECT_EQ(r.slice.size(), 1);
    EXPECT_FALSE(r.truncated);
    EXPECT_EQ(r.nextOffset, -1);
}

// Empty input returns empty slice; no truncation.
TEST(roadmap_query_pagination, EmptyArrayNoTruncation) {
    const QJsonArray arr;
    const auto r = PaginationEngine::pageBullets(arr, 0, -1);
    EXPECT_EQ(r.slice.size(), 0);
    EXPECT_EQ(r.total, 0);
    EXPECT_FALSE(r.truncated);
}

// Source-scrape — INV-8 bad_args + dispatch + helper call sites.
TEST(roadmap_query_pagination, Inv8BadArgsAnchors) {
    expect_reset();
    const std::string cpp = ants_test::slurpRemoteControl();
    expect(contains(cpp, "ANTS-1436-INV-8"),
           "INV-8: bad_args anchor present in cmdRoadmapQuery");
    expect(contains(cpp, "offset must be a non-negative integer"),
           "INV-8: bad_args message for offset");
    expect(contains(cpp, "limit must be a positive integer"),
           "INV-8: bad_args message for limit");
    const struct { const char *key; QJsonValue value; } bad[] = {
        {"limit", 0}, {"limit", QStringLiteral("bar")}, {"offset", -1}};
    for (const auto &c : bad) {
        const QJsonObject r = liveQuery({{QLatin1String(c.key), c.value}});
        EXPECT_EQ(r.value(QStringLiteral("code")).toString(),
                  QStringLiteral("bad_args"))
            << c.key;
    }
    EXPECT_EQ(0, expect_failures());
}

// INV-6 (ANTS-1729) — section_index now ACCEPTS offset/limit and
// paginates the sections[] array (superseding the ANTS-1436-INV-6
// rejection). The refusal message must be GONE and the section_index
// branch must route through the pagination helper.
TEST(roadmap_query_pagination, Inv6SectionIndexPaginates) {
    expect_reset();
    const std::string cpp = ants_test::slurpRemoteControl();
    expect(!contains(cpp, "section_index mode does not accept offset/limit"),
           "INV-6: the old section_index+offset/limit refusal is removed "
           "(ANTS-1729 enables pagination)");
    expect(contains(cpp, "ANTS-1729"),
           "INV-6: ANTS-1729 pagination anchor present in the "
           "section_index branch");
    EXPECT_EQ(0, expect_failures());
}

// INV-11 — PaginationEngine::pageBullets called from exactly four
// sites in remotecontrol.cpp: two in cmdRoadmapQuery (the bullet tail
// the section and full-file arms share, ANTS-6129, + section_index
// sections[], ANTS-1729) and three in cmdChangelogQuery (entries,
// version_index, ANTS-3533, and the word search's matches).
TEST(roadmap_query_pagination, Inv11HelperCallSiteCount) {
    expect_reset();
    const std::string cpp = ants_test::slurpRemoteControl();
    size_t count = 0;
    size_t pos = 0;
    const std::string needle = "PaginationEngine::pageBullets(";
    while ((pos = cpp.find(needle, pos)) != std::string::npos) {
        ++count;
        pos += needle.size();
    }
    expect(count == 5,
           "INV-11: PaginationEngine::pageBullets must be called "
           "exactly 5 times in remotecontrol.cpp (2 in cmdRoadmapQuery + "
           "3 in cmdChangelogQuery). If you added another emission "
           "branch, wire it through the helper too.");
    // ANTS-6129 — one shared bullet tail, called from both arms.
    expect(contains(cpp, "emitBulletPage(filtered, counts, /*inSection=*/true);") &&
           contains(cpp, "emitBulletPage(filtered, counts, /*inSection=*/false);"),
           "the section and full-file arms both call emitBulletPage");
    EXPECT_EQ(0, expect_failures());
}

// Schema — offset/limit props advertised on roadmap_query tool.
TEST(roadmap_query_pagination, SchemaPaginationPropsAdvertised) {
    expect_reset();
    const std::string cpp = ants_test::slurpClaudeIntegration();
    expect(contains(cpp, "ANTS-1436 — offset/limit"),
           "schema: ANTS-1436 anchor in claudeintegration");
    expect(contains(cpp, "props[\"offset\"] = offsetProp"),
           "schema: offset property registered");
    expect(contains(cpp, "props[\"limit\"] = limitProp"),
           "schema: limit property registered");
    EXPECT_EQ(0, expect_failures());
}

// ANTS-7829 — a page the byte budget cut short of the caller's limit says
// so: 500 asked, 86 back, and only truncated/next_offset to show for it read
// as the limit being ignored.
TEST(roadmap_query_pagination, Ants7829ShortPageSaysWhy) {
    const OffloadRestore restore;
    mcp::setOffloadConfig(true, 16384, 2048);
    const auto arr = makeBullets(450);
    const auto cut = PaginationEngine::pageBullets(arr, 0, 400);
    ASSERT_LT(cut.slice.size(), 400);
    const QString why = PaginationEngine::shortPageReason(cut);
    EXPECT_TRUE(why.contains(QStringLiteral("offset:%1").arg(cut.nextOffset)))
        << why.toStdString();
    EXPECT_TRUE(why.contains(QStringLiteral("400"))) << why.toStdString();

    // The limit ended this page, not the budget: nothing to explain.
    const auto byLimit = PaginationEngine::pageBullets(arr, 0, 5);
    ASSERT_TRUE(byLimit.truncated);
    EXPECT_TRUE(PaginationEngine::shortPageReason(byLimit).isEmpty());

    // Through the verb: headline_only with limit:500 on a roadmap too big
    // for one page.
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    QByteArray md("# Roadmap\n\n## Work\n\n");
    for (int i = 0; i < 600; ++i)
        md += "- \xF0\x9F\x93\x8B [ANTS-" + QByteArray::number(8000 + i) + "] **"
              + QByteArray(120, 'h') + ".**\n";
    QFile f(tmp.path() + QStringLiteral("/ROADMAP") + QStringLiteral(".md"));
    ASSERT_TRUE(f.open(QIODevice::WriteOnly));
    f.write(md);
    f.close();
    QJsonObject req;
    req[QStringLiteral("caller_cwd")] = tmp.path();
    req[QStringLiteral("mode")]       = QStringLiteral("headline_only");
    req[QStringLiteral("limit")]      = 500;
    RemoteControl rc(nullptr);
    const QJsonObject o = rc.cmdRoadmapQuery(req).object();
    ASSERT_TRUE(o.value(QStringLiteral("ok")).toBool());
    ASSERT_LT(o.value(QStringLiteral("count")).toInt(), 500);
    EXPECT_TRUE(o.value(QStringLiteral("page_reason")).toString().contains(
        QStringLiteral("offset:%1").arg(o.value(QStringLiteral("next_offset")).toInt())))
        << QJsonDocument(o).toJson().left(600).constData();
}

// ANTS-8011 — a caller that wants a long list in one call says offload:false:
// the page then runs to kWidePageBytes, and the default page's reason says so.
TEST(roadmap_query_pagination, Ants8011OffloadFalseWidensThePage) {
    const OffloadRestore restore;
    mcp::setOffloadConfig(true, 16384, 2048);
    using namespace PaginationEngine;
    const QString limit = QStringLiteral("limit"), offload = QStringLiteral("offload");
    EXPECT_EQ(pageCapBytes({{limit, 400}}), softCapBytes());
    EXPECT_EQ(pageCapBytes({{offload, false}}), softCapBytes()) << "no limit, no wide page";
    EXPECT_EQ(pageCapBytes({{limit, 400}, {offload, true}}), softCapBytes());
    EXPECT_EQ(pageCapBytes({{limit, 400}, {offload, false}}), kWidePageBytes);

    const auto arr = makeBullets(600);   // ~100 KB compact
    const auto narrow = pageBullets(arr, 0, 500);
    const auto wide   = pageBullets(arr, 0, 500, {}, kWidePageBytes);
    EXPECT_GT(wide.slice.size(), 3 * narrow.slice.size());
    EXPECT_LE(QJsonDocument(wide.slice).toJson(QJsonDocument::Compact).size(), kWidePageBytes);
    EXPECT_TRUE(shortPageReason(narrow).contains(QStringLiteral("offload:false")));
    EXPECT_FALSE(shortPageReason(wide).contains(QStringLiteral("offload:false")));
    // Both paged verbs declare it: a client does not send an undeclared argument.
    const std::string schemas = ants_test::slurpClaudeIntegration();
    EXPECT_TRUE(contains(schemas, "props[\"offload\"] = makeOffloadProp();"));
    EXPECT_TRUE(contains(schemas, "cqProps[\"offload\"]      = makeOffloadProp();"));

    // Through the verb.
    QTemporaryDir tmp;
    QFile f(tmp.filePath(QStringLiteral("ROADMAP.md")));
    ASSERT_TRUE(f.open(QIODevice::WriteOnly));
    f.write("# Roadmap\n\n## Work\n\n");
    for (int i = 0; i < 300; ++i)
        f.write("- \xF0\x9F\x93\x8B [ANTS-" + QByteArray::number(8000 + i) + "] **"
                + QByteArray(100, 'h') + ".**\n");
    f.close();
    RemoteControl rc(nullptr);
    const auto rowsWith = [&](bool offloadArg) {
        return rc.cmdRoadmapQuery({{QStringLiteral("caller_cwd"), tmp.path()},
                                   {limit, 500}, {offload, offloadArg},
                                   {QStringLiteral("mode"), QStringLiteral("headline_only")}})
            .object().value(QStringLiteral("count")).toInt();
    };
    EXPECT_EQ(rowsWith(false), 300);
    EXPECT_LT(rowsWith(true), 300);
}

// `total` counts the rows the filter kept, not the roadmap's.
TEST(roadmap_query_pagination, TotalCountsFilteredRows) {
    const QJsonObject r = liveQuery({{QStringLiteral("status"),
                                      QStringLiteral("planned")},
                                     {QStringLiteral("limit"), 1}});
    ASSERT_TRUE(r.value(QStringLiteral("ok")).toBool());
    EXPECT_EQ(r.value(QStringLiteral("total")).toInt(), 3);
    EXPECT_EQ(r.value(QStringLiteral("count")).toInt(), 1);
}
