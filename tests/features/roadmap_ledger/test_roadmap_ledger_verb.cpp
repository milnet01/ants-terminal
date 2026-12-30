// Feature-conformance test for ANTS-7808 — the roadmap_query mode:"ledger" verb.
// Contract: tests/features/roadmap_ledger/spec.md
//
// Behavioural through RemoteControl against a migrated store in a sandboxed
// XDG_DATA_HOME.

#include "../../_support/roadmap_migrated_store.h"
#include "../../_support/xdg_guard.h"
#include "remotecontrol.h"

#include <gtest/gtest.h>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QStringList>
#include <QTemporaryDir>

namespace {

// A one-item ants-v1 roadmap, migrated. The padding clears the write paths'
// minimum parseable size.
QString seedProject(const QTemporaryDir &tmp) {
    QDir().mkpath(tmp.filePath(QStringLiteral("proj")));
    const QString root =
        QFileInfo(tmp.filePath(QStringLiteral("proj"))).canonicalFilePath();
    QByteArray text = "<!-- ants-roadmap-format: 1 -->\n\n# Demo — Roadmap\n\n";
    for (int i = 0; i < 20; ++i)
        text += "Intro prose that pads this fixture past the size gate.\n";
    text += "\n## Work\n\n"
            "- \xF0\x9F\x93\x8B [DEMO-0007] **An open item.**\n"
            "  Layman: A thing.\n"
            "  Kind: implement.\n"
            "  Source: seed.\n";
    QFile f(root + QStringLiteral("/ROADMAP.md"));
    if (!f.open(QIODevice::WriteOnly) || f.write(text) != text.size())
        return QString();
    f.close();
    return ants_test::migrateDefaultStore(root) ? root : QString();
}

bool runGit(const QString &root, const QStringList &args) {
    QProcess p;
    p.setWorkingDirectory(root);
    p.start(QStringLiteral("git"),
            QStringList{QStringLiteral("-c"), QStringLiteral("user.name=t"),
                        QStringLiteral("-c"), QStringLiteral("user.email=t@example.invalid"),
                        QStringLiteral("-c"), QStringLiteral("core.hooksPath=/dev/null"),
                        QStringLiteral("-c"), QStringLiteral("commit.gpgsign=false")} + args);
    return p.waitForFinished(10000) && p.exitStatus() == QProcess::NormalExit &&
           p.exitCode() == 0;
}

}  // namespace

// ANTS-7808 — a range git rejects in a repository is the caller's mistake,
// so mode:"ledger" refuses it rather than answering ok:true with the failure
// tucked into commits_skipped.
TEST(RoadmapLedgerVerb, Ants7808LedgerRefusesABadRange) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    guard.setEnv("XDG_DATA_HOME", tmp.filePath(QStringLiteral("xdg")).toUtf8());
    const QString root = seedProject(tmp);
    ASSERT_FALSE(root.isEmpty());
    ASSERT_TRUE(runGit(root, {QStringLiteral("init"), QStringLiteral("-q")}));
    ASSERT_TRUE(runGit(root, {QStringLiteral("commit"), QStringLiteral("-q"),
                     QStringLiteral("--allow-empty"), QStringLiteral("-m"),
                     QStringLiteral("first")}));

    RemoteControl rc(nullptr);
    const auto ledger = [&](const QString &range) {
        QJsonObject req;
        req[QStringLiteral("caller_cwd")] = root;
        req[QStringLiteral("mode")] = QStringLiteral("ledger");
        req[QStringLiteral("range")] = range;
        return rc.cmdRoadmapQuery(req).object();
    };
    const QJsonObject good = ledger(QStringLiteral("HEAD"));
    ASSERT_TRUE(good.value(QStringLiteral("ok")).toBool())
        << good.value(QStringLiteral("error")).toString().toStdString();
    EXPECT_EQ(good.value(QStringLiteral("commits_checked")).toInt(), 1)
        << "control: a good range reads the one commit";

    const QJsonObject bad = ledger(QStringLiteral("nosuchtag..HEAD"));
    EXPECT_FALSE(bad.value(QStringLiteral("ok")).toBool())
        << "a bad range answered ok:true; commits_skipped="
        << bad.value(QStringLiteral("commits_skipped")).toString().toStdString();
    EXPECT_EQ(bad.value(QStringLiteral("code")).toString(), QStringLiteral("bad_args"));
    EXPECT_TRUE(bad.value(QStringLiteral("error")).toString().contains(QStringLiteral("nosuchtag")))
        << "the refusal must be the range's, not another bad_args";
}

// ANTS-8143 — a project migrated in with no item allocated since has no stored
// id prefix. Its commits are still read for its own ids, not for ANTS's.
TEST(RoadmapLedgerVerb, Ants8143MigratedProjectsIdsAreFound) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    guard.setEnv("XDG_DATA_HOME", tmp.filePath(QStringLiteral("xdg")).toUtf8());
    const QString root = seedProject(tmp);
    ASSERT_FALSE(root.isEmpty());
    ASSERT_TRUE(runGit(root, {QStringLiteral("init"), QStringLiteral("-q")}));
    ASSERT_TRUE(runGit(root, {QStringLiteral("commit"), QStringLiteral("-q"),
                              QStringLiteral("--allow-empty"), QStringLiteral("-m"),
                              QStringLiteral("DEMO-0007: begin")}));
    RemoteControl rc(nullptr);
    const QJsonObject reply = rc.cmdRoadmapQuery(
        {{QStringLiteral("caller_cwd"), root},
         {QStringLiteral("mode"), QStringLiteral("ledger")}}).object();
    const QJsonArray cited = reply.value(QStringLiteral("cited_ids")).toArray();
    ASSERT_EQ(cited.size(), 1) << QJsonDocument(reply).toJson().toStdString();
    EXPECT_EQ(cited[0].toObject().value(QStringLiteral("id")).toString(),
              QStringLiteral("DEMO-0007"));
    EXPECT_TRUE(reply.value(QStringLiteral("commits_without_id")).toArray().isEmpty());
}
