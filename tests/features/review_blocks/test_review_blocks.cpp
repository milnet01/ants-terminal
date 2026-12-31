#include "diffblocks.h"
#include "diffcomments.h"
#include "diffviewer.h"
#include "gitsafety.h"

#include "../../_support/testfiles.h"
#include "../../_support/window_sandbox.h"

#include <gtest/gtest.h>

#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QContextMenuEvent>
#include <QDialog>
#include <QMenu>
#include <QMessageBox>
#include <QProcess>
#include <QPushButton>
#include <QTextBrowser>
#include <QUrl>

#include <sys/stat.h>

#include <memory>

namespace {

struct ReviewRepo {
    ants_test::WindowSandbox box;
    QString cwd;
    QByteArray output;

    bool init() {
        if (!box.init()) return false;
        box.guard.setTestMode(false);
        for (const auto &name : GitSafety::repositoryEnvVars()) box.guard.unsetEnv(name.toUtf8());
        box.guard.setEnv("GIT_CONFIG_NOSYSTEM", "1");
        box.guard.setEnv("GIT_CONFIG_GLOBAL", "/dev/null");
        cwd = box.tmp.filePath("repo");
        return QDir().mkpath(cwd + "/sub") && git({"init", "-q"});
    }

    bool git(const QStringList &args) {
        QProcess p;
        p.setWorkingDirectory(cwd);
        p.start("git", QStringList{"-c", "user.name=t", "-c", "user.email=t@example.com"} + args);
        if (!p.waitForFinished(10000)) return false;
        output = p.readAllStandardOutput();
        return p.exitStatus() == QProcess::NormalExit && p.exitCode() == 0;
    }

    bool write(const QString &path, const QByteArray &text) const {
        QFile file(cwd + "/" + path);
        return file.open(QIODevice::WriteOnly) && file.write(text) == text.size() && file.flush();
    }

    bool commit() {
        return git({"add", "."}) && git({"commit", "-qm", "base"});
    }
};

}  // namespace

TEST(ReviewBlocks, LinksMenuCopyAndComments) {
    ReviewRepo repo;
    ASSERT_TRUE(repo.init() && repo.write("example", "old\n") && repo.commit());
    ASSERT_TRUE(repo.write("example", "new\n") && repo.write("loose", "untouched\n"));
    std::unique_ptr<QDialog> dialog(diffviewer::show(nullptr, repo.cwd + "/sub", {}, {},
        [](const auto &) { return QString(); }));
    auto *viewer = dialog->findChild<QTextBrowser *>();
    ASSERT_TRUE(viewer && ants_test::waitUntil([&] { return viewer->toPlainText().contains("+untouched"); }));
    const QString text = viewer->toPlainText();
    ASSERT_EQ(text.count("Keep"), 1) << "Only the tracked block should offer Keep";
    EXPECT_EQ(text.count("Undo"), 1);
    const auto lines = text.split('\n');
    const auto line = diffcomments::lineAt(lines, lines.indexOf("+new"));
    ASSERT_TRUE(line && line->path == "example" && line->number == 1);
    for (auto *button : dialog->findChildren<QPushButton *>())
        if (button->text() == "Copy Diff") button->click();
    const auto copy = QApplication::clipboard()->text();
    EXPECT_TRUE(copy.contains("+new") && !copy.contains("Keep") && !copy.contains("Undo"));

    viewer->setTextCursor(viewer->document()->find("+new"));
    QContextMenuEvent event(QContextMenuEvent::Keyboard, {}, {});
    QApplication::sendEvent(viewer, &event);
    auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
    ASSERT_TRUE(menu && menu->actions().size() >= 3);
    EXPECT_EQ(menu->actions().at(0)->text(), "Comment on This Line…");
    ASSERT_EQ(menu->actions().at(1)->text(), "Keep This Block");
    EXPECT_EQ(menu->actions().at(2)->text(), "Undo This Block");
    menu->actions().at(1)->trigger();
    menu->close();
    ASSERT_TRUE(ants_test::waitUntil([&] { return viewer->toPlainText().contains("✓ Kept"); }));
    ASSERT_TRUE(repo.git({"show", ":example"}));
    EXPECT_EQ(repo.output, "new\n");
}

