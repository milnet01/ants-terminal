// ANTS-3509 — DirTreeWatcher (raw-inotify directory-tree change watcher).
// Behavioral tests (real temp dir + inotify + a pumped QCoreApplication event
// loop) plus the pure directoriesContaining() helper.

#include "treewatcher.h"

#include <gtest/gtest.h>

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>

namespace {

// Write `content` to `path`, truncating. Returns true on success.
bool writeFile(const QString &path, const QByteArray &content) {
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    f.write(content);
    f.close();
    return true;
}

// Pump the event loop until `pred()` is true or `budgetMs` elapses. Returns
// the final pred() value. Needed because inotify delivery + the 300 ms
// debounce are asynchronous.
template <typename Pred>
bool pumpUntil(Pred pred, int budgetMs) {
    QElapsedTimer t;
    t.start();
    while (!pred() && t.elapsed() < budgetMs) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
    }
    return pred();
}

// A second watcher on a folder of its own. Its report, for a write made after
// the one under test, shows that the first watcher's debounce has had its turn.
struct Sentinel {
    DirTreeWatcher watcher;
    QString dir;
    int seen = 0;
    int writes = 0;

    explicit Sentinel(const QString &path) : dir(path) {
        QDir().mkpath(dir);
        QObject::connect(&watcher, &DirTreeWatcher::changed, [this] { ++seen; });
        watcher.addDirs({dir});
    }
    bool flush() {
        seen = 0;
        if (!writeFile(dir + QStringLiteral("/s%1").arg(++writes), "x\n"))
            return false;
        return pumpUntil([this] { return seen > 0; }, 3000);
    }
};

}  // namespace

// INV-1 — a content edit of an existing file in a watched dir fires changed().
// This is the case QFileSystemWatcher dropped (the whole reason for ANTS-3509).
TEST(DirTreeWatcher, ContentEditFires) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString file = tmp.path() + "/existing.txt";
    ASSERT_TRUE(writeFile(file, "v1\n"));

    DirTreeWatcher w;
    ASSERT_TRUE(w.ok());
    int fired = 0;
    QObject::connect(&w, &DirTreeWatcher::changed, [&fired] { ++fired; });
    ASSERT_EQ(w.addDirs({tmp.path()}), 1);

    ASSERT_TRUE(writeFile(file, "v2 edited — different length\n"));
    EXPECT_TRUE(pumpUntil([&fired] { return fired > 0; }, 3000))
        << "content edit of a watched dir's child did not fire changed()";
}

// INV-2 — creating a new file in a watched dir fires changed().
TEST(DirTreeWatcher, NewFileFires) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    DirTreeWatcher w;
    ASSERT_TRUE(w.ok());
    int fired = 0;
    QObject::connect(&w, &DirTreeWatcher::changed, [&fired] { ++fired; });
    ASSERT_EQ(w.addDirs({tmp.path()}), 1);

    ASSERT_TRUE(writeFile(tmp.path() + "/brand_new.txt", "hi\n"));
    EXPECT_TRUE(pumpUntil([&fired] { return fired > 0; }, 3000))
        << "new file in a watched dir did not fire changed()";
}

// INV-7 — a content edit fires changed() but cannot have widened the
// directory set, so the caller need not re-run git ls-files (ANTS-5109).
TEST(DirTreeWatcher, ContentEditDoesNotGrowTree) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString file = tmp.path() + "/existing.txt";
    ASSERT_TRUE(writeFile(file, "v1\n"));

    DirTreeWatcher w;
    ASSERT_TRUE(w.ok());
    int fired = 0;
    QObject::connect(&w, &DirTreeWatcher::changed, [&fired] { ++fired; });
    ASSERT_EQ(w.addDirs({tmp.path()}), 1);

    ASSERT_TRUE(writeFile(file, "v2 edited\n"));
    ASSERT_TRUE(pumpUntil([&fired] { return fired > 0; }, 3000));
    EXPECT_FALSE(w.takeTreeMayHaveGrown())
        << "a plain file edit flagged the tree as possibly grown";
}

