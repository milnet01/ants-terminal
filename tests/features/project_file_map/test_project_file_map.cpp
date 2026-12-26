// ANTS-7900 — the project file map. Contract: spec.md beside this file.

#include "../../_support/app_sheet.h"
#include "../../_support/testfiles.h"
#include "filemap.h"
#include "filemapdialog.h"

#include <QAbstractItemModelTester>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QHeaderView>
#include <QImage>
#include <QLabel>
#include <QLocale>
#include <QProcess>
#include <QScopeGuard>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTreeView>

#include <gtest/gtest.h>

#include <atomic>
#include <map>
#include <string>
#include <sys/stat.h>
#include <utility>

namespace {

using ants_test::writeFile;

bool git(const QString &dir, const QStringList &args) {
    QProcess p;
    p.setWorkingDirectory(dir);
    p.start(QStringLiteral("git"), args);
    return p.waitForFinished(30000) && p.exitCode() == 0;
}

// path -> {bytes, lines}
using Numbers = std::map<std::string, std::pair<qint64, qint64>>;

Numbers numbers(const FileMap::Listing &listing) {
    Numbers out;
    for (const FileMap::Entry &e : listing.files)
        out[e.path.toStdString()] = {e.bytes, e.lines};
    return out;
}

FileMap::Entry entry(const char *path, qint64 bytes, qint64 lines) {
    return {QString::fromUtf8(path), bytes, lines, {}};
}

// A folder's children, in order: "src/ a.txt b.txt".
std::string children(const FileMap::Node &node) {
    std::string out;
    for (const auto &child : node.children)
        out += (out.empty() ? "" : " ") + child->name.toStdString() + (child->folder ? "/" : "");
    return out;
}

struct Repo {
    QTemporaryDir tmp;
    QString dir = QFileInfo(tmp.path()).canonicalFilePath();
    bool ok = git(dir, {"init", "-q"});
    QString at(const char *name) const { return dir + QLatin1Char('/') + QString::fromUtf8(name); }
};

bool haveGit() {
    return !QStandardPaths::findExecutable(QStringLiteral("git")).isEmpty();
}

}  // namespace

TEST(ProjectFileMap, Inv1And2ListingAndNumbers) {
    if (!haveGit()) GTEST_SKIP() << "git not in PATH";
    Repo repo;
    ASSERT_TRUE(repo.ok);
    ASSERT_TRUE(writeFile(repo.at(".gitignore"), "ignored/\n"));
    ASSERT_TRUE(writeFile(repo.at("ignored/x.txt"), "x\n"));
    ASSERT_TRUE(writeFile(repo.at("src/two lines.c"), "one\ntwo"));
    ASSERT_TRUE(writeFile(repo.at("src/\xC3\xA9t\xC3\xA9.txt"), "one\n"));
    ASSERT_TRUE(writeFile(repo.at("pic.bin"), QByteArray("ab\0\ncd", 6)));
    ASSERT_TRUE(writeFile(repo.at("empty"), ""));
    ASSERT_TRUE(writeFile(repo.at("gone.txt"), "x\n"));
    ASSERT_TRUE(QFile::link(QStringLiteral("pic.bin"), repo.at("link")));
    ASSERT_TRUE(git(repo.dir, {"add", "-A"}));
    ASSERT_TRUE(QFile::remove(repo.at("gone.txt")));
    ASSERT_TRUE(writeFile(repo.at("new.txt"), "1\n2\n3\n"));
    // Tracked as a file, now a FIFO that nobody writes to.
    ASSERT_TRUE(writeFile(repo.at("pipe"), "x\n"));
    ASSERT_TRUE(git(repo.dir, {"add", "pipe"}));
    ASSERT_TRUE(QFile::remove(repo.at("pipe")));
    ASSERT_EQ(::mkfifo(QFile::encodeName(repo.at("pipe")).constData(), 0600), 0);

    const std::atomic_bool stop{false};
    const FileMap::Listing listing = FileMap::read(repo.dir, stop);
    EXPECT_EQ(listing.error.toStdString(), "");
    EXPECT_EQ(listing.notice.toStdString(), "");
    const Numbers want{
        {".gitignore", {9, 1}},      {"src/two lines.c", {7, 2}},
        {"src/\xC3\xA9t\xC3\xA9.txt", {4, 1}}, {"pic.bin", {6, -1}},
        {"empty", {0, 0}},           {"link", {-1, -1}},
        {"new.txt", {6, 3}},         {"pipe", {-1, -1}},
    };
    EXPECT_EQ(numbers(listing), want);
}

