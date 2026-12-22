// Source-grep harness for ANTS-1300 — locks the wiring contract for
// the `test_results` MCP tool. See spec.md.
//
// Exit 0 = all 12 invariants hold.

#include "../../_support/expect.h"

#include <string>

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"

#include "remotecontrol.h"
#include "testrunners.h"

#include <QDir>
#include <QFile>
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
#ifndef SRC_TESTRESCACHE_H_PATH
#error "SRC_TESTRESCACHE_H_PATH compile definition required"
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

TEST(McpTestResults, WiringContract) {
    expect_reset();

    const std::string trcHdr = ants_test::slurpFile(SRC_TESTRESCACHE_H_PATH);
    const std::string rcHdr  = ants_test::slurpFile(SRC_REMOTECONTROL_H_PATH);
    const std::string rcCpp  = ants_test::slurpRemoteControl();
    const std::string ciCpp  = ants_test::slurpClaudeIntegration();
    const std::string mwCpp  = ants_test::slurpMainWindow();

    // INV-1 — TestResCache namespace API.
    expect(contains(trcHdr, "QString cachePath("),
           "INV-1a",
           "TestResCache::cachePath decl missing from testrescache.h");
    expect(contains(trcHdr, "ParsedTests parseCtestOutput("),
           "INV-1b",
           "TestResCache::parseCtestOutput decl missing");
    expect(contains(trcHdr, "bool recordTests("),
           "INV-1c",
           "TestResCache::recordTests decl missing");
    expect(contains(trcHdr, "loadTests("),
           "INV-1d",
           "TestResCache::loadTests decl missing");
    expect(contains(trcHdr, "toJsonWire"),
           "INV-1e",
           "TestResCache::toJsonWire decl missing (wire envelope "
           "strips full_excerpt — INV-18 of ANTS-1300 spec)");

    // INV-2 — declaration on RemoteControl.
    expect(contains(rcHdr, "cmdTestResults(const QJsonObject &req)"),
           "INV-2",
           "cmdTestResults decl missing from src/remotecontrol.h");

    // INV-3 — definition + ANTS-1300 anchor.
    const std::string body =
        extractFunctionBody(rcCpp,
            "QJsonDocument RemoteControl::cmdTestResults(");
    expect(!body.empty(),
           "INV-3a",
           "cmdTestResults body missing from the remotecontrol TUs");
    expect(contains(rcCpp, "ANTS-1300"),
           "INV-3b",
           "cmdTestResults section must carry an ANTS-1300 anchor");

    // INV-4 — op dispatch + bad_args + detail-on-record refusal.
    expect(contains(body, "\"record\""),
           "INV-4a",
           "cmdTestResults must dispatch on op:\"record\"");
    expect(contains(body, "\"read\""),
           "INV-4b",
           "cmdTestResults must dispatch on op:\"read\"");
    expect(contains(body, "bad_args"),
           "INV-4c",
           "cmdTestResults must surface code:bad_args");
    expect(contains(body, "\"detail\""),
           "INV-4d",
           "cmdTestResults must inspect the detail arg");

    // INV-5 — refusal codes.
    expect(contains(body, "not_cached"),
           "INV-5a",
           "cmdTestResults must refuse missing cache with "
           "code:not_cached");
    expect(contains(body, "detail_not_found"),
           "INV-5b",
           "cmdTestResults must refuse missing detail with "
           "code:detail_not_found");
    expect(contains(body, "write_failed"),
           "INV-5c",
           "cmdTestResults must refuse persistence failure with "
           "code:write_failed");

    // INV-6 — wire-envelope strip + detail full body.
    expect(contains(body, "toJsonWire"),
           "INV-6a",
           "cmdTestResults default-read path must serialise via "
           "toJsonWire (strips full_excerpt)");
    expect(contains(body, "fullExcerpt"),
           "INV-6b",
           "cmdTestResults detail path must return the failing "
           "test's fullExcerpt as excerpt");

    // INV-7 — mainwindow registration.
    expect(contains(mwCpp, "registerToolProvider(\"test_results\""),
           "INV-7a",
           "MainWindow must register \"test_results\" via "
           "registerToolProvider");
    expect(contains(mwCpp, "cmdTestResults"),
           "INV-7b",
           "MainWindow registration must delegate to "
           "m_remoteControl->cmdTestResults");

    // INV-8 — tools/list schema entry.
    expect(contains(ciCpp, "t[\"name\"] = \"test_results\""),
           "INV-8a",
           "tools/list block must register a \"test_results\" entry");
    {
        // ANTS-4919 — the descriptors live in their own files, after the
        // handler code, so search only the descriptor pieces.
        const std::string desc = ants_test::toolSchemaPiecesText(ciCpp);
        const auto anchorPos = desc.find("ANTS-1300 — test_results");
        // ANTS-4919 — a missing anchor fails INV-8 and leaves INV-9 on running.
        // Bound the region to the test_results tool block (anchor → next
        // tools.append) rather than a fixed byte budget: the block grows as
        // schema knobs are added (ANTS-2029), and generic props like
        // "etag_match"/"detail" recur in every tool's schema, so a too-small
        // window under-reaches while a too-large one matches the NEXT tool.
        const auto blockEnd = anchorPos == std::string::npos
            ? std::string::npos : desc.find("tools.append(", anchorPos);
        const bool found = blockEnd != std::string::npos;
        expect(found, "INV-8a-block", "test_results descriptor block not found");
        const std::string region =
            found ? desc.substr(anchorPos, blockEnd - anchorPos) : std::string();
        if (found) {
            expect(ants_test::mcpRequiresArg(region, "caller_cwd"),
                   "INV-8b",
                   "test_results schema must mark \"caller_cwd\" as "
                   "required");
            expect(contains(region, "\"detail\""),
                   "INV-8c",
                   "test_results schema must declare detail property");
            expect(contains(region, "etag_match"),
                   "INV-8d",
                   "test_results schema must declare etag_match "
                   "property");
            expect(contains(region, "\"duration_ms\""),
                   "INV-8e",
                   "test_results schema must declare duration_ms");
        }
    }

    // INV-9 — Required contract.
    {
        const std::string fn = ants_test::regionBetween(
            ciCpp, "callerCwdContractFor(const QString &toolName)", "\n}\n");
        const auto branch = fn.find("\"test_results\"");
        const std::string line = branch == std::string::npos
            ? std::string()
            : fn.substr(branch, fn.find('\n', branch) - branch);
        expect(line.find("C::Required;") != std::string::npos,
               "INV-9",
               "test_results must be classified C::Required");
    }

    // INV-10 — kindForName "test" bucket.
    {
        // ANTS-3368 — brace-matched body, not a fixed byte window. The old
        // `substr(pos, 8000)` put "test_results" at offset 7987, so adding
        // ONE verb to an earlier branch sliced the token in half and the
        // test reported a missing branch that was still there. Widening the
        // budget only moves the next such failure; slurpFunctionBody bounds
        // the window to the function itself and cannot drift (ANTS-1348).
        const std::string fn =
            ants_test::slurpFunctionBody(ciCpp, "QString kindForName(");
        // ANTS-3681 — this branch only, up to the next `if (name ==`, so a
        // neighbouring verb's "test" return cannot satisfy the row.
        const std::string region =
            ants_test::regionBetween(fn, "\"test_results\"", "if (name ==");
        expect(region.find("\"test\"") != std::string::npos,
               "INV-10",
               "kindForName(\"test_results\") must return \"test\"");
    }

    // INV-11 — isEtagSupportedTool.
    {
        const std::string fn = ants_test::regionBetween(
            ciCpp, "isEtagSupportedTool(const QString &toolName)", "\n}\n");
        expect(fn.find("\"test_results\"") != std::string::npos,
               "INV-11",
               "isEtagSupportedTool must return true for "
               "\"test_results\"");
    }

    // INV-12 — Token-cost ledger entry.
    expect(contains(ciCpp,
                    "QStringLiteral(\"test_results\"),       {800,  3000}"),
           "INV-12",
           "Token-cost ledger must carry "
           "{QStringLiteral(\"test_results\"), {800, 3000}}");
    EXPECT_EQ(0, expect_failures());
}

