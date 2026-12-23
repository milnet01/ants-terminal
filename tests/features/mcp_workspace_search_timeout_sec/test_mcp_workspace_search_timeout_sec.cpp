// ANTS-1565 — feature-conformance test for the workspace_search
// configurable wall-clock budget. Source-scrapes remotecontrol.cpp
// (engine) + claudeintegration.cpp (schema/description). Pure-function,
// no live PTY / rg required.

#include "../../_support/expect.h"

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"

#include <regex>
#include <string>

#include "remotecontrol.h"

#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>

ANTS_TEST_SCOPE();

namespace {


bool contains(const std::string &hay, const std::string &needle) {
    return hay.find(needle) != std::string::npos;
}

// One function's body, comments gone, so another verb's text cannot satisfy a
// check.
std::string fn(const char *anchor) {
    return ants_test::slurpFunctionBody(
        ants_test::stripComments(ants_test::slurpRemoteControl()), anchor);
}

}  // namespace

// INV-1 — default budget constant raised from 2000 to 5000.
TEST(mcp_workspace_search_timeout_sec, Inv1DefaultBudgetIs5s) {
    expect_reset();
    const std::string rc = ants_test::slurpRemoteControl();
    std::regex defaultRe(
        R"(constexpr\s+int\s+kWorkspaceSearchHardKillMs\s*=\s*5000\b)");
    expect(std::regex_search(rc, defaultRe),
           "INV-1: kWorkspaceSearchHardKillMs constant is not 5000 — "
           "ANTS-1565 raised it from 2000 (ANTS-1248)");
    EXPECT_EQ(0, expect_failures());
}

// INV-2 — min/max budget constants are present and `cmdWorkspaceSearch`
// parses `timeout_sec` against them.
TEST(mcp_workspace_search_timeout_sec, Inv2TimeoutSecClampConstants) {
    expect_reset();
    const std::string rc = ants_test::slurpRemoteControl();
    expect(contains(rc, "kWorkspaceSearchMinBudgetMs"),
           "INV-2a: kWorkspaceSearchMinBudgetMs constant is missing");
    expect(contains(rc, "kWorkspaceSearchMaxBudgetMs"),
           "INV-2b: kWorkspaceSearchMaxBudgetMs constant is missing");
    std::regex minRe(
        R"(constexpr\s+int\s+kWorkspaceSearchMinBudgetMs\s*=\s*1000\b)");
    std::regex maxRe(
        R"(constexpr\s+int\s+kWorkspaceSearchMaxBudgetMs\s*=\s*30000\b)");
    expect(std::regex_search(rc, minRe),
           "INV-2c: kWorkspaceSearchMinBudgetMs is not 1000");
    expect(std::regex_search(rc, maxRe),
           "INV-2d: kWorkspaceSearchMaxBudgetMs is not 30000");
    EXPECT_EQ(0, expect_failures());

    // The verb itself: an in-range value is taken, anything else is the default.
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    QFile f(tmp.filePath(QStringLiteral("a.txt")));
    ASSERT_TRUE(f.open(QIODevice::WriteOnly));
    f.write("needle\n");
    f.close();
    const auto echoed = [&](int asked) {
        RemoteControl remote(nullptr);
        QJsonObject req;
        req[QStringLiteral("caller_cwd")]  = tmp.path();
        req[QStringLiteral("pattern")]     = QStringLiteral("needle");
        req[QStringLiteral("timeout_sec")] = asked;
        req[QStringLiteral("verbose")]     = true;
        const QJsonObject o = remote.cmdWorkspaceSearch(req).object();
        EXPECT_TRUE(o.value(QStringLiteral("ok")).toBool())
            << QJsonDocument(o).toJson().toStdString();
        return o.value(QStringLiteral("timeout_sec")).toInt(-1);
    };
    EXPECT_EQ(echoed(2), 2);
    EXPECT_EQ(echoed(30), 30);
    EXPECT_EQ(echoed(0), 5);
    EXPECT_EQ(echoed(31), 5);
    EXPECT_EQ(echoed(99), 5);
}

// INV-3 — hard-kill error envelope carries the fallback `hint` field
// and references the effective budget (not the hard-coded 2 s string).
TEST(mcp_workspace_search_timeout_sec, Inv3HardKillEnvelopeHasHint) {
    expect_reset();
    // The hard-kill arm alone: many other verbs set a "hint".
    const std::string arm = ants_test::regionBetween(
        fn("WsSearch::classifyRun("),
        "if (run.hardKilled && nothingFound)",
        "if (parseBudgetExceeded && nothingFound)");
    ASSERT_FALSE(arm.empty());
    expect(contains(arm, "o[\"hint\"]"),
           "INV-3a: the hard-kill envelope carries no \"hint\" field");
    expect(contains(arm, "narrower lane= or glob= filter") &&
           contains(arm, "raise timeout_sec") &&
           contains(arm, "Bash rg"),
           "INV-3b: hard-kill envelope hint does not name the three "
           "viable next steps (narrower filter / raise timeout_sec / "
           "fall back to Bash rg)");
    EXPECT_EQ(0, expect_failures());
}

