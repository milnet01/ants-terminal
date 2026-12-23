// ANTS-1893 — the switch surfacing (toast, chip pulse, Undo button) and the
// settings that mute it, driven on a live controller. Invariants:
// docs/specs/ANTS-1893-switch-event-surfacing-toast-chip.md § 3.
//
// emitSwitchSurfacing is called directly: its one production caller sits
// behind the parked actuator. The Undo cases start a real /bin/sh, because
// the guard compares the shell's pid and working directory.
#include <gtest/gtest.h>

#include <QCheckBox>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QPushButton>
#include <QStatusBar>
#include <QStringList>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>

#include <functional>

#include "claudestatuswidgets.h"
#include "config.h"
#include "modelrecommender.h"
#include "settingsdialog.h"
#include "terminalwidget.h"
#include "../../_support/srcgrep.h"
#include "../../_support/xdg_guard.h"

namespace {

using Tier = ModelRecommender::Tier;

bool waitFor(const std::function<bool()> &done, int budgetMs = 5000) {
    QElapsedTimer t;
    t.start();
    while (!done() && t.elapsed() < budgetMs) {
        QCoreApplication::processEvents();
        QThread::msleep(5);
    }
    return done();
}

QTimer *singleShotOf(const QObject &owner, int intervalMs) {
    for (QTimer *t : owner.findChildren<QTimer *>(QString(), Qt::FindDirectChildrenOnly))
        if (t->isSingleShot() && t->interval() == intervalMs) return t;
    return nullptr;
}

class SwitchSurfacing : public ::testing::Test {
protected:
    void SetUp() override {
        ASSERT_TRUE(m_home.isValid());
        m_env.setEnv("HOME", m_home.path().toUtf8());
        m_env.setEnv("XDG_CONFIG_HOME", m_home.filePath("config").toUtf8());
        m_env.setEnv("XDG_CACHE_HOME", m_home.filePath("cache").toUtf8());
        setToggles(true, true, true);
    }

    static void setToggles(bool toast, bool pulse, bool undo) {
        Config cfg;
        cfg.setClaudeAutoModelToastEnabled(toast);
        cfg.setClaudeAutoModelChipPulseEnabled(pulse);
        cfg.setClaudeAutoModelUndoEnabled(undo);
    }

    // Declared first so it is destroyed last: env restores after m_home.
    ants_test::XdgGuard m_env;
    QTemporaryDir m_home;
};

struct Rig {
    QStatusBar bar;
    ClaudeStatusBarController controller{&bar, nullptr};
    QStringList toasts;
    QList<int> toastMs;

    Rig() {
        QObject::connect(&controller,
                         &ClaudeStatusBarController::statusMessageRequested,
                         &controller, [this](const QString &s, int ms) {
                             toasts << s;
                             toastMs << ms;
                         });
    }
    QPushButton *undo() {
        return bar.findChild<QPushButton *>(QStringLiteral("claudeUndoSwitchBtn"));
    }
    QPushButton *modelChip() {
        for (QPushButton *b : bar.findChildren<QPushButton *>())
            if (b->accessibleName() == QLatin1String("Current Claude model"))
                return b;
        return nullptr;
    }
    void fire(TerminalWidget &term, Tier from, Tier to,
              const QString &project = QStringLiteral("/proj"),
              const QString &reason = QStringLiteral("mechanical")) {
        controller.emitSwitchSurfacing(from, to, reason, &term, project, 0);
    }
};

// A terminal running /bin/sh in `dir`, with every PTY write recorded.
struct Shell {
    QByteArray written;
    QString dir;
    TerminalWidget term;  // last: destroyed before the buffer it writes into

    bool start(const QString &where) {
        dir = QDir(where).canonicalPath();
        term.setPtyCaptureForTest([this](const QByteArray &b) { written += b; });
        return term.startShell(dir, QStringLiteral("/bin/sh"))
            && waitFor([this] {
                   return term.shellPid() > 0 && term.shellCwd() == dir;
               });
    }
};

}  // namespace

