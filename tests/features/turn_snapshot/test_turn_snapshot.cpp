// ANTS-5171 — copies of the files before each Claude step, and going back.
// Contract: spec.md. Real git, throwaway projects.

#include "turnsnapshot.h"
#include "turnstore.h"

#include "../../_support/scoped_umask.h"
#include "../../_support/xdg_guard.h"
#include "../../support/testspawn.h"

#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QProcess>
#include <QStandardPaths>
#include <QTemporaryDir>

#include <gtest/gtest.h>

#include <functional>

#include <sys/stat.h>
#include <unistd.h>

namespace {

using namespace turnsnapshot;

const QString kSession = QStringLiteral("chat-1");

// Every path below a folder with its kind, bits and content; .git left out.
QMap<QString, QByteArray> filesUnder(const QString &root, const QString &skip = QStringLiteral(".git")) {
    QMap<QString, QByteArray> out;
    QDirIterator it(root, QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot,
                    QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString path = it.next();
        const QString name = QDir(root).relativeFilePath(path);
        if (!skip.isEmpty() && (name == skip || name.startsWith(skip + '/'))) continue;
        struct stat st;
        if (::lstat(QFile::encodeName(path).constData(), &st) != 0) continue;
        if (S_ISLNK(st.st_mode)) {
            out.insert(name, "link " + QFile::encodeName(QFile::symLinkTarget(path)));
        } else if (S_ISREG(st.st_mode)) {
            QFile f(path);
            const bool open = f.open(QIODevice::ReadOnly);
            out.insert(name, "file " + QByteArray::number(st.st_mode & 07777, 8) + ' '
                                 + (open ? f.readAll() : QByteArray("closed")));
        }
    }
    return out;
}

class TurnSnapshot : public ::testing::Test {
protected:
    void SetUp() override {
        if (QStandardPaths::findExecutable(QStringLiteral("git")).isEmpty()) GTEST_SKIP() << "no git";
        ASSERT_TRUE(m_tmp.isValid());
        m_guard.setTestMode(false);
        m_guard.setEnv("XDG_DATA_HOME", m_tmp.filePath("data").toUtf8());
        m_guard.setEnv("HOME", m_tmp.path().toUtf8());
        m_guard.setEnv("XDG_CONFIG_HOME", m_tmp.filePath("config").toUtf8());
        m_guard.setEnv("GIT_CONFIG_NOSYSTEM", "1");
        m_guard.unsetEnv("GIT_CONFIG_GLOBAL");
        ASSERT_TRUE(QDir().mkpath(root()));
        sh("git init -q . && git config user.name n && git config user.email a@b.c");
    }

    QString root() const { return m_tmp.filePath(QStringLiteral("my:pro \"ject")); }

    // One step of Claude's, as a shell command in the project.
    QByteArray sh(const QString &script) const {
        QProcess p;
        p.setWorkingDirectory(root());
        p.start(QStringLiteral("bash"), {QStringLiteral("-c"), QStringLiteral("set -e; ") + script});
        EXPECT_TRUE(ants_test::waitForHelper(p));
        EXPECT_EQ(p.exitCode(), 0) << script.toStdString() << "\n" << p.readAllStandardError().toStdString();
        return p.readAllStandardOutput();
    }

    // Snapshots are a second apart from one another.
    Taken take(int budgetMs = 60000) {
        m_ms += 1000;
        return turnsnapshot::take({root(), kSession, m_ms, budgetMs}).taken;
    }
    Kept all() const { return kept(root(), m_ms); }
    Snapshot newest() const { return all().steps.value(0); }
    QMap<QString, QString> skipped() const { return plan(root(), newest()).from.skipped; }

    // What Put It Back does: every file that restore changed.
    Outcome putBack(const QString &undone) const {
        for (const Snapshot &s : all().restores) {
            if (s.id != undone) continue;
            const Plan p = plan(root(), s);
            QStringList paths;
            for (const QString &path : offered(p))
                if (p.restored.contains(path)) paths << path;
            return restore(root(), p, paths);
        }
        return {{}, QStringLiteral("no such restore")};
    }

    // The rows a plan offers and those it does not, as "path: change" and "path: reason".
    static QStringList offered(const Plan &p) {
        QStringList out;
        for (const Row &r : p.rows)
            if (r.why.isEmpty()) out << r.path;
        out.sort();
        return out;
    }
    static QString why(const Plan &p, const QString &path) {
        for (const Row &r : p.rows)
            if (r.path == path) return r.why.isEmpty() ? QStringLiteral("offered") : r.why;
        return QStringLiteral("no row");
    }

    // The project's own .git, whole.
    QMap<QString, QByteArray> dotGit() const { return filesUnder(root() + QStringLiteral("/.git"), {}); }

