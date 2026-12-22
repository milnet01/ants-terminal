// Feature-conformance test for spec.md (ANTS-1512).
//
// Source-grep verification that the audit_run scoped-check mode is
// wired into the engine (auditrunner.{h,cpp}), the MCP provider
// (mainwindow.cpp), and the schema descriptor (claudeintegration.cpp).

#include "auditrunner.h"

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"

#include <QDir>
#include <QFile>
#include <QTemporaryDir>

#include <string>

namespace {


bool contains(const std::string &hay, const char *needle) {
    return hay.find(needle) != std::string::npos;
}

}  // namespace

TEST(AuditRunScopedCheck, EngineHeaderDeclaresPathsAndChecks) {
    const std::string hdr = ants_test::slurpFile(SRC_AUDITRUNNER_H_PATH);
    ASSERT_FALSE(hdr.empty());

    // INV-1 — RunRequest carries paths AND checks fields.
    EXPECT_TRUE(contains(hdr, "QStringList paths"))
        << "RunRequest.paths field missing";
    EXPECT_TRUE(contains(hdr, "QStringList checks"))
        << "RunRequest.checks field missing";
}

TEST(AuditRunScopedCheck, EngineRegistersClangTidyAsKnownTool) {
    const std::string src = ants_test::slurpFile(SRC_AUDITRUNNER_CPP_PATH);
    ASSERT_FALSE(src.empty());

    // INV-2 — kKnownTools() contains "clang-tidy". ANTS-1474 — brace-
    // balanced body extraction instead of a fixed byte-window.
    const std::string region =
        ants_test::slurpFunctionBody(src, "kKnownTools()");
    ASSERT_FALSE(region.empty());
    EXPECT_TRUE(contains(region, "\"clang-tidy\""))
        << "kKnownTools must include \"clang-tidy\"";

    // INV-3 — toolHonoursChecks predicate present + returns true for
    // clang-tidy.
    EXPECT_TRUE(contains(src, "toolHonoursChecks"))
        << "toolHonoursChecks predicate missing";
    const std::string thRegion = ants_test::slurpFunctionBody(
        src, "bool toolHonoursChecks(");                       // ANTS-3681
    ASSERT_FALSE(thRegion.empty()) << "toolHonoursChecks body not found";
    EXPECT_TRUE(contains(thRegion, "\"clang-tidy\""))
        << "toolHonoursChecks body must whitelist clang-tidy";
}

TEST(AuditRunScopedCheck, CheckSanitiserPresent) {
    const std::string src = ants_test::slurpFile(SRC_AUDITRUNNER_CPP_PATH);
    ASSERT_FALSE(src.empty());

    // INV-4 — isAuditCheckSafe with the documented regex.
    EXPECT_TRUE(contains(src, "isAuditCheckSafe"))
        << "isAuditCheckSafe sanitiser missing";
    EXPECT_TRUE(contains(src, "^-?[A-Za-z0-9_*.,-]+$"))
        << "isAuditCheckSafe regex literal missing or changed";
}

TEST(AuditRunScopedCheck, RunAuditValidatesPathsAndChecks) {
    const std::string src = ants_test::slurpFile(SRC_AUDITRUNNER_CPP_PATH);
    ASSERT_FALSE(src.empty());

    // INV-5 + INV-6 — runAudit's argument check walks req.paths +
    // req.checks and refuses with code:"bad_args" on unsafe entries or
    // tool/check mismatch.
    const std::string runBody =
        ants_test::slurpFunctionBody(src, "runAudit(const RunRequest");
    ASSERT_FALSE(runBody.empty()) << "runAudit body not found";
    EXPECT_TRUE(contains(runBody, "validateRequest(req, canonProject, r)"))
        << "runAudit must check its arguments through validateRequest";
    const std::string fnRegion = ants_test::slurpFunctionBody(
        src, "bool validateRequest(const RunRequest");
    ASSERT_FALSE(fnRegion.empty()) << "validateRequest body not found";
    EXPECT_TRUE(contains(fnRegion, "for (const QString &p : req.paths)"))
        << "validateRequest must iterate req.paths";
    EXPECT_TRUE(contains(fnRegion, "for (const QString &c : req.checks)"))
        << "validateRequest must iterate req.checks";
    EXPECT_TRUE(contains(fnRegion, "isAuditCheckSafe(c)"))
        << "validateRequest must validate each check entry";
    EXPECT_TRUE(contains(fnRegion, "toolHonoursChecks(t)"))
        << "validateRequest must enforce the tool/check compatibility gate";

    // Each unsafe argument is refused by a real call, before any tool runs.
    QTemporaryDir proj;
    ASSERT_TRUE(proj.isValid());
    const auto refusal = [&](const QString &tool, const QStringList &paths,
                             const QStringList &checks) {
        AuditRunner::RunRequest req;
        req.projectRoot = proj.path();
        req.tools  = {tool};
        req.paths  = paths;
        req.checks = checks;
        const AuditRunner::RunResult r = AuditRunner::runAudit(req);
        EXPECT_EQ(r.code, QStringLiteral("bad_args")) << r.error.toStdString();
        return r.error;
    };
    EXPECT_TRUE(refusal("clang-tidy", {"a;b"}, {}).contains("paths entry"));
    EXPECT_TRUE(refusal("clang-tidy", {}, {"a;b"}).contains("checks entry"));
    EXPECT_TRUE(refusal("cppcheck", {}, {"bugprone-*"}).contains("honoured only"));
}

