// Contract: spec.md beside this file (ANTS-5181).

#include "../../_support/window_sandbox.h"

#include "claudeintegration.h"
#include "claudetabtracker.h"
#include "claudewaitalerts.h"
#include "config.h"
#include "mainwindow.h"
#include "settingsdialog.h"
#include "terminalwidget.h"

#include <gtest/gtest.h>

#include <QComboBox>
#include <QCoreApplication>
#include <QDialogButtonBox>
#include <QElapsedTimer>
#include <QFile>
#include <QPushButton>
#include <QRegularExpression>
#include <QStandardPaths>

#include <csignal>
#include <sys/types.h>

namespace {

using Alerts = ClaudeWaitAlerts;
using State = Alerts::State;
using ants_test::waitUntil;

void runFor(int ms) {
    QElapsedTimer t;
    t.start();
    while (t.elapsed() < ms) QCoreApplication::processEvents(QEventLoop::AllEvents | QEventLoop::WaitForMoreEvents, 5);
}

// Tabs the test sets by hand, and the notices they led to.
struct Desk {
    explicit Desk(Alerts::Delays delays) : alerts([this] { return tabs; }, [this] { return mode; },
          [this](const QString &title, const QString &body, const void *pane) {
              notices << title + u'|' + body;
              panes << pane;
          }, delays) {}

    void set(int tab, State state, bool inView = false) {
        while (tabs.size() <= tab)
            tabs.append({&keys[tabs.size()], &keys[tabs.size()], QString(QChar(u'a' + int(tabs.size()))),
                         State::None, false});
        tabs[tab].state = state;
        tabs[tab].inView = inView;
        alerts.noteChange();
        QCoreApplication::processEvents();   // each change is seen
    }

    char keys[8] = {};
    QList<Alerts::Tab> tabs;
    Alerts::Mode mode = Alerts::Mode::Waiting;
    QStringList notices;
    QList<const void *> panes;   // the one Claude each notice said was waiting
    Alerts alerts;
};

const QString kWaits = QStringLiteral("a|Claude is waiting for your answer.");

}  // namespace

TEST(ClaudeWaitAlerts, Inv1EachWaitIsToldOnce) {
    Desk d({60, 0});
    d.set(0, State::Waiting);
    EXPECT_TRUE(d.notices.isEmpty()) << "told before it settled";
    ASSERT_TRUE(waitUntil([&d] { return !d.notices.isEmpty(); }));
    d.alerts.noteChange();
    runFor(150);
    EXPECT_EQ(d.notices, QStringList{kWaits});
    EXPECT_EQ(d.panes, QList<const void *>{&d.keys[0]});

    d.set(0, State::Busy);
    d.set(0, State::Waiting);
    d.set(0, State::Busy);   // answered at once
    runFor(150);
    EXPECT_EQ(d.notices.size(), 1) << "a wait that had ended was told";

    d.set(0, State::Waiting);
    ASSERT_TRUE(waitUntil([&d] { return d.notices.size() > 1; }));
    EXPECT_EQ(d.notices, (QStringList{kWaits, kWaits}));
}

TEST(ClaudeWaitAlerts, Inv1ALaterWaitSettlesToo) {
    Desk d({300, 0});
    d.set(0, State::Waiting);
    runFor(200);
    QElapsedTimer since;
    since.start();
    d.set(1, State::Waiting);
    ASSERT_TRUE(waitUntil([&d] { return !d.notices.isEmpty(); }));
    EXPECT_GE(since.elapsed(), 250) << "the second wait was told before it settled";
    EXPECT_EQ(d.notices, QStringList{QStringLiteral("Claude in 2 tabs|Waiting for you: a, b")});
}

TEST(ClaudeWaitAlerts, Inv3ASplitTabIsNamedAndCountedOnce) {
    Desk d({40, 0});
    d.mode = Alerts::Mode::WaitingAndFinished;
    int count = -1;
    QObject::connect(&d.alerts, &Alerts::waitingCountChanged, &d.alerts, [&count](int n) { count = n; });
    for (int pane : {0, 1, 2}) d.set(pane, State::Busy);
    for (auto &pane : d.tabs) {
        pane.page = &d.keys[0];
        pane.name = QStringLiteral("a");
        pane.state = State::Waiting;
    }
    d.set(2, State::Finished);
    ASSERT_TRUE(waitUntil([&d] { return !d.notices.isEmpty(); }));
    EXPECT_EQ(d.notices, QStringList{kWaits});
    EXPECT_EQ(count, 1);
}

