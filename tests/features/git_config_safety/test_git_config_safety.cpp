// Feature-conformance test for spec.md (ANTS-8008). Real git, throwaway
// repositories.

#include "hostexec.h"
#include "turnsnapshot.h"

#include "../../_support/xdg_guard.h"

#include <gtest/gtest.h>

#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QProcess>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QTemporaryDir>

#include <functional>
#include <vector>

namespace {

void writeFile(const QString &path, const QByteArray &bytes) {
    QDir().mkpath(QFileInfo(path).path());
    QFile f(path);
    ASSERT_TRUE(f.open(QIODevice::WriteOnly)) << qPrintable(path);
    f.write(bytes);
}

// A repository with one commit, one uncommitted change of the same size and one
// unchanged file, and a program that leaves a marker when it runs.
struct Fixture {
    QTemporaryDir tmp;
    QString repo = tmp.filePath(QStringLiteral("repo"));
    QString program = tmp.filePath(QStringLiteral("program.sh"));
    QString marker = tmp.filePath(QStringLiteral("ran"));

    Fixture() {
        writeFile(program, "#!/bin/sh\necho ran >> '" + marker.toUtf8()
                               + "'\ncat 2>/dev/null\nexit 0\n");
        QFile::setPermissions(program, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        makeRepo(repo);
    }

    void makeRepo(const QString &dir) {
        writeFile(dir + QStringLiteral("/f.txt"), "one\n");
        writeFile(dir + QStringLiteral("/same.txt"), "same\n");
        git(dir, {"init", "-q"});
        git(dir, {"add", "."});
        git(dir, {"commit", "-qm", "x"});
        writeFile(dir + QStringLiteral("/f.txt"), "two\n");
    }

    // git with no user or system config but the fixture's own home.
    QProcessEnvironment env() const {
        QProcessEnvironment e = QProcessEnvironment::systemEnvironment();
        for (const QString &k : e.keys())
            if (k.startsWith(QStringLiteral("GIT_"))) e.remove(k);
        e.insert(QStringLiteral("HOME"), tmp.path());
        e.insert(QStringLiteral("XDG_CONFIG_HOME"), tmp.filePath(QStringLiteral("xdg")));
        e.insert(QStringLiteral("GIT_CONFIG_NOSYSTEM"), QStringLiteral("1"));
        for (const char *who : {"AUTHOR", "COMMITTER"}) {
            e.insert(QStringLiteral("GIT_%1_NAME").arg(QLatin1String(who)), QStringLiteral("n"));
            e.insert(QStringLiteral("GIT_%1_EMAIL").arg(QLatin1String(who)), QStringLiteral("a@b.c"));
        }
        return e;
    }

    QByteArray finish(QProcess &p) const {
        EXPECT_TRUE(p.waitForFinished(20000));
        EXPECT_EQ(p.exitCode(), 0) << p.readAllStandardError().toStdString();
        return p.readAllStandardOutput();
    }

    QByteArray git(const QString &dir, const QStringList &args) const {
        QProcess p;
        p.setWorkingDirectory(dir);
        p.setProcessEnvironment(env());
        p.setStandardInputFile(QProcess::nullDevice());
        p.start(QStringLiteral("git"), args);
        return finish(p);
    }

    QByteArray guarded(const QStringList &args) const {
        QProcess p;
        p.setWorkingDirectory(repo);
        p.setProcessEnvironment(env());
        p.setStandardInputFile(QProcess::nullDevice());
        HostExec::start(p, QStringLiteral("git"), args);
        return finish(p);
    }

    bool ranDuring(const std::function<void()> &call) const {
        QFile::remove(marker);
        call();
        return QFile::exists(marker);
    }

    // A new time on the unchanged file makes the next status rewrite the index,
    // which is what runs an index hook.
    void touchUnchangedFile(int daysAgo) const {
        QFile f(repo + QStringLiteral("/same.txt"));
        ASSERT_TRUE(f.open(QIODevice::ReadWrite));
        ASSERT_TRUE(f.setFileTime(QDateTime::currentDateTime().addDays(-daysAgo),
                                  QFileDevice::FileModificationTime));
    }

    void attribute(const char *line) const {
        writeFile(repo + QStringLiteral("/.git/info/attributes"), line);
    }
};

struct Threat {
    const char *name;
    std::function<void(const Fixture &)> plant;
    QStringList call;
    bool newGitOnly = false;   // an older git has no such setting
};

std::vector<Threat> threats() {
    const auto config = [](const char *key) {
        return [key](const Fixture &f) {
            f.git(f.repo, {"config", QString::fromLatin1(key), f.program});
        };
    };
    const auto withAttribute = [config](const char *key, const char *line) {
        return [=](const Fixture &f) { config(key)(f); f.attribute(line); };
    };
    return {
        {"file monitor", config("core.fsmonitor"), {"status", "--porcelain"}},
        {"clean filter", withAttribute("filter.x.clean", "* filter=x\n"), {"diff"}},
        {"clean filter in status", withAttribute("filter.a.b.clean", "* filter=a.b\n"),
         {"status", "--porcelain"}},
        {"filter process", withAttribute("filter.x.process", "* filter=x\n"), {"diff", "--stat"}},
        {"external diff", config("diff.external"), {"diff"}},
        {"driver command", withAttribute("diff.x.command", "* diff=x\n"), {"diff"}},
        {"textconv", withAttribute("diff.x.textconv", "* diff=x\n"), {"log", "-p", "-1"}},
        {"textconv in blame", withAttribute("diff.x.textconv", "* diff=x\n"), {"blame", "f.txt"}},
        {"signature check",
         [config](const Fixture &f) {
             config("gpg.program")(f);
             f.git(f.repo, {"config", "log.showSignature", "true"});
             QByteArray commit = f.git(f.repo, {"cat-file", "commit", "HEAD"});
             commit.replace("\n\nx\n", "\ngpgsig -----BEGIN PGP SIGNATURE-----\n \n x\n"
                                       " -----END PGP SIGNATURE-----\n\nx\n");
             const QString path = f.tmp.filePath(QStringLiteral("commit"));
             writeFile(path, commit);
             const QByteArray id = f.git(f.repo, {"hash-object", "-t", "commit", "-w", path});
             f.git(f.repo, {"update-ref", "HEAD", QString::fromLatin1(id.trimmed())});
         },
         {"log", "-1"}},
        {"index hook",
         [](const Fixture &f) {
             ASSERT_TRUE(QFile::copy(f.program, f.repo + QStringLiteral("/.git/hooks/post-index-change")));
         },
         {"status", "--porcelain"}},
        {"configured hook",
         [](const Fixture &f) {
             f.git(f.repo, {"config", "hook.x.event", "post-index-change"});
             f.git(f.repo, {"config", "hook.x.command", f.program});
         },
         {"status", "--porcelain"}, true},
        {"filter whose name is not UTF-8",
         [](const Fixture &f) {
             QFile file(f.repo + QStringLiteral("/.git/config"));
             ASSERT_TRUE(file.open(QIODevice::Append));
             file.write("[filter \"\xff\"]\n\tclean = " + f.program.toUtf8() + "\n");
             f.attribute("* filter=\xff\n");
         },
         {"diff"}},
        {"filter reached with -C",
         withAttribute("filter.x.clean", "* filter=x\n"), {"-C", ".", "--no-pager", "diff"}},
    };
}

}  // namespace

// INV-1
TEST(GitConfigSafety, Inv1RepositoryProgramsDoNotRun) {
    if (QStandardPaths::findExecutable(QStringLiteral("git")).isEmpty()) GTEST_SKIP() << "no git";
    for (const Threat &t : threats()) {
        SCOPED_TRACE(t.name);
        Fixture f;
        QDir().mkpath(f.repo + QStringLiteral("/.git/hooks"));
        t.plant(f);
        f.touchUnchangedFile(1);
        EXPECT_FALSE(f.ranDuring([&] { EXPECT_FALSE(f.guarded(t.call).isEmpty()); }))
            << "the repository's program ran";
        f.touchUnchangedFile(2);
        const bool isThreat = f.ranDuring([&] { f.git(f.repo, t.call); });
        EXPECT_TRUE(isThreat || t.newGitOnly)
            << "the fixture is no threat: plain git did not run the program";
    }
}

// INV-7
TEST(GitConfigSafety, Inv7KeepingAndRestoringCopiesRunsNoProgram) {
    if (QStandardPaths::findExecutable(QStringLiteral("git")).isEmpty()) GTEST_SKIP() << "no git";
    for (const Threat &t : threats()) {
        SCOPED_TRACE(t.name);
        Fixture f;
        ants_test::XdgGuard guard;
        guard.setTestMode(false);
        const QProcessEnvironment env = f.env();
        for (const char *name : {"HOME", "XDG_CONFIG_HOME", "GIT_CONFIG_NOSYSTEM"})
            guard.setEnv(name, env.value(QLatin1String(name)).toUtf8());
        guard.setEnv("XDG_DATA_HOME", f.tmp.filePath(QStringLiteral("data")).toUtf8());
        QDir().mkpath(f.repo + QStringLiteral("/.git/hooks"));
        t.plant(f);
        f.touchUnchangedFile(1);
        writeFile(f.repo + QStringLiteral("/new.txt"), "new\n");
        EXPECT_FALSE(f.ranDuring([&] {
            ASSERT_EQ(turnsnapshot::take({f.repo, QStringLiteral("s"), 1000000, 60000}).taken,
                      turnsnapshot::Taken::Yes);
            writeFile(f.repo + QStringLiteral("/f.txt"), "three\n");
            QFile::remove(f.repo + QStringLiteral("/new.txt"));
            const auto goBack = [&f](const turnsnapshot::Snapshot &to) {
                const auto plan = turnsnapshot::plan(f.repo, to);
                QStringList paths;
                for (const auto &row : plan.rows)
                    if (row.why.isEmpty()) paths << row.path;
                if (paths.isEmpty()) return false;  // a filter covers every file
                EXPECT_EQ(turnsnapshot::restore(f.repo, plan, paths).error, QString());
                return true;
            };
            const auto copies = turnsnapshot::kept(f.repo, 0).steps;
            ASSERT_EQ(copies.size(), 1);
            if (goBack(copies.first())) goBack(turnsnapshot::kept(f.repo, 0).restores.value(0));
            turnsnapshot::prune(f.repo, 2000000);
        })) << "the repository's program ran";
    }
}

// INV-2
TEST(GitConfigSafety, Inv2SubmoduleProgramsDoNotRun) {
    if (QStandardPaths::findExecutable(QStringLiteral("git")).isEmpty()) GTEST_SKIP() << "no git";
    Fixture f;
    const QString upstream = f.tmp.filePath(QStringLiteral("upstream"));
    f.makeRepo(upstream);
    f.git(f.repo, {"-c", "protocol.file.allow=always", "submodule", "--quiet", "add", upstream, "sub"});
    f.git(f.repo, {"commit", "-qm", "sub"});
    const QString sub = f.repo + QStringLiteral("/sub");
    f.git(sub, {"config", "core.fsmonitor", f.program});
    f.git(sub, {"config", "filter.x.clean", f.program});
    writeFile(f.repo + QStringLiteral("/.git/modules/sub/info/attributes"), "* filter=x\n");
    writeFile(sub + QStringLiteral("/f.txt"), "two\n");
    for (const QStringList &call : {QStringList{"status", "--porcelain"}, QStringList{"diff"}}) {
        EXPECT_FALSE(f.ranDuring([&] { f.guarded(call); })) << qPrintable(call.first());
        EXPECT_TRUE(f.ranDuring([&] { f.git(f.repo, call); })) << qPrintable(call.first());
    }
}

// INV-2 — a submodule at another commit, which a diff may show in full.
TEST(GitConfigSafety, Inv2MovedSubmoduleIsNotDiffedInside) {
    if (QStandardPaths::findExecutable(QStringLiteral("git")).isEmpty()) GTEST_SKIP() << "no git";
    Fixture f;
    const QString upstream = f.tmp.filePath(QStringLiteral("upstream"));
    f.makeRepo(upstream);
    f.git(f.repo, {"-c", "protocol.file.allow=always", "submodule", "--quiet", "add", upstream, "sub"});
    f.git(f.repo, {"commit", "-qm", "sub"});
    const QString sub = f.repo + QStringLiteral("/sub");
    writeFile(sub + QStringLiteral("/f.txt"), "two\n");
    f.git(sub, {"commit", "-qam", "y"});
    f.git(sub, {"config", "diff.external", f.program});
    f.git(f.repo, {"config", "diff.submodule", "diff"});
    EXPECT_FALSE(f.ranDuring([&] {
        EXPECT_TRUE(f.guarded({"diff", "HEAD"}).contains("Subproject commit"));
    }));
    EXPECT_TRUE(f.ranDuring([&] { f.git(f.repo, {"diff", "HEAD"}); }));
}

// INV-1 — a missing object is not fetched through the repository's command.
TEST(GitConfigSafety, Inv1MissingObjectIsNotFetched) {
    if (QStandardPaths::findExecutable(QStringLiteral("git")).isEmpty()) GTEST_SKIP() << "no git";
    Fixture f;
    const QString blob = QString::fromLatin1(f.git(f.repo, {"rev-parse", "HEAD:f.txt"}).trimmed());
    const QString object = f.repo + QStringLiteral("/.git/objects/%1/%2").arg(blob.left(2), blob.mid(2));
    ASSERT_TRUE(QFile::remove(object)) << qPrintable(object);
    f.git(f.repo, {"config", "core.repositoryFormatVersion", "1"});
    f.git(f.repo, {"config", "extensions.partialClone", "origin"});
    f.git(f.repo, {"config", "remote.origin.promisor", "true"});
    f.git(f.repo, {"config", "remote.origin.url", f.repo});
    // git talks to this one, so it must end at once instead of reading.
    f.git(f.repo, {"config", "remote.origin.uploadpack", "touch '" + f.marker + "'; false"});
    const auto show = [&](bool guard) {
        QProcess p;
        p.setWorkingDirectory(f.repo);
        p.setProcessEnvironment(f.env());
        p.setStandardInputFile(QProcess::nullDevice());
        const QStringList args{"show", "HEAD:f.txt"};
        if (guard) HostExec::start(p, QStringLiteral("git"), args);
        else p.start(QStringLiteral("git"), args);
        EXPECT_TRUE(p.waitForFinished(20000));
        EXPECT_NE(p.exitCode(), 0) << "the object is still there";
    };
    EXPECT_FALSE(f.ranDuring([&] { show(true); }));
    EXPECT_TRUE(f.ranDuring([&] { show(false); })) << "the fixture is no threat";
}

// INV-6 — git does not run when the lookup fails.
TEST(GitConfigSafety, Inv6NoAnswerMeansNoGit) {
    Fixture f;
    const QString bin = f.tmp.filePath(QStringLiteral("bin"));
    writeFile(bin + QStringLiteral("/git"),
              "#!/bin/sh\n[ \"$1\" = config ] && exit 3\necho ran >> '" + f.marker.toUtf8() + "'\n");
    QFile::setPermissions(bin + QStringLiteral("/git"), QFile::ReadOwner | QFile::ExeOwner);
    QProcessEnvironment env = f.env();
    env.insert(QStringLiteral("PATH"), bin + QLatin1Char(':') + env.value(QStringLiteral("PATH")));
    QProcess p;
    p.setProcessEnvironment(env);
    EXPECT_FALSE(f.ranDuring([&] {
        HostExec::start(p, QStringLiteral("git"), {QStringLiteral("status")});
        ASSERT_TRUE(p.waitForFinished(20000));
    }));
    EXPECT_NE(p.exitCode(), 0);
}

// INV-3
TEST(GitConfigSafety, Inv3GlobalFilterStillRuns) {
    if (QStandardPaths::findExecutable(QStringLiteral("git")).isEmpty()) GTEST_SKIP() << "no git";
    Fixture f;
    f.git(f.repo, {"config", "--global", "filter.x.clean", f.program});
    f.attribute("* filter=x\n");
    EXPECT_TRUE(f.ranDuring([&] { f.guarded({"diff"}); }));
}

// INV-4
TEST(GitConfigSafety, Inv4ArgumentsKeepTheirMeaning) {
    EXPECT_EQ(GitSafety::safeArgs({"-C", "/r", "-c", "a.b=c", "--no-pager", "diff", "--ext-diff", "HEAD"}),
              (QStringList{"-C", "/r", "-c", "a.b=c", "--no-pager", "diff", "--no-ext-diff",
                           "--no-textconv", "--ignore-submodules=dirty", "--ext-diff", "HEAD"}));
    EXPECT_EQ(GitSafety::safeArgs({"status", "-b"}),
              (QStringList{"status", "--ignore-submodules=dirty", "-b"}));
    EXPECT_EQ(GitSafety::safeArgs({"rev-parse", "HEAD"}), (QStringList{"rev-parse", "HEAD"}));
    EXPECT_EQ(GitSafety::safeArgs({"--version"}), QStringList{"--version"});

    Fixture f;
    EXPECT_EQ(f.guarded({"rev-parse", "--git-path", "hooks"}), ".git/hooks\n");
    f.git(f.repo, {"config", "core.hooksPath", "mine"});
    EXPECT_EQ(f.guarded({"config", "core.hooksPath"}), "mine\n");
    EXPECT_EQ(f.guarded({"diff", "--numstat"}), "1\t1\tf.txt\n");
    EXPECT_EQ(f.guarded({"status", "--porcelain"}), " M f.txt\n");
}

// INV-5
TEST(GitConfigSafety, Inv5NoSourceStartsGitDirectly) {
    static const QRegularExpression bare(
        QStringLiteral(R"re((\.|->)start\(\s*(QStringLiteral\()?"git")re"));
    int files = 0;
    QDirIterator it(QStringLiteral(ANTS_SOURCE_DIR "/src"),
                    {QStringLiteral("*.cpp"), QStringLiteral("*.h")}, QDir::Files,
                    QDirIterator::Subdirectories);
    while (it.hasNext()) {
        QFile file(it.next());
        ASSERT_TRUE(file.open(QIODevice::ReadOnly));
        EXPECT_FALSE(bare.match(QString::fromUtf8(file.readAll())).hasMatch())
            << qPrintable(file.fileName()) << " starts git without HostExec::start";
        ++files;
    }
    EXPECT_GT(files, 100);
}
