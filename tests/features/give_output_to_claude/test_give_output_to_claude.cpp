// Contract: spec.md beside this file (ANTS-5180).

#include "claudeintegration.h"
#include "claudetabtracker.h"
#include "commandblockfile.h"
#include "config.h"
#include "mainwindow.h"
#include "terminalwidget.h"
#include "vtparser.h"

#include "../../_support/testfiles.h"
#include "../../_support/window_sandbox.h"

#include <gtest/gtest.h>

#include <QApplication>
#include <QContextMenuEvent>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QMenu>
#include <QRegularExpression>
#include <QTimer>

#include <csignal>
#include <memory>

namespace {

QByteArray readAll(const QString &path) {
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}

void print(TerminalWidget &pane, const QByteArray &text) {
    auto batch = std::make_shared<VtBatch>();
    VtParser parser([&batch](const VtAction &a) { batch->actions.push_back(a); });
    parser.feed(text.constData(), static_cast<int>(text.size()));
    batch->rawBytes = text;
    ASSERT_TRUE(QMetaObject::invokeMethod(&pane, "onVtBatch", Qt::DirectConnection,
                                          Q_ARG(VtBatchPtr, VtBatchPtr(batch))));
}

// Right-clicks the top of the pane and chooses `entry`; whether it was there.
bool chooseFromMenu(TerminalWidget &pane, const QString &entry) {
    bool found = false;
    QTimer chooser;
    chooser.setInterval(5);
    QObject::connect(&chooser, &QTimer::timeout, [&] {
        auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
        if (!menu) return;
        chooser.stop();
        QAction *choice = nullptr;
        for (QAction *action : menu->actions())
            if (action->text() == entry) choice = action;
        found = choice != nullptr;
        menu->close();
        if (choice) choice->trigger();
    });
    chooser.start();
    const QPoint at(20, 20);
    QContextMenuEvent click(QContextMenuEvent::Mouse, at, pane.mapToGlobal(at), Qt::ShiftModifier);
    QCoreApplication::sendEvent(&pane, &click);
    return found;
}

// A window whose one tab runs a stand-in for Claude, below a finished command.
struct ChatWindow {
    ants_test::WindowSandbox box;
    std::unique_ptr<MainWindow> window;
    TerminalWidget *pane = nullptr;
    pid_t claude = 0;
    QByteArray sent;

    bool init() {
        if (!box.init()) return false;
        box.guard.unsetEnv("CLAUDE_CONFIG_DIR");
        box.guard.unsetEnv("ANTS_OSC133_KEY");
        {
            Config config;
            config.setConfirmCloseWithProcesses(false);
            config.setWelcomeShown(true);
            config.setLastSeenVersion("9999");
        }
        const QString program = box.tmp.filePath("claude");
        if (!QFile::link("/bin/sh", program)) return false;
        window = std::make_unique<MainWindow>();
        window->show();
        pane = window->findChild<TerminalWidget *>();
        if (!pane || !ants_test::waitUntil([this] { return pane->shellPid() > 0; })) return false;
        pane->writeCommand(program + " -c 'sleep 600 & wait'");
        auto *tracker = window->findChild<ClaudeTabTracker *>();
        if (!tracker || !ants_test::waitUntil([&] {
                claude = tracker->claudePid(pane->shellPid());
                return claude > 0;
            })) return false;
        pane->setPtyCaptureForTest([this](const QByteArray &bytes) { sent += bytes; });
        // The key starts at the end of one row and goes on in the next.
        print(*pane, "\x1b[2J\x1b[H\x1b]133;A\x07$ \x1b]133;B\x07make all\r\n\x1b]133;C\x07"
                     "first line\r\n" + QByteArray(pane->grid()->cols() - 10, '-')
                     + " ghp_0123456789abcdefghijABCDEFGHIJ456789\r\n"  // gitleaks:allow (counting characters)
                     "\x1b]133;D;2\x07\x1b]133;A\x07$ ");
        return true;
    }
    ~ChatWindow() {
        if (claude > 0) ::kill(-claude, SIGKILL);
    }
};

}  // namespace