TEST(ProjectFileMap, Inv1AConflictedFileIsListedOnce) {
    if (!haveGit()) GTEST_SKIP() << "git not in PATH";
    Repo repo;
    ASSERT_TRUE(repo.ok);
    const auto commit = [&](const char *text) {
        return writeFile(repo.at("a.txt"), text) && git(repo.dir, {"add", "a.txt"})
            && git(repo.dir, {"-c", "user.name=T", "-c", "user.email=t@example.com",
                              "commit", "-q", "-m", "c"});
    };
    ASSERT_TRUE(commit("base\n"));
    ASSERT_TRUE(git(repo.dir, {"checkout", "-q", "-b", "side"}));
    ASSERT_TRUE(commit("side\n"));
    ASSERT_TRUE(git(repo.dir, {"checkout", "-q", "-"}));
    ASSERT_TRUE(commit("main\n"));
    ASSERT_FALSE(git(repo.dir, {"-c", "user.name=T", "-c", "user.email=t@example.com",
                                "merge", "-q", "side"})) << "the merge did not conflict";
    const std::atomic_bool stop{false};
    EXPECT_EQ(FileMap::read(repo.dir, stop).files.size(), 1);
}

TEST(ProjectFileMap, Inv8UnchangedFilesAreCountedFromGitOnce) {
    if (!haveGit()) GTEST_SKIP() << "git not in PATH";
    Repo repo;
    ASSERT_TRUE(repo.ok);
    // Enough files that more than one git process is asked.
    constexpr int kMany = 1200;
    Numbers want;
    for (int i = 0; i < kMany; ++i) {
        const std::string name = "many/" + std::to_string(i) + ".txt";
        const QByteArray text = "a line\n" + QByteArray::number(i);   // no last newline
        ASSERT_TRUE(writeFile(repo.at(name.c_str()), text));
        want[name] = {text.size(), 2};
    }
    // Longer than one read, and holding what a reply's header looks like.
    const QByteArray large = QByteArray("0123456789abcdef blob 12\n").repeated(20000);
    const std::map<std::string, std::pair<QByteArray, qint64>> files{
        {"empty", {"", 0}},          {"large.txt", {large, 20000}},
        {"pic.bin", {QByteArray("ab\0\ncd", 6), -1}},
        {"changed.txt", {"1\n", 1}}, {"lost.txt", {"only here 1\nonly here 2\n", 2}},
    };
    for (const auto &[name, file] : files) {
        ASSERT_TRUE(writeFile(repo.at(name.c_str()), file.first));
        want[name] = {file.first.size(), file.second};
    }
    ASSERT_TRUE(git(repo.dir, {"add", "-A"}));
    ASSERT_TRUE(writeFile(repo.at("changed.txt"), "1\n2\n3\n"));
    want["changed.txt"] = {6, 3};
    ASSERT_TRUE(writeFile(repo.at("new.txt"), "n\n"));
    want["new.txt"] = {2, 1};
    // lost.txt's contents are gone from git, so the file itself is read.
    QProcess p;
    p.setWorkingDirectory(repo.dir);
    p.start("git", {"hash-object", "lost.txt"});
    ASSERT_TRUE(p.waitForFinished(30000));
    const QString id = QString::fromLatin1(p.readAllStandardOutput().trimmed());
    ASSERT_TRUE(QFile::remove(repo.at(".git/objects/") + id.left(2) + '/' + id.mid(2)));

    const std::atomic_bool stop{false};
    const FileMap::Listing first = FileMap::read(repo.dir, stop);
    EXPECT_EQ(numbers(first), want);
    EXPECT_EQ(first.filesOpened, 3) << "only changed.txt, new.txt and lost.txt are read";
    const FileMap::Listing again = FileMap::read(repo.dir, stop);
    EXPECT_EQ(numbers(again), want);
    EXPECT_EQ(again.askedOfGit, 1) << "a count is remembered; only lost.txt has none";
    EXPECT_EQ(again.filesOpened, 3);
}

TEST(ProjectFileMap, Inv8ARememberedCountIsNotUsedForAFileOfAnotherSize) {
    if (!haveGit()) GTEST_SKIP() << "git not in PATH";
    Repo repo;
    ASSERT_TRUE(repo.ok);
    // As when "git lfs pull" swaps a pointer for the file: git still calls it
    // unchanged.
    ASSERT_TRUE(writeFile(repo.at("a.txt"), "pointer\n"));
    ASSERT_TRUE(git(repo.dir, {"add", "-A"}));
    ASSERT_TRUE(git(repo.dir, {"update-index", "--assume-unchanged", "a.txt"}));
    const std::atomic_bool stop{false};
    EXPECT_EQ(numbers(FileMap::read(repo.dir, stop))["a.txt"], (std::pair<qint64, qint64>{8, 1}));
    ASSERT_TRUE(writeFile(repo.at("a.txt"), "1\n2\n3\n4\n5\n"));
    EXPECT_EQ(numbers(FileMap::read(repo.dir, stop))["a.txt"], (std::pair<qint64, qint64>{10, 5}));
}

