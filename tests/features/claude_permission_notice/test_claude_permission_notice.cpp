// Contract: spec.md beside this file (ANTS-8109).

#include "../../_support/testfiles.h"
#include "../../_support/window_sandbox.h"

#include "claudeaddon.h"
#include "claudeintegration.h"
#include "config.h"
#include "desktopnotices.h"
#include "mainwindow.h"
#include "permissionask.h"
#include "permissionnotices.h"

#include <gtest/gtest.h>

#include <QCoreApplication>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QJsonObject>
#include <QProcess>
#include <QStandardPaths>
#include <QTimer>

#include <memory>
#include <optional>

namespace {

using ants_test::waitUntil;

// Gives a thing that must not happen the time to happen.
void letTimePass(int ms) {
    QEventLoop loop;
    QTimer::singleShot(ms, &loop, &QEventLoop::quit);
    loop.exec();
}

const QString kOne = QStringLiteral("11111111-1111-1111-1111-111111111111");
const QString kTwo = QStringLiteral("22222222-2222-2222-2222-222222222222");
constexpr pid_t kTab = 100;

QJsonObject event(const QString &command, const QString &token = kOne) {
    return {{"ants_permission", token}, {"session_id", "s"}, {"cwd", QDir::homePath() + "/app"},
            {"tool_name", "Bash"}, {"tool_input", QJsonObject{{"command", command}, {"description", "Builds"}}}};
}

PermissionAsk asked(const QString &command, const QString &token = kOne) {
    return PermissionAsk::read(event(command, token)).value();
}

// A desktop that notes what it is given. press() is the user.
class FakeDesktop : public DesktopNotices {
public:
    explicit FakeDesktop(QStringList &log) : DesktopNotices(nullptr, QDBusConnection(QStringLiteral("none"))), m_log(log) {}
    bool show(const QString &key, const QString &title, const QString &body, const QList<Button> &buttons,
              Chosen chosen, Failed failed) override {
        if (!hasButtons) return false;
        QStringList ids;
        for (const Button &button : buttons) ids << button.id;
        m_log << "show " + key.left(1) + ' ' + title + ' ' + ids.join(',') + ' ' + body.section('\n', 1, 1);
        press = std::move(chosen);
        fail = std::move(failed);
        return true;
    }
    void close(const QString &key) override { m_log << "close " + key.left(1); }

    bool hasButtons = true;
    Chosen press;
    Failed fail;

private:
    QStringList &m_log;
};

struct Desk {
    QStringList log;
    FakeDesktop *desktop = new FakeDesktop(log);
    bool arrives = true;
    PermissionNotices notices{std::unique_ptr<DesktopNotices>(desktop), [this](const QString &token, const QString &word) {
        log << "answer " + token.left(1) + ' ' + word;
        return arrives;
    }, nullptr, 50};
    Desk() {
        QObject::connect(&notices, &PermissionNotices::allAnswered, [this](pid_t shell) { log << QString("done %1").arg(shell); });
        QObject::connect(&notices, &PermissionNotices::tabWanted, [this](pid_t shell) { log << QString("tab %1").arg(shell); });
        QObject::connect(&notices, &PermissionNotices::nextWaits, [this](pid_t shell) { log << QString("next %1").arg(shell); });
        QObject::connect(&notices, &PermissionNotices::notShown, [this](const QString &title) { log << "not shown " + title; });
    }
    QStringList take() { return std::exchange(log, {}); }
};

std::string text(const QStringList &lines) { return lines.join('\n').toStdString(); }

}  // namespace