// INV-1
TEST(GiveOutputToClaude, TheFileHoldsTheBlockForItsOwnerOnly) {
    ants_test::WindowSandbox box;
    ASSERT_TRUE(box.init());
    const QString path = CommandBlockFile::save({"make all", "one\ntwo\n", 2});
    ASSERT_FALSE(path.isEmpty());
    EXPECT_EQ(readAll(path), "$ make all\none\ntwo\n[exit 2]\n");
    EXPECT_FALSE(QFile::permissions(path) & (QFile::ReadGroup | QFile::ReadOther | QFile::WriteGroup | QFile::WriteOther));
    EXPECT_FALSE(QFile::permissions(QFileInfo(path).path()) & (QFile::ExeGroup | QFile::ExeOther));

    const QString unknown = CommandBlockFile::save({"", "one\n", std::nullopt});
    EXPECT_NE(unknown, path);
    EXPECT_EQ(readAll(unknown), "one\n");
}

// INV-2
TEST(GiveOutputToClaude, TheLineNamesOnlyTheProgram) {
    const auto named = [](const QString &command) {
        const QString line = CommandBlockFile::mention({command, "x\n", 0}, "/p");
        return line.mid(11, line.indexOf(" (") - 11);
    };
    EXPECT_EQ(named("make -j4 all"), "make");
    EXPECT_EQ(named("  /usr/bin/g++ a.cpp"), "g++");
    EXPECT_EQ(named("./tools/run.sh --token abc"), "run.sh");
    EXPECT_EQ(named("sudo zypper up"), "zypper");
    for (const char *command : {"TOKEN=abc/def make", "TOKEN=abc make", "sudo", "sudo -u me ls", "", "$(x)", "'a b' c", "a;b"})
        EXPECT_EQ(named(command), "command") << command;

    EXPECT_EQ(CommandBlockFile::mention({"make", "a\nb\n", 2}, "/p/f.txt"), "[Output of make (exit 2, 2 lines): /p/f.txt] ");
    EXPECT_EQ(CommandBlockFile::mention({"make", "a\n", std::nullopt}, "/p/f.txt"), "[Output of make (1 line): /p/f.txt] ");
}

// INV-3
TEST(GiveOutputToClaude, OldFilesAreDeleted) {
    ants_test::WindowSandbox box;
    ASSERT_TRUE(box.init());
    const QString old = CommandBlockFile::save({"a", "x\n", 0}), recent = CommandBlockFile::save({"b", "x\n", 0});
    const auto age = [](const QString &path, int days) {
        QFile f(path);
        return f.open(QIODevice::ReadWrite)
            && f.setFileTime(QDateTime::currentDateTime().addDays(-days), QFileDevice::FileModificationTime);
    };
    ASSERT_TRUE(age(old, 8) && age(recent, 6));
    CommandBlockFile::tidy();
    EXPECT_FALSE(QFileInfo::exists(old));
    EXPECT_TRUE(QFileInfo::exists(recent));
}

// INV-4
TEST(GiveOutputToClaude, TheMenuPutsOneLineInTheChatUnsent) {
    ChatWindow chat;
    ASSERT_TRUE(chat.init());
    ASSERT_TRUE(chooseFromMenu(*chat.pane, "Give Output to Claude"));
    static const QRegularExpression kLine(R"(\[Output of make \(exit 2, 2 lines\): (/\S+\.txt)\] )");
    const auto line = kLine.match(QString::fromUtf8(chat.sent));
    ASSERT_TRUE(line.hasMatch()) << chat.sent.toStdString();
    EXPECT_FALSE(chat.sent.contains('\r') || chat.sent.contains('\n')) << "it was sent";
    const QByteArray text = readAll(line.captured(1));
    EXPECT_TRUE(text.startsWith("$ make all\nfirst line\n---")) << text.toStdString();
    EXPECT_FALSE(text.contains("ghp_") || text.contains("456789")) << "a secret was given: " << text.toStdString();
}

// INV-5
TEST(GiveOutputToClaude, NothingIsGivenWhileClaudeAsks) {
    ChatWindow chat;
    ASSERT_TRUE(chat.init());
    chat.window->findChild<ClaudeTabTracker *>()->markShellAwaitingInput(chat.pane->shellPid(), true);
    ASSERT_TRUE(chooseFromMenu(*chat.pane, "Give Output to Claude"));
    EXPECT_TRUE(chat.sent.isEmpty()) << chat.sent.toStdString();
}
