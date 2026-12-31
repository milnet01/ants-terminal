#include "sessionmanagerdialog.h"
#include "sessionmemory.h"
#include "terminalwidget.h"

#include "../../_support/testfiles.h"
#include "../../_support/window_sandbox.h"

#include <gtest/gtest.h>

#include <QApplication>
#include <QClipboard>
#include <QJsonArray>
#include <QKeyEvent>
#include <QProcess>
#include <QPushButton>
#include <QScopeGuard>
#include <QSemaphore>
#include <QSignalSpy>
#include <QTreeWidget>

#include <future>
#include <poll.h>
#include <sys/wait.h>
#include <unistd.h>

using namespace sessionmemory;

namespace {

const QString kId = "01234567-89ab-cdef-0123-456789abcdef";

bool process(const QTemporaryDir &root, int pid, int parent, int kb, qulonglong start = 9, int cpu = 3) {
    const QString path = root.filePath(QString::number(pid));
    return ants_test::writeFile(path + "/stat", QString("%1 (a ) b) S %2 0 0 0 0 0 0 0 0 0 %4 7 0 0 0 0 0 0 %3\n")
        .arg(pid).arg(parent).arg(start).arg(cpu))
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

SessionMonitor::Actions fakeActions(QList<pid_t> &signalsSent, int shell = 42) {
    auto root = std::make_shared<QTemporaryDir>();
    EXPECT_TRUE(process(*root, shell, 1, 1) && process(*root, shell + 1, shell, 1, 123));
    return {[root](const auto &facts) {
                return ParkedRecord{facts.sessionId, "/tmp", {}, facts.claudePid};
            },
            [&signalsSent](pid_t pid, int timeout, qulonglong start) {
                if (timeout == 10000 && start == 123) signalsSent << pid;
                return ParkResult::Exited;
            },
            [](pid_t) { return ClaudeIntegration::RecordedSession{kId, true}; }, root->path()};
}

void prime(SessionMonitor &monitor, const SessionMonitor::Tab &tab, int count = 13) {
    TreeSample sample;
    sample.counters[tab.facts.claudePid] = 1;
    for (int i = 0; i < count; ++i) monitor.recordSample(tab.facts, sample, {kId, true});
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
        {{S::NotRunning, true, false, 0, false, 1000, true, 0, false, true, 12}, V::NotRunning, V::NotRunning},
        {{S::Thinking, true, false, 0, false, 1000, true, 0, false, true, 12}, V::NoSession, V::NoSession},
        {{S::Thinking, true, true, 0, false, 1000, true, 0, false, true, 12}, V::WaitingOnUser, V::WaitingOnUser},
        {{S::Thinking, false, true, 0, false, 1000, true, 0, false, true, 12}, V::Busy, V::Busy},
        {{S::Idle, false, true, 0, false, 1000, true, 0, false, true, 12}, V::DraftInComposer, V::DraftInComposer},
        {{S::Idle, false, true, 0, true, 1000, true, 0, false, true, 12}, V::ChildrenBusy, V::ChildrenBusy},
        {{S::Idle, false, true, 0, true, 0, true, 0, false, false, 0}, V::Unconfirmed, V::Unconfirmed},
        {{S::Idle, false, true, 0, true, 0, true, 0, false, true, 0}, V::Measuring, V::Measuring},
        {{S::Idle, false, true, 99, true, 999, true, 0, false, true, 12}, V::Ok, V::TooRecent},
        {{S::Idle, false, true, 100, true, 999, true, 0, false, true, 12}, V::Ok, V::Focused},
        {{S::Idle, false, true, 100, true, 999, false, 0, false, true, 12}, V::Ok, V::Ok}
    };
    for (const auto &c : cases) {
        EXPECT_EQ(parkVerdict(c.input, false, 100), c.manual) << &c - cases;
        EXPECT_EQ(parkVerdict(c.input, true, 100), c.automatic) << &c - cases;
    }
    EXPECT_EQ(parkVerdict(cases[10].input, false, 100, 999), V::ChildrenBusy);
    auto tab = idle(42, 20);
    SessionMonitor monitor([&] { return QList{tab}; });
    prime(monitor, tab);
    const auto now = QDateTime::currentMSecsSinceEpoch();
    for (bool automatic : {false, true}) {
        tab.lastKeystrokeMs = now - 4 * 60000;
        EXPECT_EQ(monitor.verdict(monitor.rows().first(), automatic), V::DraftInComposer);
        tab.lastKeystrokeMs = now - 6 * 60000;
        EXPECT_EQ(monitor.verdict(monitor.rows().first(), automatic), V::Ok);
        tab.mayHoldDraft = true;
        EXPECT_EQ(monitor.verdict(monitor.rows().first(), automatic), V::DraftInComposer);
        tab.mayHoldDraft = false;
    }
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
    prime(monitor, tab);
    QSignalSpy done(&monitor, &SessionMonitor::parkFinished);
    monitor.park(tab.facts, false);
    tab.lastKeystrokeMs = QDateTime::currentMSecsSinceEpoch();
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
    prime(monitor, tab);
    done.clear();
    monitor.park(tab.facts, false);
    ASSERT_TRUE(ants_test::waitUntil([&] { return !done.isEmpty(); }));
    EXPECT_EQ(sent, QList<pid_t>{43});
    EXPECT_TRUE(monitor.parkedRecord(42));
    tab.facts.claudePid++;
    monitor.reconcile(42);
    prime(monitor, tab);
    EXPECT_FALSE(monitor.parkedRecord(42));

    tab = idle(42, 12);
    auto actions = fakeActions(sent);
    actions.terminate = [](pid_t, int, qulonglong) { return ParkResult::StillRunning; };
    SessionMonitor failed([&] { return QList{tab}; }, actions);
    prime(failed, tab);
    QSignalSpy outcome(&failed, &SessionMonitor::parkFinished);
    failed.park(tab.facts, false);
    ASSERT_TRUE(ants_test::waitUntil([&] { return !outcome.isEmpty(); }));
    EXPECT_EQ(outcome.first().at(1).value<ParkResult>(), ParkResult::StillRunning);
    EXPECT_TRUE(failed.rows().first().waiting);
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
    for (const auto &tab : tabs) prime(monitor, tab);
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

TEST(SessionManager, Inv11QuietWorkStaysRunning) {
    auto tab = idle(40, 30);
    SessionMonitor monitor([&] { return QList{tab}; });
    prime(monitor, tab);
    using State = ClaudeTabTracker::ShellState;
    for (auto count : {&State::backgroundShells, &State::backgroundAgents, &State::backgroundMonitors}) {
        tab.state.*count = 1;
        for (bool automatic : {false, true})
            EXPECT_EQ(monitor.verdict(monitor.rows().first(), automatic), ParkVerdict::ChildrenBusy);
        tab.state.*count = 0;
    }
    QTemporaryDir root;
    ASSERT_TRUE(root.isValid());
    // Claude (41) runs a server (42) it started with.
    ASSERT_TRUE(process(root, 40, 1, 10) && process(root, 41, 40, 2) && process(root, 42, 41, 1));
    ASSERT_TRUE(QFile::link("/bin/node", root.filePath("42/exe")));
    const auto read = [&] { return sampleTrees({40}, root.path(), {{40, 41}}).value(40); };
    EXPECT_FALSE(read().otherDescendant);
    // A server's own children belong to it.
    ASSERT_TRUE(process(root, 43, 42, 2, 999999));
    EXPECT_FALSE(read().otherDescendant);
    // Started a day into the session, not with it.
    ASSERT_TRUE(process(root, 44, 41, 2, 999999) && QFile::link("/bin/node", root.filePath("44/exe")));
    EXPECT_TRUE(read().otherDescendant);
    // Started with Claude, but by a shell, or by a program nobody can name.
    ASSERT_TRUE(process(root, 44, 41, 2) && QFile::remove(root.filePath("44/exe")));
    EXPECT_TRUE(read().otherDescendant);
    ASSERT_TRUE(QFile::link("/bin/bash (deleted)", root.filePath("44/exe")));
    const auto tree = read();
    EXPECT_TRUE(tree.otherDescendant);
    monitor.recordSample(tab.facts, tree, {kId, true});
    const auto row = monitor.rows().first();
    EXPECT_EQ(monitor.verdict(row, false), ParkVerdict::Ok);
    EXPECT_EQ(monitor.verdict(row, true), ParkVerdict::ChildrenBusy);
}

TEST(SessionManager, Inv12FailedSessionYields) {
    QList tabs{idle(10, 30), idle(20, 20)};
    QList<pid_t> sent, picked;
    auto actions = fakeActions(sent, 10);
    actions.terminate = [](pid_t, int, qulonglong) { return ParkResult::StillRunning; };
    SessionMonitor monitor([&] { return tabs; }, actions);
    for (const auto &tab : tabs) prime(monitor, tab);
    const auto pick = [&](const auto &facts) { picked << facts.shellPid; };
    monitor.observe(1, 0, [&](const auto &facts) { pick(facts); monitor.park(facts, true); });
    ASSERT_TRUE(ants_test::waitUntil([&] { return !monitor.parking(); }));
    monitor.observe(1, 10000, pick);
    EXPECT_EQ(picked, (QList<pid_t>{10, 20}));
    tabs[0].state.state = ClaudeState::Thinking;
    monitor.reconcile(10);
    tabs[0].state.state = ClaudeState::Idle;
    monitor.observe(1, 20000, pick);
    EXPECT_EQ(picked.last(), 10);
    actions.prepare = [keep = actions.prepare](const auto &) { return ParkedRecord{}; };
    SessionMonitor missing([&] { return tabs; }, actions);
    for (const auto &tab : tabs) prime(missing, tab);
    missing.observe(1, 0, [&](const auto &facts) { missing.park(facts, true); });
    ASSERT_TRUE(ants_test::waitUntil([&] { return !missing.parking(); }));
    missing.observe(1, 10000, pick);
    EXPECT_EQ(picked.last(), 20);
    ++tabs[0].facts.startTicks;
    prime(missing, tabs[0]);
    missing.observe(1, 20000, pick);
    EXPECT_EQ(picked.last(), 10);
}

TEST(SessionManager, Inv13CheckAgainAfterApproval) {
    const auto tab = idle(42, 30);
    using Live = ClaudeIntegration::RecordedSession;
    for (const auto &changed : {Live{kId, false}, Live{"different", true}, Live{}}) {
        int reads = 0;
        QList<pid_t> sent;
        auto actions = fakeActions(sent);
        actions.readSession = [&](pid_t) { return ++reads == 1 ? Live{kId, true} : changed; };
        SessionMonitor monitor([&] { return QList{tab}; }, actions);
        prime(monitor, tab);
        monitor.park(tab.facts, false);
        ASSERT_TRUE(ants_test::waitUntil([&] { return !monitor.parking(); }));
        EXPECT_TRUE(sent.isEmpty()) << "Claude changed while waiting";
        EXPECT_EQ(reads, 2);
        EXPECT_FALSE(monitor.parkedRecord(42));
    }
    const auto src = ants_test::slurpFile(ANTS_SOURCE_DIR "/src/sessionmemory.cpp");
    const auto park = ants_test::slurpFunctionBody(src, "void SessionMonitor::park(");
    const auto decision = park.find("decision.tryAcquire");
    EXPECT_TRUE(decision < park.rfind("confirmed()") && park.rfind("confirmed()") < park.find("terminateAndWait("));
}

TEST(SessionManager, RetainUntilClaudeRuns) {
    auto tab = idle(42, 30);
    QList<pid_t> sent;
    SessionMonitor monitor([&] { return QList{tab}; }, fakeActions(sent));
    prime(monitor, tab);
    monitor.park(tab.facts, false);
    ASSERT_TRUE(ants_test::waitUntil([&] { return !monitor.parking(); }));
    ASSERT_TRUE(monitor.parkedRecord(42));
    ++tab.facts.claudePid;
    monitor.reconcile(42);
    monitor.recordSample(tab.facts, {}, {});
    EXPECT_TRUE(monitor.parkedRecord(42)) << "Another process merely looks like Claude";
    prime(monitor, tab);
    EXPECT_FALSE(monitor.parkedRecord(42));
}

TEST(SessionManager, Inv15BroadcastTracksDraft) {
    const auto tabs = ants_test::slurpFile(ANTS_SOURCE_DIR "/src/mainwindow_tabs.cpp");
    const auto body = ants_test::slurpFunctionBody(tabs, "setBroadcastCallback(");
    EXPECT_TRUE(ants_test::contains(body, "t->receiveBroadcast(bytes, event)"));
    const auto widget = ants_test::slurpFile(ANTS_SOURCE_DIR "/src/terminalwidget.cpp");
    const auto receive = ants_test::slurpFunctionBody(widget, "void TerminalWidget::receiveBroadcast(");
    EXPECT_TRUE(ants_test::contains(receive, "noteDraftKey(event, data)"));
}

TEST(SessionManager, Inv16ClaudeRecordRequired) {
    const auto tab = idle(42, 30);
    QList<pid_t> sent;
    auto actions = fakeActions(sent);
    actions.readSession = [](pid_t) { return ClaudeIntegration::RecordedSession{}; };
    SessionMonitor monitor([&] { return QList{tab}; }, actions);
    prime(monitor, tab);
    monitor.park(tab.facts, false);
    ASSERT_TRUE(ants_test::waitUntil([&] { return !monitor.parking(); }));
    EXPECT_TRUE(sent.isEmpty()) << "An argv match alone cannot authorize TERM";
    TreeSample sample;
    sample.counters[43] = 1;
    monitor.recordSample(tab.facts, sample, {});
    EXPECT_EQ(monitor.verdict(monitor.rows().first(), false), ParkVerdict::Unconfirmed);
    monitor.recordSample(tab.facts, sample, {"wrong", true});
    EXPECT_EQ(monitor.verdict(monitor.rows().first(), true), ParkVerdict::Unconfirmed);
}

TEST(SessionManager, Inv17OnlySentKeysStamp) {
    const auto widget = ants_test::slurpFile(ANTS_SOURCE_DIR "/src/terminalwidget.cpp");
    const auto press = ants_test::slurpFunctionBody(widget, "void TerminalWidget::keyPressEvent(");
    EXPECT_FALSE(ants_test::contains(press, "m_lastUserKeystrokeMs ="));
    const auto sent = ants_test::slurpFunctionBody(widget, "void TerminalWidget::noteDraftKey(");
    EXPECT_TRUE(ants_test::contains(sent, "m_lastUserKeystrokeMs ="));
}

TEST(SessionManager, Inv18RefreshKeepsControls) {
    const auto src = ants_test::slurpFile(ANTS_SOURCE_DIR "/src/sessionmanagerdialog.cpp");
    const auto refresh = ants_test::slurpFunctionBody(src, "void SessionManagerDialog::refresh(");
    EXPECT_FALSE(ants_test::contains(refresh, "m_tree->clear()"));
    EXPECT_TRUE(ants_test::contains(refresh, "m_tree->underMouse()"));
    EXPECT_TRUE(ants_test::contains(refresh, "isAncestorOf(QApplication::focusWidget())"));
    EXPECT_TRUE(ants_test::contains(refresh, "if (!interactive) m_tree->sortItems("));
}

TEST(SessionManager, Inv19MeasureBeforeParking) {
    auto tab = idle(42, 30);
    SessionMonitor monitor([&] { return QList{tab}; });
    const auto ok = [&](bool automatic) {
        return monitor.verdict(monitor.rows().first(), automatic) == ParkVerdict::Ok;
    };
    EXPECT_FALSE(ok(false));
    for (int n = 1; n <= 13; ++n) {
        prime(monitor, tab, 1);
        EXPECT_EQ(ok(false), n >= 2) << n;
        EXPECT_EQ(ok(true), n >= 13) << n;
    }
    monitor.recordSample(tab.facts, {}, {kId, true});
    EXPECT_FALSE(ok(false));
    prime(monitor, tab);
    ++tab.facts.startTicks;
    EXPECT_FALSE(ok(true)) << "Old counters cannot qualify a replacement";
}

TEST(SessionManager, Inv21EqualsFlags) {
    const auto flags = allowedFlags({"claude", "--model=foo", "--add-dir=a b", "--permission-mode=plan",
                                     "--model=", "--print=foo", "--", "--model=other"});
    EXPECT_EQ(flags, (QStringList{"--model", "foo", "--add-dir", "a b", "--permission-mode", "plan"}));
    EXPECT_TRUE(resumeCommand({kId, "/tmp", flags, 42}).endsWith("--model foo --add-dir 'a b' --permission-mode plan"));
}

TEST(SessionManager, Inv22QuitCancelsWait) {
    QProcess child;
    child.start("cat", QStringList{});
    ASSERT_TRUE(child.waitForStarted());
    std::stop_source quit;
    quit.request_stop();
    EXPECT_EQ(terminateAndWait(child.processId(), 10000, {}, quit.get_token()), ParkResult::NoSuchProcess);
    child.closeWriteChannel();
    ASSERT_TRUE(child.waitForFinished());
    EXPECT_EQ(child.exitStatus(), QProcess::NormalExit);
    // A child that acknowledges TERM but waits for us to close the pipe.
    int ready[2], hold[2];
    ASSERT_TRUE(::pipe(ready) == 0 && ::pipe(hold) == 0);
    const pid_t pid = ::fork();
    ASSERT_TRUE(pid >= 0);
    if (!pid) {
        ::close(ready[0]);
        ::close(hold[1]);
        sigset_t mask;
        sigemptyset(&mask);
        sigaddset(&mask, SIGTERM);
        const timespec timeout{10, 0};
        char byte;
        if (::sigprocmask(SIG_BLOCK, &mask, nullptr) || ::write(ready[1], "r", 1) != 1
            || ::sigtimedwait(&mask, nullptr, &timeout) != SIGTERM) _exit(1);
        ::close(ready[1]);
        _exit(::read(hold[0], &byte, 1) == 0 ? 0 : 1);
    }
    ::close(ready[1]);
    ::close(hold[0]);
    const auto cleanup = qScopeGuard([&] {
        ::close(hold[1]);
        ::close(ready[0]);
        ::waitpid(pid, nullptr, 0);
    });
    char byte;
    ASSERT_TRUE(::read(ready[0], &byte, 1) == 1);
    std::stop_source stop;
    auto result = std::async(std::launch::async, [pid, token = stop.get_token()] {
        return terminateAndWait(pid, 10000, {}, token);
    });
    pollfd ack{ready[0], POLLHUP, 0};
    ASSERT_TRUE(::poll(&ack, 1, 5000) > 0);
    stop.request_stop();
    EXPECT_EQ(result.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    EXPECT_EQ(result.get(), ParkResult::StillRunning);

    const auto tab = idle(42, 30);
    QList<pid_t> sent;
    QSemaphore prepared;
    auto finished = std::make_shared<QSemaphore>();
    {
        auto actions = fakeActions(sent);
        // The worker owns the last copy after the monitor is destroyed.
        auto guard = std::shared_ptr<void>(nullptr, [finished](void *) { finished->release(); });
        actions.prepare = [&, prepare = actions.prepare, guard](const auto &facts) {
            prepared.release();
            return prepare(facts);
        };
        SessionMonitor monitor([&] { return QList{tab}; }, actions);
        prime(monitor, tab);
        monitor.park(tab.facts, false);
        ASSERT_TRUE(prepared.tryAcquire(1, 5000));
        // No event processing here, so the approval can never arrive.
    }
    EXPECT_TRUE(finished->tryAcquire(1, 2000)) << "Worker waited for the full five-second deadline";
    EXPECT_TRUE(sent.isEmpty());
}

static bool tick(SessionMonitor &monitor) {
    QSignalSpy sampled(&monitor, &SessionMonitor::sampled);
    monitor.sample();
    return ants_test::waitUntil([&] { return !sampled.isEmpty(); });
}

TEST(SessionManager, Inv23FreshWalkProtectsWork) {
    enum Change { Unchanged, Shell, Cpu };
    for (auto change : {Unchanged, Shell, Cpu}) {
        const auto tab = idle(40, 30);
        QList<pid_t> sent;
        QTemporaryDir root;
        ASSERT_TRUE(root.isValid());
        ASSERT_TRUE(process(root, 40, 1, 10) && process(root, 41, 40, 3, 123));
        auto actions = fakeActions(sent);
        actions.procRoot = root.path();
        SessionMonitor monitor([&] { return QList{tab}; }, actions);
        ASSERT_TRUE(process(root, 42, 41, 2, 124));
        ASSERT_TRUE(QFile::link("/bin/bash", root.filePath("42/exe")));
        ASSERT_TRUE(tick(monitor));
        EXPECT_EQ(monitor.verdict(monitor.rows().first(), true), ParkVerdict::ChildrenBusy);
        ASSERT_TRUE(QDir(root.filePath("42")).removeRecursively());
        for (int i = 0; i < 13; ++i) ASSERT_TRUE(tick(monitor));
        EXPECT_EQ(monitor.verdict(monitor.rows().first(), true), ParkVerdict::Ok);
        monitor.observe(1, 0, [](const auto &) {});
        if (change == Shell) {
            ASSERT_TRUE(process(root, 42, 41, 2, 124));
            ASSERT_TRUE(QFile::link("/bin/bash", root.filePath("42/exe")));
        }
        if (change == Cpu) {
            ASSERT_TRUE(process(root, 41, 40, 3, 123, 100000));
        }
        monitor.park(tab.facts, true);
        ASSERT_TRUE(ants_test::waitUntil([&] { return !monitor.parking(); }));
        EXPECT_EQ(sent.size(), change == Unchanged ? 1 : 0) << change;
    }
}

TEST(SessionManager, Inv24RestartedHelper) {
    auto tab = idle(40, 30);
    QList<pid_t> sent;
    QTemporaryDir root;
    ASSERT_TRUE(process(root, 40, 1, 10) && process(root, 41, 40, 3, 123));
    auto actions = fakeActions(sent);
    actions.procRoot = root.path();
    SessionMonitor monitor([&] { return QList{tab}; }, actions);
    const QByteArray args = QByteArrayLiteral("node\0server.js\0one\0");
    ASSERT_TRUE(process(root, 42, 41, 2, 124));
    ASSERT_TRUE(QFile::link("/bin/node", root.filePath("42/exe")));
    ASSERT_TRUE(ants_test::writeFile(root.filePath("42/cmdline"), args));
    ASSERT_TRUE(tick(monitor));
    ASSERT_TRUE(QDir(root.filePath("42")).removeRecursively());
    ASSERT_TRUE(tick(monitor));
    ASSERT_TRUE(process(root, 43, 41, 2, 999999));
    ASSERT_TRUE(QFile::link("/bin/node", root.filePath("43/exe")));
    ASSERT_TRUE(ants_test::writeFile(root.filePath("43/cmdline"), args + "two" + '\0'));
    ASSERT_TRUE(tick(monitor));
    EXPECT_TRUE(monitor.rows().first().memory.otherDescendant);
    ASSERT_TRUE(ants_test::writeFile(root.filePath("43/cmdline"), args));
    ASSERT_TRUE(QFile::remove(root.filePath("43/exe")) && QFile::link("/bin/python", root.filePath("43/exe")));
    ASSERT_TRUE(tick(monitor));
    EXPECT_TRUE(monitor.rows().first().memory.otherDescendant);
    ASSERT_TRUE(QFile::remove(root.filePath("43/exe")) && QFile::link("/bin/node", root.filePath("43/exe")));
    for (int i = 0; i < 13; ++i) ASSERT_TRUE(tick(monitor));
    EXPECT_FALSE(monitor.rows().first().memory.otherDescendant);
    monitor.observe(1, 0, [&](const auto &facts) { monitor.park(facts, true); });
    ASSERT_TRUE(ants_test::waitUntil([&] { return !monitor.parking(); }));
    EXPECT_EQ(sent, QList<pid_t>{41});
    ASSERT_TRUE(process(root, 41, 40, 3, ++tab.facts.startTicks));
    ASSERT_TRUE(tick(monitor));
    EXPECT_TRUE(monitor.rows().first().memory.otherDescendant) << "Reused Claude PID";
}

TEST(SessionManager, Inv25LateExit) {
    enum Change { Exit, Input, Busy, Expire, Reuse };
    for (auto change : {Exit, Input, Busy, Expire, Reuse}) {
        auto tab = idle(40, 30);
        QList<pid_t> sent;
        QTemporaryDir root;
        ASSERT_TRUE(process(root, 40, 1, 10) && process(root, 41, 40, 3, 123));
        auto actions = fakeActions(sent);
        actions.procRoot = root.path();
        bool busy = false;
        actions.readSession = [&](pid_t) { return ClaudeIntegration::RecordedSession{kId, !busy}; };
        actions.terminate = [&](pid_t pid, int, qulonglong) {
            sent.append(pid);
            return ParkResult::StillRunning;
        };
        SessionMonitor monitor([&] { return QList{tab}; }, actions);
        prime(monitor, tab);
        monitor.park(tab.facts, false);
        ASSERT_TRUE(ants_test::waitUntil([&] { return !monitor.parking(); }));
        ASSERT_TRUE(monitor.rows().first().waiting);
        monitor.park(tab.facts, false);
        EXPECT_FALSE(monitor.parking());
        EXPECT_EQ(sent.size(), 1);
        if (change == Input) tab.lastKeystrokeMs = QDateTime::currentMSecsSinceEpoch();
        if (change == Busy) busy = true;
        if (change == Expire) monitor.reconcile(40, QDateTime::currentMSecsSinceEpoch() + 601000);
        ASSERT_TRUE(tick(monitor));
        EXPECT_EQ(monitor.rows().first().waiting, change == Exit || change == Reuse) << change;
        tab.facts = {40, 0, {}, {}, 0};
        tab.state.state = ClaudeState::NotRunning;
        monitor.reconcile(40);
        ASSERT_TRUE(tick(monitor));
        EXPECT_FALSE(monitor.parkedRecord(40)) << "Losing track is no proof of exit";
        if (change == Reuse) {
            ASSERT_TRUE(process(root, 41, 40, 3, 567));
        } else {
            ASSERT_TRUE(QDir(root.filePath("41")).removeRecursively());
        }
        ASSERT_TRUE(tick(monitor));
        if (change == Exit || change == Reuse) {
            const auto *record = monitor.parkedRecord(40);
            ASSERT_TRUE(record);
            EXPECT_EQ(record->sessionId, kId);
            ASSERT_FALSE(monitor.rows().isEmpty());
            EXPECT_TRUE(monitor.rows().first().parked);
        } else {
            EXPECT_TRUE(monitor.rows().isEmpty()) << change;
        }
    }
}

TEST(SessionManager, Inv26ScheduledWork) {
    ClaudeBgTaskAccum acc;
    const auto call = [&](QString name, QString id, QJsonObject input) {
        QJsonObject tool{{"type", "tool_use"}, {"name", name}, {"id", id}, {"input", input}};
        ClaudeBgTaskTracker::foldEvent(acc, {{"type", "assistant"}, {"timestamp", "2026-01-01T00:00:00Z"},
            {"message", QJsonObject{{"content", QJsonArray{tool}}}}});
    };
    const auto result = [&](QString id, QJsonObject value) {
        QJsonObject block{{"type", "tool_result"}, {"tool_use_id", id}};
        ClaudeBgTaskTracker::foldEvent(acc, {{"type", "user"}, {"toolUseResult", value},
            {"message", QJsonObject{{"content", QJsonArray{block}}}}});
    };
    const auto start = QDateTime::fromString("2026-01-01T00:00:00Z", Qt::ISODate).toMSecsSinceEpoch();
    auto tab = idle(42, 30);
    SessionMonitor monitor([&] { return QList{tab}; });
    prime(monitor, tab);
    const auto check = [&](bool pending, qint64 elapsed = 30000) {
        tab.state.scheduledWork = ClaudeBgTaskTracker::scheduledWork(acc, start, start + elapsed);
        for (bool automatic : {true, false})
            EXPECT_EQ(monitor.verdict(monitor.rows().first(), automatic),
                      pending ? ParkVerdict::ChildrenBusy : ParkVerdict::Ok) << elapsed;
        EXPECT_TRUE(ClaudeBgTaskTracker::finalize(acc).isEmpty()) << "No new background task rows";
    };
    call("ScheduleWakeup", "wake", {{"delaySeconds", 120}});
    result("wake", {});
    check(true);
    check(false, 120000);
    acc = {};
    call("ScheduleWakeup", "absolute", {});
    result("absolute", {{"wakeAt", "2026-01-01T00:01:00Z"}});
    check(true);
    check(false, 60000);
    acc = {};
    call("CronCreate", "create", {{"cron", "* * * * *"}});
    result("create", {{"id", "job"}});
    call("CronDelete", "other", {{"id", "another"}});
    result("other", {});
    check(true);
    call("CronDelete", "failed", {{"id", "job"}});
    result("failed", {{"success", false}});
    check(true);
    call("CronDelete", "remove", {{"id", "job"}});
    result("remove", {{"success", true}});
    check(false);
    call("Workflow", "launch", {{"run_in_background", true}});
    result("launch", {{"taskId", "run"}});
    check(true);
    EXPECT_FALSE(ClaudeBgTaskTracker::scheduledWork(acc, start + 1, start + 30000));
    ClaudeBgTaskTracker::foldEvent(acc, {{"type", "queue-operation"}, {"operation", "enqueue"},
        {"content", "<task-notification><task-id>run</task-id><status>completed</status></task-notification>"}});
    check(false);
}

TEST(SessionManager, Inv14ResumeNeedsPrimaryPrompt) {
    TerminalWidget terminal;
    QByteArray written;
    terminal.setPtyCaptureForTest([&](const QByteArray &data) { written += data; });
    PromptRegion prompt;
    prompt.id = 1;
    prompt.commandStartMs = 1;
    prompt.fromTabShell = true;
    auto &regions = terminal.grid()->promptRegions();
    regions.push_back(prompt);
    ASSERT_TRUE(terminal.atEmptyPrompt());
    constexpr pid_t shell = 10000000;  // Outside Linux's PID range.
    auto tab = idle(shell, 30);
    tab.terminal = &terminal;
    QList<pid_t> sent;
    auto actions = fakeActions(sent, shell);
    SessionManagerController controller([&] { return QList{tab}; }, actions);
    controller.setEnabled(true);
    auto *monitor = controller.monitor();
    ASSERT_TRUE(monitor);
    prime(*monitor, tab);
    monitor->park(tab.facts, false);
    ASSERT_TRUE(ants_test::waitUntil([monitor] { return !monitor->parking(); }));
    const auto *record = monitor->parkedRecord(shell);
    ASSERT_TRUE(record);
    const auto command = resumeCommand(*record);
    tab.facts = {shell, 0, {}, {}, 0};
    tab.state.state = ClaudeState::NotRunning;
    QString events;
    QObject::connect(&controller, &SessionManagerController::goToTab, [&] { events += 'T'; });
    QObject::connect(&controller, &SessionManagerController::message, [&] { events += 'M'; });
    const auto resume = [&](bool copy) {
        events.clear();
        controller.resume(shell);
        ASSERT_TRUE(ants_test::waitUntil([&] { return !events.isEmpty(); }));
        EXPECT_EQ(events, copy ? "TM" : "T");
        EXPECT_TRUE(monitor->parkedRecord(shell));
        if (copy) {
            EXPECT_TRUE(written.isEmpty());
            auto *clipboard = QApplication::clipboard();
            ASSERT_TRUE(clipboard);
            EXPECT_EQ(clipboard->text(), command);
        } else {
            EXPECT_EQ(written, command.toUtf8() + '\r');
        }
    };
    resume(true); // Empty prompt but the shell does not own the foreground.
    ASSERT_TRUE(ants_test::writeFile(actions.procRoot + "/10000000/stat", "10000000 (sh) S 1 0 0 1 10000000"));
    regions.back().hasOutput = true;
    resume(true);
    regions.back().hasOutput = false;
    regions.back().fromTabShell = false;
    resume(true);
    regions.back().fromTabShell = true;
    resume(false);
}

TEST(SessionManager, ScheduledWorkReachesTab) {
    QTemporaryDir root;
    const QString path = root.filePath(kId + ".jsonl");
    ASSERT_TRUE(ants_test::writeFile(path,
        R"({"type":"assistant","message":{"content":[{"type":"tool_use","name":"CronCreate","id":"cron","input":{}}]}})" "\n"
        R"({"type":"user","message":{"content":[{"type":"tool_result","tool_use_id":"cron"}]},"toolUseResult":{"id":"job"}})" "\n"));
    ClaudeTabTracker tracker;
    tracker.forceRefreshForTest(42, path);
    const auto state = tracker.shellState(42);
    EXPECT_TRUE(state.scheduledWork);
    EXPECT_EQ(state.backgroundShells + state.backgroundAgents + state.backgroundMonitors, 0);
}

TEST(SessionManager, Inv27SentInput) {
    TerminalWidget terminal;
    terminal.setPtyCaptureForTest([](const QByteArray &) {});
    terminal.sendToPty("");
    EXPECT_EQ(terminal.lastUserKeystrokeMs(), -1);
    terminal.sendToPty("sent");
    EXPECT_TRUE(terminal.lastUserKeystrokeMs() > 0);
    TerminalWidget paste;
    paste.setPtyCaptureForTest([](const QByteArray &) {});
    paste.pasteToTerminal("unsent");
    EXPECT_TRUE(paste.lastUserKeystrokeMs() > 0);
    TerminalWidget answer;
    qint64 pasteTime = -1;
    answer.setPtyCaptureForTest([&](const QByteArray &data) {
        if (data != "answer") return;
        pasteTime = answer.lastUserKeystrokeMs();
        // Separate the paste and its Enter even on a millisecond clock.
        ASSERT_TRUE(ants_test::waitUntil([&] { return QDateTime::currentMSecsSinceEpoch() > pasteTime; }));
    });
    answer.pasteToTerminal("answer", true);
    EXPECT_GT(pasteTime, 0);
    EXPECT_GT(answer.lastUserKeystrokeMs(), pasteTime);
    EXPECT_FALSE(answer.mayHoldDraft());
    auto tab = idle(42, 20);
    tab.lastKeystrokeMs = answer.lastUserKeystrokeMs();
    SessionMonitor monitor([&] { return QList{tab}; });
    prime(monitor, tab);
    EXPECT_EQ(monitor.verdict(monitor.rows().first(), true), ParkVerdict::DraftInComposer);
    answer.pasteToTerminal("first line\\", true);
    EXPECT_TRUE(answer.mayHoldDraft());
}

TEST(SessionManager, Inv28BusyComposer) {
    TerminalWidget terminal;
    terminal.setPtyCaptureForTest([](const QByteArray &) {});
    const auto key = [&](int code, const QByteArray &data, Qt::KeyboardModifiers mods = Qt::NoModifier) {
        QKeyEvent press(QEvent::KeyPress, code, mods, QString::fromUtf8(data));
        terminal.receiveBroadcast(data, &press);
    };
    terminal.setClaudeBusy(true);
    key(Qt::Key_A, "a");
    key(Qt::Key_C, "\x03", Qt::ControlModifier);
    EXPECT_TRUE(terminal.mayHoldDraft());
    key(Qt::Key_Return, "\r");
    EXPECT_TRUE(terminal.mayHoldDraft()) << "Escape could still bring it back";
    terminal.setClaudeBusy(false);
    EXPECT_FALSE(terminal.mayHoldDraft()) << "Claude has sent what was queued";
    terminal.setClaudeBusy(true);
    key(Qt::Key_Return, "\r");
    key(Qt::Key_B, "b");
    terminal.setClaudeBusy(false);
    EXPECT_TRUE(terminal.mayHoldDraft()) << "Typed after the queued message";
    key(Qt::Key_Return, "\r");
    EXPECT_FALSE(terminal.mayHoldDraft());
    terminal.setClaudeBusy(true);
    key(Qt::Key_Escape, "\x1b");
    EXPECT_FALSE(terminal.mayHoldDraft());
    key(Qt::Key_Return, "\r");
    key(Qt::Key_Escape, "\x1b");
    EXPECT_TRUE(terminal.mayHoldDraft()) << "Escape can restore queued text";
    terminal.setClaudeBusy(false);
    key(Qt::Key_C, "\x03", Qt::ControlModifier);
    key(Qt::Key_Left, "\x1b[D");
    EXPECT_FALSE(terminal.mayHoldDraft());
}

TEST(SessionManager, Inv10EnabledStopsAndStarts) {
    ants_test::WindowSandbox box;
    ASSERT_TRUE(box.init());
    box.guard.setTestMode(false);
    QList<pid_t> sent;
    SessionManagerController controller([] { return QList{idle(42, 30)}; }, fakeActions(sent));
    controller.applyConfig(Config::defaults());
    SessionMonitor *monitor = controller.monitor();
    ASSERT_TRUE(monitor);
    const QPointer first(monitor);
    prime(*monitor, idle(42, 30));
    monitor->park(idle(42, 30).facts, false);
    ASSERT_TRUE(ants_test::waitUntil([monitor] { return !monitor->parking(); }));
    ASSERT_TRUE(monitor->parkedRecord(42));
    SessionManagerDialog *dialog = controller.open();
    ASSERT_TRUE(dialog && dialog->isVisible());
    const QPointer window(dialog);
    controller.setEnabled(false);
    EXPECT_FALSE(controller.monitor());
    EXPECT_TRUE(window.isNull());
    EXPECT_TRUE(first.isNull());
    controller.setEnabled(true);
    ASSERT_TRUE(controller.monitor());
    EXPECT_TRUE(controller.monitor()->active());
    EXPECT_FALSE(controller.monitor()->parkedRecord(42));
}

TEST(SessionManager, Inv20ContinuationKeepsDraft) {
    TerminalWidget terminal;
    terminal.setPtyCaptureForTest([](const QByteArray &) {});
    const auto key = [&](int code, const QString &text, Qt::KeyboardModifiers mods = Qt::NoModifier) {
        QKeyEvent press(QEvent::KeyPress, code, mods, text);
        QCoreApplication::sendEvent(&terminal, &press);
    };
    EXPECT_FALSE(terminal.atEmptyPrompt());
    key(Qt::Key_Control, {}, Qt::ControlModifier);
    key(Qt::Key_PageUp, {}, Qt::ShiftModifier);
    EXPECT_EQ(terminal.lastUserKeystrokeMs(), -1);
    key(Qt::Key_Backslash, "\\");
    EXPECT_TRUE(terminal.lastUserKeystrokeMs() >= 0);
    key(Qt::Key_Return, "\r");
    EXPECT_TRUE(terminal.mayHoldDraft());
    key(Qt::Key_Return, "\r");
    EXPECT_FALSE(terminal.mayHoldDraft());

    TerminalWidget receiver;
    receiver.setPtyCaptureForTest([](const QByteArray &) {});
    receiver.receiveBroadcast("draft", nullptr);
    EXPECT_TRUE(receiver.mayHoldDraft());
    EXPECT_TRUE(receiver.lastUserKeystrokeMs() >= 0);
    QKeyEvent enter(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier, "\r");
    receiver.receiveBroadcast("\r", &enter);
    EXPECT_FALSE(receiver.mayHoldDraft());
    auto &regions = receiver.grid()->promptRegions();
    PromptRegion prompt;
    prompt.id = 1;
    prompt.commandStartMs = 1;
    prompt.fromTabShell = true;
    regions.push_back(prompt);
    EXPECT_TRUE(receiver.atEmptyPrompt());
    regions.back().hasOutput = true;
    EXPECT_FALSE(receiver.atEmptyPrompt()) << "Shell read is inside a running command";
    regions.back().hasOutput = false;
    receiver.receiveBroadcast("unfinished", nullptr);
    receiver.receiveBroadcast("\r", &enter);
    EXPECT_FALSE(receiver.atEmptyPrompt()) << "Enter does not prove a new primary prompt";
}

TEST(SessionManager, ListKeepsButtonAndFocus) {
    ants_test::WindowSandbox box;
    ASSERT_TRUE(box.init());
    QList tabs{idle(41, 30), idle(43, 40)};
    SessionManagerController controller([&] { return tabs; });
    controller.applyConfig(Config::defaults());
    for (const auto &tab : tabs) prime(*controller.monitor(), tab);
    auto *dialog = controller.open();
    auto *tree = dialog->findChild<QTreeWidget *>();
    ASSERT_TRUE(tree);
    auto *first = tree->topLevelItem(0);
    QPointer<QWidget> controls = tree->itemWidget(first, 5);
    ASSERT_TRUE(controls);
    auto *button = controls->findChild<QPushButton *>();
    ASSERT_TRUE(button);
    button->setFocus();
    ASSERT_TRUE(ants_test::waitUntil([&] { return button->hasFocus(); }));
    TreeSample larger;
    larger.pssKb = 4096;
    larger.counters[44] = 1;
    controller.monitor()->recordSample(tabs[1].facts, larger, {kId, true});
    dialog->refresh();
    ASSERT_TRUE(controls && controls == tree->itemWidget(tree->topLevelItem(0), 5));
    EXPECT_EQ(tree->topLevelItem(0)->text(0), "41");
    EXPECT_TRUE(button->hasFocus());
    controller.setEnabled(false);
}
