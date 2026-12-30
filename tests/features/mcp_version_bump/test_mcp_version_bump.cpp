// ANTS-1108 phase 2 — version_bump. Contract: spec.md beside this file.

#include <gtest/gtest.h>

#include "claudeintegration.h"
#include "remotecontrol.h"
#include "versioncheck.h"

#include <QDate>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSaveFile>
#include <QTemporaryDir>

#include <unistd.h>

#include "../../_support/srcgrep.h"
#include "../../_support/testfiles.h"

namespace {

using ants_test::slurpBytes;
using ants_test::writeFile;

// A project at 1.2.3 whose source is `version.txt`.
class McpVersionBump : public ::testing::Test {
protected:
    void SetUp() override {
        ASSERT_TRUE(tmp.isValid());
        root = QFileInfo(tmp.path()).canonicalFilePath() + "/project";
        put("version.txt", "VERSION 1.2.3\nupstream 1.2.3\n");
        put("pkg/a.spec", "Version: 1.2.3\r\nNote: caf\xe9 11.2.3\n");
        list({entry("version.txt", "VERSION {OLD}", "VERSION {NEW}"),
              entry("pkg/a.spec", "Version: {OLD}", "Version: {NEW}")});
    }
    void put(const QString &rel, const QByteArray &bytes) { ASSERT_TRUE(writeFile(root + '/' + rel, bytes)); }
    QByteArray at(const QString &rel) const { return slurpBytes(root + '/' + rel); }
    static QJsonObject entry(const QString &path, const QString &pattern, const QString &replace) {
        return {{"path", path}, {"pattern", pattern}, {"replace", replace}};
    }
    void list(const QJsonArray &files, QJsonObject extra = {}) {
        extra["version_source"] = "version.txt";
        extra["version_pattern"] = "VERSION ([0-9.]+)";
        extra["files"] = files;
        put(".claude/bump.json", QJsonDocument(extra).toJson());
    }
    QJsonObject bump(const QString &to, bool dry = false) const { return VersionCheck::bump(root, to, dry); }
    // Refuses with `code` and leaves both files alone.
    void refuses(const char *code, const QString &to = "1.2.4") const {
        const QByteArray source = at("version.txt"), spec = at("pkg/a.spec");
        const QJsonObject reply = bump(to);
        EXPECT_FALSE(reply["ok"].toBool());
        EXPECT_EQ(reply["code"].toString().toStdString(), code) << QJsonDocument(reply).toJson().constData();
        EXPECT_EQ(at("version.txt"), source);
        EXPECT_EQ(at("pkg/a.spec"), spec);
    }

