// ANTS-1429 — feature-conformance test for the unrecognised_format
// gate on cmdRoadmapQuery + cmdRoadmapLog. Source-scrape pattern;
// behavioural surface covered by remote_control_roadmap_query.

#include "../../_support/expect.h"

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"

#include <string>

ANTS_TEST_SCOPE();

namespace {


bool contains(const std::string &hay, const std::string &needle) {
    return hay.find(needle) != std::string::npos;
}

// Bounded substring between two signatures. Returns the substring from
// the first signature's position up to the second's, or {} if either
// signature is missing — that match IS the guard: it catches a reorder
// that would otherwise scrape the wrong function body.
//
// ANTS-3633 removed a size ceiling that used to sit here. It was bumped
// eleven times (16→24→28→32→40→44→52→64→72→80→88→96 KiB) and every
// firing was resolved by raising the number, never once by extracting a
// helper — so it never worked as the "think twice about a helper" nudge
// its comment claimed, it just taxed each edit to cmdRoadmapQuery with a
// second, unrelated round trip. Policing function size is a lint concern,
// not something to smuggle into a regex-window helper.
std::string boundedBetween(const std::string &cpp,
                           const std::string &startSig,
                           const std::string &endSig) {
    const auto startPos = cpp.find(startSig);
    if (startPos == std::string::npos) return {};
    const auto endPos = cpp.find(endSig, startPos + startSig.size());
    if (endPos == std::string::npos) return {};
    const auto len = endPos - startPos;
    if (len == 0) return {};
    return cpp.substr(startPos, len);
}

}  // namespace

// INV-1 — cmdRoadmapQuery gate.
TEST(mcp_roadmap_unrecognised_format, Inv1QueryGate) {
    expect_reset();
    const std::string cpp = ants_test::slurpRemoteControl();
    ASSERT_FALSE(cpp.empty()) << "INV-1: remotecontrol.cpp not readable";

    const std::string body = boundedBetween(
        cpp,
        "QJsonDocument RemoteControl::cmdRoadmapQuery(",
        "QJsonDocument RemoteControl::cmdRoadmapLog(");
    ASSERT_FALSE(body.empty())
        << "INV-1: failed to bound cmdRoadmapQuery body (one of the two "
           "bounding signatures moved or was renamed)";

    expect(contains(body, "ANTS-1429"),
           "INV-1: ANTS-1429 anchor present in cmdRoadmapQuery");
    expect(contains(body, "\"unrecognised_format\""),
           "INV-1: unrecognised_format literal in cmdRoadmapQuery");
    expect(contains(body, "kRoadmapMinParseableSize"),
           "INV-1: kRoadmapMinParseableSize threshold referenced");
    EXPECT_EQ(0, expect_failures());
}

// INV-2 — threshold constant in the header.
TEST(mcp_roadmap_unrecognised_format, Inv2Threshold) {
    expect_reset();
    const std::string hdr = ants_test::slurpFile(SRC_REMOTECONTROL_H_PATH);
    ASSERT_FALSE(hdr.empty()) << "INV-2: remotecontrol.h not readable";

    expect(contains(hdr, "kRoadmapMinParseableSize"),
           "INV-2: kRoadmapMinParseableSize symbol present in "
           "remotecontrol.h");
    expect(contains(hdr, "= 1024"),
           "INV-2: 1 KB threshold value (= 1024) present in "
           "remotecontrol.h");
    expect(contains(hdr, "kRoadmapCacheTtlMs"),
           "INV-2: kRoadmapCacheTtlMs still co-located so the "
           "constant cluster stays intact");
    EXPECT_EQ(0, expect_failures());
}

