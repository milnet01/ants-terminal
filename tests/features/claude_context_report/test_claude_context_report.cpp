// Contract: spec.md beside this file (ANTS-5174).

#include "claudeaddon.h"
#include "claudecontextreport.h"
#include "claudeintegration.h"
#include "config.h"
#include "elidedlabel.h"
#include "mainwindow.h"
#include "settingsdialog.h"
#include "statusinfowindow.h"
#include "terminalwidget.h"

#include "../../_support/testfiles.h"
#include "../../_support/window_sandbox.h"

#include <gtest/gtest.h>

#include <QDateTime>
#include <QDialogButtonBox>
#include <QLabel>
#include <QProcess>
#include <QProgressBar>
#include <QPushButton>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QSpinBox>
#include <QTemporaryDir>
#include <QTest>

#include <algorithm>
#include <csignal>

namespace {

const char *const kAnswer = R"j({"ask":"42","window":200000,"autoCompactAt":160000,
 "categories":[
  {"id":"system_prompt","kind":"used","tokens":3000},{"id":"system_tools","kind":"used","tokens":9000},
  {"id":"mcp_tools","kind":"used","tokens":2000},{"id":"skills","kind":"used","tokens":1500},
  {"id":"memory_files","kind":"used","tokens":20000},{"id":"mcp_tools_deferred","kind":"deferred","tokens":70000},
  {"id":"messages","kind":"used","tokens":90000},{"id":"from_the_future","kind":"used","tokens":100},
  {"id":"autocompact_buffer","kind":"buffer","tokens":33000},{"id":"free_space","kind":"free","tokens":41400}],
 "messages":{"toolCallTokens":10000,"toolResultTokens":50000,"attachmentTokens":95000,
  "assistantMessageTokens":15000,"userMessageTokens":8000,"redirectedContextTokens":2500,"unattributedTokens":500,
  "toolCallsByType":[{"name":"Bash","callTokens":4000,"resultTokens":16000},{"name":"Read","callTokens":1000,"resultTokens":29000},
   {"name":"a<b>","callTokens":5000,"resultTokens":0},{"name":"d","callTokens":0,"resultTokens":3},
   {"name":"e","callTokens":0,"resultTokens":4},{"name":"f","callTokens":0,"resultTokens":2},{"name":"g","callTokens":0,"resultTokens":1}]}})j";

struct Desk {
    QTemporaryDir tmp;
    QString file = tmp.path() + "/context-usage.json";
    explicit Desk(const QByteArray &text) { ants_test::writeFile(file, text); }
};

QStringList rowsOf(const ClaudeContextReport &report) {
    QStringList rows;
    for (const auto &row : report.rows)
        rows << (row.part ? QStringLiteral("- ") : QString()) + row.label + ' ' + QString::number(row.tokens);
    return rows;
}

}  // namespace

// INV-3
TEST(ClaudeContextReport, WhatIsInUseLargestFirst) {
    const Desk desk(kAnswer);
    const auto report = ClaudeContextReport::read(desk.file, "42");
    ASSERT_TRUE(report);
    EXPECT_EQ(rowsOf(*report), (QStringList{
        "Its tool calls and what they gave back 60000",
        "- Files it read 30000", "- Commands it ran 20000", "- a<b> 5000", "- e 4", "- d 3",
        "Your instructions (CLAUDE.md, memory) 20000",
        "Claude's replies 15000",
        "Claude Code itself 12000",
        "Your messages 8000",
        "Reminders and attached files 7000",
        "Skills, agents and MCP tools 3500",
        "Other 100"}));
    EXPECT_EQ(report->freeTokens, 41400);
    const QString table = report->table(QTime(9, 5));
    for (const char *expected : {"60,000", "30.0%", "41,400", "20.7%", "33,000", "16.5%", "09:05", "200,000", "160,000", "a&lt;b&gt;"})
        EXPECT_TRUE(table.contains(expected)) << expected << " is not in " << table.toStdString();
    EXPECT_FALSE(table.contains("<b>"));
}

