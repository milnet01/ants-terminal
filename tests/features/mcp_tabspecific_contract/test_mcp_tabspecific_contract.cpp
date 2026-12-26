// Feature-conformance test for ANTS-1415 Phase 3b — TabSpecific
// caller_cwd contract enforcement. Source-scrape against
// claudeintegration.cpp + the mcp-error-codes standard.
// See tests/features/mcp_tabspecific_contract/spec.md.

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"
#include "../standalone_mcp_server/mcpd_session.h"
#include "../standalone_mcp_server/stub_terminal.h"

#include <QTemporaryDir>

#include <string>
#include "../../_support/testfiles.h"

#ifndef ANTS_CLAUDEINTEGRATION_SOURCES
#error "ANTS_CLAUDEINTEGRATION_SOURCES compile definition required"
#endif
#ifndef ANTS_SOURCE_DIR
#error "ANTS_SOURCE_DIR compile definition required"
#endif

// INV-1 — error-code doc row.
TEST(McpTabSpecificContract, Inv1ErrorCodeDocumented) {
    const std::string doc =
        ants_test::slurpFile(std::string(ANTS_SOURCE_DIR) + "/docs/standards/mcp-error-codes.md");
    ASSERT_FALSE(doc.empty()) << "could not read mcp-error-codes.md";
    EXPECT_TRUE(ants_test::contains(doc, "tab_or_cwd_required"))
        << "ANTS-1415 INV-1: tab_or_cwd_required row missing from "
           "mcp-error-codes.md § 3";
}

// INV-2 — refusal block present in the tools/call dispatch.
TEST(McpTabSpecificContract, Inv2RefusalBlockPresent) {
    const std::string cc = ants_test::slurpClaudeIntegration();
    ASSERT_FALSE(cc.empty());
    // ANTS-3681 / ANTS-6223 — the whole tools/call handler, brace-matched,
    // not a byte window.
    const std::string region = ants_test::slurpFunctionBody(
        cc, "void ClaudeIntegration::mcpToolsCall(");
    ASSERT_FALSE(region.empty()) << "tools/call branch missing";
    EXPECT_TRUE(ants_test::contains(region, "\"tab_or_cwd_required\""))
        << "ANTS-1415 INV-2: code literal missing";
    EXPECT_TRUE(ants_test::contains(region, "contract == CallerCwdContract::TabSpecific"))
        << "ANTS-1415 INV-2: TabSpecific contract guard missing";
    EXPECT_TRUE(ants_test::contains(region, "callerCwd.isEmpty() && !hasTab"))
        << "ANTS-1415 INV-2: refusal condition (empty cwd && no tab) missing";
}

// INV-3 — ordering: after caller_cwd_required, before the cache gate.
TEST(McpTabSpecificContract, Inv3OrderedAfterRequiredBeforeCache) {
    const std::string cc = ants_test::slurpClaudeIntegration();
    ASSERT_FALSE(cc.empty());
    const auto reqAt   = cc.find("env[\"code\"]  = QStringLiteral(\"caller_cwd_required\")");
    const auto tabAt   = cc.find("env[\"code\"] = QStringLiteral(\"tab_or_cwd_required\")");
    const auto cacheAt = cc.find("!toolHandled && isIdempotentReadTool(toolName)");
    ASSERT_NE(reqAt,   std::string::npos) << "caller_cwd_required refusal not found";
    ASSERT_NE(tabAt,   std::string::npos) << "tab_or_cwd_required refusal not found";
    ASSERT_NE(cacheAt, std::string::npos) << "idempotent-read cache gate not found";
    EXPECT_LT(reqAt, tabAt)
        << "ANTS-1415 INV-3: TabSpecific refusal must come AFTER the "
           "Required refusal";
    EXPECT_LT(tabAt, cacheAt)
        << "ANTS-1415 INV-3: TabSpecific refusal must come BEFORE the "
           "idempotent-read cache gate (so refusals bypass the cache)";
}

// INV-4 — tabSpecificAcceptsTabIndex membership.
TEST(McpTabSpecificContract, Inv4TabRoutingHelperMembership) {
    const std::string cc = ants_test::slurpClaudeIntegration();
    ASSERT_FALSE(cc.empty());
    // ANTS-3681 — the helper's brace-matched body, not a byte window.
    const std::string body = ants_test::slurpFunctionBody(
        cc, "tabSpecificAcceptsTabIndex(const QString &toolName)");
    ASSERT_FALSE(body.empty())
        << "ANTS-1415 INV-4: tabSpecificAcceptsTabIndex helper missing";
    EXPECT_TRUE(ants_test::contains(body, "\"get_text\""))
        << "ANTS-1415 INV-4: get_text must be a tab-routing tool";
    EXPECT_TRUE(ants_test::contains(body, "\"recent_errors\""))
        << "ANTS-1415 INV-4: recent_errors must be a tab-routing tool";
    // The four cwd-only tools must NOT appear in the helper body.
    for (const char *cwdOnly : {"\"get_scrollback\"", "\"get_last_command\"",
                                "\"get_environment\"", "\"get_cwd\""}) {
        EXPECT_FALSE(ants_test::contains(body, cwdOnly))
            << "ANTS-1415 INV-4: cwd-only tool " << cwdOnly
            << " must NOT be treated as tab-routing (a stray tab would "
               "bypass the gate)";
    }
}