// ----- ANTS-5503 — runners other than ctest (INV-6, INV-8 of
// docs/specs/ANTS-5503-multi-runner-tests.md), through the verb itself.

namespace {

QString runnerFixture(const char *name) {
#ifdef ANTS_SOURCE_DIR
    QFile f(QStringLiteral(ANTS_SOURCE_DIR "/tests/features/testrunners_parse/fixtures/")
            + QString::fromLatin1(name) + QStringLiteral(".txt"));
    if (f.open(QIODevice::ReadOnly)) return QString::fromUtf8(f.readAll());
#endif
    Q_UNUSED(name);
    return {};
}

const char *kPassingCtest = R"(Test project /build
1/1 Test #1: Foo.Bar ........   Passed    0.01 sec

100% tests passed out of 1

Total Test time (real) =   0.01 sec
)";

QJsonObject callTestResults(RemoteControl &rc, const QString &root, QJsonObject req) {
    req[QStringLiteral("caller_cwd")] = root;
    return rc.cmdTestResults(req).object();
}

QJsonObject recordReq(const QString &output, const char *runner = nullptr) {
    QJsonObject r;
    r[QStringLiteral("op")]        = QStringLiteral("record");
    r[QStringLiteral("exit_code")] = 1;
    r[QStringLiteral("output")]    = output;
    if (runner) r[QStringLiteral("runner")] = QString::fromLatin1(runner);
    return r;
}

