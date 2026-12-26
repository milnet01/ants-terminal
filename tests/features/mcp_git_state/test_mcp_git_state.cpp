// Source-grep harness for ANTS-1250 — locks the wiring contract for
// the new `git_state` consolidated MCP tool (status/log/diff). See
// spec.md.
//
// Exit 0 = all 13 invariants hold.

#include "../../_support/expect.h"
#include "remotecontrol.h"

#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QTemporaryDir>

#include <cstdio>
#include <regex>
#include <string>

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"
#include "../../_support/testfiles.h"

#ifndef ANTS_CLAUDEINTEGRATION_SOURCES
#error "ANTS_CLAUDEINTEGRATION_SOURCES compile definition required"
#endif
#ifndef SRC_CLAUDE_INTEGRATION_H_PATH
#error "SRC_CLAUDE_INTEGRATION_H_PATH compile definition required"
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
#ifndef SRC_GITWRAP_CPP_PATH
#error "SRC_GITWRAP_CPP_PATH compile definition required"
#endif
#ifndef SRC_GITWRAP_H_PATH
#error "SRC_GITWRAP_H_PATH compile definition required"
#endif
#ifndef CMAKELISTS_PATH
#error "CMAKELISTS_PATH compile definition required"
#endif

ANTS_TEST_SCOPE();

namespace {


using ants_test::contains;

}  // namespace

