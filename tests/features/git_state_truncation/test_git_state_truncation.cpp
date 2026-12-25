// Feature-conformance test for the ANTS-5098 git_state truncation finding.
// Contract: tests/features/git_state_truncation/spec.md

#include <gtest/gtest.h>

#include "gitwrap.h"
#include "remotecontrol.h"

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QSet>
#include <QStandardPaths>
#include <QTemporaryDir>

namespace {

bool git(const QString &cwd, const QStringList &args) {
    QProcess p;
    p.setWorkingDirectory(cwd);
    p.start(QStandardPaths::findExecutable(QStringLiteral("git")), args);
    return p.waitForFinished(120000) && p.exitCode() == 0;
}

// Enough long-named files that one line each passes GitWrap's stdout cap.
QSet<QString> seed(const QString &root) {
    const QString stem(100, QLatin1Char('x'));
    QSet<QString> names;
    int bytes = 0;
    for (int i = 0; bytes < GitWrap::kStdoutCapBytes * 3 / 2; ++i) {
        const QString name = QStringLiteral("%1-%2.txt").arg(stem).arg(i, 6, 10, QLatin1Char('0'));
        QFile f(QDir(root).filePath(name));
        if (!f.open(QIODevice::WriteOnly)) { ADD_FAILURE() << "cannot write " << name.toStdString(); break; }
        f.write("x\n");
        names.insert(name);
        bytes += int(name.size()) + 8;
    }
    return names;
}

QJsonObject gitState(const QString &root, const QJsonObject &args) {
    RemoteControl rc(nullptr);
    QJsonObject req = args;
    req[QStringLiteral("caller_cwd")] = root;
    return rc.cmdGitState(req).object();
}

void expectWholePaths(const QJsonObject &env, const QSet<QString> &names) {
    const QJsonArray files = env.value(QStringLiteral("files")).toArray();
    ASSERT_FALSE(files.isEmpty());
    EXPECT_LT(files.size(), names.size()) << "the read was meant to pass the cap";
    for (const auto &v : files) {
        const QString p = v.toObject().value(QStringLiteral("path")).toString();
        EXPECT_TRUE(names.contains(p)) << "a cut path was emitted: " << p.toStdString();
    }
}

// Runs git_state in a fresh repository under `tmpPath` with a stand-in `git`
// first on PATH. On a call naming `sub` it runs `printf <printfArgs>`, then
// stalls past the wall budget; every other call goes to the real git, so the
// handler's own setup calls still work. Each run takes the budget, whatever
// the machine's speed.
QJsonObject gitStateStalledOn(const QString &tmpPath, const QString &sub,
                              const QString &printfArgs, const QJsonObject &args) {
    const QString root = tmpPath + QStringLiteral("/repo");
    const QString realGit = QStandardPaths::findExecutable(QStringLiteral("git"));
    const QString shimDir = tmpPath + QStringLiteral("/bin");
    QFile shim(shimDir + QStringLiteral("/git"));
    if (realGit.isEmpty() || !QDir().mkpath(root) || !QDir().mkpath(shimDir)
        || !git(root, {QStringLiteral("init"), QStringLiteral("-q")})
        || !shim.open(QIODevice::WriteOnly)) {
        ADD_FAILURE() << "cannot set up the repository or the stand-in git";
        return {};
    }
    shim.write(QStringLiteral(
        "#!/bin/sh\n"
        "for a in \"$@\"; do [ \"$a\" = %1 ] && { printf %2; exec sleep 30; }; done\n"
        "exec '%3' \"$@\"\n").arg(sub, printfArgs, realGit).toUtf8());
    shim.close();
    if (!shim.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner |
                             QFileDevice::ExeOwner)) {
        ADD_FAILURE() << "cannot make the stand-in git executable";
        return {};
    }
    const QByteArray oldPath = qgetenv("PATH");
    qputenv("PATH", shimDir.toUtf8() + ':' + oldPath);
    const QJsonObject env = gitState(root, args);
    qputenv("PATH", oldPath);
    return env;
}

}  // namespace

