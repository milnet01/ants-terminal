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
#include <QPushButton>
#include <QTemporaryDir>

#include <algorithm>
#include <cctype>
#include <functional>
#include <memory>
#include <utility>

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
        EXPECT_EQ(claudeClosingQuestion(QString::fromUtf8(c.reply)).text, QString::fromUtf8(c.question)) << c.reply;
}

TEST(ClaudeWaiting, Inv7TheAnswersOffered) {
    const struct { const char *reply, *answers; } cases[] = {
        {"Shall I push it?", "Yes|No"},
        {"Your call: do you like it?", "Yes|No"},
        {"Shall I push it? I recommend yes.", "As you recommend|Yes|No"},
        {"Shall I push it?\n\nI'd recommend waiting.", "As you recommend|Yes|No"},
        {"Shall I push it, or wait?", ""},
        {"What next?", ""},
        {"1. Shall I push it?\n2. Shall I tag it?", ""},
        {"1. Shall I push it?\n2. Shall I tag it? I recommend yes to both.", "As you recommend"},
        {"Which one?\n\n1. Red\n2. **Blue**\n   a dark one", "Red|Blue a dark one"},
        {"Which one?\n- Red\n- Blue\nTake your time.", "Red|Blue"},
        {"Did:\n- Red\n- Blue\n\nWhich next?", ""},
        {"Which one?\n\nStill open:\n- Red\n- Blue", ""},
        {"Which one?\n- Red", ""},
        {"Which one?\n- 1\n- 2\n- 3\n- 4\n- 5\n- 6\n- 7", ""},
        {"Which one?\n- /clear\n- wait", ""},
        {"Which one?\n- !ls\n- wait", ""},
        {"Which one?\n- #note\n- wait", ""},
        {"Which one?\n- exit\n- wait", ""},
        {"1. Shall I push it?\n\n2. Shall I tag it?", ""},
        {"Which logo: A, B, C or D?", "A|B|C|D"},
        {"Shall I take A or B?", "A|B"},
        {"Shall I push it?\n- the code\n- the tests", "Yes|No"},
    };
    for (const auto &c : cases)
        EXPECT_EQ(claudeClosingQuestion(QString::fromUtf8(c.reply)).answers.join(QLatin1Char('|')),
                  QString::fromUtf8(c.answers)) << c.reply;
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
        QMouseEvent down(QEvent::MouseButtonPress, {1, 1}, {1, 1}, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(cards().at(i), &down);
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

// A page over chats a test can change, and what its buttons sent.
struct Buttons {
    Chats chats;
    QObject first, second;
    QByteArray firstChat, secondChat;
    bool prompting = false;
    QList<std::pair<QObject *, QString>> sent;
    int chosen = 0, lapsed = 0;
    ClaudeWaitingPage page{[this] {
        QList<ClaudeIdleTab> tabs;
        if (!firstChat.isEmpty()) tabs.append({&first, "First", {chats.put("a", firstChat), prompting}});
        if (!secondChat.isEmpty()) tabs.append({&second, "Second", {chats.put("b", secondChat)}});
        return tabs;
    }};

    Buttons() {
        QObject::connect(&page, &ClaudeWaitingPage::answered, [this](QObject *t, const QString &answer) {
            sent.append({t, answer});
        });
        QObject::connect(&page, &ClaudeWaitingPage::chosen, [this] { ++chosen; });
        QObject::connect(&page, &ClaudeWaitingPage::lapsed, [this] { ++lapsed; });
    }
    QList<QPushButton *> all() const {
        QList<QPushButton *> shown = page.findChildren<QPushButton *>();
        shown.removeIf([](const QPushButton *b) { return b->parentWidget()->isHidden(); });
        return shown;
    }
    static bool wait(const std::function<bool()> &done) {
        QElapsedTimer t;
        t.start();
        while (!done()) {
            if (t.elapsed() > 30000) return false;
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        }
        return true;
    }
    bool shows(qsizetype count) {
        page.refresh();
        return wait([&] { return all().size() == count; });
    }
};

TEST(ClaudeWaiting, Inv8AButtonAnswersItsOwnQuestionOnce) {
    Buttons b;
    b.firstChat = says("Which one?\n- Salt & vinegar\n- " + QString(60, QLatin1Char('y')));
    ASSERT_TRUE(b.shows(2));
    EXPECT_EQ(b.all().at(0)->text(), QStringLiteral("Salt && vinegar"));
    EXPECT_EQ(b.all().at(1)->text().size(), 41);
    EXPECT_TRUE(b.all().at(1)->toolTip().contains(QString(60, QLatin1Char('y'))));
    EXPECT_EQ(b.all().at(0)->focusPolicy() & Qt::ClickFocus, 0);

    // Enter on a button is the button's, and a release that began on one is no click on the card.
    QWidget *const card = b.all().at(0)->parentWidget()->parentWidget();
    ASSERT_EQ(card->objectName(), QStringLiteral("claudeCard"));
    QMouseEvent up(QEvent::MouseButtonRelease, {1, 1}, {1, 1}, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QCoreApplication::sendEvent(card, &up);
    QKeyEvent enter(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
    QCoreApplication::sendEvent(b.all().at(0), &enter);
    b.all().at(0)->click();
    ASSERT_TRUE(Buttons::wait([&] { return !b.sent.isEmpty(); }));
    EXPECT_FALSE(b.all().isEmpty()) << "the window may not have sent it";
    b.page.noteSent(&b.first);
    EXPECT_TRUE(b.all().isEmpty()) << "a second click would answer twice";
    b.secondChat = says("Shall I tag it?");
    ASSERT_TRUE(b.shows(2)) << "the first tab's answered question must stay without buttons";
    EXPECT_EQ(b.sent, (QList<std::pair<QObject *, QString>>{{&b.first, "Salt & vinegar"}}));
    EXPECT_EQ(b.chosen, 0);

    // Asked again word for word, with no look at the page in between.
    const int later = static_cast<int>(QDateTime::currentSecsSinceEpoch() - 1'767'000'000) + 60;
    b.firstChat += event("user", "Salt & vinegar", later) + says("Which one?\n- Salt & vinegar\n- plain", later);
    EXPECT_TRUE(b.shows(4));
}

TEST(ClaudeWaiting, Inv8AClickOnAnOutdatedCardSendsNothing) {
    Buttons b;
    b.firstChat = says("Shall I push it?");
    ASSERT_TRUE(b.shows(2));
    b.firstChat += event("user", "no") + says("Shall I delete it?");
    b.all().at(0)->click();
    ASSERT_TRUE(Buttons::wait([&] { return b.lapsed == 1; }));
    b.prompting = true;
    b.all().at(0)->click();
    ASSERT_TRUE(Buttons::wait([&] { return b.lapsed == 2; }));
    EXPECT_TRUE(b.sent.isEmpty());
    EXPECT_TRUE(b.all().isEmpty()) << "a prompt takes keys, not text";
}

TEST(ClaudeWaiting, Inv8AButtonStaysWithItsTab) {
    Buttons b;
    b.firstChat = says("Shall I push it?");
    b.secondChat = says("Shall I tag it?", 60);
    ASSERT_TRUE(b.shows(4));
    const QPointer<QPushButton> onFirst = b.all().at(0);
    b.page.refresh();
    Buttons::wait([n = 0]() mutable { return ++n > 20; });
    ASSERT_EQ(b.all().at(0), onFirst) << "a button must not be replaced while it is pressed";
    b.firstChat.clear();
    ASSERT_TRUE(b.shows(2));
    EXPECT_NE(b.all().at(0), onFirst) << "a press begun on the first tab would answer the second";
}

TEST(ClaudeWaiting, Inv9TheWindowSendsOnlyToAnIdleClaudeWithNoDraft) {
    const std::string window = ants_test::slurpMainWindow();
    std::string body = ants_test::slurpFunctionBody(window, "void MainWindow::answerClaude(");
    body.erase(std::remove_if(body.begin(), body.end(), [](unsigned char c) { return std::isspace(c); }), body.end());
    const auto idle = body.find("if(!ClaudeIntegration::recordedSession(claude,ConfigPaths::claudeSessionsDir()).idle)"
                                "{emitpage->lapsed();return;}");
    const auto draft = body.find("if(t->mayHoldDraft()){goToTerminal(t);showStatusMessage(");
    const auto stop = body.find("return;}", draft);
    const auto send = body.find("t->pasteToTerminal(answer.toUtf8(),/*submitAfter=*/true,[page=");
    ASSERT_NE(send, std::string::npos);
    EXPECT_LT(idle, draft);
    EXPECT_LT(draft, stop);
    EXPECT_LT(stop, send);
    EXPECT_NE(body.find("page->noteSent(terminal);", send), std::string::npos);
    EXPECT_NE(window.find("The answer was not sent: Claude is no longer waiting for it"), std::string::npos);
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
    EXPECT_NE(make.find("&ClaudeWaitingPage::chosen, this, &MainWindow::goToTerminal"), std::string::npos);
    EXPECT_NE(make.find("answerClaude(waiting, terminal, answer);"), std::string::npos);
    const std::string go = ants_test::slurpFunctionBody(window, "void MainWindow::goToTerminal(");
    EXPECT_NE(go.find("m_tabWidget->setCurrentWidget(page);"), std::string::npos);
    EXPECT_NE(go.find("t->setFocus();"), std::string::npos);
}
