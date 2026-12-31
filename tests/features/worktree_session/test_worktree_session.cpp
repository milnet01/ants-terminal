#include <gtest/gtest.h>

#include "../../_support/testfiles.h"
#include "../../_support/xdg_guard.h"
#include "gitwrap.h"
#include "worktreesession.h"
#include "worktreedialogs.h"

#include <QLineEdit>
#include <QPushButton>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

namespace {
using namespace WorktreeSession;
using ants_test::slurpBytes;
using ants_test::writeFile;

class WorktreeTest : public ::testing::Test {
protected:
    QTemporaryDir temp;
    ants_test::XdgGuard guard;
    const QString project = temp.filePath("My Project");
    const QString branch = "claude/1";
    const QString folder = project + ".worktrees/claude-1";

    QByteArray git(const QString &dir, const QStringList &args) {
        const auto result = GitWrap::run(dir, args);
        EXPECT_EQ(result.exitCode, 0) << args.join(' ').toStdString() << ": " << result.stderrTail.toStdString();
        return result.stdoutBytes.trimmed();
    }

    void commit(const QString &dir, const QByteArray &text) {
        ASSERT_TRUE(writeFile(dir + "/file", text));
        git(dir, {"add", "."});
        git(dir, {"commit", "-m", "change"});
    }

    void SetUp() override {
        ASSERT_TRUE(temp.isValid());
        guard.setEnv("GIT_CONFIG_NOSYSTEM", "1");
        guard.setEnv("GIT_CONFIG_GLOBAL", "/dev/null");
        guard.setEnv("HOME", temp.path().toUtf8());
        ASSERT_TRUE(QDir().mkpath(project));
        git(project, {"-c", "init.defaultBranch=main", "init"});
        git(project, {"config", "init.defaultBranch", "main"});
        git(project, {"config", "user.name", "Test"});
        git(project, {"config", "user.email", "test@example.invalid"});
        git(project, {"config", "commit.gpgsign", "false"});
        ASSERT_TRUE(writeFile(project + "/.gitignore", "*.tmp\n"));
        commit(project, "original");
    }

