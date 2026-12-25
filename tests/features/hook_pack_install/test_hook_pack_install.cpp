// ANTS-6708 — the welcome dialog and Settings install the ants-*.sh hook
// pack, and the status flags a hook whose script is missing.
// Contract: docs/specs/ANTS-5558-welcome-dialog.md INV-16 and INV-17.
//
// Why this exists: after a reinstall, ~/.claude/settings.json still named the
// pack's scripts but ~/.claude/hooks/ was empty, so every Claude Code session
// reported missing hooks, and the only fix was tools/install-hooks.sh from a
// source checkout. An AppImage user has none.
//
// Every test runs under a temporary HOME (welcome_support.h Sandbox).

#include "claudesetup.h"

#include "../../_support/expect.h"
#include "../welcome_dialog/welcome_support.h"

#include <gtest/gtest.h>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QStandardPaths>

#include <unistd.h>

ANTS_TEST_SCOPE();

using namespace ants::claude_setup;
using namespace welcome_test;

namespace {

const QString kPackDir = QStringLiteral(SRC_HOOKS_DIR);

QStringList packScripts() {
    return QDir(kPackDir).entryList({QStringLiteral("ants-*.sh"),
                                     QStringLiteral("_common.sh")},
                                    QDir::Files, QDir::Name);
}

QString hooksDir(const Sandbox &sb) { return sb.home + QStringLiteral("/.claude/hooks"); }
QString settingsPath(const Sandbox &sb) {
    return sb.home + QStringLiteral("/.claude/settings.json");
}

}  // namespace

// INV-16 — every script is copied, executable; settings.json gets the same
// entries tools/install-hooks.sh writes; a second run changes nothing; a
// user's own hook on a shared event is kept.
TEST(HookPackInstall, Inv16CopiesPackAndMatchesInstallScript) {
    Sandbox sb;
    ASSERT_TRUE(sb.valid());
    ASSERT_GE(packScripts().size(), 6) << qPrintable(kPackDir);
    const QString user = QStringLiteral("/opt/mine/prompt-hook.sh");
    ASSERT_TRUE(writeFile(settingsPath(sb),
        QStringLiteral("{\"model\":\"opus\",\"hooks\":{\"SessionStart\":[{\"hooks\":"
                       "[{\"type\":\"command\",\"command\":\"%1\"}]}]}}")
            .arg(user).toUtf8()));

    const Outcome o = installHookPack({kPackDir});
    ASSERT_TRUE(o.ok) << qPrintable(o.message);
    for (const QString &name : packScripts()) {
        const QString dst = hooksDir(sb) + QLatin1Char('/') + name;
        EXPECT_EQ(readFile(dst), readFile(kPackDir + QLatin1Char('/') + name)) << qPrintable(name);
        EXPECT_TRUE(QFileInfo(dst).isExecutable()) << qPrintable(name);
    }
    const QJsonObject root = readJson(settingsPath(sb));
    EXPECT_EQ(root.value("model").toString(), QStringLiteral("opus"));
    EXPECT_TRUE(root.value("ants_hooks_pack_v1").toBool());
    EXPECT_TRUE(QJsonDocument(root.value("hooks").toObject().value("SessionStart").toArray())
                    .toJson().contains(user.toUtf8()))
        << "the user's own SessionStart hook was dropped";

    // A second run leaves settings.json byte-identical.
    const QByteArray before = readFile(settingsPath(sb));
    ASSERT_TRUE(installHookPack({kPackDir}).ok);
    EXPECT_EQ(readFile(settingsPath(sb)), before);

    // Parity: install-hooks.sh, run against a copy of the same starting file
    // with the same hooks dir, writes the same hooks object.
    const QString jq = QStandardPaths::findExecutable(QStringLiteral("jq"));
    if (jq.isEmpty()) GTEST_SKIP() << "jq not installed; parity half not run";
    const QString other = sb.path(QStringLiteral("script/settings.json"));
    ASSERT_TRUE(writeFile(other,
        QStringLiteral("{\"model\":\"opus\",\"hooks\":{\"SessionStart\":[{\"hooks\":"
                       "[{\"type\":\"command\",\"command\":\"%1\"}]}]}}")
            .arg(user).toUtf8()));
    QProcess p;
    p.start(QStringLiteral("bash"),
            {QStringLiteral(SRC_INSTALL_HOOKS_SH), QStringLiteral("--target"), other,
             QStringLiteral("--hooks-dir"), hooksDir(sb)});
    ASSERT_TRUE(p.waitForFinished(30000));
    ASSERT_EQ(p.exitCode(), 0) << p.readAllStandardError().toStdString();
    EXPECT_EQ(readJson(other).value("hooks").toObject(), root.value("hooks").toObject())
        << "C++: " << qPrintable(compact(root.value("hooks").toObject()))
        << "\nscript: " << qPrintable(compact(readJson(other).value("hooks").toObject()));
}

