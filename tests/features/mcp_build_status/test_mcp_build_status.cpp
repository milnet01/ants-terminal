// Source-grep harness for ANTS-1299 — locks the wiring contract for
// the `build_status` MCP tool. See spec.md.
//
// Exit 0 = all 11 invariants hold.

#include "../../_support/expect.h"

#include <string>

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"

#include "claudeintegration.h"
#include "remotecontrol.h"

#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>

#ifndef ANTS_CLAUDEINTEGRATION_SOURCES
#error "ANTS_CLAUDEINTEGRATION_SOURCES compile definition required"
#endif
#ifndef SRC_REMOTECONTROL_H_PATH
#error "SRC_REMOTECONTROL_H_PATH compile definition required"
#endif
#ifndef ANTS_RC_SOURCES
#error "ANTS_RC_SOURCES compile definition required"
#endif
#ifndef ANTS_MAINWINDOW_SOURCES
#error "ANTS_MAINWINDOW_SOURCES compile definition required"
#endif
#ifndef SRC_BUILDCACHE_H_PATH
#error "SRC_BUILDCACHE_H_PATH compile definition required"
#endif

ANTS_TEST_SCOPE();

namespace {


bool contains(const std::string &hay, const char *needle) {
    return hay.find(needle) != std::string::npos;
}

std::string extractFunctionBody(const std::string &src,
                                const std::string &declarationStart) {
    const auto pos = src.find(declarationStart);
    if (pos == std::string::npos) return {};
    auto end = src.find("\nQJsonDocument RemoteControl::cmd",
                        pos + declarationStart.size());
    if (end == std::string::npos) end = src.size();
    return src.substr(pos, end - pos);
}

}  // namespace

