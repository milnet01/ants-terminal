#include "diffcomments.h"
#include "diffrisks.h"
#include "diffviewer.h"
#include "gitsafety.h"
#include "specscan.h"

#include "../../_support/testfiles.h"
#include "../../_support/window_sandbox.h"

#include <gtest/gtest.h>

#include <QAction>
#include <QApplication>
#include <QContextMenuEvent>
#include <QDialog>
#include <QLabel>
#include <QMenu>
#include <QProcess>
#include <QPushButton>
#include <QScrollBar>
#include <QTextBlock>
#include <QTextBrowser>

#include <memory>

namespace {

using namespace diffrisks;

QStringList review(const QString &status, const QByteArray &patch = {}, bool cut = false,
                   const QStringList &tests = {}, const QStringList &sources = {},
                   const QHash<QString, QStringList> &guards = {}) {
    QStringList lines;
    for (const auto &mark : marks(changedFiles(status, patch), tests, sources, guards, cut))
        lines << mark.path + "|" + mark.text;
    return lines;
}

QByteArray patchFor(const QByteArray &path, const QByteArray &changes) {
    return "diff --git a/" + path + " b/" + path + "\n--- a/" + path + "\n+++ b/" + path
        + "\n@@ -1," + QByteArray::number(changes.count('-')) + " +1,"
        + QByteArray::number(changes.count('+')) + " @@\n" + changes;
}

TEST(ReviewRisks, DeletedAndRemovedTests) {
    const auto patch = patchFor("qa/check.cpp", "- TEST(a,b)\n-TEST_F(c,d)\n-TEST_P(c,e)\n+TEST(a,y)\n"
        "-// TEST(ignore)\n- def test_one():\n-  test('two')\n-it('three')\n-#[test]\n")
        + patchFor("test_old.py", "-def test_old():\n")
        + patchFor("case.spec.js", "-it('old')\n+test('new')\n");
    const auto lines = review(" M qa/check.cpp\nD  test_old.py\n M case.spec.js", patch, false, {"qa"});
    EXPECT_EQ(lines, (QStringList{"test_old.py|test deleted", "qa/check.cpp|6 tests removed"}))
        << lines.join(", ").toStdString();
}

TEST(ReviewRisks, StatusAndRoots) {
    const QString status = "## main\n M src/code.rs\n M src/other.cpp\n?? tests/data.json";
    EXPECT_EQ(review(status), QStringList{"|code changed, no test changed"});
    for (const auto &test : {"test/case.cpp", "tests/example.py", "test_app.py", "foo_test.go",
                             "ui.test.ts", "ui.spec.js", "qa/check.rs"}) {
        const QStringList roots = QString(test).startsWith("qa/") ? QStringList{"qa"} : QStringList{};
        EXPECT_TRUE(review(status + "\n?? " + test, {}, true, roots).isEmpty()) << test;
    }
    EXPECT_EQ(review(status + "\n M tests/plain.cpp", {}, false, {"qa"}, {"src"}),
              QStringList{"|code changed, no test changed"});
    EXPECT_TRUE(review(status + "\n?? tests/", {}, true).isEmpty())
        << "Short status can collapse a new test directory to one row";
    EXPECT_TRUE(review(" D tests/a.png\n D test_x.yaml\n M docs/a.md\n M Cargo.lock").isEmpty())
        << "Documents and data are neither code nor tests";
    EXPECT_TRUE(review(" M docs/a.md\n M tests/a.png\n M test_x.yaml\n M Cargo.lock\n M extra/a.py",
                       {}, false, {}, {"src"}).isEmpty()) << "No changes to source or tests";
}

TEST(ReviewRisks, RenamedAndGuarded) {
    const auto lines = review("R  \"tests/old name.py\" -> \"qa/café file.py\"\n M src/app.py",
        patchFor("qa/café file.py", "-def test_one():\n"), false, {}, {},
        {{"tests/old name.py", {"A", "B"}}, {"qa/café file.py", {"B", "C", "D"}}});
    EXPECT_EQ(lines, QStringList{"qa/café file.py|1 test removed, covered by B, C and 2 more"})
        << lines.join(", ").toStdString();
    const QStringList five{"A", "B", "C", "D", "E"};
    EXPECT_EQ(review(" M a.md", {}, false, {}, {}, {{"a.md", five}}).size(), 1);
    EXPECT_TRUE(review(" M a.md", {}, false, {}, {}, {{"a.md", five + QStringList{"F"}}}).isEmpty());
}

TEST(ReviewRisks, NetLossAndCut) {
    const auto removed = QByteArray("-line\n").repeated(101);
    const auto patch = patchFor("a.cpp", removed + "+one\n+two\n")
        + patchFor("b.cpp", removed + "+one\n") + patchFor("gone.md", removed)
        + patchFor("tests/end.py", removed + "-def test_last():\n");
    const QString status = " M a.cpp\n M b.cpp\n D gone.md\n M tests/end.py\n D tests/later.py";
    const QStringList complete{"tests/later.py|test deleted", "b.cpp|100 lines removed", "gone.md|101 lines removed"};
    EXPECT_EQ(review(status, patch, true), complete);
    EXPECT_EQ(review(status, patch), (QStringList{"tests/later.py|test deleted",
        "tests/end.py|1 test removed, 102 lines removed", "b.cpp|100 lines removed", "gone.md|101 lines removed"}));
    EXPECT_EQ(review(" M a.cpp", {}, true), QStringList{"|code changed, no test changed"});
}

TEST(ReviewRisks, OnlyReadChangedDocuments) {
    QTemporaryDir root;
    ASSERT_TRUE(root.isValid());
    using ants_test::writeFile;
    const auto phase = root.filePath("docs/phases/phase_1.md");
    ASSERT_TRUE(writeFile(phase, "src/x.cpp"));
    ASSERT_TRUE(writeFile(root.filePath("docs/decisions/readme.md"), "src/x.cpp"));
    ASSERT_TRUE(writeFile(root.filePath("docs/decisions/choice.md"), "src/x.cpp"));
    ASSERT_TRUE(writeFile(root.filePath("rules/a.md"), "x.cpp"));
    SpecScan::Cache cache;
    auto matches = [&](const QString &path) {
        QStringList found;
        SpecScan::scan(root.path(), "rules", {path},
            [&](const QString &, const QString &name, const QString &body, const QStringList &hits) {
                EXPECT_EQ(hits, QStringList{path});
                found << SpecScan::id(name) + (body.isEmpty() ? " cached" : " read");
            }, &cache);
        return found;
    };
    EXPECT_EQ(matches("src/x.cpp"), (QStringList{"phase_1 read", "choice read"}));
    EXPECT_EQ(matches("src/x.cpp"), (QStringList{"phase_1 cached", "choice cached"}));
    ASSERT_TRUE(writeFile(phase, "src/other.cpp"));
    EXPECT_EQ(matches("src/x.cpp"), QStringList{"choice cached"});
    EXPECT_EQ(matches("src/other.cpp"), QStringList{"phase_1 read"});
}

}  // namespace

