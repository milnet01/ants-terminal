// ANTS-1422 — feature-conformance test for the token_usage
// dispatch signature.
//
// Pull 3 closeout (2026-05-16) — the no_claude_integration /
// no_main diagnostic envelope and the `m_main->claudeIntegration()`
// fallback path were retired. The only caller (the MCP lambda in
// mainwindow.cpp) always supplies the captured ClaudeIntegration*,
// and the indirection was observed null on a live build with no
// static-analysis explanation. These invariants lock in the
// simplified shape: cmdTokenUsage takes one mandatory ci, no
// fallback, no diagnostic-envelope debug fields.
//
// Directory name is retained from pulls 1/2 (was the
// "no_ci_diagnostic" fixture) to keep the CMake target stable;
// the test contents now reflect the post-pull-3 contract.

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

// INV-1 — cmdTokenUsage signature takes a single mandatory
// ClaudeIntegration* parameter (no default, no lambdaThisPtr).
TEST(token_usage_no_ci_diagnostic, Inv1SimplifiedSignature) {
    expect_reset();
    const std::string h = ants_test::slurpFile(SRC_REMOTECONTROL_H_PATH);
    expect(contains(h,
        "QJsonDocument cmdTokenUsage(const QJsonObject &req,"),
           "INV-1: cmdTokenUsage signature line stable");
    expect(contains(h, "ClaudeIntegration *ci);"),
           "INV-1: cmdTokenUsage takes a single mandatory "
           "ClaudeIntegration *ci parameter");
    expect(!contains(h, "lambdaThisPtr"),
           "INV-1: lambdaThisPtr parameter retired in pull 3");
    expect(!contains(h, "explicitCi = nullptr"),
           "INV-1: explicitCi default value retired in pull 3");
    EXPECT_EQ(0, expect_failures());
}

// INV-2 — diagnostic envelopes retired. No `debug` blocks,
// no `m_main_ptr` / `this_rc_ptr` / `ci_via_getter_null` fields.
TEST(token_usage_no_ci_diagnostic, Inv2DiagnosticEnvelopesRetired) {
    expect_reset();
    const std::string cpp = ants_test::slurpRemoteControl();
    // The brace-matched cmdTokenUsage body: covers the whole function
    // however it grows, and cannot bleed into the next one.
    const std::string region = ants_test::slurpFunctionBody(
        cpp, "RemoteControl::cmdTokenUsage(const QJsonObject &req,");
    ASSERT_FALSE(region.empty())
        << "INV-2 precondition: cmdTokenUsage definition missing";
    expect(!contains(region, "\"m_main_ptr\""),
           "INV-2: m_main_ptr debug field retired");
    expect(!contains(region, "\"ci_via_getter_null\""),
           "INV-2: ci_via_getter_null debug field retired");
    expect(!contains(region, "env[\"debug\"]"),
           "INV-2: env[\"debug\"] assignment retired");
    EXPECT_EQ(0, expect_failures());
}

// INV-3 — m_main->claudeIntegration() fallback retired inside
// cmdTokenUsage. The lookup was the observed-null path; with the
// only caller supplying explicitCi, the fallback is dead code.
TEST(token_usage_no_ci_diagnostic, Inv3FallbackRetired) {
    expect_reset();
    const std::string cpp = ants_test::slurpRemoteControl();
    const std::string region = ants_test::slurpFunctionBody(
        cpp, "RemoteControl::cmdTokenUsage(const QJsonObject &req,");
    ASSERT_FALSE(region.empty())
        << "INV-3 precondition: cmdTokenUsage definition missing";
    expect(!contains(region, "m_main->claudeIntegration()"),
           "INV-3: m_main->claudeIntegration() fallback retired "
           "(only the lambda calls this; explicitCi is canonical)");
    expect(!contains(region, "\"no_claude_integration\""),
           "INV-3: no_claude_integration literal retired");
    expect(!contains(region, "\"no_main\""),
           "INV-3: no_main literal retired");
    EXPECT_EQ(0, expect_failures());
}

// INV-4 — success path clean: no debug field, success envelope
// unchanged from the pre-1422 shape.
TEST(token_usage_no_ci_diagnostic, Inv4SuccessPathClean) {
    expect_reset();
    const std::string cpp = ants_test::slurpRemoteControl();
    // ANTS-4727 — `env["ok"] = true;` occurs in several sibling verbs; only
    // the order of the TUs in ANTS_RC_SOURCES puts cmdTokenUsage's first. A
    // new one in an earlier TU would move this window onto another verb's
    // success path silently. Scoped to the function under test.
    // ANTS-3573 — bound the region by the FUNCTION BODY, not by a byte
    // count. The old `substr(pos, 2000)` window slid `env["calls"]` out of
    // view as soon as the verb's success path grew past 2 KiB, turning a
    // satisfied invariant red with nothing wrong in the code it guards —
    // and the brace-matched extract cannot run past the function either,
    // which the fixed window could.
    const std::string body = ants_test::slurpFunctionBody(
        cpp, "QJsonDocument RemoteControl::cmdTokenUsage");
    ASSERT_FALSE(body.empty())
        << "INV-4 precondition: cmdTokenUsage body not extractable";
    const auto pos = body.find("env[\"ok\"] = true;");
    ASSERT_NE(pos, std::string::npos)
        << "INV-4 precondition: cmdTokenUsage success path "
           "missing (env[\"ok\"] = true; not found)";
    const std::string region = body.substr(pos);
    expect(!contains(region, "env[\"debug\"]"),
           "INV-4: success path must not assign a debug field");
    // ANTS-5262 — calls[] comes from the shared sessionFieldsJson, which
    // builds the envelope the success path then completes.
    expect(contains(body, "TokenUsageEngine::sessionFieldsJson(snap)"),
           "INV-4: success path builds the session fields, calls[] included");
    EXPECT_EQ(0, expect_failures());
}

// INV-5 — lambda passes m_claudeIntegration directly. No
// lambdaThisPtr forwarding (the diagnostic envelope is gone).
TEST(token_usage_no_ci_diagnostic, Inv5LambdaPassesCiDirectly) {
    expect_reset();
    const std::string mw = ants_test::slurpMainWindow();
    // The whole registration call, capture list included, up to the
    // `});` that closes it.
    const std::string region = ants_test::regionBetween(
        mw, "registerToolProvider(\"token_usage\"", "});");
    ASSERT_FALSE(region.empty())
        << "INV-5 precondition: token_usage registration missing "
           "from mainwindow.cpp";
    expect(contains(region,
        "cmdTokenUsage(args, m_claudeIntegration)"),
           "INV-5: lambda calls cmdTokenUsage with args + ci only");
    expect(!contains(region, "reinterpret_cast<quintptr>(this)"),
           "INV-5: lambdaThisPtr forwarding retired in pull 3");
    EXPECT_EQ(0, expect_failures());
}