TEST(ProjectFileMap, Inv8AConvertedFileIsReadItself) {
    if (!haveGit()) GTEST_SKIP() << "git not in PATH";
    Repo repo;
    ASSERT_TRUE(repo.ok);
    // What git LFS does: git holds a short pointer, the folder the real file.
    ASSERT_TRUE(git(repo.dir, {"config", "filter.t.clean", "echo pointer"}));
    ASSERT_TRUE(writeFile(repo.at(".gitattributes"), "*.big filter=t\n"));
    ASSERT_TRUE(writeFile(repo.at("a.big"), "1\n2\n3\n4\n5\n"));
    ASSERT_TRUE(git(repo.dir, {"add", "-A"}));
    const std::atomic_bool stop{false};
    const FileMap::Listing listing = FileMap::read(repo.dir, stop);
    EXPECT_EQ(numbers(listing)["a.big"], (std::pair<qint64, qint64>{10, 5}));
    EXPECT_EQ(listing.filesOpened, 1);
}

TEST(ProjectFileMap, Inv9EachFileSaysWhatItIsFor) {
    if (!haveGit()) GTEST_SKIP() << "git not in PATH";
    Repo repo;
    ASSERT_TRUE(repo.ok);
    ASSERT_TRUE(writeFile(repo.at("src/a.h"), "// The tab bar.\n"));
    ASSERT_TRUE(writeFile(repo.at("src/a.cpp"), "// see a.h\n"));
    ASSERT_TRUE(writeFile(repo.at("run.sh"), "# Starts it.\n"));
    // The same contents under a name that reads them differently.
    ASSERT_TRUE(writeFile(repo.at("run.txt"), "# Starts it.\n"));
    ASSERT_TRUE(writeFile(repo.at("gone.c"), "// Gone.\n"));
    ASSERT_TRUE(git(repo.dir, {"add", "-A"}));
    ASSERT_TRUE(QFile::remove(repo.at("gone.c")));
    ASSERT_TRUE(writeFile(repo.at("new.py"), "\"\"\"New here.\"\"\"\n"));
    const std::map<std::string, std::string> want{{"src/a.h", "The tab bar"},
                                                  {"src/a.cpp", "The tab bar"},
                                                  {"run.sh", "Starts it"},
                                                  {"run.txt", ""},
                                                  {"new.py", "New here"}};
    const std::atomic_bool stop{false};
    // The second time from what is remembered.
    for (int i = 0; i < 2; ++i) {
        std::map<std::string, std::string> got;
        const FileMap::Listing listing = FileMap::read(repo.dir, stop);
        for (const FileMap::Entry &e : listing.files)
            got[e.path.toStdString()] = e.purpose.toStdString();
        EXPECT_EQ(got, want);
    }

    FileMapModel model;
    model.setTree(FileMap::tree({{QStringLiteral("a.h"), 5, 1, QStringLiteral("The <b> tag")}}));
    const QModelIndex cell = model.index(0, FileMapModel::Purpose);
    EXPECT_EQ(cell.data().toString().toStdString(), "The <b> tag");
    EXPECT_EQ(cell.data(Qt::ToolTipRole).toString().toStdString(), "<qt>The &lt;b&gt; tag</qt>");
}

TEST(ProjectFileMap, Inv3FolderTotals) {
    const auto root = FileMap::tree({entry("a/b/one.c", 10, 2), entry("a/two.c", 5, 1),
                                     entry("a/pic.png", 100, -1), entry("top.txt", 1, 1)});
    EXPECT_EQ(root->files, 4);
    EXPECT_EQ(root->lines, 4);
    EXPECT_EQ(root->bytes, 116);
    const FileMap::Node &a = *root->children.at(0);
    EXPECT_EQ(a.name.toStdString(), "a");
    EXPECT_EQ(a.files, 3);
    EXPECT_EQ(a.lines, 3);
    EXPECT_EQ(a.bytes, 115);
}

