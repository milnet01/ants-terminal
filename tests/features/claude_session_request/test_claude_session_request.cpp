// ANTS-7912 — the session socket and the Settings switch of Ants' copy of
// Intelligent UI. See docs/specs/ANTS-7912-claude-reply-pages-plugin.md
// and this folder's spec.md.
//
// Bare ClaudeSessionRequests instances listen in a throwaway runtime folder
// (with a ' in its name) and real clients drive them; a fake window counts
// the tabs and keeps the typed lines. INV-6 runs the built binary; INV-9 puts
// a fake claude first on PATH.

#include <gtest/gtest.h>

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalSocket>
#include <QProcess>
#include <QSignalSpy>
#include <QTemporaryDir>

#include <functional>
#include <memory>
#include <utility>

#include <sys/stat.h>

#include "../../_support/xdg_guard.h"
#include "claudesessionrequest.h"
#include "config.h"
#include "ptyhandler.h"

#ifndef ANTS_TERMINAL_BIN
#  error "ANTS_TERMINAL_BIN compile definition required"
#endif

namespace {

bool waitUntil(const std::function<bool()> &done, int timeoutMs) {
    QElapsedTimer clock;
    clock.start();
    while (!done() && clock.elapsed() < timeoutMs)
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
    return done();
}

// The window's side: tabs opened, lines typed, cwds asked for.
struct FakeWindow {
    int tabs = 0;
    bool shellStarts = true;
    QString shell = QStringLiteral("/bin/bash");
    QStringList lines, cwds;
    pid_t nextPid = 50000;

    ClaudeSessionRequests::Window window() {
        return {[this](const QString &cwd, const QString &line, bool *started, pid_t *pid) {
                    cwds << cwd;
                    lines << line;
                    *started = shellStarts;
                    *pid = ++nextPid;
                    return tabs++;
                },
                [] { return true; },
                [this] { return shell; }};
    }
};

// A throwaway runtime folder, with a ' in its name (INV-4), as
// XDG_RUNTIME_DIR; a config folder; a clock the test moves.
class Sandbox {
public:
    Sandbox() {
        runtime = base.path() + QStringLiteral("/r'x");
        QDir().mkdir(runtime);
        QFile::setPermissions(runtime, QFileDevice::ReadOwner | QFileDevice::WriteOwner |
                                           QFileDevice::ExeOwner);
        guard.setEnv("XDG_RUNTIME_DIR", QFile::encodeName(runtime));
        guard.setEnv("XDG_CONFIG_HOME", QFile::encodeName(base.path() + "/config"));
        ClaudeSessionRequests::setClockForTest([this] { return nowMs; });
        ClaudeSessionRequests::deleteAllPending();
    }
    ~Sandbox() {
        ClaudeSessionRequests::deleteAllPending();
        ClaudeSessionRequests::setClockForTest({});
    }
    QString sock() const { return ClaudeSessionRequests::socketPath(); }

    QTemporaryDir base;
    QString runtime;
    ants_test::XdgGuard guard;
    qint64 nowMs = 1000000;
};

// One request line over the socket; the reply, or {} when none came.
QJsonObject send(const QString &sock, const QByteArray &line) {
    QLocalSocket client;
    client.connectToServer(sock);
    if (!client.waitForConnected(2000)) return {};
    client.write(line + '\n');
    client.flush();
    QByteArray reply;
    waitUntil([&] {
        reply += client.readAll();
        return reply.contains('\n');
    }, 5000);
    return QJsonDocument::fromJson(reply.left(reply.indexOf('\n'))).object();
}

QByteArray request(const QJsonValue &cwd, const QJsonValue &message,
                   const QString &cmd = QStringLiteral("claude-session")) {
    return QJsonDocument(QJsonObject{{"cmd", cmd}, {"cwd", cwd}, {"message", message}})
        .toJson(QJsonDocument::Compact);
}

bool isSocket(const QString &path) {
    struct stat st{};
    return ::lstat(QFile::encodeName(path).constData(), &st) == 0 && S_ISSOCK(st.st_mode);
}

QString codeOf(const QJsonObject &reply) {
    return reply.value(QStringLiteral("code")).toString();
}

// The message file a typed line names.
QString pathOfLine(const QString &line) {
    QString quoted = line.mid(QStringLiteral("claude -- \"$(cat -- '").size());
    quoted.chop(4);
    return quoted.replace(QStringLiteral("'\\''"), QStringLiteral("'"));
}

}  // namespace

