// The model and effort new Claude Code sessions use — see spec.md. ANTS-6838.

#include "claudemodeldialog.h"
#include "claudestatuswidgets.h"
#include "config.h"
#include "mainwindow.h"
#include "terminalwidget.h"

#include "../../_support/testfiles.h"
#include "../../_support/window_sandbox.h"
#include "../../_support/xdg_guard.h"

#include <gtest/gtest.h>

#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QDir>
#include <QEvent>
#include <QGroupBox>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QPointer>
#include <QPushButton>
#include <QSet>
#include <QStatusBar>
#include <QTemporaryDir>

namespace {

// A project folder and an Ants config of its own.
struct Desk {
    QTemporaryDir tmp;
    ants_test::XdgGuard env;
    QString project = tmp.path() + "/my-app";
    QString settings = project + "/.claude/settings.local.json";

    Desk() {
        env.setEnv("XDG_CONFIG_HOME", (tmp.path() + "/cfg").toUtf8());
        env.setEnv("ANTS_CLAUDE_WRAPPER_DIR", tmp.path().toUtf8());
        QDir().mkpath(project + "/.claude");
    }
    void writeSettings(const char *json) const { ants_test::writeFile(settings, json); }
    QJsonObject read() const { return QJsonDocument::fromJson(ants_test::slurpBytes(settings)).object(); }
};

void pick(const QDialog &d, const char *box, const QVariant &data) {
    auto *b = d.findChild<QComboBox *>(QLatin1String(box));
    ASSERT_NE(b, nullptr) << box;
    ASSERT_GE(b->findData(data), 0) << box << " has no " << data.toString().toStdString();
    b->setCurrentIndex(b->findData(data));
}
QString shown(const QDialog &d, const char *box) {
    const auto *b = d.findChild<QComboBox *>(QLatin1String(box));
    return b ? b->currentData().toString() : QStringLiteral("no such box");
}
QPushButton *okOf(const QDialog &d) {
    for (QPushButton *b : d.findChildren<QPushButton *>())
        if (b->isDefault()) return b;
    return nullptr;
}
void setEvery(const QDialog &d, bool on) {
    d.findChild<QCheckBox *>(QStringLiteral("claudeModelAllOn"))->setChecked(on);
}

qint64 nowSecs() { return QDateTime::currentSecsSinceEpoch(); }

}  // namespace

// INV-1
TEST(ClaudeModelChoice, AProjectsChoiceGoesIntoItsOwnClaudeSettings) {
    Desk desk;
    desk.writeSettings(R"j({"permissions":{"allow":["Bash(ls)"]},"effortLevel":"low"})j");
    Config config;
    {
        ClaudeModelDialog d(desk.project, {}, &config);
        EXPECT_EQ(shown(d, "claudeModelProject"), QString());
        EXPECT_EQ(shown(d, "claudeEffortProject"), "low");
        pick(d, "claudeModelProject", "sonnet");
        pick(d, "claudeEffortProject", QString());
        okOf(d)->click();
        EXPECT_EQ(d.result(), QDialog::Accepted);
    }
    const QJsonObject after = desk.read();
    EXPECT_EQ(after.value("model").toString(), "sonnet");
    EXPECT_FALSE(after.contains("effortLevel")) << "My usual effort must leave no key behind";
    EXPECT_EQ(after.value("permissions").toObject().value("allow").toArray().size(), 1);
    EXPECT_TRUE(config.claudeOverride().choice.isEmpty());
}