// INV-3 — cmdRoadmapLog gate + envelope shape parity.
TEST(mcp_roadmap_unrecognised_format, Inv3LogGateAndShape) {
    expect_reset();
    const std::string cpp = ants_test::slurpRemoteControl();
    ASSERT_FALSE(cpp.empty()) << "INV-3: remotecontrol.cpp not readable";

    // The `unrecognised_format` WRITE gate lives in cmdRoadmapLogAppend
    // (cmdRoadmapLog itself is now a thin dispatcher). Bound that function
    // directly — bounding from the dispatcher instead swept up the unrelated
    // cmdChangelog* functions that sit between it and cmdRoadmapLogFlip in the
    // TU, so the assertions below were being checked against a span that
    // was mostly unrelated code (ANTS source-scrape window brittleness).
    const std::string body = boundedBetween(
        cpp,
        "QJsonDocument RemoteControl::cmdRoadmapLogAppend(",
        "QJsonDocument RemoteControl::cmdRoadmapLogFlip(");
    ASSERT_FALSE(body.empty())
        << "INV-3: failed to bound cmdRoadmapLogAppend body (one of the "
           "two bounding signatures moved or was renamed)";

    expect(contains(body, "ANTS-1429"),
           "INV-3: ANTS-1429 anchor present in cmdRoadmapLog");
    expect(contains(body, "rlUnrecognisedFormat("),
           "INV-3: cmdRoadmapLogAppend runs the shared write gate");
    // Each of the other write paths calls it too. flip's markdown arm, where
    // its gate lives, is rlFlipMarkdown.
    for (const char *fn : {"cmdRoadmapLogAppendBatch(", "cmdRoadmapLogCreateSection(",
                           "rlFlipMarkdown(const RlFlipCall"}) {
        const std::string other = ants_test::slurpFunctionBody(
            cpp, std::string("QJsonDocument RemoteControl::") + fn);
        EXPECT_NE(other.find("rlUnrecognisedFormat("), std::string::npos)
            << "INV-3: " << fn << " does not run the shared write gate";
    }
    EXPECT_NE(ants_test::slurpFunctionBody(
                  cpp, "QJsonDocument RemoteControl::cmdRoadmapLogFlip(")
                  .find("rlFlipMarkdown("),
              std::string::npos)
        << "INV-3: flip no longer reaches its gated markdown arm";
    // The write paths share one gate (ANTS-6130). Envelope shape parity —
    // read and write paths both carry path + bytes fields. Inline
    // construction (not via rlErr) is the signal that the parity is
    // intentional.
    const std::string gate = ants_test::slurpFunctionBody(
        cpp, "RemoteControl::rlUnrecognisedFormat(");
    ASSERT_FALSE(gate.empty()) << "INV-3: rlUnrecognisedFormat not found";
    expect(contains(gate, "\"unrecognised_format\""),
           "INV-3: unrecognised_format literal in the write gate");
    expect(contains(gate, "env[\"path\"]"),
           "INV-3: env[\"path\"] assigned in the write gate");
    expect(contains(gate, "env[\"bytes\"]"),
           "INV-3: env[\"bytes\"] assigned in the write gate");
    EXPECT_EQ(0, expect_failures());
}

// ANTS-1462 — header-inventory fallback fires from cmdRoadmapQuery
// when the bullet parser yields zero entries but the file has
// ##/### headings. Source-grep on the bounded bullets-mode slice.
TEST(mcp_roadmap_unrecognised_format, Inv4HeaderInventoryFallback) {
    expect_reset();
    const std::string cpp = ants_test::slurpRemoteControl();
    ASSERT_FALSE(cpp.empty())
        << "INV-4: remotecontrol.cpp not readable";

    const std::string body = boundedBetween(
        cpp,
        "QJsonDocument RemoteControl::cmdRoadmapQuery(",
        "QJsonDocument RemoteControl::cmdRoadmapLog(");
    ASSERT_FALSE(body.empty())
        << "INV-4: failed to bound cmdRoadmapQuery body";

    expect(contains(body, "buildHeaderInventoryEnvelope"),
           "INV-4 / HI-3: bullets-mode fallback dispatches to "
           "buildHeaderInventoryEnvelope");
    expect(contains(boundedBetween(cpp,
                                   "QJsonObject buildHeaderInventoryEnvelope(",
                                   "QString rcStructuralStem("),
                    "\"header_inventory_fallback\""),
           "INV-4 / HI-3: the fallback envelope's emitter stamps "
           "header_inventory_fallback");
    // HI-5: the truly-opaque refusal arm still emits
    // unrecognised_format alongside the fallback.
    expect(contains(body, "\"unrecognised_format\""),
           "INV-4 / HI-5: opaque-file refusal arm preserved");
    EXPECT_EQ(0, expect_failures());
}