TEST(ClaudeWaitAlerts, Inv2TheTabInViewIsNotTold) {
    Desk d({10, 0});
    d.set(0, State::Waiting, true);
    runFor(80);
    EXPECT_TRUE(d.notices.isEmpty());
    d.tabs[0].inView = false;   // seen once, then left
    d.alerts.noteChange();
    runFor(80);
    EXPECT_TRUE(d.notices.isEmpty());
}

// Its state can be ahead of the last change noted.
TEST(ClaudeWaitAlerts, Inv1AWaitThatJustEndedIsNotTold) {
    Desk d({40, 0});
    d.set(0, State::Waiting);
    d.tabs[0].state = State::Busy;
    runFor(120);
    EXPECT_TRUE(d.notices.isEmpty());
}

TEST(ClaudeWaitAlerts, Inv3WaitsShareANotice) {
    Desk d({30, 1000});
    QElapsedTimer since;
    d.set(0, State::Waiting);
    d.set(1, State::Waiting);
    since.start();
    ASSERT_TRUE(waitUntil([&d] { return !d.notices.isEmpty(); }));
    EXPECT_EQ(d.notices, QStringList{QStringLiteral("Claude in 2 tabs|Waiting for you: a, b")});
    EXPECT_EQ(d.panes, QList<const void *>{nullptr});

    d.set(2, State::Waiting);
    d.set(3, State::Waiting);
    d.set(3, State::Busy);
    ASSERT_TRUE(waitUntil([&d] { return d.notices.size() == 2; }));
    EXPECT_GE(since.elapsed(), 900) << "two notices came close together";
    EXPECT_EQ(d.notices.last(), QStringLiteral("c|Claude is waiting for your answer."));
}

TEST(ClaudeWaitAlerts, Inv4AFinishedTurnIsToldWhenAsked) {
    Desk d({10, 0});
    d.mode = Alerts::Mode::WaitingAndFinished;
    d.set(0, State::Finished);   // at rest when first seen
    runFor(80);
    EXPECT_TRUE(d.notices.isEmpty());
    d.set(1, State::Busy);
    d.set(0, State::Waiting);
    d.tabs[0].state = State::Finished;   // it was answered, and its turn is over
    d.set(1, State::Waiting);
    ASSERT_TRUE(waitUntil([&d] { return !d.notices.isEmpty(); }));
    EXPECT_EQ(d.notices.last(), QStringLiteral("Claude in 2 tabs|Waiting for you: b\nFinished: a"));

    d.mode = Alerts::Mode::Waiting;
    d.set(0, State::Busy);
    d.set(0, State::Finished);
    runFor(80);
    EXPECT_EQ(d.notices.size(), 1);
}

// ANTS-8107 — ../program_status/spec.md INV-8.
TEST(ClaudeWaitAlerts, AnotherProgramIsToldByItsName) {
    Desk d({10, 0});
    d.set(0, State::Busy);
    d.tabs[0].program = QStringLiteral("The program “brew”");
    d.set(0, State::Failed);
    runFor(80);
    EXPECT_TRUE(d.notices.isEmpty()) << "failed is an end, not a wait";
    const auto next = [&d](State state) {
        const qsizetype before = d.notices.size();
        d.set(0, State::Busy);
        d.set(0, state);
        waitUntil([&] { return d.notices.size() > before; });
        return d.notices.value(before);
    };
    EXPECT_EQ(next(State::Waiting), QStringLiteral("a|The program “brew” is waiting for your answer."));
    d.mode = Alerts::Mode::WaitingAndFinished;
    EXPECT_EQ(next(State::Failed), QStringLiteral("a|The program “brew” has failed."));
    EXPECT_EQ(next(State::Finished), QStringLiteral("a|The program “brew” has finished."));
    EXPECT_EQ(d.panes.count(nullptr), d.panes.size()) << "a program was taken for a waiting Claude";
    d.set(1, State::Waiting);
    d.tabs[0].state = State::Busy;
    d.set(0, State::Failed);
    ASSERT_TRUE(waitUntil([&d] { return d.notices.last().contains(QStringLiteral("Failed: a")); }));
    EXPECT_FALSE(d.notices.last().startsWith(QStringLiteral("Claude in")));

    // Its first report can be that it is done. Claude's first state is no news.
    Desk first({10, 0});
    first.mode = Alerts::Mode::WaitingAndFinished;
    first.set(0, State::None);
    first.tabs[0].program = QStringLiteral("A program");
    first.set(0, State::Finished);
    EXPECT_TRUE(waitUntil([&first] { return first.notices == QStringList{QStringLiteral("a|A program has finished.")}; }));
}