// INV-1 — a subfolder and a linked worktree belong to the main checkout.
TEST(ClaudeModelChoice, TheProjectIsTheMainCheckout) {
    const Desk desk;
    EXPECT_EQ(ClaudeModelDialog::projectOf(desk.project), desk.project) << "outside git it is the folder";
    const QString tree = desk.tmp.path() + "/tree";
    const QString admin = desk.project + "/.git/worktrees/tree";
    ASSERT_TRUE(QDir().mkpath(admin) && QDir().mkpath(tree + "/src") && QDir().mkpath(desk.project + "/src/deep"));
    ants_test::writeFile(tree + "/.git", "gitdir: " + admin + "\n");
    ants_test::writeFile(admin + "/gitdir", tree + "/.git\n");
    EXPECT_EQ(ClaudeModelDialog::projectOf(desk.project + "/src/deep"), desk.project);
    EXPECT_EQ(ClaudeModelDialog::projectOf(tree + "/src"), QFileInfo(desk.project).canonicalFilePath());

    // A worktree of a bare repository has no main checkout.
    const QString bareTree = desk.tmp.path() + "/bare-tree";
    const QString bareAdmin = desk.tmp.path() + "/foo.git/worktrees/bare-tree";
    ASSERT_TRUE(QDir().mkpath(bareAdmin) && QDir().mkpath(bareTree));
    ants_test::writeFile(bareTree + "/.git", "gitdir: " + bareAdmin + "\n");
    ants_test::writeFile(bareAdmin + "/gitdir", bareTree + "/.git\n");
    EXPECT_EQ(ClaudeModelDialog::projectOf(bareTree), bareTree);

    Config config;
    ClaudeModelDialog d(desk.project + "/src/deep", {}, &config);
    pick(d, "claudeEffortProject", "high");
    okOf(d)->click();
    EXPECT_EQ(desk.read().value("effortLevel").toString(), "high");
}

// INV-1
TEST(ClaudeModelChoice, ABrokenSettingsFileIsLeftAloneAndSaidSo) {
    Desk desk;
    const QByteArray broken = R"({"model": "opus",)";
    desk.writeSettings(broken.constData());
    Config config;
    ClaudeModelDialog d(desk.project, {}, &config);
    pick(d, "claudeModelProject", "haiku");
    setEvery(d, true);
    pick(d, "claudeModelAll", "opus");
    okOf(d)->click();
    EXPECT_NE(d.result(), QDialog::Accepted);
    EXPECT_EQ(ants_test::slurpBytes(desk.settings), broken);
    EXPECT_TRUE(d.findChild<QLabel *>("claudeModelStatus")->text().contains(desk.settings));
    EXPECT_TRUE(config.claudeOverride().choice.isEmpty()) << "a refused OK must change nothing";
}

// INV-1
TEST(ClaudeModelChoice, AnUnchangedChoiceWritesNoFile) {
    Desk desk;
    Config config;
    ClaudeModelDialog d(desk.project, {}, &config);
    okOf(d)->click();
    EXPECT_EQ(d.result(), QDialog::Accepted);
    EXPECT_FALSE(QFileInfo::exists(desk.settings));
}

// INV-2
TEST(ClaudeModelChoice, AValueTheWindowDoesNotListIsShownAndKept) {
    Desk desk;
    desk.writeSettings(R"({"model":"claude-opus-5-6[1m]","effortLevel":"max"})");
    Config config;
    ClaudeModelDialog d(desk.project, {}, &config);
    EXPECT_EQ(shown(d, "claudeModelProject"), "claude-opus-5-6[1m]");
    EXPECT_EQ(shown(d, "claudeEffortProject"), "max");
    pick(d, "claudeEffortProject", "high");
    okOf(d)->click();
    EXPECT_EQ(desk.read().value("model").toString(), "claude-opus-5-6[1m]");
    EXPECT_EQ(desk.read().value("effortLevel").toString(), "high");
}