// INV-3 — the toast names both tiers and the short reason, for 6 s.
TEST_F(SwitchSurfacing, Inv3ToastBody) {
    Rig rig;
    TerminalWidget term;
    rig.fire(term, Tier::Opus, Tier::Haiku);
    ASSERT_EQ(rig.toasts.size(), 1);
    EXPECT_EQ(rig.toasts.first(),
              QStringLiteral("Ants switched: Opus → Haiku (mechanical)"));
    EXPECT_EQ(rig.toastMs.first(), 6000);
}

// INV-4 — the toast toggle mutes the toast alone.
TEST_F(SwitchSurfacing, Inv4ToastToggleLeavesPulseAndUndo) {
    setToggles(false, true, true);
    Rig rig;
    TerminalWidget term;
    ASSERT_NE(rig.modelChip(), nullptr);
    ASSERT_NE(rig.undo(), nullptr);
    rig.fire(term, Tier::Opus, Tier::Haiku);
    EXPECT_TRUE(rig.toasts.isEmpty());
    EXPECT_TRUE(rig.modelChip()->property("pulse").toBool());
    EXPECT_FALSE(rig.undo()->isHidden());
}

// INV-5 — the pulse lasts 600 ms, and a second one restarts the timer.
TEST_F(SwitchSurfacing, Inv5PulseRestartsAndClears) {
    Rig rig;
    TerminalWidget term;
    ASSERT_NE(rig.modelChip(), nullptr);
    rig.fire(term, Tier::Opus, Tier::Haiku);
    QTimer *pulse = singleShotOf(rig.controller, 600);
    ASSERT_NE(pulse, nullptr);
    EXPECT_TRUE(rig.modelChip()->property("pulse").toBool());
    QThread::msleep(200);
    rig.fire(term, Tier::Opus, Tier::Haiku);
    EXPECT_GT(pulse->remainingTime(), 500) << "the second pulse kept the old deadline";
    EXPECT_TRUE(waitFor([&] { return !rig.modelChip()->property("pulse").toBool(); }));
}

TEST_F(SwitchSurfacing, Inv5PulseToggleOff) {
    setToggles(true, false, true);
    Rig rig;
    TerminalWidget term;
    ASSERT_NE(rig.modelChip(), nullptr);
    rig.fire(term, Tier::Opus, Tier::Haiku);
    EXPECT_FALSE(rig.modelChip()->property("pulse").isValid());
}

// INV-6 — the first matching token wins, in this order.
TEST_F(SwitchSurfacing, Inv6ReasonPrecedence) {
    Rig rig;
    TerminalWidget term;
    const QList<std::pair<QString, QString>> ladder = {
        {"commit_intent", "commit intent"}, {"mechanical", "mechanical"},
        {"plan_keyword", "design / plan"},  {"many_writes", "many writes"},
        {"long_prompts", "long prompts"},   {"tool_diversity", "varied tools"},
    };
    QStringList tokens;
    for (const auto &step : ladder) tokens << step.first;
    for (const auto &step : ladder) {
        // Every token from this rung down, listed lowest first.
        QStringList reversed(tokens.rbegin(), tokens.rend());
        rig.toasts.clear();
        rig.fire(term, Tier::Opus, Tier::Haiku, "/proj", reversed.join(' '));
        ASSERT_EQ(rig.toasts.size(), 1);
        EXPECT_TRUE(rig.toasts.first().endsWith("(" + step.second + ")"))
            << rig.toasts.first().toStdString();
        tokens.removeFirst();
    }
    for (const QString &other : {QString(), QStringLiteral("something_else")}) {
        rig.toasts.clear();
        rig.fire(term, Tier::Opus, Tier::Haiku, "/proj", other);
        ASSERT_EQ(rig.toasts.size(), 1);
        EXPECT_TRUE(rig.toasts.first().endsWith("(recommender)"))
            << rig.toasts.first().toStdString();
    }
}

