// ANTS-1399 — feature-conformance test for the tool_info MCP verb.
// Source-scrape pattern.

#include "../../_support/expect.h"

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"
#include "mcptoolinfo.h"

#include <QJsonArray>
#include <QJsonDocument>

#include <string>

ANTS_TEST_SCOPE();

namespace {


bool contains(const std::string &hay, const std::string &needle) {
    return hay.find(needle) != std::string::npos;
}

// ANTS-1597 — read the ~200 KB claudeintegration.cpp once and share it
// across all TESTs instead of re-slurping it per case.
const std::string &ciSource() {
    static const std::string s =
        ants_test::slurpClaudeIntegration();
    return s;
}

}  // namespace

// INV-1 — tool_info declared as a tool in tools/list with
// required name + additionalProperties:false.
TEST(mcp_tool_info_verb, Inv1DescriptorDeclared) {
    expect_reset();
    const std::string &ci = ciSource();
    // The bare name also appears in the dispatcher and the contract table.
    expect(contains(ci, "t[\"name\"] = \"tool_info\";"),
           "INV-1: tool_info descriptor declared in tools/list");
    expect(contains(ci, "ANTS-1399-INV-1"),
           "INV-1 anchor comment present");
    EXPECT_EQ(0, expect_failures());
}

// INV-2 — tools/list end stores tools into m_lastToolsList.
TEST(mcp_tool_info_verb, Inv2SnapshotPopulatedOnToolsList) {
    expect_reset();
    const std::string &ci = ciSource();
    expect(contains(ci, "ANTS-1399-INV-2"),
           "INV-2 anchor comment present");
    expect(contains(ci, "m_lastToolsList = tools"),
           "INV-2: snapshot assignment present at tools/list end");
    EXPECT_EQ(0, expect_failures());
}

// INV-3 — handler scans m_lastToolsList and emits the
// per-tool descriptor slice.
TEST(mcp_tool_info_verb, Inv3HandlerEmitsDescriptorSlice) {
    expect_reset();
    const std::string &ci = ciSource();
    expect(contains(ci, "ANTS-1399-INV-3"),
           "INV-3 anchor comment present");
    const std::string region = ants_test::stripComments(
        ants_test::slurpFunctionBody(ci, "QString ClaudeIntegration::toolInfoReply("));
    ASSERT_FALSE(region.empty());
    for (const char *row : {"std::as_const(m_lastToolsList)",
                            "env[\"name\"]        = match.value(",
                            "env[\"description\"] = match.value(",
                            "env[\"inputSchema\"] = match.value("}) {
        expect(contains(region, row), "INV-3: descriptor slice", row);
    }
    EXPECT_EQ(0, expect_failures());
}

// INV-4 — unknown-name emits code:"unknown_tool" + available[].
TEST(mcp_tool_info_verb, Inv4UnknownToolEnvelope) {
    expect_reset();
    const std::string &ci = ciSource();
    expect(contains(ci, "\"unknown_tool\""),
           "INV-4: unknown_tool code literal present");
    expect(contains(ci, "\"available\""),
           "INV-4: available[] field emitted on the "
           "unknown-tool envelope");
    EXPECT_EQ(0, expect_failures());
}

// INV-5 — missing-name emits code:"missing_name".
TEST(mcp_tool_info_verb, Inv5MissingNameEnvelope) {
    expect_reset();
    const std::string &ci = ciSource();
    expect(contains(ci, "\"missing_name\""),
           "INV-5: missing_name code literal present");
    EXPECT_EQ(0, expect_failures());
}

// INV-6 — cold-snapshot emits code:"tools_not_ready".
TEST(mcp_tool_info_verb, Inv6ColdSnapshotEnvelope) {
    expect_reset();
    const std::string &ci = ciSource();
    expect(contains(ci, "\"tools_not_ready\""),
           "INV-6: tools_not_ready code literal present");
    EXPECT_EQ(0, expect_failures());
}