// INV-3
TEST(ClaudeModelChoice, TheChoiceForEveryProjectIsTimedKeptAndTurnedOff) {
    Desk desk;
    Config config;
    {
        ClaudeModelDialog d(desk.project, {}, &config);
        ASSERT_NE(okOf(d), nullptr);
        EXPECT_TRUE(okOf(d)->isEnabled());
        setEvery(d, true);
        EXPECT_FALSE(okOf(d)->isEnabled()) << "nothing is chosen for every project yet";
        pick(d, "claudeEffortAll", "high");
        EXPECT_TRUE(okOf(d)->isEnabled());
        pick(d, "claudeModelAll", "opus");
        pick(d, "claudeModelAllFor", 60);
        okOf(d)->click();
    }
    const ClaudeOverride set = Config().claudeOverride();
    EXPECT_EQ(set.choice, (ClaudeChoice{.model = "opus", .effort = "high"}));
    EXPECT_NEAR(double(set.untilSecs), double(nowSecs() + 3600), 30.0);
    EXPECT_TRUE(set.isOn(set.untilSecs - 1));
    EXPECT_FALSE(set.isOn(set.untilSecs));
    EXPECT_FALSE(QFileInfo::exists(desk.settings)) << "the project's own settings are not touched";

    // Changing only the effort later must not restart the hour.
    config.setClaudeOverride({.choice = set.choice, .untilSecs = nowSecs() + 100});
    const qint64 end = config.claudeOverride().untilSecs;
    {
        ClaudeModelDialog d(desk.project, {}, &config);
        EXPECT_EQ(shown(d, "claudeModelAll"), "opus");
        pick(d, "claudeEffortAll", "low");
        okOf(d)->click();
    }
    EXPECT_EQ(config.claudeOverride().choice.effort, "low");
    EXPECT_EQ(config.claudeOverride().untilSecs, end);
    {
        ClaudeModelDialog d(desk.project, {}, &config);
        pick(d, "claudeModelAllFor", 0);
        okOf(d)->click();
    }
    EXPECT_EQ(config.claudeOverride().untilSecs, 0);
    EXPECT_TRUE(config.claudeOverride().isOn(nowSecs() + 10 * 365 * 86400LL));
    {
        ClaudeModelDialog d(desk.project, {}, &config);
        setEvery(d, false);
        okOf(d)->click();
    }
    EXPECT_FALSE(Config().claudeOverride().isOn(nowSecs()));
}

// INV-3 — a window left open must not undo what happened meanwhile.
TEST(ClaudeModelChoice, AWindowLeftOpenChangesOnlyWhatTheUserChangedInIt) {
    Desk desk;
    Config config;
    const ClaudeChoice opus{.model = "opus", .effort = "high"};
    config.setClaudeOverride({.choice = opus, .untilSecs = nowSecs() + 900});
    {
        ClaudeModelDialog d(desk.project, {}, &config);
        config.setClaudeOverride({});   // turned off in another window
        pick(d, "claudeModelProject", "haiku");
        okOf(d)->click();
        EXPECT_TRUE(config.claudeOverride().choice.isEmpty()) << "it must not come back";
    }
    const qint64 end = nowSecs() + 900;
    config.setClaudeOverride({.choice = opus, .untilSecs = end});
    {
        ClaudeModelDialog d(desk.project, {}, &config);
        config.setClaudeOverride({});
        pick(d, "claudeEffortAll", "low");
        okOf(d)->click();
        EXPECT_EQ(config.claudeOverride().untilSecs, end) << "a changed one keeps the end it showed";
    }
    config.setClaudeOverride({.choice = opus, .untilSecs = nowSecs() + 1});
    ClaudeModelDialog d(desk.project, {}, &config);
    ASSERT_TRUE(ants_test::waitUntil([&config] { return !config.claudeOverride().isOn(nowSecs()); }));
    pick(d, "claudeEffortAll", "low");
    okOf(d)->click();
    EXPECT_NE(d.result(), QDialog::Accepted) << "the end it kept has passed";
    EXPECT_FALSE(d.findChild<QLabel *>("claudeModelStatus")->text().isEmpty());
}

// INV-3
TEST(ClaudeModelChoice, WithoutTheStarterThereIsNoChoiceForEveryProject) {
    Desk desk;
    desk.env.setEnv("ANTS_CLAUDE_WRAPPER_DIR", "");
    Config config;
    const ClaudeModelDialog d(desk.project, {}, &config);
    EXPECT_FALSE(d.findChild<QCheckBox *>("claudeModelAllOn")->isEnabled());
}