    QTemporaryDir tmp;
    QString root;
};

TEST_F(McpVersionBump, ChangesEveryListedPlace) {
    const QByteArray today = QDate::currentDate().toString(Qt::ISODate).toUtf8();
    put("many.txt", "v1.2.3 v1.2.3\n[Unreleased]\n");
    QJsonObject all = entry("many.txt", "v{OLD}", "v{NEW} (was {OLD})");
    all["replace_all"] = true;
    list({entry("version.txt", "VERSION {OLD}", "VERSION {NEW}"),
          entry("pkg/a.spec", "Version: {OLD}", "Version: {NEW}"), all,
          entry("many.txt", "[Unreleased]", "[Unreleased]\n[{NEW}] {TODAY}")});
    QFile::setPermissions(root + "/pkg/a.spec", QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
    const QJsonObject reply = bump("1.10.0");
    ASSERT_TRUE(reply["ok"].toBool()) << QJsonDocument(reply).toJson().constData();
    EXPECT_EQ(reply["from"].toString(), QStringLiteral("1.2.3"));
    EXPECT_EQ(reply["to"].toString(), QStringLiteral("1.10.0"));
    EXPECT_EQ(reply["files"].toArray(), (QJsonArray{"many.txt", "pkg/a.spec", "version.txt"}));
    EXPECT_EQ(at("version.txt"), "VERSION 1.10.0\nupstream 1.2.3\n");
    EXPECT_EQ(at("pkg/a.spec"), "Version: 1.10.0\r\nNote: caf\xe9 11.2.3\n");
    EXPECT_EQ(at("many.txt"), "v1.10.0 (was 1.2.3) v1.10.0 (was 1.2.3)\n[Unreleased]\n[1.10.0] " + today + "\n");
    EXPECT_TRUE(QFileInfo(root + "/pkg/a.spec").isExecutable());
}

TEST_F(McpVersionBump, AllOrNothing) {
    put("pkg/a.spec", "Version: 1.2.2\n");
    refuses("out_of_step");
    EXPECT_EQ(bump("1.2.4")["findings"].toArray().size(), 1);
    put("pkg/a.spec", "nothing\n");
    refuses("out_of_step");
    put("pkg/a.spec", "Version: 1.2.3\nVersion: 1.2.3\n");
    refuses("out_of_step");
    put("pkg/a.spec", "[Unreleased] [Unreleased]\n");
    list({entry("version.txt", "VERSION {OLD}", "VERSION {NEW}"), entry("pkg/a.spec", "[Unreleased]", "x")});
    refuses("out_of_step");

    if (::geteuid() == 0) GTEST_SKIP() << "root can write a read-only folder";
    put("pkg/a.spec", "Version: 1.2.3\n");
    // zz sorts last, so the others are ready to go when it fails.
    put("zz/last.txt", "Version: 1.2.3\n");
    list({entry("version.txt", "VERSION {OLD}", "VERSION {NEW}"),
          entry("pkg/a.spec", "Version: {OLD}", "Version: {NEW}"),
          entry("zz/last.txt", "Version: {OLD}", "Version: {NEW}")});
    QFile::setPermissions(root + "/zz", QFileDevice::ReadOwner | QFileDevice::ExeOwner);
    refuses("write_failed");
    QFile::setPermissions(root + "/zz", QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
    EXPECT_EQ(QDir(root + "/pkg").entryList(QDir::Files), QStringList{"a.spec"}) << "no half-written file left";
}

// The second file fails after the first is in place.
TEST_F(McpVersionBump, PutsBackWhatItChanged) {
    int commits = 0;
    const auto failSecond = [&](QSaveFile &file) { return ++commits == 1 && file.commit(); };
    const QByteArray source = at("version.txt"), spec = at("pkg/a.spec");
    QJsonObject reply = VersionCheck::bump(root, "1.2.4", false, failSecond);
    EXPECT_EQ(commits, 2);
    EXPECT_EQ(reply["code"].toString(), QStringLiteral("write_failed"));
    EXPECT_FALSE(reply.contains("left_changed"));
    EXPECT_EQ(at("pkg/a.spec"), spec);
    EXPECT_EQ(at("version.txt"), source);

    if (::geteuid() == 0) GTEST_SKIP() << "root can write a read-only folder";
    commits = 0;
    const auto locked = [&](QSaveFile &file) {
        if (++commits == 1) return file.commit();
        QFile::setPermissions(root + "/pkg", QFileDevice::ReadOwner | QFileDevice::ExeOwner);
        return false;
    };
    reply = VersionCheck::bump(root, "1.2.4", false, locked);
    QFile::setPermissions(root + "/pkg", QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
    EXPECT_EQ(reply["code"].toString(), QStringLiteral("write_failed"));
    EXPECT_EQ(reply["left_changed"].toArray(), QJsonArray{"pkg/a.spec"});
    EXPECT_TRUE(at("pkg/a.spec").contains("1.2.4"));
}

TEST_F(McpVersionBump, EntriesWorkOnTheFileAsItWas) {
    put("two.txt", "A 1.2.3\nB 1.2.3\n");
    ASSERT_TRUE(QFile::link(root + "/two.txt", root + "/zlink.txt"));
    list({entry("./version.txt", "VERSION {OLD}", "VERSION {NEW}"), entry("two.txt", "A {OLD}", "A {NEW}"),
          entry("./two.txt", "B {OLD}", "B {NEW}")});
    ASSERT_TRUE(bump("1.2.30")["ok"].toBool());
    EXPECT_EQ(at("two.txt"), "A 1.2.30\nB 1.2.30\n");
    EXPECT_EQ(at("version.txt"), "VERSION 1.2.30\nupstream 1.2.3\n");

    list({entry("version.txt", "VERSION {OLD}", "VERSION {NEW}"), entry("two.txt", "A {OLD}", "A {NEW}"),
          entry("zlink.txt", "B {OLD}", "B {NEW}")});
    const QJsonObject reply = bump("1.2.300");
    EXPECT_EQ(reply["files"].toArray(), (QJsonArray{"two.txt", "version.txt"})) << QJsonDocument(reply).toJson().constData();
    EXPECT_EQ(at("two.txt"), "A 1.2.300\nB 1.2.300\n");
    EXPECT_TRUE(QFileInfo(root + "/zlink.txt").isSymLink());

    // The same place twice, and an entry that changes nothing.
    put("version.txt", "VERSION 1.2.3\n");
    put("pkg/a.spec", "Version: 1.2.3\n");
    list({entry("version.txt", "VERSION {OLD}", "VERSION {NEW}"), entry("pkg/a.spec", "Version: {OLD}", "Version: {NEW}"),
          entry("pkg/a.spec", "{OLD}", "{NEW}")});
    refuses("bad_recipe");
    list({entry("version.txt", "VERSION {OLD}", "VERSION {NEW}"), entry("pkg/a.spec", "Version", "Version")});
    EXPECT_EQ(bump("1.2.4")["files"].toArray(), QJsonArray{"version.txt"});
}

TEST_F(McpVersionBump, OnlyForward) {
    for (const char *bad : {"", "1.2", "1.2.4-rc.1", "v1.2.4", "1.2.4\n", "x"}) refuses("bad_args", QString::fromUtf8(bad));
    for (const char *old : {"1.2.3", "1.2.2", "0.9.9"}) refuses("not_newer", QString::fromUtf8(old));
    put("version.txt", "VERSION 1.0.202612301200\n");
    list({entry("version.txt", "VERSION {OLD}", "VERSION {NEW}")});
    refuses("not_newer", "1.0.5");
    EXPECT_TRUE(bump("1.0.202612301300")["ok"].toBool());
    // An early version of a release is not that release.
    for (const char *early : {"1.2.3-rc.1", "1.2.3rc1", "1.2.3.dev0", "1.2.3.1"}) {
        put("version.txt", "VERSION 1.2.3\n");
        put("pkg/a.spec", QByteArray("Version: ") + early + "\n");
        list({entry("version.txt", "VERSION {OLD}", "VERSION {NEW}"), entry("pkg/a.spec", "Version: {OLD}", "Version: {NEW}")});
        refuses("out_of_step");
    }
    put("version.txt", "VERSION 1.2.3-rc.1\n");
    QJsonObject wide{{"version_source", "version.txt"}, {"version_pattern", "VERSION (\\S+)"},
                     {"files", QJsonArray{entry("version.txt", "VERSION {OLD}", "VERSION {NEW}")}}};
    put(".claude/bump.json", QJsonDocument(wide).toJson());
    refuses("version_unreadable", "1.2.4");
}

TEST_F(McpVersionBump, RefusesWhatItCannotFinish) {
    list({entry("pkg/a.spec", "Version: {OLD}", "Version: {NEW}")});
    refuses("source_not_listed");
    list({});
    refuses("source_not_listed");
    list({entry("version.txt", "VERSION {OLD}", "VERSION {OLD}")});
    refuses("bad_recipe");
    list({entry("version.txt", "VERSION {OLD}", "VERSION 9{NEW}")});
    refuses("source_not_listed");
    put(".claude/bump.json", R"~({"version_source":"version.txt","version_pattern":"VERSION ([0-9.]+)","files":{}})~");
    refuses("bad_recipe");
    list({QJsonObject{{"path", "version.txt"}, {"pattern", "VERSION {OLD}"}}});
    refuses("bad_recipe");
    QFile::remove(root + "/.claude/bump.json");
    refuses("no_recipe");
}

TEST_F(McpVersionBump, DryRunAndTodos) {
    list({entry("version.txt", "VERSION {OLD}", "VERSION {NEW}")},
         {{"todos", QJsonArray{"Write {NEW} on {TODAY}, not {OLD}"}}, {"post_check", "touch ran-{NEW}"}});
    const QByteArray before = at("version.txt");
    QJsonObject dry = bump("1.2.4", true);
    EXPECT_TRUE(dry["dry_run"].toBool());
    EXPECT_EQ(at("version.txt"), before);
    QJsonObject real = bump("1.2.4");
    EXPECT_FALSE(real["dry_run"].toBool());
    dry.remove("dry_run");
    real.remove("dry_run");
    EXPECT_EQ(dry, real);
    EXPECT_EQ(real["todos"].toArray(),
              QJsonArray{QStringLiteral("Write 1.2.4 on %1, not {OLD}").arg(QDate::currentDate().toString(Qt::ISODate))});
    EXPECT_EQ(real["post_check"].toString(), QStringLiteral("touch ran-{NEW}"));
    EXPECT_FALSE(QFileInfo::exists(root + "/ran-{NEW}"));
}

TEST_F(McpVersionBump, WritesNothingOutsideRoot) {
    const QString outside = QFileInfo(root).path() + "/outside.txt";
    ASSERT_TRUE(writeFile(outside, "Version: 1.2.3\n"));
    ASSERT_TRUE(QFile::link(outside, root + "/link.txt"));
    for (const char *path : {"../outside.txt", "link.txt"}) {
        list({entry("version.txt", "VERSION {OLD}", "VERSION {NEW}"),
              entry(QString::fromUtf8(path), "Version: {OLD}", "Version: {NEW}")});
        refuses("out_of_step");
        // A pattern without {OLD} is not checked beforehand, so it is met later.
        list({entry("version.txt", "VERSION {OLD}", "VERSION {NEW}"),
              entry(QString::fromUtf8(path), "Version", "x")});
        refuses("out_of_step");
    }
    EXPECT_EQ(slurpBytes(outside), "Version: 1.2.3\n");
}

TEST_F(McpVersionBump, LeavesGitsFolderAlone) {
    put(".git/config", "[core]\n");
    ASSERT_TRUE(QFile::link(root + "/.git/config", root + "/conf"));
    for (const char *path : {".git/config", "pkg/../.git/config", "conf"}) {
        list({entry("version.txt", "VERSION {OLD}", "VERSION {NEW}"),
              entry(QString::fromUtf8(path), "[core]", "[core]\n\tfsmonitor = ./x.sh")});
        refuses("bad_recipe");
    }
    EXPECT_EQ(at(".git/config"), "[core]\n");
}

TEST_F(McpVersionBump, VerbIsWired) {
    const std::string reg = ants_test::slurpFile(ANTS_MCP_REGISTRY_SOURCE);
    EXPECT_NE(reg.find("registerToolProvider(\"version_bump\""), std::string::npos);
    EXPECT_NE(ants_test::slurpClaudeIntegration().find("t[\"name\"] = \"version_bump\""), std::string::npos);
    EXPECT_EQ(ClaudeIntegration::callerCwdContractFor(QStringLiteral("version_bump")),
              ClaudeIntegration::CallerCwdContract::Required);
    RemoteControl rc(nullptr);
    const QJsonObject dry = rc.cmdVersionBump({{"caller_cwd", root}, {"version", "1.2.4"}, {"dry_run", true}}).object();
    EXPECT_TRUE(dry["ok"].toBool()) << QJsonDocument(dry).toJson().constData();
    EXPECT_TRUE(at("version.txt").contains("1.2.3"));
    for (const QJsonValue &notBool : {QJsonValue(1), QJsonValue("yes")})
        EXPECT_EQ(rc.cmdVersionBump({{"caller_cwd", root}, {"version", "1.2.4"}, {"dry_run", notBool}}).object()["code"].toString(),
                  QStringLiteral("bad_args"));
    EXPECT_TRUE(at("version.txt").contains("1.2.3"));
    EXPECT_TRUE(rc.cmdVersionBump({{"caller_cwd", root}, {"version", "1.2.4"}}).object()["ok"].toBool());
    EXPECT_TRUE(at("version.txt").contains("1.2.4"));
}

}  // namespace