    QTemporaryDir m_tmp;
    ants_test::XdgGuard m_guard;
    qint64 m_ms = QDateTime::currentMSecsSinceEpoch() - 60000;
};

const char kProject[] =
    "printf 'nm/\\n.env\\n' > .gitignore; mkdir -p nm folder tolink sub/deep; echo 1 > nm/x; echo SECRET > .env;"
    "echo 1 > edited; echo 1 > deleted; echo 1 > folder/in; echo 1 > tolink/in; echo 1 > tofolder;"
    "echo run > run.sh; chmod 755 run.sh; echo same > same; echo 1 > sub/deep/moved;"
    "git add -A; git commit -qm one;"
    // Never added to git.
    "echo key > id_rsa; chmod 600 id_rsa; ln -s same link; echo 'my notes' > 'notes é.txt'; echo 1 > '-dash'";

const char kStep[] =
    "echo 2 > edited; rm deleted id_rsa link 'notes é.txt' ./-dash; rm -r folder; echo f > folder;"
    "rm -r tolink; ln -s /etc tolink; rm tofolder; mkdir tofolder; echo n > tofolder/new;"
    "echo other > run.sh; chmod 644 run.sh; mkdir made; echo new > made/new; mv sub/deep/moved elsewhere";

}  // namespace

TEST_F(TurnSnapshot, Inv1And2AStepComesBackAndGoesAgain) {
    for (const char *split : {"false", "true"}) {
        SCOPED_TRACE(split);
        sh(QStringLiteral("rm -rf .git ./* .gitignore .env; git init -q .; git config user.name n;"
                          "git config user.email a@b.c; git config core.splitIndex ") + split);
        QDir(storesFolder()).removeRecursively();
        sh(kProject);
        const auto before = filesUnder(root());
        const auto git = dotGit();
        ASSERT_EQ(take(), Taken::Yes);
        EXPECT_EQ(dotGit(), git) << "taking one wrote in .git";

        sh(kStep);
        const auto after = filesUnder(root());
        ASSERT_NE(before, after);
        const Plan p = plan(root(), newest());
        ASSERT_EQ(p.error, QString());
        EXPECT_EQ(offered(p).size(), p.rows.size()) << "every change can go back";
        EXPECT_EQ(dotGit(), git) << "listing wrote in .git";

        const Outcome back = restore(root(), p, offered(p));
        ASSERT_EQ(back.error, QString());
        EXPECT_EQ(filesUnder(root()), before);
        EXPECT_FALSE(QFileInfo::exists(root() + "/made")) << "an emptied folder stays";
        EXPECT_EQ(dotGit(), git) << "restoring wrote in .git";

        ASSERT_EQ(all().restores.size(), 1);
        EXPECT_EQ(all().restores.first().id, back.undone);
        EXPECT_EQ(all().restores.first().session, kOfStep);
        EXPECT_GT(all().restores.first().ms, m_ms);
        const Outcome again = putBack(back.undone);
        ASSERT_EQ(again.error, QString());
        EXPECT_EQ(filesUnder(root()), after);
        EXPECT_EQ(dotGit(), git) << "putting back wrote in .git";
        EXPECT_EQ(all().restores.value(0).session, kOfRestore) << "this one can be undone too";
        ASSERT_EQ(putBack(again.undone).error, QString());
        EXPECT_EQ(filesUnder(root()), before);
    }
}

TEST_F(TurnSnapshot, Inv3NothingIsWrittenOverANewerChange) {
    sh("echo 1 > a; echo 1 > b");
    ASSERT_EQ(take(), Taken::Yes);
    sh("echo 2 > a; echo 2 > b");
    const Plan p = plan(root(), newest());
    ASSERT_EQ(offered(p), QStringList({"a", "b"}));

    sh("echo 3 > b");
    auto now = filesUnder(root());
    const Outcome late = restore(root(), p, {"a", "b"});
    EXPECT_TRUE(late.error.contains("b")) << late.error.toStdString();
    EXPECT_EQ(late.undone, QString());
    EXPECT_EQ(filesUnder(root()), now);
    EXPECT_EQ(restore(root(), p, {"a"}).error, QString()) << "the other file is as it was seen";

    sh("echo 2 > a; echo 2 > b");
    const Plan second = plan(root(), newest());
    static QString file;
    file = root() + "/b";
    g_beforeWriteForTest = [] {
        QFile f(file);
        ASSERT_TRUE(f.open(QIODevice::WriteOnly));
        f.write("typed just now\n");
    };
    const Outcome raced = restore(root(), second, {"a", "b"});
    g_beforeWriteForTest = nullptr;
    EXPECT_NE(raced.error, QString());
    EXPECT_EQ(raced.undone, QString()) << "nothing was written, so there is nothing to put back";
    EXPECT_EQ(sh("cat a b"), "2\ntyped just now\n");
}

TEST_F(TurnSnapshot, AFileWithOnlyANewTimeIsNoChange) {
    sh("echo 1 > a; echo 1 > b");
    ASSERT_EQ(take(), Taken::Yes);
    sh("echo 2 > a; rm b");
    const Plan p = plan(root(), newest());
    // The same content, written again later: git compares times first.
    sh("echo 2 > a; touch -d '2 hours ago' a");
    ASSERT_EQ(restore(root(), p, {"a", "b"}).error, QString());
    EXPECT_EQ(sh("cat a b"), "1\n1\n");
}

