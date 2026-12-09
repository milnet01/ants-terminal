// ANTS-4999 — read-only git calls run with GIT_OPTIONAL_LOCKS=0, so a probe
// cannot hold .git/index.lock while a user's git commit needs it.
// See tests/features/git_optional_locks/spec.md.

#include "gitwrap.h"

#include "../../_support/srcgrep.h"
#include "../../_support/xdg_guard.h"

#include <gtest/gtest.h>

#include <QByteArray>
#include <QDir>
#include <QString>
#include <QTemporaryDir>

#include <string>

namespace {

constexpr char kVar[] = "GIT_OPTIONAL_LOCKS";

// Clears the variable for one test and restores it after, so a parent
// environment that already sets it cannot make the test pass.
class OptionalLocksUnset {
public:
    OptionalLocksUnset() { m_env.unsetEnv(kVar); }
    OptionalLocksUnset(const OptionalLocksUnset &) = delete;
    OptionalLocksUnset &operator=(const OptionalLocksUnset &) = delete;

private:
    ants_test::XdgGuard m_env;
};

// The body of the function whose signature starts with `anchor`, comments
// stripped so a comment naming the helper cannot satisfy the check.
std::string codeOf(const std::string &src, const std::string &anchor) {
    return ants_test::stripComments(ants_test::slurpFunctionBody(src, anchor));
}

bool usesHelper(const std::string &code) {
    return code.find("readOnlyEnvironment()") != std::string::npos;
}

}  // namespace

// INV-1 — the helper sets the switch.
TEST(GitOptionalLocks, Inv1HelperDisablesOptionalLocks) {
    OptionalLocksUnset unset;
    EXPECT_EQ(GitWrap::readOnlyEnvironment().value(QString::fromLatin1(kVar)),
              QStringLiteral("0"));
}

// INV-2 — GitWrap::run hands it to git.
TEST(GitOptionalLocks, Inv2GitWrapRunHandsItToGit) {
    OptionalLocksUnset unset;
    const GitWrap::Result r = GitWrap::run(QDir::tempPath(),
        {QStringLiteral("-c"),
         QStringLiteral("alias.optlocks=!printf %s \"$GIT_OPTIONAL_LOCKS\""),
         QStringLiteral("optlocks")});
    if (!r.started) GTEST_SKIP() << "git not available on PATH";
    EXPECT_EQ(r.exitCode, 0) << r.stderrTail.constData();
    EXPECT_EQ(r.stdoutBytes, QByteArray("0"))
        << "git's child saw GIT_OPTIONAL_LOCKS=\"" << r.stdoutBytes.constData()
        << "\"";
}

// INV-3 — the runners that do not go through GitWrap::run use the helper.
TEST(GitOptionalLocks, Inv3EveryOtherReadOnlyRunnerUsesIt) {
    const std::string mw = ants_test::slurpMainWindow();
    ASSERT_FALSE(mw.empty());

    const std::string probe =
        codeOf(mw, "void MainWindow::refreshReviewButton()");
    ASSERT_FALSE(probe.empty());
    EXPECT_TRUE(usesHelper(probe)) << "the Review button's git status probe";

    const std::string rcRunGit = codeOf(ants_test::slurpRemoteControl(),
        "QByteArray runGit(const QString &root, const QStringList &argv) {");
    ASSERT_FALSE(rcRunGit.empty());
    EXPECT_TRUE(usesHelper(rcRunGit)) << "RemoteControl's shared runGit";

    const std::string scope = ants_test::slurpFile(SRC_AUDITSCOPE_CPP_PATH);
    ASSERT_FALSE(scope.empty());
    const std::string execGit =
        codeOf(scope, "bool execGit(const QString &root");
    ASSERT_FALSE(execGit.empty());
    EXPECT_TRUE(usesHelper(execGit)) << "auditscope.cpp's execGit";
    // Its other git functions start no git of their own.
    for (const char *anchor : {"QString runGit(const QString &root",
                               "QString runGitRaw(const QString &root",
                               "bool runGitSucceeds(const QString &root"}) {
        const std::string code = codeOf(scope, anchor);
        ASSERT_FALSE(code.empty()) << anchor;
        EXPECT_NE(code.find("execGit("), std::string::npos)
            << "auditscope.cpp " << anchor;
        EXPECT_EQ(code.find("QProcess"), std::string::npos)
            << "auditscope.cpp " << anchor;
    }
}

// INV-4 — the git-context hook script's status call skips optional locks.
TEST(GitOptionalLocks, Inv4HookScriptStatusSkipsOptionalLocks) {
    const std::string hook = ants_test::slurpFunctionBody(
        // ANTS-5558 — the installer moved to ants::claude_setup. ANTS-5109 —
        // the script text moved into gitContextHookScript(), which the
        // installer and the status check share.
        ants_test::slurpFile(SRC_CLAUDESETUP_CPP_PATH),
        "QString gitContextHookScript() {");
    ASSERT_FALSE(hook.empty());
    EXPECT_NE(hook.find("GIT_OPTIONAL_LOCKS=0 git status"), std::string::npos);
}

// INV-5 (ANTS-7262) — a read-only git run looks at the folder it is given,
// whatever repository variables the parent inherited (a git hook sets
// GIT_DIR and GIT_INDEX_FILE for its children).
TEST(GitOptionalLocks, Inv5InheritedRepositoryVariablesAreDropped) {
    QTemporaryDir mine, other;
    ASSERT_TRUE(mine.isValid() && other.isValid());
    for (const QString &dir : {mine.path(), other.path()}) {
        const GitWrap::Result init = GitWrap::run(dir, {QStringLiteral("init"), QStringLiteral("-q")});
        if (!init.started) GTEST_SKIP() << "git not available on PATH";
        ASSERT_EQ(init.exitCode, 0) << init.stderrTail.constData();
    }
    ants_test::XdgGuard env;
    env.setEnv("GIT_DIR", (other.path() + "/.git").toUtf8());
    env.setEnv("GIT_INDEX_FILE", (other.path() + "/.git/index").toUtf8());
    EXPECT_FALSE(GitWrap::readOnlyEnvironment().contains(QStringLiteral("GIT_DIR")));
    EXPECT_FALSE(GitWrap::readOnlyEnvironment().contains(QStringLiteral("GIT_INDEX_FILE")));
    const GitWrap::Result r = GitWrap::run(mine.path(),
        {QStringLiteral("rev-parse"), QStringLiteral("--absolute-git-dir")});
    ASSERT_EQ(r.exitCode, 0) << r.stderrTail.constData();
    EXPECT_EQ(QString::fromUtf8(r.stdoutBytes).trimmed(),
              QDir(mine.path()).canonicalPath() + QStringLiteral("/.git"))
        << "git read the repository the inherited GIT_DIR names";
}