// ANTS-7202 — op:"log" takes `limit` as another name for `n`.
TEST(GitStateTruncation, Ants7202LogTakesLimitForN) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = tmp.path();
    ASSERT_TRUE(git(root, {QStringLiteral("init"), QStringLiteral("-q")}));
    for (int i = 0; i < 3; ++i)
        ASSERT_TRUE(git(root, {QStringLiteral("-c"), QStringLiteral("user.name=t"),
                               QStringLiteral("-c"), QStringLiteral("user.email=t@example.invalid"),
                               QStringLiteral("-c"), QStringLiteral("commit.gpgsign=false"),
                               QStringLiteral("-c"), QStringLiteral("core.hooksPath=/dev/null"),
                               QStringLiteral("commit"), QStringLiteral("-q"),
                               QStringLiteral("--allow-empty"), QStringLiteral("-m"),
                               QStringLiteral("commit %1").arg(i)}));
    const auto log = [&root](QJsonObject args) {
        args[QStringLiteral("op")] = QStringLiteral("log");
        return gitState(root, args);
    };
    const auto rows = [&log](const QJsonObject &args) {
        return log(args).value(QStringLiteral("commits")).toArray().size();
    };
    EXPECT_EQ(rows({}), 3);
    EXPECT_EQ(rows({{QStringLiteral("n"), 2}}), 2);
    EXPECT_EQ(rows({{QStringLiteral("limit"), 2}}), 2);

    const QJsonObject both = log({{QStringLiteral("n"), 1}, {QStringLiteral("limit"), 2}});
    EXPECT_EQ(both.value(QStringLiteral("code")).toString(), QStringLiteral("bad_op_combo"));
    EXPECT_EQ(both.value(QStringLiteral("supplied")).toArray(), (QJsonArray{"n", "limit"}));
}

// ANTS-6167 — a log walk cut off at the wall budget says what to try next.
TEST(GitStateTruncation, Ants6167LogTimeoutNamesTheNextStep) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QJsonObject env = gitStateStalledOn(
        tmp.path(), QStringLiteral("log"), QStringLiteral("''"),
        {{QStringLiteral("op"), QStringLiteral("log")},
         {QStringLiteral("grep"), QStringLiteral("x")}});

    const std::string dump = QJsonDocument(env).toJson().toStdString();
    ASSERT_FALSE(env.value(QStringLiteral("ok")).toBool(true)) << dump;
    EXPECT_EQ(QStringLiteral("git_failed"), env.value(QStringLiteral("code")).toString()) << dump;
    ASSERT_TRUE(env.value(QStringLiteral("hint")).isString())
        << "a timed-out log names no next step:\n" << dump;
    EXPECT_TRUE(env.value(QStringLiteral("hint")).toString().contains(QStringLiteral("`path`")))
        << dump;
}

// ANTS-6835 — a rename sweep cut off at the wall budget returns the whole
// hits git printed before it stopped, drops the hit it was cutting, and names
// the next step, where it used to refuse with nothing.
TEST(GitStateTruncation, Ants6835SweepTimeoutKeepsWholeHits) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    // `git grep -n -z` output: one whole hit, then half of a second. The
    // line numbers go in as printf arguments, so no digit follows a `\000`.
    const QJsonObject env = gitStateStalledOn(
        tmp.path(), QStringLiteral("grep"),
        QStringLiteral("'a.txt\\000%s\\000call old_name();\\nb.txt\\000%s\\000old_na' 7 9"),
        {{QStringLiteral("op"), QStringLiteral("rename_sweep")},
         {QStringLiteral("old"), QStringLiteral("old_name")}});

    const std::string dump = QJsonDocument(env).toJson().toStdString();
    ASSERT_TRUE(env.value(QStringLiteral("ok")).toBool()) << dump;
    EXPECT_TRUE(env.value(QStringLiteral("timed_out")).toBool()) << dump;
    EXPECT_TRUE(env.value(QStringLiteral("truncated")).toBool()) << dump;
    const QJsonArray hits = env.value(QStringLiteral("hits")).toArray();
    ASSERT_EQ(1, hits.size()) << dump;
    EXPECT_EQ(QStringLiteral("a.txt"),
              hits.at(0).toObject().value(QStringLiteral("path")).toString());
    EXPECT_EQ(7, hits.at(0).toObject().value(QStringLiteral("line")).toInt());
    EXPECT_TRUE(env.value(QStringLiteral("hint")).toString().contains(QStringLiteral("`path`")))
        << dump;
}