// INV-3 — the parts are estimates of their own, and can come to more.
TEST(ClaudeContextReport, ThePartsNeverExceedTheConversation) {
    const Desk desk(R"j({"ask":"1","window":1000,"categories":[{"id":"messages","kind":"used","tokens":90}],
        "messages":{"toolCallTokens":60,"toolResultTokens":60,"assistantMessageTokens":60,"attachmentTokens":500,
        "toolCallsByType":[{"name":"Bash","callTokens":60,"resultTokens":60}]}})j");
    const auto report = ClaudeContextReport::read(desk.file, "1");
    ASSERT_TRUE(report);
    EXPECT_EQ(rowsOf(*report), (QStringList{"Its tool calls and what they gave back 60", "- Commands it ran 60",
                                            "Claude's replies 30"}));
}

// INV-3 — a session that does not itemise its messages still gets a table.
TEST(ClaudeContextReport, AnAnswerWithoutPartsStillAddsUp) {
    const Desk desk(R"j({"ask":"1","window":0,"categories":[{"id":"messages","kind":"used","tokens":90}]})j");
    const auto report = ClaudeContextReport::read(desk.file, "1");
    ASSERT_TRUE(report);
    EXPECT_EQ(rowsOf(*report), QStringList{"The conversation 90"});
    EXPECT_FALSE(report->table({}).contains('%')) << "no window, so no share";
    EXPECT_FALSE(report->table({}).contains("by itself"));
}

// INV-2
TEST(ClaudeContextReport, AnotherAnswerIsNotShown) {
    const Desk desk(kAnswer);
    EXPECT_FALSE(ClaudeContextReport::read(desk.file, "43"));
    EXPECT_FALSE(ClaudeContextReport::read(desk.tmp.path() + "/none", "42"));
    const Desk half(QByteArray(kAnswer).left(400));
    EXPECT_FALSE(ClaudeContextReport::read(half.file, "42"));
}

// INV-4
TEST(ClaudeFillWatch, EachChatIsToldOncePerFilling) {
    ClaudeFillWatch watch;
    const auto look = [&](int a, int b, int level = 80) {
        QStringList names;
        for (const auto &chat : watch.newlyFull({{"1", "a", a, false}, {"2", "b", b, false}}, level))
            names << chat.name;
        return names.join(',');
    };
    EXPECT_EQ(look(79, 10), "");
    EXPECT_EQ(look(80, 10), "a");
    EXPECT_EQ(look(90, 85), "b");
    EXPECT_EQ(look(76, 85), "") << "it hovers";
    EXPECT_EQ(look(81, 85), "");
    EXPECT_EQ(look(74, 85), "");
    EXPECT_EQ(look(80, 85), "a") << "it shrank and filled again";
    EXPECT_EQ(look(99, 99, 0), "") << "never";
    EXPECT_EQ(look(99, 99), "a,b");
    EXPECT_EQ(look(86, 99, 90), "") << "the level went up past it";
    EXPECT_EQ(look(90, 99, 90), "a");

    // Another chat in the same tab, as after /resume.
    QStringList names;
    for (const auto &chat : watch.newlyFull({{"3", "a", 95, false}}, 90)) names << chat.name;
    EXPECT_EQ(names, QStringList{"a"});
}

// INV-4
TEST(ClaudeFillWatch, TheLevelIsASetting) {
    ants_test::WindowSandbox box;
    ASSERT_TRUE(box.init());
    Config config;
    EXPECT_EQ(config.claudeContextWarnPercent(), 80);
    {
        SettingsDialog dialog(&config);
        auto *level = dialog.findChild<QSpinBox *>("claudeContextWarn");
        ASSERT_NE(level, nullptr);
        EXPECT_EQ(level->value(), 80);
        level->setValue(0);
        EXPECT_EQ(level->text(), "Never");
        dialog.findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Ok)->click();
    }
    EXPECT_EQ(Config().claudeContextWarnPercent(), 0);
}

