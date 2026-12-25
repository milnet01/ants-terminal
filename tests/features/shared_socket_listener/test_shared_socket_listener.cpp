// ANTS-5144 — one socket listener per path, shared by every window.
//
// Behavioural for INV-1 to INV-6: bare ClaudeIntegration and RemoteControl
// instances bind sockets in a throwaway directory and real clients drive them.
// INV-7 is a scrape, because it is a claim about where code sits.
//
// See docs/specs/ANTS-5144-shared-socket-listener.md.

#include <gtest/gtest.h>

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalServer>
#include <QLocalSocket>
#include <QLockFile>
#include <QPointer>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QTemporaryFile>

#include <cstring>
#include <functional>
#include <memory>
#include <chrono>
#include <string>
#include <thread>
#include <vector>

#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include "../../_support/srcgrep.h"
#include "../../_support/xdg_guard.h"
#include "claudeintegration.h"
#include "debuglog.h"
#include "localsockethub.h"
#include "remotecontrol.h"

#ifndef ANTS_SOURCE_DIR
#  error "ANTS_SOURCE_DIR compile definition required"
#endif

namespace {

bool waitUntil(const std::function<bool()> &done, int timeoutMs) {
    QElapsedTimer clock;
    clock.start();
    while (!done() && clock.elapsed() < timeoutMs)
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
    return done();
}

void pump(int ms) {
    waitUntil([] { return false; }, ms);
}

QJsonObject rpcRequest(const QString &method, const QJsonObject &params = {}) {
    QJsonObject req;
    req["jsonrpc"] = "2.0";
    req["id"]      = 1;
    req["method"]  = method;
    req["params"]  = params;
    return req;
}

QJsonObject toolsCall(const QString &verb, const QString &callerCwd) {
    QJsonObject args;
    args["caller_cwd"] = callerCwd;
    QJsonObject params;
    params["name"]      = verb;
    params["arguments"] = args;
    return rpcRequest(QStringLiteral("tools/call"), params);
}

// One request over the MCP socket; the reply line, or empty on timeout.
QByteArray rpc(const QString &sockPath, const QJsonObject &req,
               int timeoutMs = 5000) {
    QLocalSocket client;
    client.connectToServer(sockPath);
    if (!client.waitForConnected(2000)) return {};
    client.write(QJsonDocument(req).toJson(QJsonDocument::Compact) + '\n');
    client.flush();
    QByteArray reply;
    waitUntil([&] {
        reply += client.readAll();
        return reply.endsWith('\n');
    }, timeoutMs);
    return reply;
}

bool initializeAnswers(const QString &sockPath) {
    return rpc(sockPath, rpcRequest(QStringLiteral("initialize")))
        .contains("\"result\"");
}

ino_t inodeOf(const QString &path) {
    struct stat st{};
    return ::lstat(QFile::encodeName(path).constData(), &st) == 0 ? st.st_ino : 0;
}

// A verb every owner registers under one name, answering with its own label.
const QString kLabelVerb = QStringLiteral("ants_owner_label");

void registerLabel(ClaudeIntegration &ci, const QString &label) {
    const QString body = QStringLiteral("{\"label\":\"%1\"}").arg(label);
    // The handler runs once per call, so it returns a copy; a move would
    // empty `body` after the first call.
    ci.registerToolProvider(
        kLabelVerb, ClaudeIntegration::CallerCwdContract::Required,
        // NOLINTNEXTLINE(performance-no-automatic-move)
        ClaudeIntegration::ToolHandler{[body](const QJsonObject &) { return body; }});
}

QByteArray callLabel(const QString &sockPath, const QString &callerCwd) {
    return rpc(sockPath, toolsCall(kLabelVerb, callerCwd));
}

// Bind a bare RemoteControl at `sockPath`. start() reads ANTS_REMOTE_SOCKET,
// so set it for the call and put it back.
bool startRemoteControlAt(RemoteControl &rc, const QString &sockPath) {
    ants_test::XdgGuard envGuard;
    envGuard.setEnv("ANTS_REMOTE_SOCKET", sockPath.toLocal8Bit());
    return rc.start();
}

// A socket file with nothing listening on it: bound, then closed unlinked.
bool bindWithoutListening(const QString &path) {
    const QByteArray bytes = QFile::encodeName(path);
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    if (bytes.size() >= int(sizeof(addr.sun_path))) return false;
    std::memcpy(addr.sun_path, bytes.constData(), size_t(bytes.size()));
    const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return false;
    const bool bound =
        ::bind(fd, reinterpret_cast<sockaddr *>(&addr),
               sizeof(addr)) == 0;
    ::close(fd);
    return bound;
}

// One hook event, delivered the way Claude Code does: write, then disconnect.
// `padBytes` adds a tool_response of that many characters, as a PostToolUse
// carrying a large output does.
bool sendHook(const QString &sockPath, const QString &sessionId, int padBytes = 0) {
    QLocalSocket client;
    client.connectToServer(sockPath);
    if (!client.waitForConnected(2000)) return false;
    QJsonObject event;
    event["hook_event_name"] = QStringLiteral("Notification");
    event["session_id"]      = sessionId;
    if (padBytes > 0) event["tool_response"] = QString(padBytes, QLatin1Char('x'));
    client.write(QJsonDocument(event).toJson(QJsonDocument::Compact));
    client.flush();
    if (!waitUntil([&] { return client.bytesToWrite() == 0; }, 2000)) return false;
    client.disconnectFromServer();
    return true;
}

}  // namespace