TEST(McpGitState, WiringContract) {
    expect_reset();

    const std::string ciCpp = ants_test::slurpClaudeIntegration();
    const std::string ciHdr = ants_test::slurpFile(SRC_CLAUDE_INTEGRATION_H_PATH);
    const std::string rcHdr = ants_test::slurpFile(SRC_REMOTECONTROL_H_PATH);
    const std::string rcCpp = ants_test::slurpRemoteControl();
    const std::string mwCpp = ants_test::slurpMainWindow();
    const std::string gwCpp = ants_test::slurpFile(SRC_GITWRAP_CPP_PATH);
    const std::string gwHdr = ants_test::slurpFile(SRC_GITWRAP_H_PATH);
    const std::string cmake = ants_test::slurpFile(CMAKELISTS_PATH);

    // INV-1 — cmdGitState declared public on RemoteControl alongside
    // the ANTS-1244/1248/1249 trio.
    expect(contains(rcHdr, "cmdGitState(const QJsonObject &req)"),
           "INV-1",
           "cmdGitState decl missing from src/remotecontrol.h "
           "(must sit next to cmdWorkspaceSearch / cmdFileOutline in "
           "the public block)");

    // INV-2 — body has 13 INV anchors (one per spec invariant), spread
    // across remotecontrol.cpp + gitwrap.cpp.
    std::regex anchorRe(R"(//\s*ANTS-1250-INV-\d+)");
    auto countAnchors = [&](const std::string &s) -> long {
        auto begin = std::sregex_iterator(s.begin(), s.end(), anchorRe);
        auto end   = std::sregex_iterator();
        return std::distance(begin, end);
    };
    const long anchorCount = countAnchors(rcCpp) + countAnchors(gwCpp) +
                             countAnchors(gwHdr);
    char detail2[200];
    std::snprintf(detail2, sizeof detail2,
                  "expected >=13 // ANTS-1250-INV-N anchors across "
                  "remotecontrol.cpp + gitwrap.{cpp,h}, found %ld",
                  anchorCount);
    expect(anchorCount >= 13, "INV-2", detail2);

    // INV-3 — shell-less argv. Anyone who forks git in this codebase
    // must do so via gitwrap.cpp's QProcess argv form. We assert that
    // gitwrap.cpp does not contain shell escapes.
    expect(!contains(gwCpp, "bash -c"),
           "INV-3a",
           "gitwrap.cpp contains 'bash -c' — shell-less argv violated");
    expect(!contains(gwCpp, "/bin/sh"),
           "INV-3b",
           "gitwrap.cpp contains '/bin/sh' — shell-less argv violated");
    expect(!contains(gwCpp, "system("),
           "INV-3c",
           "gitwrap.cpp contains 'system(' — shell-less argv violated");
    expect(!contains(gwCpp, "popen("),
           "INV-3d",
           "gitwrap.cpp contains 'popen(' — shell-less argv violated");

    // INV-4 — gitwrap.cpp invokes QProcess::start("git", argv), directly or
    // through the ANTS-5527 host-aware HostExec::start(proc, "git", argv).
    std::regex gitStart(
        R"((\.start\s*\(|HostExec::start\s*\(\s*\w+\s*,)\s*(QStringLiteral\s*\(\s*)?"git")");
    expect(std::regex_search(gwCpp, gitStart),
           "INV-4",
           "gitwrap.cpp does not call QProcess::start(\"git\", ...) "
           "with an argv list");

    // INV-5 — IPC dispatcher routes "git-state".
    expect(contains(rcCpp, "\"git-state\"") &&
           contains(rcCpp, "cmdGitState"),
           "INV-5",
           "remotecontrol.cpp dispatch missing \"git-state\" → "
           "cmdGitState routing");

    // INV-6 — tools/list registers a single "git_state" entry with
    // op enum {status, log, diff}. ANTS-3365 — op is no longer in
    // required[] (it defaults to "status"); the schema advertises that.
    expect(contains(ciCpp, "\"git_state\""),
           "INV-6a",
           "tools/list missing \"git_state\" name registration");
    {
        // The window is git_state's own tool block: from its name to the
        // next tool's `["name"] =`. A fixed size was widened twice
        // (ANTS-3365, ANTS-3377) and broke again when ANTS-5098 lengthened
        // the detail text, so it is bounded by structure instead.
        // ANTS-4919 — the descriptors live in their own files, after the
        // handler code, so search only the descriptor pieces.
        const std::string desc = ants_test::toolSchemaPiecesText(ciCpp);
        const size_t pos = desc.find("\"git_state\"");
        bool ok = false;
        if (pos != std::string::npos) {
            const size_t next = desc.find("[\"name\"] =", pos + 1);
            const size_t windowEnd = next == std::string::npos ? desc.size() : next;
            const std::string window = desc.substr(pos, windowEnd - pos);
            ok = contains(window, "\"status\"") &&
                 contains(window, "\"log\"") &&
                 contains(window, "\"diff\"") &&
                 contains(window, "\"op\"") &&
                 // op default surfaced in-schema (ANTS-3365).
                 contains(window, "\"default\"");
        }
        expect(ok, "INV-6b",
               "git_state inputSchema does not declare op enum "
               "{status,log,diff} + op default (ANTS-3365)");
    }

    // INV-7 — tools/list schema declares the git_state tool.
    // ANTS-1253 collapsed the per-tool dispatch into a registry lookup.
    std::regex schemaRe(R"("name"\]\s*=\s*"git_state")");
    expect(std::regex_search(ciCpp, schemaRe),
           "INV-7",
           "claudeintegration.cpp missing tools/list schema entry for git_state");

    const std::string dispatch = ants_test::slurpFunctionBody(
        ciCpp, "ClaudeIntegration::mcpToolsCall(");
    expect(!dispatch.empty() && !contains(dispatch, "\"git_state\""),
           "INV-7b",
           "tools/call must not carry a git_state clause of its own");

    // INV-8 — header has the single registry surface (ANTS-1253).
    expect(contains(ciHdr, "registerToolProvider(const QString &name"),
           "INV-8a",
           "claudeintegration.h missing registerToolProvider declaration (ANTS-1253)");
    expect(contains(ciHdr, "m_toolProviders"),
           "INV-8b",
           "claudeintegration.h missing m_toolProviders registry member (ANTS-1253)");

    // INV-9 — mainwindow.cpp registers git_state via the registry.
    expect(contains(mwCpp, "registerToolProvider(\"git_state\""),
           "INV-9a",
           "mainwindow.cpp does not register git_state in "
           "setupClaudeMcpProviders (ANTS-1253)");
    expect(contains(mwCpp, "cmdGitState"),
           "INV-9b",
           "mainwindow.cpp does not delegate the provider lambda to "
           "m_remoteControl->cmdGitState");

    // INV-10 — cmdGitState dispatches on op ∈ {status, log, diff}.
    const std::string handler = ants_test::stripComments(ants_test::slurpFunctionBody(
        rcCpp, "QJsonDocument RemoteControl::cmdGitState("));
    expect(contains(handler, "op == QLatin1String(\"status\")") &&
           contains(handler, "op == QLatin1String(\"log\")") &&
           contains(handler, "op == QLatin1String(\"diff\")"),
           "INV-10a",
           "remotecontrol.cpp does not dispatch on op string literals "
           "{status, log, diff}");
    // ANTS-6771 — bad_mode error code surfaced for unknown op.
    expect(contains(handler, "gitErr(\"bad_mode\""),
           "INV-10b",
           "remotecontrol.cpp does not surface bad_mode error for "
           "unknown op (spec § 4 INV-1)");
    // ANTS-3365 — an omitted op defaults to "status" (a bare
    // git_state{caller_cwd} returns the one-call status read). The
    // dispatch is `if (op.isEmpty()) op = ... "status"` before the
    // {status,log,diff} branches; a non-empty unknown op still bad_mode.
    expect(contains(handler, "op.isEmpty()") &&
           contains(rcCpp, "ANTS-3365"),
           "INV-10c",
           "remotecontrol.cpp cmdGitState does not default an omitted "
           "op to \"status\" (ANTS-3365)");
    // The schema must drop op from `required` and advertise the default.
    expect(contains(ciCpp, "ANTS-3365"),
           "INV-10d",
           "claudeintegration.cpp git_state schema does not mark op "
           "optional / default \"status\" (ANTS-3365)");

    // INV-11 — stricter range regex closes leading-`-` flag-injection.
    // The regex literal in source must use `[a-zA-Z0-9._/^~]` (no `-`)
    // as the first character class of a rev-component. Spec § 4 INV-4.
    expect(contains(rcCpp, "[a-zA-Z0-9._/^~]"),
           "INV-11a",
           "remotecontrol.cpp range regex does not exclude `-` from "
           "the first character of a rev-component (cold-eyes "
           "S1250-1 leading-flag injection)");
    // bad_range error code reachable.
    expect(contains(rcCpp, "\"bad_range\""),
           "INV-11b",
           "remotecontrol.cpp does not surface bad_range error code");

    // ANTS-2074 — op:diff with no `range` defaults to the working-tree
    // diff (bare `git diff`) instead of refusing with bad_range. The
    // worktreeDiff flag gates whether `range` is appended to argv.
    expect(contains(rcCpp, "worktreeDiff"),
           "ANTS-2074",
           "runDiffOp does not implement the working-tree default "
           "(worktreeDiff) for an omitted range");

    // INV-12 — gitwrap uses 5 s + 200 ms two-tier kill timer
    // (kWallBudgetMs / kKillGraceMs) and calls terminate() + kill().
    expect(contains(gwCpp, "kWallBudgetMs"),
           "INV-12a",
           "gitwrap.cpp missing 5 s wall-budget constant (kWallBudgetMs)");
    expect(contains(gwCpp, "kKillGraceMs"),
           "INV-12b",
           "gitwrap.cpp missing 200 ms grace constant (kKillGraceMs)");
    // The kill loop lives once, in ProcessDrain (ANTS-7450); gitwrap calls it
    // with kKillGraceMs, which selects the terminate-then-kill ladder.
    std::string drainPath = SRC_GITWRAP_CPP_PATH;
    drainPath.replace(drainPath.rfind("gitwrap.cpp"), 11, "processdrain.cpp");
    const std::string drainCpp = ants_test::slurpFile(drainPath.c_str());
    expect(contains(gwCpp, "ProcessDrain::run("),
           "INV-12c",
           "gitwrap.cpp does not run git through ProcessDrain::run");
    expect(contains(drainCpp, ".terminate(") && contains(drainCpp, ".kill("),
           "INV-12d",
           "processdrain.cpp does not call QProcess::terminate() then kill()");
    expect(!contains(gwCpp, "waitForReadyRead"),
           "INV-12e",
           "gitwrap.cpp has its own read loop again; one loop lives in ProcessDrain");

    // INV-13 — CMake wires src/gitwrap.cpp into the build.
    expect(contains(cmake, "src/gitwrap.cpp"),
           "INV-13",
           "CMakeLists.txt does not list src/gitwrap.cpp in "
           "ants_core_lib SOURCES");

    EXPECT_EQ(0, expect_failures()) << expect_failures() << " ANTS-1250 invariant(s) failed";
}