// INV-13 — a new controller shows no Undo button and sends nothing.
TEST_F(SwitchSurfacing, Inv13NothingPendingAtStart) {
    Rig rig;
    Shell shell;
    ASSERT_TRUE(shell.start(m_home.path()));
    rig.controller.setFocusedTerminalProvider([&] { return &shell.term; });
    ASSERT_NE(rig.undo(), nullptr);
    EXPECT_TRUE(rig.undo()->isHidden());
    rig.undo()->click();
    EXPECT_FALSE(shell.written.contains("/model"));
    EXPECT_TRUE(rig.toasts.isEmpty());
}

// INV-7, INV-8 — Undo types the old model into the shell it was offered for,
// records the override and takes the button away.
TEST_F(SwitchSurfacing, Inv7Inv8UndoInTheSameShell) {
    Rig rig;
    Shell shell;
    ASSERT_TRUE(shell.start(m_home.path()));
    rig.controller.setFocusedTerminalProvider([&] { return &shell.term; });
    rig.fire(shell.term, Tier::Opus, Tier::Haiku, shell.dir);
    ASSERT_NE(rig.undo(), nullptr);
    EXPECT_EQ(rig.undo()->text(), QStringLiteral("Undo: back to Opus"));
    EXPECT_EQ(rig.controller.lastOverrideMsForProject(shell.dir), -1);

    rig.undo()->click();
    EXPECT_TRUE(shell.written.startsWith("/model opus\r")) << shell.written.constData();
    EXPECT_GT(rig.controller.lastOverrideMsForProject(shell.dir), 0);
    EXPECT_TRUE(rig.undo()->isHidden());
    EXPECT_FALSE(singleShotOf(rig.controller, 10000)->isActive());
    EXPECT_EQ(rig.toasts.last(), QStringLiteral("Switched back to Opus"));

    shell.written.clear();
    rig.undo()->click();
    EXPECT_FALSE(shell.written.contains("/model"));
}

// INV-7 — another folder, and another shell in the same folder, are refused.
TEST_F(SwitchSurfacing, Inv7UndoRefusesAnotherSession) {
    ASSERT_TRUE(QDir(m_home.path()).mkpath("other"));
    Rig rig;
    Shell offered, sameDir, otherDir;
    ASSERT_TRUE(offered.start(m_home.path()));
    ASSERT_TRUE(sameDir.start(m_home.path()));
    ASSERT_TRUE(otherDir.start(m_home.filePath("other")));
    rig.fire(offered.term, Tier::Opus, Tier::Haiku, offered.dir);

    rig.controller.setFocusedTerminalProvider([&] { return &sameDir.term; });
    rig.undo()->click();
    EXPECT_EQ(rig.toasts.last(),
              QStringLiteral("Undo unavailable — switch was on a different session"));
    rig.controller.setFocusedTerminalProvider([&] { return &otherDir.term; });
    rig.undo()->click();
    EXPECT_EQ(rig.toasts.last(),
              QStringLiteral("Undo unavailable — switch was on a different project"));
    EXPECT_FALSE(sameDir.written.contains("/model"));
    EXPECT_FALSE(otherDir.written.contains("/model"));
    EXPECT_EQ(rig.controller.lastOverrideMsForProject(offered.dir), -1);
}

// INV-9 — one 10 s timer; a second switch takes it over, and its end hides
// the button and forgets the switch.
TEST_F(SwitchSurfacing, Inv9UndoWindow) {
    Rig rig;
    Shell shell;
    ASSERT_TRUE(shell.start(m_home.path()));
    rig.controller.setFocusedTerminalProvider([&] { return &shell.term; });
    rig.fire(shell.term, Tier::Opus, Tier::Haiku, shell.dir);
    QTimer *hide = singleShotOf(rig.controller, 10000);
    ASSERT_NE(hide, nullptr);
    // Nearly run out, with room for a coarse timer's 5% rounding below.
    hide->start(3000);
    rig.fire(shell.term, Tier::Sonnet, Tier::Haiku, shell.dir);
    EXPECT_GT(hide->remainingTime(), 6000) << "the second switch kept the old deadline";
    EXPECT_EQ(rig.undo()->text(), QStringLiteral("Undo: back to Sonnet"));

    hide->start(1);  // run the window out
    EXPECT_TRUE(waitFor([&] { return rig.undo()->isHidden(); }));
    rig.undo()->click();
    EXPECT_FALSE(shell.written.contains("/model"));
}