// INV-1 — a second owner starting on a path the process already serves binds
// nothing and removes no file.
TEST(SharedSocketListener, Inv1SecondOwnerBindsNothing) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString path = dir.path() + QStringLiteral("/mcp.sock");
    ClaudeIntegration a;
    ClaudeIntegration b;

    ASSERT_TRUE(a.startMcpServer(path));
    const ino_t before = inodeOf(path);
    ASSERT_NE(before, ino_t(0));
    ASSERT_TRUE(b.startMcpServer(path));

    EXPECT_EQ(inodeOf(path), before)
        << "the second start removed the socket file and bound a new one";
    EXPECT_TRUE(initializeAnswers(path)) << "no reply to initialize";
}

// INV-2 — while one owner stays attached, destroying any other leaves the path
// accepting.
TEST(SharedSocketListener, Inv2ServerOutlivesAnyOneOwner) {
    for (const bool destroyFirst : {true, false}) {
        QTemporaryDir dir;
        ASSERT_TRUE(dir.isValid());
        const QString path = dir.path() + QStringLiteral("/mcp.sock");
        auto a = std::make_unique<ClaudeIntegration>();
        auto b = std::make_unique<ClaudeIntegration>();
        ASSERT_TRUE(a->startMcpServer(path));
        ASSERT_TRUE(b->startMcpServer(path));

        (destroyFirst ? a : b).reset();
        pump(20);

        EXPECT_TRUE(initializeAnswers(path))
            << "destroying the " << (destroyFirst ? "first" : "newest")
            << " owner stopped the path answering";
    }
}

// INV-3 — a path a live server accepts on is never unlinked; a socket file
// nobody accepts on is replaced.
TEST(SharedSocketListener, Inv3LivePathIsNeverUnlinked) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());

    {
        const QString path = dir.path() + QStringLiteral("/live.sock");
        QLocalServer plain;
        ASSERT_TRUE(plain.listen(path));
        RemoteControl rc(nullptr);

        EXPECT_FALSE(startRemoteControlAt(rc, path))
            << "start took the path from a live server";

        // Drop whatever the start itself connected, so only the client below
        // can leave a pending connection.
        pump(20);
        while (plain.hasPendingConnections())
            delete plain.nextPendingConnection();

        QLocalSocket client;
        client.connectToServer(path);
        ASSERT_TRUE(client.waitForConnected(1000)) << "nothing accepts on the path";
        EXPECT_TRUE(waitUntil([&] { return plain.hasPendingConnections(); }, 1000))
            << "the plain server no longer receives connections on its path";
    }

    {
        const QString path = dir.path() + QStringLiteral("/stale.sock");
        ASSERT_TRUE(bindWithoutListening(path));
        RemoteControl rc(nullptr);

        EXPECT_TRUE(startRemoteControlAt(rc, path))
            << "a socket file nobody accepts on was not replaced";
        QLocalSocket client;
        client.connectToServer(path);
        EXPECT_TRUE(client.waitForConnected(1000))
            << "RemoteControl does not accept on the replaced path";
    }
}