TEST(McpBuildStatus, WiringContract) {
    expect_reset();

    const std::string bcHdr = ants_test::slurpFile(SRC_BUILDCACHE_H_PATH);
    const std::string rcHdr = ants_test::slurpFile(SRC_REMOTECONTROL_H_PATH);
    const std::string rcCpp = ants_test::slurpRemoteControl();
    const std::string ciCpp = ants_test::slurpClaudeIntegration();
    const std::string mwCpp = ants_test::slurpMainWindow();

    // INV-1 — BuildCache namespace API.
    expect(contains(bcHdr, "QString cachePath("),
           "INV-1a",
           "BuildCache::cachePath decl missing from buildcache.h");
    expect(contains(bcHdr, "ParsedBuild parseBuildOutput("),
           "INV-1b",
           "BuildCache::parseBuildOutput decl missing");
    expect(contains(bcHdr, "bool recordBuild("),
           "INV-1c",
           "BuildCache::recordBuild decl missing");
    expect(contains(bcHdr, "loadBuild("),
           "INV-1d",
           "BuildCache::loadBuild decl missing");
    expect(contains(bcHdr, "checkStale("),
           "INV-1e",
           "BuildCache::checkStale decl missing");

    // INV-2 — declaration on RemoteControl.
    expect(contains(rcHdr, "cmdBuildStatus(const QJsonObject &req)"),
           "INV-2",
           "cmdBuildStatus decl missing from src/remotecontrol.h");

    // INV-3 — definition + ANTS-1299 anchor.
    const std::string body =
        extractFunctionBody(rcCpp,
            "QJsonDocument RemoteControl::cmdBuildStatus(");
    expect(!body.empty(),
           "INV-3a",
           "cmdBuildStatus body missing from the remotecontrol TUs");
    // "In or above the function body": from the method before it to its end.
    const auto defPos = rcCpp.find("QJsonDocument RemoteControl::cmdBuildStatus(");
    const auto prevPos = defPos == std::string::npos
        ? std::string::npos
        : rcCpp.rfind("\nQJsonDocument RemoteControl::", defPos - 2);
    const std::string above = prevPos == std::string::npos
        ? std::string() : rcCpp.substr(prevPos, defPos - prevPos);
    expect(contains(above + body, "ANTS-1299"),
           "INV-3b",
           "cmdBuildStatus section must carry an ANTS-1299 anchor");

    // INV-4 — op dispatch + bad_args.
    expect(contains(body, "\"record\""),
           "INV-4a",
           "cmdBuildStatus must dispatch on op:\"record\"");
    expect(contains(body, "\"read\""),
           "INV-4b",
           "cmdBuildStatus must dispatch on op:\"read\"");
    // ANTS-7990 — the record-argument refusals live in parseRecordArgs,
    // which cmdBuildStatus and cmdTestResults share.
    const std::string recordArgs =
        extractFunctionBody(rcCpp, "static RecordArgs parseRecordArgs(");
    expect(contains(body, "parseRecordArgs(") && contains(recordArgs, "bad_args"),
           "INV-4c",
           "cmdBuildStatus must surface code:bad_args for arg "
           "validation failures");

    // INV-5 — not_cached + write_failed refusals.
    expect(contains(body, "not_cached"),
           "INV-5a",
           "cmdBuildStatus must refuse missing cache with "
           "code:not_cached on op=read");
    expect(contains(body, "write_failed"),
           "INV-5b",
           "cmdBuildStatus must refuse persistence failure with "
           "code:write_failed on op=record");

    // INV-6 — mainwindow registration.
    expect(contains(mwCpp, "registerToolProvider(\"build_status\""),
           "INV-6a",
           "MainWindow must register \"build_status\" via "
           "registerToolProvider");
    expect(contains(mwCpp, "cmdBuildStatus"),
           "INV-6b",
           "MainWindow registration must delegate to "
           "m_remoteControl->cmdBuildStatus");

    const std::string delegate = ants_test::slurpFunctionBody(
        ants_test::slurpFile(ANTS_SOURCE_DIR "/src/mcptoolregistry.cpp"),
        "OffThreadHandler rcDelegate(");
    expect(contains(delegate, "if (!r) return QString::fromUtf8(kRcUnavailable);") &&
               contains(mwCpp, "rcDelegate(rc, &RemoteControl::cmdBuildStatus)"),
           "INV-6c",
           "build_status must answer kRcUnavailable without a RemoteControl");

    // INV-7 — tools/list schema entry.
    expect(contains(ciCpp, "t[\"name\"] = \"build_status\""),
           "INV-7a",
           "tools/list block must register a \"build_status\" entry");
    {
        // ANTS-4919 — the descriptors live in their own files, after the
        // handler code, so search only the descriptor pieces.
        const std::string desc = ants_test::toolSchemaPiecesText(ciCpp);
        const auto anchorPos = desc.find("ANTS-1299 — build_status");
        expect(anchorPos != std::string::npos, "INV-7",
               "build_status descriptor anchor not found");
        // Bounded STRUCTURALLY, not by a byte count. A fixed window has
        // false-failed this test every time an unrelated verb was added near
        // it (ANTS-2129 widened it to 3500; ANTS-3661 pushed past that again),
        // which is a defect in the test rather than in the code under test.
        // One tool's block ends where it is appended to the array, so that is
        // the end marker: it cannot drift as neighbouring verbs grow.
        const auto blockEnd = anchorPos == std::string::npos
            ? std::string::npos : desc.find("tools.append(", anchorPos);
        const std::string region = blockEnd == std::string::npos
            ? std::string() : desc.substr(anchorPos, blockEnd - anchorPos);
        expect(ants_test::mcpRequiresArg(region, "caller_cwd"),
               "INV-7b",
               "build_status schema must mark \"caller_cwd\" as "
               "required");
        expect(contains(region, "\"exit_code\""),
               "INV-7c",
               "build_status schema must declare exit_code property");
        expect(contains(region, "\"output\""),
               "INV-7d",
               "build_status schema must declare output property");
        expect(contains(region, "etag_match"),
               "INV-7e",
               "build_status schema must declare etag_match property");
    }

    // INV-8 — Required contract.
    {
        const std::string fn = ants_test::slurpFunctionBody(
            ciCpp, "callerCwdContractFor(const QString &toolName)");
        const auto branch = fn.find("\"build_status\"");
        const std::string line = branch == std::string::npos
            ? std::string() : fn.substr(branch, fn.find('\n', branch) - branch);
        expect(line.find("C::Required;") != std::string::npos,
               "INV-8",
               "build_status must be classified C::Required by an explicit branch");
    }

    // INV-9 — kindForName "build" bucket.
    {
        // Bounded by the function's own braces rather than a byte count, for
        // the reason given at INV-7: kindForName grows every time a verb is
        // bucketed, so any fixed window is a scheduled false failure. It has
        // already been widened once (ANTS-2129, 5 KiB → 7 KiB) and ANTS-3661
        // pushed build_status past 7 KiB too. ANTS-6223 — brace-matched, so
        // the function's indentation does not matter either.
        const std::string fn =
            ants_test::slurpFunctionBody(ciCpp, "QString kindForName(");
        const auto branch = fn.find("\"build_status\"");
        // ANTS-3681 — the branch's own if-statement, bounded by the `;` of
        // its return. A 200-byte window lost "build" when ANTS-3745 put a
        // comment and a second name inside this condition.
        const std::string region = branch == std::string::npos
            ? std::string()
            : ants_test::regionBetween(fn, "\"build_status\"", ";");
        expect(region.find("\"build\"") != std::string::npos,
               "INV-9",
               "kindForName(\"build_status\") must return \"build\"");
    }

    // INV-10 — isEtagSupportedTool.
    expect(ClaudeIntegration::isEtagSupportedTool(QStringLiteral("build_status")),
           "INV-10",
           "isEtagSupportedTool must return true for \"build_status\"");

    // INV-11 — Token-cost ledger entry.
    expect(contains(ciCpp,
                    "QStringLiteral(\"build_status\"),       {500,  2000}"),
           "INV-11",
           "Token-cost ledger must carry "
           "{QStringLiteral(\"build_status\"), {500, 2000}}");
    EXPECT_EQ(0, expect_failures());
}

