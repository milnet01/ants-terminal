// Feature-conformance test for the Claude panel — see spec.md.

#include "../../_support/srcgrep.h"
#include "../../_support/testfiles.h"
#include "../../_support/xdg_guard.h"
#include "claudeagentcards.h"
#include "claudeagentspage.h"
#include "claudepanel.h"
#include "config.h"
#include "sidepanel.h"

#include <gtest/gtest.h>

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFontMetrics>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QSplitter>
#include <QTabWidget>
#include <QTemporaryDir>

namespace {

const QDateTime kStart = QDateTime::fromMSecsSinceEpoch(1'767'000'000'000);

// Helper transcripts mark every record a side chain.
QByteArray record(const QString &type, const QJsonObject &part, const QString &message = "m") {
    return QJsonDocument(QJsonObject{{"type", type}, {"cwd", "/p"}, {"isSidechain", true},
                                     {"message", QJsonObject{{"id", message},
                                                             {"content", QJsonArray{part}}}}})
               .toJson(QJsonDocument::Compact) + '\n';
}

QByteArray call(const QString &id, const QString &tool, const QJsonObject &input,
                const QString &message = "m") {
    return record("assistant", {{"type", "tool_use"}, {"id", id}, {"name", tool}, {"input", input}},
                  message);
}

QByteArray result(const QString &id) {
    return record("user", {{"type", "tool_result"}, {"tool_use_id", id}});
}

ClaudeBackgroundTask agent(const QString &id, int startedSecs = 0) {
    ClaudeBackgroundTask t;
    t.id = id;
    t.description = QStringLiteral("Task ") + id;
    t.kind = ClaudeBackgroundTask::Kind::Agent;
    t.startedAt = kStart.addSecs(startedSecs);
    return t;
}

struct Session {
    QTemporaryDir dir;
    QString path = dir.filePath(QStringLiteral("s.jsonl"));

    bool write(const QString &id, const QByteArray &transcript) const {
        const QString base = dir.filePath(QStringLiteral("s/subagents/agent-") + id);
        return ants_test::writeFile(base + QStringLiteral(".jsonl"), transcript)
            && ants_test::writeFile(base + QStringLiteral(".meta.json"),
                                    R"({"agentType":"Explore","model":"opus"})");
    }
};

QString doing(const Session &s, const QByteArray &transcript) {
    EXPECT_TRUE(s.write("a", transcript));
    return ClaudeAgentReader().read(s.path, {agent("a")}).value(0).doing;
}

}  // namespace

TEST(ClaudePanel, Inv1SaysWhatAnAgentIsDoing) {
    const Session s;
    const QByteArray read = call("1", "Read", {{"file_path", "/p/src/a.cpp"}});
    const QByteArray make = call("2", "Bash", {{"command", "make all"}});
    EXPECT_EQ(doing(s, read), QStringLiteral("Read: src/a.cpp"));
    EXPECT_EQ(doing(s, read + make + result("2")), QStringLiteral("Read: src/a.cpp"))
        << "the older call is the one still running";
    EXPECT_EQ(doing(s, read + result("1") + make + result("2")),
              QStringLiteral("Thinking, after Bash: make all"));
    EXPECT_EQ(doing(s, read + call("3", "Bash", {{"command", "ls"}}, "later") + result("3")),
              QStringLiteral("Thinking, after Bash: ls")) << "the first call was cut off";
    EXPECT_EQ(doing(s, read + result("1") + call("4", "Poll", {})), QStringLiteral("Read: src/a.cpp"))
        << "Poll waits for the call before it";
    EXPECT_EQ(doing(s, record("user", {{"type", "text"}, {"text", "go"}})), QStringLiteral("Starting"));

    const ClaudeAgentCard card = ClaudeAgentReader().read(s.path, {agent("a")}).value(0);
    const qint64 now = kStart.toMSecsSinceEpoch() + 134'000;
    EXPECT_EQ(card.card(now, 90), QStringLiteral("Task a\nExplore, opus · 2m 14s\nStarting"));
    EXPECT_EQ(card.card(now, 5), QStringLiteral("Task a\nExplore, opus · 2m 14s\nStart…"));
    EXPECT_EQ(card.row(now), QStringLiteral("Task a · 2m 14s · Starting"));
}