// INV-4 — a connection is served by the most recently activated visible owner,
// else the most recently activated owner; attaching counts as an activation.
TEST(SharedSocketListener, Inv4ConnectionServedByMostRecentlyActivatedVisibleOwner) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString path = dir.path() + QStringLiteral("/mcp.sock");
    bool alphaVisible = true;
    bool bravoVisible = true;

    ClaudeIntegration alpha;
    ClaudeIntegration bravo;
    registerLabel(alpha, QStringLiteral("owner-alpha"));
    registerLabel(bravo, QStringLiteral("owner-bravo"));
    alpha.setWindowVisibleProbe([&alphaVisible] { return alphaVisible; });
    bravo.setWindowVisibleProbe([&bravoVisible] { return bravoVisible; });
    ASSERT_TRUE(alpha.startMcpServer(path));
    ASSERT_TRUE(bravo.startMcpServer(path));

    ants::LocalSocketHub &hub = ants::LocalSocketHub::instance();
    hub.noteActivated(&bravo);
    hub.noteActivated(&alpha);
    EXPECT_TRUE(callLabel(path, dir.path()).contains("owner-alpha"))
        << "the most recently activated owner did not serve the call";

    alphaVisible = false;
    EXPECT_TRUE(callLabel(path, dir.path()).contains("owner-bravo"))
        << "an invisible owner served while a visible one was attached";

    ClaudeIntegration charlie;
    registerLabel(charlie, QStringLiteral("owner-charlie"));
    ASSERT_TRUE(charlie.startMcpServer(path));
    EXPECT_TRUE(callLabel(path, dir.path()).contains("owner-charlie"))
        << "a newly attached owner ranked behind owners activated earlier";
}

// INV-5 — a hook event reaches processHookEvent on exactly one owner: the one
// whose session probe claims it, else the connection target.
TEST(SharedSocketListener, Inv5HookEventReachesOneOwner) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString path = dir.path() + QStringLiteral("/hooks.sock");

    ClaudeIntegration a;
    ClaudeIntegration b;
    a.setSessionOwnerProbe([](const QString &) { return false; });
    b.setSessionOwnerProbe([](const QString &s) { return s == QLatin1String("S1"); });
    ASSERT_TRUE(a.startHookServer(path));
    ASSERT_TRUE(b.startHookServer(path));
    ants::LocalSocketHub &hub = ants::LocalSocketHub::instance();
    hub.noteActivated(&b);
    hub.noteActivated(&a);

    ASSERT_TRUE(sendHook(path, QStringLiteral("S1")));
    ASSERT_TRUE(waitUntil([&] {
        return a.hookEventsProcessedForTest() + b.hookEventsProcessedForTest() >= 1;
    }, 3000)) << "the S1 event reached no owner";
    pump(50);
    EXPECT_EQ(b.hookEventsProcessedForTest(), 1) << "the claiming owner missed S1";
    EXPECT_EQ(a.hookEventsProcessedForTest(), 0) << "a second owner processed S1";

    ASSERT_TRUE(sendHook(path, QStringLiteral("S2")));
    ASSERT_TRUE(waitUntil([&] {
        return a.hookEventsProcessedForTest() + b.hookEventsProcessedForTest() >= 2;
    }, 3000)) << "the S2 event reached no owner";
    pump(50);
    EXPECT_EQ(a.hookEventsProcessedForTest(), 1)
        << "an unclaimed session did not go to the last activated owner";
    EXPECT_EQ(b.hookEventsProcessedForTest(), 1) << "a second owner processed S2";
}