TEST_F(TurnSnapshot, Inv4AnIgnoredFileInTheWayStopsIt) {
    const struct { const char *name, *step, *kept; } cases[] = {
        {"file", "rm out; printf 'out\\n' > .gitignore; echo mine > out", "out"},
        {"link", "rm out; printf 'out\\n' > .gitignore; ln -s nowhere out", "out"},
        {"folder", "rm out; printf '*.log\\n' > .gitignore; mkdir out; echo mine > out/x.log", "out/x.log"},
    };
    for (const auto &c : cases) {
        SCOPED_TRACE(c.name);
        sh("rm -rf ./* .gitignore; echo 1 > out");
        ASSERT_EQ(take(), Taken::Yes);
        Snapshot from = newest();
        sh(c.step);
        const Plan p = plan(root(), from);
        // An ignored file under the returning one's own name is not offered.
        const auto now = filesUnder(root());
        const Outcome o = restore(root(), p, {"out"});
        EXPECT_NE(o.error, QString());
        EXPECT_EQ(filesUnder(root()), now);
        EXPECT_TRUE(QFileInfo(root() + '/' + c.kept).isSymLink() || QFileInfo::exists(root() + '/' + c.kept));
    }
    // One that turns up at the last moment. git itself writes over it.
    sh("rm -rf ./* .gitignore; echo 1 > out; echo 1 > other; printf 'out\\n' > .gitignore; git add -f .; git commit -qm x");
    ASSERT_EQ(take(), Taken::Yes);
    sh("git rm -q --cached out; rm -rf out other; git commit -qm y");
    static QString late;
    late = root() + "/out";
    g_beforeWriteForTest = [] {
        QFile f(late);
        ASSERT_TRUE(f.open(QIODevice::WriteOnly));
        f.write("typed just now\n");
    };
    const Outcome raced = restore(root(), plan(root(), newest()), {"out", "other"});
    g_beforeWriteForTest = nullptr;
    EXPECT_TRUE(raced.error.endsWith("in the way: out")) << raced.error.toStdString();
    EXPECT_EQ(raced.undone, QString());
    EXPECT_EQ(sh("cat out; ls"), "typed just now\nout\n");

    // An empty folder holds nothing to lose.
    sh("rm -rf ./* .gitignore; echo 1 > out");
    ASSERT_EQ(take(), Taken::Yes);
    sh("rm out; mkdir -p out/deep");
    EXPECT_EQ(restore(root(), plan(root(), newest()), {"out"}).error, QString());
    EXPECT_EQ(sh("cat out"), "1\n");
    // A link above the file: the folder it names is someone else's.
    sh("rm -rf ./* .gitignore; mkdir d ../ext; echo 1 > d/x");
    ASSERT_EQ(take(), Taken::Yes);
    const Snapshot from = newest();
    sh("rm -r d; ln -s ../ext d");
    const Plan p = plan(root(), from);
    ASSERT_EQ(offered(p), QStringList({"d", "d/x"}));
    EXPECT_NE(restore(root(), p, {"d/x"}).error, QString()) << "through the link";
    EXPECT_FALSE(QFileInfo::exists(m_tmp.filePath("ext/x")));
    EXPECT_EQ(restore(root(), p, {"d", "d/x"}).error, QString()) << "the link goes too";
    EXPECT_EQ(sh("cat d/x"), "1\n");
}

TEST_F(TurnSnapshot, Inv5ACutShortRestoreCanBePutBack) {
    sh("echo 1 > a; echo 1 > b; echo 1 > c");
    ASSERT_EQ(take(), Taken::Yes);
    sh("echo 2 > a; echo 2 > b; rm c; echo n > new");
    const auto before = filesUnder(root());
    const Plan p = plan(root(), newest());
    const Outcome o = restore(root(), p, offered(p));
    ASSERT_EQ(o.error, QString());

    // As if it had stopped with `a` not yet written, `b` taken away and `new` not yet removed.
    sh("echo 2 > a; rm b; echo n > new");
    ASSERT_EQ(putBack(o.undone).error, QString());
    EXPECT_EQ(filesUnder(root()), before);

    // Only some of it can: a file worked on since is left out, and nothing is lost.
    const Outcome again = restore(root(), plan(root(), newest()), offered(p));
    ASSERT_EQ(again.error, QString());
    sh("echo 5 > b");
    const Snapshot kept = all().restores.value(0);
    ASSERT_EQ(kept.id, again.undone);
    const Plan back = plan(root(), kept);
    EXPECT_EQ(offered(back), QStringList({"a", "b", "c", "new"}));
    ASSERT_EQ(restore(root(), back, {"a", "c", "new"}).error, QString());
    EXPECT_EQ(sh("cat a b new; ls"), "2\n5\nn\na\nb\nnew\n");
    // Going back again by the first one's list: `b` has newer work in it.
    sh("echo 1 > a; echo 1 > c; rm new");
    ASSERT_EQ(putBack(again.undone).error, QString());
    EXPECT_EQ(sh("cat a b new; ls"), "2\n5\nn\na\nb\nnew\n");
    ASSERT_EQ(restore(root(), plan(root(), kept), {"b"}).error, QString()) << "but it can be chosen";
    EXPECT_EQ(filesUnder(root()), before);
}