// INV-7 — classified ProcessGlobal in callerCwdContractFor.
TEST(mcp_tool_info_verb, Inv7ContractIsProcessGlobal) {
    expect_reset();
    const std::string &ci = ciSource();
    const auto helperPos = ci.find(
        "callerCwdContractFor(const QString &toolName)");
    ASSERT_NE(helperPos, std::string::npos)
        << "INV-7 precondition: callerCwdContractFor helper "
           "missing from claudeintegration.cpp";
    const auto helperEnd = ci.find("\n}\n", helperPos);
    ASSERT_NE(helperEnd, std::string::npos);
    const std::string body = ci.substr(helperPos,
                                       helperEnd - helperPos);
    const auto pos = body.find("\"tool_info\"");
    ASSERT_NE(pos, std::string::npos)
        << "INV-7: tool_info missing from callerCwdContractFor "
           "classification table";
    const auto eol = body.find('\n', pos);
    ASSERT_NE(eol, std::string::npos);
    const std::string line = body.substr(pos, eol - pos);
    expect(line.find("C::ProcessGlobal") != std::string::npos,
           "INV-7: tool_info must be ProcessGlobal — reads the "
           "process-wide tool registry, not per-tab state");
    EXPECT_EQ(0, expect_failures());
}

// INV-8 — handler dispatched inline alongside get_session_info,
// not via m_toolProviders.
TEST(mcp_tool_info_verb, Inv8DispatchedInline) {
    expect_reset();
    const std::string &ci = ciSource();
    // ANTS-7422 — the inline tools are the kInlineTools table, and the
    // dispatcher consults it before the m_toolProviders lookup.
    const std::string table = ants_test::regionBetween(
        ci, "ClaudeIntegration::kInlineTools{{", "}};");
    ASSERT_FALSE(table.empty())
        << "INV-8 precondition: kInlineTools table missing";
    expect(contains(table, "{\"tool_info\",        &ClaudeIntegration::toolInfoReply}"),
           "INV-8: tool_info must be dispatched inline next to "
           "get_session_info (kInlineTools)");
    const std::string call = ants_test::slurpFunctionBody(
        ci, "void ClaudeIntegration::mcpToolsCall(");
    const auto inlineAt = call.find("inlineTool(toolName))");
    const auto registryAt = call.find("} else if (auto it = m_toolProviders.find(toolName);");
    expect(inlineAt != std::string::npos && registryAt != std::string::npos &&
               inlineAt < registryAt,
           "INV-8: the dispatcher answers an inline tool before the "
           "m_toolProviders lookup");
    EXPECT_EQ(0, expect_failures());
}

// ---- ANTS-1985 — catalog mode (INV-9..INV-13) -------------------
// These continue the invariant sequence already owned by this test
// home (ANTS-1399 INV-1..8); see docs/specs/ANTS-1985-tool-info-catalog-true-one.md § 3.

// Scope a substring to the tool_info descriptor registration block:
// from `t["name"] = "tool_info";` to the next `tools.append(t);`.
static std::string toolInfoDescriptorBlock(const std::string &ci) {
    const auto start = ci.find("t[\"name\"] = \"tool_info\";");
    if (start == std::string::npos) return std::string();
    const auto end = ci.find("tools.append(t);", start);
    if (end == std::string::npos) return ci.substr(start);
    return ci.substr(start, end - start);
}

// The inline tool_info handler: ClaudeIntegration::toolInfoReply's body.
static std::string toolInfoHandlerRegion(const std::string &ci) {
    return ants_test::slurpFunctionBody(ci, "QString ClaudeIntegration::toolInfoReply(");
}

// INV-9 — descriptor declares a boolean `catalog` property and no
// longer lists `name` in `required`.
TEST(mcp_tool_info_verb, Inv9CatalogPropertyDeclared) {
    expect_reset();
    const std::string &ci = ciSource();
    const std::string block = toolInfoDescriptorBlock(ci);
    ASSERT_FALSE(block.empty())
        << "INV-9 precondition: tool_info descriptor block missing";
    expect(contains(block, "props[\"catalog\"]"),
           "INV-9: tool_info descriptor declares a `catalog` property");
    expect(contains(block, "catalogProp[\"type\"] = \"boolean\""),
           "INV-9: `catalog` property is typed boolean");
    // The descriptor assigns its schema itself and gives it no `required`
    // key: name mode needs `name`, catalog mode needs `catalog`.
    ASSERT_TRUE(contains(block, "t[\"inputSchema\"] = schema;"));
    expect(!ants_test::mcpRequiresArg(block, "name") &&
               !contains(ants_test::stripComments(block), "required"),
           "INV-9: `name` is no longer appended to the tool_info "
           "schema's required array");
    EXPECT_EQ(0, expect_failures());
}

