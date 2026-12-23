// Feature-conformance test for tests/features/local_subagent_framework/spec.md.
//
// Behavioural test of `AntsHelper::driftCheck` against synthetic
// tree fixtures, plus a source-grep INV that the CMake option +
// gated add_executable wiring is in place.
//
// Exit 0 = all 9 invariants hold.

#include "antshelper.h"

#include <QBuffer>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStandardPaths>
#include <QString>
#include <QTemporaryDir>

#include <regex>
#include <string>


#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"
namespace {


bool contains(const std::string &hay, const char *needle) {
    return hay.find(needle) != std::string::npos;
}

int fail(const char *label, const char *why) {
    ADD_FAILURE_AT(__FILE__, __LINE__) << "[" << label << "] " << why;
    return 1;
}

bool writeScript(const QString &path, const QString &body) {
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Text)) return false;
    f.write(body.toUtf8());
    f.close();
    QFile::setPermissions(path,
        QFileDevice::ReadOwner | QFileDevice::WriteOwner |
        QFileDevice::ExeOwner |
        QFileDevice::ReadGroup | QFileDevice::ExeGroup |
        QFileDevice::ReadOther | QFileDevice::ExeOther);
    return true;
}

}  // namespace

static int runMain() {
    // QCoreApplication app(argc, argv);  // ANTS-1217: bundle_main creates the app

    // INV-2: clean drift script → ok:true, clean:true, exit 0.
    {
        QTemporaryDir tmp;
        if (!tmp.isValid()) fail("INV-2", "could not make tmp dir");
        QDir(tmp.path()).mkpath(QStringLiteral("packaging"));
        const QString script = tmp.path() +
            QStringLiteral("/packaging/check-version-drift.sh");
        if (!writeScript(script,
                QStringLiteral("#!/usr/bin/env bash\nexit 0\n")))
            fail("INV-2", "could not write fake drift script");

        int exitCode = -1;
        const QJsonObject resp =
            AntsHelper::driftCheck({}, tmp.path(), &exitCode);
        if (!resp.value("ok").toBool())
            fail("INV-2", "expected ok:true on clean exit");
        const QJsonObject data = resp.value("data").toObject();
        if (!data.value("clean").toBool())
            fail("INV-2", "expected data.clean = true");
        if (exitCode != 0)
            fail("INV-2", "expected *exitCode = 0");
    }

    // INV-3 + INV-6: drift script with violations → ok:true,
    //   clean:false, violations[] populated, raw + exit_code set,
    //   *exitCode = 3.
    {
        QTemporaryDir tmp;
        if (!tmp.isValid()) fail("INV-3", "could not make tmp dir");
        QDir(tmp.path()).mkpath(QStringLiteral("packaging"));
        const QString script = tmp.path() +
            QStringLiteral("/packaging/check-version-drift.sh");
        const QString body = QStringLiteral(
            "#!/usr/bin/env bash\n"
            "echo 'foo.spec:7: rpm version 0.7.1 drifts from CMake 0.7.58'\n"
            "echo 'metainfo.xml:42: appstream version 0.7.0 drifts from CMake 0.7.58'\n"
            "exit 7\n");
        if (!writeScript(script, body))
            fail("INV-3", "could not write fake drift script");

        int exitCode = -1;
        const QJsonObject resp =
            AntsHelper::driftCheck({}, tmp.path(), &exitCode);
        if (!resp.value("ok").toBool())
            fail("INV-3",
                        "drift detected ≠ handler error — ok must remain true");
        const QJsonObject data = resp.value("data").toObject();
        if (data.value("clean").toBool())
            fail("INV-3", "data.clean must be false");
        const QJsonArray viol = data.value("violations").toArray();
        if (viol.size() != 2)
            fail("INV-3", "expected exactly 2 parsed violations");
        const QJsonObject v0 = viol[0].toObject();
        if (v0.value("file").toString() != QStringLiteral("foo.spec") ||
            v0.value("line").toInt() != 7)
            fail("INV-3", "violation[0] file/line mismatch");
        const QString raw = data.value("raw").toString();
        if (!raw.contains(QStringLiteral("foo.spec:7:")) ||
            !raw.contains(QStringLiteral("metainfo.xml:42:")))
            fail("INV-6", "raw must carry the script's full stdout");
        if (!data.contains(QStringLiteral("exit_code")))
            fail("INV-6", "exit_code field missing");
        if (data.value("exit_code").toInt() != 7)
            fail("INV-6", "exit_code must mirror the script's exit");
        if (exitCode != 3)
            fail("INV-3", "expected *exitCode = 3 on drift");
    }

    // INV-4: missing script → ok:false, code:missing_script, exit 1.
    {
        QTemporaryDir tmp;
        if (!tmp.isValid()) fail("INV-4", "could not make tmp dir");
        // No packaging/check-version-drift.sh.
        int exitCode = -1;
        const QJsonObject resp =
            AntsHelper::driftCheck({}, tmp.path(), &exitCode);
        if (resp.value("ok").toBool())
            fail("INV-4", "expected ok:false");
        if (resp.value("code").toString() != QStringLiteral("missing_script"))
            fail("INV-4",
                        "expected code = missing_script");
        if (exitCode != 1)
            fail("INV-4", "expected *exitCode = 1");
    }

    // INV-5: bogus repo root → ok:false, code:missing_repo_root.
    {
        int exitCode = -1;
        const QJsonObject resp = AntsHelper::driftCheck(
            {}, QStringLiteral("/this/path/does/not/exist/xyzzy"),
            &exitCode);
        if (resp.value("ok").toBool())
            fail("INV-5", "expected ok:false");
        if (resp.value("code").toString() !=
            QStringLiteral("missing_repo_root"))
            fail("INV-5",
                        "expected code = missing_repo_root");
        if (exitCode != 1)
            fail("INV-5", "expected *exitCode = 1");
    }

    // INV-7: jsonToCompactString produces single-line UTF-8.
    {
        QJsonObject probe;
        probe.insert(QStringLiteral("ok"), true);
        QJsonObject data;
        data.insert(QStringLiteral("clean"), true);
        probe.insert(QStringLiteral("data"), data);
        const QString s = AntsHelper::jsonToCompactString(probe);
        if (s.contains('\n'))
            fail("INV-7",
                        "compact JSON output must not embed literal newlines");
        if (s.startsWith(QChar(0xFEFF)))
            fail("INV-7", "compact JSON output must not start with BOM");
    }

    // INV-11: list returns the unified {ok, data:{subcommands}} envelope
    // (reuses okObj — shape can't drift from drift-check's). ANTS-2013.
    {
        const QJsonObject resp = AntsHelper::listSubcommands();
        if (!resp.value("ok").toBool())
            fail("INV-11", "list expected ok:true");
        if (resp.contains(QStringLiteral("subcommands")))
            fail("INV-11",
                        "subcommands must be nested under data, not top-level");
        const QJsonObject data = resp.value("data").toObject();
        const QJsonArray subs = data.value("subcommands").toArray();
        bool hasDrift = false;
        for (const QJsonValue &v : subs)
            if (v.toString() == QStringLiteral("drift-check")) hasDrift = true;
        if (!hasDrift)
            fail("INV-11", "data.subcommands must contain drift-check");
    }

    // INV-9: only drift-check reads a request, so `list` and an unknown
    // name never wait on an open stdin. ANTS-5109.
    if (!AntsHelper::subcommandTakesRequest(QStringLiteral("drift-check")))
        fail("INV-9", "drift-check must read a request");
    if (AntsHelper::subcommandTakesRequest(QStringLiteral("list")))
        fail("INV-9", "list must not read a request");
    if (AntsHelper::subcommandTakesRequest(QStringLiteral("no-such-cmd")))
        fail("INV-9", "an unknown subcommand must not read a request");

    // INV-10: a request body is read up to kMaxRequestBytes and no
    // further; more input sets tooLarge. ANTS-5109.
    {
        QByteArray small("{}");
        QBuffer in(&small);
        in.open(QIODevice::ReadOnly);
        bool tooLarge = true;
        if (AntsHelper::readRequest(in, &tooLarge) != small || tooLarge)
            fail("INV-10", "a small request must read whole, not too large");
    }
    {
        QByteArray big(AntsHelper::kMaxRequestBytes + 1, ' ');
        QBuffer in(&big);
        in.open(QIODevice::ReadOnly);
        bool tooLarge = false;
        const QByteArray got = AntsHelper::readRequest(in, &tooLarge);
        if (!tooLarge)
            fail("INV-10", "a request over the cap must set tooLarge");
        if (got.size() > AntsHelper::kMaxRequestBytes)
            fail("INV-10", "readRequest must keep at most kMaxRequestBytes");
    }
    {
        QByteArray exact(AntsHelper::kMaxRequestBytes, ' ');
        QBuffer in(&exact);
        in.open(QIODevice::ReadOnly);
        bool tooLarge = true;
        if (AntsHelper::readRequest(in, &tooLarge).size() !=
                AntsHelper::kMaxRequestBytes || tooLarge)
            fail("INV-10", "a request exactly at the cap must be accepted");
    }

    // INV-1 / INV-8: CMake gates the helper binary correctly.
    const std::string cmake = ants_test::slurpFile(SRC_CMAKELISTS_TXT_PATH);
    if (cmake.empty())
        fail("INV-1", "CMakeLists.txt not readable");
    const std::string option = ants_test::regionBetween(
        cmake, "option(ANTS_ENABLE_HELPER_CLI", "if(ANTS_ENABLE_HELPER_CLI)");
    if (!contains(option, "OFF)"))
        fail("INV-1",
                    "ANTS_ENABLE_HELPER_CLI option missing or not default OFF");
    const std::string gated = ants_test::regionBetween(
        cmake, "\nif(ANTS_ENABLE_HELPER_CLI)", "\nendif()");
    if (!contains(gated, "add_executable(ants-helper "))
        fail("INV-8",
                    "add_executable(ants-helper) must sit inside "
                    "if(ANTS_ENABLE_HELPER_CLI)");

    std::puts("OK local_subagent_framework: all invariants");
    return 0;
}