// ANTS-8082 — an unreadable pack script and a failed settings backup each stop
// the install with the old file intact, and an AppImage install removes a
// packaged install's ants-mcpd.path.
TEST(HookPackInstall, Ants8082FailuresKeepTheOldFiles) {
    if (::geteuid() == 0) GTEST_SKIP() << "root reads a mode-000 file";
    Sandbox sb;
    ASSERT_TRUE(sb.valid());
    const QString pack = sb.path(QStringLiteral("pack"));
    ASSERT_TRUE(QDir().mkpath(pack));
    for (const QString &name : packScripts())
        ASSERT_TRUE(QFile::copy(kPackDir + QLatin1Char('/') + name, pack + QLatin1Char('/') + name));
    ASSERT_TRUE(installHookPack({pack}).ok);

    const QString script = QStringLiteral("/ants-bash-veto.sh");
    ASSERT_TRUE(writeFile(hooksDir(sb) + script, "mine\n"));
    ASSERT_TRUE(QFile::setPermissions(pack + script, QFileDevice::Permissions()));
    EXPECT_FALSE(installHookPack({pack}).ok);
    EXPECT_EQ(readFile(hooksDir(sb) + script), QByteArray("mine\n"));
    ASSERT_TRUE(QFile::setPermissions(pack + script, QFileDevice::ReadOwner | QFileDevice::WriteOwner));

    const QString mcpdPath = hooksDir(sb) + QStringLiteral("/ants-mcpd.path");
    ASSERT_TRUE(writeFile(mcpdPath, "/gone/ants-mcpd\n"));
    sb.env.setEnv("APPIMAGE", QByteArrayLiteral("/opt/ants.AppImage"));
    ASSERT_TRUE(installHookPack({pack}).ok);
    EXPECT_FALSE(QFileInfo::exists(mcpdPath));

    // An edited registration is backed up; a copy that fails keeps the last one.
    QByteArray settings = readFile(settingsPath(sb));
    ASSERT_TRUE(settings.contains("\"timeout\": "));
    settings.replace("\"timeout\": ", "\"timeout\": 9");
    ASSERT_TRUE(writeFile(settingsPath(sb), settings));
    const QString backup = settingsPath(sb) + QStringLiteral(".ants-backup");
    ASSERT_TRUE(writeFile(backup, "earlier\n"));
    ASSERT_TRUE(writeFile(backup + QStringLiteral(".new/blocker"), "x"));
    EXPECT_FALSE(installHookPack({pack}).ok);
    EXPECT_EQ(readFile(backup), QByteArray("earlier\n"));
}