// INV-10 — catalog branch returns the grouped envelope keys.
TEST(mcp_tool_info_verb, Inv10CatalogEnvelope) {
    expect_reset();
    const std::string &ci = ciSource();
    const std::string region = toolInfoHandlerRegion(ci);
    ASSERT_FALSE(region.empty())
        << "INV-10 precondition: tool_info handler region missing";
    expect(contains(region, "catalogMode"),
           "INV-10: handler reads a catalogMode flag");
    expect(contains(region, "env[\"catalog\"]"),
           "INV-10: catalog branch emits the `catalog` envelope key");
    expect(contains(region, "env[\"tool_count\"]"),
           "INV-10: catalog branch emits `tool_count`");
    expect(contains(region, "env[\"category_count\"]"),
           "INV-10: catalog branch emits `category_count`");
    EXPECT_EQ(0, expect_failures());
}

// INV-11 — catalog mode with an empty snapshot emits tools_not_ready.
TEST(mcp_tool_info_verb, Inv11CatalogColdSnapshot) {
    expect_reset();
    const std::string &ci = ciSource();
    const std::string region = toolInfoHandlerRegion(ci);
    ASSERT_FALSE(region.empty());
    // The catalog sub-block runs from `if (catalogMode)` to the
    // `} else if (reqName.isEmpty())` that starts the legacy chain.
    const auto cstart = region.find("if (catalogMode)");
    const auto cend = region.find("} else if (reqName.isEmpty())");
    ASSERT_NE(cstart, std::string::npos)
        << "INV-11: catalogMode branch missing";
    ASSERT_NE(cend, std::string::npos)
        << "INV-11: legacy missing_name branch missing after catalog";
    ASSERT_LT(cstart, cend)
        << "INV-11: catalog branch must precede the missing_name guard";
    const std::string catalogBlock = region.substr(cstart, cend - cstart);
    expect(contains(catalogBlock, "tools_not_ready"),
           "INV-11: empty snapshot in catalog mode emits "
           "tools_not_ready");
    EXPECT_EQ(0, expect_failures());
}

// INV-12 — category derived from the [<kind>] prefix with an `other`
// fallback; categories + names emitted in sorted order (QMap).
TEST(mcp_tool_info_verb, Inv12CategoryDerivationSorted) {
    expect_reset();
    const std::string &ci = ciSource();
    const std::string region = toolInfoHandlerRegion(ci);
    ASSERT_FALSE(region.empty());
    expect(contains(region, "categoryOf"),
           "INV-12: a categoryOf helper parses the [<kind>] prefix");
    expect(contains(region, "QStringLiteral(\"other\")"),
           "INV-12: malformed/absent prefix falls back to `other`");
    expect(contains(region, "QMap<QString, QMap<QString, QString>>"),
           "INV-12: grouping via sorted QMap (categories + names "
           "emit in ascending order)");
    EXPECT_EQ(0, expect_failures());
}

// INV-13 — legacy branches survive: missing_name + unknown_tool still
// present, and the catalog branch is gated on the explicit flag (not
// on empty name).
TEST(mcp_tool_info_verb, Inv13LegacyBranchesIntact) {
    expect_reset();
    const std::string &ci = ciSource();
    const std::string region = toolInfoHandlerRegion(ci);
    ASSERT_FALSE(region.empty());
    expect(contains(region, "missing_name"),
           "INV-13: missing_name branch preserved");
    expect(contains(region, "unknown_tool"),
           "INV-13: unknown_tool branch preserved");
    expect(contains(region, "argsObj.value(QStringLiteral(\"catalog\"))"),
           "INV-13: catalog mode gated on the explicit `catalog` arg, "
           "never on empty name");
    EXPECT_EQ(0, expect_failures());
}

// ---------------------------------------------------------- ANTS-6829 -----
// tool_info {name, op} — one op's slice of a descriptor (mcp::toolInfoForOp).