// Runs git in `root` as a test identity, with no signing and no hooks.
static bool gitIn(const QString &root, const QStringList &args) {
    QProcess p;
    p.setWorkingDirectory(root);
    p.start(QStringLiteral("git"), QStringList{
        QStringLiteral("-c"), QStringLiteral("user.name=t"),
        QStringLiteral("-c"), QStringLiteral("user.email=t@example.invalid"),
        QStringLiteral("-c"), QStringLiteral("commit.gpgsign=false"),
        QStringLiteral("-c"), QStringLiteral("core.hooksPath=/dev/null")} + args);
    return p.waitForFinished(60000) && p.exitCode() == 0;
}

// ANTS-8087 — status paths are the names on disk: unquoted, and a rename
// gives its new name with the old one beside it.
TEST(McpGitState, Ants8087StatusPathsAreTheNamesOnDisk) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = QFileInfo(tmp.path()).canonicalFilePath();
    const auto git = [&root](const QStringList &args) { return gitIn(root, args); };
    const auto put = [&root](const QString &name) {
        return ants_test::writeFile(root + QLatin1Char('/') + name, "x\n");
    };
    ASSERT_TRUE(git({QStringLiteral("init"), QStringLiteral("-q")}));
    ASSERT_TRUE(put(QStringLiteral("old name.txt")));
    ASSERT_TRUE(git({QStringLiteral("add"), QStringLiteral("-A")}));
    ASSERT_TRUE(git({QStringLiteral("commit"), QStringLiteral("-q"),
                     QStringLiteral("-m"), QStringLiteral("init")}));
    ASSERT_TRUE(git({QStringLiteral("mv"), QStringLiteral("old name.txt"),
                     QStringLiteral("new name.txt")}));
    const QString accented = QString::fromUtf8("\xc3\xa9.txt");
    ASSERT_TRUE(put(QStringLiteral("my file.txt")));
    ASSERT_TRUE(put(accented));

    RemoteControl rc(nullptr);
    const QJsonObject o = rc.cmdGitState(QJsonObject{
        {QStringLiteral("caller_cwd"), root},
        {QStringLiteral("op"), QStringLiteral("status")}}).object();
    QStringList paths;
    for (const auto &v : o.value(QStringLiteral("files")).toArray()) {
        const QJsonObject f = v.toObject();
        paths << f.value(QStringLiteral("path")).toString();
        if (f.value(QStringLiteral("index")).toString() == QLatin1String("R")) {
            EXPECT_EQ(f.value(QStringLiteral("orig_path")).toString(),
                      QStringLiteral("old name.txt"));
        }
    }
    paths.sort();
    QStringList expected{QStringLiteral("my file.txt"), QStringLiteral("new name.txt"),
                         accented};
    expected.sort();
    EXPECT_EQ(paths, expected);
}