TEST_F(TurnSnapshot, Inv5AStoppedRestoreKeepsWhatItWroteOver) {
    if (::geteuid() == 0) GTEST_SKIP() << "root may write anywhere";
    // Big enough to have no copy made of it, but git holds it.
    sh("mkdir sub; truncate -s 21M big; echo 1 > sub/g; git add -A; git commit -qm one");
    ASSERT_EQ(take(), Taken::Yes);
    sh("echo mine > big; echo 2 > sub/g; chmod a-w sub");
    const auto before = filesUnder(root());
    const Plan p = plan(root(), newest());
    ASSERT_EQ(offered(p), QStringList({"big", "sub/g"}));
    const Outcome stopped = restore(root(), p, {"big", "sub/g"});
    EXPECT_NE(stopped.error, QString());
    ASSERT_NE(stopped.undone, QString());
    EXPECT_EQ(QFileInfo(root() + "/big").size(), 21 * 1024 * 1024) << "the fixture: one file was written";
    EXPECT_EQ(sh("stat -c %a big"), "600\n") << "closed to others until its own bits are set";
    EXPECT_EQ(putBack(stopped.undone).error, QString());
    EXPECT_EQ(filesUnder(root()), before);
    sh("chmod u+w sub");
}

TEST_F(TurnSnapshot, AFileIgnoredSinceDoesNotStopPuttingBack) {
    sh("echo 1 > x.log; echo 1 > a");
    ASSERT_EQ(take(), Taken::Yes);
    sh("printf '*.log\\n' > .gitignore; rm x.log; echo 2 > a");
    const Outcome o = restore(root(), plan(root(), newest()), {"x.log", "a"});
    ASSERT_EQ(o.error, QString());
    EXPECT_EQ(putBack(o.undone).error, QString());
    EXPECT_EQ(sh("cat a"), "2\n");
}

TEST_F(TurnSnapshot, Inv5ALostPresentVersionStopsIt) {
    sh("echo 1 > a; git add a; git commit -qm one");
    ASSERT_EQ(take(), Taken::Yes);
    sh("echo 2 > a; git add a; git commit -qm two");
    const Plan p = plan(root(), newest());
    ASSERT_EQ(offered(p), QStringList{"a"});
    sh("o=$(git rev-parse HEAD:a); rm -f .git/objects/${o:0:2}/${o:2}");
    const Outcome o = restore(root(), p, {"a"});
    EXPECT_NE(o.error, QString());
    EXPECT_EQ(sh("cat a"), "2\n") << "nothing could have brought this back";
}

TEST_F(TurnSnapshot, Inv6UnchosenFilesAreNotTouched) {
    sh("echo 1 > a; echo 1 > b; echo 1 > c");
    ASSERT_EQ(take(), Taken::Yes);
    sh("echo 2 > a; echo 2 > b; echo n > new; touch -d '2001-01-01' b c new");
    const auto stamp = [this] { return sh("stat -c '%n %i %Y %Z' b c new"); };
    const QByteArray before = stamp();
    const Outcome o = restore(root(), plan(root(), newest()), {"a"});
    ASSERT_EQ(o.error, QString());
    EXPECT_EQ(sh("cat a"), "1\n");
    EXPECT_EQ(stamp(), before);
    ASSERT_EQ(putBack(o.undone).error, QString());
    EXPECT_EQ(sh("cat a"), "2\n");
    EXPECT_EQ(stamp(), before);
}

TEST_F(TurnSnapshot, Inv7ASkippedFileIsNeverOffered) {
    sh("head -c 1024 /dev/zero > big; echo 1 > small");
    ASSERT_EQ(take(), Taken::Yes);
    sh("truncate -s 21M big");
    ASSERT_EQ(take(), Taken::Yes);
    EXPECT_EQ(skipped().value("big"), QString("size"));
    sh("rm big small");
    const Plan p = plan(root(), newest());
    EXPECT_EQ(why(p, "big"), QString("size"));
    EXPECT_EQ(offered(p), QStringList{"small"});
    EXPECT_NE(restore(root(), p, {"big"}).error, QString());
    EXPECT_FALSE(QFileInfo::exists(root() + "/big"));

    // The largest go first once the rest is over 50 MiB in all.
    sh("for i in 1 2 3; do truncate -s ${i}8M f$i || true; done; rm -f f2 f3; truncate -s 19M g; truncate -s 17M h");
    ASSERT_EQ(take(), Taken::Yes);
    const auto skipped = this->skipped();
    EXPECT_EQ(skipped.value("g"), QString("size"));
    EXPECT_FALSE(skipped.contains("f1"));
    EXPECT_FALSE(skipped.contains("h"));
}

