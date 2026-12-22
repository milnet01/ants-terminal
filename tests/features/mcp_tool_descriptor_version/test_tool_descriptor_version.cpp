// ANTS-1354 — feature-conformance test for the `version` field on
// every MCP tool descriptor. Source-scrape style.

#include "../../_support/expect.h"

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"

#include <string>

ANTS_TEST_SCOPE();

namespace {


bool contains(const std::string &hay, const std::string &needle) {
    return hay.find(needle) != std::string::npos;
}

}  // namespace

// INV-1 — finalisation loop sets version on every descriptor.
TEST(mcp_tool_descriptor_version, Inv1FinalisationLoopPresent) {
    expect_reset();
    const std::string cpp = ants_test::slurpClaudeIntegration();
    expect(contains(cpp, "ANTS-1354"),
           "INV-1: ANTS-1354 anchor present in tools/list builder");
    expect(contains(cpp,
                    "t[QStringLiteral(\"version\")] = "
                    "QStringLiteral(\"1.0\")"),
           "INV-1: default version 1.0 emitted for every tool entry");
    EXPECT_EQ(0, expect_failures());
}

// INV-2 — SemVer-of-tools policy documented at the call site.
TEST(mcp_tool_descriptor_version, Inv2SemverPolicyDocumented) {
    expect_reset();
    const std::string cpp = ants_test::slurpClaudeIntegration();
    // ANTS-6223 — whitespace squashed, so the comment's indentation and
    // where it wraps do not matter.
    const std::string flat = ants_test::squashWhitespace(cpp);
    expect(contains(flat, "SemVer- // of-tools") ||
           contains(flat, "SemVer-of-tools policy") ||
           contains(flat, "SemVer- // of tools"),
           "INV-2: SemVer-of-tools policy comment present");
    const std::string policy = ants_test::regionBetween(
        cpp, "ANTS-1354 — default", "if (!t.contains(");
    expect(contains(policy, "MAJOR") && contains(policy, "MINOR") &&
           contains(policy, "PATCH"),
           "INV-2: comment names MAJOR / MINOR / PATCH semantics");
    EXPECT_EQ(0, expect_failures());
}

// INV-3 — per-tool override is non-destructive.
TEST(mcp_tool_descriptor_version, Inv3PerToolOverrideNonDestructive) {
    expect_reset();
    const std::string cpp = ants_test::slurpClaudeIntegration();
    expect(contains(cpp, "if (!t.contains(QStringLiteral(\"version\")))"),
           "INV-3: default-fill loop guards on the version field "
           "being absent, so a tool that explicitly set its own "
           "version isn't overwritten");
    EXPECT_EQ(0, expect_failures());
}