TEST(ReviewBlocks, LinkUndoAndPutBack) {
    ReviewRepo repo;
    ASSERT_TRUE(repo.init() && repo.write("x", "old\n") && repo.commit() && repo.write("x", "new\n"));
    std::unique_ptr<QDialog> dialog(diffviewer::show(nullptr, repo.cwd, {}));
    auto *viewer = dialog->findChild<QTextBrowser *>();
    ASSERT_TRUE(viewer && ants_test::waitUntil([&] { return viewer->toPlainText().contains("+new"); }));
    const auto undo = viewer->document()->find("Undo");
    ASSERT_FALSE(undo.isNull()) << "Header has no Undo link";
    const auto link = undo.charFormat().anchorHref();
    ASSERT_FALSE(link.isEmpty());
    viewer->anchorClicked(QUrl(link));
    auto *restore = dialog->findChild<QPushButton *>("reviewPutBack");
    ASSERT_TRUE(restore && ants_test::waitUntil([&] { return restore->isVisible(); }));
    QFile file(repo.cwd + "/x");
    ASSERT_TRUE(file.open(QIODevice::ReadOnly));
    EXPECT_EQ(file.readAll(), "old\n");
    file.close();
    restore->click();
    ASSERT_TRUE(ants_test::waitUntil([&] { return restore->isHidden(); }));
    ASSERT_TRUE(file.open(QIODevice::ReadOnly));
    EXPECT_EQ(file.readAll(), "new\n");
}

namespace {

using namespace diffblocks;
using ants_test::slurpBytes;

QList<Block> shown(ReviewRepo &repo) {
    if (!repo.git(diffArgs() + QStringList{"--patch", "HEAD"})) return {};
    const auto head = repo.output;
    if (!repo.git(diffArgs() + QStringList{"-U0"})) return {};
    return split(head, repo.output);
}

QByteArray three(const QByteArray &first, const QByteArray &middle, const QByteArray &last) {
    const QByteArray gap = "\n1\n2\n3\n4\n5\n6\n7\n8\n";
    return first + gap + middle + gap + last;
}

const QByteArray item = "item {\n a\n b\n c\n}\n";
const QByteArray changedItem = "item {\n a\n CHANGED\n c\n}\n";
const QByteArray upper = QByteArray("above\n").repeated(10);

QByteArray items(const QByteArray &fifth, const QByteArray &added = {}, const QByteArray &third = item) {
    return "top\n" + added + item.repeated(2) + third + item + fifth + item.repeated(3);
}

}  // namespace

TEST(ReviewBlocks, UndoOnlyMiddleAndRestoreBytes) {
    ReviewRepo repo;
    const QString path = QStringLiteral("sub/a \"café\" [one]");
    const auto before = three("before", "old  ", "end");
    const auto after = three("changed", "new\xff  ", "final");
    ASSERT_TRUE(repo.init() && repo.write(path, before) && repo.commit() && repo.write(path, after));
    const auto blocks = shown(repo);
    ASSERT_EQ(blocks.size(), 3);
    const auto result = change(repo.cwd, blocks.at(1), Action::Undo);
    ASSERT_TRUE(result.error.isEmpty()) << result.error.toStdString();
    ASSERT_EQ(result.copies.size(), 1);
    const auto copy = result.copies.first().file;
    EXPECT_EQ(slurpBytes(copy), after);
    EXPECT_TRUE(slurpBytes(copy + ".patch").contains("+new\xff  "));
    EXPECT_EQ(slurpBytes(repo.cwd + "/" + path), three("changed", "old  ", "final"));
    EXPECT_TRUE(putBack(repo.cwd, result.copies).isEmpty());
    EXPECT_EQ(slurpBytes(repo.cwd + "/" + path), after);
}