TEST_F(TurnSnapshot, WhatHasNoCopyIsSaid) {
    sh("truncate -s 21M goneBig; truncate -s 21M sameBig; echo 1 > grown; mkdir gone kept; git init -q gone;"
       "git init -q kept; echo 1 > gone/n; echo 1 > kept/n; printf '*.x filter=lfs\\n' > .gitattributes;"
       "echo 1 > a.x; echo 1 > b.x; git add grown a.x b.x .gitattributes; git commit -qm one; rm b.x");
    ASSERT_EQ(take(), Taken::Yes);
    sh("rm -rf goneBig gone a.x; truncate -s 21M newBig grown; echo 2 > .gitattributes");
    const Plan p = plan(root(), newest());
    QStringList rows;
    for (const Row &r : p.rows)
        if (!r.why.isEmpty())
            rows << r.path + ' ' + r.why + (r.change == Change::ComesBack ? " gone" : "");
    rows.sort();
    EXPECT_EQ(rows, QStringList({"a.x filter gone", "gone/ repository gone", "goneBig size gone", "grown size", "newBig size"}))
        << "and not b.x, gone before the step";
}

TEST_F(TurnSnapshot, Inv10AStepWithoutItsOwnCopyOffersNone) {
    const auto snap = [](qint64 ms, const char *session = "chat-1") {
        Snapshot s;
        s.id = QString::number(ms);
        s.session = session;
        s.ms = ms;
        return s;
    };
    const QList<StepTimes> steps{{10000, 11000, 15000}, {20000, 21000, 25000}, {30000, 31000, 35000}, {40000, 0, 0}};
    const auto id = [&](const QList<Snapshot> &all, int step) {
        return before(all, "chat-1", steps, step).id;
    };
    const QList<Snapshot> missing{snap(40100), snap(30050), snap(9700)};
    EXPECT_EQ(id(missing, 0), "9700") << "the hook ran just before the prompt's own time";
    EXPECT_EQ(id(missing, 1), "") << "the middle one is missing";
    EXPECT_EQ(id(missing, 2), "30050");
    EXPECT_EQ(id(missing, 3), "40100");
    EXPECT_EQ(id({snap(21500)}, 1), "") << "after the step's first call";
    EXPECT_EQ(id({snap(20100, "chat-2")}, 1), "") << "another chat's";
    EXPECT_EQ(id({snap(20900), snap(20100)}, 1), "20900") << "the newest that fits";
    // Prompts queued while Claude worked: the hook runs once the work is done.
    const QList<StepTimes> queued{{10000, 11000, 30000}, {20000, 31500, 32000}};
    EXPECT_EQ(before({snap(31000), snap(25000)}, "chat-1", queued, 1).id, "31000");
    EXPECT_EQ(before({snap(25000)}, "chat-1", queued, 1).id, "") << "the first step was still at work";
    // The step before made no call, so only the start tells their copies apart.
    const QList<StepTimes> talk{{10000, 0, 0}, {20000, 21000, 25000}};
    EXPECT_EQ(before({snap(10100)}, "chat-1", talk, 1).id, "");
    EXPECT_EQ(before({snap(10100)}, "chat-1", talk, 0).id, "10100");
    EXPECT_EQ(before({snap(1)}, "chat-1", steps, 9).id, "");
}

TEST_F(TurnSnapshot, Inv11TheStoreStaysSmall) {
    sh("echo first > a");
    ASSERT_EQ(take(), Taken::Yes);
    const QString git = storeFolder(QFileInfo(root()).canonicalFilePath()) + "/git";
    const auto store = [&](const QString &args) { return sh(QStringLiteral("git --git-dir='%1' %2").arg(git, args)); };
    const QByteArray firstBlob = store("hash-object a").trimmed();
    // 205 more, made from that one, and one of eight days ago.
    const qint64 day = 24LL * 60 * 60 * 1000;
    QByteArray refs;
    const QByteArray commit = store("rev-parse " + newest().id).trimmed();
    for (int i = 1; i <= 205; ++i)
        refs += "create refs/turns/" + QByteArray::number(m_ms + i) + "-chat-1 " + commit + '\n';
    refs += "create refs/turns/" + QByteArray::number(m_ms - 8 * day) + "-chat-1 " + commit + '\n';
    refs += "create refs/undone/" + QByteArray::number(m_ms - 8 * day) + ' ' + commit + '\n';
    QFile list(m_tmp.filePath("refs"));
    ASSERT_TRUE(list.open(QIODevice::WriteOnly));
    list.write(refs);
    list.close();
    sh(QStringLiteral("git --git-dir='%1' update-ref --stdin < ../refs").arg(git));
    sh("echo second > a");
    ASSERT_EQ(take(), Taken::Yes);
    EXPECT_EQ(all().steps.size(), 200);
    EXPECT_TRUE(all().restores.isEmpty()) << "eight days old";

    // Eight days later one more prompt leaves only its own copy.
    sh("echo third > a");
    const TakeResult late = turnsnapshot::take({root(), kSession, m_ms + 8 * day, 60000});
    ASSERT_EQ(late.taken, Taken::Yes);
    EXPECT_TRUE(late.pruneDue);
    EXPECT_EQ(all().steps.size(), 1);
    EXPECT_NE(store("cat-file -t " + firstBlob), "") << "the fixture's object is there before";
    prune(root(), m_ms + 8 * day);
    EXPECT_EQ(sh(QStringLiteral("git --git-dir='%1' cat-file -t %2 2>/dev/null || echo gone")
                     .arg(git, QString::fromLatin1(firstBlob))), "gone\n");
    EXPECT_FALSE(turnsnapshot::take({root(), kSession, m_ms + 8 * day + 2000, 60000}).pruneDue)
        << "once a day";
    sh("rm a");
    EXPECT_EQ(restore(root(), plan(root(), newest()), {"a"}).error, QString());
    EXPECT_EQ(sh("cat a"), "third\n");
}

