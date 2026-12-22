// ANTS-1247 — feature-conformance test for the `status` filter on
// roadmap_query (MCP tool + IPC verb). Mostly a source-grep harness; the
// schema's status enum is read from a live tools/list (ANTS-6907).
//
// Each INV maps to a // ANTS-1247-INV-N anchor in source.

#include "../../_support/expect.h"

#include <gtest/gtest.h>
#include "claudeintegration.h"
#include "remotecontrol.h"
#include "roadmapparse.h"

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include "../../_support/srcgrep.h"

#include <string>

ANTS_TEST_SCOPE();

namespace {

// ANTS-6907 — roadmap_query's single-value `status` enum, as tools/list sends
// it, so the schema is checked as built rather than as spelled in source.
QStringList roadmapQueryStatusEnum() {
    ClaudeIntegration ci;
    QByteArray line;
    McpReplyChannel out([&line](const QByteArray &l) { line = l; }, [] {},
                        [] { return true; });
    ci.handleMcpLine(R"({"jsonrpc":"2.0","id":1,"method":"tools/list"})", &out);
    const QJsonArray tools = QJsonDocument::fromJson(line).object()
        .value(QStringLiteral("result")).toObject()
        .value(QStringLiteral("tools")).toArray();
    for (const auto &v : tools) {
        const QJsonObject t = v.toObject();
        if (t.value(QStringLiteral("name")).toString() != QLatin1String("roadmap_query"))
            continue;
        const QJsonArray anyOf = t.value(QStringLiteral("inputSchema")).toObject()
            .value(QStringLiteral("properties")).toObject()
            .value(QStringLiteral("status")).toObject()
            .value(QStringLiteral("anyOf")).toArray();
        QStringList words;
        for (const auto &e : anyOf.at(0).toObject().value(QStringLiteral("enum")).toArray())
            words << e.toString();
        return words;
    }
    return {};
}

bool contains(const std::string &hay, const std::string &needle) {
    return hay.find(needle) != std::string::npos;
}

int countOccurrences(const std::string &hay, const std::string &needle) {
    int n = 0;
    for (std::string::size_type p = hay.find(needle); p != std::string::npos;
         p = hay.find(needle, p + needle.size()))
        ++n;
    return n;
}

}  // namespace

TEST(mcp_roadmap_status_filter, Inv1BackCompatSignatureDefaulted) {
    expect_reset();
    const std::string h = ants_test::slurpFile(SRC_REMOTECONTROL_H_PATH);
    // ANTS-1247-INV-1: signature accepts QJsonObject with default {}.
    expect(contains(h, "cmdRoadmapQuery(const QJsonObject &req = {})"),
           "INV-1: cmdRoadmapQuery has `const QJsonObject &req = {}` default param");
    EXPECT_EQ(0, expect_failures());
}

TEST(mcp_roadmap_status_filter, Inv2ActiveFilterSwitch) {
    expect_reset();
    const std::string cpp = ants_test::slurpRemoteControl();
    // ANTS-1247-INV-2: planned + in-progress glyphs, read through the
    // lifecycle table's `active` column (ANTS-7428).
    expect(contains(cpp, "ANTS-1247-INV-2"),
           "INV-2 anchor comment present in remotecontrol.cpp");
    expect(contains(cpp, "(f == QLatin1String(\"active\") && st && st->active)"),
           "INV-2: keepStatus keeps an active glyph under status:active");
    expect(contains(cpp, "QLatin1String(\"active\")"),
           "INV-2: filter == \"active\" branch present");
    EXPECT_EQ(0, expect_failures());
}

TEST(mcp_roadmap_status_filter, Inv3ShippedFilterSwitch) {
    expect_reset();
    const std::string cpp = ants_test::slurpRemoteControl();
    // A lifecycle word keeps its own glyph: "shipped" keeps ✅ (ANTS-7428).
    expect(contains(cpp, "(f == word && word != s)"),
           "INV-3: keepStatus keeps the glyph of a named lifecycle word");
    expect(contains(cpp, "QLatin1String(\"shipped\")"),
           "INV-3: filter == \"shipped\" branch present");
    EXPECT_EQ(0, expect_failures());
}

TEST(mcp_roadmap_status_filter, Inv4CaseInsensitive) {
    expect_reset();
    const std::string cpp = ants_test::slurpRemoteControl();
    // ANTS-1247-INV-4: status parsed with .toLower() canonicalisation.
    expect(contains(cpp, "ANTS-1247-INV-4"),
           "INV-4 anchor comment present");
    expect(contains(cpp, ".toString().toLower()"),
           "INV-4: status arg canonicalised via toLower()");
    EXPECT_EQ(0, expect_failures());
}