std::string dump(const QJsonObject &o) { return QJsonDocument(o).toJson().toStdString(); }

}  // namespace

// INV-6 — nothing_ran is true exactly when total is 0, on record and on read.
TEST(McpTestResults, Ants5503Inv6NothingRan) {
    QTemporaryDir td;
    ASSERT_TRUE(td.isValid());
    RemoteControl rc(nullptr);
    QJsonObject out = callTestResults(rc, td.path(), recordReq(runnerFixture("pytest_none")));
    ASSERT_TRUE(out.value(QStringLiteral("ok")).toBool()) << dump(out);
    EXPECT_EQ(out.value(QStringLiteral("nothing_ran")), QJsonValue(true)) << dump(out);
    out = callTestResults(rc, td.path(), QJsonObject{});
    EXPECT_EQ(out.value(QStringLiteral("nothing_ran")), QJsonValue(true)) << dump(out);

    out = callTestResults(rc, td.path(), recordReq(QString::fromUtf8(kPassingCtest)));
    ASSERT_TRUE(out.value(QStringLiteral("ok")).toBool()) << dump(out);
    EXPECT_EQ(out.value(QStringLiteral("nothing_ran")), QJsonValue(false)) << dump(out);
    EXPECT_EQ(out.value(QStringLiteral("runner")).toString(), QStringLiteral("ctest"));
}

// INV-8 — sniffed runner stored; an explicit runner used; unknown refused.
TEST(McpTestResults, Ants5503Inv8RunnerArgument) {
    QTemporaryDir td;
    ASSERT_TRUE(td.isValid());
    RemoteControl rc(nullptr);
    QJsonObject out = callTestResults(rc, td.path(), recordReq(runnerFixture("cargo")));
    ASSERT_TRUE(out.value(QStringLiteral("ok")).toBool()) << dump(out);
    EXPECT_EQ(out.value(QStringLiteral("runner")).toString(), QStringLiteral("cargo"));
    EXPECT_EQ(out.value(QStringLiteral("failed")).toInt(), 2);
    out = callTestResults(rc, td.path(), QJsonObject{});
    EXPECT_EQ(out.value(QStringLiteral("runner")).toString(), QStringLiteral("cargo")) << dump(out);

    out = callTestResults(rc, td.path(), recordReq(runnerFixture("go"), "go"));
    ASSERT_TRUE(out.value(QStringLiteral("ok")).toBool()) << dump(out);
    EXPECT_EQ(out.value(QStringLiteral("runner")).toString(), QStringLiteral("go"));

    out = callTestResults(rc, td.path(), recordReq(runnerFixture("go"), "mocha"));
    EXPECT_EQ(out.value(QStringLiteral("code")).toString(), QStringLiteral("bad_args")) << dump(out);
    // Output that is not the named runner's is refused, not read as zeros.
    out = callTestResults(rc, td.path(), recordReq(runnerFixture("jest"), "cargo"));
    EXPECT_EQ(out.value(QStringLiteral("code")).toString(), QStringLiteral("bad_args")) << dump(out);
    // Output no runner recognises names the six formats.
    out = callTestResults(rc, td.path(), recordReq(QStringLiteral("hello\n")));
    EXPECT_EQ(out.value(QStringLiteral("code")).toString(), QStringLiteral("bad_args"));
    // ANTS-7434 — the list comes from TestRunners, so a new runner joins it.
    EXPECT_TRUE(out.value(QStringLiteral("error")).toString().contains(
        TestRunners::allNames())) << dump(out);

    QJsonObject readWithRunner;
    readWithRunner[QStringLiteral("runner")] = QStringLiteral("go");
    out = callTestResults(rc, td.path(), readWithRunner);
    EXPECT_EQ(out.value(QStringLiteral("code")).toString(), QStringLiteral("bad_args")) << dump(out);
}