// ANTS-7113 — a HOME holding a space: each command is quoted for the shell,
// an unquoted entry is replaced, the status reads Installed, and
// tools/install-hooks.sh writes the same hooks.
TEST(HookPackInstall, Ants7113SpaceInHomeIsQuoted) {
    Sandbox sb;
    ASSERT_TRUE(sb.valid());
    sb.home = sb.path(QStringLiteral("a home"));
    ASSERT_TRUE(QDir().mkpath(sb.home));
    sb.env.setEnv("HOME", sb.home.toUtf8());
    const QString raw = hooksDir(sb) + QStringLiteral("/ants-bash-veto.sh");
    const QByteArray start =
        QStringLiteral("{\"hooks\":{\"PreToolUse\":[{\"matcher\":\"Bash\",\"hooks\":"
                       "[{\"type\":\"command\",\"command\":\"%1\",\"timeout\":99}]}]}}")
            .arg(raw).toUtf8();
    ASSERT_TRUE(writeFile(settingsPath(sb), start));

    // The timeout is an edit: it is named and the old file kept.
    const Outcome o = installHookPack({kPackDir});
    ASSERT_TRUE(o.ok) << qPrintable(o.message);
    EXPECT_TRUE(o.message.contains(QStringLiteral("\"timeout\":99"))) << qPrintable(o.message);
    EXPECT_EQ(readFile(settingsPath(sb) + QStringLiteral(".ants-backup")), start);
    const QJsonObject hooks = readJson(settingsPath(sb)).value("hooks").toObject();
    int commands = 0;
    for (const auto &event : hooks)
        for (const auto groups = event.toArray(); const auto &g : groups)
            for (const auto entries = g.toObject().value("hooks").toArray();
                 const auto &h : entries) {
                const QString cmd = h.toObject().value("command").toString();
                EXPECT_TRUE(cmd.startsWith(QLatin1Char('\'')) && cmd.endsWith(QLatin1Char('\'')))
                    << qPrintable(cmd);
                ++commands;
            }
    EXPECT_GT(commands, 0);
    EXPECT_EQ(hookPackStatus({kPackDir}).state, State::Installed)
        << qPrintable(hookPackStatus({kPackDir}).detail);

    const QString jq = QStandardPaths::findExecutable(QStringLiteral("jq"));
    if (jq.isEmpty()) GTEST_SKIP() << "jq not installed; parity half not run";
    const QString other = sb.path(QStringLiteral("script/settings.json"));
    ASSERT_TRUE(writeFile(other, start));
    QProcess p;
    p.start(QStringLiteral("bash"),
            {QStringLiteral(SRC_INSTALL_HOOKS_SH), QStringLiteral("--target"), other,
             QStringLiteral("--hooks-dir"), hooksDir(sb)});
    ASSERT_TRUE(p.waitForFinished(30000));
    ASSERT_EQ(p.exitCode(), 0) << p.readAllStandardError().toStdString();
    EXPECT_EQ(readJson(other).value("hooks").toObject(), hooks)
        << "C++: " << qPrintable(compact(hooks))
        << "\nscript: " << qPrintable(compact(readJson(other).value("hooks").toObject()));
}

// INV-16 — a settings.json that does not parse is refused and left alone.
TEST(HookPackInstall, Inv16RefusesCorruptSettings) {
    Sandbox sb;
    ASSERT_TRUE(sb.valid());
    const QByteArray broken = "{ \"hooks\": [ not json\n";
    ASSERT_TRUE(writeFile(settingsPath(sb), broken));
    EXPECT_FALSE(installHookPack({kPackDir}).ok);
    EXPECT_EQ(readFile(settingsPath(sb)), broken);
}