// One that keeps changing its state does not hold up what Claude has to say.
TEST(ClaudeWaitAlerts, AFlutteringProgramHoldsUpNoNotice) {
    Desk d({60, 100});
    d.set(1, State::Busy);
    d.tabs[1].program = QStringLiteral("A program");
    const auto flutterUntil = [&d](qsizetype notices) {
        return waitUntil([&] {
            d.set(1, State::Waiting);
            runFor(5);
            d.set(1, State::Busy);
            return d.notices.size() >= notices;
        });
    };
    d.set(0, State::Waiting);
    ASSERT_TRUE(flutterUntil(1));
    EXPECT_TRUE(d.notices.last().contains(QRegularExpression("^a|: a"))) << d.notices.last().toStdString();
    d.set(0, State::Busy);
    d.set(0, State::Waiting);
    EXPECT_TRUE(flutterUntil(2)) << "in the pause between two notices";

    // A wait that comes near the end of that pause still settles.
    Desk late({200, 1000});
    late.set(0, State::Waiting);
    ASSERT_TRUE(waitUntil([&late] { return late.notices.size() == 1; }));
    late.set(0, State::Busy);
    late.set(0, State::Waiting);
    runFor(900);
    QElapsedTimer since;
    since.start();
    late.set(1, State::Waiting);
    ASSERT_TRUE(waitUntil([&late] { return late.notices.size() == 2; }));
    EXPECT_GE(since.elapsed(), 150);
}

TEST(ClaudeWaitAlerts, Inv5NeverStopsTheNoticesOnly) {
    EXPECT_EQ(Alerts::modeFromName(QStringLiteral("off")), Alerts::Mode::Off);
    EXPECT_EQ(Alerts::modeFromName(QStringLiteral("finished")), Alerts::Mode::WaitingAndFinished);
    EXPECT_EQ(Alerts::modeFromName(QStringLiteral("waiting")), Alerts::Mode::Waiting);

    Desk d({10, 0});
    int count = -1;
    QObject::connect(&d.alerts, &Alerts::waitingCountChanged, &d.alerts, [&count](int n) { count = n; });
    d.mode = Alerts::Mode::Off;
    d.set(0, State::Waiting);
    runFor(80);
    EXPECT_TRUE(d.notices.isEmpty());
    EXPECT_EQ(count, 1);
}

namespace {

class ClaudeWaitAlertsWindow : public ::testing::Test {
protected:
    void SetUp() override {
        ASSERT_TRUE(m_box.init());
    }
    ants_test::WindowSandbox m_box;
};

}  // namespace

TEST_F(ClaudeWaitAlertsWindow, Inv5TheSettingIsShownAndSaved) {
    Config cfg;
    EXPECT_EQ(cfg.claudeWaitAlerts(), QStringLiteral("waiting"));
    cfg.setClaudeWaitAlerts(QStringLiteral("nonsense"));
    EXPECT_EQ(cfg.claudeWaitAlerts(), QStringLiteral("waiting"));
    cfg.setClaudeWaitAlerts(QStringLiteral("finished"));
    SettingsDialog dlg(&cfg);
    auto *when = dlg.findChild<QComboBox *>(QStringLiteral("claudeWaitAlerts"));
    ASSERT_NE(when, nullptr);
    EXPECT_EQ(when->currentData().toString(), QStringLiteral("finished"));
    when->setCurrentIndex(when->findData(QStringLiteral("off")));
    dlg.findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Apply)->click();
    EXPECT_EQ(Config().claudeWaitAlerts(), QStringLiteral("off"));
}