// INV-1 — the socket exists only while the key is on, in a running process;
// it stays while any window holds it.
TEST(ClaudeSessionRequest, Inv1SocketFollowsTheKey) {
    Sandbox box;
    Config config;
    FakeWindow fa, fb;
    ClaudeSessionRequests a(fa.window(), nullptr), b(fb.window(), nullptr);
    const auto sync = [&] {
        a.setListening(config.claudeReplyPagesEnabled());
        b.setListening(config.claudeReplyPagesEnabled());
    };
    sync();
    EXPECT_FALSE(QFileInfo::exists(box.sock())) << "off by default";

    config.setClaudeReplyPagesEnabled(true);
    sync();
    ASSERT_TRUE(isSocket(box.sock()));
    EXPECT_EQ(codeOf(send(box.sock(), "{}")), QStringLiteral("unknown_cmd"));

    // One window lets go: the other still serves.
    a.setListening(false);
    ASSERT_TRUE(isSocket(box.sock()));
    EXPECT_EQ(codeOf(send(box.sock(), "{}")), QStringLiteral("unknown_cmd"));

    config.setClaudeReplyPagesEnabled(false);
    sync();
    EXPECT_FALSE(QFileInfo::exists(box.sock())) << "the last window let go";
    QLocalSocket probe;
    probe.connectToServer(box.sock());
    EXPECT_FALSE(probe.waitForConnected(300));

    config.setClaudeReplyPagesEnabled(true);
    sync();
    EXPECT_TRUE(isSocket(box.sock())) << "on again, no relaunch";
    config.setClaudeReplyPagesEnabled(false);
    sync();
    EXPECT_FALSE(QFileInfo::exists(box.sock()));
}

// INV-2 — each check's code, no tab; the first failing check wins.
TEST(ClaudeSessionRequest, Inv2EachCheckRefusesWithItsCodeAndOpensNoTab) {
    Sandbox box;
    FakeWindow fw;
    ClaudeSessionRequests rq(fw.window(), nullptr);
    ASSERT_TRUE(rq.setListening(true));
    const QString dir = box.base.path();
    const QString big(int(ClaudeSessionRequests::kMaxMessageBytes) + 1, QLatin1Char('a'));

    struct Case { const char *name; QByteArray line; const char *code; };
    const QList<Case> cases{
        {"not JSON", "{not json", "bad_json"},
        {"a JSON array", "[1]", "bad_json"},
        {"relative cwd", request("rel/dir", "hi"), "bad_cwd"},
        {"missing cwd", request(dir + "/none", "hi"), "bad_cwd"},
        {"cwd a file", request(QString::fromUtf8(ANTS_TERMINAL_BIN), "hi"), "bad_cwd"},
        {"cwd not a string", request(5, "hi"), "bad_cwd"},
        {"empty message", request(dir, ""), "empty_message"},
        {"message not a string", request(dir, 7), "empty_message"},
        {"too large", request(dir, big), "message_too_large"},
        {"bad_cwd beats too large", request("rel", big), "bad_cwd"},
    };
    for (const Case &c : cases)
        EXPECT_EQ(codeOf(send(box.sock(), c.line)), QString::fromLatin1(c.code)) << c.name;

    // A multi-byte message counts UTF-8 bytes: 51,201 two-byte letters.
    EXPECT_EQ(codeOf(send(box.sock(), request(dir, QString(51201, QChar(0x00e9))))),
              QStringLiteral("message_too_large"));

    fw.shell = QStringLiteral("/usr/bin/tcsh");
    EXPECT_EQ(codeOf(send(box.sock(), request(dir, "hi"))), QStringLiteral("unsupported_shell"));
    EXPECT_EQ(codeOf(send(box.sock(), request(dir, big))), QStringLiteral("message_too_large"))
        << "the size check comes before the shell check";
    EXPECT_EQ(fw.tabs, 0);
    EXPECT_EQ(ClaudeSessionRequests::pendingCount(), 0);

    // The cap itself is accepted, with every listed shell.
    for (const char *shell : {"bash", "zsh", "sh", "dash", "ksh", "mksh", "fish"}) {
        fw.shell = QStringLiteral("/usr/bin/") + QLatin1String(shell);
        box.nowMs += 1001;
        const QString at(int(ClaudeSessionRequests::kMaxMessageBytes), QLatin1Char('b'));
        EXPECT_TRUE(send(box.sock(), request(dir, at)).value("ok").toBool()) << shell;
        ClaudeSessionRequests::deleteAllPending();
    }
    EXPECT_EQ(fw.tabs, 7);

    // busy: under 1,000 ms after an accepted request...
    fw.tabs = 0;
    box.nowMs += 1001;
    EXPECT_TRUE(send(box.sock(), request(dir, "one")).value("ok").toBool());
    box.nowMs += 999;
    EXPECT_EQ(codeOf(send(box.sock(), request(dir, "two"))), QStringLiteral("busy"));
    EXPECT_EQ(codeOf(send(box.sock(), request("rel", "two"))), QStringLiteral("bad_cwd"))
        << "busy is the last check";
    // ...or with 8 message files pending.
    for (int i = 1; i < ClaudeSessionRequests::kMaxPending; ++i) {
        box.nowMs += 1001;
        EXPECT_TRUE(send(box.sock(), request(dir, "more")).value("ok").toBool()) << i;
    }
    EXPECT_EQ(ClaudeSessionRequests::pendingCount(), ClaudeSessionRequests::kMaxPending);
    box.nowMs += 1001;
    EXPECT_EQ(codeOf(send(box.sock(), request(dir, "ninth"))), QStringLiteral("busy"));
    EXPECT_EQ(fw.tabs, ClaudeSessionRequests::kMaxPending);

    // A tab whose shell did not start: shell_failed, and its file is gone.
    ClaudeSessionRequests::deleteAllPending();
    fw.shellStarts = false;
    box.nowMs += 1001;
    const QJsonObject failed = send(box.sock(), request(dir, "x"));
    EXPECT_EQ(codeOf(failed), QStringLiteral("shell_failed"));
    EXPECT_TRUE(failed.contains(QStringLiteral("tab")));
    EXPECT_EQ(ClaudeSessionRequests::pendingCount(), 0);
    EXPECT_FALSE(QFileInfo::exists(pathOfLine(fw.lines.last())));
}