TEST(GitStateTruncation, StatusAndNumstatSayTheyWereCut) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = tmp.path();
    ASSERT_TRUE(git(root, {QStringLiteral("init"), QStringLiteral("-q")}));
    const QSet<QString> names = seed(root);

    // INV-1 — status, every file untracked.
    const QJsonObject st = gitState(root, {{QStringLiteral("op"), QStringLiteral("status")}});
    ASSERT_TRUE(st.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(st).toJson().toStdString();
    EXPECT_TRUE(st.value(QStringLiteral("truncated")).toBool());
    expectWholePaths(st, names);

    // INV-2 — numstat over the staged files.
    ASSERT_TRUE(git(root, {QStringLiteral("add"), QStringLiteral("-A")}));
    const QJsonObject df = gitState(root, {{QStringLiteral("op"), QStringLiteral("diff")},
                                           {QStringLiteral("staged"), true}});
    ASSERT_TRUE(df.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(df).toJson().left(2000).toStdString();
    EXPECT_TRUE(df.value(QStringLiteral("truncated")).toBool());
    expectWholePaths(df, names);
    EXPECT_EQ(df.value(QStringLiteral("totals")).toObject().value(QStringLiteral("files")).toInt(),
              df.value(QStringLiteral("files")).toArray().size());
}

// ANTS-6269 — a capped commit body never ends in half a character. The body
// puts a two-byte character across the cap's cut.
TEST(GitStateTruncation, Ants6269LogBodyCutKeepsWholeCharacters) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = tmp.path();
    ASSERT_TRUE(git(root, {QStringLiteral("init"), QStringLiteral("-q")}));
    const QString body = QString(1022, QLatin1Char('a')) + QChar(0xE9) + QString(200, QLatin1Char('b'));
    ASSERT_TRUE(git(root, {QStringLiteral("-c"), QStringLiteral("user.name=T"),
                           QStringLiteral("-c"), QStringLiteral("user.email=t@example.invalid"),
                           QStringLiteral("commit"), QStringLiteral("-q"), QStringLiteral("--allow-empty"),
                           QStringLiteral("-m"), QStringLiteral("Subject"),
                           QStringLiteral("-m"), body}));
    const QJsonObject env = gitState(root, {{QStringLiteral("op"), QStringLiteral("log")},
                                            {QStringLiteral("body"), true},
                                            {QStringLiteral("n"), 1}});
    ASSERT_TRUE(env.value(QStringLiteral("ok")).toBool()) << QJsonDocument(env).toJson().toStdString();
    const QString got = env.value(QStringLiteral("commits")).toArray().at(0).toObject()
                            .value(QStringLiteral("body")).toString();
    ASSERT_TRUE(got.endsWith(QChar(0x2026))) << "the body was not capped";
    EXPECT_FALSE(got.contains(QChar(0xFFFD)))
        << "the cut split a character: " << got.right(8).toStdString();
}

// ANTS-7279 — a capped body, ellipsis included, stays within the 1 KiB cap
// (ANTS-1250 INV-3): the ellipsis is three bytes of UTF-8.
TEST(GitStateTruncation, Ants7279LogBodyCapCountsTheEllipsis) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = tmp.path();
    ASSERT_TRUE(git(root, {QStringLiteral("init"), QStringLiteral("-q")}));
    ASSERT_TRUE(git(root, {QStringLiteral("-c"), QStringLiteral("user.name=T"),
                           QStringLiteral("-c"), QStringLiteral("user.email=t@example.invalid"),
                           QStringLiteral("commit"), QStringLiteral("-q"), QStringLiteral("--allow-empty"),
                           QStringLiteral("-m"), QStringLiteral("Subject"),
                           QStringLiteral("-m"), QString(2000, QLatin1Char('a'))}));
    const QJsonObject env = gitState(root, {{QStringLiteral("op"), QStringLiteral("log")},
                                            {QStringLiteral("body"), true},
                                            {QStringLiteral("n"), 1}});
    ASSERT_TRUE(env.value(QStringLiteral("ok")).toBool()) << QJsonDocument(env).toJson().toStdString();
    const QString got = env.value(QStringLiteral("commits")).toArray().at(0).toObject()
                            .value(QStringLiteral("body")).toString();
    ASSERT_TRUE(got.endsWith(QChar(0x2026))) << "the body was not capped";
    EXPECT_LE(got.toUtf8().size(), 1024);
}

// INV-6 (ANTS-8092) — diff and log stat name a renamed file by its new path, and
// an accented or quoted name as it is on disk.
TEST(GitStateTruncation, Ants8092PathsAreTheFilesOwn) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = tmp.path();
    const QString odd = QString::fromUtf8("caf\xc3\xa9 \"q\".txt");
    const auto put = [&root](const QString &name, const QByteArray &body) {
        QFile f(QDir(root).filePath(name));
        ASSERT_TRUE(f.open(QIODevice::WriteOnly));
        f.write(body);
    };
    const auto commit = [&root] {
        return git(root, {"add", "-A"})
            && git(root, {"-c", "user.name=T", "-c", "user.email=t@example.invalid",
                          "commit", "-q", "-m", "s"});
    };
    ASSERT_TRUE(git(root, {"init", "-q"}));
    ASSERT_TRUE(QDir(root).mkdir(QStringLiteral("d")));
    put(QStringLiteral("d/a.txt"), "one\ntwo\nthree\nfour\n");
    ASSERT_TRUE(commit());
    ASSERT_TRUE(QFile::rename(root + "/d/a.txt", root + "/d/b.txt"));
    put(odd, "x\n");
    ASSERT_TRUE(commit());

    const QJsonArray diff =
        gitState(root, {{"op", "diff"}, {"range", "HEAD~1..HEAD"}}).value("files").toArray();
    const QJsonArray log = gitState(root, {{"op", "log"}, {"n", 1}, {"stat", true}})
        .value("commits").toArray().at(0).toObject().value("files").toArray();
    for (const QJsonArray &files : {diff, log}) {
        QStringList paths, old;
        for (const auto &v : files) {
            paths << v.toObject().value("path").toString();
            old << v.toObject().value("old_path").toString();
        }
        EXPECT_TRUE(paths.contains(odd)) << paths.join('|').toStdString();
        EXPECT_TRUE(paths.contains(QStringLiteral("d/b.txt"))) << paths.join('|').toStdString();
        EXPECT_TRUE(old.contains(QStringLiteral("d/a.txt"))) << old.join('|').toStdString();
    }
}

