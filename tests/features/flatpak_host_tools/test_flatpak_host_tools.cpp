// Feature-conformance test for spec.md (ANTS-5527).
//
// INV-1..3 drive the pure HostExec::wrap. INV-4 scrapes the MCP subprocess
// sites for a bare tool name handed straight to QProcess.

#include "hostexec.h"

#include "../../_support/srcgrep.h"

#include <gtest/gtest.h>

#include <QFile>
#include <QRegularExpression>

namespace {

QProcessEnvironment envOf(std::initializer_list<std::pair<const char *, const char *>> kv) {
    QProcessEnvironment e;
    for (const auto &p : kv) e.insert(QString::fromUtf8(p.first), QString::fromUtf8(p.second));
    return e;
}

}  // namespace

// INV-1
TEST(FlatpakHostTools, OutsideSandboxUnchanged) {
    const auto l = HostExec::wrap(QStringLiteral("git"),
                                  {QStringLiteral("status")},
                                  QStringLiteral("/repo"),
                                  envOf({{"GIT_OPTIONAL_LOCKS", "0"}}),
                                  false, envOf({}));
    EXPECT_EQ(l.program, QStringLiteral("git"));
    EXPECT_EQ(l.args, QStringList{QStringLiteral("status")});
}

// INV-2
TEST(FlatpakHostTools, InsideSandboxGoesThroughFlatpakSpawn) {
    const auto l = HostExec::wrap(QStringLiteral("rg"),
                                  {QStringLiteral("--json"), QStringLiteral("foo")},
                                  QStringLiteral("/home/u/proj"),
                                  QProcessEnvironment(), true, envOf({}));
    EXPECT_EQ(l.program, QStringLiteral("flatpak-spawn"));
    const QStringList want{QStringLiteral("--host"), QStringLiteral("--watch-bus"),
                           QStringLiteral("--directory=/home/u/proj"),
                           QStringLiteral("--"), QStringLiteral("rg"),
                           QStringLiteral("--json"), QStringLiteral("foo")};
    EXPECT_EQ(l.args, want);
}

TEST(FlatpakHostTools, NoDirectoryWhenDirEmpty) {
    const auto l = HostExec::wrap(QStringLiteral("git"), {},
                                  QString(), QProcessEnvironment(), true, envOf({}));
    EXPECT_FALSE(l.args.join(' ').contains(QStringLiteral("--directory")));
    EXPECT_EQ(l.args.last(), QStringLiteral("git"));
}

// INV-3
TEST(FlatpakHostTools, CallerSetVariablesCrossAsEnv) {
    const auto base = envOf({{"PATH", "/app/bin:/usr/bin"}, {"LANG", "C"}});
    const auto env  = envOf({{"PATH", "/app/bin:/usr/bin"}, {"LANG", "en_ZA.UTF-8"},
                             {"GIT_OPTIONAL_LOCKS", "0"}});
    const auto l = HostExec::wrap(QStringLiteral("git"), {QStringLiteral("status")},
                                  QString(), env, true, base);
    const int sep = l.args.indexOf(QStringLiteral("--"));
    ASSERT_GE(sep, 0);
    const QStringList opts = l.args.mid(0, sep);
    EXPECT_TRUE(opts.contains(QStringLiteral("--env=GIT_OPTIONAL_LOCKS=0")));
    EXPECT_TRUE(opts.contains(QStringLiteral("--env=LANG=en_ZA.UTF-8")));
    EXPECT_FALSE(opts.join(' ').contains(QStringLiteral("PATH")));
}

TEST(FlatpakHostTools, EmptyEnvAddsNoEnvToken) {
    const auto l = HostExec::wrap(QStringLiteral("ctest"), {}, QString(),
                                  QProcessEnvironment(), true,
                                  envOf({{"PATH", "/usr/bin"}}));
    EXPECT_FALSE(l.args.join(' ').contains(QStringLiteral("--env=")));
}