// ANTS-7344 — a hook event is decoded off the GUI thread, and events still
// reach their owner in the order their connections closed: a large event
// sent first is processed before a small one sent after it.
TEST(SharedSocketListener, Ants7344HookEventsDecodeOffTheGuiThreadInOrder) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString path = dir.path() + QStringLiteral("/hooks.sock");

    QStringList order;
    ClaudeIntegration a;
    a.setSessionOwnerProbe([&](const QString &s) { order << s; return true; });
    ASSERT_TRUE(a.startHookServer(path));
    ants::LocalSocketHub &hub = ants::LocalSocketHub::instance();
    hub.noteActivated(&a);
    ants::LocalSocketHub::resetHookDecodeThreadForTest();

    // SMALL is sent once BIG's decode has started, so BIG's connection has
    // closed first and SMALL's decode would finish first on a second thread.
    ASSERT_TRUE(sendHook(path, QStringLiteral("BIG"), 200 * 1024));
    ASSERT_TRUE(waitUntil([] {
        return ants::LocalSocketHub::lastHookDecodeThreadForTest() != nullptr;
    }, 3000)) << "BIG never reached the decode thread";
    ASSERT_TRUE(sendHook(path, QStringLiteral("SMALL")));
    ASSERT_TRUE(waitUntil([&] { return a.hookEventsProcessedForTest() >= 2; }, 3000))
        << "the events were not processed";
    EXPECT_EQ(order, (QStringList{QStringLiteral("BIG"), QStringLiteral("SMALL")}));
    EXPECT_NE(ants::LocalSocketHub::lastHookDecodeThreadForTest(), QThread::currentThread())
        << "the GUI thread decoded the event";
}

// ANTS-4457 — a hook event that is lost, and a hook server that never starts,
// each leave a line in the debug log.
TEST(SharedSocketListener, Ants4457HookFailuresAreLogged) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    ants_test::XdgGuard guard;
    guard.setEnv("XDG_DATA_HOME", dir.path().toUtf8());
    const QString logPath = DebugLog::logFilePath();
    ASSERT_TRUE(logPath.startsWith(dir.path())) << logPath.toStdString();
    const quint32 before = DebugLog::active();
    DebugLog::setActive(0);
    DebugLog::clear();   // closes any log an earlier test left open
    DebugLog::setActive(DebugLog::Claude | DebugLog::Network);
    const auto restore = qScopeGuard([before] {
        DebugLog::setActive(0);
        DebugLog::clear();
        DebugLog::setActive(before);
    });
    const auto logged = [&logPath](const char *text) {
        return waitUntil([&] {
            QFile log(logPath);
            return log.open(QIODevice::ReadOnly) && log.readAll().contains(text);
        }, 3000);
    };

    ClaudeIntegration unstarted;
    EXPECT_FALSE(unstarted.startHookServer(QString()));
    EXPECT_TRUE(logged("claude hook server not started: no private runtime directory"));
    EXPECT_FALSE(unstarted.startHookServer(dir.path() + "/absent/hooks.sock"));
    EXPECT_TRUE(logged("claude hook server not started: could not listen on"));

    const QString path = dir.path() + QStringLiteral("/hooks.sock");
    ClaudeIntegration ci;
    ASSERT_TRUE(ci.startHookServer(path));
    {
        QLocalSocket client;
        client.connectToServer(path);
        ASSERT_TRUE(client.waitForConnected(2000));
        client.write("not json");
        client.flush();
        ASSERT_TRUE(waitUntil([&] { return client.bytesToWrite() == 0; }, 2000));
        client.disconnectFromServer();
    }
    EXPECT_TRUE(logged("hook-drop (not a JSON object): 8 bytes"));

    // The server hangs up part way, so what sendHook returns says nothing.
    sendHook(path, QStringLiteral("BIG"), 300 * 1024);
    EXPECT_TRUE(logged("hook-drop (over cap)"));

    int live = ants::kMaxLiveConnections;
    auto *refused = new QLocalSocket;
    EXPECT_FALSE(ants::admitLiveConnection(&ci, refused, live));
    EXPECT_TRUE(logged("local socket: connection refused, 64 already live"));
}