// INV-5
TEST(ClaudeContextReport, AChatsOwnWindowBeatsTheSetting) {
    ants_test::WindowSandbox box;
    ASSERT_TRUE(box.init());
    const QString dir = QFileInfo(ClaudeAddon::requestsPath()).path() + "/contexts/";
    ClaudeAddon::tidyContexts();   // before there is one
    ASSERT_TRUE(QDir().mkpath(dir));
    const QString id = "c17cfddc-0438-4f68-b104-d728c37aedc9";
    EXPECT_EQ(ClaudeAddon::contextWindow(id, 7), 7);
    ants_test::writeFile(dir + id + ".window", "400000");
    EXPECT_EQ(ClaudeAddon::contextWindow(id, 7), 400000);
    ants_test::writeFile(dir + id + ".window", "");
    EXPECT_EQ(ClaudeAddon::contextWindow(id, 7), 7) << "caught part-written";
    ants_test::writeFile(dir + "../elsewhere.window", "99");
    EXPECT_EQ(ClaudeAddon::contextWindow("../elsewhere", 7), 7);

    QFile old(dir + "old");
    ASSERT_TRUE(old.open(QIODevice::WriteOnly));
    ASSERT_TRUE(old.setFileTime(QDateTime::currentDateTime().addDays(-31), QFileDevice::FileModificationTime));
    old.close();
    ClaudeAddon::tidyContexts();
    EXPECT_FALSE(QFileInfo::exists(dir + "old"));
    EXPECT_TRUE(QFileInfo::exists(dir + id + ".window"));
}

// INV-1 — one line that names the session and the question.
TEST(ClaudeContextReport, TheQuestionNamesItsSession) {
    ants_test::WindowSandbox box;
    ASSERT_TRUE(box.init());
    ASSERT_TRUE(QDir().mkpath(QFileInfo(ClaudeAddon::requestsPath()).path()));
    const QString id = "c17cfddc-0438-4f68-b104-d728c37aedc9";
    EXPECT_FALSE(ClaudeAddon::askWhatFillsContext(id + "\ncompact x", "1"));
    EXPECT_FALSE(ClaudeAddon::askWhatFillsContext("", "1"));
    EXPECT_TRUE(ClaudeAddon::askWhatFillsContext(id, "42"));
    EXPECT_EQ(ants_test::slurpBytes(ClaudeAddon::requestsPath()), ("context " + id + " 42\n").toUtf8());
}