// INV-17 — the status: Missing before, Installed after, Partial naming a
// deleted pack script, Partial naming any other hook whose script is gone,
// Unavailable when this install carries no pack and nothing is missing.
TEST(HookPackInstall, Inv17StatusFlagsMissingScripts) {
    Sandbox sb;
    ASSERT_TRUE(sb.valid());
    EXPECT_EQ(hookPackStatus({kPackDir}).state, State::Missing);
    EXPECT_EQ(hookPackStatus({sb.path(QStringLiteral("nowhere"))}).state, State::Unavailable);

    ASSERT_TRUE(installHookPack({kPackDir}).ok);
    EXPECT_EQ(hookPackStatus({kPackDir}).state, State::Installed)
        << qPrintable(hookPackStatus({kPackDir}).detail);

    ASSERT_TRUE(QFile::remove(hooksDir(sb) + QStringLiteral("/ants-bash-veto.sh")));
    Status s = hookPackStatus({kPackDir});
    EXPECT_EQ(s.state, State::Partial);
    EXPECT_TRUE(s.detail.contains(QStringLiteral("ants-bash-veto.sh"))) << qPrintable(s.detail);
    // With no pack to restore from, the missing script is still reported.
    s = hookPackStatus({sb.path(QStringLiteral("nowhere"))});
    EXPECT_EQ(s.state, State::Partial);
    EXPECT_TRUE(s.detail.contains(QStringLiteral("ants-bash-veto.sh"))) << qPrintable(s.detail);

    ASSERT_TRUE(installHookPack({kPackDir}).ok);
    QJsonObject root = readJson(settingsPath(sb));
    QJsonObject hooks = root.value("hooks").toObject();
    QJsonArray stop = hooks.value("Stop").toArray();
    stop.append(QJsonObject{{"hooks", QJsonArray{QJsonObject{
        {"type", "command"}, {"command", sb.path(QStringLiteral("gone/other.sh"))}}}}});
    hooks["Stop"] = stop;
    root["hooks"] = hooks;
    ASSERT_TRUE(writeFile(settingsPath(sb), QJsonDocument(root).toJson()));
    s = hookPackStatus({kPackDir});
    EXPECT_EQ(s.state, State::Partial);
    EXPECT_TRUE(s.detail.contains(QStringLiteral("other.sh"))) << qPrintable(s.detail);
}

// ANTS-7309, ANTS-8009 — a retired pack hook (ants-drift-check.sh,
// ants-precompact-snapshot.sh) left behind by an older install is reported
// as an older version, and an install deletes its script and its settings
// entry, as tools/install-hooks.sh does.
TEST(HookPackInstall, RetiredHookIsRemoved) {
    Sandbox sb;
    ASSERT_TRUE(sb.valid());
    ASSERT_TRUE(installHookPack({kPackDir}).ok);
    const QString retired = hooksDir(sb) + QStringLiteral("/ants-drift-check.sh");
    const QString snapshot = hooksDir(sb) + QStringLiteral("/ants-precompact-snapshot.sh");
    // A real file: a missing script is reported on its own (INV-17).
    const QString user = sb.path(QStringLiteral("mine/stop.sh"));
    ASSERT_TRUE(writeFile(user, "#!/bin/sh\nexit 0\n"));
    const auto plant = [&](const QString &settings) {
        ASSERT_TRUE(writeFile(retired, "#!/bin/sh\nexit 0\n"));
        ASSERT_TRUE(writeFile(snapshot, "#!/bin/sh\nexit 0\n"));
        QJsonObject root = readJson(settings);
        QJsonObject hooks = root.value("hooks").toObject();
        hooks["PreCompact"] = QJsonArray{
            QJsonObject{{"matcher", "*"}, {"hooks", QJsonArray{QJsonObject{
                {"type", "command"}, {"command", snapshot}}}}},
            QJsonObject{{"hooks", QJsonArray{QJsonObject{
                {"type", "command"}, {"command", user}}}}}};
        hooks["Stop"] = QJsonArray{
            QJsonObject{{"matcher", "*"}, {"hooks", QJsonArray{QJsonObject{
                {"type", "command"}, {"command", retired}}}}},
            QJsonObject{{"hooks", QJsonArray{QJsonObject{
                {"type", "command"}, {"command", user}}}}}};
        root["hooks"] = hooks;
        ASSERT_TRUE(writeFile(settings, QJsonDocument(root).toJson()));
    };
    plant(settingsPath(sb));
    EXPECT_EQ(hookPackStatus({kPackDir}).state, State::Partial)
        << qPrintable(hookPackStatus({kPackDir}).detail);

    ASSERT_TRUE(installHookPack({kPackDir}).ok);
    EXPECT_FALSE(QFileInfo::exists(retired));
    const QJsonObject hooks = readJson(settingsPath(sb)).value("hooks").toObject();
    const QByteArray stop = QJsonDocument(hooks.value("Stop").toArray()).toJson();
    EXPECT_FALSE(stop.contains("ants-drift-check")) << stop.constData();
    EXPECT_TRUE(stop.contains(user.toUtf8())) << "the user's own Stop hook was dropped";
    EXPECT_FALSE(QFileInfo::exists(snapshot));
    const QByteArray compaction = QJsonDocument(hooks.value("PreCompact").toArray()).toJson();
    EXPECT_FALSE(compaction.contains("ants-precompact-snapshot")) << compaction.constData();
    EXPECT_TRUE(compaction.contains(user.toUtf8()))
        << "the user's own PreCompact hook was dropped";
    EXPECT_EQ(hookPackStatus({kPackDir}).state, State::Installed)
        << qPrintable(hookPackStatus({kPackDir}).detail);

    // Parity: the script, from the same planted state, writes the same hooks.
    const QString jq = QStandardPaths::findExecutable(QStringLiteral("jq"));
    if (jq.isEmpty()) GTEST_SKIP() << "jq not installed; parity half not run";
    const QString other = sb.path(QStringLiteral("script/settings.json"));
    ASSERT_TRUE(writeFile(other, readFile(settingsPath(sb))));
    plant(other);
    QProcess p;
    p.start(QStringLiteral("bash"),
            {QStringLiteral(SRC_INSTALL_HOOKS_SH), QStringLiteral("--target"), other,
             QStringLiteral("--hooks-dir"), hooksDir(sb)});
    ASSERT_TRUE(p.waitForFinished(30000));
    ASSERT_EQ(p.exitCode(), 0) << p.readAllStandardError().toStdString();
    EXPECT_FALSE(QFileInfo::exists(retired));
    EXPECT_FALSE(QFileInfo::exists(snapshot));
    EXPECT_EQ(readJson(other).value("hooks").toObject(), hooks)
        << "C++: " << qPrintable(compact(hooks))
        << "\nscript: " << qPrintable(compact(readJson(other).value("hooks").toObject()));
}

