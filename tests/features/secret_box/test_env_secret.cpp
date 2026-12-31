// Feature-conformance test for EnvSecret, the file half of request_secret:
// INV-2 to INV-6 of docs/specs/ANTS-7223-secret-box.md, real git and a real sh.

#include "envsecret.h"

#include "../../_support/scoped_umask.h"

#include <gtest/gtest.h>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QStandardPaths>
#include <QTemporaryDir>

#include <algorithm>
#include <utility>

#include <sys/stat.h>
#include <unistd.h>

namespace {

struct Folder {
    QTemporaryDir dir;
    QString root = QFileInfo(dir.path()).canonicalFilePath();

    QString path(const QString &rel) const { return root + '/' + rel; }
    void put(const QString &rel, const QByteArray &bytes) const {
        QDir(root).mkpath(QFileInfo(rel).path());
        QFile f(path(rel));
        ASSERT_TRUE(f.open(QIODevice::WriteOnly));
        f.write(bytes);
    }
    QByteArray get(const QString &rel) const {
        QFile f(path(rel));
        return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray("<none>");
    }
    QByteArray git(const QStringList &args, const QString &in = {}) const {
        QProcess p;
        p.setWorkingDirectory(path(in));
        p.start("git", QStringList{"-c", "user.name=t", "-c", "user.email=t@example.invalid"} + args);
        p.waitForFinished();
        EXPECT_EQ(p.exitCode(), 0) << p.readAllStandardError().toStdString();
        return p.readAllStandardOutput();
    }
    struct stat about(const QString &rel) const {
        struct stat st {};
        ::stat(QFile::encodeName(path(rel)).constData(), &st);
        return st;
    }
    mode_t mode(const QString &rel) const { return about(rel).st_mode & 0777; }
    EnvSecret::Result store(const QString &value, const QString &file = ".env") const {
        return EnvSecret::store(root, file, "KEY", value);
    }
};

struct Repository : Folder {
    Repository() { git({"init", "-q"}); }
};

// While alive, `git` is a script holding `body`; $GIT is the real one.
class FakeGit {
public:
    explicit FakeGit(const Folder &p, const QByteArray &body) : m_path(qgetenv("PATH")) {
        const QByteArray real = QStandardPaths::findExecutable("git").toLocal8Bit();
        p.put("bin/git", "#!/bin/sh\nGIT=" + real + "\n" + body + "\n");
        QFile::setPermissions(p.path("bin/git"), QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        qputenv("PATH", QFile::encodeName(p.path("bin")) + ':' + m_path);
    }
    ~FakeGit() { qputenv("PATH", m_path); }
    Q_DISABLE_COPY_MOVE(FakeGit)

private:
    const QByteArray m_path;
};

#define EXPECT_CODE(result, want) EXPECT_EQ((result).code.toStdString(), std::string(want))

}  // namespace

TEST(EnvSecret, Inv2AFreshRepositoryIgnoresTheFileFirst) {
    Repository p;
    p.put(".gitignore", "build/");
    const auto r = p.store("v1");
    EXPECT_CODE(r, "");
    EXPECT_TRUE(r.gitignoreAdded);
    EXPECT_FALSE(r.replaced);
    EXPECT_EQ(p.get(".env"), "KEY=v1\n");
    EXPECT_EQ(p.get(".gitignore"), "build/\n/.env\n");
    EXPECT_FALSE(p.git({"status", "--porcelain"}).contains(".env"));

    const auto again = p.store("v2");
    EXPECT_FALSE(again.gitignoreAdded);
    EXPECT_TRUE(again.replaced);
    EXPECT_EQ(p.get(".gitignore"), "build/\n/.env\n");
}

TEST(EnvSecret, Inv2ANameWithPatternCharactersIsIgnoredLiterally) {
    Repository p;
    p.put("a[1]/x", "");
    EXPECT_CODE(p.store("v", "a[1]/.env"), "");
    EXPECT_EQ(p.get(".gitignore"), "/a\\[1]/.env\n");
}

TEST(EnvSecret, Inv2ATrackedFileIsRefused) {
    Repository p;
    p.put(".env", "KEY=old\n");
    p.git({"add", ".env"});
    EXPECT_CODE(EnvSecret::check(p.root, ".env", "KEY"), "file_tracked");
    EXPECT_CODE(p.store("new"), "file_tracked");
    EXPECT_EQ(p.get(".env"), "KEY=old\n");
}

TEST(EnvSecret, Inv2ACloneBelowTheProjectKeepsItsOwnRules) {
    Folder p;
    QDir(p.root).mkpath("clone/deep");
    p.git({"init", "-q"}, "clone");
    EXPECT_CODE(p.store("v", "clone/deep/.env"), "");
    EXPECT_EQ(p.get("clone/.gitignore"), "/deep/.env\n");
    EXPECT_FALSE(QFileInfo::exists(p.path(".gitignore")));

    p.put("clone/.env", "KEY=old\n");
    p.git({"add", "-f", ".env"}, "clone");
    EXPECT_CODE(p.store("new", "clone/.env"), "file_tracked");
    EXPECT_EQ(p.get("clone/.env"), "KEY=old\n");
}

TEST(EnvSecret, Inv2WithNoRepositoryNoGitignoreIsMade) {
    Folder p;
    const auto r = p.store("v");
    EXPECT_CODE(r, "");
    EXPECT_FALSE(r.gitignoreAdded);
    EXPECT_FALSE(QFileInfo::exists(p.path(".gitignore")));

    ASSERT_TRUE(QDir(p.root).mkpath(".git"));
    EXPECT_CODE(p.store("w"), "");
    EXPECT_FALSE(QFileInfo::exists(p.path(".gitignore")));
    EXPECT_EQ(p.get(".env"), "KEY=w\n");
}

TEST(EnvSecret, Inv2ARuleThatWinsOverOursStopsTheSave) {
    Repository p;
    p.put("sub/.gitignore", "!.env\n");
    EXPECT_CODE(p.store("v", "sub/.env"), "gitignore_failed");
    EXPECT_FALSE(QFileInfo::exists(p.path(".gitignore")));
    EXPECT_FALSE(QFileInfo::exists(p.path("sub/.env")));

    p.put(".gitignore", "build/");
    EXPECT_CODE(p.store("v", "sub/.env"), "gitignore_failed");
    EXPECT_EQ(p.get(".gitignore"), "build/");
}

TEST(EnvSecret, Inv2AGitThatFailsStopsTheSave) {
    Repository p;
    // The second answers "not tracked", then dies when asked what is ignored.
    for (const char *body : {"exit 128", "case \"$*\" in *ls-files*) exit 1 ;; esac; kill -9 $$"}) {
        const FakeGit git(p, body);
        EXPECT_CODE(p.store("v"), "git_failed") << body;
        EXPECT_FALSE(QFileInfo::exists(p.path(".env")));
        EXPECT_FALSE(QFileInfo::exists(p.path(".gitignore")));
    }
}

// What git takes its time over must not be undone, nor a link followed.
TEST(EnvSecret, Inv4AnEditMadeWhileGitRunsIsKept) {
    Repository p;
    {
        const FakeGit git(p, "case \"$*\" in *check-ignore*) echo OTHER=1 > .env ;; esac; exec \"$GIT\" \"$@\"");
        EXPECT_CODE(p.store("v"), "");
    }
    EXPECT_EQ(p.get(".env"), "OTHER=1\nKEY=v\n");

    Repository q;
    Folder other;
    other.put("target", "A=1\n");
    const FakeGit git(q, "case \"$*\" in *check-ignore*) ln -sf '" + QFile::encodeName(other.path("target"))
                             + "' .env ;; esac; exec \"$GIT\" \"$@\"");
    const auto r = q.store("v");
    EXPECT_CODE(r, "file_unusable");
    EXPECT_TRUE(r.gitignoreAdded) << "the line stays, so it must be told";
    EXPECT_EQ(other.get("target"), "A=1\n");
}

TEST(EnvSecret, Inv3NothingIsWrittenOutsideTheProject) {
    Folder p, other;
    QFile::link(other.root, p.path("out"));
    for (const QString &file : {QString("../.env"), other.path(".env"), QString("out/.env"),
                                QString("missing/.env")}) {
        EXPECT_CODE(EnvSecret::check(p.root, file, "KEY"), "bad_path") << file.toStdString();
        EXPECT_CODE(p.store("v", file), "bad_path") << file.toStdString();
    }
    EXPECT_FALSE(QFileInfo::exists(other.path(".env")));
}

TEST(EnvSecret, Inv3OnlyAnEnvFileIsWritten) {
    Folder p;
    p.put("src/x", "");
    for (const char *file : {"src/main.cpp", ".env.example", ".env.local.sample", ".environment", ".env.",
                             "a.env", ".env\n", ""})
        EXPECT_CODE(p.store("v", QString::fromLatin1(file)), "bad_args") << file;
    for (const char *file : {".env", ".env.local", "src/.env.my-app.dev"})
        EXPECT_TRUE(EnvSecret::fileNameOk(QString::fromLatin1(file))) << file;
}

TEST(EnvSecret, Inv3ALinkIsNotFollowed) {
    Repository p;
    Folder other;
    other.put("target", "A=1\n");
    QFile::link(other.path("target"), p.path(".env"));
    EXPECT_CODE(EnvSecret::check(p.root, ".env", "KEY"), "file_unusable");
    EXPECT_CODE(p.store("v"), "file_unusable");
    QFile::remove(p.path(".env"));
    QFile::link(other.path("target"), p.path(".gitignore"));
    EXPECT_CODE(p.store("v"), "gitignore_failed");
    EXPECT_EQ(other.get("target"), "A=1\n");
    EXPECT_FALSE(QFileInfo::exists(p.path(".env")));
}

TEST(EnvSecret, AFileThatIsNoTextIsRefused) {
    Folder p;
    p.put(".env", QByteArray("A=\0\n", 5));
    EXPECT_CODE(p.store("v"), "file_unusable");
    p.put(".env", QByteArray(1024 * 1024 + 1, 'a'));
    EXPECT_CODE(p.store("v"), "file_unusable");
}

TEST(EnvSecret, Inv4OnlyTheNamesOwnLinesChange) {
    Folder p;
    p.put(".env", "# don't touch\r\nOTHER=1\r\nKEY=a # why\r\nMY_KEY=x\r\n  export KEY=\"b c\"\r\nKEY2=y");
    const auto r = p.store("new");
    EXPECT_CODE(r, "");
    EXPECT_TRUE(r.replaced);
    EXPECT_EQ(p.get(".env"),
              "# don't touch\r\nOTHER=1\r\nKEY=new # why\r\nMY_KEY=x\r\n  export KEY=new\r\nKEY2=y");

    p.put(".env", "A=1\r\nB=2");
    EXPECT_CODE(p.store("new"), "");
    EXPECT_EQ(p.get(".env"), "A=1\r\nB=2\r\nKEY=new\r\n");
}

TEST(EnvSecret, Inv4AValueOverSeveralLinesIsLeftAlone) {
    Folder p;
    for (const char *text :
         {"KEY=1\nCERT=\"a\nb\"\n", "A='open\n", "KEY=a\\\nb\n", "KEY=1 OTHER=2\n", "KEY=1;OTHER=2\n",
          "KEY=1 ; export OTHER=2\n", "KEY=1 && OTHER=2\n", "export KEY=1 B OTHER=3\n", "KEY='1' OTHER=2\n",
          "OTHER=1 KEY=2\n", "A=1;KEY=2\n"}) {
        p.put(".env", text);
        EXPECT_CODE(EnvSecret::check(p.root, ".env", "KEY"), "file_unusable") << text;
        EXPECT_CODE(p.store("v"), "file_unusable") << text;
        EXPECT_EQ(p.get(".env"), text);
    }
    for (const auto &[before, after] : {std::pair{"KEY=my pass # note\n", "KEY=v # note\n"},
                                        std::pair{"KEY=\"a;B=1 # no\"\t# yes\n", "KEY=v\t# yes\n"},
                                        std::pair{"KEY=a#b\n", "KEY=v\n"}, std::pair{"KEY=\n", "KEY=v\n"}}) {
        p.put(".env", before);
        EXPECT_CODE(p.store("v"), "") << before;
        EXPECT_EQ(p.get(".env"), after);
    }
    // Whole, and the name is not in it: a new line at the end is safe.
    p.put(".env", "CERT=\"a\nKEY=inside\nb\"\n");
    const auto r = p.store("v");
    EXPECT_CODE(r, "");
    EXPECT_FALSE(r.replaced);
    EXPECT_EQ(p.get(".env"), "CERT=\"a\nKEY=inside\nb\"\nKEY=v\n");
}

TEST(EnvSecret, Inv5TheShellReadsBackWhatWasTyped) {
    Folder p;
    for (const char *typed : {"plain-1.2_3", "two words", "a#b", "a #b", "$HOME", "`id`", "say \"hi\"", "don't",
                              "back\\slash", "caf\xc3\xa9 \xe2\x82\xac", "a;b&c|d>e(f)*?~!", "x=y"}) {
        EXPECT_CODE(p.store("  " + QString::fromUtf8(typed) + "\n"), "") << typed;
        QProcess sh;
        sh.setWorkingDirectory(p.root);
        sh.start("sh", {"-c", "set -a; . ./.env; set +a; exec printenv KEY"});
        sh.waitForFinished();
        EXPECT_EQ(sh.readAllStandardOutput(), QByteArray(typed) + '\n');
    }
}

TEST(EnvSecret, Inv5AnUnusableValueWritesNothing) {
    Folder p;
    for (const QString &typed : {QString(), QString("  \n"), QString("a\nb"), QString("a\tb"), QString("it's $5"),
                                 QString("a'\"b"), QString("a\\\\b"), QString("end\\"),
                                 QString(EnvSecret::kMaxValueChars, 'x')}) {
        EXPECT_FALSE(EnvSecret::valueProblem(typed).isEmpty()) << typed.left(20).toStdString();
        EXPECT_CODE(p.store(typed), "bad_args");
    }
    EXPECT_FALSE(QFileInfo::exists(p.path(".env")));
}

TEST(EnvSecret, Inv6ANewFileIsTheOwnersOnly) {
    const ants_test::ScopedUmask um(0022);
    Folder p;
    EXPECT_CODE(p.store("v"), "");
    EXPECT_EQ(p.mode(".env"), mode_t(0600));
    p.put(".env.local", "A=1\n");
    ASSERT_EQ(::chmod(QFile::encodeName(p.path(".env.local")).constData(), 0640), 0);
    EXPECT_CODE(p.store("v", ".env.local"), "");
    EXPECT_EQ(p.mode(".env.local"), mode_t(0640));
}

TEST(EnvSecret, Inv6AnExistingFileKeepsItsGroup) {
    gid_t groups[256];
    const int n = ::getgroups(256, groups);
    const gid_t *const other = std::find_if(groups, groups + std::max(n, 0), [](gid_t g) { return g != ::getegid(); });
    if (other == groups + std::max(n, 0)) GTEST_SKIP() << "this user has one group";
    Folder p;
    p.put(".env", "A=1\n");
    if (::chown(QFile::encodeName(p.path(".env")).constData(), uid_t(-1), *other) != 0)
        GTEST_SKIP() << "the group cannot be given";
    EXPECT_CODE(p.store("v"), "");
    EXPECT_EQ(p.about(".env").st_gid, *other);
}

TEST(EnvSecret, Inv8TextBecomesOnePlainLine) {
    EXPECT_EQ(EnvSecret::oneLine(QString::fromUtf8(" <b>x</b>\n\xe2\x80\xaey\xe2\x80\xa8z\xf0\x9f\x94\x91 ")),
              QString::fromUtf8("<b>x</b>  y z\xf0\x9f\x94\x91"));
}