TEST(ReviewBlocks, SettingsAndLineEndings) {
    ReviewRepo repo;
    ASSERT_TRUE(repo.init());
    ASSERT_TRUE(repo.write("c", "one\nold\nlast\n"));
    ASSERT_TRUE(repo.write("a", "one\r\nold  \r\n") && repo.write("b", "last") && repo.commit());
    ASSERT_TRUE(repo.git({"config", "diff.noprefix", "true"}));
    ASSERT_TRUE(repo.git({"config", "diff.external", "false"}));
    ASSERT_TRUE(repo.git({"config", "core.autocrlf", "true"}));
    ASSERT_TRUE(repo.git({"config", "apply.whitespace", "fix"}));
    const QByteArray current = "one\r\nnew\r\nlast\r\n";
    ASSERT_TRUE(repo.write("c", current));
    const auto normalized = shown(repo);
    ASSERT_EQ(normalized.size(), 1);
    const auto &normalizedBlock = normalized.first();
    EXPECT_EQ(normalizedBlock.text.count("\n+"), 1) << "Only one line was added";
    EXPECT_EQ(normalizedBlock.text.count("\n-"), 1) << "Only one line was removed";
    const auto undo = change(repo.cwd, normalizedBlock, Action::Undo);
    ASSERT_TRUE(undo.error.isEmpty()) << undo.error.toStdString();
    EXPECT_EQ(slurpBytes(repo.cwd + "/c"), "one\r\nold\r\nlast\r\n");
    ASSERT_TRUE(putBack(repo.cwd, undo.copies).isEmpty());
    EXPECT_EQ(slurpBytes(repo.cwd + "/c"), current);
    ASSERT_TRUE(change(repo.cwd, normalizedBlock, Action::Keep).error.isEmpty());
    ASSERT_TRUE(repo.git({"show", ":c"}));
    EXPECT_EQ(repo.output, "one\nnew\nlast\n");
    ASSERT_TRUE(repo.git({"diff", "--no-ext-diff"}) && repo.output.isEmpty());
    ASSERT_TRUE(repo.git({"commit", "-qm", "normalized"}));

    ASSERT_TRUE(repo.write("a", "one\r\nnew  \r\n") && repo.write("b", "changed  "));
    const auto blocks = shown(repo);
    ASSERT_EQ(blocks.size(), 2);
    for (const auto &block : blocks) {
        const auto result = change(repo.cwd, block, Action::Undo);
        ASSERT_TRUE(result.error.isEmpty()) << result.error.toStdString();
        EXPECT_EQ(slurpBytes(repo.cwd + "/" + block.path), block.path == "a" ? "one\r\nold  \r\n" : "last");
        EXPECT_TRUE(putBack(repo.cwd, result.copies).isEmpty());
        EXPECT_EQ(slurpBytes(repo.cwd + "/" + block.path), block.path == "a" ? "one\r\nnew  \r\n" : "changed  ");
    }
}

TEST(ReviewBlocks, KeepFifthItemBelowUnstagedLines) {
    ReviewRepo repo;
    ASSERT_TRUE(repo.init() && repo.write("x", items(item)) && repo.commit());
    ASSERT_TRUE(repo.write("x", items(changedItem, upper)));
    const auto blocks = shown(repo);
    ASSERT_EQ(blocks.size(), 2);
    ASSERT_TRUE(change(repo.cwd, blocks.last(), Action::Keep).error.isEmpty());
    ASSERT_TRUE(repo.git({"show", ":x"}));
    EXPECT_EQ(repo.output, items(changedItem)) << "Keep missed the fifth item";
    EXPECT_EQ(slurpBytes(repo.cwd + "/x"), items(changedItem, upper));
}

TEST(ReviewBlocks, UnkeepFifthItemBelowUnstagedLines) {
    for (const auto &staged : {QByteArray(), upper}) {
        ReviewRepo repo;
        const auto third = staged.isEmpty() ? item : changedItem;
        ASSERT_TRUE(repo.init() && repo.write("x", items(item, {}, third)) && repo.commit());
        ASSERT_TRUE(repo.write("x", items(changedItem, staged, third)) && repo.git({"add", "x"}));
        const auto current = items(changedItem, staged + upper, third);
        ASSERT_TRUE(repo.write("x", current));
        const auto blocks = shown(repo);
        ASSERT_EQ(blocks.size(), 2);
        ASSERT_TRUE(blocks.last().kept && change(repo.cwd, blocks.last(), Action::Unkeep).error.isEmpty());
        ASSERT_TRUE(repo.git({"show", ":x"}));
        EXPECT_EQ(repo.output, items(item, staged, third)) << "Unkeep missed the fifth item";
        EXPECT_EQ(slurpBytes(repo.cwd + "/x"), current);
    }
}

TEST(ReviewBlocks, UndoKeptFifthItemAndPutBack) {
    ReviewRepo repo;
    ASSERT_TRUE(repo.init() && repo.write("x", items(item)) && repo.commit());
    ASSERT_TRUE(repo.write("x", items(changedItem)) && repo.git({"add", "x"}));
    ASSERT_TRUE(repo.write("x", items(changedItem, upper)));
    const auto blocks = shown(repo);
    ASSERT_EQ(blocks.size(), 2);
    ASSERT_TRUE(blocks.last().kept);
    const auto undo = change(repo.cwd, blocks.last(), Action::Undo);
    ASSERT_TRUE(undo.error.isEmpty()) << undo.error.toStdString();
    ASSERT_TRUE(repo.git({"show", ":x"}));
    EXPECT_EQ(repo.output, items(item));
    EXPECT_EQ(slurpBytes(repo.cwd + "/x"), items(item, upper));
    ASSERT_TRUE(putBack(repo.cwd, undo.copies).isEmpty());
    ASSERT_TRUE(repo.git({"show", ":x"}));
    EXPECT_EQ(repo.output, items(changedItem)) << "Put It Back staged the wrong item";
    EXPECT_EQ(slurpBytes(repo.cwd + "/x"), items(changedItem, upper));
}

