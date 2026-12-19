// Source-grep harness for ANTS-1253 — locks the registry-consolidation
// contract that collapsed 12 setX/m_xProvider pairs into a single
// registerToolProvider + m_toolProviders surface. See spec.md.
//
// Exit 0 = all 10 invariants hold.

#include "../../_support/expect.h"

#include <set>
#include <string>

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"
#include "../../_support/srcregex.h"

#ifndef ANTS_CLAUDEINTEGRATION_SOURCES
#error "ANTS_CLAUDEINTEGRATION_SOURCES compile definition required"
#endif
#ifndef SRC_CLAUDE_INTEGRATION_H_PATH
#error "SRC_CLAUDE_INTEGRATION_H_PATH compile definition required"
#endif
#ifndef ANTS_MAINWINDOW_SOURCES
#error "ANTS_MAINWINDOW_SOURCES compile definition required"
#endif

ANTS_TEST_SCOPE();

namespace {

// ANTS-6366 — non-overlapping matches, through PCRE2 (srcregex.h).
size_t countMatches(const std::string &haystack, const char *pattern) {
    return static_cast<size_t>(ants_test::srcCount(haystack, pattern));
}

}  // namespace

TEST(McpProviderRegistry, Inv1NoStdFunctionProviderMembers) {
    expect_reset();
    // Spec INV-5: 0 std::function<...> m_*Provider members in
    // claudeintegration.h. Catches accidental re-introduction of
    // a per-tool member after the registry consolidation.
    const std::string hdr = ants_test::slurpFile(SRC_CLAUDE_INTEGRATION_H_PATH);
    const char *memberRe = R"(std::function\s*<[^>]*>\s+m_\w+Provider\b)";
    const size_t n = countMatches(hdr, memberRe);
    expect(n == 0, "INV-1",
           ("claudeintegration.h has " + std::to_string(n) +
            " std::function<...> m_*Provider members; expected 0 (was 12)")
               .c_str());
    EXPECT_EQ(0, expect_failures());
}

TEST(McpProviderRegistry, Inv2NoSetXProviderDecls) {
    expect_reset();
    // Setter decls are gone; registry replaces them.
    const std::string hdr = ants_test::slurpFile(SRC_CLAUDE_INTEGRATION_H_PATH);
    const char *setterRe = R"(void\s+set[A-Z][A-Za-z]*Provider\b)";
    const size_t n = countMatches(hdr, setterRe);
    expect(n == 0, "INV-2",
           ("claudeintegration.h has " + std::to_string(n) +
            " setXProvider decls; expected 0 (was 12)")
               .c_str());
    EXPECT_EQ(0, expect_failures());
}

TEST(McpProviderRegistry, Inv3RegistrarAndTypeAlias) {
    expect_reset();
    const std::string hdr = ants_test::slurpFile(SRC_CLAUDE_INTEGRATION_H_PATH);
    expect(hdr.find("registerToolProvider(const QString &name") != std::string::npos,
           "INV-3a",
           "claudeintegration.h missing registerToolProvider declaration");
    // ANTS-4932 § 2.3 — the alias's definition moved to mcptoolsink.h;
    // claudeintegration.h re-exports it as ClaudeIntegration::ToolHandler.
    const std::string sink = ants_test::slurpFile(SRC_MCP_TOOL_SINK_H_PATH);
    const char *aliasRe =
        R"(using\s+ToolHandler\s*=\s*std::function\s*<\s*QString\s*\(\s*const\s+QJsonObject\s*&)";
    expect(ants_test::srcSearch(sink, aliasRe) &&
               hdr.find("using ToolHandler = mcp::ToolHandler;") != std::string::npos,
           "INV-3b",
           "claudeintegration.h missing ToolHandler = "
           "std::function<QString(const QJsonObject&)> alias");
    EXPECT_EQ(0, expect_failures());
}