TEST(mcp_roadmap_status_filter, Inv5BadStatusError) {
    expect_reset();
    const std::string cpp = ants_test::slurpRemoteControl();
    // ANTS-1247-INV-5: unknown status yields bad_status code.
    expect(contains(cpp, "ANTS-1247-INV-5"),
           "INV-5 anchor comment present");
    expect(contains(cpp, "\"bad_status\""),
           "INV-5: code = bad_status emitted");
    expect(contains(cpp, "unknown status filter"),
           "INV-5: error message names the filter category");
    EXPECT_EQ(0, expect_failures());
}

TEST(mcp_roadmap_status_filter, Inv6CacheInvariantPreserved) {
    expect_reset();
    const std::string cpp = ants_test::slurpRemoteControl();
    // ANTS-1247-INV-6: fresh check preserved; filter takes no part in it.
    // Ants5695FilteredQueriesKeepTheCache covers that a query leaves it held.
    expect(contains(cpp, "ANTS-1247-INV-6"),
           "INV-6 anchor comment present");
    const std::string fresh = ants_test::regionBetween(
        ants_test::stripComments(cpp), "fresh = (rc.m_roadmapCachePath", ";");
    expect(contains(fresh, "kRoadmapCacheTtlMs"),
           "INV-6: TTL constant still drives the fresh check");
    expect(contains(fresh, "m_roadmapCacheMtimeMs"),
           "INV-6: mtime check still drives the fresh check");
    expect(!fresh.empty() && !contains(fresh, "ilter"),
           "INV-6: no filter takes part in the fresh check");
    EXPECT_EQ(0, expect_failures());
}

TEST(mcp_roadmap_status_filter, Inv7FilterEcho) {
    expect_reset();
    const std::string cpp = ants_test::slurpRemoteControl();
    expect(contains(cpp, "ANTS-1247-INV-7"),
           "INV-7 anchor comment present");
    expect(contains(cpp, "out[\"filter\"] = filter"),
           "INV-7: response assembly sets `filter` field");
    EXPECT_EQ(0, expect_failures());
}

TEST(mcp_roadmap_status_filter, Inv8McpInputSchema) {
    expect_reset();
    const std::string ci = ants_test::slurpClaudeIntegration();
    // ANTS-1247-INV-8: tools/list registration declares status enum.
    expect(contains(ci, "ANTS-1247-INV-8"),
           "INV-8 anchor comment present in claudeintegration.cpp");
    EXPECT_EQ(0, expect_failures());
    // ANTS-6907 — the two aggregates, then every lifecycle word and glyph of
    // RoadmapParse::kStatuses, in its order.
    QStringList want{QStringLiteral("all"), QStringLiteral("active")};
    for (const auto &st : RoadmapParse::kStatuses) want << QLatin1String(st.word);
    for (const auto &st : RoadmapParse::kStatuses) want << QString::fromUtf8(st.glyph);
    EXPECT_EQ(roadmapQueryStatusEnum(), want);
}

// ANTS-3400 — the read verb accepts roadmap_log's lifecycle vocabulary
// (planned / in-progress / considered) as first-class status filters and
// echoes the accepted set on refusal.
TEST(mcp_roadmap_status_filter, Ants3400GranularLifecycleFilters) {
    expect_reset();
    const std::string cpp = ants_test::slurpRemoteControl();
    expect(contains(cpp, "ANTS-3400"),
           "ANTS-3400 anchor comment present");
    expect(contains(cpp, "kAcceptedStatusFilters"),
           "ANTS-3400: accepted-status list present");
    expect(contains(cpp, "out[\"accepted\"]"),
           "ANTS-3400: bad_status envelope echoes the accepted set");
    expect(contains(cpp, "QLatin1String(\"in-progress\")"),
           "ANTS-3400: in-progress granular filter branch present");
    // ANTS-6215 — the lifecycle words, considered among them, come from
    // RoadmapParse::kStatuses through rcStatusWords().
    expect(contains(cpp, "QStringLiteral(\"active\")} + rcStatusWords()"),
           "ANTS-3400: the accepted set takes every lifecycle word, considered included");
    expect(contains(cpp, "sectionFilter"),
           "ANTS-3400: section_index collapses granular names to aggregate");
    // The schema offers the granular values.
    const QStringList schema = roadmapQueryStatusEnum();
    EXPECT_TRUE(schema.contains(QStringLiteral("planned"))) << "ANTS-3400";
    EXPECT_TRUE(schema.contains(QStringLiteral("considered"))) << "ANTS-3400";
    EXPECT_EQ(0, expect_failures());
}