// fish reads \\ and \' inside single quotes: a backslash in the message
// file's folder refuses fish, and only fish.
TEST(ClaudeSessionRequest, FishRefusedWhenTheFolderHoldsABackslash) {
    Sandbox box;
    const QString slashed = box.base.path() + QStringLiteral("/r\\x");
    QDir().mkdir(slashed);
    QFile::setPermissions(slashed, QFileDevice::ReadOwner | QFileDevice::WriteOwner |
                                       QFileDevice::ExeOwner);
    box.guard.setEnv("XDG_RUNTIME_DIR", QFile::encodeName(slashed));
    const QJsonObject req{{"cwd", box.base.path()}, {"message", "hi"}};
    EXPECT_EQ(ClaudeSessionRequests::refusalCode(req, "/usr/bin/fish"),
              QStringLiteral("unsupported_shell"));
    EXPECT_EQ(ClaudeSessionRequests::refusalCode(req, "/bin/bash"), QString());
    box.guard.setEnv("XDG_RUNTIME_DIR", QFile::encodeName(box.runtime));
    EXPECT_EQ(ClaudeSessionRequests::refusalCode(req, "/usr/bin/fish"), QString())
        << "a ' alone is fine in fish";
}

// ANTS-7969 — tests sharing a process start a clock each: a request accepted
// under the one before must not leave the next busy.
TEST(ClaudeSessionRequest, NewClockForgetsTheLastAccept) {
    for (int run = 0; run < 2; ++run) {
        Sandbox box;
        FakeWindow fw;
        ClaudeSessionRequests rq(fw.window(), nullptr);
        ASSERT_TRUE(rq.setListening(true));
        const QJsonObject reply = send(box.sock(), request(box.base.path(), "hi"));
        EXPECT_TRUE(reply.value("ok").toBool()) << run << ": " << codeOf(reply).toStdString();
    }
}