TEST(McpProviderRegistry, Inv4ExplicitMapInclude) {
    expect_reset();
    const std::string hdr = ants_test::slurpFile(SRC_CLAUDE_INTEGRATION_H_PATH);
    expect(ants_test::srcSearch(hdr, R"(#include\s*<map>)"),
           "INV-4",
           "claudeintegration.h missing explicit #include <map>");
    EXPECT_EQ(0, expect_failures());
}

TEST(McpProviderRegistry, Inv5DispatcherCollapsed) {
    expect_reset();
    const std::string cpp = ants_test::slurpClaudeIntegration();
    const char *outwardRe =
        R"((?:else )?if\s*\(\s*toolName\s*==\s*"[^"]+"\s*&&\s*m_\w+Provider\s*\))";
    const size_t outward = countMatches(cpp, outwardRe);
    expect(outward == 0, "INV-5a",
           ("claudeintegration.cpp has " + std::to_string(outward) +
            " outward-delegate dispatch branches; expected 0 (was 12)")
               .c_str());
    // ANTS-7422 — the carve-out is the kInlineTools table, which the
    // dispatcher reads; no tool keeps a hand-written branch of its own.
    const char *inlineBranchRe = R"rx(toolName\s*==\s*"(get_session_info|tool_info)")rx";
    const size_t branches = countMatches(cpp, inlineBranchRe);
    expect(branches == 0, "INV-5b",
           ("claudeintegration.cpp has " + std::to_string(branches) +
            " hand-written inline-tool branches; expected 0 (kInlineTools)")
               .c_str());
    const std::string table = ants_test::regionBetween(
        cpp, "ClaudeIntegration::kInlineTools{{", "}};");
    expect(table.find("{\"get_session_info\", &ClaudeIntegration::sessionInfoReply}") !=
               std::string::npos,
           "INV-5b", "kInlineTools no longer answers get_session_info inline");
    EXPECT_EQ(0, expect_failures());
}

TEST(McpProviderRegistry, Inv6RegistryReferencedFromDispatch) {
    expect_reset();
    const std::string cpp = ants_test::slurpClaudeIntegration();
    const char *reg = R"(\bm_toolProviders\b)";
    const size_t n = countMatches(cpp, reg);
    expect(n >= 2, "INV-6",
           ("claudeintegration.cpp references m_toolProviders " +
            std::to_string(n) +
            " times; expected ≥ 2 (registrar body + dispatch lookup)")
               .c_str());
    EXPECT_EQ(0, expect_failures());
}

TEST(McpProviderRegistry, Inv7AtLeastTwelveRegisterCalls) {
    expect_reset();
    // Spec § 10 step 4 verifier — narrow regex matches the call form
    // (m_claudeIntegration->registerToolProvider("…") and won't drift
    // on future docstring mentions of the function name. ANTS-1253
    // landed with 12 calls; subsequent tools (ANTS-1254 +) add new
    // calls, so the floor is "at least 12". ANTS-4932 § 2.3 — the
    // project-scoped calls read `sink.registerToolProvider("…")` in
    // mcptoolregistry.cpp, which the reading set includes.
    const std::string mw = ants_test::slurpMainWindow();
    const char *callRe = R"((->|\bsink\.)registerToolProvider\(\")";
    const size_t n = countMatches(mw, callRe);
    expect(n >= 12, "INV-7",
           ("mainwindow.cpp has " + std::to_string(n) +
            " ->registerToolProvider(\" call sites; expected ≥ 12")
               .c_str());
    EXPECT_EQ(0, expect_failures());
}

