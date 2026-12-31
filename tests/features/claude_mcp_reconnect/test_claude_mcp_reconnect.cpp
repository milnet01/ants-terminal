// Tools → Claude Code → Reconnect Ants MCP: what is written and what is said.
// Contract: spec.md. ANTS-6727.

#include "claudeaddon.h"
#include "config.h"
#include "mainwindow.h"
#include "terminalwidget.h"

#include "../../_support/testfiles.h"
#include "../../_support/window_sandbox.h"

#include <QAction>
#include <QFileInfo>
#include <QMessageBox>
#include <QProcess>
#include <QStandardPaths>

#include <gtest/gtest.h>

using ants_test::waitUntil;

namespace {

// Presses the menu entry and returns what the message says.
QString press(MainWindow &w) {
    for (QAction *a : w.findChildren<QAction *>())
        if (a->text() == "Re&connect Ants MCP in Every Session") a->trigger();
    auto *box = w.findChild<QMessageBox *>();
    if (!box) return {};
    const QString said = box->text();
    delete box;
    return said;
}

}  // namespace

TEST(ClaudeMcpReconnect, AsksEverySessionThatListens) {
    ants_test::WindowSandbox box;
    ASSERT_TRUE(box.init());
    { Config cfg; cfg.setConfirmCloseWithProcesses(false); }
    const QString requests = ClaudeAddon::requestsPath();
    MainWindow w;

    // INV-2: nobody to ask.
    EXPECT_EQ(ClaudeAddon::listeners(), 0);
    EXPECT_TRUE(press(w).startsWith("No Claude session can be asked"));
    EXPECT_FALSE(QFileInfo::exists(requests));

    // INV-3: two panes with a Claude. One has the add-on's tail as its child.
    const QString claude = box.tmp.filePath("claude");
    ASSERT_TRUE(QFile::link(QStandardPaths::findExecutable("bash"), claude));
    const QString folder = QFileInfo(requests).path() + "/claude-mod/../";
    auto *deaf = w.findChild<TerminalWidget *>();
    ASSERT_NE(deaf, nullptr);
    ASSERT_TRUE(QMetaObject::invokeMethod(&w, "splitHorizontal"));
    TerminalWidget *hearing = nullptr;
    for (auto *t : w.findChildren<TerminalWidget *>())
        if (t != deaf) hearing = t;
    ASSERT_NE(hearing, nullptr);
    ASSERT_TRUE(waitUntil([&] { return deaf->shellPid() > 0 && hearing->shellPid() > 0; }));
    hearing->writeCommand(claude + " -c 'tail -q -n 0 -F " + folder + "session-requests & wait'");
    ASSERT_TRUE(waitUntil([] { return ClaudeAddon::listeners() == 1; }));
    EXPECT_FALSE(press(w).contains("cannot be asked"));
    deaf->writeCommand(claude + " -c 'sleep 120 & wait'");
    EXPECT_TRUE(waitUntil([&w] { return press(w).contains("cannot be asked: 1."); }));
    ASSERT_TRUE(QFile::remove(requests));

    // Two more sessions that listen, and a program that follows some other file.
    QProcess one, two, other;
    for (const auto &[tail, name] : {std::pair{&one, "session-requests"}, {&two, "session-requests"}, {&other, "else"}}) {
        tail->start("tail", {"-q", "-n", "0", "-F", folder + QLatin1String(name)});
        ASSERT_TRUE(tail->waitForStarted());
    }
    // Linux shows a new program's command line a moment after it starts.
    EXPECT_TRUE(waitUntil([] { return ClaudeAddon::listeners() == 3; }));
    EXPECT_TRUE(press(w).startsWith("Claude sessions asked to reconnect Ants MCP: 3."));
    EXPECT_EQ(ants_test::slurpBytes(requests), "reconnect\n");
    EXPECT_EQ(QFileInfo(requests).permissions() & (QFile::ReadGroup | QFile::ReadOther), QFile::Permissions());

    // A file that cannot be written.
    ASSERT_TRUE(QFile::remove(requests) && QDir().mkpath(requests));
    EXPECT_TRUE(press(w).contains("could not be asked"));
    for (QProcess *tail : {&one, &two, &other}) {
        tail->kill();
        tail->waitForFinished();
    }
}
