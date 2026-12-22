// ANTS-1402 — feature-conformance test for the dispatch-observer
// unification. Source-scrape pattern.

#include "../../_support/expect.h"

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"

#include <string>

ANTS_TEST_SCOPE();

namespace {


bool contains(const std::string &hay, const std::string &needle) {
    return hay.find(needle) != std::string::npos;
}

size_t countOccurrences(const std::string &hay,
                        const std::string &needle) {
    size_t n = 0;
    size_t pos = 0;
    while ((pos = hay.find(needle, pos)) != std::string::npos) {
        ++n;
        pos += needle.size();
    }
    return n;
}

}  // namespace

// INV-1 — recordDispatch declared in claudeintegration.h.
TEST(mcp_record_dispatch_unification, Inv1DeclarationPresent) {
    expect_reset();
    const std::string h = ants_test::slurpFile(SRC_CLAUDE_INTEGRATION_H_PATH);
    expect(contains(ants_test::squashWhitespace(ants_test::stripComments(h)),
                    "void recordDispatch( const QString &toolName, "
                    "const QJsonObject &argsObj, qint64 argBytes, qint64 rawBytes, "
                    "qint64 outBytes, qint64 wrapBytes, qint64 durUs, bool cachedHit, "
                    "const QString &result);"),
           "INV-1: recordDispatch declared in claudeintegration.h with its signature");
    expect(contains(h, "ANTS-1402"),
           "INV-1: ANTS-1402 anchor comment present in header");
    EXPECT_EQ(0, expect_failures());
}

// INV-2 — body gates recordCall on result == "ok".
TEST(mcp_record_dispatch_unification, Inv2BodyGatesRecordCall) {
    expect_reset();
    const std::string cc = ants_test::slurpClaudeIntegration();
    const auto pos = cc.find(
        "ClaudeIntegration::recordDispatch");
    ASSERT_NE(pos, std::string::npos)
        << "INV-2 precondition: recordDispatch definition missing "
           "from claudeintegration.cpp";
    // ANTS-3681 — the function body, brace-matched, not a byte window.
    const std::string region =
        ants_test::slurpFunctionBody(cc, "ClaudeIntegration::recordDispatch");
    expect(contains(region, "m_tokenUsage.recordCall"),
           "INV-2: recordDispatch forwards to m_tokenUsage.recordCall");
    expect(contains(region, "recordMcpTrace"),
           "INV-2: recordDispatch forwards to recordMcpTrace");
    // ANTS-4457 — the property is that the success flag handed to
    // recordCall is DERIVED FROM `result`, not that the comparison is
    // spelled inline here. ANTS-1432 had already replaced the gate with a
    // flag, and ANTS-4457 moved the comparison into a named rule so it
    // could be unit-tested and so "etag_unchanged" could join it. Accept
    // either spelling; a constant flag still fails.
    expect(contains(region, "QLatin1String(\"ok\")") ||
           contains(region, "== \"ok\"") ||
           contains(region, "dispatchResultIsSuccess(result)"),
           "INV-2: recordCall's success flag is derived from `result` — "
           "inline against \"ok\", or via dispatchResultIsSuccess");
    EXPECT_EQ(0, expect_failures());
}

// INV-3 — dispatch success branch emits one recordDispatch and
// no standalone m_tokenUsage.recordCall under toolHandled.
TEST(mcp_record_dispatch_unification, Inv3SuccessBranchSingleHook) {
    expect_reset();
    const std::string cc = ants_test::slurpClaudeIntegration();
    expect(contains(cc, "ANTS-1402-INV-3"),
           "INV-3 anchor comment present at dispatch success site");
    // Anchor the count to the toolHandled true-branch — locate
    // it and confirm m_tokenUsage.recordCall appears only inside
    // recordDispatch's own body, not at the dispatch site.
    // ANTS-3681 — the rest of the toolHandled true-branch: from the anchor
    // to the `} else {` that opens the failure branch, not a byte window.
    const std::string region =
        ants_test::regionBetween(cc, "ANTS-1402-INV-3", "} else {");
    ASSERT_FALSE(region.empty())
        << "INV-3: toolHandled true-branch not found after the anchor";
    expect(countOccurrences(ants_test::stripComments(region), "recordDispatch(") == 1,
           "INV-3: success branch emits exactly one recordDispatch");
    expect(!contains(region, "m_tokenUsage.recordCall("),
           "INV-3: success branch must NOT call recordCall "
           "directly — must route through recordDispatch");
    EXPECT_EQ(0, expect_failures());
}

// INV-4 — failure branch emits one recordDispatch with the
// "tool_not_found" literal.
TEST(mcp_record_dispatch_unification, Inv4FailureBranchUsesHook) {
    expect_reset();
    const std::string cc = ants_test::slurpClaudeIntegration();
    expect(contains(cc, "ANTS-1402-INV-4"),
           "INV-4 anchor comment present at dispatch failure site");
    // ANTS-3681 — the failure branch: from the anchor to the shared
    // sendMcpResponse( that follows both branches, not a byte window.
    const std::string region =
        ants_test::regionBetween(cc, "ANTS-1402-INV-4", "sendMcpResponse(");
    ASSERT_FALSE(region.empty())
        << "INV-4: failure branch not found after the anchor";
    expect(contains(region, "recordDispatch"),
           "INV-4: failure branch routes through recordDispatch");
    expect(contains(region, "\"tool_not_found\""),
           "INV-4: failure branch passes \"tool_not_found\" "
           "as the result string");
    EXPECT_EQ(0, expect_failures());
}

// INV-5 — anchor comments at the definition and both call sites; and
// global guard: across the dispatch handler, the
// m_tokenUsage.recordCall string appears ONLY inside
// recordDispatch's body (one call site total in the cpp file).
TEST(mcp_record_dispatch_unification, Inv5RecordCallSingleSiteInCpp) {
    expect_reset();
    const std::string cc = ants_test::slurpClaudeIntegration();
    for (const char *anchor :
         {"ANTS-1402-INV-2", "ANTS-1402-INV-3", "ANTS-1402-INV-4"})
        expect(contains(cc, anchor), (std::string("INV-5: anchor ") + anchor).c_str());
    const size_t n = countOccurrences(cc, "m_tokenUsage.recordCall(");
    expect(n == 1,
           ("INV-5: m_tokenUsage.recordCall( must appear exactly "
            "once in claudeintegration.cpp (inside recordDispatch). "
            "Found: " + std::to_string(n)).c_str());
    EXPECT_EQ(0, expect_failures());
}

// INV-6 (ANTS-5104) — recordDispatch runs on every MCP call, so it reads the
// chip total without building and sorting the per-tool report.
TEST(mcp_record_dispatch_unification, Inv6ChipTotalDoesNotBuildTheReport) {
    expect_reset();
    const std::string cc = ants_test::slurpClaudeIntegration();
    const std::string region =
        ants_test::slurpFunctionBody(cc, "ClaudeIntegration::recordDispatch");
    expect(!region.empty(), "INV-6: recordDispatch body found");
    expect(!contains(region, "buildReport("),
           "INV-6: recordDispatch does not build the per-tool report");
    expect(contains(region, "m_tokenUsage.totalSaved()"),
           "INV-6: the chip total comes from Tracker::totalSaved");
    EXPECT_EQ(0, expect_failures());
}
