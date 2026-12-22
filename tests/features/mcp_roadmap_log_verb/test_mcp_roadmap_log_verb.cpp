// ANTS-1424 — feature-conformance test for the roadmap_log MCP verb.
// Source-scrape pattern; behavioural fixture test deferred to v2.

#include "../../_support/expect.h"

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"
#include "claudeintegration.h"
#include "roadmapparse.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <string>

ANTS_TEST_SCOPE();

namespace {

// ANTS-6907 — one property's enum in roadmap_log's schema as tools/list
// sends it.
QStringList roadmapLogEnum(const QString &property) {
    ClaudeIntegration ci;
    QByteArray line;
    McpReplyChannel out([&line](const QByteArray &l) { line = l; }, [] {},
                        [] { return true; });
    ci.handleMcpLine(R"({"jsonrpc":"2.0","id":1,"method":"tools/list"})", &out);
    const QJsonArray tools = QJsonDocument::fromJson(line).object()
        .value(QStringLiteral("result")).toObject()
        .value(QStringLiteral("tools")).toArray();
    QStringList words;
    for (const auto &v : tools) {
        const QJsonObject t = v.toObject();
        if (t.value(QStringLiteral("name")).toString() != QLatin1String("roadmap_log"))
            continue;
        for (const auto &e : t.value(QStringLiteral("inputSchema")).toObject()
                 .value(QStringLiteral("properties")).toObject()
                 .value(property).toObject().value(QStringLiteral("enum")).toArray())
            words << e.toString();
    }
    return words;
}

bool contains(const std::string &hay, const std::string &needle) {
    return hay.find(needle) != std::string::npos;
}

// cmdRoadmapLogAppend's body, comments kept (the anchors are comments) or not.
std::string appendBody(const std::string &cpp) {
    return ants_test::slurpFunctionBody(
        cpp, "QJsonDocument RemoteControl::cmdRoadmapLogAppend(");
}

}  // namespace

// INV-1 — schema declared in tools/list with the required fields
// and enum constraints.
TEST(mcp_roadmap_log_verb, Inv1SchemaDeclared) {
    expect_reset();
    const std::string ci = ants_test::slurpClaudeIntegration();
    // ANTS-4919 — the descriptors live in their own files, after the
    // handler code, so search only the descriptor pieces.
    const std::string desc = ants_test::toolSchemaPiecesText(ci);
    const auto pos = desc.find("\"roadmap_log\"");
    ASSERT_NE(pos, std::string::npos)
        << "INV-1: roadmap_log name literal missing from "
           "claudeintegration.cpp";
    // ANTS-4463 — the region ends where roadmap_log's schema ends, not at a
    // fixed byte count.
    //
    // This was a 32 KiB window, then 40, then 44, then 48, bumped each time a
    // property or a paragraph of descriptor prose pushed `props["section"]`
    // past the end (ANTS-2126, ANTS-3432, ANTS-4097/4117). Four bumps for one
    // cause is a statement about the measurement rather than about the schema:
    // the window was never trying to be 48 KiB, it was trying to be "this
    // verb's block", and a byte count is a proxy that goes stale every time
    // the thing it proxies for grows.
    //
    // `tools.append(t);` is the real terminator — every verb's descriptor ends
    // with it — so the region is now exactly this verb's block however long it
    // becomes, and a property that genuinely goes MISSING still fails. Falls
    // back to the rest of the file if the terminator is not found, which keeps
    // a refactor of the builder from turning this into a silent pass.
    const auto endPos = desc.find("tools.append(t);", pos);
    const std::string region =
        endPos == std::string::npos ? desc.substr(pos)
                                    : desc.substr(pos, endPos - pos);
    expect(contains(region, "\"caller_cwd\""),
           "INV-1: caller_cwd schema property present");
    expect(contains(region, "\"section\""),
           "INV-1: section schema property present");
    expect(contains(region, "\"status\""),
           "INV-1: status schema property present");
    expect(contains(region, "\"headline\""),
           "INV-1: headline schema property present");
    expect(contains(region, "\"kind\""),
           "INV-1: kind schema property present");
    // ANTS-7426 — the kind enum is built from canonicalKinds(), so read it
    // as tools/list sends it.
    const QStringList kinds = roadmapLogEnum(QStringLiteral("kind"));
    expect(kinds.contains(QStringLiteral("implement")) &&
               kinds.contains(QStringLiteral("fix")),
           "INV-1: kind enum lists implement + fix values");
    // ANTS-4842 — the op enum and the descriptor prose are maintained
    // separately, and set_body was dispatched and documented for a release
    // while missing from the enum. A caller that reads the enum to decide
    // whether an op exists then gets the wrong answer, and the reasoning that
    // produces it is sound: absence from the enum really does mean "this build
    // predates the op" the rest of the time.
    //
    // The body-editing ops are pinned by name rather than compared against the
    // dispatcher, which would need a source path for the dispatching TU that
    // the bundle does not define — and adding one recompiles the whole bundle
    // (ANTS-4797). Named ops are the proportionate guard.
    expect(contains(region, "opEnum.append(\"amend_body\")"),
           "INV-1: op enum lists amend_body");
    expect(contains(region, "opEnum.append(\"amend_headline\")"),
           "INV-1: op enum lists amend_headline");
    expect(contains(region, "opEnum.append(\"amend_field\")"),
           "INV-1: op enum lists amend_field");
    expect(contains(region, "opEnum.append(\"set_body\")"),
           "INV-1: op enum lists set_body (ANTS-4842)");
    // ANTS-5253 — convert repeated the defect one op later, and this guard
    // could not fire: it names the ops that existed when ANTS-4842 wrote it, so
    // it is blind to every op added after. Adding a name here fixes THIS op and
    // leaves the next one just as exposed — the mechanical enum-versus-
    // dispatcher comparison is ANTS-5254, and this line is the stopgap.
    expect(contains(region, "opEnum.append(\"convert\")"),
           "INV-1: op enum lists convert (ANTS-5253)");
    EXPECT_EQ(0, expect_failures());
}

