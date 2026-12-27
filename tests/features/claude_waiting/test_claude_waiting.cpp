// Feature-conformance test for the Claude panel's Waiting page — see spec.md.

#include "../../_support/srcgrep.h"
#include "../../_support/testfiles.h"
#include "claudewaitingpage.h"
#include "claudewaits.h"

#include <gtest/gtest.h>

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QLabel>
#include <QMouseEvent>
#include <QTemporaryDir>

#include <memory>

namespace {

QByteArray event(const QString &type, const QJsonValue &content, int atSecs = 0) {
    return QJsonDocument(QJsonObject{
               {"type", type},
               {"timestamp", QDateTime::fromSecsSinceEpoch(1'767'000'000 + atSecs).toUTC().toString(Qt::ISODate)},
               {"message", QJsonObject{{"content", content}}}})
               .toJson(QJsonDocument::Compact) + '\n';
}

QByteArray says(const QString &text, int atSecs = 0) {
    return event("assistant", QJsonArray{QJsonObject{{"type", "text"}, {"text", text}}}, atSecs);
}

QByteArray calls(const QString &id, const QString &tool, const QJsonObject &input = {}) {
    return event("assistant", QJsonArray{QJsonObject{{"type", "tool_use"}, {"id", id}, {"name", tool},
                                                     {"input", input}}});
}

QByteArray answers(const QString &id) {
    return event("user", QJsonArray{QJsonObject{{"type", "tool_result"}, {"tool_use_id", id}}});
}

struct Chats {
    QTemporaryDir dir;
    QString put(const QString &name, const QByteArray &text) const {
        const QString path = dir.filePath(name + QStringLiteral(".jsonl"));
        EXPECT_TRUE(ants_test::writeFile(path, text));
        return path;
    }
};

// What the chat waits for: empty when it does not.
QString waits(const Chats &chats, const QByteArray &text, bool prompting, const QString &permission = {}) {
    const auto wait = ClaudeWaitReader().read({chats.put("a", text), prompting, permission});
    return wait ? wait->what : QString();
}

}  // namespace

TEST(ClaudeWaiting, Inv1TheQuestionThatEndsAReply) {
    const struct { const char *reply, *question; } cases[] = {
        {"Done.", ""},
        {"All fixed.\n\nShall I push it?", "Shall I push it?"},
        {"It works. **Want me to push `main`?** I would.", "Want me to push main?"},
        {"Remove _the_ update_system.sh?", "Remove the update_system.sh?"},
        {"First? Second?", "Second?"},
        {"Which one?\n\n1. Red\n2. Blue\n   a dark one", "Which one?"},
        {"Pick a colour. Which one?\n- Red\n- Blue", "Which one?"},
        {"Still open:\n- the name\n- Should it be red?", "Should it be red?"},
        {"## Next\nIs it red?", "Is it red?"},
        {"## Is it red?\nYour call.", "Is it red?"},
        {"| Item | Question |\n|---|---|\n| Wall | Is it red? |", "Is it red?"},
        {"Two choices:\n\n- Red\n- Blue", ""},
        {"See https://a.b/c?d=e for more.", ""},
        {"Version 1.2 is out. Install v1.2.3 now?", "Install v1.2.3 now?"},
        {"Should I use a linter, e.g. ruff, or merge PR no. 5?", "Should I use a linter, e.g. ruff, or merge PR no. 5?"},
        {"Done. Push it now (or should I wait?)", "Push it now (or should I wait?)"},
        {"Merge [the PR](https://a.b/c)?", "Merge the PR?"},
        {"完成。推送吗？", "推送吗？"},
        {"Ship it?\n\nThis is a good point to stop. To resume:\n\n```\nresume?\n```", "Ship it?"},
        {"Why? Because.\n\nOne.\n\nTwo.\n\nThree.", ""},
        {"Run this:\n\n```\nwhat?\n```", ""},
    };
    for (const auto &c : cases)
        EXPECT_EQ(claudeClosingQuestion(QString::fromUtf8(c.reply)), QString::fromUtf8(c.question)) << c.reply;
}

TEST(ClaudeWaiting, Inv2AChatThatShowsAPromptWaits) {
    const Chats chats;
    const QByteArray ask = calls("1", "AskUserQuestion",
                                 {{"questions", QJsonArray{QJsonObject{{"question", "Which colour?"}},
                                                           QJsonObject{{"question", "How big?"}}}}});
    EXPECT_EQ(waits(chats, ask, true), QStringLiteral("Asks: Which colour? How big?"));
    EXPECT_EQ(waits(chats, calls("2", "ExitPlanMode"), true, "ExitPlanMode"),
              QStringLiteral("Asks you to approve its plan"));
    EXPECT_EQ(waits(chats, calls("3", "Bash"), true, "Bash(rm:*)"), QStringLiteral("Asks permission: Bash(rm:*)"));
    EXPECT_EQ(waits(chats, ask + answers("1"), true), QStringLiteral("Waits for your answer"));
}

TEST(ClaudeWaiting, Inv3AFinishedChatWaitsOnlyOnAQuestion) {
    const Chats chats;
    EXPECT_EQ(waits(chats, says("Shall I push?"), false), QStringLiteral("Asks: Shall I push?"));
    EXPECT_EQ(waits(chats, says("Shall I push?") + says("Pushed."), false), QString());
    EXPECT_EQ(waits(chats, says("Shall I push?") + event("user", "yes"), false), QString());
    EXPECT_EQ(waits(chats, says("Shall I push?")
                               + event("user", QJsonArray{QJsonObject{{"type", "text"}, {"text", "yes"}}}), false),
              QString());
    for (const char *none : {"<command-name>/mcp</command-name>", "<local-command-stdout>ok</local-command-stdout>",
                             "<bash-input>ls</bash-input>"})
        EXPECT_FALSE(waits(chats, says("Shall I push?") + event("user", QLatin1String(none)), false).isEmpty()) << none;
    for (const char *flag : {"isMeta", "isCompactSummary"}) {
        QByteArray aside = event("user", "aside");
        aside.replace("{\"message\"", QByteArray("{\"") + flag + "\":true,\"message\"");
        EXPECT_FALSE(waits(chats, says("Shall I push?") + aside, false).isEmpty()) << flag;
    }
}

TEST(ClaudeWaiting, Inv4ReadsTheEndThenOnFromThere) {
    const Chats chats;
    // Nothing that answers a question.
    const QByteArray padding = event("system", QString(2 * 1024 * 1024, QLatin1Char('x')));
    ClaudeWaitReader reader;
    QByteArray text = says("Too far back?") + padding;
    const auto what = [&] {
        const auto wait = reader.read({chats.put("a", text)});
        return wait ? wait->what : QString();
    };
    text += calls("1", "Bash");
    EXPECT_EQ(what(), QString());
    text += says("Near the end?", 60);
    EXPECT_EQ(what(), QStringLiteral("Asks: Near the end?"));
    EXPECT_EQ(reader.read({chats.put("a", text)})->sinceMs, 1'767'000'060'000);
    // Changing what was read shows whether it is read again.
    text.replace("Near the end?", "Near the END?");
    EXPECT_EQ(what(), QStringLiteral("Asks: Near the end?"));
    text += event("user", "yes");
    EXPECT_EQ(what(), QString());
}

TEST(ClaudeWaiting, Inv5ThePageListsTheTabsAndChoosesOne) {
    const Chats chats;
    auto first = std::make_unique<QObject>(), second = std::make_unique<QObject>(), done = std::make_unique<QObject>();
    const QList<ClaudeIdleTab> tabs{
        {second.get(), "Second", {chats.put("b", says("Newer?", 60))}},
        {done.get(), "Done", {chats.put("c", says("Finished."))}},
        {first.get(), "First", {chats.put("a", says("Older?", 0))}}};
    ClaudeWaitingPage page([&] { return tabs; });
    QList<QObject *> chosen;
    QObject::connect(&page, &ClaudeWaitingPage::chosen, [&](QObject *t) { chosen.append(t); });
    page.refresh();
    const auto cards = [&] {
        return page.findChild<QWidget *>(QStringLiteral("claudeCards"))->findChildren<QLabel *>();
    };
    QElapsedTimer t;
    t.start();
    while (cards().isEmpty() && t.elapsed() < 30000)
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    ASSERT_EQ(cards().size(), 2);
    EXPECT_EQ(page.findChild<QLabel *>("claudePanelHeading")->text(), QStringLiteral("Tabs waiting for you: 2"));
    EXPECT_TRUE(cards().at(0)->text().startsWith("First · "));
    EXPECT_EQ(cards().at(0)->text().section(QLatin1Char('\n'), 1), QStringLiteral("Asks: Older?"));
    EXPECT_TRUE(cards().at(1)->text().startsWith("Second · "));

    const auto click = [&](int i) {
        QMouseEvent up(QEvent::MouseButtonRelease, {1, 1}, {1, 1}, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
        QCoreApplication::sendEvent(cards().at(i), &up);
    };
    click(1);
    QKeyEvent enter(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
    QCoreApplication::sendEvent(cards().at(0), &enter);
    EXPECT_EQ(chosen, (QList<QObject *>{second.get(), first.get()}));
    second.reset();
    click(1);
    EXPECT_EQ(chosen.size(), 2);
    for (const QWidget *w : page.findChildren<QWidget *>())
        EXPECT_EQ(w->focusPolicy() & Qt::ClickFocus, 0) << "a click would take the keyboard from the shell";
}

TEST(ClaudeWaiting, Inv6TheWindowOffersEveryTerminal) {
    const std::string window = ants_test::slurpMainWindow();
    const std::string idle = ants_test::slurpFunctionBody(window, "MainWindow::idleClaudeTabs(");
    EXPECT_NE(idle.find("liveTerminals()"), std::string::npos);
    EXPECT_NE(idle.find("shown == claudestate::Display::AwaitingInput || t->claudeQuestionActive()"),
              std::string::npos);
    EXPECT_NE(idle.find("if (!prompting && claude.base != ClaudeState::Idle) continue;"), std::string::npos);
    const std::string make = ants_test::slurpFunctionBody(window, "void MainWindow::makeClaudePanel(");
    EXPECT_NE(make.find("return idleClaudeTabs();"), std::string::npos);
    EXPECT_NE(make.find("m_tabWidget->setCurrentWidget(page);"), std::string::npos);
    EXPECT_NE(make.find("t->setFocus();"), std::string::npos);
}