TEST(ClaudePanel, Inv2OnlyRunningAgentsOldestFirst) {
    const Session s;
    ClaudeBackgroundTask ended = agent("b"), shell = agent("c");
    ended.finished = true;
    shell.kind = ClaudeBackgroundTask::Kind::Shell;
    const QList<ClaudeAgentCard> cards =
        ClaudeAgentReader().read(s.path, {agent("late", 9), ended, shell, agent("early", 1)});
    ASSERT_EQ(cards.size(), 2);
    EXPECT_EQ(cards.at(0).task, QStringLiteral("Task early"));
    EXPECT_EQ(cards.at(1).task, QStringLiteral("Task late"));
}

TEST(ClaudePanel, Inv3ReadsOnFromWhereItStopped) {
    const Session s;
    ClaudeAgentReader reader;
    const auto now = [&](const QString &id = "a") {
        return reader.read(s.path, {agent(id)}).value(0).doing;
    };
    QByteArray all = call("1", "Bash", {{"command", "aaaa"}});
    ASSERT_TRUE(s.write("a", all));
    EXPECT_EQ(now(), QStringLiteral("Bash: aaaa"));
    ASSERT_TRUE(s.write("b", all));
    EXPECT_EQ(now("b"), QStringLiteral("Bash: aaaa"));
    // Changing what was read shows whether it is read again.
    all.replace("aaaa", "bbbb");
    all += result("1") + record("assistant", {{"type", "text"}, {"text", QString(300'000, QLatin1Char('x'))}});
    ASSERT_TRUE(s.write("a", all));
    EXPECT_EQ(now(), QStringLiteral("Thinking, after Bash: aaaa"));
    ASSERT_TRUE(s.write("a", all + call("2", "Read", {{"file_path", "/p/c"}})));
    EXPECT_EQ(now(), QStringLiteral("Read: c"));
}

TEST(ClaudePanel, Inv4ManyAgentsTakeALineEach) {
    const Session s;
    QList<ClaudeBackgroundTask> tasks;
    QString transcript;
    ClaudeAgentsPage panel([&] { return ClaudeAgentsPage::Chat{transcript, tasks}; });
    const auto labels = [&] {
        return panel.findChild<QWidget *>(QStringLiteral("claudePanelAgents"))->findChildren<QLabel *>();
    };
    const auto *heading = panel.findChild<QLabel *>(QStringLiteral("claudePanelHeading"));
    // The heading a refresh ends on: a worker reads, then the panel shows it.
    const auto refreshed = [&](const QString &expected) {
        panel.refresh();
        QElapsedTimer t;
        t.start();
        while (heading->text() != expected && t.elapsed() < 30000)
            QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
        return heading->text() == expected;
    };
    for (const QWidget *w : panel.findChildren<QWidget *>())
        EXPECT_EQ(w->focusPolicy() & Qt::ClickFocus, 0) << "a click would take the keyboard from the shell";
    EXPECT_TRUE(refreshed(QStringLiteral("No Claude chat in this tab")));
    transcript = s.path;
    EXPECT_TRUE(refreshed(QStringLiteral("No helper agents running in the background")));
    ASSERT_TRUE(s.write("0", call("1", "Bash", {{"command", QString(200, QLatin1Char('x'))}})));
    for (int i = 0; i < 6; ++i) tasks.append(agent(QString::number(i), i));
    ASSERT_TRUE(refreshed(QStringLiteral("Helper agents running: 6")));
    ASSERT_EQ(labels().size(), 6);
    EXPECT_EQ(labels().at(0)->text().section(QLatin1Char('\n'), 2),
              QStringLiteral("Bash: ") + QString(84, QLatin1Char('x')) + QStringLiteral("…"));
    EXPECT_TRUE(labels().at(0)->toolTip().contains(QString(200, QLatin1Char('x'))));
    tasks.append(agent("6", 6));
    ASSERT_TRUE(refreshed(QStringLiteral("Helper agents running: 7")));
    ASSERT_EQ(labels().size(), 7);
    EXPECT_FALSE(labels().at(0)->text().contains(QLatin1Char('\n')));
    EXPECT_NE(labels().at(0)->objectName(), QStringLiteral("claudeAgentCard"))
        << "a card's border and padding cut off a one-line row";
    EXPECT_TRUE(labels().at(0)->toolTip().contains(QString(200, QLatin1Char('x'))));

    // Asked again while a worker reads: the answer shown is the newer one.
    panel.refresh();
    tasks.clear();
    ASSERT_TRUE(refreshed(QStringLiteral("No helper agents running in the background")));
    EXPECT_TRUE(labels().isEmpty());
}

// A list view cut off the last line of a card that wrapped.
TEST(ClaudePanel, Inv4ACardIsTallEnoughForItsText) {
    const Session s;
    ClaudeBackgroundTask t = agent("a");
    t.description = QStringLiteral("Check every one of the documents for stale links and dates");
    ASSERT_TRUE(s.write("a", call("1", "Bash", {{"command", QString(20, QLatin1Char('x')) + " and more words here"}})));
    ClaudePanel panel;
    panel.addPage(new ClaudeAgentsPage([&] { return ClaudeAgentsPage::Chat{s.path, {t}}; }), "Agents");
    panel.setThemeColors(Qt::black, Qt::white);
    panel.setFontPointSize(11);
    panel.resize(200, 600);
    panel.show();
    const QWidget *content = panel.findChild<QWidget *>(QStringLiteral("claudePanelAgents"));
    QElapsedTimer waited;
    waited.start();
    while (!content->findChild<QLabel *>() && waited.elapsed() < 30000)
        QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
    const auto *label = content->findChild<QLabel *>();
    ASSERT_TRUE(label);
    QCoreApplication::processEvents();
    EXPECT_LT(label->width(), 200);
    EXPECT_GE(label->height(), label->heightForWidth(label->width()));
    EXPECT_GT(label->height(), 4 * QFontMetrics(label->font()).height()) << "it did not wrap";
}

TEST(ClaudePanel, Inv5RefreshesThePageInFrontWhileShown) {
    struct Page : ClaudePanelPage {
        int asked = 0;
        void refresh() override { ++asked; }
    };
    ClaudePanel panel;
    auto *front = new Page, *back = new Page;
    panel.addPage(front, "Front");
    panel.addPage(back, "Back");
    EXPECT_FALSE(panel.refreshing());
    EXPECT_EQ(front->asked, 0);
    panel.show();
    EXPECT_EQ(front->asked, 1);
    EXPECT_TRUE(panel.refreshing());
    panel.findChild<QTabWidget *>()->setCurrentIndex(1);
    EXPECT_EQ(front->asked, 1);
    EXPECT_EQ(back->asked, 1) << "a page is brought up to date as it comes to the front";
    for (const QWidget *w : panel.findChildren<QWidget *>())
        EXPECT_EQ(w->focusPolicy() & Qt::ClickFocus, 0) << "a click would take the keyboard from the shell";
    panel.hide();
    EXPECT_FALSE(panel.refreshing());
}

TEST(ClaudePanel, Inv6EachPanelKeepsItsWidth) {
    QSplitter splitter(Qt::Horizontal);
    splitter.setHandleWidth(0);
    auto *tabs = new QWidget(&splitter), *list = new QWidget(&splitter), *claude = new QWidget(&splitter);
    for (QWidget *w : {tabs, list, claude}) splitter.addWidget(w);
    splitter.resize(1000, 400);
    splitter.show();
    for (bool listRight : {false, true, false}) {
        sidepanel::arrange(&splitter, tabs, {{list, listRight, 200}, {claude, true, 300}});
        QCoreApplication::processEvents();
        for (int width : {1000, 1400, 1000}) {
            splitter.resize(width, 400);
            QCoreApplication::processEvents();
            EXPECT_EQ(splitter.sizes(), (listRight ? QList<int>{width - 500, 200, 300}
                                                   : QList<int>{200, width - 500, 300}))
                << listRight << ' ' << width;
        }
        EXPECT_EQ(splitter.widget(2), claude);
    }
}

TEST(ClaudePanel, Inv7SettingsRoundTripAndReachTheWindow) {
    QTemporaryDir home;
    ants_test::XdgGuard xdg;
    xdg.setEnv("XDG_CONFIG_HOME", home.path().toUtf8());
    {
        Config c;
        EXPECT_FALSE(c.claudePanel());
        EXPECT_EQ(c.claudePanelWidth(), 320);
        c.setClaudePanel(true);
        c.setClaudePanelWidth(410);
    }
    const Config again;
    EXPECT_TRUE(again.claudePanel());
    EXPECT_EQ(again.claudePanelWidth(), 410);
    const std::string window = ants_test::slurpMainWindow();
    const struct { const char *function, *text; } wiring[] = {
        {"void MainWindow::reapplyConfig(", "applyClaudePanelConfig();"},
        {"void MainWindow::arrangeSidePanels(", "{m_claudePanel, true, m_config.claudePanelWidth()}"},
        {"void MainWindow::saveSidePanelWidths(", "m_config.setClaudePanelWidth(widthOf(m_claudePanel))"},
        {"void MainWindow::applyClaudePanelConfig(", "&QTabWidget::currentChanged, m_claudePanel"},
    };
    for (const auto &w : wiring)
        EXPECT_NE(ants_test::slurpFunctionBody(window, w.function).find(w.text), std::string::npos)
            << w.function;
}