// INV-2
TEST(ClaudePermissionNotice, AllowOnlyWhereAllIsShown) {
    const PermissionAsk plain = asked("make -j4 && ls ~/x");
    EXPECT_TRUE(plain.mayAllow);
    EXPECT_EQ(plain.text, "Claude asks to run this in ~/app:\nmake -j4 && ls ~/x");
    EXPECT_TRUE(asked(QString(160, 'x')).mayAllow);

    const QString hidden = QStringLiteral("a ") + QChar(0x202E) + QStringLiteral("b");
    const QString blank = QStringLiteral("a ") + QChar(0x3164) + QStringLiteral("b");      // a letter that shows nothing
    const QString hebrew = QStringLiteral("rm ") + QChar(0x05D0) + QStringLiteral(" b");   // turns the words around it
    const QString split = QStringLiteral("gh") + "p_0123456789" + QChar(0x200B) + "abcdefghij0123456789abcdef";
    const QString token = QStringLiteral("gh") + "p_" + QString("0123456789abcdefghij").repeated(2).left(36);
    for (const QString &command : {QString(161, 'x'), QString("ls\nrm x"), QString("ls\trm"), hidden,
                                   blank, hebrew, QString("a  b"), QString("echo {{ants-secret:KEY}}"), "echo " + split,
                                   "curl -H 'Authorization: " + token + "'"}) {
        const PermissionAsk ask = asked(command);
        EXPECT_FALSE(ask.mayAllow) << command.toStdString();
        EXPECT_TRUE(ask.text.endsWith("open the tab.")) << ask.text.toStdString();
        EXPECT_FALSE(ask.text.contains(token) || ask.text.contains(QChar(0x202E)) || ask.text.contains("p_0123"))
            << ask.text.toStdString();
        EXPECT_LE(ask.text.size(), 280) << ask.text.toStdString();
    }

    QJsonObject outside = event("ls");
    outside["tool_input"] = QJsonObject{{"command", "ls"}, {"dangerouslyDisableSandbox", true}};
    EXPECT_FALSE(PermissionAsk::read(outside)->mayAllow);
    QJsonObject nowhere = event("ls");
    nowhere.remove("cwd");
    EXPECT_FALSE(PermissionAsk::read(nowhere)->mayAllow);
    QJsonObject edit = event("ls");
    edit["tool_name"] = "Edit";
    edit["tool_input"] = QJsonObject{{"file_path", QDir::homePath() + "/a.txt"}, {"command", "ls"}};
    EXPECT_FALSE(PermissionAsk::read(edit)->mayAllow);
    EXPECT_TRUE(PermissionAsk::read(edit)->text.startsWith("Claude asks to use Edit: ~/a.txt\n"))
        << PermissionAsk::read(edit)->text.toStdString();
    QJsonObject cut = event("ls");
    cut.remove("tool_input");   // too long for the add-on to send
    EXPECT_FALSE(PermissionAsk::read(cut)->mayAllow);

    QJsonObject folder = event("ls");
    folder["cwd"] = QStringLiteral("/a/b  c");
    EXPECT_FALSE(PermissionAsk::read(folder)->mayAllow) << "the folder is not shown as it is";
    QJsonObject unseen = event("ls");
    unseen["tool_input"] = QJsonObject{{"command", "ls"}, {"run_in_background", true}};
    EXPECT_EQ(PermissionAsk::read(unseen)->text, "Claude asks to run this in the background, in ~/app:\nls");
    QJsonObject longPath = edit;
    longPath["tool_name"] = "mcp__files__write";
    longPath["tool_input"] = QJsonObject{{"file_path", "/" + QString(300, 'd') + "/name.txt"}};
    const QString write = PermissionAsk::read(longPath)->text;
    EXPECT_TRUE(write.startsWith("Claude asks to use write of files: /ddd") && write.contains("d/name.txt\n"))
        << write.toStdString();

    EXPECT_FALSE(PermissionAsk::read(event("ls", kOne + "\nanswer x allow")));
    EXPECT_FALSE(PermissionAsk::read({{"hook_event_name", "Stop"}}));
}

// INV-1, INV-5
TEST(ClaudePermissionNotice, AButtonAnswersItsOwnQuestion) {
    for (const QString &button : {QString("allow"), QString("deny")}) {
        Desk d;
        EXPECT_FALSE(d.notices.tell(kTab, "T"));
        d.notices.add(kTab, asked("make"));
        EXPECT_FALSE(d.notices.tell(kTab + 1, "T")) << "another tab's question was shown";
        ASSERT_TRUE(d.notices.tell(kTab, "T"));
        EXPECT_EQ(d.take(), QStringList{"show 1 T allow,deny,tab make"});
        const auto press = d.desktop->press;
        press(button);
        EXPECT_EQ(d.take(), (QStringList{"answer 1 " + button, "done 100"}));
        press("allow");
        EXPECT_TRUE(d.log.isEmpty()) << "answered twice: " << text(d.log);
    }

    Desk d;   // no Allow was offered, whatever the desktop says was pressed
    d.notices.add(kTab, asked("ls\nrm x"));
    ASSERT_TRUE(d.notices.tell(kTab, "T"));
    EXPECT_EQ(d.take(), QStringList{"show 1 T deny,tab ls rm x"});
    const auto press = d.desktop->press;
    press("allow");
    EXPECT_TRUE(d.log.isEmpty()) << text(d.log);
    press("tab");
    EXPECT_EQ(d.take(), QStringList{"tab 100"}) << "Open Tab must leave the question open";
}