TEST(McpProviderRegistry, Inv8SchemaMatchesRegistry) {
    expect_reset();
    // Every tool name in the tools/list schema builder
    // (`<toolVar>["name"] = "<name>"`) other than get_session_info
    // must have a matching registerToolProvider("<name>", …) call
    // in mainwindow.cpp, mcptoolregistry.cpp or, for the verbs only
    // ants-mcpd serves (ANTS-5734 § 2.8), src/trace/traceverb.cpp.
    const std::string ci = ants_test::slurpClaudeIntegration();
    const std::string mw = ants_test::slurpMainWindow() +
                           ants_test::slurpFile(SRC_TRACE_VERB_CPP_PATH);
    // Custom raw-string delimiter ("rx") because the regex literal
    // itself contains `)"` which would close the default `R"(…)"` form.
    std::set<std::string> schemaTools;
    for (const auto &m : ants_test::srcMatches(
             ci, R"rx(\["name"\]\s*=\s*"([a-z_]+)")rx"))
        schemaTools.insert(m.groups[1]);
    expect(!schemaTools.empty(), "INV-8a",
           "no tool names found in tools/list schema builder");
    for (const auto &name : schemaTools) {
        if (name == "get_session_info") continue;  // documented carve-out
        // ANTS-1399 — tool_info is inline-dispatched alongside
        // get_session_info; it reads ClaudeIntegration's own
        // m_lastToolsList snapshot rather than delegating to an
        // external provider, so no registerToolProvider() entry.
        if (name == "tool_info") continue;
        const std::string needle = "registerToolProvider(\"" + name + "\"";
        expect(mw.find(needle) != std::string::npos, "INV-8b",
               std::string("schema names tool \"")
                   .append(name)
                   .append("\" but mainwindow.cpp has no matching "
                           "registerToolProvider(\"")
                   .append(name)
                   .append("\", …) call")
                   .c_str());
    }
    EXPECT_EQ(0, expect_failures());
}

TEST(McpProviderRegistry, Inv9GetTextIsDoubleGate) {
    expect_reset();
    // ANTS-1244 INV-9 must survive the consolidation: the get_text
    // lambda body in mainwindow.cpp gates BOTH tab and lines on
    // isDouble() so tab=0 and lines=0 are valid values distinct from
    // omission.
    const std::string mw = ants_test::slurpMainWindow();
    const size_t pos = mw.find("registerToolProvider(\"get_text\"");
    expect(pos != std::string::npos, "INV-9a",
           "mainwindow.cpp missing registerToolProvider(\"get_text\", …)");
    if (pos != std::string::npos) {
        // ANTS-3681 / ANTS-7070 — the get_text provider's body, brace-matched.
        const std::string body =
            ants_test::providerMethodBody("get_text", "mcpGetText");
        expect(body.find("isDouble()") != std::string::npos, "INV-9b",
               "get_text provider body does not use isDouble() to gate "
               "tab/lines extraction (spec INV-3 / ANTS-1244 INV-9)");
        expect(body.find("\"tab\"") != std::string::npos &&
                   body.find("\"lines\"") != std::string::npos,
               "INV-9c",
               "get_text provider body must reference both \"tab\" and "
               "\"lines\" args");
    }
    EXPECT_EQ(0, expect_failures());
}

TEST(McpProviderRegistry, Inv10SessionInfoCarveoutPreserved) {
    expect_reset();
    // get_session_info is answered inline — it reads ClaudeIntegration's
    // own private state, so it has no provider. ANTS-7422: its reply is
    // sessionInfoReply, which kInlineTools names (INV-5b).
    const std::string cpp = ants_test::slurpClaudeIntegration();
    const std::string block = ants_test::slurpFunctionBody(
        cpp, "QString ClaudeIntegration::sessionInfoReply(");
    expect(!block.empty(), "INV-10a",
           "claudeintegration.cpp missing sessionInfoReply");
    if (!block.empty()) {
        expect(block.find("m_state") != std::string::npos &&
                   block.find("m_currentTool") != std::string::npos &&
                   block.find("m_contextPercent") != std::string::npos,
               "INV-10b",
               "get_session_info inline branch no longer reads "
               "ClaudeIntegration private state (m_state / m_currentTool / "
               "m_contextPercent)");
    }
    EXPECT_EQ(0, expect_failures());
}