// INV-3 — no other command, remote control's included.
TEST(ClaudeSessionRequest, Inv3OnlyClaudeSessionIsACommand) {
    Sandbox box;
    FakeWindow fw;
    ClaudeSessionRequests rq(fw.window(), nullptr);
    ASSERT_TRUE(rq.setListening(true));
    for (const char *cmd : {"launch", "new-tab", "send-text", "ls", "", "Claude-Session",
                            "claude-session "}) {
        EXPECT_EQ(codeOf(send(box.sock(), request(box.base.path(), "hi", QString::fromLatin1(cmd)))),
                  QStringLiteral("unknown_cmd")) << cmd;
    }
    EXPECT_EQ(fw.tabs, 0);
}

// INV-4 — the typed line is fixed; the message reaches the file only.
TEST(ClaudeSessionRequest, Inv4OnlyTheFixedLineIsTyped) {
    Sandbox box;
    FakeWindow fw;
    ClaudeSessionRequests rq(fw.window(), nullptr);
    ASSERT_TRUE(rq.setListening(true));
    const QString message = QStringLiteral(
        "it's \"quoted\" $(touch pwned) \x60touch pwned2\x60\tTAB\nline two");
    const QJsonObject reply = send(box.sock(), request(box.base.path(), message));
    ASSERT_TRUE(reply.value("ok").toBool()) << QJsonDocument(reply).toJson().constData();
    ASSERT_EQ(fw.lines.size(), 1);
    EXPECT_EQ(fw.cwds.value(0), box.base.path());

    const QString line = fw.lines.first();
    ASSERT_TRUE(line.startsWith(QStringLiteral("claude -- \"$(cat -- '"))) << line.toStdString();
    ASSERT_TRUE(line.endsWith(QStringLiteral("')\"\n"))) << line.toStdString();
    const QString path = pathOfLine(line);
    EXPECT_TRUE(path.startsWith(box.runtime + "/")) << "the file is in the socket's folder";
    EXPECT_TRUE(line.contains(QStringLiteral("r'\\''x"))) << "the folder's ' is escaped";
    EXPECT_EQ(line, ClaudeSessionRequests::commandLine(path));
    for (const char *part : {"touch", "TAB", "line two", "quoted"})
        EXPECT_FALSE(line.contains(QLatin1String(part))) << part;

    QFile file(path);
    ASSERT_TRUE(file.open(QIODevice::ReadOnly));
    EXPECT_EQ(file.readAll(), message.toUtf8()) << "the file holds the message byte for byte";

    // A real bash runs the line: claude gets the message as one argument
    // after --, and nothing in it runs.
    QDir(box.base.path()).mkdir(QStringLiteral("work"));
    QProcess bash;
    bash.setWorkingDirectory(box.base.path() + "/work");
    bash.start(QStringLiteral("bash"),
               {QStringLiteral("-c"),
                QStringLiteral("claude() { [ \"$1\" = -- ] && [ $# -eq 2 ] && printf '%s' \"$2\"; }; ") +
                    line});
    ASSERT_TRUE(bash.waitForFinished(5000));
    EXPECT_EQ(bash.readAllStandardOutput(), message.toUtf8());
    EXPECT_FALSE(QFileInfo::exists(box.base.path() + "/work/pwned"));
    EXPECT_FALSE(QFileInfo::exists(box.base.path() + "/work/pwned2"));
}

// INV-5 — the file is 0600 and goes on the first of: Claude seen, 600 s, exit.
TEST(ClaudeSessionRequest, Inv5MessageFileIsPrivateAndDeleted) {
    Sandbox box;
    FakeWindow fw;
    ClaudeSessionRequests rq(fw.window(), nullptr);
    ASSERT_TRUE(rq.setListening(true));
    const auto accept = [&](const QString &text) {
        box.nowMs += 1001;
        EXPECT_TRUE(send(box.sock(), request(box.base.path(), text)).value("ok").toBool());
        return pathOfLine(fw.lines.last());
    };

    const QString seen = accept("one");
    const pid_t seenPid = fw.nextPid;
    struct stat st{};
    ASSERT_EQ(::stat(QFile::encodeName(seen).constData(), &st), 0);
    EXPECT_EQ(st.st_mode & 0777, 0600u);

    // Claude seen in another tab deletes nothing; in its own tab, its file.
    ClaudeSessionRequests::noteClaudeRunning(seenPid + 100);
    EXPECT_TRUE(QFileInfo::exists(seen));
    ClaudeSessionRequests::noteClaudeRunning(seenPid);
    EXPECT_FALSE(QFileInfo::exists(seen));

    // 600 s after acceptance, not before.
    const QString aged = accept("two");
    box.nowMs += ClaudeSessionRequests::kExpiryMs - 1;
    ClaudeSessionRequests::sweepExpired();
    EXPECT_TRUE(QFileInfo::exists(aged));
    box.nowMs += 1;
    ClaudeSessionRequests::sweepExpired();
    EXPECT_FALSE(QFileInfo::exists(aged));

    // Ants' exit.
    const QString atExit = accept("three");
    EXPECT_TRUE(QFileInfo::exists(atExit));
    ClaudeSessionRequests::deleteAllPending();
    EXPECT_FALSE(QFileInfo::exists(atExit));
    EXPECT_EQ(ClaudeSessionRequests::pendingCount(), 0);
}