TEST(ReviewBlocks, UndoKeptWithRepeatedReplacement) {
    for (const auto &staged : {QByteArray(), upper}) {
        ReviewRepo repo;
        ASSERT_TRUE(repo.init() && repo.write("x", items(item, {}, changedItem)) && repo.commit());
        ASSERT_TRUE(repo.write("x", items(changedItem, staged, changedItem)) && repo.git({"add", "x"}));
        const auto current = items(changedItem, staged + upper, changedItem);
        ASSERT_TRUE(repo.write("x", current));
        const auto blocks = shown(repo);
        ASSERT_EQ(blocks.size(), 2);
        ASSERT_TRUE(blocks.last().kept);
        const auto undo = change(repo.cwd, blocks.last(), Action::Undo);
        ASSERT_TRUE(undo.error.isEmpty()) << undo.error.toStdString();
        ASSERT_TRUE(repo.git({"show", ":x"}));
        EXPECT_EQ(repo.output, items(item, staged, changedItem)) << "Undo targeted the wrong staged item";
        EXPECT_EQ(slurpBytes(repo.cwd + "/x"), items(item, staged + upper, changedItem))
            << "Undo targeted the wrong working item";
        ASSERT_TRUE(putBack(repo.cwd, undo.copies).isEmpty());
        ASSERT_TRUE(repo.git({"show", ":x"}));
        EXPECT_EQ(repo.output, items(changedItem, staged, changedItem));
        EXPECT_EQ(slurpBytes(repo.cwd + "/x"), current);
    }
}

TEST(ReviewBlocks, UndoLowerDeletion) {
    ReviewRepo repo;
    const QByteArray shorter = "item {\n a\n c\n}\n";
    ASSERT_TRUE(repo.init() && repo.write("x", items(item, {}, shorter)) && repo.commit());
    const auto current = items(shorter, upper, shorter);
    ASSERT_TRUE(repo.write("x", current));
    const auto blocks = shown(repo);
    ASSERT_EQ(blocks.size(), 2);
    ASSERT_TRUE(blocks.last().text.contains("\n- b\n") && !blocks.last().text.contains("\n+"));
    const auto undo = change(repo.cwd, blocks.last(), Action::Undo);
    ASSERT_TRUE(undo.error.isEmpty()) << undo.error.toStdString();
    EXPECT_EQ(slurpBytes(repo.cwd + "/x"), items(item, upper, shorter)) << "Restored the wrong deleted line";
    ASSERT_TRUE(putBack(repo.cwd, undo.copies).isEmpty());
    EXPECT_EQ(slurpBytes(repo.cwd + "/x"), current);
}

TEST(ReviewBlocks, UndoLowerAddedCopy) {
    ReviewRepo repo;
    const QByteArray divider = "end\nof\ngroup\n";
    const auto first = item + item + divider;
    const auto before = first + item + divider + "last\n";
    const auto shift = QByteArray("above\n").repeated(first.count('\n'));
    const auto current = "top\n" + shift + first + item + item + divider + "last\n";
    ASSERT_TRUE(repo.init() && repo.write("x", "top\n" + before) && repo.commit() && repo.write("x", current));
    const auto blocks = shown(repo);
    ASSERT_EQ(blocks.size(), 2);
    ASSERT_TRUE(blocks.last().text.count("\n+") == 5 && !blocks.last().text.contains("\n-"));
    const auto undo = change(repo.cwd, blocks.last(), Action::Undo);
    ASSERT_TRUE(undo.error.isEmpty()) << undo.error.toStdString();
    EXPECT_EQ(slurpBytes(repo.cwd + "/x"), "top\n" + shift + before) << "Removed the wrong added copy";
    ASSERT_EQ(undo.copies.size(), 1);
    ASSERT_TRUE(repo.git({"apply", undo.copies.first().file + ".patch"}));
    EXPECT_EQ(slurpBytes(repo.cwd + "/x"), current);
}