// INV-3
TEST(ClaudeModelChoice, AChoiceAntsCannotKeepIsRefused) {
    Desk desk;
    QDir().mkpath(desk.tmp.path() + "/cfg/ants-terminal");
    ants_test::writeFile(desk.tmp.path() + "/cfg/ants-terminal/config.json", "{ not json");
    Config config;
    ASSERT_TRUE(config.loadFailed());
    ClaudeModelDialog d(desk.project, {}, &config);
    setEvery(d, true);
    pick(d, "claudeModelAll", "opus");
    okOf(d)->click();
    EXPECT_NE(d.result(), QDialog::Accepted);
    EXPECT_TRUE(d.findChild<QLabel *>("claudeModelStatus")->text().contains(Config::configPath()));
}

// INV-3 — one that ended is not offered again as if it were on.
TEST(ClaudeModelChoice, AnEndedChoiceIsShownAsOff) {
    Desk desk;
    Config config;
    config.setClaudeOverride({.choice = {.model = "opus", .effort = {}}, .untilSecs = nowSecs() - 5});
    const ClaudeModelDialog d(desk.project, {}, &config);
    EXPECT_FALSE(d.findChild<QCheckBox *>("claudeModelAllOn")->isChecked());
    EXPECT_EQ(shown(d, "claudeModelAll"), QString());
}

// INV-4
TEST(ClaudeModelChoice, ThePillLastsAsLongAsTheChoice) {
    Desk desk;
    Config config;
    QStatusBar bar;
    ClaudeStatusBarController controller(&bar, nullptr);
    controller.applyTheme(QStringLiteral("Dark"));
    bar.resize(3000, 30);
    bar.show();
    QCoreApplication::processEvents();
    auto *pill = bar.findChild<QPushButton *>("claudeOverrideBtn");
    ASSERT_NE(pill, nullptr);
    controller.refreshOverrideButton();
    EXPECT_TRUE(pill->isHidden());

    const ClaudeOverride on{.choice = {.model = "opus", .effort = "high"}, .untilSecs = nowSecs() + 1800};
    config.setClaudeOverride(on);
    controller.refreshOverrideButton();
    EXPECT_FALSE(pill->isHidden());
    EXPECT_EQ(pill->text(), "All: Opus, high thinking " + on.endText());
    bar.resize(200, 30);
    QCoreApplication::processEvents();
    controller.refreshOverrideButton();
    EXPECT_EQ(pill->text(), "All: Opus");
    EXPECT_TRUE(pill->toolTip().contains("Opus, high thinking " + on.endText()));

    // Another size of file as well: the controller re-reads on a changed size or
    // time, and these two writes can share a millisecond.
    config.setClaudeOverride({.choice = {.model = "opus", .effort = {}}, .untilSecs = nowSecs() - 1});
    controller.refreshOverrideButton();
    EXPECT_TRUE(pill->isHidden());

    // It goes by itself: a window that is not active gets no status tick.
    config.setClaudeOverride({.choice = {.model = "sonnet", .effort = {}}, .untilSecs = nowSecs() + 2});
    controller.refreshOverrideButton();
    EXPECT_FALSE(pill->isHidden());
    EXPECT_TRUE(ants_test::waitUntil([pill] { return pill->isHidden(); }));

    config.setClaudeOverride({.choice = {.model = {}, .effort = "medium"}, .untilSecs = 0});
    controller.refreshOverrideButton();
    EXPECT_EQ(pill->text(), "All: medium thinking");
}

// INV-4 — at no width is the pill's text cut: neither the full text, beside one
// wide neighbour, nor the short one in a bar too narrow for its pills. (A layout
// short of room takes it from the widest first, so those are narrower.)
TEST(ClaudeModelChoice, ThePillsTextIsNeverCut) {
    Desk desk;
    Config config;
    config.setClaudeOverride({.choice = {.model = "opus", .effort = "xhigh"}, .untilSecs = 0});
    for (const auto &[neighbours, neighbourWidth] : {std::pair{1, 400}, {6, 60}}) {
        QWidget window;
        auto *bar = new QStatusBar(&window);
        ClaudeStatusBarController controller(bar, nullptr);
        controller.applyTheme(QStringLiteral("Dark"));
        for (int i = 0; i < neighbours; ++i) {
            auto *neighbour = new QLabel(bar);
            neighbour->setFixedWidth(neighbourWidth);
            bar->addPermanentWidget(neighbour);
        }
        const auto *pill = bar->findChild<QPushButton *>("claudeOverrideBtn");
        window.resize(1400, 60);
        window.show();
        QSet<QString> seen;
        for (int width = 1400; width >= 420; width -= 20) {
            bar->resize(width, 30);
            for (int pass = 0; pass < 2; ++pass) {   // the bar lays itself out after each
                controller.refreshOverrideButton();
                QCoreApplication::processEvents();
            }
            EXPECT_GE(pill->width(), pill->sizeHint().width()) << "in a bar of " << width;
            seen << pill->text();
        }
        EXPECT_EQ(seen, (QSet<QString>{"All: Opus", "All: Opus, xhigh thinking until switched off"}));
    }
}