// INV-6 — the built client: 0 opened, 2 refused, 3 no listener; the cap
// refuses before any connection.
TEST(ClaudeSessionRequest, Inv6ClientExitCodes) {
    Sandbox box;
    FakeWindow fw;
    const QString clientData = box.base.path() + "/client-data";
    const auto runClient = [&](const QString &file) {
        QProcess p;
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        env.insert(QStringLiteral("QT_QPA_PLATFORM"), QStringLiteral("offscreen"));
        env.insert(QStringLiteral("XDG_DATA_HOME"), clientData);
        p.setProcessEnvironment(env);
        p.start(QStringLiteral(ANTS_TERMINAL_BIN),
                {QStringLiteral("--claude-session"), file, QStringLiteral("--remote-cwd"),
                 box.base.path()});
        // The listener lives in this process: keep its event loop turning.
        waitUntil([&] { return p.state() == QProcess::NotRunning; }, 20000);
        return std::make_pair(p.exitCode(),
                              QJsonDocument::fromJson(p.readAllStandardOutput().trimmed()).object());
    };
    const auto writeFile = [&](const QString &name, const QByteArray &bytes) {
        QFile f(box.base.path() + "/" + name);
        if (!f.open(QIODevice::WriteOnly)) ADD_FAILURE() << "cannot write " << name.toStdString();
        f.write(bytes);
        return f.fileName();
    };
    const QString good = writeFile("good.txt", "make test\n");
    const QString empty = writeFile("empty.txt", "");
    const QString big = writeFile(
        "big.txt", QByteArray(int(ClaudeSessionRequests::kMaxMessageBytes) + 1, 'a'));

    // No listener.
    EXPECT_EQ(runClient(good).first, 3);
    EXPECT_FALSE(QFileInfo::exists(clientData + "/ants-terminal/claude-wrapper"))
        << "a command-line call replaced the running terminal's claude wrapper (ANTS-7844 INV-8)";
    const auto tooBig = runClient(big);
    EXPECT_EQ(tooBig.first, 2) << "the cap refuses before connecting";
    EXPECT_EQ(codeOf(tooBig.second), QStringLiteral("message_too_large"));

    ClaudeSessionRequests rq(fw.window(), nullptr);
    ASSERT_TRUE(rq.setListening(true));
    const auto opened = runClient(good);
    EXPECT_EQ(opened.first, 0);
    EXPECT_TRUE(opened.second.value("ok").toBool());
    EXPECT_EQ(fw.tabs, 1);
    EXPECT_EQ(fw.cwds.value(0), box.base.path());

    box.nowMs += 1001;
    const auto refused = runClient(empty);
    EXPECT_EQ(refused.first, 2);
    EXPECT_EQ(codeOf(refused.second), QStringLiteral("empty_message"));
    EXPECT_EQ(fw.tabs, 1);
}

