#include "sessionmemory.h"
#include "sessionmanagerdialog.h"

#include "../../_support/testfiles.h"
#include "../../_support/window_sandbox.h"

#include <gtest/gtest.h>

#include <QProcess>
#include <QSignalSpy>

using namespace sessionmemory;

namespace {

const QString kId = "01234567-89ab-cdef-0123-456789abcdef";

bool process(const QTemporaryDir &root, int pid, int parent, int kb) {
    const QString path = root.filePath(QString::number(pid));
    return ants_test::writeFile(path + "/stat", QString("%1 (a ) b) S %2 0 0 0 0 0 0 0 0 0 3 7 0 0 0 0 0 9\n")
        .arg(pid).arg(parent))
        && ants_test::writeFile(path + "/smaps_rollup", QString("Rss: 9000 kB\nPss:  %1 kB\n").arg(kb));
}

SessionMonitor::Tab idle(pid_t shell, int minutes) {
    SessionMonitor::Tab tab;
    tab.facts = {shell, shell + 1, kId, "/tmp/" + kId + ".jsonl", 123};
    tab.state.state = ClaudeState::Idle;
    tab.state.idleSinceMs = QDateTime::currentMSecsSinceEpoch() - minutes * 60000;
    tab.title = QString::number(shell);
    return tab;
}

SessionMonitor::Actions fakeActions(QList<pid_t> &signalsSent) {
    return {[](const auto &facts) {
                return ParkedRecord{facts.sessionId, "/tmp", {}, facts.claudePid};
            },
            [&signalsSent](pid_t pid, int timeout, qulonglong start) {
                if (timeout == 10000 && start == 123) signalsSent << pid;
                return ParkResult::Exited;
            }};
}

}  // namespace

TEST(SessionManager, Inv1TreeSumsEveryDescendantOnce) {
    QTemporaryDir root;
    ASSERT_TRUE(root.isValid());
    ASSERT_TRUE(process(root, 10, 1, 10) && process(root, 11, 10, 20) && process(root, 12, 11, 40));
    ASSERT_TRUE(process(root, 20, 21, 8) && process(root, 21, 20, 16));
    ASSERT_TRUE(ants_test::writeFile(root.filePath("meminfo"), "MemTotal: 1234 kB\nMemAvailable:  321 kB\n"));
    EXPECT_EQ(memAvailableKb(root.path()), 321);
    const auto trees = sampleTrees({10, 11, 20}, root.path());
    EXPECT_EQ(trees.value(10).pssKb, 70);
    EXPECT_EQ(trees.value(10).cpuTicks, 30);
    EXPECT_EQ(trees.value(11).pssKb, 60);
    EXPECT_EQ(trees.value(20).pssKb, 24);
    EXPECT_EQ(trees.value(20).processes, 2);
    EXPECT_FALSE(trees.value(20).capped);
    ASSERT_TRUE(ants_test::writeFile(root.filePath("12/smaps_rollup"), ""));
    ASSERT_TRUE(ants_test::writeFile(root.filePath("12/status"), "VmRSS: 7 kB\n"));
    const auto fallback = sampleTrees({10}, root.path()).value(10);
    EXPECT_TRUE(fallback.approximate);
    EXPECT_EQ(fallback.pssKb, 37);
}

TEST(SessionManager, Inv2WalkIsCapped) {
    QTemporaryDir root;
    ASSERT_TRUE(root.isValid());
    for (int pid = 1; pid <= 300; ++pid) ASSERT_TRUE(process(root, pid, pid - 1, 1)) << pid;
    const auto tree = sampleTrees({1}, root.path()).value(1);
    EXPECT_TRUE(tree.capped);
    EXPECT_EQ(tree.processes, 256);
    EXPECT_EQ(tree.pssKb, 256);
}

TEST(SessionManager, Inv3VerdictTable) {
    using V = ParkVerdict;
    using S = ClaudeState;
    struct Case { ParkInput input; V manual, automatic; };
    const Case cases[] = {
        {{S::NotRunning, true, false, 0, false, 1000, true}, V::NotRunning, V::NotRunning},
        {{S::Thinking, true, false, 0, false, 1000, true}, V::NoSession, V::NoSession},
        {{S::Thinking, true, true, 0, false, 1000, true}, V::WaitingOnUser, V::WaitingOnUser},
        {{S::Thinking, false, true, 0, false, 1000, true}, V::Busy, V::Busy},
        {{S::Idle, false, true, 0, false, 1000, true}, V::DraftInComposer, V::DraftInComposer},
        {{S::Idle, false, true, 0, true, 1000, true}, V::ChildrenBusy, V::ChildrenBusy},
        {{S::Idle, false, true, 99, true, 999, true}, V::Ok, V::TooRecent},
        {{S::Idle, false, true, 100, true, 999, true}, V::Ok, V::Focused},
        {{S::Idle, false, true, 100, true, 999, false}, V::Ok, V::Ok}
    };
    for (const auto &c : cases) {
        EXPECT_EQ(parkVerdict(c.input, false, 100), c.manual) << &c - cases;
        EXPECT_EQ(parkVerdict(c.input, true, 100), c.automatic) << &c - cases;
    }
    EXPECT_EQ(parkVerdict(cases[8].input, false, 100, 999), V::ChildrenBusy);
}