TEST(ReviewBlocks, KeepToggleAndUndoKept) {
    ReviewRepo repo;
    ASSERT_TRUE(repo.init() && repo.write("x", three("a", "b", "c")) && repo.commit());
    ASSERT_TRUE(repo.write("x", three("A", "B", "C")));
    auto blocks = shown(repo);
    ASSERT_EQ(blocks.size(), 3);
    ASSERT_TRUE(change(repo.cwd, blocks[1], Action::Keep).error.isEmpty());
    ASSERT_TRUE(repo.git({"diff", "--cached"}));
    EXPECT_TRUE(repo.output.contains("+B\n") && repo.output.count("@@ -") == 1);
    blocks = shown(repo);
    ASSERT_EQ(blocks.size(), 3);
    ASSERT_TRUE(!blocks[0].kept && blocks[1].kept && !blocks[2].kept);
    ASSERT_TRUE(change(repo.cwd, blocks[1], Action::Unkeep).error.isEmpty());
    ASSERT_TRUE(repo.git({"diff", "--cached"}) && repo.output.isEmpty());
    blocks = shown(repo);
    ASSERT_EQ(blocks.size(), 3);
    ASSERT_TRUE(change(repo.cwd, blocks[1], Action::Keep).error.isEmpty());
    blocks = shown(repo);
    ASSERT_EQ(blocks.size(), 3);
    const auto result = change(repo.cwd, blocks[1], Action::Undo);
    ASSERT_TRUE(result.error.isEmpty()) << result.error.toStdString();
    EXPECT_EQ(slurpBytes(repo.cwd + "/x"), three("A", "b", "C"));
    ASSERT_TRUE(repo.git({"diff", "--cached"}));
    EXPECT_TRUE(repo.output.isEmpty()) << "Kept block remained staged";
    EXPECT_TRUE(putBack(repo.cwd, result.copies).isEmpty());
    ASSERT_TRUE(repo.git({"show", ":x"}));
    EXPECT_EQ(repo.output, three("a", "B", "c"));
}

TEST(ReviewBlocks, RefusePartlyStaged) {
    ReviewRepo repo;
    ASSERT_TRUE(repo.init() && repo.write("x", "one\ntwo\n") && repo.commit());
    ASSERT_TRUE(repo.write("x", "ONE\ntwo\n") && repo.git({"add", "x"}) && repo.write("x", "ONE\nTWO\n"));
    const auto blocks = shown(repo);
    ASSERT_EQ(blocks.size(), 1);
    auto result = change(repo.cwd, blocks.first(), Action::Undo);
    EXPECT_TRUE(result.error.contains("Part of this block")) << "Partly staged undo was not refused";
    EXPECT_EQ(slurpBytes(repo.cwd + "/x"), "ONE\nTWO\n");
    ASSERT_TRUE(repo.git({"show", ":x"}));
    EXPECT_EQ(repo.output, "ONE\ntwo\n");
}

TEST(ReviewBlocks, RefuseStaleBytes) {
    ReviewRepo repo;
    ASSERT_TRUE(repo.init() && repo.write("x", "base\n") && repo.commit() && repo.write("x", "\xfe\n"));
    const auto blocks = shown(repo);
    ASSERT_EQ(blocks.size(), 1);
    ASSERT_TRUE(repo.write("x", "\xff\n"));
    EXPECT_FALSE(change(repo.cwd, blocks.first(), Action::Undo).error.isEmpty()) << "Stale undo accepted";
    EXPECT_FALSE(change(repo.cwd, blocks.first(), Action::Keep).error.isEmpty()) << "Stale keep accepted";
    EXPECT_EQ(slurpBytes(repo.cwd + "/x"), "\xff\n");
    ASSERT_TRUE(repo.git({"diff", "--cached"}) && repo.output.isEmpty());
}

TEST(ReviewBlocks, BulkCopiesAndLeavesKeptAndNew) {
    ReviewRepo repo;
    ASSERT_TRUE(repo.init() && repo.write("x", three("a", "b", "c")) && repo.write("y", "old") && repo.commit());
    ASSERT_TRUE(repo.write("x", three("A", "b", "c")) && repo.git({"add", "x"}));
    ASSERT_TRUE(repo.write("x", three("A", "B", "C")) && repo.write("y", "new") && repo.write("loose", "safe"));
    const auto blocks = shown(repo);
    ASSERT_EQ(blocks.size(), 4);
    const auto result = undoAll(repo.cwd, blocks);
    ASSERT_TRUE(result.error.isEmpty()) << result.error.toStdString();
    ASSERT_EQ(result.copies.size(), 2);
    for (const auto &copy : result.copies)
        EXPECT_EQ(slurpBytes(copy.file), copy.path == "x" ? three("A", "B", "C") : QByteArray("new"));
    EXPECT_EQ(slurpBytes(repo.cwd + "/x"), three("A", "b", "c"));
    EXPECT_EQ(slurpBytes(repo.cwd + "/y"), "old");
    EXPECT_EQ(slurpBytes(repo.cwd + "/loose"), "safe");
    ASSERT_TRUE(putBack(repo.cwd, result.copies).isEmpty());
    EXPECT_EQ(slurpBytes(repo.cwd + "/x"), three("A", "B", "C"));
    EXPECT_EQ(slurpBytes(repo.cwd + "/y"), "new");
    ASSERT_TRUE(repo.write("y", "later"));
    EXPECT_TRUE(putBack(repo.cwd, result.copies).contains(QFileInfo(result.copies.first().file).absolutePath()));
    EXPECT_EQ(slurpBytes(repo.cwd + "/y"), "later");
}

