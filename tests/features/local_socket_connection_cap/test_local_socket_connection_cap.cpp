// ANTS-5089 / ANTS-5093 — the Claude hook, MCP and remote-control sockets
// cap concurrent connections.
//
// Behavioural: live servers in a throwaway directory, driven by real
// clients. See tests/features/local_socket_connection_cap/spec.md.

#include <gtest/gtest.h>

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalSocket>
#include <QTemporaryDir>

#include <cstring>
#include <memory>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <vector>

#include "../../_support/xdg_guard.h"
#include "claudeintegration.h"
#include "localsockethub.h"
#include "remotecontrol.h"

namespace {

void pump(int ms) {
    QElapsedTimer clock;
    clock.start();
    while (clock.elapsed() < ms)
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
}

std::unique_ptr<QLocalSocket> connectIdle(const QString &path) {
    auto s = std::make_unique<QLocalSocket>();
    s->connectToServer(path);
    s->waitForConnected(2000);
    return s;
}

// Open the cap's worth of idle clients, then one more. Returns the
// clients; the last is the one past the cap.
std::vector<std::unique_ptr<QLocalSocket>> fillPastCap(const QString &path) {
    std::vector<std::unique_ptr<QLocalSocket>> clients;
    for (int i = 0; i < ants::kMaxLiveConnections; ++i) {
        clients.push_back(connectIdle(path));
        pump(2);
    }
    pump(100);
    clients.push_back(connectIdle(path));
    // The refusal drops it: stop as soon as it does, within the spec's second.
    QElapsedTimer window;
    window.start();
    while (clients.back()->state() == QLocalSocket::ConnectedState && window.elapsed() < 1000)
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
    return clients;
}

bool connected(const QLocalSocket &s) {
    return s.state() == QLocalSocket::ConnectedState;
}

}  // namespace

// INV-2
TEST(LocalSocketConnectionCap, Inv2HookRefusesPastCap) {
    QTemporaryDir dir;
    ClaudeIntegration ci;
    const QString path = dir.path() + QStringLiteral("/hook.sock");
    ASSERT_TRUE(ci.startHookServer(path));
    auto clients = fillPastCap(path);
    EXPECT_TRUE(connected(*clients.front())) << "INV-2: an admitted client was dropped";
    EXPECT_FALSE(connected(*clients.back())) << "INV-2: the client past the cap was admitted";
}

// INV-1 and INV-3, on one filled server.
TEST(LocalSocketConnectionCap, Inv3SlotFreesWhenAConnectionCloses) {
    QTemporaryDir dir;
    ClaudeIntegration ci;
    const QString path = dir.path() + QStringLiteral("/mcp.sock");
    ASSERT_TRUE(ci.startMcpServer(path));
    auto clients = fillPastCap(path);
    EXPECT_TRUE(connected(*clients.front())) << "INV-1: an admitted client was dropped";
    ASSERT_FALSE(connected(*clients.back())) << "INV-1: the client past the cap was admitted";
    clients.front()->disconnectFromServer();
    pump(300);
    auto late = connectIdle(path);
    pump(1000);
    EXPECT_TRUE(connected(*late)) << "INV-3: a freed slot was not reused";
}

// INV-4
TEST(LocalSocketConnectionCap, Inv4RemoteControlRefusesPastCap) {
    QTemporaryDir dir;
    const QString path = dir.path() + QStringLiteral("/rc.sock");
    RemoteControl rc(nullptr);
    bool started = false;
    {
        ants_test::XdgGuard envGuard;
        envGuard.setEnv("ANTS_REMOTE_SOCKET", path.toLocal8Bit());
        started = rc.start();
    }
    ASSERT_TRUE(started);
    auto clients = fillPastCap(path);
    EXPECT_TRUE(connected(*clients.front())) << "INV-4: an admitted client was dropped";
    EXPECT_FALSE(connected(*clients.back())) << "INV-4: the client past the cap was admitted";
}

// INV-5 (ANTS-6626)
TEST(LocalSocketConnectionCap, Inv5McpOverCapRequestIsAnswered) {
    QTemporaryDir dir;
    ClaudeIntegration ci;
    const QString path = dir.path() + QStringLiteral("/mcp.sock");
    ASSERT_TRUE(ci.startMcpServer(path));
    auto client = connectIdle(path);
    ASSERT_TRUE(connected(*client));
    // 300 KiB with no newline: past the 256 KiB cap before a request ends.
    client->write(QByteArray(300 * 1024, 'x'));
    QByteArray reply;
    QElapsedTimer clock;
    clock.start();
    while (!reply.endsWith('\n') && clock.elapsed() < 5000) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        reply += client->readAll();
        if (!connected(*client) && client->bytesAvailable() == 0) break;
    }
    const QJsonObject error = QJsonDocument::fromJson(reply).object()
                                  .value(QStringLiteral("error")).toObject();
    EXPECT_EQ(error.value(QStringLiteral("code")).toInt(), -32600)
        << "INV-5: no JSON-RPC error before the close: " << reply.left(200).toStdString();
    EXPECT_TRUE(error.value(QStringLiteral("message")).toString().contains(QStringLiteral("256 KiB")));
}

// INV-6 (ANTS-8080)
TEST(LocalSocketConnectionCap, Inv6AReplyNobodyReadsIsDropped) {
    QTemporaryDir dir;
    ClaudeIntegration ci;
    const QString path = dir.path() + QStringLiteral("/mcp.sock");
    ASSERT_TRUE(ci.startMcpServer(path));
    // A reply several times the kernel's socket buffer.
    ci.registerToolProvider(QStringLiteral("audit_poll"), mcp::CallerCwdContract::Required,
        ClaudeIntegration::ToolHandler([](const QJsonObject &) {
            return QStringLiteral("{\"ok\":true,\"text\":\"%1\"}")
                .arg(QString(900 * 1024, QLatin1Char('x')));
        }));
    // A raw client: QLocalSocket would read the reply into its own buffer.
    const QByteArray name = path.toUtf8();
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    ASSERT_LT(static_cast<size_t>(name.size()), sizeof(addr.sun_path));
    std::memcpy(addr.sun_path, name.constData(), static_cast<size_t>(name.size()));
    const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    ASSERT_EQ(::connect(fd, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)), 0);
    const QByteArray ask =
        "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"tools/call\",\"params\":{\"name\":"
        "\"audit_poll\",\"arguments\":{\"caller_cwd\":\"/\",\"job_id\":\"x\"}}}\n";
    ASSERT_EQ(::write(fd, ask.constData(), static_cast<size_t>(ask.size())), ask.size());
    const auto held = [&ci] { return !ci.findChildren<QLocalSocket *>().isEmpty(); };
    pump(1000);
    ASSERT_TRUE(held()) << "setup: the reply fits the kernel's buffer";
    for (int i = 0; i < 100 && held(); ++i) pump(100);
    EXPECT_FALSE(held()) << "the server waits for ever on a client that does not read";
    ::close(fd);
}