TEST(LocalSubagentFramework, Main) {
    ASSERT_EQ(0, runMain());
}

#ifndef SRC_ANTSHELPERMAIN_CPP
#error "SRC_ANTSHELPERMAIN_CPP compile definition required"
#endif

// ANTS-6620 — no subcommand is a usage error like any other: the JSON
// envelope on stdout (INV-7), not the help text. main() lives in the
// helper binary, which the default build does not make, so this reads it.
TEST(LocalSubagentFramework, Ants6620NoArgumentsGetsTheEnvelope) {
    const std::string src = ants_test::slurpFile(SRC_ANTSHELPERMAIN_CPP);
    ASSERT_FALSE(src.empty());
    EXPECT_TRUE(std::regex_search(
        src, std::regex(R"(args\.size\(\)\s*<\s*2\s*\)\s*return\s+usageFail\()")))
        << "ants-helper with no arguments must return usageFail(...)";
}

// ANTS-7467 — --help's usage line lists the `-` (force stdin) form the parser
// accepts and the file header shows. main() is in the helper binary, so this
// reads the source.
TEST(LocalSubagentFramework, Ants7467HelpUsageListsTheDashForm) {
    const std::string src = ants_test::slurpFile(SRC_ANTSHELPERMAIN_CPP);
    ASSERT_FALSE(src.empty());
    EXPECT_TRUE(contains(src, "ants-helper drift-check [request-json | -] [--repo-root <path>]\\n"))
        << "the --help usage line must show the `-` form";
    EXPECT_FALSE(contains(src, "drift-check [request-json] [--repo-root"))
        << "no usage text may omit the `-` form";
}

