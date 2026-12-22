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

#include <memory>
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

// INV-1
TEST(LocalSocketConnectionCap, Inv1McpRefusesPastCap) {
    QTemporaryDir dir;
    ClaudeIntegration ci;
    const QString path = dir.path() + QStringLiteral("/mcp.sock");
    ASSERT_TRUE(ci.startMcpServer(path));
    auto clients = fillPastCap(path);
    EXPECT_TRUE(connected(*clients.front())) << "INV-1: an admitted client was dropped";
    EXPECT_FALSE(connected(*clients.back())) << "INV-1: the client past the cap was admitted";
}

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

// INV-3
TEST(LocalSocketConnectionCap, Inv3SlotFreesWhenAConnectionCloses) {
    QTemporaryDir dir;
    ClaudeIntegration ci;
    const QString path = dir.path() + QStringLiteral("/mcp.sock");
    ASSERT_TRUE(ci.startMcpServer(path));
    auto clients = fillPastCap(path);
    ASSERT_FALSE(connected(*clients.back())) << "precondition: INV-1 holds";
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