// INV-8 — a record written before runners existed reads back as ctest.
TEST(McpTestResults, Ants5503Inv8OldRecordIsCtest) {
    QTemporaryDir td;
    ASSERT_TRUE(td.isValid());
    ASSERT_TRUE(QDir().mkpath(td.path() + QStringLiteral("/.audit_cache")));
    QFile f(td.path() + QStringLiteral("/.audit_cache/tests.json"));
    ASSERT_TRUE(f.open(QIODevice::WriteOnly));
    f.write(R"({"schema_version":1,"exit_code":0,"passed":1,"failed":0,"skipped":0,)"
            R"("total":1,"failing_tests":[]})");
    f.close();
    RemoteControl rc(nullptr);
    const QJsonObject out = callTestResults(rc, td.path(), QJsonObject{});
    ASSERT_TRUE(out.value(QStringLiteral("ok")).toBool()) << dump(out);
    EXPECT_EQ(out.value(QStringLiteral("runner")).toString(), QStringLiteral("ctest"));
    EXPECT_EQ(out.value(QStringLiteral("nothing_ran")), QJsonValue(false));
}

// INV-4 (ANTS-6771) — an unknown op is bad_mode; `detail` on record is
// refused.
TEST(McpTestResults, UnknownOpAndDetailOnRecordRefused) {
    QTemporaryDir td;
    ASSERT_TRUE(td.isValid());
    RemoteControl rc(nullptr);
    QJsonObject bogus;
    bogus[QStringLiteral("op")] = QStringLiteral("bogus");
    QJsonObject out = callTestResults(rc, td.path(), bogus);
    EXPECT_EQ(out.value(QStringLiteral("code")).toString(),
              QStringLiteral("bad_mode")) << dump(out);

    QJsonObject req = recordReq(QString::fromUtf8(kPassingCtest));
    req[QStringLiteral("detail")] = QStringLiteral("Foo.Bar");
    out = callTestResults(rc, td.path(), req);
    EXPECT_EQ(out.value(QStringLiteral("code")).toString(),
              QStringLiteral("bad_args")) << dump(out);
}

// ANTS-6639 — an exit_code that is not a whole int is refused, never
// recorded as the 0 that toInt() answers for it.
TEST(McpTestResults, Ants6639NonIntegerExitCodeRefused) {
    QTemporaryDir td;
    ASSERT_TRUE(td.isValid());
    RemoteControl rc(nullptr);
    for (const double bad : {1.5, 4294967297.0}) {
        QJsonObject req = recordReq(QString::fromUtf8(kPassingCtest));
        req[QStringLiteral("exit_code")] = bad;
        const QJsonObject out = callTestResults(rc, td.path(), req);
        EXPECT_EQ(out.value(QStringLiteral("code")).toString(),
                  QStringLiteral("bad_args")) << bad << dump(out);
    }
}

// ANTS-6639 — the `detail` echo in detail_not_found is scrubbed.
TEST(McpTestResults, Ants6639DetailEchoIsSanitised) {
    QTemporaryDir td;
    ASSERT_TRUE(td.isValid());
    RemoteControl rc(nullptr);
    ASSERT_TRUE(callTestResults(rc, td.path(),
                                recordReq(QString::fromUtf8(kPassingCtest)))
                    .value(QStringLiteral("ok")).toBool());
    QJsonObject read;
    read[QStringLiteral("detail")] = QStringLiteral("a\x01" "b");
    const QJsonObject out = callTestResults(rc, td.path(), read);
    EXPECT_EQ(out.value(QStringLiteral("code")).toString(),
              QStringLiteral("detail_not_found")) << dump(out);
    const QString error = out.value(QStringLiteral("error")).toString();
    EXPECT_TRUE(error.contains(QStringLiteral("a?b"))) << dump(out);
    EXPECT_FALSE(error.contains(QChar(0x01))) << dump(out);
}