TEST_F(TurnSnapshot, Inv11ACopyTheProjectBrokeIsDropped) {
    sh("mkdir d; echo 1 > d/a; git add -A; git commit -qm one");
    ASSERT_EQ(take(), Taken::Yes);
    sh("t=$(git rev-parse HEAD:d); echo 2 > d/a; git add -A; git commit -q --amend -m two;"
       "rm -f .git/objects/${t:0:2}/${t:2}");
    ASSERT_EQ(take(), Taken::Yes);
    ASSERT_EQ(all().steps.size(), 2);
    prune(root(), m_ms);
    EXPECT_EQ(all().steps.size(), 1);
}

TEST_F(TurnSnapshot, Inv12OthersCannotLookIn) {
    const ants_test::ScopedUmask um(0022);
    ASSERT_EQ(take(), Taken::Yes);
    for (const QString &dir : {storesFolder(), storeFolder(QFileInfo(root()).canonicalFilePath())}) {
        struct stat st;
        ASSERT_EQ(::stat(QFile::encodeName(dir).constData(), &st), 0) << dir.toStdString();
        EXPECT_EQ(st.st_mode & 07777, 0700u) << dir.toStdString();
    }
}

TEST_F(TurnSnapshot, Inv13WhatWasThereIsNotOfferedForRemoval) {
    sh("printf 'secret\\nout/\\n' > .gitignore; echo s > secret; mkdir out; echo o > out/o;"
       "mkdir nested; git init -q nested; echo n > nested/n; mkdir closed; echo c > closed/c; chmod 000 closed");
    if (::access(QFile::encodeName(root() + "/closed").constData(), R_OK) == 0)
        sh("chmod 755 closed; rm -r closed");  // root reads every folder
    ASSERT_EQ(take(), Taken::Yes);
    sh("chmod 755 closed 2>/dev/null || true; rm -rf nested/.git .gitignore; echo mine > made");
    const Plan p = plan(root(), newest());
    EXPECT_EQ(offered(p), QStringList({".gitignore", "made"}));
    EXPECT_EQ(why(p, "secret"), QString("ignored"));
    EXPECT_EQ(why(p, "out/o"), QString("ignored"));
    EXPECT_EQ(why(p, "nested/n"), QString("repository"));
    if (QFileInfo::exists(root() + "/closed")) {
        EXPECT_EQ(why(p, "closed/c"), QString("unreadable"));
    }
}

TEST_F(TurnSnapshot, AFileIgnoredLaterLeavesTheCopies) {
    sh("echo 1 > late; echo 1 > kept.o; git add -f kept.o; git commit -qm one");
    ASSERT_EQ(take(), Taken::Yes);
    sh("printf 'late\\n*.o\\n' > .gitignore; echo 2 > late; echo 2 > kept.o");
    ASSERT_EQ(take(), Taken::Yes);
    EXPECT_EQ(skipped().value("late"), QString("ignored"));
    EXPECT_FALSE(skipped().contains("kept.o")) << "the project itself tracks it";
    // Else its old content, a password perhaps, would outlive the week.
    const QString index = storeFolder(QFileInfo(root()).canonicalFilePath()) + "/git/index";
    EXPECT_EQ(sh(QStringLiteral("GIT_INDEX_FILE='%1' git ls-files").arg(index)), ".gitignore\nkept.o\n");
    sh("rm late kept.o");
    const Plan p = plan(root(), newest());
    EXPECT_EQ(offered(p), QStringList{"kept.o"});
}

TEST_F(TurnSnapshot, Inv14HiddenAndSameSecondChangesAreKept) {
    sh("echo 1 > assumed; echo 1 > skipped; git add -A; git commit -qm one;"
       "git update-index --assume-unchanged assumed; git update-index --skip-worktree skipped;"
       "echo 2 > assumed; echo 2 > skipped;"
       // Early in a second, so that the file, the index and the change share it.
       "until [ $(date +%N) \\< 3 ]; do sleep 0.05; done;"
       "echo 1 > racy; git add racy; echo 2 > racy; sleep 1.1");
    ASSERT_EQ(take(), Taken::Yes);
    sh("rm assumed skipped racy");
    const Plan p = plan(root(), newest());
    ASSERT_EQ(restore(root(), p, offered(p)).error, QString());
    EXPECT_EQ(sh("cat assumed skipped racy"), "2\n2\n2\n");
}