// ANTS-3408 — the granular planned/in-progress/considered arms must reach
// BOTH emission branches (section= and full-file/no-section). ANTS-3400
// added them to the section branch only; the full-file branch iterating
// m_roadmapCacheBullets silently returned 0 for a granular filter without a
// `section` arg (Contact_List feedback 2026-07-01). ANTS-5376 moved the arms
// into one predicate, keepStatus, that both branches call — so the check is
// now that both call sites exist. Behaviour on both branches is locked by
// RoadmapQueryStatusHint.Inv6GranularFilterOnBothPaths.
TEST(mcp_roadmap_status_filter, Ants3408GranularFiltersInBothBranches) {
    expect_reset();
    const std::string cpp = ants_test::slurpRemoteControl();
    expect(countOccurrences(cpp, "keepStatus(s)") >= 2,
           "ANTS-3408: both emission branches call the shared status predicate");
    // ANTS-6215 — one arm matches each lifecycle word to its own glyph.
    expect(contains(cpp, "(f == word && word != s)"),
           "ANTS-3408: the predicate carries the lifecycle-word arm, considered included");
    expect(contains(cpp, "ANTS-3408"),
           "ANTS-3408 anchor comment present");
    EXPECT_EQ(0, expect_failures());
}

// ANTS-3402 — targeted id/ids fetch may raise the body cap via
// max_body_bytes; list emission stays at the 2000 cap.
TEST(mcp_roadmap_status_filter, Ants3402TargetedBodyCap) {
    expect_reset();
    const std::string cpp = ants_test::slurpRemoteControl();
    expect(contains(cpp, "kRoadmapQueryBodyStoreCap"),
           "ANTS-3402: enlarged cache store cap present");
    expect(contains(cpp, "rcCapBodyFields"),
           "ANTS-3402: emission-time re-truncation helper present");
    expect(contains(cpp, "idBodyCap"),
           "ANTS-3402: id/ids path honours max_body_bytes");
    const std::string ci = ants_test::slurpClaudeIntegration();
    expect(contains(ci, "max_body_bytes"),
           "ANTS-3402: max_body_bytes schema property declared");
    EXPECT_EQ(0, expect_failures());
}

TEST(mcp_roadmap_status_filter, Inv9McpDispatchExtractsStatus) {
    expect_reset();
    // ANTS-3422 — the roadmap_query provider was migrated from a
    // hand-maintained per-arg forward lambda to a verbatim rcDelegate
    // forward that passes the whole args object to cmdRoadmapQuery, so
    // `status` (INV-9) reaches the handler by construction.
    const std::string mw = ants_test::slurpMainWindow();
    expect(contains(mw, "registerToolProvider(\"roadmap_query\""),
           "ANTS-1253: roadmap_query registered via registerToolProvider");
    expect(contains(mw, "rcDelegate(rc, &RemoteControl::cmdRoadmapQuery)"),
           "ANTS-3422: roadmap_query forwards status (and every arg) verbatim");
    expect(contains(mw, "ANTS-3422"),
           "INV-9: ANTS-3422 verbatim-forward anchor present");
    EXPECT_EQ(0, expect_failures());
}

TEST(mcp_roadmap_status_filter, Inv10CountPostFilter) {
    expect_reset();
    const std::string cpp = ants_test::slurpRemoteControl();
    expect(contains(cpp, "ANTS-1247-INV-10"),
           "INV-10 anchor comment present");
    // ANTS-1436 — count is now post-PAGINATION (page.slice.size()),
    // which equals filtered.size() when no pagination applies.
    // INV-10's intent ("count reflects what was actually emitted in
    // bullets[], not the cache size") is preserved; the literal
    // changed from `filtered.size()` to `page.slice.size()`.
    expect(contains(cpp, "out[\"count\"] = page.slice.size()"),
           "INV-10: count uses page.slice.size() (post-pagination), "
           "not cached.size()");
    EXPECT_EQ(0, expect_failures());
}

TEST(mcp_roadmap_status_filter, Inv11ErrorMessageHygiene) {
    expect_reset();
    const std::string cpp = ants_test::slurpRemoteControl();
    expect(contains(cpp, "ANTS-1247-INV-11"),
           "INV-11 anchor comment present");
    // ANTS-6240 — the cap and the '?' substitution live in sanitiseEcho,
    // whose behaviour McpColdEyes.EchoHygieneMatchesInv11 tests.
    expect(contains(cpp, "sanitiseEcho(unknownStatus)"),
           "INV-11: status echo goes through sanitiseEcho");
    EXPECT_EQ(0, expect_failures());
}