// INV-7 — a new directory flags growth once; taking the flag clears it.
TEST(DirTreeWatcher, NewDirGrowsTreeOnce) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    DirTreeWatcher w;
    ASSERT_TRUE(w.ok());
    int fired = 0;
    QObject::connect(&w, &DirTreeWatcher::changed, [&fired] { ++fired; });
    ASSERT_EQ(w.addDirs({tmp.path()}), 1);

    ASSERT_TRUE(QDir(tmp.path()).mkdir("sub"));
    ASSERT_TRUE(pumpUntil([&fired] { return fired > 0; }, 3000));
    EXPECT_TRUE(w.takeTreeMayHaveGrown()) << "a new directory was not flagged";
    EXPECT_FALSE(w.takeTreeMayHaveGrown()) << "taking the flag did not clear it";
}

// INV-7 — a change to a rescan name flags growth although it is a file.
TEST(DirTreeWatcher, RescanNameGrowsTree) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    DirTreeWatcher w;
    ASSERT_TRUE(w.ok());
    w.setRescanNames({QStringLiteral(".gitignore")});
    int fired = 0;
    QObject::connect(&w, &DirTreeWatcher::changed, [&fired] { ++fired; });
    ASSERT_EQ(w.addDirs({tmp.path()}), 1);

    ASSERT_TRUE(writeFile(tmp.path() + "/.gitignore", "build/\n"));
    ASSERT_TRUE(pumpUntil([&fired] { return fired > 0; }, 3000));
    EXPECT_TRUE(w.takeTreeMayHaveGrown()) << "a .gitignore change was not flagged";
}

// INV-4 — addDirs is idempotent (re-adding does not grow the watch count) and
// a non-existent path is skipped, not fatal.
TEST(DirTreeWatcher, AddDirsIdempotentAndSafe) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    DirTreeWatcher w;
    ASSERT_TRUE(w.ok());
    EXPECT_EQ(w.addDirs({tmp.path()}), 1);
    EXPECT_EQ(w.addDirs({tmp.path()}), 1);   // re-add: no growth
    EXPECT_EQ(w.addDirs({tmp.path() + "/does/not/exist"}), 1);  // skipped
    EXPECT_EQ(w.watchCount(), 1);
}

// INV-5 — directoriesContaining() maps ls-files -z output to the sorted,
// de-duplicated set of absolute directories holding those files.
TEST(DirTreeWatcher, DirectoriesContainingPure) {
    // Two files share src/, one is at the root, one is nested deeper.
    QByteArray z;
    z += "README.md";          z += '\0';
    z += "src/a.cpp";          z += '\0';
    z += "src/b.cpp";          z += '\0';
    z += "src/ui/w.cpp";       z += '\0';
    const QStringList dirs =
        DirTreeWatcher::directoriesContaining("/repo", z);

    // Root + src + src/ui, each once, sorted, absolute.
    ASSERT_EQ(dirs.size(), 3);
    EXPECT_EQ(dirs.at(0), QStringLiteral("/repo"));
    EXPECT_EQ(dirs.at(1), QStringLiteral("/repo/src"));
    EXPECT_EQ(dirs.at(2), QStringLiteral("/repo/src/ui"));
}

// INV-5 (edge) — empty input yields an empty list, not a crash.
TEST(DirTreeWatcher, DirectoriesContainingEmpty) {
    EXPECT_TRUE(DirTreeWatcher::directoriesContaining("/repo", QByteArray()).isEmpty());
    EXPECT_TRUE(DirTreeWatcher::directoriesContaining("/repo", QByteArray("\0", 1)).isEmpty());
}

// INV-5 (ANTS-6650) — a folder that holds only folders is in the set too, up
// to the root, so a folder made inside it is noticed.
TEST(DirTreeWatcher, DirectoriesContainingKeepsAncestors) {
    QByteArray z;
    z += "src/ui/w.cpp";       z += '\0';
    const QStringList dirs =
        DirTreeWatcher::directoriesContaining("/repo", z);
    EXPECT_EQ(dirs, (QStringList{QStringLiteral("/repo"), QStringLiteral("/repo/src"),
                                 QStringLiteral("/repo/src/ui")}));
    EXPECT_EQ(DirTreeWatcher::directoriesContaining(QString(), z),
              (QStringList{QStringLiteral("."), QStringLiteral("src"),
                           QStringLiteral("src/ui")}));
}