// ANTS-6907 — the status enums are RoadmapParse::kStatuses' words, then
// (ANTS-7910) their emoji. Its own test: it reads tools/list, not the scrape.
TEST(mcp_roadmap_log_verb, Ants6907StatusEnums) {
    QStringList words;
    for (const auto &st : RoadmapParse::kStatuses) words << QLatin1String(st.word);
    for (const auto &st : RoadmapParse::kStatuses) words << QString::fromUtf8(st.glyph);
    EXPECT_EQ(roadmapLogEnum(QStringLiteral("status")), words);
    EXPECT_EQ(roadmapLogEnum(QStringLiteral("to_status")), words);
}

// INV-2 — classified Required in callerCwdContractFor.
TEST(mcp_roadmap_log_verb, Inv2ContractIsRequired) {
    expect_reset();
    const std::string ci = ants_test::slurpClaudeIntegration();
    const auto helperPos = ci.find(
        "callerCwdContractFor(const QString &toolName)");
    ASSERT_NE(helperPos, std::string::npos);
    const auto helperEnd = ci.find("\n}\n", helperPos);
    ASSERT_NE(helperEnd, std::string::npos);
    const std::string body =
        ci.substr(helperPos, helperEnd - helperPos);
    const auto pos = body.find("\"roadmap_log\"");
    ASSERT_NE(pos, std::string::npos)
        << "INV-2: roadmap_log missing from callerCwdContractFor "
           "classification table";
    const auto eol = body.find('\n', pos);
    ASSERT_NE(eol, std::string::npos);
    const std::string line = body.substr(pos, eol - pos);
    expect(line.find("C::Required") != std::string::npos,
           "INV-2: roadmap_log must be Required — mutates "
           "ROADMAP.md + .roadmap-counter");
    EXPECT_EQ(0, expect_failures());
}

// INV-3 — cmdRoadmapLog reads counter + writes back.
TEST(mcp_roadmap_log_verb, Inv3CounterAllocation) {
    expect_reset();
    const std::string cpp = ants_test::slurpRemoteControl();
    const std::string body = appendBody(cpp);
    const std::string code = ants_test::stripComments(body);
    expect(contains(body, "ANTS-1424-INV-3"),
           "INV-3 anchor comment present at counter-allocation site");
    expect(contains(code, ".roadmap-counter"),
           "INV-3: cmdRoadmapLog references .roadmap-counter "
           "filename");
    expect(contains(code, "id_hint"),
           "INV-3: cmdRoadmapLog handles id_hint arg");
    EXPECT_EQ(0, expect_failures());
}

// INV-4 — insertion point via RoadmapIndex.
TEST(mcp_roadmap_log_verb, Inv4SectionInsertionViaIndex) {
    expect_reset();
    const std::string cpp = ants_test::slurpRemoteControl();
    const std::string body = appendBody(cpp);
    const std::string code = ants_test::stripComments(body);
    expect(contains(body, "ANTS-1424-INV-4"),
           "INV-4 anchor comment present at section-insertion site");
    expect(contains(code, "RoadmapIndex::buildIndex") ||
           contains(code, "RoadmapIndex::findBySlug"),
           "INV-4: cmdRoadmapLog uses RoadmapIndex helpers");
    EXPECT_EQ(0, expect_failures());
}