TEST(ProjectFileMap, Inv4FoldersFirstAndUncountedLast) {
    // file9 before file10 on a system with no language set too.
    const QLocale machine;
    QLocale::setDefault(QLocale::c());
    const auto restore = qScopeGuard([&machine] { QLocale::setDefault(machine); });
    const auto root = FileMap::tree({
        entry("small.c", 5, 1), entry("big.c", 50, 90), entry("pic.png", 900, -1),
        entry("icon.png", 9, -1), entry("z/one.c", 1, 1), entry("m/a.c", 1, 7),
        entry("file10.c", 6, 2), entry("file9.c", 7, 2)});
    using FileMap::SortBy;
    FileMap::sort(*root, SortBy::Lines, true);
    EXPECT_EQ(children(*root), "m/ z/ big.c file9.c file10.c small.c pic.png icon.png");
    FileMap::sort(*root, SortBy::Lines, false);
    EXPECT_EQ(children(*root), "z/ m/ small.c file10.c file9.c big.c icon.png pic.png");
    FileMap::sort(*root, SortBy::Bytes, true);
    EXPECT_EQ(children(*root), "m/ z/ pic.png big.c icon.png file9.c file10.c small.c");
    FileMap::sort(*root, SortBy::Name, false);
    EXPECT_EQ(children(*root), "m/ z/ big.c file9.c file10.c icon.png pic.png small.c");

    const auto lines = FileMap::tree({{QStringLiteral("a.c"), 1, 1, QStringLiteral("Zebra")},
                                      {QStringLiteral("b.c"), 1, 1, QString()},
                                      {QStringLiteral("c.c"), 1, 1, QStringLiteral("Ant")}});
    FileMap::sort(*lines, SortBy::Purpose, false);
    EXPECT_EQ(children(*lines), "c.c a.c b.c");
    FileMap::sort(*lines, SortBy::Purpose, true);
    EXPECT_EQ(children(*lines), "a.c c.c b.c");
}

TEST(ProjectFileMap, Inv5SortingKeepsAnOpenFolderOpen) {
    FileMapModel model;
    QAbstractItemModelTester tester(&model, QAbstractItemModelTester::FailureReportingMode::Fatal);
    model.setTree(FileMap::tree({entry("a/one.c", 10, 2), entry("b/two.c", 5, 9)}));
    QTreeView view;
    view.setModel(&model);
    const auto name = [&model](int row) {
        return model.index(row, FileMapModel::Name).data().toString().toStdString();
    };
    ASSERT_EQ(name(0), "b/") << "most lines first";
    view.expand(model.index(0, 0));
    model.sort(FileMapModel::Name, Qt::AscendingOrder);
    ASSERT_EQ(name(1), "b/");
    EXPECT_TRUE(view.isExpanded(model.index(1, 0)));
    EXPECT_FALSE(view.isExpanded(model.index(0, 0)));
    EXPECT_EQ(model.index(0, FileMapModel::Lines, model.index(1, 0)).data().toString().toStdString(),
              "9");
}

TEST(ProjectFileMap, Inv6TheWindowShowsAMapOrAnError) {
    if (!haveGit()) GTEST_SKIP() << "git not in PATH";
    const auto summary = [](FileMapDialog &dlg) {
        QElapsedTimer t;
        t.start();
        const auto *label = dlg.findChild<QLabel *>(QStringLiteral("fileMapSummary"));
        while (label->text().endsWith(QStringLiteral("…")) && t.elapsed() < 30000)
            QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
        return label->text();
    };
    Repo repo;
    ASSERT_TRUE(repo.ok);
    ASSERT_TRUE(writeFile(repo.at("a.txt"), "1\n2\n"));
    FileMapDialog dlg(repo.dir, QStringLiteral("Dark"));
    EXPECT_TRUE(summary(dlg).startsWith(QStringLiteral("1 file, 2 lines, ")))
        << summary(dlg).toStdString();
    EXPECT_EQ(dlg.findChild<QTreeView *>()->model()->rowCount(), 1);

    QTemporaryDir plain;
    FileMapDialog none(plain.path(), QStringLiteral("Dark"));
    EXPECT_TRUE(summary(none).startsWith(QStringLiteral("Could not list the files: ")))
        << summary(none).toStdString();
}

TEST(ProjectFileMap, Inv7TheListIsPaintedInTheTheme) {
    ants_test::AppSheet sheet;
    QTemporaryDir plain;
    FileMapDialog dlg(plain.path(), QStringLiteral("Dark"));
    dlg.show();
    QCoreApplication::processEvents();
    const QWidget *list = dlg.findChild<QTreeView *>()->viewport();
    const QImage img = dlg.grab().toImage();
    const QPoint inside = list->mapTo(&dlg, QPoint(list->width() / 2, list->height() - 3));
    EXPECT_EQ(img.pixelColor(inside * img.devicePixelRatio()).name(),
              Themes::byName(QStringLiteral("Dark")).bgPrimary.name());
}