// INV-10 — with the toggle off there is no button and nothing pending.
TEST_F(SwitchSurfacing, Inv10UndoToggleOff) {
    setToggles(true, true, false);
    Rig rig;
    Shell shell;
    ASSERT_TRUE(shell.start(m_home.path()));
    rig.controller.setFocusedTerminalProvider([&] { return &shell.term; });
    rig.fire(shell.term, Tier::Opus, Tier::Haiku, shell.dir);
    EXPECT_TRUE(rig.undo()->isHidden());
    rig.undo()->click();
    EXPECT_FALSE(shell.written.contains("/model"));
}

// INV-15 — turning the toggle off takes a showing button away at once.
TEST_F(SwitchSurfacing, Inv15ToggleOffHidesShowingButton) {
    Rig rig;
    Shell shell;
    ASSERT_TRUE(shell.start(m_home.path()));
    rig.controller.setFocusedTerminalProvider([&] { return &shell.term; });
    rig.fire(shell.term, Tier::Opus, Tier::Haiku, shell.dir);

    rig.controller.applySurfacingSettings();
    EXPECT_FALSE(rig.undo()->isHidden()) << "a re-apply with the toggle on hid it";

    setToggles(true, true, false);
    rig.controller.applySurfacingSettings();
    EXPECT_TRUE(rig.undo()->isHidden());
    EXPECT_FALSE(singleShotOf(rig.controller, 10000)->isActive());
    rig.undo()->click();
    EXPECT_FALSE(shell.written.contains("/model"));
}

// INV-15 — settings are re-applied through MainWindow::reapplyConfig.
TEST_F(SwitchSurfacing, Inv15ReapplyConfigCallsTheController) {
    const std::string src = ants_test::slurpMainWindow();
    const size_t start = src.find("void MainWindow::reapplyConfig()");
    ASSERT_NE(start, std::string::npos);
    const std::string body = src.substr(start, src.find("\n}", start) - start);
    EXPECT_NE(body.find("applySurfacingSettings()"), std::string::npos);
}

// INV-14 — the three sub-toggles follow the auto-switch checkbox.
TEST_F(SwitchSurfacing, Inv14SubTogglesFollowTheMaster) {
    {
        Config cfg;
        cfg.setClaudeMcpEnabled(true);
        cfg.setClaudeAutoModelSwitch(false);
    }
    Config cfg;
    SettingsDialog dlg(&cfg);
    const auto box = [&dlg](const QString &label) -> QCheckBox * {
        for (QCheckBox *c : dlg.findChildren<QCheckBox *>())
            if (c->text().trimmed() == label) return c;
        return nullptr;
    };
    QCheckBox *master = box("Let Ants pick the Claude model for me");
    const QList<QCheckBox *> subs = {
        box("Show a toast when a switch fires"),
        box("Pulse the model chip when a switch fires"),
        box("Show an \"Undo\" button for 10 s after a switch")};
    ASSERT_NE(master, nullptr);
    for (QCheckBox *sub : subs) {
        ASSERT_NE(sub, nullptr);
        EXPECT_FALSE(sub->isEnabled()) << sub->text().toStdString();
        EXPECT_TRUE(sub->isChecked()) << sub->text().toStdString();
    }
    master->setChecked(true);
    for (QCheckBox *sub : subs) EXPECT_TRUE(sub->isEnabled()) << sub->text().toStdString();
    master->setChecked(false);
    for (QCheckBox *sub : subs) EXPECT_FALSE(sub->isEnabled()) << sub->text().toStdString();
}