TEST(ReviewBlocks, NoCopyNoUndo) {
    ReviewRepo repo;
    ASSERT_TRUE(repo.init() && repo.write("x", "old") && repo.commit() && repo.write("x", "new"));
    const auto blocks = shown(repo);
    ASSERT_EQ(blocks.size(), 1);
    const auto dir = copyFolder(repo.cwd);
    ASSERT_TRUE(QDir().mkpath(dir) && QFile::setPermissions(dir, QFile::ReadOwner | QFile::ExeOwner));
    const auto result = change(repo.cwd, blocks.first(), Action::Undo);
    ASSERT_TRUE(QFile::setPermissions(dir, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
    EXPECT_FALSE(result.error.isEmpty()) << "Undo went ahead without a copy";
    EXPECT_EQ(slurpBytes(repo.cwd + "/x"), "new");
}

TEST(ReviewBlocks, UnsupportedAndCutHaveNoLinks) {
    const QByteArray header = "diff --git a/x b/x\n";
    const QByteArray body = "--- a/x\n+++ b/x\n@@ -1 +1 @@\n-old\n+new\n";
    for (const QByteArray &meta : QList<QByteArray>{
             "old mode 100644\nnew mode 100755\nindex abc..def\n",
             "rename from a\nrename to x\nindex abc..def 100644\n",
             "index abc..def 120000\n", "index abc..def 160000\n"})
        EXPECT_TRUE(split(header + meta + body, {}).isEmpty()) << meta.toStdString();
    EXPECT_TRUE(split(header + "Binary files a/x and b/x differ\n", {}).isEmpty());
    EXPECT_TRUE(split("diff --cc x\n@@@ -1 -1 +1 @@@\n++new\n", {}).isEmpty());
    const auto regular = header + "index abc..def 100644\n" + body;
    EXPECT_TRUE(split(regular, {}, true).isEmpty()) << "Cut block offered actions";
    EXPECT_EQ(split(regular, {}).size(), 1);
}

TEST(ReviewBlocks, CommitHasNoLinks) {
    ReviewRepo repo;
    ASSERT_TRUE(repo.init() && repo.write("x", "new\n") && repo.commit());
    std::unique_ptr<QDialog> dialog(diffviewer::showCommit(nullptr, repo.cwd, "HEAD", {}));
    auto *viewer = dialog->findChild<QTextBrowser *>();
    ASSERT_TRUE(viewer && ants_test::waitUntil([&] { return viewer->toPlainText().contains("+new"); }));
    EXPECT_FALSE(viewer->toPlainText().contains("Keep") || viewer->toPlainText().contains("Undo"));
}

TEST(ReviewBlocks, BulkAsksFirstAndOffersPutBack) {
    ReviewRepo repo;
    ASSERT_TRUE(repo.init() && repo.write("x", "old") && repo.commit() && repo.write("x", "new"));
    std::unique_ptr<QDialog> dialog(diffviewer::show(nullptr, repo.cwd, {}));
    auto *viewer = dialog->findChild<QTextBrowser *>();
    ASSERT_TRUE(viewer && ants_test::waitUntil([&] { return viewer->toPlainText().contains("+new"); }));
    auto *bulk = dialog->findChild<QPushButton *>("reviewUndoAll");
    auto *restore = dialog->findChild<QPushButton *>("reviewPutBack");
    ASSERT_TRUE(bulk && bulk->isEnabled() && restore && restore->isHidden());
    bulk->click();
    auto *ask = dialog->findChild<QMessageBox *>();
    ASSERT_TRUE(ask && ask->isVisible());
    EXPECT_EQ(ask->defaultButton(), ask->button(QMessageBox::Cancel));
    EXPECT_TRUE(ask->text().contains("1 block in 1 file"));
    EXPECT_EQ(slurpBytes(repo.cwd + "/x"), "new");
    for (auto *button : ask->buttons())
        if (ask->buttonRole(button) == QMessageBox::DestructiveRole) button->click();
    ASSERT_TRUE(ants_test::waitUntil([&] { return restore->isVisible() && !bulk->isEnabled(); }));
    EXPECT_EQ(slurpBytes(repo.cwd + "/x"), "old");
    restore->click();
    ASSERT_TRUE(ants_test::waitUntil([&] { return restore->isHidden() && bulk->isEnabled(); }));
    EXPECT_EQ(slurpBytes(repo.cwd + "/x"), "new");
}

TEST(ReviewBlocks, BulkLeavesChangedFileAlone) {
    ReviewRepo repo;
    ASSERT_TRUE(repo.init() && repo.write("x", "old") && repo.write("y", "old") && repo.commit());
    ASSERT_TRUE(repo.write("x", "new") && repo.write("y", "new"));
    const auto blocks = shown(repo);
    ASSERT_EQ(blocks.size(), 2);
    ASSERT_TRUE(repo.write("x", "later"));
    const auto result = undoAll(repo.cwd, blocks);
    EXPECT_TRUE(result.error.contains("x")) << "Changed file was not named";
    EXPECT_EQ(result.copies.size(), 1);
    EXPECT_EQ(slurpBytes(repo.cwd + "/x"), "later");
    EXPECT_EQ(slurpBytes(repo.cwd + "/y"), "old");
}

TEST(ReviewBlocks, KeptUsesWorkingLinesAndDeletionGaps) {
    const QByteArray header = "diff --git a/x b/x\nindex abc..def 100644\n--- a/x\n+++ b/x\n";
    const auto diff = header + "@@ -1,3 +8,2 @@\n a\n-b\n c\n";
    auto blocks = split(diff, header + "@@ -1 +1 @@\n-before\n+after\n");
    ASSERT_EQ(blocks.size(), 1);
    EXPECT_TRUE(blocks.first().kept);
    blocks = split(diff, header + "@@ -9 +8,0 @@\n-b\n");
    ASSERT_EQ(blocks.size(), 1);
    EXPECT_FALSE(blocks.first().kept);
    blocks = split(header + "@@ -1 +0,0 @@\n-a\n", header + "@@ -1 +0,0 @@\n-a\n");
    ASSERT_EQ(blocks.size(), 1);
    EXPECT_FALSE(blocks.first().kept);
}

TEST(ReviewBlocks, CopiesArePrivateAndOnlyOldPairsExpire) {
    ReviewRepo repo;
    ASSERT_TRUE(repo.init() && repo.write("x", "old") && repo.commit() && repo.write("x", "new"));
    const auto blocks = shown(repo);
    ASSERT_EQ(blocks.size(), 1);
    const QDir folder(copyFolder(repo.cwd));
    ASSERT_TRUE(QDir().mkpath(folder.path()));
    for (int i = 0; i < 200; ++i) {
        const auto name = folder.filePath(QStringLiteral("20010101-000000-%1-x").arg(i, 3, 10, QLatin1Char('0')));
        ASSERT_TRUE(ants_test::writeFile(name, "copy") && ants_test::writeFile(name + ".patch", "patch"));
    }
    const auto other = folder.filePath("20000101-000000-000-unrelated");
    ASSERT_TRUE(ants_test::writeFile(other, "mine"));
    const auto result = change(repo.cwd, blocks.first(), Action::Undo);
    ASSERT_EQ(result.copies.size(), 1);
    const auto file = result.copies.first().file;
    EXPECT_EQ(folder.entryList({"*.patch"}, QDir::Files).size(), 200);
    EXPECT_FALSE(folder.exists("20010101-000000-000-x"));
    EXPECT_EQ(slurpBytes(other), "mine");
    struct stat info{};
    ASSERT_EQ(::stat(QFile::encodeName(folder.path()).constData(), &info), 0);
    EXPECT_EQ(info.st_mode & 0777, 0700);
    for (const auto &name : {file, file + ".patch"}) {
        ASSERT_EQ(::stat(QFile::encodeName(name).constData(), &info), 0);
        EXPECT_EQ(info.st_mode & 0777, 0600);
    }
}

TEST(ReviewBlocks, RealConflictHasNoLinks) {
    ReviewRepo repo;
    ASSERT_TRUE(repo.init() && repo.write("x", "old\n") && repo.commit());
    ASSERT_TRUE(repo.git({"checkout", "-qb", "other"}) && repo.write("x", "theirs\n") && repo.commit());
    ASSERT_TRUE(repo.git({"checkout", "-q", "--detach", "HEAD~"}) && repo.write("x", "ours\n") && repo.commit());
    ASSERT_FALSE(repo.git({"merge", "other"}));
    ASSERT_TRUE(repo.git({"ls-files", "--unmerged"}) && !repo.output.isEmpty());
    EXPECT_TRUE(shown(repo).isEmpty()) << "Conflicted text offered actions";
}

TEST(ReviewBlocks, CutFileCannotDiscardHiddenBlock) {
    ReviewRepo repo;
    ASSERT_TRUE(repo.init() && repo.write("x", three("a", "b", "c")) && repo.commit());
    ASSERT_TRUE(repo.write("x", three("A", "B", "C")));
    ASSERT_TRUE(repo.git(diffArgs() + QStringList{"--stat", "--patch", "HEAD"}));
    const auto cut = repo.output.left(repo.output.indexOf("+C"));
    ASSERT_TRUE(repo.git(diffArgs() + QStringList{"-U0"}));
    const auto blocks = split(cut, repo.output, true);
    ASSERT_EQ(blocks.size(), 2);
    EXPECT_TRUE(cut.split('\n').at(blocks.first().line).startsWith("@@ "));
    const auto result = undoAll(repo.cwd, blocks);
    EXPECT_TRUE(result.error.contains("x")) << "Bulk undo included a hidden block";
    EXPECT_EQ(slurpBytes(repo.cwd + "/x"), three("A", "B", "C"));
}

TEST(ReviewBlocks, NextChangeCanStillOverlap) {
    const QByteArray header = "diff --git a/x b/x\nindex abc..def 100644\n--- a/x\n+++ b/x\n";
    const auto blocks = split(header + "@@ -5,3 +5,3 @@\n a\n-b\n+B\n c\n",
                              header + "@@ -4 +4 @@\n-d\n+D\n@@ -6 +6 @@\n-b\n+B\n");
    ASSERT_EQ(blocks.size(), 1);
    EXPECT_FALSE(blocks.first().kept) << "An earlier change hid an overlapping one";
}

TEST(ReviewBlocks, StagedLinkReplacementHasNoActions) {
    ReviewRepo repo;
    ASSERT_TRUE(repo.init() && repo.write("x", "old\n") && repo.commit());
    ASSERT_TRUE(QFile::remove(repo.cwd + "/x") && QFile::link("other", repo.cwd + "/x"));
    ASSERT_TRUE(repo.git({"add", "x"}));
    EXPECT_TRUE(shown(repo).isEmpty()) << "A link replacement offered Undo on half the change";
}

TEST(ReviewBlocks, StagedAndUnstagedDeletion) {
    ReviewRepo repo;
    ASSERT_TRUE(repo.init() && repo.write("x", "old\n") && repo.commit());
    ASSERT_TRUE(QFile::remove(repo.cwd + "/x"));
    for (bool staged : {false, true}) {
        if (staged) { ASSERT_TRUE(repo.git({"add", "-u"})); }
        const auto blocks = shown(repo);
        ASSERT_EQ(blocks.size(), 1);
        EXPECT_EQ(blocks.first().kept, staged);
        const auto result = change(repo.cwd, blocks.first(), Action::Undo);
        ASSERT_TRUE(result.error.isEmpty()) << result.error.toStdString();
        EXPECT_EQ(slurpBytes(repo.cwd + "/x"), "old\n");
        EXPECT_TRUE(putBack(repo.cwd, result.copies).isEmpty());
        EXPECT_FALSE(QFile::exists(repo.cwd + "/x"));
    }
}

TEST(ReviewBlocks, CompleteBlockBeforeBothCaps) {
    ReviewRepo repo;
    ASSERT_TRUE(repo.init() && repo.write("x", three("a", "b", "c")) && repo.commit());
    const QByteArray large(1024 * 1024, 'x');
    ASSERT_TRUE(repo.write("x", three("A", "b", large)));
    ASSERT_TRUE(repo.git(diffArgs() + QStringList{"--stat", "--patch", "HEAD"}));
    const auto head = repo.output.left(1024 * 1024);
    ASSERT_TRUE(repo.git(diffArgs() + QStringList{"-U0"}));
    const auto blocks = split(head, repo.output.left(1024 * 1024), true, true);
    ASSERT_EQ(blocks.size(), 1);
    EXPECT_FALSE(blocks.first().kept);
    ASSERT_TRUE(change(repo.cwd, blocks.first(), Action::Undo).error.isEmpty());
    EXPECT_EQ(slurpBytes(repo.cwd + "/x"), three("a", "b", large));
}

TEST(ReviewBlocks, RepeatedContextCannotHidePartialStage) {
    ReviewRepo repo;
    const QByteArray part = "1\n2\n3\n4\nold\nmore\n5\n6\n7\n8\n";
    ASSERT_TRUE(repo.init() && repo.write("x", part + part) && repo.commit());
    const auto staged = QByteArray(part).replace("old", "new") + part;
    const auto current = QByteArray(part).replace("old\nmore", "new\nless") + part;
    ASSERT_TRUE(repo.write("x", staged) && repo.git({"add", "x"}) && repo.write("x", current));
    const auto blocks = shown(repo);
    ASSERT_EQ(blocks.size(), 1);
    EXPECT_TRUE(change(repo.cwd, blocks.first(), Action::Undo).error.contains("Part of this block"))
        << "Git could apply at a different copy of the same lines";
    EXPECT_EQ(slurpBytes(repo.cwd + "/x"), current);
    ASSERT_TRUE(repo.git({"show", ":x"}));
    EXPECT_EQ(repo.output, staged);
}