// ANTS-6620 — the stdin-unreadable check reads the parsed request argument,
// so `-` after `--repo-root X` counts as well as `-` in argv[2].
TEST(LocalSubagentFramework, Ants6620DashInAnyPositionForcesStdin) {
    const std::string src = ants_test::slurpFile(SRC_ANTSHELPERMAIN_CPP);
    ASSERT_FALSE(src.empty());
    EXPECT_FALSE(contains(src, "args[2]"))
        << "the explicit-stdin check must not read a fixed argv slot";
    EXPECT_TRUE(std::regex_search(
        src, std::regex(R"(explicitStdin\s*=\s*jsonArg\s*==\s*QStringLiteral\("-"\))")))
        << "the explicit-stdin flag must come from the parsed jsonArg";
    EXPECT_TRUE(std::regex_search(
        src, std::regex(R"(if\s*\(\s*!stdinOpened\s*&&\s*explicitStdin\s*\))")))
        << "stdin_unreadable must be raised whenever `-` was given";
}

// INV-11 — ANTS-6036: a --repo-root with no path is named, not read as the
// request.
TEST(LocalSubagentFramework, Ants6036RepoRootWithNoPathIsNamed) {
    const std::string src = ants_test::slurpFile(SRC_ANTSHELPERMAIN_CPP);
    ASSERT_FALSE(src.empty());
    EXPECT_TRUE(std::regex_search(src, std::regex(
        R"(if\s*\(\s*i \+ 1 >= args\.size\(\)\s*\)\s*return usageFail\(QStringLiteral\("--repo-root needs a path"\))")))
        << "a trailing --repo-root falls through to the request argument";
}