// INV-9 — the switch never turns the original off before the copy is in,
// and turns it back on only when it turned it off.
namespace {

struct FakeClaude {
    explicit FakeClaude(Sandbox &box) : log(box.base.path() + "/claude.log") {
        const QString bin = box.base.path() + "/bin";
        QDir().mkpath(bin);
        QFile script(bin + "/claude");
        if (!script.open(QIODevice::WriteOnly)) ADD_FAILURE() << "cannot write the fake claude";
        script.write(
            "#!/bin/sh\n"
            "echo \"$*\" >> \"$FAKE_CLAUDE_LOG\"\n"
            "case \"$*\" in\n"
            "  \"plugin marketplace list --json\") printf '%s\\n' \"$FAKE_MKT_JSON\"; exit 0;;\n"
            "  \"plugin list --json\") printf '%s\\n' \"$FAKE_LIST_JSON\"; exit 0;;\n"
            "esac\n"
            "if [ -n \"$FAKE_CLAUDE_FAIL\" ]; then case \"$*\" in *\"$FAKE_CLAUDE_FAIL\"*) "
            "echo \"failed: $*\" >&2; exit 1;; esac; fi\n"
            "exit 0\n");
        script.close();
        script.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
        box.guard.setEnv("PATH", QFile::encodeName(bin) + ":" + qgetenv("PATH"));
        // claudeProgram() falls back to ~/.local/bin/claude: never the real one.
        box.guard.setEnv("HOME", QFile::encodeName(box.base.path()));
        box.guard.setEnv("FAKE_CLAUDE_LOG", QFile::encodeName(log));
        box.guard.setEnv("FAKE_CLAUDE_FAIL", "");
        box.guard.setEnv("FAKE_MKT_JSON", "[]");
        box.guard.setEnv("FAKE_LIST_JSON", "[]");
    }
    QStringList calls() const {
        QFile f(log);
        if (!f.open(QIODevice::ReadOnly)) return {};
        return QString::fromUtf8(f.readAll()).split('\n', Qt::SkipEmptyParts);
    }
    void reset() { QFile::remove(log); }
    QString log;
};

// Runs the switch one way and waits for it; the status text.
QString flip(Config &config, bool on) {
    ReplyPagesSwitch sw(&config, nullptr);
    QSignalSpy done(&sw, &ReplyPagesSwitch::finished);
    if (on) sw.turnOn();
    else sw.turnOff();
    waitUntil([&] { return !done.isEmpty(); }, 20000);
    return done.isEmpty() ? QStringLiteral("no finished signal") : done.first().at(1).toString();
}

}  // namespace