// INV-5
TEST(ClaudePermissionNotice, TheNextQuestionFollows) {
    Desk d;
    d.notices.add(kTab, asked("make"));
    d.notices.add(kTab, asked("ls", kTwo));
    ASSERT_TRUE(d.notices.tell(kTab, "T"));
    d.take();
    auto press = d.desktop->press;
    press("allow");
    EXPECT_EQ(d.take(), QStringList{"answer 1 allow"}) << "a double click could allow what follows";
    ASSERT_TRUE(waitUntil([&] { return !d.log.isEmpty(); }));
    EXPECT_EQ(d.take(), QStringList{"next 100"});

    // What waits after a refusal can be the question on the screen now, so it is
    // left to the tab's own state.
    ASSERT_TRUE(d.notices.tell(kTab, "T"));
    d.notices.add(kTab, asked("make"));
    d.take();
    press = d.desktop->press;
    press("deny");
    EXPECT_EQ(d.take(), QStringList{"answer 2 deny"});
    d.notices.endWait(kTab);
    EXPECT_EQ(d.take(), (QStringList{"answer 1 none", "close 1"}));
}

// INV-1
TEST(ClaudePermissionNotice, AQuestionAnsweredOnTheScreenGoes) {
    Desk d;
    d.notices.add(kTab, asked("make"));
    d.notices.add(kTab, asked("ls", kTwo));
    ASSERT_TRUE(d.notices.tell(kTab, "T"));
    d.take();
    const auto press = d.desktop->press;
    d.notices.withdraw(kOne);
    EXPECT_EQ(d.take(), (QStringList{"answer 1 none", "close 1"}));
    press("deny");
    d.notices.withdraw(kOne);
    EXPECT_TRUE(d.log.isEmpty()) << text(d.log);
    ASSERT_TRUE(d.notices.tell(kTab, "T"));
    EXPECT_EQ(d.take(), QStringList{"show 2 T allow,deny,tab ls"});
}

// INV-3, INV-6
TEST(ClaudePermissionNotice, AFailureIsNotTakenForAnAnswer) {
    Desk d;
    d.notices.add(kTab, asked("make"));
    ASSERT_TRUE(d.notices.tell(kTab, "T"));
    d.take();
    d.desktop->fail();
    EXPECT_EQ(d.take(), QStringList{"not shown T"});
    d.arrives = false;
    const auto press = d.desktop->press;
    press("allow");
    EXPECT_EQ(d.take(), (QStringList{"answer 1 allow", "tab 100"})) << "the question must stay open";
    d.arrives = true;
    ASSERT_TRUE(d.notices.tell(kTab, "T"));
}

// INV-3
TEST(ClaudePermissionNotice, AWaitThatEndsWithdrawsItsNotice) {
    Desk d;
    d.notices.add(kTab, asked("make"));
    ASSERT_TRUE(d.notices.tell(kTab, "T"));
    d.take();
    const auto press = d.desktop->press;
    d.notices.endWait(kTab);
    EXPECT_EQ(d.take(), (QStringList{"answer 1 none", "close 1"}));
    press("allow");
    d.notices.endWait(kTab);
    EXPECT_TRUE(d.log.isEmpty()) << text(d.log);
}

// INV-3
TEST(ClaudePermissionNotice, TheWindowEndsAQuestionNobodyWaitsOn) {
    ants_test::WindowSandbox box;
    ASSERT_TRUE(box.init());
    {
        Config config;
        config.setConfirmCloseWithProcesses(false);
        config.setWelcomeShown(true);
        config.setLastSeenVersion("9999");
    }
    MainWindow window;
    auto *claude = window.findChild<ClaudeIntegration *>();
    ASSERT_NE(claude, nullptr);
    claude->processHookEventForTest(event("make"));
    QFile requests(ClaudeAddon::requestsPath());
    ASSERT_TRUE(requests.open(QIODevice::ReadOnly)) << requests.fileName().toStdString();
    EXPECT_EQ(requests.readAll(), "answer " + kOne.toLatin1() + " none\n");
}

// INV-6
TEST(ClaudePermissionNotice, WithoutButtonsNothingIsShown) {
    Desk d;
    d.desktop->hasButtons = false;
    d.notices.add(kTab, asked("make"));
    EXPECT_FALSE(d.notices.tell(kTab, "T"));

    DesktopNotices noDesktop(nullptr, QDBusConnection(QStringLiteral("none")));
    EXPECT_FALSE(noDesktop.show("k", "T", "b", {{"allow", "Allow"}}, {}, {}));
}