// INV-6 — destroying an owner closes and deletes the connections it served.
TEST(SharedSocketListener, Inv6DestroyingAnOwnerClosesItsConnections) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString path = dir.path() + QStringLiteral("/mcp.sock");
    std::function<void(QString)> heldReply;  // never called: the verb never replies

    auto owner = std::make_unique<ClaudeIntegration>();
    owner->registerToolProvider(
        QStringLiteral("ants_never_reply"),
        ClaudeIntegration::CallerCwdContract::Required,
        ClaudeIntegration::DeferredToolHandler{
            [&heldReply](const QJsonObject &, std::function<void(QString)> reply) {
                heldReply = std::move(reply);
            }});
    ASSERT_TRUE(owner->startMcpServer(path));

    QLocalSocket client;
    client.connectToServer(path);
    ASSERT_TRUE(client.waitForConnected(2000));
    client.write(QJsonDocument(toolsCall(QStringLiteral("ants_never_reply"), dir.path()))
                     .toJson(QJsonDocument::Compact) + '\n');
    client.flush();
    ASSERT_TRUE(waitUntil([&] { return static_cast<bool>(heldReply); }, 3000))
        << "the deferred verb never ran";

    const QList<QLocalSocket *> taken =
        // The name argument is explicit: the options-only overload is Qt 6.3+.
        owner->findChildren<QLocalSocket *>(QString(), Qt::FindDirectChildrenOnly);
    ASSERT_EQ(taken.size(), 1)
        << "the connection the owner is serving is not parented to the owner";
    const QPointer<QLocalSocket> served(taken.first());

    owner.reset();
    heldReply = nullptr;

    EXPECT_TRUE(waitUntil([&] { return served.isNull(); }, 2000))
        << "the served socket outlived its owner";
    EXPECT_TRUE(waitUntil([&] {
        return client.state() == QLocalSocket::UnconnectedState;
    }, 2000)) << "the client never saw a disconnect";
}

// INV-7 — the accept-time checks stay ahead of reading any request, in each
// connection handler, and the hub serves only through those handlers.
TEST(SharedSocketListener, Inv7AcceptChecksStayInTheHandlers) {
    const std::string srcDir = std::string(ANTS_SOURCE_DIR) + "/src/";
    const std::string ci = ants_test::slurpClaudeIntegration();
    // ANTS-4932 — the --remote socket moved out of TU 1 into the GUI-side
    // TU; read the whole class, not one TU (rc_tu_split INV-4).
    const std::string rc = ants_test::slurpRemoteControl();
    const std::string hub = ants_test::slurpFile(srcDir + "localsockethub.cpp");
    ASSERT_FALSE(ci.empty());
    ASSERT_FALSE(rc.empty());
    ASSERT_FALSE(hub.empty());
    // The one peer check calls mcpd::peerUidIs in code.
    EXPECT_NE(ants_test::stripComments(ants_test::slurpFunctionBody(
                  hub, "bool admitSameUserPeer(QLocalSocket *socket, const char *who) {"))
                  .find("mcpd::peerUidIs("),
              std::string::npos)
        << "admitSameUserPeer does not call mcpd::peerUidIs";

    const auto checkHandler = [](const std::string &src, const std::string &sig) {
        // Comments stripped: a comment naming the check is not the check.
        const std::string body =
            ants_test::stripComments(ants_test::slurpFunctionBody(src, sig));
        ASSERT_FALSE(body.empty()) << sig << " not found";
        const size_t cred = body.find("ants::admitSameUserPeer(");
        const size_t idle = body.find("ants::armIdleAbortTimer(");
        const size_t read = body.find("&QLocalSocket::readyRead");
        ASSERT_NE(cred, std::string::npos) << sig << ": no admitSameUserPeer (SO_PEERCRED) check";
        ASSERT_NE(idle, std::string::npos) << sig << ": no 5 s idle timer";
        ASSERT_NE(read, std::string::npos) << sig << ": no readyRead connection";
        EXPECT_LT(cred, read) << sig << ": the peer check follows readyRead";
        EXPECT_LT(idle, read) << sig << ": the idle timer follows readyRead";
    };
    checkHandler(ci, "void ClaudeIntegration::onMcpConnection() {");
    checkHandler(ci, "void ClaudeIntegration::onHookConnection() {");
    checkHandler(rc, "void RemoteControl::onNewConnection() {");

    // Each attach call, from the needle through its closing parenthesis.
    const auto attachCalls = [](const std::string &src) {
        const std::string needle = "LocalSocketHub::instance().attach(";
        std::vector<std::string> calls;
        for (size_t at = src.find(needle); at != std::string::npos;
             at = src.find(needle, at + 1)) {
            int depth = 0;
            size_t i = at + needle.size() - 1;
            for (; i < src.size(); ++i) {
                if (src[i] == '(') ++depth;
                else if (src[i] == ')' && --depth == 0) break;
            }
            calls.push_back(src.substr(at, i - at + 1));
        }
        return calls;
    };
    const auto ciCalls = attachCalls(ants_test::stripComments(ci));
    // Non-fatal: the RemoteControl and hub checks below still report.
    EXPECT_EQ(ciCalls.size(), 2u) << "expected an MCP and a hook attach call";
    int mcpServe = 0;
    int hookServe = 0;
    for (const std::string &call : ciCalls) {
        if (call.find("onMcpConnection()") != std::string::npos) ++mcpServe;
        if (call.find("onHookConnection()") != std::string::npos) ++hookServe;
    }
    EXPECT_EQ(mcpServe, 1) << "no attach call serves through onMcpConnection";
    EXPECT_EQ(hookServe, 1) << "no attach call serves through onHookConnection";

    const auto rcCalls = attachCalls(ants_test::stripComments(rc));
    ASSERT_EQ(rcCalls.size(), 1u) << "expected one RemoteControl attach call";
    EXPECT_NE(rcCalls.front().find("onNewConnection()"), std::string::npos)
        << "RemoteControl's attach call does not serve through onNewConnection";

    const std::string hubCode = ants_test::stripComments(hub);
    EXPECT_EQ(ants_test::countOccurrences(hubCode, "nextPendingConnection("), 1u)
        << "the hub pulls connections outside its no-owner close path";
    EXPECT_NE(ants_test::slurpFunctionBody(hubCode, "void LocalSocketHub::closeUnowned(")
                  .find("nextPendingConnection("),
              std::string::npos)
        << "the hub's one nextPendingConnection is not in closeUnowned";
}