// ANTS-6094 — a registration whose matcher or timeout differs is not
// "Installed", and an install writes it again, naming it and keeping the old
// file. A user's own hook stays.
TEST(HookPackInstall, Ants6094ChangedRegistrationIsRewritten) {
    Sandbox sb;
    ASSERT_TRUE(sb.valid());
    ASSERT_TRUE(installHookPack({kPackDir}).ok);
    const QJsonObject wanted = readJson(settingsPath(sb)).value("hooks").toObject();

    const auto edit = [&](const char *event, const QString &key, const QJsonValue &value,
                          bool onHook) {
        QJsonObject root = readJson(settingsPath(sb));
        QJsonObject hooks = root.value("hooks").toObject();
        QJsonArray groups = hooks.value(QLatin1String(event)).toArray();
        QJsonObject group = groups.at(0).toObject();
        if (onHook) {
            QJsonArray entries = group.value("hooks").toArray();
            QJsonObject hook = entries.at(0).toObject();
            hook[key] = value;
            entries[0] = hook;
            group["hooks"] = entries;
        } else {
            group[key] = value;
        }
        groups[0] = group;
        hooks[QLatin1String(event)] = groups;
        root["hooks"] = hooks;
        ASSERT_TRUE(writeFile(settingsPath(sb), QJsonDocument(root).toJson()));
    };
    for (const bool timeout : {true, false}) {
        if (timeout)
            edit("UserPromptSubmit", QStringLiteral("timeout"), 99, true);
        else
            edit("PreToolUse", QStringLiteral("matcher"), QStringLiteral("Edit"), false);
        const QByteArray edited = readFile(settingsPath(sb));
        EXPECT_EQ(hookPackStatus({kPackDir}).state, State::Partial) << timeout;

        const Outcome o = installHookPack({kPackDir});
        ASSERT_TRUE(o.ok) << qPrintable(o.message);
        EXPECT_TRUE(o.message.contains(timeout ? QStringLiteral("\"timeout\":99")
                                               : QStringLiteral("\"Edit\"")))
            << qPrintable(o.message);
        EXPECT_EQ(readFile(settingsPath(sb) + QStringLiteral(".ants-backup")), edited);
        EXPECT_EQ(readJson(settingsPath(sb)).value("hooks").toObject(), wanted);
        EXPECT_EQ(hookPackStatus({kPackDir}).state, State::Installed) << timeout;
    }

    // A user's own hook beside the pack's changes nothing.
    const QString user = sb.path(QStringLiteral("mine/pre.sh"));
    ASSERT_TRUE(writeFile(user, "#!/bin/sh\nexit 0\n"));
    QJsonObject root = readJson(settingsPath(sb));
    QJsonObject hooks = root.value("hooks").toObject();
    QJsonArray pre = hooks.value("PreToolUse").toArray();
    pre.append(QJsonObject{{"matcher", "Edit"}, {"hooks", QJsonArray{QJsonObject{
        {"type", "command"}, {"command", user}}}}});
    hooks["PreToolUse"] = pre;
    root["hooks"] = hooks;
    ASSERT_TRUE(writeFile(settingsPath(sb), QJsonDocument(root).toJson()));
    const QByteArray before = readFile(settingsPath(sb));
    EXPECT_EQ(hookPackStatus({kPackDir}).state, State::Installed);
    ASSERT_TRUE(installHookPack({kPackDir}).ok);
    EXPECT_EQ(readFile(settingsPath(sb)), before);
}