TEST(AuditRunScopedCheck, ToolArgvBuildsScopedClangTidyInvocation) {
    const std::string src = ants_test::slurpFile(SRC_AUDITRUNNER_CPP_PATH);
    ASSERT_FALSE(src.empty());

    // INV-7 — toolArgv accepts scopedPaths + scopedChecks; clang-tidy
    // branch renders --checks=-*,...
    // NB: toolArgv's signature carries `= {}` default-argument braces, so
    // slurpFunctionBody() would latch onto the first `{}` default and return
    // an empty body. ANTS-3681 — bound it instead by the function's closing
    // brace at column 0, replacing a byte window that had been widened three
    // times as branches above clang-tidy grew.
    const std::string region =
        ants_test::regionBetween(src, "QStringList toolArgv(", "\n}\n");
    ASSERT_FALSE(region.empty()) << "toolArgv not found";
    EXPECT_TRUE(contains(region, "scopedPaths"));
    EXPECT_TRUE(contains(region, "scopedChecks"));
    EXPECT_TRUE(contains(region, "--checks=-*,"))
        << "clang-tidy branch should render the comma-joined --checks=-*";
    EXPECT_TRUE(contains(region, "\"clang-tidy\""))
        << "toolArgv must have a clang-tidy branch";
}

TEST(AuditRunScopedCheck, MainWindowProviderExtractsParams) {
    const std::string mw = ants_test::slurpMainWindow();
    ASSERT_FALSE(mw.empty());

    // ANTS-6221 — the audit_run arguments are read by auditRunRequest.
    const std::string region = ants_test::slurpFunctionBody(
        mw, "AuditRunner::RunRequest auditRunRequest(");
    ASSERT_FALSE(region.empty()) << "auditRunRequest not found";

    // INV-8 — extract both paths and checks from args.
    EXPECT_TRUE(contains(region, "\"paths\""))
        << "audit_run provider must extract paths array from args";
    EXPECT_TRUE(contains(region, "\"checks\""))
        << "audit_run provider must extract checks array from args";
    EXPECT_TRUE(contains(region, "req.paths.append"));
    EXPECT_TRUE(contains(region, "req.checks.append"));
}

TEST(AuditRunScopedCheck, DescriptorDeclaresPropertiesAndClangTidy) {
    const std::string ci = ants_test::slurpClaudeIntegration();
    ASSERT_FALSE(ci.empty());

    // Locate audit_run descriptor block.
    const auto name = ci.find("t[\"name\"] = \"audit_run\"");
    ASSERT_NE(name, std::string::npos);
    const auto end = ci.find("tools.append(t);", name);
    ASSERT_NE(end, std::string::npos);
    const std::string block = ci.substr(name, end - name);

    // INV-9 — paths + checks properties present.
    EXPECT_TRUE(contains(block, "pathsProp"))
        << "descriptor must declare a pathsProp schema entry";
    EXPECT_TRUE(contains(block, "checksProp"))
        << "descriptor must declare a checksProp schema entry";
    EXPECT_TRUE(contains(block, "props[\"paths\"]"));
    EXPECT_TRUE(contains(block, "props[\"checks\"]"));

    // tools description should mention clang-tidy now.
    EXPECT_TRUE(contains(block, "clang-tidy"))
        << "tools description must mention clang-tidy after ANTS-1512";
}