// ANTS-5138 — a reply whose first byte arrives after the client's 2 s
// per-read wait is still received. runClient left its read loop on the
// first wait that returned nothing, printed "no response" and exited 1,
// though the server answered. A raw AF_UNIX listener stands in for a slow
// verb, so no event loop is needed on the server thread.
// ANTS-7307 — a socket path longer than a unix socket holds fails in Qt as a
// bare "Invalid name". The --remote client names the limit instead.
TEST(SharedSocketListener, Ants7307TooLongSocketPathNamesTheLimit) {
    const QString longPath = QStringLiteral("/nonexistent-dir/") +
        QString(100, QLatin1Char('d')) + QStringLiteral("/ants-terminal.sock");
    ASSERT_GT(QFile::encodeName(longPath).size(), 107);
    QTemporaryFile cap;
    ASSERT_TRUE(cap.open());
    std::fflush(stderr);
    const int saved = ::dup(2);
    ::dup2(cap.handle(), 2);
    const int rc = RemoteControl::runClient(QStringLiteral("ping"), QJsonObject{}, longPath);
    std::fflush(stderr);
    ::dup2(saved, 2);
    ::close(saved);
    cap.seek(0);
    const QString err = QString::fromUtf8(cap.readAll());
    EXPECT_EQ(1, rc);
    EXPECT_TRUE(err.contains(QStringLiteral("at most 107 bytes"))) << err.toStdString();
}