namespace {

QJsonObject prop(const QString &description) {
    return QJsonObject{{QStringLiteral("type"), QStringLiteral("string")},
                       {QStringLiteral("description"), description}};
}

// A verb with two ops, "add" and "drop", described the way real ones are.
QJsonObject twoOpVerb() {
    QJsonObject op = prop(QStringLiteral(
        "Default \"add\". \"add\" files a row. It needs `row`. "
        "\"drop\" removes a row. It needs `id`."));
    op[QStringLiteral("enum")] = QJsonArray{QStringLiteral("add"), QStringLiteral("drop")};
    QJsonObject nested{{QStringLiteral("type"), QStringLiteral("array")},
                       {QStringLiteral("items"), prop(QStringLiteral("Used by op:\"drop\" only."))}};
    return QJsonObject{
        {QStringLiteral("name"), QStringLiteral("demo")},
        {QStringLiteral("description"), QStringLiteral("[demo] Files and drops rows.")},
        {QStringLiteral("selection_hint"), QStringLiteral("Rows.")},
        {QStringLiteral("detail"), QStringLiteral(
            "Rows live in a table. op:\"add\" appends at the end. Order is kept. "
            "op:\"drop\" leaves a gap. Gaps are never refilled.")},
        {QStringLiteral("inputSchema"), QJsonObject{
            {QStringLiteral("type"), QStringLiteral("object")},
            {QStringLiteral("properties"), QJsonObject{
                {QStringLiteral("op"), op},
                {QStringLiteral("caller_cwd"), prop(QStringLiteral("Your $PWD."))},
                {QStringLiteral("row"), prop(QStringLiteral("op:\"add\": the row."))},
                {QStringLiteral("id"), prop(QStringLiteral("op:\"drop\": the row's id."))},
                {QStringLiteral("ids"), nested}}},
            {QStringLiteral("required"), QJsonArray{QStringLiteral("caller_cwd"),
                                                    QStringLiteral("id")}}}},
    };
}

}  // namespace

TEST(mcp_tool_info_verb, Ants6829SliceKeepsOneOpsArgumentsAndProse) {
    const QJsonObject out = mcp::toolInfoForOp(twoOpVerb(), QStringLiteral("add"));
    const std::string dump = QJsonDocument(out).toJson().toStdString();
    ASSERT_TRUE(out.value(QStringLiteral("ok")).toBool()) << dump;
    const QJsonObject schema = out.value(QStringLiteral("inputSchema")).toObject();
    const QJsonObject props = schema.value(QStringLiteral("properties")).toObject();
    EXPECT_TRUE(props.contains(QStringLiteral("row"))) << "names the op";
    EXPECT_TRUE(props.contains(QStringLiteral("caller_cwd"))) << "names no op";
    EXPECT_FALSE(props.contains(QStringLiteral("id"))) << dump;
    EXPECT_FALSE(props.contains(QStringLiteral("ids"))) << "a nested description counts";
    EXPECT_FALSE(props.contains(QStringLiteral("op"))) << "its prose is in op_detail";
    EXPECT_EQ(out.value(QStringLiteral("other_arguments")).toArray(),
              (QJsonArray{QStringLiteral("id"), QStringLiteral("ids")}));
    EXPECT_EQ(schema.value(QStringLiteral("required")).toArray(),
              QJsonArray{QStringLiteral("caller_cwd")});
    EXPECT_EQ(out.value(QStringLiteral("op_detail")).toString(),
              QStringLiteral("op:\"add\" appends at the end. Order is kept. "
                             "Default \"add\". \"add\" files a row. It needs `row`."))
        << "a run carries the sentences after it that name no op";
    EXPECT_EQ(out.value(QStringLiteral("description")).toString(),
              QStringLiteral("[demo] Files and drops rows."));
}

TEST(mcp_tool_info_verb, Ants6829UnknownOpAndOplessVerbRefuse) {
    const QJsonObject unknown = mcp::toolInfoForOp(twoOpVerb(), QStringLiteral("move"));
    EXPECT_EQ(unknown.value(QStringLiteral("code")).toString(), QStringLiteral("unknown_op"));
    EXPECT_EQ(unknown.value(QStringLiteral("ops")).toArray(),
              (QJsonArray{QStringLiteral("add"), QStringLiteral("drop")}));

    QJsonObject opless = twoOpVerb();
    QJsonObject schema = opless.value(QStringLiteral("inputSchema")).toObject();
    QJsonObject props = schema.value(QStringLiteral("properties")).toObject();
    props.remove(QStringLiteral("op"));
    schema[QStringLiteral("properties")] = props;
    opless[QStringLiteral("inputSchema")] = schema;
    const QJsonObject none = mcp::toolInfoForOp(opless, QStringLiteral("add"));
    EXPECT_EQ(none.value(QStringLiteral("code")).toString(), QStringLiteral("bad_args"));
}