TEST(SessionManager, Inv4ParkSignalsClaudeOnly) {
    QProcess shell;
    shell.start("sh", {"-s"});
    ASSERT_TRUE(shell.waitForStarted());
    shell.write("sleep 300 & echo $!\n");
    ASSERT_TRUE(shell.waitForReadyRead());
    const pid_t child = shell.readLine().trimmed().toInt();
    ASSERT_GT(child, 1);
    const auto start = ClaudeIntegration::processStartTicks(child);
    ASSERT_TRUE(start.has_value());
    EXPECT_EQ(terminateAndWait(child, 500, *start + 1), ParkResult::NoSuchProcess);
    EXPECT_EQ(ClaudeIntegration::processStartTicks(child), start);
    EXPECT_EQ(terminateAndWait(child, 5000), ParkResult::Exited);
    shell.write("wait; echo alive\n");
    ASSERT_TRUE(shell.waitForReadyRead());
    EXPECT_EQ(shell.readLine().trimmed(), "alive");
    EXPECT_FALSE(ClaudeIntegration::processStartTicks(child).has_value());
    shell.closeWriteChannel();
    ASSERT_TRUE(shell.waitForFinished());

    QProcess stubborn;
    stubborn.start("sh", {"-s"});
    ASSERT_TRUE(stubborn.waitForStarted());
    stubborn.write("trap '' TERM; echo ready\n");
    ASSERT_TRUE(stubborn.waitForReadyRead());
    EXPECT_EQ(stubborn.readLine().trimmed(), "ready");
    EXPECT_EQ(terminateAndWait(stubborn.processId(), 500), ParkResult::StillRunning);
    stubborn.write("echo alive\n");
    ASSERT_TRUE(stubborn.waitForReadyRead());
    EXPECT_EQ(stubborn.readLine().trimmed(), "alive");
    stubborn.closeWriteChannel();
    ASSERT_TRUE(stubborn.waitForFinished());

    auto tab = idle(42, 12);
    QList<pid_t> sent;
    SessionMonitor monitor([&] { return QList{tab}; }, fakeActions(sent));
    QSignalSpy done(&monitor, &SessionMonitor::parkFinished);
    monitor.park(tab.facts, false);
    tab.lastKeystrokeMs = tab.state.idleSinceMs;
    ASSERT_TRUE(ants_test::waitUntil([&] { return !monitor.parking(); }));
    EXPECT_TRUE(sent.isEmpty()) << "A draft arrived during preparation";
    tab.lastKeystrokeMs = -1;
    tab.mayHoldDraft = true;
    EXPECT_EQ(monitor.verdict(monitor.rows().first(), false), ParkVerdict::DraftInComposer);
    tab.mayHoldDraft = false;
    monitor.park(tab.facts, false);
    ++tab.facts.startTicks;
    ASSERT_TRUE(ants_test::waitUntil([&] { return !monitor.parking(); }));
    EXPECT_TRUE(sent.isEmpty()) << "The process changed during preparation";
    --tab.facts.startTicks;
    monitor.park(tab.facts, false);
    monitor.forget(42);
    ASSERT_TRUE(ants_test::waitUntil([&] { return !monitor.parking(); }));
    EXPECT_TRUE(sent.isEmpty()) << "The shell was untracked during preparation";
    done.clear();
    monitor.park(tab.facts, false);
    ASSERT_TRUE(ants_test::waitUntil([&] { return !done.isEmpty(); }));
    EXPECT_EQ(sent, QList<pid_t>{43});
    EXPECT_TRUE(monitor.parkedRecord(42));
    tab.facts.claudePid++;
    monitor.reconcile(42);
    EXPECT_FALSE(monitor.parkedRecord(42));

    auto actions = fakeActions(sent);
    actions.terminate = [](pid_t, int, qulonglong) { return ParkResult::StillRunning; };
    SessionMonitor failed([&] { return QList{tab}; }, actions);
    QSignalSpy outcome(&failed, &SessionMonitor::parkFinished);
    failed.park(tab.facts, false);
    ASSERT_TRUE(ants_test::waitUntil([&] { return !outcome.isEmpty(); }));
    EXPECT_EQ(outcome.first().at(1).value<ParkResult>(), ParkResult::StillRunning);
    EXPECT_FALSE(failed.parkedRecord(42));
    const auto tabs = ants_test::slurpFile(ANTS_SOURCE_DIR "/src/mainwindow_tablist.cpp");
    const auto provider = ants_test::slurpFunctionBody(tabs, "void MainWindow::makeSessionManager(");
    EXPECT_TRUE(ants_test::contains(provider, "t->mayHoldDraft()")) << "Mouse paste leaves no keystroke";
}