// INV-4 — both ok:true and hard-kill envelopes echo the effective
// timeout_sec value.
TEST(mcp_workspace_search_timeout_sec, Inv4ResponseEchoesTimeoutSec) {
    expect_reset();
    const std::string rc = ants_test::slurpRemoteControl();
    // ok:true path: out["timeout_sec"] = budgetSec;
    expect(contains(rc, "out[\"timeout_sec\"]"),
           "INV-4a: ok:true envelope does not set out[\"timeout_sec\"] "
           "with the effective budget");
    // hard-kill path: o["timeout_sec"] = budgetSec;
    expect(contains(rc, "o[\"timeout_sec\"]"),
           "INV-4b: hard-kill envelope does not set o[\"timeout_sec\"] "
           "with the effective budget");
    EXPECT_EQ(0, expect_failures());
}

// INV-5 — the workspace_search inputSchema declares `timeout_sec` as
// an integer with default 5, minimum 1, maximum 30.
TEST(mcp_workspace_search_timeout_sec, Inv5SchemaDeclaresTimeoutSec) {
    expect_reset();
    const std::string ci = ants_test::slurpClaudeIntegration();
    const size_t wsAnchor = ci.find("\"workspace_search\"");
    ASSERT_NE(wsAnchor, std::string::npos)
        << "workspace_search registration not found in claudeintegration.cpp";
    // ANTS-3720 — was a fixed-byte window, widened six times (8000 → 12000 →
    // 16000 → 20000 → 22000 → 24000 → 32000) as SIBLING properties grew ahead
    // of timeout_sec. The descriptor block now bounds itself.
    const std::string window =
        ants_test::mcpToolDescriptor(ci, "workspace_search");
    ASSERT_FALSE(window.empty());
    expect(contains(window, "props[\"timeout_sec\"]       = timeoutSecProp;"),
           "INV-5a: workspace_search inputSchema does not declare a "
           "\"timeout_sec\" property");
    // The property's own statements: sibling properties have bounds too.
    const std::string prop = ants_test::squashWhitespace(
        ants_test::regionBetween(window, "QJsonObject timeoutSecProp;",
                                 "QJsonObject "
                                 "maxBytesProp;"));
    ASSERT_FALSE(prop.empty());
    for (const char *row : {"timeoutSecProp[\"type\"] = \"integer\";",
                            "timeoutSecProp[\"default\"] = 5;",
                            "timeoutSecProp[\"minimum\"] = 1;",
                            "timeoutSecProp[\"maximum\"] = 30;"}) {
        expect(contains(prop, row), "INV-5c: timeout_sec property", row);
    }
    EXPECT_EQ(0, expect_failures());
}

// INV-6 — the workspace_search tool description mentions the new
// timeout_sec arg and the 5 s default.
TEST(mcp_workspace_search_timeout_sec, Inv6DescriptionMentionsTimeoutSec) {
    expect_reset();
    const std::string ci = ants_test::slurpClaudeIntegration();
    const size_t wsAnchor = ci.find("\"workspace_search\"");
    ASSERT_NE(wsAnchor, std::string::npos);
    // ANTS-3720 — self-sizing descriptor block; see INV-5a above.
    const std::string window =
        ants_test::mcpToolDescriptor(ci, "workspace_search");
    ASSERT_FALSE(window.empty());
    // The description's own words; the property alone also says "timeout_sec".
    expect(contains(window, "timeout_sec (default 5, range [1,30] "),
           "INV-6a: workspace_search description does not give timeout_sec "
           "its default and range");
    expect(contains(window, "ANTS-1565"),
           "INV-6b: workspace_search description does not anchor the "
           "ANTS-1565 spec ID");
    EXPECT_EQ(0, expect_failures());
}

// INV-7 (ANTS-5893) — out of range means the default, not the nearest bound.
TEST(mcp_workspace_search_timeout_sec, Inv7DescriptionDoesNotSayClamped) {
    const std::string src = ants_test::slurpClaudeIntegration();
    EXPECT_EQ(src.find("Clamped to [1, 30]"), std::string::npos);
    EXPECT_NE(src.find("Accepted range [1, 30]"), std::string::npos);
}
