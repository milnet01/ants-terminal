// Contract: spec.md beside this file (ANTS-8107). Programs run in the shells of a
// real window.

#include "../../_support/testfiles.h"
#include "../../_support/window_sandbox.h"

#include "claudecardlist.h"
#include "claudeintegration.h"
#include "claudepanel.h"
#include "claudewaitingpage.h"
#include "coloredtabbar.h"
#include "config.h"
#include "mainwindow.h"
#include "tablistpanel.h"
#include "terminalwidget.h"

#include <gtest/gtest.h>

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QLabel>
#include <QPointer>
#include <QStandardPaths>
#include <QTest>
#include <QTreeWidget>

#include <csignal>
#include <memory>

namespace {

using ants_test::waitUntil;
using Glyph = ClaudeTabIndicator::Glyph;

QString report(const QString &pairs) { return "printf '\\033]7501;" + pairs + "\\033\\\\'"; }
QString program(const QString &script) { return "sh -c \"" + script + '"'; }

class ProgramStatusWindow : public ::testing::Test {
protected:
    void SetUp() override {
        ASSERT_TRUE(box.init());
        Config config;
        config.setConfirmCloseWithProcesses(false);
        config.setWelcomeShown(true);   // these two windows would take the focus
        config.setLastSeenVersion("9999");
        // Keeps the notice off the desktop, and here to read.
        notice = box.tmp.filePath("notice");
        const QString bin = box.tmp.filePath("bin");
        ASSERT_TRUE(QDir().mkpath(bin));
        ants_test::writeFile(bin + "/notify-send", ("#!/bin/sh\necho \"$@\" >> '" + notice + "'\n").toUtf8());
        ASSERT_TRUE(QFile::setPermissions(bin + "/notify-send", QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
        box.guard.setEnv("PATH", (bin + ':' + qEnvironmentVariable("PATH")).toUtf8());
    }

    // Opens the window on one tab, whose shell marks no prompts.
    void open() {
        w = std::make_unique<MainWindow>();
        w->show();
        w->activateWindow();
        ASSERT_TRUE(waitUntil([this] { return w->isActiveWindow(); }));
        pane = w->findChild<TerminalWidget *>();
        bar = w->findChild<ColoredTabBar *>();
        tabs = w->findChild<QTabWidget *>();
        ASSERT_TRUE(pane && bar && tabs);
        ASSERT_TRUE(waitUntil([this] { return pane->shellPid() > 0; }));
    }
    bool dotIs(Glyph glyph) {
        return waitUntil([&] { return bar->indicatorAt(0).glyph == glyph; });
    }

    ants_test::WindowSandbox box;
    QString notice;
    std::unique_ptr<MainWindow> w;
    TerminalWidget *pane = nullptr;
    ColoredTabBar *bar = nullptr;
    QTabWidget *tabs = nullptr;
};

}  // namespace

// INV-3, INV-7 and INV-8
TEST_F(ProgramStatusWindow, ATabShowsWhatItsProgramSays) {
    {
        Config config;
        config.setTabListPanel(true);
        config.setClaudePanel(true);
    }
    ASSERT_NO_FATAL_FAILURE(open());

    // A shell without prompt marks: the program's end is what ends its record.
    pane->writeCommand("sh -c \"" + report("state=working:app=make:progress=5:msg=PGI+eDwvYj4=") + "; sleep 1\"");
    ASSERT_TRUE(dotIs(Glyph::Thinking));
    EXPECT_EQ(bar->indicatorAt(0).program, "make: working, 5% — <b>x</b>");
    EXPECT_TRUE(tabs->tabIcon(0).isNull()) << "the dot says it already";
    ASSERT_TRUE(waitUntil([&] { return tabs->tabToolTip(0).contains("make"); }));
    EXPECT_FALSE(tabs->tabToolTip(0).contains("<b>")) << tabs->tabToolTip(0).toStdString();
    ASSERT_TRUE(dotIs(Glyph::None)) << "the program ended";
    EXPECT_TRUE(waitUntil([&] { return tabs->tabToolTip(0).isEmpty(); }));

    // Finished: there until a key is pressed, a modifier not counted.
    pane->writeCommand("sh -c \"" + report("state=done:app=make") + "; sleep 0.3\"");
    ASSERT_TRUE(dotIs(Glyph::Bash));
    for (int i = 0; i < 100; ++i) QTest::qWait(10);
    EXPECT_EQ(bar->indicatorAt(0).glyph, Glyph::Bash) << "it ended with its program";
    QTest::keyClick(pane, Qt::Key_Shift);
    EXPECT_EQ(bar->indicatorAt(0).glyph, Glyph::Bash);
    QTest::keyClick(pane, Qt::Key_Return);
    EXPECT_EQ(bar->indicatorAt(0).glyph, Glyph::None);

    // Blocked in a tab behind another.
    ASSERT_TRUE(QMetaObject::invokeMethod(w.get(), "newTab"));
    pane->writeCommand("sh -c \"" + report("state=blocked:kind=auth:app=brew") + "; sleep 3; "
                       + report("state=blocked:kind=question:app=brew") + "; sleep 60\"");
    ASSERT_TRUE(dotIs(Glyph::AwaitingInput));
    EXPECT_TRUE(waitUntil([&] { return w->windowTitle().startsWith("(1 waiting) "); })) << w->windowTitle().toStdString();
    EXPECT_TRUE(waitUntil([&] { return ants_test::slurpBytes(notice).contains("The program “brew” is waiting for your answer."); }));
    auto *list = w->findChild<TabListPanel *>();
    ASSERT_NE(list, nullptr);
    const auto listSays = [&](const char *text) {
        return waitUntil([&] {
            for (QTreeWidgetItemIterator it(list->treeForTest()); *it; ++it)
                if ((*it)->toolTip(0).contains(text)) return true;
            return false;
        });
    };
    EXPECT_TRUE(listSays("brew: needs you to sign in"));
    auto *waiting = w->findChild<ClaudeWaitingPage *>();
    ASSERT_NE(waiting, nullptr);
    waiting->refresh();
    EXPECT_TRUE(waitUntil([&] {
        for (const QLabel *label : waiting->findChildren<QLabel *>())
            if (label->text().contains("brew: needs you to sign in")) return true;
        return false;
    }));
    EXPECT_TRUE(listSays("brew: asks you a question"));
}

// INV-3
TEST_F(ProgramStatusWindow, TheNextProgramKeepsItsOwnReport) {
    ASSERT_NO_FATAL_FAILURE(open());
    // Each prints something: the terminal looks at who is in front when output comes.
    pane->writeCommand(program("echo; sleep 0.3") + "; echo; read -t 0.05; " + program(report("state=working") + "; sleep 3"));
    ASSERT_TRUE(dotIs(Glyph::Thinking));
    QTest::qWait(400);
    EXPECT_EQ(bar->indicatorAt(0).glyph, Glyph::Thinking) << "it went with the program before it";
    EXPECT_TRUE(dotIs(Glyph::None));
}

// INV-7
TEST_F(ProgramStatusWindow, ClaudesOwnStateWins) {
    const QString claude = box.tmp.filePath("claude");
    ASSERT_TRUE(QFile::link(QStandardPaths::findExecutable("sleep"), claude));
    ASSERT_NO_FATAL_FAILURE(open());
    pane->writeCommand(program(report("state=blocked:app=brew") + "; sleep 1; exec " + claude + " 60"));
    ASSERT_TRUE(waitUntil([this] { return !bar->indicatorAt(0).program.isEmpty(); }));
    ASSERT_TRUE(waitUntil([this] { return bar->indicatorAt(0).program.isEmpty(); }));
    EXPECT_NE(bar->indicatorAt(0).glyph, Glyph::None);
    EXPECT_TRUE(waitUntil([this] { return tabs->tabToolTip(0).contains("Claude"); })) << tabs->tabToolTip(0).toStdString();
    EXPECT_TRUE(waitUntil([this] { return !w->windowTitle().contains("waiting"); }));
    const pid_t running = ClaudeIntegration::findClaudeChildPid(pane->shellPid());
    ASSERT_GT(running, 0);
    ::kill(running, SIGKILL);
}

// INV-7
TEST_F(ProgramStatusWindow, TheSettingHidesTheDot) {
    Config().setClaudeTabStatusIndicator(false);
    ASSERT_NO_FATAL_FAILURE(open());
    pane->writeCommand(program(report("state=blocked:progress=40") + "; sleep 60"));
    ASSERT_TRUE(waitUntil([this] { return w->windowTitle().startsWith("(1 waiting) "); }));
    EXPECT_EQ(bar->indicatorAt(0).glyph, Glyph::None);
    EXPECT_TRUE(tabs->tabToolTip(0).isEmpty());
    EXPECT_FALSE(tabs->tabIcon(0).isNull()) << "the progress is shown nowhere on the tab";
}

// INV-3 and INV-7
TEST_F(ProgramStatusWindow, TheActivePaneSpeaksForItsTab) {
    ASSERT_NO_FATAL_FAILURE(open());
    ASSERT_TRUE(QMetaObject::invokeMethod(w.get(), "splitHorizontal"));
    TerminalWidget *second = nullptr;
    for (auto *t : w->findChildren<TerminalWidget *>())
        if (t != pane) second = t;
    ASSERT_NE(second, nullptr);
    pane->setFocus();
    // It takes the shell's place, so its end is the shell's.
    pane->writeCommand("exec " + program(report("state=blocked:app=brew") + "; sleep 3"));
    const auto told = [this](bool yes) {
        return waitUntil([&] {
            return tabs->tabToolTip(0).contains("brew") == yes && (bar->indicatorAt(0).program.isEmpty() != yes);
        });
    };
    const QPointer<TerminalWidget> first(pane);
    ASSERT_TRUE(told(true));
    second->setFocus();
    ASSERT_TRUE(told(false));
    ASSERT_TRUE(first) << "only the end of its shell changed the tab";
    pane->setFocus();
    ASSERT_TRUE(told(true));
    QWidget other;   // no focus change tells the window of the pane's end
    other.show();
    other.activateWindow();
    ASSERT_TRUE(waitUntil([&] { return other.isActiveWindow(); }));
    ASSERT_TRUE(first && told(true));
    EXPECT_TRUE(told(false)) << "its shell ended";
    EXPECT_TRUE(waitUntil([this] { return !w->windowTitle().contains("waiting"); }));
}