TEST(ReviewRisks, LinkedNotesAndActions) {
    ants_test::WindowSandbox box;
    ASSERT_TRUE(box.init());
    box.guard.setTestMode(false);
    for (const auto &name : GitSafety::repositoryEnvVars()) box.guard.unsetEnv(name.toUtf8());
    box.guard.setEnv("GIT_CONFIG_NOSYSTEM", "1");
    box.guard.setEnv("GIT_CONFIG_GLOBAL", "/dev/null");
    const auto root = box.tmp.filePath("repo");
    QByteArray output;
    auto git = [&](const QStringList &args) {
        QProcess p;
        p.setWorkingDirectory(root);
        p.start("git", QStringList{"-c", "user.name=t", "-c", "user.email=t@example.com"} + args);
        if (!p.waitForFinished(10000)) return false;
        output = p.readAllStandardOutput();
        return p.exitStatus() == QProcess::NormalExit && p.exitCode() == 0;
    };
    using ants_test::writeFile;
    const QString path = root + "/src/main.py";
    const QByteArray before = "one\nold\nthree\n";
    const QByteArray after = "one\nnew\nthree\n";
    ASSERT_TRUE(writeFile(path, before) && git({"init", "-q"}));
    ASSERT_TRUE(writeFile(root + "/.ants/project.json", R"({"specs_dir":"rules"})"));
    ASSERT_TRUE(writeFile(root + "/.gitignore", "rules/\n"));
    ASSERT_TRUE(writeFile(root + "/rules/short.md", "main.py"));
    ASSERT_TRUE(writeFile(root + "/rules/AB-12-a&b.md", "src/main.py"));
    for (int i = 0; i < 12; ++i)
        ASSERT_TRUE(writeFile(root + QString("/tests/%1.py").arg(i), "test\n")) << i;
    ASSERT_TRUE(git({"add", "."}) && git({"commit", "-qm", "base"}));
    ASSERT_TRUE(git({"rm", "-qr", "tests"}) && writeFile(path, after));

    std::unique_ptr<QDialog> dialog(diffviewer::show(nullptr, root, {}, {},
        [](const auto &) { return QString(); }));
    auto *viewer = dialog->findChild<QTextBrowser *>();
    ASSERT_TRUE(viewer && ants_test::waitUntil([&] { return viewer->toPlainText().contains("+new"); }));
    const auto text = viewer->toPlainText();
    const int start = text.indexOf("Worth a closer look");
    ASSERT_GE(start, 0) << text.toStdString();
    const int end = text.indexOf("━━ Status");
    ASSERT_GT(end, start);
    const auto summary = text.mid(start, end - start);
    EXPECT_EQ(summary.count("test deleted"), 12) << summary.toStdString();
    EXPECT_TRUE(summary.contains("… 1 more")) << summary.toStdString();
    const auto link = viewer->document()->find("tests/0.py");
    EXPECT_TRUE(link.block().text().contains("test deleted")) << "Expected the summary link";
    ASSERT_TRUE(link.charFormat().anchorHref().startsWith("#f-"));
    viewer->anchorClicked(QUrl(link.charFormat().anchorHref()));
    EXPECT_GT(viewer->verticalScrollBar()->value(), 0);
    const auto target = viewer->document()->find("diff --git a/tests/0.py b/tests/0.py");
    ASSERT_FALSE(target.isNull());
    EXPECT_TRUE(viewer->viewport()->rect().intersects(viewer->cursorRect(target)));
    const auto lines = text.split('\n');
    const int header = lines.indexOf("diff --git a/src/main.py b/src/main.py");
    ASSERT_GE(header, 0);
    EXPECT_EQ(lines.value(header + 1), "covered by AB-12");
    EXPECT_FALSE(diffcomments::lineAt(lines, header + 1).has_value());
    const auto line = diffcomments::lineAt(lines, lines.indexOf("+new"));
    ASSERT_TRUE(line && line->path == "src/main.py" && line->number == 2 && line->code == "new")
        << text.toStdString();

    viewer->setTextCursor(viewer->document()->find("+new"));
    QContextMenuEvent event(QContextMenuEvent::Keyboard, {}, {});
    QApplication::sendEvent(viewer, &event);
    auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
    ASSERT_TRUE(menu && !menu->actions().isEmpty());
    ASSERT_EQ(menu->actions().first()->text(), "Comment on This Line…");
    menu->actions().first()->trigger();
    menu->close();
    auto *location = dialog->findChild<QLabel *>("reviewCommentLocation");
    ASSERT_TRUE(location && location->text() == "src/main.py:2");

    auto *refresh = dialog->findChild<QPushButton *>("reviewRefreshBtn");
    ASSERT_TRUE(refresh && writeFile(root + "/rules/short.md", "src/main.py"));
    refresh->click();
    ASSERT_TRUE(ants_test::waitUntil([&] { return viewer->toPlainText().contains("covered by AB-12, short"); }));
    const auto keep = viewer->document()->find("Keep");
    ASSERT_TRUE(keep.block().text().startsWith("@@ -1,3 +1,3 @@"));
    viewer->anchorClicked(QUrl(keep.charFormat().anchorHref()));
    // The deleted tests are staged, so they show as kept from the start.
    ASSERT_TRUE(ants_test::waitUntil([&] { return viewer->toPlainText().contains("@@ -1,3 +1,3 @@   ✓ Kept"); }));
    ASSERT_TRUE(git({"show", ":src/main.py"}));
    EXPECT_EQ(output, after);
    const auto undo = viewer->document()->find("Undo");
    ASSERT_TRUE(undo.block().text().startsWith("@@ -1,3 +1,3 @@"));
    viewer->anchorClicked(QUrl(undo.charFormat().anchorHref()));
    auto *restore = dialog->findChild<QPushButton *>("reviewPutBack");
    ASSERT_TRUE(restore && ants_test::waitUntil([&] { return restore->isVisible(); }));
    EXPECT_EQ(ants_test::slurpBytes(path), before);
}