// INV-10 (ANTS-6897) — `paths` is read only under scope auto. Paired with
// `full` or a narrowing scope it refuses bad_args, before any tool runs,
// instead of silently scanning that scope's own file list.
TEST(AuditRunScopedCheck, PathsWithNonAutoScopeRefuses) {
    QTemporaryDir proj;
    ASSERT_TRUE(proj.isValid());
    const auto request = [&](const QString &scope) {
        AuditRunner::RunRequest req;
        req.projectRoot = proj.path();
        req.tools       = {QStringLiteral("cppcheck")};
        req.scope       = scope;
        req.paths       = {QStringLiteral("a.cpp"), QStringLiteral("b.cpp")};
        return req;
    };
    for (const QString &scope : {QStringLiteral("files"),
                                 QStringLiteral("full"),
                                 QStringLiteral("branch-diff"),
                                 QStringLiteral("since-last-run"),
                                 QStringLiteral("since-tag:v1.0")}) {
        const AuditRunner::RunResult r = AuditRunner::runAudit(request(scope));
        EXPECT_FALSE(r.ok) << "INV-10: scope " << scope.toStdString();
        EXPECT_EQ(r.code, QStringLiteral("bad_args")) << scope.toStdString();
        EXPECT_TRUE(r.error.contains(QStringLiteral("ignores paths")))
            << scope.toStdString() << ": " << r.error.toStdString();
    }
    // Control: auto and an omitted scope pass this check. A bogus format,
    // checked after it, stops each run before any tool starts.
    for (const QString &scope : {QString(), QStringLiteral("auto")}) {
        AuditRunner::RunRequest req = request(scope);
        req.formats = {QStringLiteral("bogus")};
        const AuditRunner::RunResult r = AuditRunner::runAudit(req);
        EXPECT_EQ(r.code, QStringLiteral("bad_args"));
        EXPECT_FALSE(r.error.contains(QStringLiteral("ignores paths")))
            << "INV-10: scope '" << scope.toStdString() << "' reads paths";
        EXPECT_TRUE(r.error.contains(QStringLiteral("formats")))
            << r.error.toStdString();
    }
}

// ANTS-7261 — a malformed request gets its own refusal even when the
// concurrency cap is full: every argument check runs before the slot.
TEST(AuditRunScopedCheck, Ants7261BadArgsAreRefusedBeforeTheSlot) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    using namespace AuditRunner;
    const int old = internal::setActiveRunsForTest(2);   // the cap is full
    const auto codeFor = [&](const QString &mode, const QStringList &tools) {
        RunRequest req;
        req.projectRoot = tmp.path();
        req.suppressionsMode = mode;
        req.tools = tools;
        return runAudit(req).code.toStdString();
    };
    const std::string busy = codeFor(QStringLiteral("none"), {});
    const std::string badMode = codeFor(QStringLiteral("bogus"), {});
    const std::string badPath = codeFor(QStringLiteral("path:/etc/passwd"), {});
    const std::string badTool = codeFor(QStringLiteral("none"), {QStringLiteral("no-such-tool")});
    internal::setActiveRunsForTest(old);
    EXPECT_EQ(busy, "server_busy") << "control: a well-formed request waits for a slot";
    EXPECT_EQ(badMode, "bad_args") << "an unknown suppressions mode";
    EXPECT_EQ(badPath, "bad_path") << "a suppressions file outside the project";
    EXPECT_EQ(badTool, "bad_tool") << "an unknown tool";
}

// ANTS-7261 — clazy's -p takes the build folder, as clang-tidy's does
// (clazy-standalone --help: "-p <build-path>").
TEST(AuditRunScopedCheck, Ants7261ClazyGetsTheBuildFolder) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = QFileInfo(tmp.path()).canonicalFilePath();
    ASSERT_TRUE(QDir().mkpath(root + "/build"));
    QFile db(root + "/build/compile_commands.json");
    ASSERT_TRUE(db.open(QIODevice::WriteOnly));
    db.write("[]\n");
    db.close();
    const QStringList args = AuditRunner::internal::toolArgv(QStringLiteral("clazy"), root);
    const qsizetype p = args.indexOf(QStringLiteral("-p"));
    ASSERT_GE(p, 0) << args.join(' ').toStdString();
    ASSERT_LT(p + 1, args.size());
    EXPECT_EQ(args.at(p + 1).toStdString(), (root + "/build").toStdString())
        << "clazy -p was not given the build folder";
}