// INV-8 (ANTS-6650) — a watched folder moved out of the tree stops
// reporting: its kernel watch is released, not left to fire changed() for
// edits made wherever it went.
TEST(DirTreeWatcher, MovedOutFolderStopsReporting) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString inside = tmp.path() + "/tree/a";
    const QString away = tmp.path() + "/away";
    ASSERT_TRUE(QDir().mkpath(inside));
    DirTreeWatcher w;
    ASSERT_TRUE(w.ok());
    int fired = 0;
    QObject::connect(&w, &DirTreeWatcher::changed, [&fired] { ++fired; });
    ASSERT_EQ(w.addDirs({inside}), 1);

    ASSERT_TRUE(QDir().rename(inside, away));
    ASSERT_TRUE(pumpUntil([&fired] { return fired > 0; }, 3000));
    EXPECT_TRUE(pumpUntil([&w] { return w.watchCount() == 0; }, 3000));
    EXPECT_TRUE(w.takeTreeMayHaveGrown()) << "a lost folder was not flagged";
    Sentinel sentinel(tmp.path() + "/sentinel");
    ASSERT_TRUE(sentinel.flush()) << "the sentinel folder never reported";
    fired = 0;

    ASSERT_TRUE(writeFile(away + "/after.txt", "x\n"));
    ASSERT_TRUE(sentinel.flush()) << "the sentinel folder never reported";
    EXPECT_EQ(fired, 0) << "a folder moved out of the tree still fired changed()";
}

// INV-3 — a burst of writes is reported once.
TEST(DirTreeWatcher, BurstCoalesces) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    DirTreeWatcher w;
    ASSERT_TRUE(w.ok());
    int fired = 0;
    QObject::connect(&w, &DirTreeWatcher::changed, [&fired] { ++fired; });
    ASSERT_EQ(w.addDirs({tmp.path()}), 1);

    for (int i = 0; i < 20; ++i)
        ASSERT_TRUE(writeFile(tmp.path() + QStringLiteral("/f%1").arg(i), "x\n"));
    ASSERT_TRUE(pumpUntil([&fired] { return fired > 0; }, 3000));
    QTemporaryDir other;
    ASSERT_TRUE(other.isValid());
    Sentinel sentinel(other.path());
    ASSERT_TRUE(sentinel.flush()) << "the sentinel folder never reported";
    EXPECT_EQ(fired, 1) << "a burst was not coalesced";
}

// INV-3 (ANTS-8084) — a folder that never goes quiet still reports.
TEST(DirTreeWatcher, SteadyWritesStillReport) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    DirTreeWatcher w;
    ASSERT_TRUE(w.ok());
    int fired = 0;
    QObject::connect(&w, &DirTreeWatcher::changed, [&fired] { ++fired; });
    ASSERT_EQ(w.addDirs({tmp.path()}), 1);
    // A write in every turn of the loop, far closer together than the debounce.
    QElapsedTimer t;
    t.start();
    while (fired == 0 && t.elapsed() < 10000) {
        ASSERT_TRUE(writeFile(tmp.path() + QStringLiteral("/f"), "x\n"));
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    }
    EXPECT_GT(fired, 0) << "steady writes held the report back";
}