    void start() {
        const QString error = create(prepare(project), branch);
        ASSERT_TRUE(error.isEmpty()) << error.toStdString();
        ASSERT_TRUE(QFileInfo::exists(folder + "/file"));
    }
};

TEST_F(WorktreeTest, StartsFromTheFocusedCheckout) {
    const auto plan = prepare(project);
    ASSERT_TRUE(plan.error.isEmpty()) << plan.error.toStdString();
    EXPECT_EQ(plan.suggestion, branch);
    EXPECT_EQ(folderFor(plan, branch), folder);
    start();
    EXPECT_EQ(git(project, {"status", "--porcelain"}), QByteArray());
    EXPECT_EQ(git(project, {"config", "--local", "branch.claude/1.ants-base"}), "main");
    commit(folder, "second");
    ASSERT_TRUE(writeFile(folder + "/file", "not committed"));
    const auto next = prepare(folder);
    EXPECT_TRUE(next.dirty);
    EXPECT_EQ(next.suggestion, "claude/2");
    EXPECT_EQ(next.base, branch);
    EXPECT_EQ(create(next, next.suggestion), QString());
    const QString other = project + ".worktrees/claude-2";
    EXPECT_EQ(slurpBytes(other + "/file"), "second");
    EXPECT_EQ(inspect(other).base, branch);
}

TEST_F(WorktreeTest, RefusesBadNamesAndTakenFolders) {
    const auto plan = prepare(project);
    ASSERT_TRUE(plan.error.isEmpty()) << plan.error.toStdString();
    ASSERT_TRUE(QDir().mkpath(folder));
    for (const QString &name : QStringList{"", "-x", "--force", "a..b", "main", branch, "@{-1}"}) {
        EXPECT_FALSE(problem(plan, name).isEmpty()) << name.toStdString();
        EXPECT_FALSE(create(plan, name).isEmpty()) << name.toStdString();
    }
    EXPECT_EQ(git(project, {"branch", "--format=%(refname:short)"}), "main");
}

TEST_F(WorktreeTest, RefusesDetachedAndUnborn) {
    EXPECT_FALSE(prepare(temp.path()).error.isEmpty());
    git(project, {"checkout", "--detach"});
    EXPECT_FALSE(prepare(project).error.isEmpty());
    git(temp.path(), {"init"});
    EXPECT_FALSE(prepare(temp.path()).error.isEmpty());
}

TEST_F(WorktreeTest, RechecksChangesAtRemoval) {
    start();
    const auto shown = inspect(folder);
    ASSERT_TRUE(shown.error.isEmpty()) << shown.error.toStdString();
    ASSERT_TRUE(writeFile(folder + "/file", "changed"));
    EXPECT_EQ(inspect(folder).changes, 1);
    EXPECT_FALSE(removeFolder(shown, {}).error.isEmpty());
    EXPECT_EQ(slurpBytes(folder + "/file"), "changed");
    git(folder, {"restore", "file"});
    ASSERT_TRUE(writeFile(folder + "/new", "unsaved"));
    EXPECT_FALSE(removeFolder(shown, {}).error.isEmpty());
    EXPECT_EQ(slurpBytes(folder + "/new"), "unsaved");
}

TEST_F(WorktreeTest, RefusesOpenShellsAndLocks) {
    start();
    const auto shown = inspect(folder);
    ASSERT_TRUE(QDir().mkpath(folder + "/inside"));
    EXPECT_FALSE(removeFolder(shown, {folder + "/inside"}).error.isEmpty());
    EXPECT_FALSE(removeFolder(shown, {folder}).error.isEmpty());
    EXPECT_EQ(slurpBytes(folder + "/file"), "original");
    git(project, {"worktree", "lock", folder});
    EXPECT_FALSE(removeFolder(shown, {}).error.isEmpty());
    EXPECT_TRUE(QFileInfo::exists(folder));
}

TEST_F(WorktreeTest, KeepsUnmergedCommits) {
    start();
    commit(folder, "keep this");
    const auto shown = inspect(folder);
    EXPECT_EQ(shown.ahead, 1);
    const auto result = removeFolder(shown, {});
    EXPECT_TRUE(result.removed) << result.error.toStdString();
    EXPECT_FALSE(QFileInfo::exists(folder));
    EXPECT_EQ(result.note, "The work is kept on branch claude/1.");
    EXPECT_EQ(git(project, {"show", "claude/1:file"}), "keep this");
    EXPECT_EQ(git(project, {"config", "--local", "branch.claude/1.ants-base"}), "main");
}

TEST_F(WorktreeTest, MergesThenRemoves) {
    start();
    commit(folder, "merge this");
    const auto shown = inspect(folder);
    EXPECT_EQ(merge(shown), QString());
    EXPECT_EQ(slurpBytes(project + "/file"), "merge this");
    EXPECT_EQ(inspect(folder).ahead, 0);
    const auto result = removeFolder(shown, {});
    EXPECT_TRUE(result.removed) << result.error.toStdString();
    EXPECT_FALSE(QFileInfo::exists(folder));
    EXPECT_EQ(git(project, {"branch", "--format=%(refname:short)"}), "main");
    EXPECT_EQ(GitWrap::run(project, {"config", "--local", "--get", "branch.claude/1.ants-base"}).exitCode, 1);
}

TEST_F(WorktreeTest, AbortsConflict) {
    start();
    commit(folder, "theirs");
    commit(project, "ours");
    const auto before = git(project, {"rev-parse", "HEAD"});
    EXPECT_FALSE(merge(inspect(folder)).isEmpty());
    EXPECT_EQ(git(project, {"rev-parse", "HEAD"}), before);
    EXPECT_EQ(slurpBytes(project + "/file"), "ours");
    EXPECT_EQ(git(project, {"status", "--porcelain"}), QByteArray());
    EXPECT_FALSE(QFileInfo::exists(project + "/.git/MERGE_HEAD"));
}

TEST_F(WorktreeTest, ChecksBothCheckoutsAgain) {
    start();
    commit(folder, "ready");
    const auto shown = inspect(folder);
    ASSERT_TRUE(writeFile(folder + "/later", "draft"));
    EXPECT_FALSE(merge(shown).isEmpty());
    EXPECT_EQ(slurpBytes(project + "/file"), "original");
    git(folder, {"add", "later"});
    git(folder, {"commit", "-m", "also this"});
    ASSERT_TRUE(writeFile(project + "/tracked", "pending"));
    git(project, {"add", "tracked"});
    EXPECT_FALSE(merge(shown).isEmpty());
    EXPECT_EQ(slurpBytes(project + "/tracked"), "pending");
    EXPECT_EQ(slurpBytes(project + "/file"), "original");
}

TEST_F(WorktreeTest, ConfirmsIgnoredNamesAgainIfTheyChange) {
    start();
    ASSERT_TRUE(writeFile(folder + "/cache.tmp/entry", "only copy"));
    const auto shown = inspect(folder);
    EXPECT_EQ(shown.ignored, QStringList{"cache.tmp"});
    EXPECT_TRUE(removeFolder(shown, {}).confirm);
    EXPECT_EQ(slurpBytes(folder + "/cache.tmp/entry"), "only copy");
    ASSERT_TRUE(writeFile(folder + "/new.tmp", "also"));
    EXPECT_TRUE(removeFolder(shown, {}, true).confirm);
    EXPECT_EQ(slurpBytes(folder + "/new.tmp"), "also");
    EXPECT_TRUE(removeFolder(inspect(folder), {}, true).removed);
}

TEST_F(WorktreeTest, LeavesOtherWorktreesAlone) {
    git(project, {"worktree", "add", "-b", branch, "--", folder, "HEAD"});
    EXPECT_FALSE(inspect(folder).error.isEmpty());
    EXPECT_FALSE(inspect(project).error.isEmpty());
    EXPECT_TRUE(QFileInfo::exists(folder));
}

TEST_F(WorktreeTest, FindsLinkedBaseAndRefusesMissingCheckout) {
    start();
    const auto next = prepare(folder);
    ASSERT_EQ(create(next, next.suggestion), QString());
    const auto child = folderFor(next, next.suggestion);
    commit(child, "two");
    const auto shown = inspect(child);
    git(folder, {"switch", "-c", "elsewhere"});
    EXPECT_FALSE(merge(shown).isEmpty());
    EXPECT_EQ(slurpBytes(folder + "/file"), "original");
    git(folder, {"switch", branch});
    EXPECT_EQ(merge(shown), QString());
    EXPECT_EQ(slurpBytes(folder + "/file"), "two");
    EXPECT_EQ(slurpBytes(project + "/file"), "original");
    EXPECT_TRUE(removeFolder(shown, {}).removed);
    EXPECT_EQ(GitWrap::run(project, {"show-ref", "--verify", "--quiet", "refs/heads/claude/2"}).exitCode, 1);
}

TEST_F(WorktreeTest, RefusesInitializedSubmodule) {
    start();
    const QString sub = folder + "/module";
    ASSERT_TRUE(QDir().mkpath(sub));
    git(sub, {"init", "-b", "main"});
    git(sub, {"config", "user.name", "Test"});
    git(sub, {"config", "user.email", "test@example.invalid"});
    git(sub, {"config", "commit.gpgsign", "false"});
    git(sub, {"config", "init.defaultBranch", "main"});
    commit(sub, "submodule");
    ASSERT_TRUE(writeFile(folder + "/.gitmodules", "[submodule \"module\"]\n path = module\n url = ./module\n"));
    commit(folder, "with module");
    const auto shown = inspect(folder);
    ASSERT_EQ(shown.changes, 0);
    EXPECT_FALSE(removeFolder(shown, {}).error.isEmpty());
    EXPECT_EQ(slurpBytes(sub + "/file"), "submodule");
}

TEST_F(WorktreeTest, PreservesIgnoredFileInBase) {
    start();
    ASSERT_TRUE(writeFile(folder + "/local.tmp", "incoming"));
    git(folder, {"add", "-f", "local.tmp"});
    git(folder, {"commit", "-m", "add file"});
    ASSERT_TRUE(writeFile(project + "/local.tmp", "private"));
    EXPECT_FALSE(merge(inspect(folder)).isEmpty());
    EXPECT_EQ(slurpBytes(project + "/local.tmp"), "private");
}

TEST_F(WorktreeTest, EscapeKeepsTheFolder) {
    start();
    auto *dialog = new WorktreeFinishDialog(inspect(folder), [] { return QStringList(); }, nullptr);
    dialog->show();
    bool keepDefault = false;
    for (auto *button : dialog->findChildren<QPushButton *>())
        if (button->text() == "Keep It") keepDefault = button->isDefault();
    EXPECT_TRUE(keepDefault);
    QTest::keyClick(dialog, Qt::Key_Escape);
    EXPECT_FALSE(dialog->isVisible());
    EXPECT_TRUE(QFileInfo::exists(folder));
}

TEST_F(WorktreeTest, RequiresConfirmationForNewIgnoredPaths) {
    start();
    ASSERT_TRUE(writeFile(folder + "/data/one.tmp", "first"));
    const auto shown = inspect(folder);
    ASSERT_TRUE(removeFolder(shown, {}).confirm);
    ASSERT_TRUE(writeFile(folder + "/data/two.tmp", "second"));
    EXPECT_TRUE(removeFolder(shown, {}, true).confirm);
    EXPECT_EQ(slurpBytes(folder + "/data/two.tmp"), "second");
}

TEST_F(WorktreeTest, KeepsBranchIfBaseDisappears) {
    start();
    commit(folder, "work");
    const auto shown = inspect(folder);
    git(project, {"switch", "-c", "elsewhere"});
    git(project, {"branch", "-d", "main"});
    EXPECT_FALSE(merge(shown).isEmpty());
    EXPECT_TRUE(removeFolder(shown, {}).removed);
    EXPECT_EQ(git(project, {"show", "claude/1:file"}), "work");
}

TEST_F(WorktreeTest, CreatesAndConfirmsInDialogs) {
    QWidget parent;
    auto *session = new WorktreeSessionDialog(prepare(project), &parent);
    QSignalSpy ready(session, &WorktreeSessionDialog::sessionReady);
    session->show();
    auto *name = session->findChild<QLineEdit *>();
    ASSERT_TRUE(name);
    EXPECT_EQ(name->text(), branch);
    QPushButton *add = nullptr;
    for (auto *button : session->findChildren<QPushButton *>())
        if (button->text() == "&Create") add = button;
    ASSERT_TRUE(add);
    ASSERT_TRUE(QTest::qWaitFor([&] { return add->isEnabled(); }, 30000));
    add->click();
    EXPECT_FALSE(add->isEnabled());
    session->close();
    EXPECT_TRUE(session->isVisible()) << "closed while the folder was made";
    ASSERT_TRUE(ready.wait(30000));
    EXPECT_EQ(ready.first().at(0).toString(), folder);
    EXPECT_EQ(ready.first().at(1).toString(), "My Project: claude/1");

    ASSERT_TRUE(writeFile(folder + "/ignored.tmp", "ignored"));
    auto *finish = new WorktreeFinishDialog(inspect(folder), [] { return QStringList(); }, &parent);
    finish->show();
    QPushButton *remove = nullptr;
    for (auto *button : finish->findChildren<QPushButton *>())
        if (button->text() == "Remove Folder") remove = button;
    ASSERT_TRUE(remove);
    remove->click();
    EXPECT_FALSE(remove->isEnabled());
    finish->close();
    EXPECT_TRUE(finish->isVisible()) << "closed while git worked";
    ASSERT_TRUE(QTest::qWaitFor([&] { return remove->isEnabled(); }, 30000));
    EXPECT_EQ(remove->text(), "Remove, and Lose Those Files");
    EXPECT_EQ(slurpBytes(folder + "/ignored.tmp"), "ignored");
    QSignalSpy removed(finish, &WorktreeFinishDialog::folderRemoved);
    remove->click();
    ASSERT_TRUE(removed.wait(30000));
    EXPECT_FALSE(QFileInfo::exists(folder));
}

}  // namespace