// INV-16 — the pack ships in every package, and both surfaces offer it.
TEST(HookPackInstall, Inv16PackShipsAndBothSurfacesOfferIt) {
    const auto read = [](const char *p) { return readFile(QString::fromUtf8(p)); };
    EXPECT_TRUE(read(SRC_CMAKELISTS_TXT_PATH).contains("DESTINATION ${CMAKE_INSTALL_DATAROOTDIR}/ants-terminal/claude-hooks"));
    EXPECT_TRUE(read(SRC_ANTS_TERMINAL_SPEC_PATH).contains("%{_datadir}/%{name}/claude-hooks"));
    EXPECT_TRUE(read(SRC_WELCOMEDIALOG_PATH).contains("cs::installHookPack"));
    EXPECT_TRUE(read(SRC_SETTINGSDIALOG_CPP_PATH).contains("claude_setup::installHookPack"));
}

// ANTS-8094 — a dry run creates nothing, and a copy that fails leaves the
// settings naming only scripts that are there.
TEST(HookPackInstall, Ants8094ScriptWritesNothingEarly) {
    if (::geteuid() == 0) GTEST_SKIP() << "root writes into a read-only folder";
    if (QStandardPaths::findExecutable(QStringLiteral("jq")).isEmpty())
        GTEST_SKIP() << "jq not installed";
    Sandbox sb;
    const QString settings = sb.path(QStringLiteral("new/settings.json"));
    const QString hooks = sb.path(QStringLiteral("newhooks"));
    const auto run = [&](const QStringList &extra) {
        QProcess p;
        p.start(QStringLiteral("bash"),
                QStringList{QStringLiteral(SRC_INSTALL_HOOKS_SH), QStringLiteral("--target"),
                            settings, QStringLiteral("--hooks-dir"), hooks} + extra);
        EXPECT_TRUE(p.waitForFinished(30000));
        return p.exitCode();
    };
    EXPECT_EQ(run({QStringLiteral("--dry-run")}), 0);
    EXPECT_FALSE(QFileInfo::exists(QFileInfo(settings).absolutePath()));
    EXPECT_FALSE(QFileInfo::exists(hooks));

    // The folder takes no new file, so the first copy fails. ants-mcpd.path is
    // there already: the script writes it before the copies.
    ASSERT_TRUE(writeFile(settings, "{}\n"));
    ASSERT_TRUE(writeFile(hooks + QStringLiteral("/ants-mcpd.path"), "x\n"));
    ASSERT_TRUE(QFile::setPermissions(hooks, QFileDevice::ReadOwner | QFileDevice::ExeOwner));
    const int rc = run({});
    QFile::setPermissions(hooks, QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                     | QFileDevice::ExeOwner);
    EXPECT_NE(rc, 0);
    EXPECT_EQ(readFile(settings), QByteArray("{}\n"));
}