// INV-6 (ANTS-7028)
TEST(FlatpakHostTools, HostStartFailureReadsAsMissingTool) {
    const QByteArray refusal(
        "Portal call failed: Failed to start command: Failed to execute "
        "child process \xE2\x80\x9Cgit\xE2\x80\x9D (No such file or directory)\n");
    const QByteArray remote(
        "Portal call failed: GDBus.Error:org.freedesktop.DBus.Error.FileNotFound: "
        "Failed to start command: Failed to execute child process \"git\"\n");
    EXPECT_TRUE(HostExec::hostStartFailed(true, 1, refusal));
    EXPECT_TRUE(HostExec::hostStartFailed(true, 1, remote));
    // Outside a sandbox, or with another exit code, it is git's own result.
    EXPECT_FALSE(HostExec::hostStartFailed(false, 1, refusal));
    EXPECT_FALSE(HostExec::hostStartFailed(true, 128, refusal));
    // `git config` runs under env, which reports a missing git itself.
    const QByteArray viaEnv(
        "env: \xE2\x80\x98git\xE2\x80\x99: No such file or directory\n");
    EXPECT_TRUE(HostExec::hostStartFailed(true, 127, viaEnv));
    EXPECT_FALSE(HostExec::hostStartFailed(false, 127, viaEnv));
    // git itself failing, and a portal that cannot be reached at all.
    EXPECT_FALSE(HostExec::hostStartFailed(
        true, 1, QByteArray("fatal: not a git repository\n")));
    EXPECT_FALSE(HostExec::hostStartFailed(
        true, 1, QByteArray("Portal call failed: The name org.freedesktop.Flatpak "
                            "was not provided by any .service files\n")));

    // git_state's runner applies it, so the refusal becomes git_missing.
    QFile f(QStringLiteral(ANTS_SOURCE_DIR "/src/gitwrap.cpp"));
    ASSERT_TRUE(f.open(QIODevice::ReadOnly));
    EXPECT_TRUE(QString::fromUtf8(f.readAll())
                    .contains(QStringLiteral("HostExec::hostStartFailed(")));
}

// INV-6 (ANTS-7139) — focused_test's runner applies it too, so a runner the
// host lacks refuses ctest_missing or runner_missing.
TEST(FlatpakHostTools, Ants7139FocusedTestRunnerUsesHostStartFailed) {
    QFile f(QStringLiteral(ANTS_SOURCE_DIR "/src/remotecontrol_state.cpp"));
    ASSERT_TRUE(f.open(QIODevice::ReadOnly));
    const QString text = QString::fromUtf8(f.readAll());
    const qsizetype begin = text.indexOf(QStringLiteral("static FocusedRun runFocused("));
    ASSERT_GE(begin, 0) << "runFocused not found";
    const qsizetype end = text.indexOf(QStringLiteral("\n}\n"), begin);
    ASSERT_GT(end, begin);
    EXPECT_TRUE(text.mid(begin, end - begin)
                    .contains(QStringLiteral("HostExec::hostStartFailed(")))
        << "runFocused does not read a host start failure as a missing runner";
}

// INV-6 (ANTS-8097) — and mutation_probe's, which answers command_not_found.
TEST(FlatpakHostTools, Ants8097MutationProbeRunnerUsesHostStartFailed) {
    QFile f(QStringLiteral(ANTS_SOURCE_DIR "/src/remotecontrol_workspace.cpp"));
    ASSERT_TRUE(f.open(QIODevice::ReadOnly));
    const QString text = QString::fromUtf8(f.readAll());
    const qsizetype begin = text.indexOf(QStringLiteral("RunOut MutationBatch::runCommand("));
    ASSERT_GE(begin, 0) << "MutationBatch::runCommand not found";
    const qsizetype end = text.indexOf(QStringLiteral("\n}\n"), begin);
    ASSERT_GT(end, begin);
    EXPECT_TRUE(text.mid(begin, end - begin)
                    .contains(QStringLiteral("HostExec::hostStartFailed(")))
        << "a command the host lacks reads as a run that exited 1";
}