namespace {

// The desktop's notification service, on a bus of the test's own.
class FakeService : public QObject {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.freedesktop.Notifications")
public:
    QList<QVariantList> shown;
    QList<uint> closed;
    QStringList capabilities{"actions", "body", "body-markup"};

public slots:
    QStringList GetCapabilities() { return capabilities; }
    uint Notify(const QString &app, uint, const QString &, const QString &title, const QString &body,
                const QStringList &actions, const QVariantMap &, int) {
        shown.append({app, title, body, actions});
        return uint(shown.size());
    }
    void CloseNotification(uint id) { closed << id; }

signals:
    void ActionInvoked(uint id, const QString &button);
    void NotificationClosed(uint id, uint reason);
};

}  // namespace

// INV-6
TEST(ClaudePermissionNotice, TheDesktopShowsTheButtons) {
    const QString daemon = QStandardPaths::findExecutable("dbus-daemon");
    if (daemon.isEmpty()) GTEST_SKIP() << "no dbus-daemon here";
    QProcess bus;
    bus.start(daemon, {"--session", "--nofork", "--print-address"});
    ASSERT_TRUE(bus.waitForStarted());
    QByteArray address;
    ASSERT_TRUE(waitUntil([&] { address += bus.readAllStandardOutput(); return address.endsWith('\n'); }))
        << bus.readAllStandardError().toStdString();

    FakeService service;
    QDBusConnection there = QDBusConnection::connectToBus(QString::fromLatin1(address.trimmed()), "there");
    ASSERT_TRUE(there.registerObject("/org/freedesktop/Notifications", &service,
                                     QDBusConnection::ExportAllSlots | QDBusConnection::ExportAllSignals));
    ASSERT_TRUE(there.registerService("org.freedesktop.Notifications"));
    {
        DesktopNotices notices(nullptr, QDBusConnection::connectToBus(QString::fromLatin1(address.trimmed()), "here"));
        QStringList pressed;
        const auto show = [&](const QString &key) {
            return notices.show(key, "Tab", "a <b> & c", {{"allow", "Allow"}, {"tab", "Open Tab"}},
                                [&pressed, key](const QString &button) { pressed << key + ' ' + button; }, {});
        };
        ASSERT_TRUE(waitUntil([&] { return show("one"); })) << "the desktop's capabilities never came";
        ASSERT_TRUE(waitUntil([&] { return service.shown.size() == 1; }));
        EXPECT_EQ(service.shown[0], (QVariantList{"Ants Terminal", "Tab", "a &lt;b&gt; &amp; c",
                                                  QStringList{"one allow", "Allow", "one tab", "Open Tab"}}));
        ASSERT_TRUE(show("two"));
        ASSERT_TRUE(waitUntil([&] { return service.shown.size() == 2; }));
        emit service.ActionInvoked(1, "allow");      // another program's notice, whatever its number
        emit service.ActionInvoked(1, "nine allow");
        emit service.NotificationClosed(2, 1);       // it ran out of time, and is in the desktop's list
        emit service.ActionInvoked(2, "two allow");
        ASSERT_TRUE(waitUntil([&] { return !pressed.isEmpty(); }));
        EXPECT_EQ(pressed, QStringList{"two allow"});

        notices.close("one");
        ASSERT_TRUE(waitUntil([&] { return !service.closed.isEmpty(); }));
        EXPECT_EQ(service.closed, QList<uint>{1});

        ASSERT_TRUE(show("three"));
        notices.close("three");   // before the desktop has answered
        ASSERT_TRUE(waitUntil([&] { return service.closed.size() == 2; })) << "a withdrawn notice stayed";
        EXPECT_EQ(service.closed.last(), 3u);

        // A desktop that starts again knows none of the notices.
        ASSERT_TRUE(show("four"));
        ASSERT_TRUE(waitUntil([&] { return service.shown.size() == 4; }));
        ASSERT_TRUE(there.unregisterService("org.freedesktop.Notifications"));
        ASSERT_TRUE(waitUntil([&] { return !show("five"); })) << "the old desktop's abilities were kept";
        service.capabilities = {"actions"};   // it would show buttons without the command
        ASSERT_TRUE(there.registerService("org.freedesktop.Notifications"));
        letTimePass(300);
        EXPECT_FALSE(show("five"));
        pressed.clear();
        emit service.ActionInvoked(4, "four allow");
        letTimePass(300);
        EXPECT_EQ(pressed, QStringList());
    }
    QDBusConnection::disconnectFromBus("here");
    QDBusConnection::disconnectFromBus("there");
    bus.kill();
    bus.waitForFinished();
}

#include "test_claude_permission_notice.moc"