TEST(ClaudeModelChoice, AFullModelIdIsShownAsItIs) {
    EXPECT_EQ((ClaudeChoice{.model = "claude-opus-5-6[1m]", .effort = {}}).text(), "claude-opus-5-6[1m]");
    EXPECT_EQ((ClaudeChoice{.model = "opus", .effort = {}}).text(), "Opus");
}

// INV-4 — in a real window: each pill and the menu open it for the folder the
// tab's shell is in, and OK shows the pill at once.
TEST(ClaudeModelChoice, TheWindowOpensForTheTabsFolderAndThePillFollows) {
    ants_test::WindowSandbox box;
    ASSERT_TRUE(box.init());
    box.guard.setEnv("ANTS_CLAUDE_WRAPPER_DIR", box.tmp.path().toUtf8());
    const QString folder = QFileInfo(box.tmp.path()).canonicalFilePath() + "/tab-folder";
    ASSERT_TRUE(QDir().mkpath(folder));
    const QString before = QDir::currentPath();
    ASSERT_TRUE(QDir::setCurrent(folder));
    MainWindow window;
    window.show();
    const auto *terminal = window.findChild<TerminalWidget *>();
    ASSERT_NE(terminal, nullptr);
    const bool there = ants_test::waitUntil([&] { return terminal->shellCwd() == folder; });
    QDir::setCurrent(before);
    ASSERT_TRUE(there) << terminal->shellCwd().toStdString();

    for (const char *name : {"claudeOverrideBtn", "claudeModelStateBtn", "claudeThinkingBtn"}) {
        auto *pill = window.findChild<QPushButton *>(QLatin1String(name));
        ASSERT_NE(pill, nullptr) << name;
        pill->click();
        const QPointer<ClaudeModelDialog> d = window.findChild<ClaudeModelDialog *>();
        ASSERT_FALSE(d.isNull()) << name << " opened nothing";
        EXPECT_EQ(d->findChild<QGroupBox *>("claudeModelProjectBox")->toolTip(), folder);
        d->reject();
        EXPECT_TRUE(ants_test::waitUntil([&d] { return d.isNull(); }));
    }
    QAction *entry = nullptr;
    for (QAction *a : window.findChildren<QAction *>())
        if (a->text().remove('&').startsWith("Model and Effort")) entry = a;
    ASSERT_NE(entry, nullptr);
    entry->trigger();
    auto *d = window.findChild<ClaudeModelDialog *>();
    ASSERT_NE(d, nullptr);
    setEvery(*d, true);
    pick(*d, "claudeModelAll", "opus");
    okOf(*d)->click();
    const auto *pill = window.findChild<QPushButton *>("claudeOverrideBtn");
    EXPECT_FALSE(pill->isHidden()) << "OK must show it without waiting for the next tick";

    // A choice another Ants made comes with the status tick, which runs while
    // the window is active; another window may hold that here.
    Config other;
    other.setClaudeOverride({.choice = {.model = "haiku", .effort = "low"}, .untilSecs = 0});
    QEvent activated(QEvent::WindowActivate);
    QCoreApplication::sendEvent(&window, &activated);
    EXPECT_TRUE(ants_test::waitUntil([pill] { return pill->text().startsWith("All: Haiku"); }));
}