// INV-4
TEST(FlatpakHostTools, McpSitesUseTheHelper) {
    const char *files[] = {
        "src/gitwrap.cpp", "src/remotecontrol_workspace.cpp",
        "src/remotecontrol_state.cpp", "src/remotecontrol_review.cpp",
        "src/remotecontrol_roadmap_backfill.cpp", "src/debtsweepengine.cpp",
        // auditcache.cpp and auditengine.cpp run git through AuditScope::runGit.
        "src/auditscope.cpp",
        "src/projectsettings.cpp",
    };
    static const QRegularExpression bare(
        QString::fromUtf8(R"re((\.|->)start\(\s*(QStringLiteral\()?"(rg|git|ctest|bash)")re"));
    static const QRegularExpression setProg(
        QString::fromUtf8(R"re(setProgram\(\s*(QStringLiteral\()?"(rg|git|ctest|bash)")re"));
    for (const char *rel : files) {
        QFile f(QStringLiteral(ANTS_SOURCE_DIR "/") + QString::fromUtf8(rel));
        ASSERT_TRUE(f.open(QIODevice::ReadOnly)) << rel;
        const QString text = QString::fromUtf8(f.readAll());
        EXPECT_FALSE(bare.match(text).hasMatch()) << rel << " starts a bare tool";
        EXPECT_TRUE(text.contains(QStringLiteral("HostExec::start("))) << rel;
        int programs = 0;
        for (auto it = setProg.globalMatch(text); it.hasNext(); it.next()) ++programs;
        EXPECT_GE(int(text.count(QStringLiteral("HostExec::start(*"))), programs)
            << rel << ": a setProgram tool process starts without HostExec";
    }
}

// INV-5 (ANTS-5598)
TEST(FlatpakHostTools, TerminalWindowsUseTheHelper) {
    const char *files[] = {
        "src/diffviewer.cpp", "src/roadmapdialog.cpp",
        "src/auditdialog.cpp", "src/mainwindow.cpp",
    };
    static const QRegularExpression bare(
        QString::fromUtf8(R"re((\.|->)start\(\s*(QStringLiteral\()?"(git|gh)")re"));
    static const QRegularExpression setProg(
        QString::fromUtf8(R"re(setProgram\(\s*(QStringLiteral\()?"(git|gh)")re"));
    for (const char *rel : files) {
        QString text;
        // ANTS-1677 INV-3 — a split class spans its source list.
        if (QString::fromUtf8(rel) == QLatin1String("src/mainwindow.cpp")) {
            text = QString::fromStdString(
                ants_test::slurpSourceList(ANTS_MAINWINDOW_SOURCES));
        } else if (QString::fromUtf8(rel) == QLatin1String("src/auditdialog.cpp")) {
            text = QString::fromStdString(
                ants_test::slurpSourceList(ANTS_AUDITDIALOG_SOURCES));
        } else {
            QFile f(QStringLiteral(ANTS_SOURCE_DIR "/") + QString::fromUtf8(rel));
            ASSERT_TRUE(f.open(QIODevice::ReadOnly)) << rel;
            text = QString::fromUtf8(f.readAll());
        }
        ASSERT_FALSE(text.isEmpty()) << rel;
        EXPECT_FALSE(bare.match(text).hasMatch()) << rel << " starts a bare git/gh";
        int programs = 0;
        for (auto it = setProg.globalMatch(text); it.hasNext(); it.next()) ++programs;
        EXPECT_GE(int(text.count(QStringLiteral("HostExec::start(*"))), programs)
            << rel << ": a setProgram(\"git\"|\"gh\") process starts without HostExec";
    }
}

// INV-7 (ANTS-6043) — a repository variable the caller removed is unset on
// the host; one it kept is not.
TEST(FlatpakHostTools, Ants6043RemovedGitVariablesAreUnsetOnTheHost) {
    const auto l = HostExec::wrap(QStringLiteral("git"), {QStringLiteral("status")},
                                  QString(), envOf({{"GIT_WORK_TREE", "/w"}}),
                                  true, envOf({}));
    const QStringList cmd = l.args.mid(l.args.indexOf(QStringLiteral("--")) + 1);
    ASSERT_FALSE(cmd.isEmpty());
    EXPECT_EQ(cmd.first(), QStringLiteral("env"));
    EXPECT_TRUE(cmd.join(' ').contains(QStringLiteral("-u GIT_DIR")));
    EXPECT_FALSE(cmd.join(' ').contains(QStringLiteral("-u GIT_WORK_TREE")));
    EXPECT_EQ(cmd.mid(cmd.size() - 2),
              (QStringList{QStringLiteral("git"), QStringLiteral("status")}));
}