// INV-1, INV-2, INV-4 and INV-5, in a real window with a stand-in for Claude.
TEST(ClaudeContextReport, AFullChatIsToldAndItsMeterAnswersAClick) {
    ants_test::WindowSandbox box;
    ASSERT_TRUE(box.init());
    box.guard.unsetEnv("CLAUDE_CONFIG_DIR");
    {
        Config config;
        config.setConfirmCloseWithProcesses(false);
        config.setWelcomeShown(true);   // these two windows would take the focus
        config.setLastSeenVersion("9999");
    }
    const QString dataDir = QFileInfo(ClaudeAddon::requestsPath()).path();
    // The add-on's listener is a child of Claude, which is how Ants knows it hears.
    const QString claude = box.tmp.filePath("claude");
    ASSERT_TRUE(QFile::link("/bin/sh", claude));
    ASSERT_TRUE(QDir().mkpath(dataDir + "/contexts"));
    // Keeps the notice off the desktop, and here to read.
    const QString notice = box.tmp.filePath("notice"), bin = box.tmp.filePath("bin");
    ASSERT_TRUE(QDir().mkpath(bin));
    ants_test::writeFile(bin + "/notify-send", ("#!/bin/sh\necho \"$@\" >> '" + notice + "'\n").toUtf8());
    ASSERT_TRUE(QFile::setPermissions(bin + "/notify-send", QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
    box.guard.setEnv("PATH", (bin + ':' + qEnvironmentVariable("PATH")).toUtf8());

    MainWindow w;
    w.show();
    w.activateWindow();
    ASSERT_TRUE(ants_test::waitUntil([&] { return w.isActiveWindow(); }));
    auto *pane = w.findChild<TerminalWidget *>();
    ASSERT_NE(pane, nullptr);
    ASSERT_TRUE(ants_test::waitUntil([&] { return pane->shellPid() > 0; }));
    pane->writeCommand(claude + " -c \"tail -q -n 0 -F '" + dataDir + "/claude-mod/../session-requests' & wait\"");
    pid_t pid = 0;
    ASSERT_TRUE(ants_test::waitUntil([&] {
        pid = ClaudeIntegration::findClaudeChildPid(pane->shellPid());
        return pid > 0 && ClaudeAddon::hears(pid);
    }));
    const auto stop = qScopeGuard([&] { ::kill(-pid, SIGKILL); });

    const QString id = "c17cfddc-0438-4f68-b104-d728c37aedc9", other = "f437ba4c-7556-4b48-85ea-faf614592950";
    const QString home = box.tmp.filePath("home/.claude");
    const QString chats = home + "/projects/" + ClaudeIntegration::encodeProjectPath(
        QFileInfo(QString("/proc/%1/cwd").arg(pid)).canonicalFilePath());
    ASSERT_TRUE(QDir().mkpath(chats) && QDir().mkpath(home + "/sessions"));
    const auto chat = [&](const QString &session, int tokens, const QByteArray &then = {}) {
        ants_test::writeFile(chats + '/' + session + ".jsonl",
            R"({"type":"assistant","timestamp":")" + QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs).toUtf8()
            + R"(","message":{"stop_reason":"end_turn","usage":{"input_tokens":0,"cache_creation_input_tokens":0,)"
              R"("cache_read_input_tokens":)" + QByteArray::number(tokens)
            + R"(,"output_tokens":0},"content":[{"type":"text","text":"x"}]}})" + '\n' + then);
        ants_test::writeFile(home + QString("/sessions/%1.json").arg(pid), "{\"sessionId\":\"" + session.toUtf8() + "\"}");
    };
    ants_test::writeFile(dataDir + "/contexts/" + id + ".window", "400000");
    chat(id, 340000);

    const ElidedLabel *said = nullptr;
    for (const QLabel *label : w.findChildren<QLabel *>())
        if (label->accessibleName() == "Status notification") said = dynamic_cast<const ElidedLabel *>(label);
    ASSERT_NE(said, nullptr);
    EXPECT_TRUE(ants_test::waitUntil([&] { return said->fullText().contains("85% full"); }))
        << said->fullText().toStdString();
    // ANTS-5164 — the other thing told about a chat (../claude_repeats/spec.md INV-6).
    ants_test::writeFile(dataDir + "/contexts/" + id + ".repeat", "mcp__x__read_region");
    EXPECT_TRUE(ants_test::waitUntil([&] { return said->fullText().contains("circles: it used read_region"); }))
        << said->fullText().toStdString();
    auto *meter = w.findChild<QProgressBar *>();
    ASSERT_NE(meter, nullptr);
    EXPECT_TRUE(ants_test::waitUntil([&] { return meter->isVisible() && meter->value() == 85; })) << meter->value();

    // Deliver the click without pumping the event loop between release and the assertion.
    const QPoint center = meter->rect().center();
    for (const auto type : {QEvent::MouseButtonPress, QEvent::MouseButtonRelease}) {
        QMouseEvent click(type, center, meter->mapToGlobal(center), Qt::LeftButton,
                          type == QEvent::MouseButtonPress ? Qt::LeftButton : Qt::NoButton, Qt::NoModifier);
        QCoreApplication::sendEvent(meter, &click);
    }
    EXPECT_TRUE(meter->property(statusinfo::kStartupProperty).toString().isEmpty())
        << "The click must return before the background inventory arrives";
    const auto shown = [&](const char *text) {
        return ants_test::waitUntil([&] {
            const auto *window = w.findChild<QDialog *>("statusInfoWindow");
            const auto labels = window ? window->findChildren<QLabel *>() : QList<QLabel *>();
            return std::ranges::any_of(labels, [&](const QLabel *label) { return label->text().contains(text); });
        });
    };
    EXPECT_TRUE(shown("Asking Claude"));
    const QString line = QString::fromUtf8(ants_test::slurpBytes(ClaudeAddon::requestsPath()));
    ASSERT_TRUE(line.startsWith("context " + id + ' ')) << line.toStdString();
    ants_test::writeFile(ClaudeAddon::contextAnswerPath(id),
                         QByteArray(kAnswer).replace("\"42\"", '"' + line.section(' ', 2).trimmed().toUtf8() + '"'));
    EXPECT_TRUE(shown("What fills it"));
    EXPECT_TRUE(shown("Loaded at the start of every chat"));

    chat(other, 1000);   // /clear
    // The status tick rests while another window is in front, and a click on
    // the bar does nothing.
    w.findChild<QDialog *>("statusInfoWindow")->close();
    w.activateWindow();
    EXPECT_TRUE(ants_test::waitUntil([&] {
        return meter->property(statusinfo::kDetailProperty).toString().isEmpty()
            && meter->property(statusinfo::kStartupProperty).toString().isEmpty();
    })) << "the table is about the chat before";

    // A saved setting does not overrule the chat's own window.
    ants_test::writeFile(dataDir + "/contexts/" + other + ".window", "2000");
    ASSERT_TRUE(ants_test::waitUntil([&] { return meter->value() == 50; })) << meter->value();
    const QSignalSpy moved(meter, &QProgressBar::valueChanged);
    Config().setClaudeContextWindowTokens(4000000);
    ASSERT_TRUE(ants_test::waitUntil([&] { return said->fullText().contains("reloaded"); }));
    EXPECT_EQ(moved.size(), 0) << "the setting was used for a moment";

    // The same tab, now behind another, with a chat that is at work and full.
    ASSERT_TRUE(QMetaObject::invokeMethod(&w, "newTab"));
    EXPECT_FALSE(QFileInfo::exists(notice));
    chat("0a1b2c3d-1111-4222-8333-444455556666", 3960000,
         R"({"type":"user","timestamp":")" + QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs).toUtf8()
             + R"(","message":{"role":"user","content":"go on"}})" + '\n');
    EXPECT_TRUE(ants_test::waitUntil([&] { return ants_test::slurpBytes(notice).contains("99% full"); }));
    ants_test::writeFile(dataDir + "/contexts/0a1b2c3d-1111-4222-8333-444455556666.repeat", "Bash");
    EXPECT_TRUE(ants_test::waitUntil([&] { return ants_test::slurpBytes(notice).contains("circles: it used Bash"); }));
    ASSERT_TRUE(QMetaObject::invokeMethod(&w, "closeTab", Q_ARG(int, 1)));
    ASSERT_TRUE(ants_test::waitUntil([&] { return meter->isVisible() && meter->value() == 99; })) << meter->value();

    // A Claude that does not hear Ants.
    QProcess::execute("pkill", {"-P", QString::number(pid), "tail"});
    ASSERT_TRUE(ants_test::waitUntil([&] { return !ClaudeAddon::hears(pid); }));
    QTest::mouseClick(meter, Qt::LeftButton);
    EXPECT_TRUE(shown("Start Claude again"));
}

// INV-1 — each click asks again, before the window shows.
TEST(ClaudeContextReport, AClickOnAPillAsksBeforeItsWindowShows) {
    QLabel pill("Context");
    pill.setToolTip("12% full");
    int asked = 0;
    statusinfo::attach(&pill, "Context", [&] { statusinfo::setDetail(&pill, QString("answer %1").arg(++asked)); });
    pill.show();
    for (int click : {1, 2}) {
        QTest::mouseClick(&pill, Qt::LeftButton);
        EXPECT_EQ(asked, click);
        const auto *window = pill.window()->findChild<QDialog *>("statusInfoWindow");
        ASSERT_NE(window, nullptr);
        bool shown = false;
        for (const QLabel *text : window->findChildren<QLabel *>())
            shown = shown || text->text().contains(QString("answer %1").arg(click));
        EXPECT_TRUE(shown) << "click " << click;
    }
}