// ANTS-1495 — status names the repository's other working folders, and says
// nothing about them when there are none.
TEST(McpGitState, Ants1495StatusListsTheWorktrees) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString base = QFileInfo(tmp.path()).canonicalFilePath();
    const QString root = base + QStringLiteral("/main");
    ASSERT_TRUE(QDir().mkpath(root));
    ASSERT_TRUE(gitIn(root, {"init", "-q", "-b", "trunk"}));
    ASSERT_TRUE(gitIn(root, {"commit", "-q", "--allow-empty", "-m", "init"}));

    RemoteControl rc(nullptr);
    const auto status = [&rc](const QString &cwd) {
        return rc.cmdGitState(QJsonObject{{"caller_cwd", cwd}, {"op", "status"}}).object();
    };
    EXPECT_FALSE(status(root).contains("worktrees"));

    ASSERT_TRUE(gitIn(root, {"worktree", "add", "-q", "-b", "fix/a", "../side one"}));
    ASSERT_TRUE(gitIn(root, {"worktree", "add", "-q", "--detach", "../loose"}));
    ASSERT_TRUE(gitIn(root, {"worktree", "add", "-q", "-b", "old", "../gone"}));
    ASSERT_TRUE(QDir(base + QStringLiteral("/gone")).removeRecursively());

    const auto text = [&](const QString &cwd) {
        std::string out;
        for (const QJsonValue v : status(cwd).value("worktrees").toArray()) {
            const QJsonObject w = v.toObject();
            out += QDir(base).relativeFilePath(w.value("path").toString()).toStdString() + "="
                + w.value("branch").toString().toStdString()
                + (w.value("current").toBool() ? " current" : "")
                + (w.value("missing").toBool() ? " missing" : "") + ";";
        }
        return out;
    };
    EXPECT_EQ(text(root), "main=trunk current;gone=old missing;loose=;side one=fix/a;");
    EXPECT_EQ(text(base + QStringLiteral("/side one")),
              "main=trunk;gone=old missing;loose=;side one=fix/a current;");

    // A bare repository is no working folder, so its one worktree is alone.
    ASSERT_TRUE(gitIn(base, {"clone", "-q", "--bare", "main", "bare.git"}));
    ASSERT_TRUE(gitIn(base + QStringLiteral("/bare.git"), {"worktree", "add", "-q", "../w", "trunk"}));
    EXPECT_FALSE(status(base + QStringLiteral("/w")).contains("worktrees"));
}