// INV-8 — refusal sets dispatchResult for the failed-call accumulator.
TEST(McpTabSpecificContract, Inv8DispatchResultRouted) {
    const std::string cc = ants_test::slurpClaudeIntegration();
    ASSERT_FALSE(cc.empty());
    // ANTS-7422 — the block refuses through refuse(), which sets
    // dispatchResult from the envelope's code.
    const std::string block = ants_test::regionBetween(
        cc, "env[\"code\"] = QStringLiteral(\"tab_or_cwd_required\")", "}\n");
    const std::string refuse = ants_test::regionBetween(
        cc, "const auto refuse = [&](const QJsonObject &env) {", "};");
    EXPECT_TRUE(ants_test::contains(block, "refuse(env);") &&
                ants_test::contains(refuse, "dispatchResult = env.value(QStringLiteral(\"code\"))"))
        << "ANTS-1415 INV-8: refusal must set dispatchResult so "
           "recordDispatch counts it as failed";
}

// INV-9 — all six tools still classified TabSpecific (no reclassification).
TEST(McpTabSpecificContract, Inv9SixToolsStillTabSpecific) {
    const std::string cc = ants_test::slurpClaudeIntegration();
    ASSERT_FALSE(cc.empty());
    const auto pos = cc.find("callerCwdContractFor(const QString &toolName)");
    ASSERT_NE(pos, std::string::npos) << "callerCwdContractFor missing";
    const auto end = cc.find("\n}\n", pos);
    ASSERT_NE(end, std::string::npos);
    const std::string body = cc.substr(pos, end - pos);
    for (const char *tool : {"\"get_text\"", "\"recent_errors\"",
                             "\"get_scrollback\"", "\"get_last_command\"",
                             "\"get_environment\"", "\"get_cwd\""}) {
        const auto p = body.find(tool);
        ASSERT_NE(p, std::string::npos)
            << "ANTS-1415 INV-9: " << tool << " missing from "
               "callerCwdContractFor";
        const auto eol = body.find('\n', p);
        const std::string line = body.substr(p, eol - p);
        EXPECT_TRUE(ants_test::contains(line, "C::TabSpecific;"))
            << "ANTS-1415 INV-9: " << tool
            << " must remain TabSpecific (no reclassification)";
    }
}

// ANTS-4932 INV-7 — ants-mcpd runs this gate before it forwards. With no
// routing key every TabSpecific verb refuses tab_or_cwd_required and nothing
// reaches the terminal; an integer `tab` is a routing key on the three verbs
// that accept one, and those forward. The ordering (INV-3 above) holds for
// ants-mcpd too: it runs the same pipeline source.
TEST(McpTabSpecificContract, Inv7McpdRefusesBeforeForwarding) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ants_test::StubTerminal stub(tmp.filePath(QStringLiteral("stub.sock")));
    ASSERT_TRUE(stub.listening());
    ants_test::McpdSession mcpd(QStringLiteral(ANTS_SOURCE_DIR), stub.path());
    ASSERT_TRUE(mcpd.started());

    const QStringList tabSpecific = {
        QStringLiteral("get_text"),       QStringLiteral("recent_errors"),
        QStringLiteral("last_selection"), QStringLiteral("get_scrollback"),
        QStringLiteral("get_last_command"), QStringLiteral("get_environment"),
        QStringLiteral("get_cwd")};
    for (const QString &verb : tabSpecific) {
        const QJsonObject r = mcpd.call(verb, {});
        EXPECT_EQ(r.value(QStringLiteral("code")).toString(),
                  QStringLiteral("tab_or_cwd_required"))
            << verb.toStdString() << ": "
            << QJsonDocument(r).toJson(QJsonDocument::Compact).toStdString();
    }
    EXPECT_TRUE(stub.requests().isEmpty()) << "a refused call reached the terminal";

    const QStringList acceptsTab = {QStringLiteral("get_text"),
                                    QStringLiteral("recent_errors"),
                                    QStringLiteral("last_selection")};
    for (const QString &verb : acceptsTab) {
        const QJsonObject r = mcpd.call(verb, QJsonObject{{"tab", 0}});
        EXPECT_TRUE(r.value(QStringLiteral("stub")).toBool())
            << verb.toStdString() << " with a tab index was not forwarded";
    }
    EXPECT_EQ(stub.requests().size(), acceptsTab.size());
}

// ANTS-8074 — with no tab to answer for, get_cwd refuses.
TEST(McpTabSpecificContract, Ants8074GetCwdNeverReportsTheProcessFolder) {
    const std::string mw = ants_test::slurpFile(std::string(ANTS_SOURCE_DIR) +
                                                "/src/mainwindow_mcp.cpp");
    const std::string body = ants_test::stripComments(ants_test::slurpFunctionBody(
        mw, "QString MainWindow::mcpGetCwd(const QJsonObject &args)"));
    ASSERT_FALSE(body.empty()) << "mcpGetCwd not found";
    EXPECT_EQ(body.find("currentPath"), std::string::npos);
    EXPECT_NE(body.find("no_terminal"), std::string::npos);
}
