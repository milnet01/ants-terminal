// ANTS-1696 — section_shape hint for non-bullet sections. The shape
// helper (rcSectionShape) is a free function in remotecontrol.cpp's
// anonymous namespace, and the section-mode emit also lives in
// cmdRoadmapQuery — both unlinked by the feature bundle, so the
// contract is locked via source-grep anchors matching the sibling
// section / id-filter tests.

#include "../../_support/expect.h"

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"
#include "remotecontrol.h"

#include <QByteArray>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>

#include <string>

#ifndef ANTS_RC_SOURCES
#error "ANTS_RC_SOURCES compile definition required"
#endif
#ifndef SRC_REMOTECONTROL_H_PATH
#error "SRC_REMOTECONTROL_H_PATH compile definition required"
#endif
#ifndef ANTS_CLAUDEINTEGRATION_SOURCES
#error "ANTS_CLAUDEINTEGRATION_SOURCES compile definition required"
#endif

ANTS_TEST_SCOPE();

namespace {


bool contains(const std::string &hay, const std::string &needle) {
    return hay.find(needle) != std::string::npos;
}


// cmdRoadmapQuery on `md`, written to a fresh ROADMAP.md.
QJsonObject liveQuery(const QByteArray &md, QJsonObject req) {
    QTemporaryDir tmp;
    QFile f(tmp.filePath(QStringLiteral("ROADMAP.md")));
    if (!f.open(QIODevice::WriteOnly)) return {};
    f.write(md);
    f.close();
    RemoteControl rc(nullptr);
    req[QStringLiteral("caller_cwd")] = tmp.path();
    return rc.cmdRoadmapQuery(req).object();
}

// One section of `body`, queried by slug under status:"planned".
QJsonObject sectionReply(const QByteArray &body) {
    return liveQuery("# Roadmap\n\n## Work\n\n"
                     "- \xF0\x9F\x93\x8B [ANTS-9701] **One.**\n\n"
                     "## Target\n\n" + body,
                     {{QStringLiteral("section"), QStringLiteral("target")},
                      {QStringLiteral("status"), QStringLiteral("planned")}});
}

QString shapeOf(const QJsonObject &r) {
    return r.value(QStringLiteral("section_shape")).toString();
}

}  // namespace

// INV-1 — table detection: `|`-leading content line → "table".
TEST(roadmap_query_section_shape, Inv1TableDetection) {
    expect_reset();
    const std::string cpp = ants_test::slurpRemoteControl();
    expect(contains(cpp, "rcSectionShape"),
           "INV-1: rcSectionShape helper present");
    expect(contains(cpp, "ANTS-1696"),
           "INV-1: ANTS-1696 anchor present in remotecontrol.cpp");
    expect(contains(cpp, "QLatin1String(\"table\")"),
           "INV-1: table shape literal emitted");
    const QJsonObject r = sectionReply("\n| a | b |\n\n|---|---|\n");
    EXPECT_EQ(shapeOf(r), QStringLiteral("table"));
    EXPECT_EQ(r.value(QStringLiteral("non_bullet_lines")).toInt(), 2);
    EXPECT_EQ(0, expect_failures());
}

// INV-2 — prose fallback for content lines that don't start with `|`.
TEST(roadmap_query_section_shape, Inv2ProseFallback) {
    expect_reset();
    const std::string cpp = ants_test::slurpRemoteControl();
    expect(contains(cpp, "QLatin1String(\"prose\")"),
           "INV-2: prose shape literal emitted");
    EXPECT_EQ(shapeOf(sectionReply("Plans are written as prose here.\n")),
              QStringLiteral("prose"));
    EXPECT_EQ(0, expect_failures());
}

// INV-3 — empty slice classifies as "empty" and the hint is suppressed.
TEST(roadmap_query_section_shape, Inv3EmptySuppressesHint) {
    expect_reset();
    const std::string cpp = ants_test::slurpRemoteControl();
    expect(contains(cpp, "QLatin1String(\"empty\")"),
           "INV-3: empty shape literal emitted");
    // The emit-time check skips when shape == empty.
    expect(contains(cpp, "!= QLatin1String(\"empty\")"),
           "INV-3: empty-shape emit-time guard present");
    EXPECT_EQ(0, expect_failures());
}

// INV-4 — hint conditional on parsed bullet set being empty
// (sectionBullets.isEmpty() AT PARSE TIME, not after status filter).
TEST(roadmap_query_section_shape, Inv4HintConditionalOnParseEmpty) {
    expect_reset();
    const std::string cpp = ants_test::slurpRemoteControl();
    expect(contains(cpp, "sectionBullets.isEmpty()"),
           "INV-4: hint gated on parseBullets-empty result");
    expect(contains(cpp, "out[\"section_shape\"]"),
           "INV-4: section_shape envelope field emitted");
    expect(contains(cpp, "out[\"non_bullet_lines\"]"),
           "INV-4: non_bullet_lines envelope field emitted");
    // Bullets exist, the status filter drops them: no shape hint.
    const QJsonObject r =
        sectionReply("- \xE2\x9C\x85 [ANTS-9702] **Done.**\n\nA note.\n");
    ASSERT_TRUE(r.value(QStringLiteral("ok")).toBool());
    EXPECT_FALSE(r.contains(QStringLiteral("section_shape")));
    EXPECT_EQ(0, expect_failures());
}

// INV-5 — shape cached by slug; cleared alongside the section cache.
TEST(roadmap_query_section_shape, Inv5ShapeCachedBySlug) {
    expect_reset();
    const std::string cppHeader = ants_test::slurpFile(SRC_REMOTECONTROL_H_PATH);
    const std::string cpp       = ants_test::slurpRemoteControl();
    expect(contains(cppHeader, "m_roadmapSectionShape"),
           "INV-5: m_roadmapSectionShape member declared");
    expect(contains(cpp, "m_roadmapSectionShape.clear()"),
           "INV-5: shape cache cleared in lockstep with the bullets "
           "cache");
    EXPECT_EQ(0, expect_failures());
}

// INV-7 — schema description mentions section_shape hint.
TEST(roadmap_query_section_shape, Inv7SchemaMentionsHint) {
    expect_reset();
    const std::string cpp = ants_test::slurpClaudeIntegration();
    expect(contains(cpp, "ANTS-1696"),
           "INV-7: ANTS-1696 anchor in roadmap_query descriptor");
    expect(contains(cpp, "section_shape"),
           "INV-7: descriptor mentions section_shape envelope field");
    EXPECT_EQ(0, expect_failures());
}