TEST(SessionManager, Inv5ResumeCommand) {
    ParkedRecord record{kId, "/tmp/a b'c", allowedFlags({"claude", "--model", "a b", "--print",
        "--permission-mode", "plan", "--add-dir", "d'ir", "--dangerously-skip-permissions"}), 12};
    EXPECT_EQ(resumeCommand(record), "cd '/tmp/a b'\\''c' && claude --resume " + kId
        + " --model 'a b' --permission-mode plan --add-dir 'd'\\''ir' --dangerously-skip-permissions");
    record.sessionId = "x; rm -rf ~";
    EXPECT_TRUE(resumeCommand(record).isEmpty());
    record.sessionId = kId + "\n";
    EXPECT_TRUE(resumeCommand(record).isEmpty());
    record.sessionId = kId;
    record.cwd += "\r";
    EXPECT_TRUE(resumeCommand(record).isEmpty());
    EXPECT_TRUE(allowedFlags({"claude", "--model", "--print", "--", "--dangerously-skip-permissions"}).isEmpty());
}

TEST(SessionManager, Inv6LevelHysteresis) {
    using L = MemLevel;
    L level = L::Ok;
    for (auto [mb, expected] : QList<QPair<int, L>>{
        {4096,L::Ok}, {4095,L::Low}, {4608,L::Low}, {2560,L::Low}, {2559,L::Critical},
        {3072,L::Critical}, {3073,L::Low}, {4609,L::Ok}, {2000,L::Critical}, {5000,L::Ok}}) {
        level = nextLevel(level, mb * 1024, 4096 * 1024, 2560 * 1024);
        EXPECT_EQ(level, expected) << mb;
    }
}

TEST(SessionManager, Inv7AutoParkPicksLongestIdle) {
    QList tabs{idle(10, 15), idle(20, 30), idle(30, 60), idle(40, 90)};
    tabs[2].focused = true;
    tabs[3].state.awaitingInput = true;
    SessionMonitor monitor([&] { return tabs; });
    QList<pid_t> picked;
    const auto park = [&](const auto &facts) { picked << facts.shellPid; };
    monitor.observe(3000 * 1024, 0, park);
    EXPECT_TRUE(picked.isEmpty());
    monitor.observe(1000 * 1024, 5000, park);
    monitor.observe(1000 * 1024, 10000, park);
    EXPECT_EQ(picked, QList<pid_t>{20});
    tabs.removeAt(1);
    monitor.observe(1000 * 1024, 15000, park);
    EXPECT_EQ(picked, (QList<pid_t>{20, 10}));
    Config::SessionManagerSettings settings;
    settings.autoPark = false;
    monitor.configure(settings);
    monitor.observe(1000 * 1024, 25000, park);
    EXPECT_EQ(picked.size(), 2);
    settings.autoPark = true;
    monitor.configure(settings);
    QSignalSpy notices(&monitor, &SessionMonitor::message);
    monitor.observe(5000 * 1024, 30000, park);
    monitor.observe(4000 * 1024, 35000, park);
    monitor.observe(3900 * 1024, 40000, park);
    EXPECT_EQ(notices.size(), 1) << "One warning per low period";
    tabs.clear();
    monitor.observe(2000 * 1024, 45000, park);
    monitor.observe(2000 * 1024, 55000, park);
    EXPECT_EQ(notices.size(), 2) << "Nothing parkable should be announced just once";
    EXPECT_EQ(picked.size(), 2);
}