// ANTS-6639 — an exit_code that is not a whole int is refused, never
// recorded as the 0 that toInt() answers for it.
TEST(McpBuildStatus, Ants6639NonIntegerExitCodeRefused) {
    QTemporaryDir td;
    ASSERT_TRUE(td.isValid());
    RemoteControl rc(nullptr);
    for (const double bad : {1.5, 4294967297.0}) {
        QJsonObject req;
        req[QStringLiteral("caller_cwd")] = td.path();
        req[QStringLiteral("op")]         = QStringLiteral("record");
        req[QStringLiteral("exit_code")]  = bad;
        req[QStringLiteral("output")]     = QStringLiteral("ninja: build stopped\n");
        const QJsonObject out = rc.cmdBuildStatus(req).object();
        EXPECT_EQ(out.value(QStringLiteral("code")).toString(),
                  QStringLiteral("bad_args"))
            << bad << QJsonDocument(out).toJson().toStdString();
    }
}

// ANTS-6771 — an op that is neither record nor read is bad_mode.
TEST(McpBuildStatus, UnknownOpIsBadMode) {
    QTemporaryDir td;
    ASSERT_TRUE(td.isValid());
    RemoteControl rc(nullptr);
    QJsonObject req;
    req[QStringLiteral("caller_cwd")] = td.path();
    req[QStringLiteral("op")]         = QStringLiteral("bogus");
    const QJsonObject out = rc.cmdBuildStatus(req).object();
    EXPECT_EQ(out.value(QStringLiteral("code")).toString(), QStringLiteral("bad_mode"))
        << QJsonDocument(out).toJson().toStdString();
}
