// ANTS-7900 — the project file map. Contract: spec.md beside this file.

#include "../../_support/app_sheet.h"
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

bool writeFile(const QString &path, const QByteArray &data) {
    QDir().mkpath(QFileInfo(path).path());
    QFile f(path);
    return f.open(QIODevice::WriteOnly) && f.write(data) == data.size();
}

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
    return {QString::fromUtf8(path), bytes, lines};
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