// ANTS-7435 (F358/F206) — the 5 s abort timer is written once, in
// ants::armIdleAbortTimer; the three accept handlers call it.
TEST(SharedSocketListener, Ants7435IdleAbortTimerIsOneHelper) {
    const std::string srcDir = std::string(ANTS_SOURCE_DIR) + "/src/";
    const std::string ci = ants_test::slurpFile(srcDir + "claudeintegration.cpp");
    const std::string rc = ants_test::slurpRemoteControl();
    const std::string hub = ants_test::slurpFile(srcDir + "localsockethub.cpp");
    ASSERT_FALSE(ci.empty());
    ASSERT_FALSE(rc.empty());
    ASSERT_FALSE(hub.empty());
    const std::string body = ants_test::stripComments(ants_test::slurpFunctionBody(
        hub, "QTimer *armIdleAbortTimer(QLocalSocket *socket) {"));
    ASSERT_FALSE(body.empty()) << "armIdleAbortTimer not found";
    EXPECT_NE(body.find("setSingleShot(true)"), std::string::npos);
    EXPECT_NE(body.find("setInterval(kIdleAbortMs)"), std::string::npos);
    EXPECT_NE(body.find("socket->abort()"), std::string::npos);
    EXPECT_EQ(ants_test::countOccurrences(ci, "setInterval(5000)"), 0u);
    EXPECT_EQ(ants_test::countOccurrences(rc, "setInterval(5000)"), 0u);
    EXPECT_EQ(ants_test::countOccurrences(ci, "ants::armIdleAbortTimer("), 2u);
    EXPECT_EQ(ants_test::countOccurrences(rc, "ants::armIdleAbortTimer("), 1u);
}

// Runs `--remote ls` against a raw AF_UNIX listener that reads the request
// line, then hands the connected fd to `answer`. The exit code, or -1 when
// the listener could not be set up.
static int runClientAgainst(const std::function<void(int)> &answer) {
    QTemporaryDir tmp;
    if (!tmp.isValid()) return -1;
    const QByteArray path =
        (tmp.path() + QStringLiteral("/slow.sock")).toUtf8();
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    if (static_cast<size_t>(path.size()) >= sizeof(addr.sun_path)) return -1;
    std::memcpy(addr.sun_path, path.constData(),
                static_cast<size_t>(path.size()));
    const int lfd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (lfd < 0) return -1;
    if (::bind(lfd, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) != 0
        || ::listen(lfd, 1) != 0) {
        ::close(lfd);
        return -1;
    }

    std::thread server([lfd, &answer] {
        // Poll first: a client that never connects must not hang the join.
        pollfd waiting{lfd, POLLIN, 0};
        if (::poll(&waiting, 1, 10000) <= 0) return;
        const int cfd = ::accept(lfd, nullptr, nullptr);
        if (cfd < 0) return;
        char buf[512];
        for (;;) {
            const ssize_t n = ::read(cfd, buf, sizeof(buf));
            if (n <= 0 || std::memchr(buf, '\n', static_cast<size_t>(n))) break;
        }
        answer(cfd);
        ::close(cfd);
    });

    const int rc = RemoteControl::runClient(
        QStringLiteral("ls"), QJsonObject{}, QString::fromUtf8(path));
    server.join();
    ::close(lfd);
    return rc;
}

// The client's chunk wait, lowered for one case.
struct ShortChunkWait {
    const int saved = RemoteControl::s_clientChunkWaitMs;
    ShortChunkWait() { RemoteControl::s_clientChunkWaitMs = 100; }
    ~ShortChunkWait() { RemoteControl::s_clientChunkWaitMs = saved; }
};

TEST(SharedSocketListener, Ants5138SlowFirstByteIsStillReceived) {
    const ShortChunkWait shortWait;
    const int rc = runClientAgainst([](int cfd) {
        std::this_thread::sleep_for(std::chrono::milliseconds(400));
        static const char reply[] = "{\"ok\":true}\n";
        (void)!::write(cfd, reply, sizeof(reply) - 1);
    });
    EXPECT_EQ(rc, 0)
        << "a reply whose first byte took longer than the chunk wait must be "
           "read, not reported as \"no response\"";
}

// ANTS-8092 — a search may be given 30 s (timeout_sec), so the client waits longer.
TEST(SharedSocketListener, Ants8092ClientOutwaitsTheLongestSearch) {
    EXPECT_GT(RemoteControl::s_clientFirstByteWaitMs, 30 * 1000);
    // The wait is the one runClient uses: a reply that starts after it is lost.
    const auto restore = qScopeGuard([was = RemoteControl::s_clientFirstByteWaitMs] {
        RemoteControl::s_clientFirstByteWaitMs = was;
    });
    RemoteControl::s_clientFirstByteWaitMs = 300;
    EXPECT_EQ(runClientAgainst([](int cfd) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1500));
        static const char reply[] = "{\"ok\":true}\n";
        (void)!::send(cfd, reply, sizeof(reply) - 1, MSG_NOSIGNAL);
    }), 1);
}

