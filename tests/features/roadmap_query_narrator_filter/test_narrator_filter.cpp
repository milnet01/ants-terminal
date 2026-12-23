// ANTS-1425 — feature-conformance test for the narrator-bullet
// filter v2. Source-scrape style matching the sibling ANTS-1398 test.

#include "../../_support/expect.h"
#include "../../_support/srcgrep.h"

#include <gtest/gtest.h>
#include "remotecontrol.h"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>

#include <string>

ANTS_TEST_SCOPE();

namespace {


bool contains(const std::string &hay, const std::string &needle) {
    return hay.find(needle) != std::string::npos;
}


// A rollup (status emoji only), a narrator (prose, no id) and a real item.
QJsonObject liveQuery(const QJsonObject &extra) {
    QTemporaryDir tmp;
    QFile f(tmp.filePath(QStringLiteral("ROADMAP.md")));
    if (!f.open(QIODevice::WriteOnly)) return {};
    f.write("# Roadmap\n\n## Work\n\n"
            "- \xF0\x9F\x93\x8B\n"
            "- \xF0\x9F\x93\x8B **Trust-model gaps in IPC sockets.**\n"
            "- \xF0\x9F\x93\x8B [ANTS-9201] **A real item.**\n"
            "  Kind: fix.\n");
    f.close();
    RemoteControl rc(nullptr);
    QJsonObject req = extra;
    req[QStringLiteral("caller_cwd")] = tmp.path();
    return rc.cmdRoadmapQuery(req).object();
}

// Unnumbered rows in the reply: rollups have no headline, narrators have one.
int unnumbered(const QJsonObject &resp, bool narrator) {
    int n = 0;
    for (const auto &v : resp.value(QStringLiteral("bullets")).toArray()) {
        const QJsonObject o = v.toObject();
        if (o.value(QStringLiteral("id")).toString().isEmpty()
            && o.value(QStringLiteral("headline_oneline")).toString().isEmpty() != narrator)
            ++n;
    }
    return n;
}

}  // namespace

// INV-1 — opt-in arg read from req with default false.
TEST(roadmap_query_narrator_filter, Inv1OptInArgReadFromReq) {
    expect_reset();
    const std::string cpp = ants_test::slurpRemoteControl();
    expect(contains(cpp, "include_narrator_bullets"),
           "INV-1: cmdRoadmapQuery reads include_narrator_bullets "
           "from req");
    expect(contains(cpp, "hasIncludeNarratorsArg"),
           "INV-1: hasIncludeNarratorsArg flag tracks whether the "
           "caller explicitly set the opt-in");
    expect(contains(cpp, "ANTS-1425"),
           "INV-1: ANTS-1425 anchor present");
    EXPECT_EQ(0, expect_failures());
}

// INV-2 — narrator predicate is the empty-id + non-empty-headline
// complement of the rollup predicate.
TEST(roadmap_query_narrator_filter, Inv2NarratorPredicate) {
    expect_reset();
    const std::string cpp = ants_test::slurpRemoteControl();
    expect(contains(cpp, "isNarratorBullet"),
           "INV-2: isNarratorBullet predicate present");
    // The predicate must check `id.isEmpty() && !headline.isEmpty()`
    // as the disjoint complement of isRollupBullet.
    expect(contains(cpp, "!o.value(QStringLiteral(\"headline\"))"),
           "INV-2: narrator predicate inverts the headline check vs "
           "rollup predicate");
    EXPECT_EQ(0, expect_failures());
}

// INV-3 — single drop helper composes both opt-ins.
TEST(roadmap_query_narrator_filter, Inv3SingleDropHelper) {
    expect_reset();
    const std::string cpp = ants_test::slurpRemoteControl();
    expect(contains(cpp, "shouldDropUnnumbered"),
           "INV-3: shouldDropUnnumbered helper unifies the two "
           "predicates so the filter loops have one call site");
    EXPECT_EQ(0, expect_failures());
}

// INV-4 — schema advertises the new property.
TEST(roadmap_query_narrator_filter, Inv4SchemaAdvertises) {
    expect_reset();
    const std::string ci = ants_test::slurpClaudeIntegration();
    const std::string cpp = ants_test::mcpToolDescriptor(ci, "roadmap_query");
    expect(contains(cpp, "include_narrator_bullets"),
           "INV-4: claudeintegration's tools/list descriptor "
           "advertises include_narrator_bullets");
    expect(contains(cpp, "ANTS-1425"),
           "INV-4: schema-block ANTS-1425 anchor present");
    EXPECT_EQ(0, expect_failures());
}

// INV-5 — dispatch forwards the arg. ANTS-3422 replaced the per-arg
// forward with a verbatim `rcDelegate` forward that passes the whole
// args object to cmdRoadmapQuery, so include_narrator_bullets reaches
// the handler by construction.
TEST(roadmap_query_narrator_filter, Inv5DispatchForwards) {
    expect_reset();
    const std::string cpp = ants_test::slurpMainWindow();
    expect(contains(cpp, "rcDelegate(rc, &RemoteControl::cmdRoadmapQuery)"),
           "INV-5: roadmap_query registered via the verbatim rcDelegate "
           "forward, so include_narrator_bullets reaches the handler");
    expect(contains(cpp, "ANTS-3422"),
           "INV-5: ANTS-3422 verbatim-forward anchor present");
    EXPECT_EQ(0, expect_failures());
}

// INV-6 — echo only when caller set it.
TEST(roadmap_query_narrator_filter, Inv6EchoOnlyWhenSet) {
    expect_reset();
    const std::string cpp = ants_test::slurpRemoteControl();
    // The echo site must guard on hasIncludeNarratorsArg. ANTS-6129 — the
    // section-mode and full-file arms share one tail, so one site serves
    // both. ANTS-2067 — normalise whitespace so the needle does not pin the
    // site's indentation.
    const std::string squashed = ants_test::squashWhitespace(cpp);
    const std::size_t guarded = ants_test::countOccurrences(
        squashed,
        "if (hasIncludeNarratorsArg) { "
        "out[\"include_narrator_bullets\"]");
    expect(guarded == 1,
           "INV-6: the shared narrator-echo site must guard on "
           "hasIncludeNarratorsArg");
    // ANTS-6129 — one shared bullet tail, called from both arms.
    expect(contains(cpp, "emitBulletPage(filtered, counts, /*inSection=*/true);") &&
           contains(cpp, "emitBulletPage(filtered, counts, /*inSection=*/false);"),
           "the section and full-file arms both call emitBulletPage");
    EXPECT_EQ(0, expect_failures());
}

// INV-7 — the two opt-ins are independent, over all four combinations.
TEST(roadmap_query_narrator_filter, Inv7FlagCombinations) {
    for (const bool headers : {false, true}) {
        for (const bool narrators : {false, true}) {
            const QJsonObject r = liveQuery(
                {{QStringLiteral("include_section_headers"), headers},
                 {QStringLiteral("include_narrator_bullets"), narrators}});
            ASSERT_TRUE(r.value(QStringLiteral("ok")).toBool());
            EXPECT_EQ(unnumbered(r, false), headers ? 1 : 0)
                << headers << narrators;
            EXPECT_EQ(unnumbered(r, true), narrators ? 1 : 0)
                << headers << narrators;
        }
    }
}
