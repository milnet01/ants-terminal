// Feature-conformance test for ANTS-7160: a whole-tree rename sweep skips
// vendored files unless asked, and says it did.
// Contract: tests/features/git_state_vendored/spec.md

#include <gtest/gtest.h>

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

bool put(const QString &root, const QString &rel, const QByteArray &text) {
    const QString path = QDir(root).filePath(rel);
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    return f.open(QIODevice::WriteOnly) && f.write(text) == text.size();
}

// A repository with old_name in src/a.cpp and third_party/b.c, both
// tracked; .gitattributes gets `attributes`.
bool makeRepo(const QString &root, const QByteArray &attributes) {
    return git(root, {QStringLiteral("init"), QStringLiteral("-q")})
        && put(root, QStringLiteral(".gitattributes"), attributes)
        && put(root, QStringLiteral("src/a.cpp"), "old_name();\n")
        && put(root, QStringLiteral("third_party/b.c"), "old_name();\n")
        && git(root, {QStringLiteral("add"), QStringLiteral("-A")});
}

QJsonObject sweep(const QString &root, QJsonObject args) {
    RemoteControl rc(nullptr);
    args[QStringLiteral("op")] = QStringLiteral("rename_sweep");
    args[QStringLiteral("old")] = QStringLiteral("old_name");
    args[QStringLiteral("caller_cwd")] = root;
    return rc.cmdGitState(args).object();
}

QSet<QString> hitPaths(const QJsonObject &env) {
    QSet<QString> out;
    for (const auto &v : env.value(QStringLiteral("hits")).toArray())
        out.insert(v.toObject().value(QStringLiteral("path")).toString());
    return out;
}

const QByteArray kVendored = "third_party/** linguist-vendored\n";
const QSet<QString> kBoth{QStringLiteral("src/a.cpp"),
                          QStringLiteral("third_party/b.c")};

}  // namespace

// VEN-1
TEST(GitStateVendored, WholeTreeSweepSkipsVendoredAndSaysSo) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(makeRepo(tmp.path(), kVendored));
    const QJsonObject env = sweep(tmp.path(), {});
    const std::string dump = QJsonDocument(env).toJson().toStdString();
    ASSERT_TRUE(env.value(QStringLiteral("ok")).toBool()) << dump;
    EXPECT_EQ(QSet<QString>{QStringLiteral("src/a.cpp")}, hitPaths(env)) << dump;
    ASSERT_TRUE(env.value(QStringLiteral("vendored_skipped")).isBool()) << dump;
    EXPECT_TRUE(env.value(QStringLiteral("vendored_skipped")).toBool()) << dump;
    EXPECT_TRUE(env.value(QStringLiteral("vendored_hint")).toString()
                    .contains(QStringLiteral("include_vendored"))) << dump;
}

// VEN-2
TEST(GitStateVendored, IncludeVendoredSearchesThem) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(makeRepo(tmp.path(), kVendored));
    const QJsonObject env = sweep(tmp.path(),
        {{QStringLiteral("include_vendored"), true}});
    const std::string dump = QJsonDocument(env).toJson().toStdString();
    ASSERT_TRUE(env.value(QStringLiteral("ok")).toBool()) << dump;
    EXPECT_EQ(kBoth, hitPaths(env)) << dump;
    EXPECT_FALSE(env.contains(QStringLiteral("vendored_skipped"))) << dump;
}

// VEN-3
TEST(GitStateVendored, NamedPathsAreSearchedAsGiven) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(makeRepo(tmp.path(), kVendored));
    const QJsonObject env = sweep(tmp.path(),
        {{QStringLiteral("paths"),
          QJsonArray{QStringLiteral("src"), QStringLiteral("third_party")}}});
    const std::string dump = QJsonDocument(env).toJson().toStdString();
    ASSERT_TRUE(env.value(QStringLiteral("ok")).toBool()) << dump;
    EXPECT_EQ(kBoth, hitPaths(env)) << dump;
    EXPECT_FALSE(env.contains(QStringLiteral("vendored_skipped"))) << dump;
}

// VEN-4
TEST(GitStateVendored, NothingVendoredSaysNothing) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(makeRepo(tmp.path(), "*.c text\n"));
    const QJsonObject env = sweep(tmp.path(), {});
    const std::string dump = QJsonDocument(env).toJson().toStdString();
    ASSERT_TRUE(env.value(QStringLiteral("ok")).toBool()) << dump;
    EXPECT_EQ(kBoth, hitPaths(env)) << dump;
    EXPECT_FALSE(env.contains(QStringLiteral("vendored_skipped"))) << dump;
}