// ANTS-5138 — a reply that starts and then stalls is not a success.
TEST(SharedSocketListener, Ants5138StalledReplyExitsNonZero) {
    const ShortChunkWait shortWait;
    const int rc = runClientAgainst([](int cfd) {
        static const char part[] = "{\"ok\":true";
        (void)!::write(cfd, part, sizeof(part) - 1);
        // Longer than the client's wait between chunks.
        std::this_thread::sleep_for(std::chrono::milliseconds(600));
    });
    EXPECT_EQ(rc, 1) << "a half-written reply was printed as an answer";
}

// ANTS-8074 — a capped reply plus its envelope is over 1 MiB and is printed.
TEST(SharedSocketListener, Ants8074ClientAcceptsAReplyOverOneMiB) {
    std::fflush(stdout);
    const int saved = ::dup(1);
    const int sink = ::open("/dev/null", O_WRONLY);
    ::dup2(sink, 1);
    const int rc = runClientAgainst([](int cfd) {
        const QByteArray reply = "{\"ok\":true,\"text\":\"" +
                                 QByteArray(1536 * 1024, 'x') + "\"}\n";
        qsizetype off = 0;
        while (off < reply.size()) {
            const ssize_t n = ::send(cfd, reply.constData() + off,
                                     static_cast<size_t>(reply.size() - off), MSG_NOSIGNAL);
            if (n <= 0) break;
            off += n;
        }
    });
    std::fflush(stdout);
    ::dup2(saved, 1);
    ::close(saved);
    ::close(sink);
    EXPECT_EQ(rc, 0);
}

// ANTS-8074 — the probe and the listen are one turn: while another process
// holds it, acquire takes nothing.
TEST(SharedSocketListener, Ants8074AcquireWaitsItsTurn) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString path = tmp.filePath(QStringLiteral("turn.sock"));
    QLockFile other(path + QStringLiteral(".lock"));
    ASSERT_TRUE(other.lock());
    EXPECT_EQ(ants::LocalSocketHub::instance().acquire(path), nullptr);
    other.unlock();
    EXPECT_NE(ants::LocalSocketHub::instance().acquire(path), nullptr);
}

// ANTS-8080 — a live server with a full queue of waiting connections does not
// answer in time, and keeps its socket.
TEST(SharedSocketListener, Ants8080ABusyServerKeepsItsSocket) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString path = tmp.filePath(QStringLiteral("busy.sock"));
    const QByteArray name = QFile::encodeName(path);
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    ASSERT_LT(static_cast<size_t>(name.size()), sizeof(addr.sun_path));
    std::memcpy(addr.sun_path, name.constData(), static_cast<size_t>(name.size()));
    auto *sa = reinterpret_cast<sockaddr *>(&addr);
    const int busy = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    ASSERT_EQ(::bind(busy, sa, sizeof(addr)), 0);
    ASSERT_EQ(::listen(busy, 0), 0);
    std::vector<int> waiting;
    bool full = false;
    while (!full && waiting.size() < 16) {
        waiting.push_back(::socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0));
        full = ::connect(waiting.back(), sa, sizeof(addr)) != 0;
    }
    ASSERT_TRUE(full) << "setup: the queue took every connection";
    EXPECT_EQ(ants::LocalSocketHub::instance().acquire(path), nullptr);
    EXPECT_TRUE(QFile::exists(path)) << "a live server's socket was removed";
    for (int fd : waiting) ::close(fd);
    ::close(busy);
    // Now nobody listens: the path is free to take.
    EXPECT_NE(ants::LocalSocketHub::instance().acquire(path), nullptr);
}

// ANTS-8080 — half a reply, then a close, is no answer from the server.
TEST(SharedSocketListener, Ants8080ACutReplyExitsOne) {
    const int rc = runClientAgainst([](int cfd) {
        static const char part[] = "{\"ok\":tr";
        (void)!::write(cfd, part, sizeof(part) - 1);
    });
    EXPECT_EQ(rc, 1);
}