TEST_F(TurnSnapshot, Inv14ACopyCutShortHidesNothing) {
    sh("for i in $(seq 200); do echo $i > f$i; done; git add -A; git commit -qm one;"
       "git update-index --assume-unchanged f1; echo mine > f1");
    for (int budget = 10; budget < 250; budget += 20) {
        SCOPED_TRACE(budget);
        QDir(storesFolder()).removeRecursively();
        take(budget);
        ASSERT_EQ(take(), Taken::Yes);
        sh("rm f1");
        ASSERT_EQ(restore(root(), plan(root(), newest()), {"f1"}).error, QString());
        ASSERT_EQ(sh("cat f1"), "mine\n");
    }
}

TEST_F(TurnSnapshot, GitSettingsHideNoChange) {
    sh("git config core.ignoreStat true; echo 1 > a; echo x > b; git add -A; git commit -qm one;"
       "git replace $(git rev-parse HEAD:a) $(git rev-parse HEAD:b); echo 1 > a; echo x > b");
    ASSERT_EQ(take(), Taken::Yes);
    for (const char *change : {"echo first > b", "echo mine > b"}) {
        sh(change);
        ASSERT_EQ(take(), Taken::Yes);
    }
    sh("rm a b");
    ASSERT_EQ(restore(root(), plan(root(), newest()), {"a", "b"}).error, QString());
    EXPECT_EQ(sh("cat a b"), "1\nmine\n");
}

TEST_F(TurnSnapshot, AFolderLinkedToItsNewPlaceComesBack) {
    sh("mkdir src; echo 1 > src/a; git add -A; git commit -qm one");
    const auto before = filesUnder(root());
    ASSERT_EQ(take(), Taken::Yes);
    sh("mv src lib; ln -s lib src");
    const Plan p = plan(root(), newest());
    EXPECT_EQ(offered(p), QStringList({"lib/a", "src", "src/a"}));
    ASSERT_EQ(restore(root(), p, offered(p)).error, QString());
    EXPECT_EQ(filesUnder(root()), before);
}

TEST_F(TurnSnapshot, APrivateFolderComesBackPrivate) {
    const ants_test::ScopedUmask um(0022);
    sh("mkdir -m 700 mine mine/deep; mkdir open; echo 1 > mine/deep/a; echo 1 > open/a");
    ASSERT_EQ(take(), Taken::Yes);
    sh("rm -r mine open");
    ASSERT_EQ(restore(root(), plan(root(), newest()), {"mine/deep/a", "open/a"}).error, QString());
    EXPECT_EQ(sh("stat -c %a mine mine/deep open open/a"), "700\n700\n755\n644\n");
}

TEST_F(TurnSnapshot, ALinkedFolderAndANewRepositoryAreCopied) {
    sh("mkdir -p x/deep; echo 1 > x/deep/a; ln -s \"$PWD/x/deep\" ../way; git add -A; git commit -qm one;"
       "git update-index --assume-unchanged x/deep/a; echo 2 > x/deep/a");
    ASSERT_EQ(turnsnapshot::take({m_tmp.filePath("way"), kSession, ++m_ms, 60000}).taken, Taken::Yes);
    // The same folder, now with another kind of repository in it.
    sh("rm -rf .git; git init -q --object-format=sha256 .");
    EXPECT_TRUE(all().steps.isEmpty());
    ASSERT_EQ(take(), Taken::Yes);
    sh("rm -r x");
    ASSERT_EQ(restore(root(), plan(root(), newest()), {"x/deep/a"}).error, QString());
    EXPECT_EQ(sh("cat x/deep/a"), "2\n");
}

TEST_F(TurnSnapshot, FilterAndOddNamesAreHandled) {
    sh("printf '*.psd filter=lfs\\n' > .gitattributes; echo p > a.psd; echo 1 > $'line\\nbreak'; echo 1 > $'bad\\xff'");
    ASSERT_EQ(take(), Taken::Yes);
    EXPECT_EQ(skipped().value("a.psd"), QString("filter"));
    sh("rm -f ./*");
    const Plan p = plan(root(), newest());
    EXPECT_EQ(offered(p), QStringList{"line\nbreak"});
    EXPECT_EQ(why(p, QString::fromUtf8("bad\xff")), QString("name"));
    EXPECT_EQ(restore(root(), p, {"line\nbreak"}).error, QString());
    EXPECT_EQ(sh("cat $'line\\nbreak'"), "1\n");
}

TEST_F(TurnSnapshot, AMergeConflictIsKeptAsItLooks) {
    sh("echo 1 > a; git add a; git commit -qm one; git checkout -qb other; echo 2 > a; git commit -qam two;"
       "git checkout -q -; echo 3 > a; git commit -qam three; git merge -q other >/dev/null 2>&1 || true");
    const QByteArray conflict = sh("cat a");
    ASSERT_TRUE(conflict.contains("<<<<<<<"));
    ASSERT_EQ(take(), Taken::Yes);
    sh("echo solved > a");
    ASSERT_EQ(restore(root(), plan(root(), newest()), {"a"}).error, QString());
    EXPECT_EQ(sh("cat a"), conflict);
    EXPECT_TRUE(sh("git status --porcelain").startsWith("UU a")) << "the project's own index is untouched";
}

