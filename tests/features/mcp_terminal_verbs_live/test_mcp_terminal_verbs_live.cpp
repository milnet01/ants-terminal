// ANTS-1604 — get_cwd, get_last_command, get_environment and get_text on a
// real window, through its MCP socket. Contract: spec.md.

#include "../../_support/xdg_guard.h"

#include "mainwindow.h"
#include "terminalwidget.h"

#include <gtest/gtest.h>

#include <QApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalSocket>
#include <QTabWidget>
#include <QTemporaryDir>

#include <functional>

namespace {

bool waitUntil(const std::function<bool()> &done) {
    QElapsedTimer t;
    t.start();
    while (!done()) {
        if (t.elapsed() > 10000) return false;
        QApplication::processEvents(QEventLoop::AllEvents, 20);
    }
    return true;
}

bool writeFile(const QString &path, const QByteArray &text) {
    QDir().mkpath(QFileInfo(path).path());
    QFile f(path);
    return f.open(QIODevice::WriteOnly) && f.write(text) == text.size();
}

// The verb's reply text; the server answers one request per connection.
QString call(const QString &tool, const QJsonObject &args) {
    QLocalSocket client;
    client.connectToServer(QString::fromLocal8Bit(qgetenv("ANTS_MCP_SOCKET")));
    if (!client.waitForConnected(2000)) return QStringLiteral("not connected");
    const QJsonObject req{{"jsonrpc", "2.0"}, {"id", 1}, {"method", "tools/call"},
                          {"params", QJsonObject{{"name", tool}, {"arguments", args}}}};
    client.write(QJsonDocument(req).toJson(QJsonDocument::Compact) + '\n');
    client.flush();
    QByteArray reply;
    waitUntil([&] { reply += client.readAll(); return reply.endsWith('\n'); });
    return QJsonDocument::fromJson(reply)["result"]["content"][0]["text"].toString();
}
// The same as an object, without the data tags around a terminal's text.
QJsonObject callJson(const QString &tool, const QJsonObject &args) {
    const QString text = call(tool, args);
    const qsizetype from = text.indexOf(QLatin1Char('{'));
    return QJsonDocument::fromJson(
        text.mid(from, text.lastIndexOf(QLatin1Char('}')) - from + 1).toUtf8()).object();
}

}  // namespace

TEST(McpTerminalVerbsLive, EachReadsTheCallersTab) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ants_test::XdgGuard guard;
    for (const auto &[name, folder] : {std::pair{"HOME", "home"}, {"XDG_CONFIG_HOME", "config"},
                                       {"XDG_DATA_HOME", "data"}, {"XDG_STATE_HOME", "state"},
                                       {"XDG_CACHE_HOME", "cache"}, {"XDG_RUNTIME_DIR", "run"}}) {
        const QString path = tmp.filePath(QLatin1String(folder));
        ASSERT_TRUE(QDir().mkpath(path));
        ASSERT_TRUE(QFile::setPermissions(path, QFile::ReadOwner | QFile::WriteOwner
                                                    | QFile::ExeOwner));
        guard.setEnv(name, path.toUtf8());
    }
    for (const char *name : {"ANTS_MCP_SOCKET", "ANTS_CLAUDE_HOOK_SOCKET", "CLAUDE_CONFIG_DIR",
                             "ANTS_OSC133_KEY"})
        guard.unsetEnv(name);
    guard.setEnv("ANTS_TEST_UNLISTED", "not-for-claude");
    // No bus, so the real desktop is never asked to place the window.
    guard.setEnv("DBUS_SESSION_BUS_ADDRESS",
                 "unix:path=" + tmp.filePath(QStringLiteral("no-bus")).toUtf8());
    ASSERT_TRUE(writeFile(tmp.filePath(QStringLiteral("config/ants-terminal/config.json")),
                          R"({"shell_command": "/bin/sh", "ui.welcome_shown": true,
                              "claude.auto_model_nudge_shown": true,
                              "update.check_on_startup": false})"));
    // One command as a shell with the OSC 133 hook marks it, ending with exit 3.
    ASSERT_TRUE(writeFile(tmp.filePath(QStringLiteral("proj/marked.sh")),
                          "printf '\\033]133;A\\007$ \\033]133;B\\007cmd\\n\\033]133;C\\007'\n"
                          "printf 'first-line\\nsecond-line\\n\\033]133;D;3\\007'\n"));
    ASSERT_TRUE(QDir().mkpath(tmp.filePath(QStringLiteral("elsewhere"))));
    const QString proj = QFileInfo(tmp.filePath(QStringLiteral("proj"))).canonicalFilePath();
    const QString elsewhere =
        QFileInfo(tmp.filePath(QStringLiteral("elsewhere"))).canonicalFilePath();

    MainWindow w;
    w.show();
    ASSERT_FALSE(qgetenv("ANTS_MCP_SOCKET").isEmpty()) << "the window opened no MCP socket";
    w.newTabForRemote(proj, QStringLiteral(". ./marked.sh\n"));
    auto *tabs = w.findChild<QTabWidget *>();
    ASSERT_TRUE(tabs);
    auto *mineTab = qobject_cast<TerminalWidget *>(tabs->widget(tabs->count() - 1));
    ASSERT_TRUE(mineTab);
    ASSERT_TRUE(waitUntil([&] { return mineTab->lastExitCodeKnown(); }))
        << mineTab->accessibleText().toStdString();

    const QJsonObject mine{{"caller_cwd", proj}};
    const QJsonObject other{{"caller_cwd", elsewhere}};
    const QJsonObject last = callJson(QStringLiteral("get_last_command"), mine);
    EXPECT_EQ(last["exit_code"].toInt(), 3);
    EXPECT_TRUE(last["failed"].toBool());
    EXPECT_EQ(last["mode"].toString(), QStringLiteral("full"));
    EXPECT_TRUE(last["output"].toString().contains(QStringLiteral("first-line")));
    EXPECT_TRUE(last["output"].toString().contains(QStringLiteral("second-line")));

    const QJsonObject summary = callJson(QStringLiteral("get_last_command"),
                                         {{"caller_cwd", proj}, {"mode", "summary"}});
    EXPECT_EQ(summary["exit_code"].toInt(), 3);
    EXPECT_TRUE(summary["last_20"].toArray().contains(QStringLiteral("second-line")));
    EXPECT_FALSE(summary.contains(QStringLiteral("output")));

    EXPECT_TRUE(call(QStringLiteral("get_cwd"), mine).contains(proj));
    EXPECT_EQ(callJson(QStringLiteral("get_cwd"), other)["code"].toString(),
              QStringLiteral("no_terminal"));

    const QString env = call(QStringLiteral("get_environment"), mine);
    EXPECT_TRUE(env.contains(QStringLiteral("HOME=") + tmp.filePath(QStringLiteral("home"))))
        << env.toStdString();
    EXPECT_FALSE(env.contains(QStringLiteral("not-for-claude")));

    EXPECT_TRUE(call(QStringLiteral("get_text"), mine).contains(QStringLiteral("second-line")));
    EXPECT_FALSE(call(QStringLiteral("get_text"), other).contains(QStringLiteral("second-line")));
}