// INV-8 (ANTS-6650) — after a parent is renamed, re-seeding the new names
// forgets the old ones, so a folder made again under an old name is watched.
TEST(DirTreeWatcher, RenamedParentDoesNotBlockTheOldName) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString a = tmp.path() + "/a";
    const QString c = tmp.path() + "/c";
    ASSERT_TRUE(QDir().mkpath(a + "/b"));
    DirTreeWatcher w;
    ASSERT_TRUE(w.ok());
    int fired = 0;
    QObject::connect(&w, &DirTreeWatcher::changed, [&fired] { ++fired; });
    ASSERT_EQ(w.addDirs({a, a + "/b"}), 2);

    ASSERT_TRUE(QDir().rename(a, c));
    ASSERT_TRUE(pumpUntil([&fired] { return fired > 0; }, 3000));
    pumpUntil([] { return false; }, 800);
    w.addDirs({c, c + "/b"});

    ASSERT_TRUE(QDir().mkpath(a + "/b"));
    EXPECT_EQ(w.addDirs({a, a + "/b"}), 4)
        << "the old name a/b still counted as watched after its parent moved";
}

// INV-8 (ANTS-7027) — one sorted re-seed after a parent is renamed and its
// old folder made again watches both the old and the new name, whichever
// sorts first. `from` and `to` name the parent before and after the rename.
static void expectOneReseedWatchesBoth(const QString &from, const QString &to) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString oldDir = tmp.path() + "/" + from;
    const QString newDir = tmp.path() + "/" + to;
    ASSERT_TRUE(QDir().mkpath(oldDir + "/b"));
    DirTreeWatcher w;
    ASSERT_TRUE(w.ok());
    int fired = 0;
    QObject::connect(&w, &DirTreeWatcher::changed, [&fired] { ++fired; });
    ASSERT_EQ(w.addDirs({oldDir, oldDir + "/b"}), 2);

    ASSERT_TRUE(QDir().rename(oldDir, newDir));
    ASSERT_TRUE(pumpUntil([&fired] { return fired > 0; }, 3000));
    pumpUntil([] { return false; }, 800);
    ASSERT_TRUE(QDir().mkpath(oldDir + "/b"));

    QStringList reseed{oldDir, oldDir + "/b", newDir, newDir + "/b"};
    reseed.sort();
    EXPECT_EQ(w.addDirs(reseed), 4)
        << "one re-seed after renaming " << from.toStdString() << " to "
        << to.toStdString() << " left a folder unwatched";

    fired = 0;
    ASSERT_TRUE(writeFile(oldDir + "/b/new.txt", "x\n"));
    EXPECT_TRUE(pumpUntil([&fired] { return fired > 0; }, 3000))
        << "the folder made again under the old name did not report";
}

TEST(DirTreeWatcher, ReseedAfterRenameOldNameSortsFirst) {
    expectOneReseedWatchesBoth(QStringLiteral("a"), QStringLiteral("c"));
}

TEST(DirTreeWatcher, ReseedAfterRenameOldNameSortsLast) {
    expectOneReseedWatchesBoth(QStringLiteral("c"), QStringLiteral("a"));
}

// INV-8 (ANTS-7141) — the folders inside a moved folder move with it, though
// only the moved folder hears of it: their watches are released too, so none
// reports from where it went and no stale name stays held.
TEST(DirTreeWatcher, MovedOutFolderReleasesTheFoldersInsideIt) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString inside = tmp.path() + "/tree/a";
    const QString away = tmp.path() + "/away";
    ASSERT_TRUE(QDir().mkpath(inside + "/b"));
    DirTreeWatcher w;
    ASSERT_TRUE(w.ok());
    int fired = 0;
    QObject::connect(&w, &DirTreeWatcher::changed, [&fired] { ++fired; });
    ASSERT_EQ(w.addDirs({inside, inside + "/b"}), 2);

    ASSERT_TRUE(QDir().rename(inside, away));
    ASSERT_TRUE(pumpUntil([&fired] { return fired > 0; }, 3000));
    EXPECT_TRUE(pumpUntil([&w] { return w.watchCount() == 0; }, 3000))
        << "the folder inside the moved one is still watched";
    Sentinel sentinel(tmp.path() + "/sentinel");
    ASSERT_TRUE(sentinel.flush()) << "the sentinel folder never reported";
    fired = 0;

    ASSERT_TRUE(writeFile(away + "/b/after.txt", "x\n"));
    ASSERT_TRUE(sentinel.flush()) << "the sentinel folder never reported";
    EXPECT_EQ(fired, 0) << "a folder inside a moved-out folder still fired changed()";
}