TEST_F(TurnSnapshot, ARenameConflictIsCopiedToo) {
    // Each name then has one side only, and the file on disk equals it.
    sh("seq 20 > a; git add a; git commit -qm one; git checkout -qb other; git mv a theirs; git commit -qm two;"
       "git checkout -q -; git mv a ours; git commit -qm three; git merge -q other >/dev/null 2>&1 || true");
    ASSERT_NE(sh("git ls-files --unmerged"), "");
    const auto before = filesUnder(root());
    ASSERT_EQ(take(), Taken::Yes);
    sh("rm -f ours theirs");
    const Plan p = plan(root(), newest());
    ASSERT_EQ(restore(root(), p, offered(p)).error, QString());
    EXPECT_EQ(filesUnder(root()), before);
}

TEST_F(TurnSnapshot, FileBitsComeBackUnderAGroupUmask) {
    sh("umask 002; for i in 1 2 3; do echo $i > f$i; done; echo k > key; chmod 640 key; git add f1; git commit -qm one");
    const auto before = filesUnder(root());
    ASSERT_TRUE(before.value("f1").startsWith("file 664"));
    ASSERT_EQ(take(), Taken::Yes);
    sh("rm f1 f2 key");
    const Plan p = plan(root(), newest());
    ASSERT_EQ(restore(root(), p, offered(p)).error, QString());
    EXPECT_EQ(filesUnder(root()), before);
}

TEST_F(TurnSnapshot, OnlyAPlainWorkTreeOfTheUsersOwnPromptIsCopied) {
    const auto at = [this](const QString &dir) { return turnsnapshot::take({dir, kSession, ++m_ms, 60000}).taken; };
    EXPECT_EQ(at(m_tmp.path()), Taken::NotHere) << "no repository";
    sh("git init -q --bare ../bare.git; mkdir sub; echo 1 > a; git add a; git commit -qm one");
    EXPECT_EQ(at(m_tmp.filePath("bare.git")), Taken::NotHere);
    EXPECT_EQ(at(root() + "/sub"), Taken::Yes) << "a folder inside the project";
    sh("git worktree add -q ../linked");
    EXPECT_EQ(at(m_tmp.filePath("linked")), Taken::Yes) << "a linked work tree";
    EXPECT_EQ(kept(m_tmp.filePath("linked"), m_ms).steps.size(), 1) << "has copies of its own";
    sh("git config core.sparseCheckout true");
    EXPECT_EQ(at(root()), Taken::NotHere);

    const auto cwd = [](const char *json) { return fromHookPayload(json, 5).cwd; };
    EXPECT_EQ(cwd(R"({"session_id":"s","cwd":"/p"})"), "/p");
    EXPECT_EQ(cwd(R"({"session_id":"s","cwd":"/p","agent_id":"x"})"), "") << "a helper's prompt";
    EXPECT_EQ(cwd(R"({"session_id":"../s","cwd":"/p"})"), "") << "it becomes part of a ref name";
    EXPECT_EQ(cwd("not json"), "");
}

TEST_F(TurnSnapshot, AProjectThatIsTooSlowIsLeftAloneForAnHour) {
    sh("echo 1 > a");
    ASSERT_EQ(take(), Taken::Yes);
    // The first git call alone takes longer than this.
    Store store(*projectAt(root(), QDeadlineTimer(60000)), QDeadlineTimer(60000));
    ASSERT_TRUE(store.open(Store::Open::Existing));
    store.noteTimeUp(m_ms);
    store.noteTimeUp(m_ms);
    EXPECT_FALSE(store.paused(m_ms));
    store.noteTimeUp(m_ms);
    EXPECT_TRUE(store.paused(m_ms + 1));
    EXPECT_FALSE(store.paused(m_ms + 61LL * 60 * 1000));
    store.noteTaken();
    EXPECT_FALSE(store.paused(m_ms + 1));

    // While someone else holds the store, a snapshot gives up in its time.
    QElapsedTimer spent;
    spent.start();
    EXPECT_EQ(take(700), Taken::TimeUp);
    EXPECT_LT(spent.elapsed(), 5000);
}

TEST_F(TurnSnapshot, AStoreNobodyUsesIsDeleted) {
    sh("echo 1 > a");
    ASSERT_EQ(take(), Taken::Yes);
    const QString dir = storeFolder(QFileInfo(root()).canonicalFilePath());
    deleteOldStores(m_ms + 6LL * 24 * 60 * 60 * 1000);
    EXPECT_TRUE(QFileInfo::exists(dir));
    deleteOldStores(m_ms + 8LL * 24 * 60 * 60 * 1000);
    EXPECT_FALSE(QFileInfo::exists(dir));
    ASSERT_EQ(take(), Taken::Yes) << "and is made again when needed";
}