TEST(ClaudeSessionRequest, Inv9SwitchOrderAndKeys) {
    Sandbox box;
    FakeClaude claude(box);
    Config config;
    const QString ours = QStringLiteral("ants-intelligent-ui@ants-terminal");
    const QString up = QStringLiteral("cc-intelligent-ui@razorback16");
    const QString add = QStringLiteral(
        "plugin marketplace add milnet01/ants-terminal --sparse .claude-plugin claude-plugins");

    // On, from nothing: add, install, then the original off.
    box.guard.setEnv("FAKE_LIST_JSON", R"([{"id":"cc-intelligent-ui@razorback16","enabled":true}])");
    flip(config, true);
    EXPECT_EQ(claude.calls(), (QStringList{"plugin marketplace list --json", add,
                                           "plugin list --json",
                                           "plugin install " + ours + " --scope user",
                                           "plugin disable " + up}));
    EXPECT_TRUE(config.claudeReplyPagesEnabled());
    EXPECT_TRUE(config.claudeReplyPagesDisabledUpstream());

    // Off: the copy off, the original back on, both keys cleared.
    claude.reset();
    flip(config, false);
    EXPECT_EQ(claude.calls(), (QStringList{"plugin disable " + ours, "plugin enable " + up}));
    EXPECT_FALSE(config.claudeReplyPagesEnabled());
    EXPECT_FALSE(config.claudeReplyPagesDisabledUpstream());

    // A failing step 1 or 2 stops there: the original stays on, the key off.
    for (const char *fail : {"marketplace add", "plugin install"}) {
        claude.reset();
        box.guard.setEnv("FAKE_CLAUDE_FAIL", fail);
        const QString status = flip(config, true);
        EXPECT_FALSE(claude.calls().join('\n').contains("plugin disable")) << fail;
        EXPECT_FALSE(config.claudeReplyPagesEnabled()) << fail;
        EXPECT_FALSE(config.claudeReplyPagesDisabledUpstream()) << fail;
        EXPECT_TRUE(status.startsWith("Off")) << status.toStdString();
    }

    // Step 3 failing: on, but the status says both may draw.
    claude.reset();
    box.guard.setEnv("FAKE_CLAUDE_FAIL", "plugin disable");
    const QString both = flip(config, true);
    EXPECT_TRUE(config.claudeReplyPagesEnabled());
    EXPECT_FALSE(config.claudeReplyPagesDisabledUpstream());
    EXPECT_TRUE(both.contains("both may draw")) << both.toStdString();

    // Off when the user had turned the original off: it stays off.
    claude.reset();
    box.guard.setEnv("FAKE_CLAUDE_FAIL", "");
    flip(config, false);
    EXPECT_EQ(claude.calls(), QStringList{"plugin disable " + ours});

    // Off, with Ants' copy failing to turn off: still on, and the original
    // is not turned back on (both would draw).
    config.setClaudeReplyPagesEnabled(true);
    config.setClaudeReplyPagesDisabledUpstream(true);
    claude.reset();
    box.guard.setEnv("FAKE_CLAUDE_FAIL", "disable ants-intelligent-ui");
    const QString still = flip(config, false);
    EXPECT_EQ(claude.calls(), QStringList{"plugin disable " + ours});
    EXPECT_TRUE(config.claudeReplyPagesEnabled());
    EXPECT_TRUE(config.claudeReplyPagesDisabledUpstream());
    EXPECT_TRUE(still.startsWith("Still on")) << still.toStdString();
    config.setClaudeReplyPagesEnabled(false);
    config.setClaudeReplyPagesDisabledUpstream(false);
    box.guard.setEnv("FAKE_CLAUDE_FAIL", "");

    // A known marketplace is refreshed; a disabled copy is enabled; an
    // original already off is left alone.
    claude.reset();
    box.guard.setEnv("FAKE_MKT_JSON", R"([{"name":"ants-terminal"}])");
    box.guard.setEnv("FAKE_LIST_JSON",
                     R"([{"id":"ants-intelligent-ui@ants-terminal","enabled":false},)"
                     R"({"id":"cc-intelligent-ui@razorback16","enabled":false}])");
    flip(config, true);
    EXPECT_EQ(claude.calls(), (QStringList{"plugin marketplace list --json",
                                           "plugin marketplace update ants-terminal",
                                           "plugin list --json",
                                           "plugin enable " + ours + " --scope user"}));
    EXPECT_TRUE(config.claudeReplyPagesEnabled());
    EXPECT_FALSE(config.claudeReplyPagesDisabledUpstream());

    // One project's own install does not count: the user gets one too.
    claude.reset();
    box.guard.setEnv("FAKE_LIST_JSON",
                     R"([{"id":"ants-intelligent-ui@ants-terminal","enabled":true,"scope":"project"}])");
    flip(config, true);
    EXPECT_TRUE(claude.calls().contains("plugin install " + ours + " --scope user"))
        << claude.calls().join('\n').toStdString();
}

// § 3.3 — each new tab's shell gets ANTS_TERMINAL_BIN: the running binary,
// or under an AppImage the image (AppRun sets up its libraries).
namespace {
QString binSeenByTabShell(const QTemporaryDir &dir) {
    const QString out = dir.path() + "/env.txt";
    QFile::remove(out);
    const QString shell = dir.path() + "/shell.sh";
    QFile script(shell);
    if (!script.open(QIODevice::WriteOnly)) return QStringLiteral("cannot write shell");
    script.write(("#!/bin/sh\nprintf '%s' \"$ANTS_TERMINAL_BIN\" > '" + out + "'\n").toUtf8());
    script.close();
    script.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
    Pty pty;
    if (!pty.start(shell, dir.path())) return QStringLiteral("shell did not start");
    if (!waitUntil([&] { return QFileInfo(out).size() > 0; }, 5000)) return QStringLiteral("no output");
    QFile got(out);
    if (!got.open(QIODevice::ReadOnly)) return QStringLiteral("cannot read output");
    return QString::fromUtf8(got.readAll());
}
}  // namespace

TEST(ClaudeSessionRequest, TabShellGetsAntsTerminalBinUnderAnAppImage) {
    QTemporaryDir dir;
    ants_test::XdgGuard guard;
    guard.setEnv("APPIMAGE", "/opt/Ants Terminal.AppImage");
    EXPECT_EQ(binSeenByTabShell(dir), QStringLiteral("/opt/Ants Terminal.AppImage"));
}

TEST(ClaudeSessionRequest, TabShellGetsAntsTerminalBin) {
    QTemporaryDir dir;
    ants_test::XdgGuard guard;
    guard.unsetEnv("APPIMAGE");
    EXPECT_EQ(binSeenByTabShell(dir), QCoreApplication::applicationFilePath());
}