TEST(SessionManager, Inv8ConfigKeysAndReload) {
    ants_test::WindowSandbox box;
    ASSERT_TRUE(box.init());
    box.guard.setTestMode(false);
    Config config;
    const auto defaults = config.sessionManager();
    EXPECT_TRUE(defaults.enabled);
    EXPECT_TRUE(defaults.autoPark);
    EXPECT_EQ(defaults.warnMb, 4096);
    EXPECT_EQ(defaults.criticalMb, 2560);
    EXPECT_EQ(defaults.minIdleMinutes, 10);
    EXPECT_EQ(defaults.busyCpuMs, 1000);
    const Config::SessionManagerSettings changed{false, 5000, 3200, false, 20, 555};
    config.setSessionManager(changed);
    EXPECT_EQ(Config().sessionManager(), changed);
    const auto saved = QJsonDocument::fromJson(ants_test::slurpBytes(Config::configPath())).object();
    EXPECT_FALSE(saved.value("session_manager_enabled").toBool(true));
    EXPECT_FALSE(saved.value("session_manager_auto_park").toBool(true));
    EXPECT_EQ(saved.value("session_manager_warn_mb").toInt(), 5000);
    EXPECT_EQ(saved.value("session_manager_critical_mb").toInt(), 3200);
    EXPECT_EQ(saved.value("session_manager_auto_park_min_idle_min").toInt(), 20);
    EXPECT_EQ(saved.value("session_manager_busy_cpu_ms").toInt(), 555);
    const auto main = ants_test::slurpFile(ANTS_SOURCE_DIR "/src/mainwindow.cpp");
    const auto menus = ants_test::slurpFile(ANTS_SOURCE_DIR "/src/mainwindow_menus.cpp");
    EXPECT_TRUE(ants_test::contains(main, "m_sessionManagerAction->setShortcut("));
    EXPECT_TRUE(ants_test::contains(menus, "m_config.keybinding(\"session_manager\")"));
    const auto reload = ants_test::slurpFunctionBody(main, "void MainWindow::onConfigFileChanged(");
    const auto apply = ants_test::slurpFunctionBody(menus, "&SettingsDialog::settingsChanged");
    for (const auto &path : {reload, apply})
        EXPECT_TRUE(ants_test::contains(path, "m_sessionManager->applyConfig(m_config)")) << path;
}

TEST(SessionManager, Inv9OnlyTheBuilderResumesParked) {
    const QString ui = ants_test::slurpQString(ANTS_SOURCE_DIR "/src/sessionmanagerdialog.cpp");
    const QString monitor = ants_test::slurpQString(ANTS_SOURCE_DIR "/src/sessionmemory.cpp");
    const QString menu = ants_test::slurpQString(ANTS_SOURCE_DIR "/src/mainwindow_tabcolors.cpp");
    EXPECT_TRUE(menu.contains("m_sessionManager->resume("));
    EXPECT_TRUE(ui.contains("controller->resume("));
    EXPECT_EQ(ui.count("writeCommand("), 1);
    EXPECT_TRUE(ui.contains("writeCommand(sessionmemory::resumeCommand(*record))"));
    EXPECT_FALSE(ui.contains("--resume"));
    EXPECT_FALSE(monitor.contains("writeCommand("));
    EXPECT_EQ(monitor.count("--resume"), 1);
    const auto prepare = ants_test::slurpFunctionBody(monitor.toStdString(), "ParkedRecord preparePark(");
    EXPECT_TRUE(ants_test::contains(prepare, "findClaudeChildPid(facts.shellPid) != pid"));
    EXPECT_TRUE(ants_test::contains(prepare, "processStartTicks(pid) != facts.startTicks"));
    EXPECT_TRUE(ants_test::contains(prepare, "const QString cwd = workingDirectory(pid)"));
    EXPECT_TRUE(ants_test::contains(prepare, "facts.sessionId, cwd, allowedFlags(args), pid"));
    EXPECT_TRUE(ants_test::contains(prepare, "/proc/%1/cmdline"));
    EXPECT_TRUE(monitor.contains("/proc/%1/cwd"));
    const auto tracker = ants_test::slurpQString(ANTS_SOURCE_DIR "/src/claudetabtracker.cpp");
    EXPECT_TRUE(tracker.contains("QFileInfo(path).completeBaseName()"));
    EXPECT_TRUE(monitor.contains("SYS_pidfd_send_signal, fd, SIGTERM"));
    EXPECT_FALSE(monitor.contains("SIGKILL"));
}

TEST(SessionManager, Inv10EnabledStopsAndStarts) {
    ants_test::WindowSandbox box;
    ASSERT_TRUE(box.init());
    box.guard.setTestMode(false);
    QList<pid_t> sent;
    SessionManagerController controller([] { return QList{idle(42, 30)}; }, fakeActions(sent));
    controller.applyConfig(Config::defaults());
    QPointer<SessionMonitor> first = controller.monitor();
    ASSERT_TRUE(first);
    first->park(idle(42, 30).facts, false);
    ASSERT_TRUE(ants_test::waitUntil([&] { return !first->parking(); }));
    ASSERT_TRUE(first->parkedRecord(42));
    QPointer<SessionManagerDialog> window = controller.open();
    ASSERT_TRUE(window && window->isVisible());
    controller.setEnabled(false);
    EXPECT_FALSE(controller.monitor());
    EXPECT_TRUE(window.isNull());
    EXPECT_TRUE(first.isNull());
    controller.setEnabled(true);
    ASSERT_TRUE(controller.monitor());
    EXPECT_TRUE(controller.monitor()->active());
    EXPECT_FALSE(controller.monitor()->parkedRecord(42));
}