// INV-7 (ANTS-8092) — a plain log past the cap says it was cut, and leaves out
// the commit it was cut in.
TEST(GitStateTruncation, Ants8092PlainLogSaysItWasCut) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = tmp.path();
    ASSERT_TRUE(git(root, {"init", "-q"}));
    QFile msg(root + QStringLiteral("/.git/m"));
    ASSERT_TRUE(msg.open(QIODevice::WriteOnly));
    msg.write("subject\n\n" + QByteArray(700 * 1024, 'b') + "\n");
    msg.close();
    for (int i = 0; i < 3; ++i)
        ASSERT_TRUE(git(root, {"-c", "user.name=T", "-c", "user.email=t@example.invalid",
                               "commit", "-q", "--allow-empty", "-F", ".git/m"}));
    const QJsonObject o = gitState(root, {{"op", "log"}, {"n", 10}, {"body", true}});
    EXPECT_TRUE(o.value("truncated").toBool());
    EXPECT_EQ(o.value("commits").toArray().size(), 1);
}

// INV-8 (ANTS-8094) — status names the branch before the first commit, and a
// deleted upstream does not read as "in sync".
TEST(GitStateTruncation, Ants8094UnbornBranchAndGoneUpstream) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString remote = tmp.path() + QStringLiteral("/r.git");
    const QString root = tmp.path() + QStringLiteral("/w");
    ASSERT_TRUE(QDir().mkpath(root));
    ASSERT_TRUE(git(tmp.path(), {"init", "-q", "--bare", remote}));
    ASSERT_TRUE(git(root, {"init", "-q", "-b", "topic"}));
    EXPECT_EQ(gitState(root, {{"op", "status"}}).value("branch").toString(), "topic");

    const auto commit = [&root] {
        return git(root, {"-c", "user.name=T", "-c", "user.email=t@example.invalid",
                          "commit", "-q", "--allow-empty", "-m", "s"});
    };
    ASSERT_TRUE(commit());
    ASSERT_TRUE(git(root, {"remote", "add", "origin", remote}));
    ASSERT_TRUE(git(root, {"push", "-q", "-u", "origin", "topic"}));
    ASSERT_TRUE(commit());
    // With this off, plain git prints "different" in place of the counts.
    ASSERT_TRUE(git(root, {"config", "status.aheadBehind", "false"}));
    QJsonObject o = gitState(root, {{"op", "status"}});
    EXPECT_EQ(o.value("ahead").toInt(), 1);
    EXPECT_FALSE(o.contains("upstream_gone"));

    ASSERT_TRUE(git(root, {"update-ref", "-d", "refs/remotes/origin/topic"}));
    o = gitState(root, {{"op", "status"}});
    EXPECT_EQ(o.value("branch").toString(), "topic");
    EXPECT_EQ(o.value("upstream").toString(), "origin/topic");
    EXPECT_TRUE(o.value("upstream_gone").toBool());
}

// INV-9 (ANTS-8094) — a path argument that names no path refuses. Dropped, it
// would answer for the whole repository.
TEST(GitStateTruncation, Ants8094UnusablePathsRefuse) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(git(tmp.path(), {"init", "-q"}));
    const QList<QJsonObject> bad = {
        {{"paths", QJsonArray{QString()}}}, {{"paths", QJsonArray{7}}},
        {{"paths", QStringLiteral("a.txt")}}, {{"path", 7}}};
    for (QJsonObject args : bad) {
        args["op"] = QStringLiteral("diff");
        const QJsonObject o = gitState(tmp.path(), args);
        EXPECT_FALSE(o.value("ok").toBool()) << QJsonDocument(args).toJson().toStdString();
        EXPECT_EQ(o.value("code").toString(), "bad_args");
    }
}