TEST_F(ClaudeWaitAlertsWindow, Inv6TheTitleCountsTheTabsThatWait) {
    {
        Config cfg;
        cfg.setClaudeWaitAlerts(QStringLiteral("off"));
        cfg.setConfirmCloseWithProcesses(false);
    }
    const QString claude = m_box.tmp.filePath(QStringLiteral("claude"));
    ASSERT_TRUE(QFile::link(QStandardPaths::findExecutable(QStringLiteral("sleep")), claude));
    MainWindow w;
    auto *tracker = w.findChild<ClaudeTabTracker *>();
    ASSERT_NE(tracker, nullptr);
    const auto titleStarts = [&w](const char *text) {
        return waitUntil([&w, text] { return w.windowTitle().startsWith(QLatin1String(text)); });
    };
    const auto titleIsPlain = [&w] {
        return waitUntil([&w] { return !w.windowTitle().contains(QStringLiteral("waiting")); });
    };
    // A pane whose Claude shows a prompt. The mark may come before the tracker
    // has seen the program.
    const auto askIn = [&](TerminalWidget *pane) {
        if (!waitUntil([pane] { return pane->shellPid() > 0; })) return false;
        pane->writeCommand(claude + QStringLiteral(" 120"));
        tracker->markShellAwaitingInput(pane->shellPid(), true);
        return waitUntil([&] { return tracker->shellState(pane->shellPid()).state != ClaudeState::NotRunning; });
    };
    const auto newest = [&w](const QList<TerminalWidget *> &before) -> TerminalWidget * {
        for (auto *t : w.findChildren<TerminalWidget *>())
            if (!before.contains(t)) return t;
        return nullptr;
    };

    auto *first = w.findChild<TerminalWidget *>();
    ASSERT_NE(first, nullptr);
    ASSERT_TRUE(waitUntil([first] { return first->shellPid() > 0; }));
    tracker->markShellAwaitingInput(first->shellPid(), true);
    for (int i = 0; i < 20; ++i) QCoreApplication::processEvents();
    EXPECT_FALSE(w.windowTitle().contains(QStringLiteral("waiting"))) << "no Claude runs here";
    ASSERT_TRUE(askIn(first));
    EXPECT_TRUE(titleStarts("(1 waiting) ")) << w.windowTitle().toStdString();

    // A second pane of the same tab adds no tab.
    ASSERT_TRUE(QMetaObject::invokeMethod(&w, "splitHorizontal"));
    TerminalWidget *second = newest({first});
    ASSERT_NE(second, nullptr);
    ASSERT_TRUE(askIn(second));
    for (int i = 0; i < 20; ++i) QCoreApplication::processEvents();
    EXPECT_TRUE(w.windowTitle().startsWith(QStringLiteral("(1 waiting) "))) << w.windowTitle().toStdString();

    // A tab that is closed waits no more.
    ASSERT_TRUE(QMetaObject::invokeMethod(&w, "newTab"));
    TerminalWidget *third = newest({first, second});
    ASSERT_NE(third, nullptr);
    ASSERT_TRUE(askIn(third));
    EXPECT_TRUE(titleStarts("(2 waiting) ")) << w.windowTitle().toStdString();
    ASSERT_TRUE(QMetaObject::invokeMethod(&w, "closeTab", Q_ARG(int, 1)));
    EXPECT_TRUE(titleStarts("(1 waiting) ")) << w.windowTitle().toStdString();

    // Nor does a Claude that is answered, or one that is killed.
    tracker->markShellAwaitingInput(second->shellPid(), false);
    const pid_t asking = ClaudeIntegration::findClaudeChildPid(first->shellPid());
    ASSERT_GT(asking, 0);
    ASSERT_EQ(::kill(asking, SIGKILL), 0);
    EXPECT_TRUE(titleIsPlain()) << w.windowTitle().toStdString();
}