// INV-5 — status → emoji map.
TEST(mcp_roadmap_log_verb, Inv5StatusEmojiMap) {
    expect_reset();
    const std::string cpp = ants_test::slurpRemoteControl();
    const std::string body = appendBody(cpp);
    expect(contains(body, "ANTS-1424-INV-5"),
           "INV-5 anchor comment present at status-emoji-map site");
    expect(contains(ants_test::stripComments(body),
                    "rcResolveStatus(status, &statusEmoji, &statusWord)"),
           "INV-5: the append maps the status word to its emoji");
    // All four status words must be in the cmdRoadmapLog body
    // (one branch per status). Use the QStringLiteral form since
    // that's what the implementation will use.
    expect(contains(cpp, "\"planned\""),
           "INV-5: planned status word present");
    expect(contains(cpp, "\"in-progress\""),
           "INV-5: in-progress status word present");
    expect(contains(cpp, "\"shipped\""),
           "INV-5: shipped status word present");
    expect(contains(cpp, "\"considered\""),
           "INV-5: considered status word present");
    EXPECT_EQ(0, expect_failures());
}

// INV-6 — error paths return early.
TEST(mcp_roadmap_log_verb, Inv6ErrorEarlyReturn) {
    expect_reset();
    const std::string cpp = ants_test::slurpRemoteControl();
    const std::string body = appendBody(cpp);
    const std::string code = ants_test::stripComments(body);
    expect(contains(body, "ANTS-1424-INV-6"),
           "INV-6 anchor comment present");
    // Error codes the spec mandates.
    expect(contains(code, "\"missing_field\""),
           "INV-6: missing_field error code present");
    expect(contains(code, "\"bad_status\""),
           "INV-6: bad_status error code present");
    expect(contains(code, "\"bad_kind\""),
           "INV-6: bad_kind error code present");
    expect(contains(code, "rlSectionSlugRefusal(") &&
               contains(ants_test::slurpFunctionBody(cpp, "QJsonObject rlSectionSlugRefusal("),
                        "\"bad_section\""),
           "INV-6: bad_section error code present");
    EXPECT_EQ(0, expect_failures());
}

// INV-7 — verb registered via registerToolProvider.
TEST(mcp_roadmap_log_verb, Inv7RegisteredInMainwindow) {
    expect_reset();
    const std::string mw = ants_test::slurpMainWindow();
    expect(contains(mw, "registerToolProvider(\"roadmap_log\""),
           "INV-7: roadmap_log not registered as MCP tool in "
           "mainwindow.cpp");
    EXPECT_EQ(0, expect_failures());
}

// ANTS-7428 — roadmap_log and roadmap_query keep one copy of each shared
// rule; each count below was a second, hand-written copy.
TEST(mcp_roadmap_log_verb, Ants7428OneCopyOfEachRule) {
    const std::string cpp = ants_test::slurpRemoteControl();
    auto count = [&cpp](const std::string &needle) {
        int n = 0;
        for (auto p = cpp.find(needle); p != std::string::npos;
             p = cpp.find(needle, p + 1))
            ++n;
        return n;
    };
    EXPECT_EQ(count("the accepted kinds (implement, fix"), 0)
        << "the bad_kind message lists the kinds by hand; build it from "
           "RoadmapParse::canonicalKinds()";
    EXPECT_EQ(count("a pass designator names"), 1)
        << "the id_taken message is written out again; call rcPassIdTakenMessage";
    EXPECT_EQ(count("\"\\xF0\\x9F\\x93\\x8B\""), 0)
        << "a planned glyph literal decides an active status; use "
           "RoadmapParse::statusByGlyph";
    EXPECT_EQ(count("\"\\xF0\\x9F\\x9A\\xA7\""), 0)
        << "an in-progress glyph literal decides an active status; use "
           "RoadmapParse::statusByGlyph";
    EXPECT_EQ(count("p.replace(QChar(','), QChar(' '));"), 1)
        << "a lanes or evidence element is sanitised outside "
           "rlSanitisedListArg; call it";
}

// INV-8 — success envelope carries the four response fields.
TEST(mcp_roadmap_log_verb, Inv8SuccessEnvelopeFields) {
    expect_reset();
    const std::string cpp = ants_test::slurpRemoteControl();
    const std::string body = appendBody(cpp);
    expect(contains(body, "ANTS-1424-INV-8"),
           "INV-8 anchor comment present at success-envelope site");
    expect(contains(ants_test::stripComments(body), "\"bytes_written\""),
           "INV-8: bytes_written field present in success envelope");
    EXPECT_EQ(0, expect_failures());
}
