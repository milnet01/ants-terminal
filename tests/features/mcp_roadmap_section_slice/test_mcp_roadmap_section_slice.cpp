// Feature-conformance test for ANTS-1287 — `section` MCP wiring.
// See tests/features/mcp_roadmap_section_slice/spec.md.

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"

#include <string>

#ifndef ANTS_CLAUDEINTEGRATION_SOURCES
#error "ANTS_CLAUDEINTEGRATION_SOURCES compile definition required"
#endif
#ifndef ANTS_RC_SOURCES
#error "ANTS_RC_SOURCES compile definition required"
#endif
#ifndef SRC_REMOTECONTROL_H_PATH
#error "SRC_REMOTECONTROL_H_PATH compile definition required"
#endif
#ifndef ANTS_MAINWINDOW_SOURCES
#error "ANTS_MAINWINDOW_SOURCES compile definition required"
#endif

namespace {


// Region: `// ANTS-1287` registration extension to the next
// `tools.append(roadmapTool)` line. Matches the source layout
// added to claudeintegration.cpp.
size_t roadmapToolBlockEnd(const std::string &ci, size_t start) {
    return ci.find("tools.append(roadmapTool);", start);
}

}  // namespace

// REG-1
TEST(McpRoadmapSectionSlice, SectionArgPresentInRegistration) {
    const std::string ci = ants_test::slurpClaudeIntegration();
    ASSERT_FALSE(ci.empty());
    const auto pos = ci.find("// ANTS-1287");
    ASSERT_NE(pos, std::string::npos)
        << "// ANTS-1287 anchor missing from claudeintegration.cpp";
    const auto end = roadmapToolBlockEnd(ci, pos);
    ASSERT_NE(end, std::string::npos);
    const std::string region = ci.substr(pos, end - pos);
    EXPECT_NE(region.find("\"section\""), std::string::npos)
        << "section arg missing from roadmap_query registration";
}

// REG-2
TEST(McpRoadmapSectionSlice, SchemaSectionPropertyOptional) {
    const std::string ci = ants_test::slurpClaudeIntegration();
    ASSERT_FALSE(ci.empty());
    const auto pos = ci.find("// ANTS-1287");
    ASSERT_NE(pos, std::string::npos);
    const auto end = roadmapToolBlockEnd(ci, pos);
    ASSERT_NE(end, std::string::npos);
    const std::string region = ci.substr(pos, end - pos);
    EXPECT_NE(region.find("sectionProp[\"type\"] = \"string\""),
              std::string::npos)
        << "section property type=\"string\" missing";
    EXPECT_NE(region.find("props[\"section\"] = sectionProp"),
              std::string::npos)
        << "section property not inserted into props";
    // Back-compat (INV-1): the roadmap_query registration must
    // NOT set `required`. (status was already optional; section
    // joins it.)
    EXPECT_EQ(region.find("schema[\"required\"]"), std::string::npos)
        << "roadmap_query schema unexpectedly sets a required array";
    EXPECT_EQ(region.find("setInputSchema("), std::string::npos)
        << "roadmap_query schema unexpectedly sets a required array";
}

// REG-3
TEST(McpRoadmapSectionSlice, CmdRoadmapQueryExtractsSection) {
    const std::string rc = ants_test::stripComments(ants_test::slurpRemoteControl());
    ASSERT_FALSE(rc.empty());
    // Each needle is looked for in the roadmap_query step that owns it: the
    // same calls appear in other verbs.
    const auto step = [&rc](const char *name) {
        return ants_test::slurpFunctionBody(
            rc, std::string("RemoteControl::RoadmapQueryCall::") + name + "(");
    };
    const std::string parse = step("parseTextFilters");
    EXPECT_NE(parse.find("req.value(QStringLiteral(\"section\")).toString()"),
              std::string::npos)
        << "section arg not extracted in cmdRoadmapQuery";
    EXPECT_NE(step("refillCache").find("RoadmapIndex::buildIndex"), std::string::npos)
        << "buildIndex call missing from cmdRoadmapQuery";
    const std::string slice = step("sectionOrVersion");
    EXPECT_NE(slice.find("RoadmapIndex::findBySlug"), std::string::npos)
        << "findBySlug call missing from cmdRoadmapQuery";
    EXPECT_NE(slice.find("RoadmapIndex::sliceSection"), std::string::npos)
        << "sliceSection call missing from cmdRoadmapQuery";
}

// REG-4
TEST(McpRoadmapSectionSlice, BadSectionErrorCodePresent) {
    const std::string rc = ants_test::slurpRemoteControl();
    ASSERT_FALSE(rc.empty());
    EXPECT_NE(rc.find("\"bad_section\""), std::string::npos)
        << "bad_section error code not emitted on unknown slug";
}

// REG-5
TEST(McpRoadmapSectionSlice, SectionEchoHygieneMatchesInv11) {
    const std::string rc = ants_test::slurpRemoteControl();
    ASSERT_FALSE(rc.empty());
    const auto pos = rc.find("\"bad_section\"");
    ASSERT_NE(pos, std::string::npos);
    // Walk backwards ~1500 bytes to find the hygiene tied to bad_section:
    // the shared 64-character + control-char scrub (ANTS-6240). Widened from
    // 600 to 1500 in ANTS-1524 for the bad_case branch that sits between.
    const size_t windowStart = pos > 1500 ? pos - 1500 : 0;
    const std::string region = rc.substr(windowStart, pos - windowStart);
    EXPECT_NE(region.find("sanitiseEcho(section)"), std::string::npos)
        << "section echo does not go through sanitiseEcho";
}

// REG-6
TEST(McpRoadmapSectionSlice, CacheMembersDeclaredInHeader) {
    const std::string rh = ants_test::slurpFile(SRC_REMOTECONTROL_H_PATH);
    ASSERT_FALSE(rh.empty());
    EXPECT_NE(rh.find("m_roadmapIndex"), std::string::npos)
        << "m_roadmapIndex member missing from remotecontrol.h";
    EXPECT_NE(rh.find("m_roadmapSectionCache"), std::string::npos)
        << "m_roadmapSectionCache member missing from remotecontrol.h";
    EXPECT_NE(rh.find("QVector<RoadmapIndex::Section>"), std::string::npos)
        << "m_roadmapIndex type signature missing";
    EXPECT_NE(rh.find("QHash<QString, QJsonArray>"), std::string::npos)
        << "m_roadmapSectionCache type signature missing";
}

// REG-7
TEST(McpRoadmapSectionSlice, ProviderLambdaForwardsSection) {
    const std::string mw = ants_test::slurpMainWindow();
    ASSERT_FALSE(mw.empty());
    // ANTS-3422 — the roadmap_query provider forwards args VERBATIM via
    // rcDelegate(rc, &RemoteControl::cmdRoadmapQuery), so `section` reaches the
    // handler by construction (no per-arg extract/forward line).
    EXPECT_NE(mw.find("rcDelegate(rc, &RemoteControl::cmdRoadmapQuery)"),
              std::string::npos)
        << "roadmap_query not registered via the verbatim rcDelegate forward";
    EXPECT_NE(mw.find("ANTS-3422"), std::string::npos)
        << "ANTS-3422 verbatim-forward anchor missing";
}