// ANTS-5695 — the emoji the rendered roadmap shows mean the same as the
// names. Groundwork passed "🚧" and paid a bad_status retry.
TEST(mcp_roadmap_status_filter, Ants5695EmojiStatusMeansItsName) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    {
        QFile f(QDir(tmp.path()).filePath(QStringLiteral("ROADMAP.md")));
        ASSERT_TRUE(f.open(QIODevice::WriteOnly));
        f.write("# Roadmap\n\n## Work\n\n"
                "- \xF0\x9F\x93\x8B [ANTS-9101] **Planned.**\n"
                "- \xF0\x9F\x9A\xA7 [ANTS-9102] **In progress.**\n"
                "- \xE2\x9C\x85 [ANTS-9103] **Shipped.**\n"
                "- \xF0\x9F\x92\xAD [ANTS-9104] **Considered.**\n"
                "- \xF0\x9F\x9A\xAB [ANTS-9105] **Dropped.**\n");
    }
    const auto ids = [&tmp](const QJsonValue &status) {
        RemoteControl rc(nullptr);
        QJsonObject req;
        req[QStringLiteral("caller_cwd")] = tmp.path();
        req[QStringLiteral("status")] = status;
        const QJsonObject o = rc.cmdRoadmapQuery(req).object();
        QStringList out;
        if (!o.value(QStringLiteral("ok")).toBool())
            out << QStringLiteral("refused: ") + o.value(QStringLiteral("code")).toString();
        for (const auto &v : o.value(QStringLiteral("bullets")).toArray())
            out << v.toObject().value(QStringLiteral("id")).toString();
        return out;
    };
    const struct { const char *emoji; const char *id; } cases[] = {
        {"\xF0\x9F\x93\x8B", "ANTS-9101"}, {"\xF0\x9F\x9A\xA7", "ANTS-9102"},
        {"\xE2\x9C\x85", "ANTS-9103"},     {"\xF0\x9F\x92\xAD", "ANTS-9104"},
        {"\xF0\x9F\x9A\xAB", "ANTS-9105"}};
    for (const auto &c : cases)
        EXPECT_EQ(ids(QString::fromUtf8(c.emoji)), QStringList{QString::fromLatin1(c.id)})
            << "status " << c.emoji;
    // With the variation selector some keyboards add, and inside an array.
    EXPECT_EQ(ids(QString::fromUtf8("\xE2\x9C\x85\xEF\xB8\x8F")),
              QStringList{QStringLiteral("ANTS-9103")});
    EXPECT_EQ(ids(QJsonArray{QString::fromUtf8("\xF0\x9F\x93\x8B"),
                             QStringLiteral("in-progress")}),
              (QStringList{QStringLiteral("ANTS-9101"), QStringLiteral("ANTS-9102")}));
}

// ANTS-1247 INV-4, 5, 6, 7 and 10, run against a seeded roadmap.
TEST(mcp_roadmap_status_filter, Ants5695FilteredQueriesKeepTheCache) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    {
        QFile f(QDir(tmp.path()).filePath(QStringLiteral("ROADMAP.md")));
        ASSERT_TRUE(f.open(QIODevice::WriteOnly));
        f.write("# Roadmap\n\n## Work\n\n"
                "- \xF0\x9F\x93\x8B [ANTS-9101] **Planned.**\n"
                "- \xE2\x9C\x85 [ANTS-9103] **Shipped.**\n");
    }
    RemoteControl rc(nullptr);
    const auto query = [&](const char *status) {
        QJsonObject req;
        req[QStringLiteral("caller_cwd")] = tmp.path();
        req[QStringLiteral("status")] = QString::fromLatin1(status);
        return rc.cmdRoadmapQuery(req).object();
    };
    // INV-4 / INV-7 / INV-10 — any case, echoed lowercase, counted as sent.
    const QJsonObject shipped = query("SHIPPED");
    ASSERT_TRUE(shipped.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(shipped).toJson().toStdString();
    const QJsonArray bullets = shipped.value(QStringLiteral("bullets")).toArray();
    ASSERT_EQ(bullets.size(), 1);
    EXPECT_EQ(bullets.at(0).toObject().value(QStringLiteral("id")).toString(),
              QStringLiteral("ANTS-9103"));
    EXPECT_EQ(shipped.value(QStringLiteral("filter")).toString(), QStringLiteral("shipped"));
    EXPECT_EQ(shipped.value(QStringLiteral("count")).toInt(), 1);
    ASSERT_TRUE(rc.roadmapCacheHeldForTest()) << "the query cached nothing";
    // INV-6 — a second filter does not drop the cache.
    EXPECT_TRUE(query("active").value(QStringLiteral("ok")).toBool());
    EXPECT_TRUE(rc.roadmapCacheHeldForTest()) << "a filtered query dropped the cache";
    // INV-5 — a refused filter leaves it alone.
    EXPECT_EQ(query("bogus").value(QStringLiteral("code")).toString(),
              QStringLiteral("bad_status"));
    EXPECT_TRUE(rc.roadmapCacheHeldForTest()) << "a refused filter dropped the cache";
}