// ANTS-4860 — the header-inventory fallback is a THIRD return arm.
// ANTS-4730's contract is that an absent `sync_checked` means only that
// check_sync was not requested, so this arm has to answer it too: a
// caller who asked and got nothing back cannot tell "nobody looked"
// from "the argument was dropped".
TEST(mcp_roadmap_unrecognised_format, Inv4bFallbackAnswersCheckSync) {
    expect_reset();
    const std::string cpp = ants_test::slurpRemoteControl();
    ASSERT_FALSE(cpp.empty())
        << "ANTS-4860: remotecontrol sources not readable";

    const std::string emitter = boundedBetween(
        cpp,
        "QJsonObject buildHeaderInventoryEnvelope(",
        "QString rcStructuralStem(");
    ASSERT_FALSE(emitter.empty())
        << "ANTS-4860: failed to bound buildHeaderInventoryEnvelope";

    expect(contains(emitter, "bool syncRequested"),
           "ANTS-4860: the emitter is told whether check_sync was asked");
    expect(contains(emitter, "if (syncRequested)"),
           "ANTS-4860: the request gates the stamp, so a caller who did "
           "not ask still gets absence");
    expect(contains(emitter, "\"sync_checked\""),
           "ANTS-4860: the emitter stamps sync_checked");
    expect(contains(emitter, "sync_not_checked_reason"),
           "ANTS-4860: the emitter says why the check did not run");
    EXPECT_EQ(0, expect_failures());
}

// ANTS-1463 — every unrecognised_format envelope carries the shared
// kUnrecognisedFormatHint + expected_format[] fields. The refusal
// sites build it through two shared builders (ANTS-6604): the write
// gate rlUnrecognisedFormat and roadmap_query's
// refuseUnrecognisedFormat. Wording regression-locks the hint
// to mention both GFM-task-list and Ants-v1 signatures (and the
// 📋 emoji byte sequence) so a rewording drops the right tests.
TEST(mcp_roadmap_unrecognised_format, Inv5ExpectedFormatField) {
    expect_reset();
    const std::string cpp = ants_test::slurpRemoteControl();
    ASSERT_FALSE(cpp.empty())
        << "INV-5: remotecontrol.cpp not readable";

    // Constant is declared by accessor returning const QString&.
    expect(contains(cpp,
               "const QString &kUnrecognisedFormatHint()"),
           "EF-2: kUnrecognisedFormatHint accessor present");

    // Hint wording carries both bullet-format signatures.
    expect(contains(cpp, "GFM-task-list"),
           "EF-2 wording: GFM-task-list signature present");
    expect(contains(cpp, "Ants-v1"),
           "EF-2 wording: Ants-v1 signature present");
    expect(contains(cpp, "- [ ]") && contains(cpp, "- [x]"),
           "EF-2 wording: GFM bullet signatures `- [ ]` / "
           "`- [x]` present");
    // ANTS-7428 — the glyphs come from the lifecycle table, 📋 first.
    expect(contains(cpp, "RoadmapParse::statusGlyphs().join"),
           "EF-2 wording: ants-v1 status glyphs come from statusGlyphs()");

    // Both shared builders set env["expected_format"] via the shared
    // accessor.
    const std::string gate = ants_test::slurpFunctionBody(
        cpp, "RemoteControl::rlUnrecognisedFormat(");
    const std::string query = ants_test::slurpFunctionBody(
        cpp, "RemoteControl::RoadmapQueryCall::refuseUnrecognisedFormat(");
    expect(contains(gate, "env[\"expected_format\"]"),
           "EF-1: the write gate rlUnrecognisedFormat sets "
           "env[\"expected_format\"]");
    expect(contains(query, "env[\"expected_format\"]"),
           "EF-1: roadmap_query's refuseUnrecognisedFormat sets "
           "env[\"expected_format\"]");

    // No other site hand-builds the envelope without the field: every
    // env["code"] = "unrecognised_format" assignment is matched by an
    // env["expected_format"] one, plus the emitter call inside
    // buildHeaderInventoryEnvelope.
    auto countOccurrences = [&](const std::string &needle) {
        size_t n = 0;
        size_t p = cpp.find(needle);
        while (p != std::string::npos) {
            ++n;
            p = cpp.find(needle, p + needle.size());
        }
        return n;
    };
    const size_t hits =
        countOccurrences("env[\"expected_format\"]");
    const size_t builds = countOccurrences(
        "env[\"code\"]  = QStringLiteral(\"unrecognised_format\")");
    expect(builds >= 2 && hits == builds + 1,
           "EF-1: each hand-built unrecognised_format envelope sets "
           "env[\"expected_format\"]");
    EXPECT_EQ(0, expect_failures());
}
