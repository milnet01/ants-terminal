// ANTS-2132 — the MCP dispatcher runs eligible verbs off the GUI thread.
//
// Behavioural, not a source scrape. Every other test around this change reads
// mainwindow.cpp for a factory spelling, and a scrape cannot tell whether a
// verb ACTUALLY leaves the GUI thread — which is the entire claim. This drives
// a live ClaudeIntegration over a real MCP socket and observes the threads.
//
// See docs/specs/ANTS-2132-async-mcp-dispatch.md.

#include <gtest/gtest.h>

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalSocket>
#include <QMutex>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>

#include <atomic>
#include <functional>
#include <memory>
#include <optional>
#include <thread>
#include <vector>

#include "../../_support/xdg_guard.h"
#include "../../_support/testfiles.h"
#include "claudeintegration.h"
#include "guithread.h"
#include "localsockethub.h"
#include "remotecontrol.h"
#include "roadmapstore.h"
#include "rootprovider.h"

// ANTS-5098 — the root resolver lives in remotecontrol_internal.h, which only
// the RemoteControl TUs may include (RcTuSplit INV-5); declared here the way
// remotecontrol.cpp declares it.
namespace rcdetail {
QString resolveRootCanonical(const ants::RootProvider *roots);
QString resolveRootCanonical(const ants::RootProvider *roots, const QJsonObject &req);
}  // namespace rcdetail

using Lane = ClaudeIntegration::DispatchLane;

namespace {

// One tools/call request. The ANTS-1520 fall-through default is Required, so
// an unlisted probe name is classified Required and the dispatcher refuses it
// without a caller_cwd. Supply one.
QByteArray toolsCall(const QString &verb, const QString &callerCwd) {
    QJsonObject args;
    args["caller_cwd"] = callerCwd;
    QJsonObject params;
    params["name"]      = verb;
    params["arguments"] = args;
    QJsonObject req;
    req["jsonrpc"] = "2.0";
    req["id"]      = 1;
    req["method"]  = "tools/call";
    req["params"]  = params;
    // ANTS-5089 — the MCP socket frames one request per line.
    return QJsonDocument(req).toJson(QJsonDocument::Compact) + '\n';
}

// Drive one tools/call over the MCP socket, pumping the GUI thread's event
// loop while waiting. Returns the raw reply, or empty on timeout.
QByteArray callVerb(const QString &sockPath, const QString &verb,
                    const QString &callerCwd, int timeoutMs = 8000) {
    QLocalSocket client;
    client.connectToServer(sockPath);
    if (!client.waitForConnected(2000)) return {};

    client.write(toolsCall(verb, callerCwd));
    client.flush();

    QByteArray reply;
    QElapsedTimer clock;
    clock.start();
    while (!reply.endsWith('\n') && clock.elapsed() < timeoutMs) {
        // AllEvents so queued cross-thread invocations are delivered — that
        // is how the worker's result gets back here.
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        reply += client.readAll();
    }
    return reply;
}

// A ClaudeIntegration with a live MCP socket in a throwaway directory.
struct Harness {
    QTemporaryDir dir;
    ClaudeIntegration ci;
    QString sockPath;

    Harness() {
        sockPath = dir.path() + QStringLiteral("/mcp.sock");
    }
    bool start() { return ci.startMcpServer(sockPath); }
};

// Send one remote-control request, pumping the GUI thread's event loop while
// waiting. Returns the raw reply line, or empty on timeout.
QByteArray callRemote(const QString &sockPath, const QJsonObject &req,
                      int timeoutMs = 8000) {
    QLocalSocket client;
    client.connectToServer(sockPath);
    if (!client.waitForConnected(2000)) return {};
    client.write(QJsonDocument(req).toJson(QJsonDocument::Compact) + '\n');
    client.flush();

    QByteArray reply;
    QElapsedTimer clock;
    clock.start();
    while (!reply.endsWith('\n') && clock.elapsed() < timeoutMs) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        reply += client.readAll();
    }
    return reply;
}

QJsonObject gitStateRequest(const QString &callerCwd) {
    QJsonObject req;
    req["cmd"]        = QStringLiteral("git-state");
    req["caller_cwd"] = callerCwd;
    return req;
}

// Bind a bare RemoteControl, with no MainWindow, at `sockPath`. start() takes
// its path from ANTS_REMOTE_SOCKET, so set it for the call and put it back.
bool startRemoteControlAt(RemoteControl &rc, const QString &sockPath) {
    ants_test::XdgGuard envGuard;
    envGuard.setEnv("ANTS_REMOTE_SOCKET", sockPath.toLocal8Bit());
    return rc.start();
}

}  // namespace

// INV-1 — an eligible verb does not run on the GUI thread, and the GUI thread
// keeps processing events while it runs.
//
// The timer is the discriminator. Before this change the readyRead handler ran
// the verb inline, so nothing else on that thread could run for its whole
// duration and a 10 ms timer could not fire. If the join ever comes back, this
// count collapses toward zero.
TEST(McpAsyncDispatch, Inv1EligibleVerbLeavesTheGuiThreadAndItKeepsPainting) {
    Harness h;
    ASSERT_TRUE(h.dir.isValid());
    ASSERT_TRUE(h.start()) << "MCP server did not bind";

    QThread *const guiThread = QThread::currentThread();
    std::atomic<QThread *> ranOn{nullptr};

    h.ci.registerToolProvider(
        QStringLiteral("ants_async_probe"),
        ClaudeIntegration::CallerCwdContract::Required,
        ClaudeIntegration::OffThreadHandler{[&ranOn](const QJsonObject &) -> QString {
            ranOn.store(QThread::currentThread());
            QThread::msleep(200);
            return QStringLiteral("{\"ok\":true}");
        }});

    std::atomic<int> ticks{0};
    QTimer heartbeat;
    heartbeat.setInterval(10);
    QObject::connect(&heartbeat, &QTimer::timeout, [&ticks]() { ++ticks; });
    heartbeat.start();

    const QByteArray reply = callVerb(h.sockPath,
                                      QStringLiteral("ants_async_probe"),
                                      h.dir.path());
    heartbeat.stop();

    ASSERT_FALSE(reply.isEmpty()) << "no reply from the dispatcher";
    EXPECT_TRUE(reply.contains("\"result\""))
        << "expected a JSON-RPC result, got: " << reply.constData();

    ASSERT_NE(ranOn.load(), nullptr) << "the handler never ran";
    EXPECT_NE(ranOn.load(), guiThread)
        << "the verb ran on the GUI thread — dispatch is still synchronous";
    // ~20 ticks are available across a 200 ms verb; require a clear margin
    // over the one-or-two a blocked thread could still post.
    EXPECT_GT(ticks.load(), 5)
        << "the GUI thread was not processing events while the verb ran "
           "(ticks=" << ticks.load() << ")";
}

// INV-4 — a TabSpecific verb reads live terminal state through MainWindow and
// must stay on the GUI thread, however it was registered.
TEST(McpAsyncDispatch, Inv4TabSpecificStaysOnTheGuiThread) {
    Harness h;
    ASSERT_TRUE(h.dir.isValid());
    ASSERT_TRUE(h.start());

    QThread *const guiThread = QThread::currentThread();
    std::atomic<QThread *> ranOn{nullptr};

    // get_text is TabSpecific in the ANTS-1404 contract table, so the
    // registration must match it or registerToolProvider refuses the drift.
    h.ci.registerToolProvider(
        QStringLiteral("get_text"),
        ClaudeIntegration::CallerCwdContract::TabSpecific,
        ClaudeIntegration::OffThreadHandler{[&ranOn](const QJsonObject &) -> QString {
            ranOn.store(QThread::currentThread());
            return QStringLiteral("{\"ok\":true}");
        }});

    ASSERT_FALSE(callVerb(h.sockPath, QStringLiteral("get_text"),
                             h.dir.path()).isEmpty());
    ASSERT_NE(ranOn.load(), nullptr);
    EXPECT_EQ(ranOn.load(), guiThread)
        << "a TabSpecific verb was dispatched off the GUI thread; it reads "
           "widget state and would be racing the GUI";
}

// INV-5 — a handler registered through the bare ToolHandler overload is never
// dispatched off the GUI thread. Hand-written lambdas that capture MainWindow
// use it; one wrapped as OffThreadHandler{…} takes the off-thread overload (ANTS-4682).
TEST(McpAsyncDispatch, Inv5BareToolHandlerStaysOnTheGuiThread) {
    Harness h;
    ASSERT_TRUE(h.dir.isValid());
    ASSERT_TRUE(h.start());

    QThread *const guiThread = QThread::currentThread();
    std::atomic<QThread *> ranOn{nullptr};

    h.ci.registerToolProvider(
        QStringLiteral("ants_inline_probe"),
        ClaudeIntegration::CallerCwdContract::Required,
        ClaudeIntegration::ToolHandler{[&ranOn](const QJsonObject &) -> QString {
            ranOn.store(QThread::currentThread());
            return QStringLiteral("{\"ok\":true}");
        }});

    ASSERT_FALSE(
        callVerb(h.sockPath, QStringLiteral("ants_inline_probe"),
                 h.dir.path()).isEmpty());
    ASSERT_NE(ranOn.load(), nullptr);
    EXPECT_EQ(ranOn.load(), guiThread)
        << "an inline-lambda handler was dispatched off the GUI thread";
}

// INV-2 — off-thread verbs execute one at a time. One worker, not one per
// call, so no pair of off-thread verbs begins to overlap.
TEST(McpAsyncDispatch, Inv2OffThreadVerbsDoNotOverlap) {
    Harness h;
    ASSERT_TRUE(h.dir.isValid());
    ASSERT_TRUE(h.start());

    std::atomic<int> concurrent{0};
    std::atomic<int> maxConcurrent{0};
    std::atomic<int> completed{0};

    h.ci.registerToolProvider(
        QStringLiteral("ants_async_probe"),
        ClaudeIntegration::CallerCwdContract::Required,
        ClaudeIntegration::OffThreadHandler{
            [&](const QJsonObject &) -> QString {
                const int now = ++concurrent;
                int seen = maxConcurrent.load();
                while (now > seen && !maxConcurrent.compare_exchange_weak(seen, now)) {}
                QThread::msleep(60);
                --concurrent;
                ++completed;
                return QStringLiteral("{\"ok\":true}");
            }});

    // Three clients in flight at once, so the requests genuinely queue.
    QLocalSocket a, b, c;
    QLocalSocket *socks[] = {&a, &b, &c};
    for (QLocalSocket *s : socks) {
        s->connectToServer(h.sockPath);
        ASSERT_TRUE(s->waitForConnected(2000));
        QJsonObject params;
        params["name"]      = QStringLiteral("ants_async_probe");
        QJsonObject cargs;
        cargs["caller_cwd"] = h.dir.path();
        params["arguments"] = cargs;
        QJsonObject req;
        req["jsonrpc"] = "2.0";
        req["id"]      = 1;
        req["method"]  = "tools/call";
        req["params"]  = params;
        s->write(QJsonDocument(req).toJson(QJsonDocument::Compact) + '\n');
        s->flush();
    }

    QElapsedTimer clock;
    clock.start();
    while (completed.load() < 3 && clock.elapsed() < 10000)
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);

    EXPECT_EQ(completed.load(), 3) << "not every queued verb ran";
    EXPECT_EQ(maxConcurrent.load(), 1)
        << "two off-thread verbs overlapped; the dispatcher is not "
           "serialising them onto one worker";
}

// INV-12 — with a poster installed, a socket route whose MCP twin runs off the
// GUI thread runs on the dispatch worker, and the GUI thread keeps processing
// events while it runs. The poster's wrapper records the job's thread and
// sleeps, so a route still dispatched inline never reaches it and no tick
// lands.
TEST(McpAsyncDispatch, Inv12SocketWorkerRouteRunsOnTheDispatchWorker) {
    // Declared before the harness: a job still queued when the test ends runs
    // inside ~ClaudeIntegration's join and must not touch a destroyed local.
    std::atomic<QThread *> jobRanOn{nullptr};
    std::atomic<int> ticks{0};
    QTemporaryDir rcDir;
    ASSERT_TRUE(rcDir.isValid());
    RemoteControl rc(nullptr);
    Harness h;
    ASSERT_TRUE(h.dir.isValid());

    rc.setDispatchWorkerPoster([&h, &jobRanOn](std::function<void()> job) {
        return h.ci.postWorkerJob([&jobRanOn, job = std::move(job)]() {
            jobRanOn.store(QThread::currentThread());
            QThread::msleep(200);
            job();
        });
    });
    const QString sockPath = rcDir.path() + QStringLiteral("/rc.sock");
    ASSERT_TRUE(startRemoteControlAt(rc, sockPath))
        << "remote-control socket did not bind";

    QTimer heartbeat;
    heartbeat.setInterval(10);
    QObject::connect(&heartbeat, &QTimer::timeout, [&ticks]() { ++ticks; });
    heartbeat.start();
    const QByteArray reply = callRemote(sockPath, gitStateRequest(h.dir.path()));
    heartbeat.stop();

    ASSERT_FALSE(reply.isEmpty()) << "no reply from the remote-control socket";
    ASSERT_NE(jobRanOn.load(), nullptr)
        << "git-state ran inline on the GUI thread: the poster was never called";
    EXPECT_NE(jobRanOn.load(), QThread::currentThread())
        << "the socket route's job ran on the GUI thread";
    EXPECT_GT(ticks.load(), 5)
        << "the GUI thread was not processing events while the socket route "
           "ran (ticks=" << ticks.load() << ")";
}

// INV-14 — a socket request to a worker route that finds the shared queue full
// is refused at once with dispatch_queue_full. One held MCP call plus direct
// postWorkerJob calls fill the cap, so the socket and MCP provably share it.
TEST(McpAsyncDispatch, Inv14SocketWorkerRouteRefusedWhenQueueFull) {
    std::atomic<bool> holding{false};
    std::atomic<bool> release{false};
    std::atomic<int> fillersRan{0};
    QTemporaryDir rcDir;
    ASSERT_TRUE(rcDir.isValid());
    RemoteControl rc(nullptr);
    Harness h;
    ASSERT_TRUE(h.dir.isValid());
    ASSERT_TRUE(h.start());
    // Every exit path lets the held job finish, or ~ClaudeIntegration's join
    // would wait for it forever.
    const auto releaseOnExit = qScopeGuard([&release]() { release.store(true); });

    h.ci.registerToolProvider(
        QStringLiteral("ants_hold_probe"),
        ClaudeIntegration::CallerCwdContract::Required,
        ClaudeIntegration::OffThreadHandler{
            [&holding, &release](const QJsonObject &) -> QString {
                holding.store(true);
                while (!release.load()) QThread::msleep(5);
                return QStringLiteral("{\"ok\":true}");
            }});
    rc.setDispatchWorkerPoster([&h](std::function<void()> job) {
        return h.ci.postWorkerJob(std::move(job));
    });
    const QString sockPath = rcDir.path() + QStringLiteral("/rc.sock");
    ASSERT_TRUE(startRemoteControlAt(rc, sockPath));

    // Job 1: an MCP call that holds the worker.
    QLocalSocket mcp;
    mcp.connectToServer(h.sockPath);
    ASSERT_TRUE(mcp.waitForConnected(2000));
    mcp.write(toolsCall(QStringLiteral("ants_hold_probe"), h.dir.path()));
    mcp.flush();
    QElapsedTimer clock;
    clock.start();
    while (!holding.load() && clock.elapsed() < 5000)
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
    ASSERT_TRUE(holding.load()) << "setup: the held MCP call never started";

    // Jobs 2..64: the rest of the cap, which counts the executing job.
    for (int i = 1; i < 64; ++i) {
        ASSERT_TRUE(h.ci.postWorkerJob([&fillersRan]() { ++fillersRan; }))
            << "setup: job " << i + 1 << " was refused below the cap";
    }

    // The worker is still held here, so a reply at all proves the refusal did
    // not wait for it.
    const QByteArray reply =
        callRemote(sockPath, gitStateRequest(h.dir.path()), 3000);
    EXPECT_TRUE(reply.contains("\"dispatch_queue_full\""))
        << "expected an immediate dispatch_queue_full refusal while the worker "
           "is held; got: "
        << (reply.isEmpty() ? QByteArray("<no reply>") : reply).constData();

    release.store(true);
    clock.restart();
    while (fillersRan.load() < 63 && clock.elapsed() < 5000)
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
    EXPECT_EQ(fillersRan.load(), 63) << "a job accepted below the cap never ran";
}

// INV-15 — a DeferredToolHandler's first reply writes exactly one JSON-RPC
// reply through finishToolDispatch, and the GUI thread is not blocked before
// it. The handler replies twice from a timer. The reply-line count cannot show
// the second, because the first disconnects, but a second recordDispatch adds
// a second trace entry.
TEST(McpAsyncDispatch, Inv15DeferredReplyIsWrittenOnceWithoutBlocking) {
    std::atomic<int> ticks{0};
    Harness h;
    ASSERT_TRUE(h.dir.isValid());
    ASSERT_TRUE(h.start());

    h.ci.registerToolProvider(
        QStringLiteral("ants_deferred_probe"),
        ClaudeIntegration::CallerCwdContract::Required,
        ClaudeIntegration::DeferredToolHandler{
            [](const QJsonObject &, const std::function<void(QString)> &reply) {
                QTimer::singleShot(200, [reply]() {
                    reply(QStringLiteral("{\"ok\":true,\"reply\":\"first\"}"));
                    reply(QStringLiteral("{\"ok\":true,\"reply\":\"second\"}"));
                });
            }});
    const int tracesBefore = h.ci.mcpTraceSizeForTest();

    QTimer heartbeat;
    heartbeat.setInterval(10);
    QObject::connect(&heartbeat, &QTimer::timeout, [&ticks]() { ++ticks; });
    heartbeat.start();
    const QByteArray reply = callVerb(h.sockPath,
                                      QStringLiteral("ants_deferred_probe"),
                                      h.dir.path());
    heartbeat.stop();
    // Give an unlatched second reply time to reach recordDispatch.
    QElapsedTimer settle;
    settle.start();
    while (settle.elapsed() < 200)
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);

    ASSERT_FALSE(reply.isEmpty()) << "no reply from the deferred verb";
    EXPECT_TRUE(reply.contains("first")) << reply.constData();
    EXPECT_FALSE(reply.contains("second")) << reply.constData();
    EXPECT_EQ(h.ci.mcpTraceSizeForTest(), tracesBefore + 1)
        << "reply is not latched: a second call reached recordDispatch";
    EXPECT_GT(ticks.load(), 5)
        << "the GUI thread was blocked before the deferred reply (ticks="
        << ticks.load() << ")";
}

// INV-15 — a client's notifications/cancelled ends the deferred call it names,
// once and unanswered, and the verb's late reply says it reached nobody. The
// same id on another channel is another client's call and goes on.
TEST(McpAsyncDispatch, Inv15ACancelledDeferredCallIsEndedUnanswered) {
    Harness h;
    ASSERT_TRUE(h.dir.isValid());
    std::vector<std::function<bool(QString)>> held;
    h.ci.registerToolProvider(
        QStringLiteral("ants_cancel_probe"),
        ClaudeIntegration::CallerCwdContract::Required,
        ClaudeIntegration::DeferredToolHandler{
            [&held](const QJsonObject &, const std::function<bool(QString)> &reply) {
                held.push_back(reply);
            }});
    struct Client {
        QByteArray lines;
        int ended = 0;
        McpReplyChannel out{[this](const QByteArray &l) { lines += l; ++ended; },
                            [this] { ++ended; }, [] { return true; }};
    } mine, other;
    const QByteArray call = toolsCall(QStringLiteral("ants_cancel_probe"), h.dir.path());
    h.ci.handleMcpLine(call, &mine.out);
    h.ci.handleMcpLine(call, &other.out);
    ASSERT_EQ(held.size(), 2u);
    const int tracesBefore = h.ci.mcpTraceSizeForTest();

    h.ci.handleMcpLine(R"({"jsonrpc":"2.0","method":"notifications/cancelled","params":{"requestId":9}})",
                       &mine.out);
    EXPECT_EQ(mine.ended, 1) << "an unknown id ends only the notification";
    h.ci.handleMcpLine(R"({"jsonrpc":"2.0","method":"notifications/cancelled","params":{"requestId":1}})",
                       &mine.out);
    EXPECT_EQ(mine.ended, 3) << "the notification and the call it names";

    EXPECT_FALSE(held.at(0)(QStringLiteral("{\"ok\":true}")));
    EXPECT_EQ(h.ci.mcpTraceSizeForTest(), tracesBefore + 1) << "the cancelled call is on record";
    EXPECT_TRUE(held.at(1)(QStringLiteral("{\"ok\":true}")));
    EXPECT_TRUE(mine.lines.isEmpty()) << mine.lines.constData();
    EXPECT_EQ(mine.ended, 3);
    EXPECT_TRUE(other.lines.contains("result")) << other.lines.constData();
    EXPECT_EQ(other.ended, 1);
}

// INV-17 — destroying one ClaudeIntegration refuses onGuiThread marshals from
// its own worker only. File → New Window builds a second MainWindow with its
// own ClaudeIntegration and deletes it on close; the first window's
// off-thread verbs must still be served afterwards (ANTS-5142).
TEST(McpAsyncDispatch, Inv17DestroyingOneInstanceRefusesOnlyItsOwnWorker) {
    const auto registerMarshalProbe = [](ClaudeIntegration &ci) {
        ci.registerToolProvider(
            QStringLiteral("ants_marshal_probe"),
            ClaudeIntegration::CallerCwdContract::Required,
            ClaudeIntegration::OffThreadHandler{[](const QJsonObject &) -> QString {
                const std::optional<int> v = ants::onGuiThread([]() { return 1; });
                return v ? QStringLiteral("{\"ok\":true,\"marshal\":\"served-4217\"}")
                         : QStringLiteral("{\"ok\":false,\"code\":\"marshal_refused\"}");
            }});
    };

    Harness first;
    ASSERT_TRUE(first.dir.isValid());
    ASSERT_TRUE(first.start());
    registerMarshalProbe(first.ci);
    auto second = std::make_unique<Harness>();
    ASSERT_TRUE(second->dir.isValid());
    ASSERT_TRUE(second->start());
    registerMarshalProbe(second->ci);

    // Start the second instance's worker, so its teardown has one to refuse.
    ASSERT_TRUE(callVerb(second->sockPath, QStringLiteral("ants_marshal_probe"),
                         second->dir.path()).contains("served-4217"))
        << "setup: the second instance did not serve a marshal";
    ASSERT_TRUE(callVerb(first.sockPath, QStringLiteral("ants_marshal_probe"),
                         first.dir.path()).contains("served-4217"))
        << "setup: the first instance refused a marshal before anything was "
           "destroyed";

    second.reset();

    const QByteArray after = callVerb(first.sockPath,
                                      QStringLiteral("ants_marshal_probe"),
                                      first.dir.path());
    EXPECT_TRUE(after.contains("served-4217"))
        << "destroying the second ClaudeIntegration refused the first's "
           "marshals; got: " << after.constData();
}

// INV-18 (ANTS-5072) — for a call whose handler ran on the dispatch worker, the
// reply transforms run there too; a bare ToolHandler verb runs them on the GUI
// thread. The seam is reset before each call, so a transform that never went
// through transformReply leaves it null and fails the equality.
TEST(McpAsyncDispatch, Inv18ReplyTransformsRunWhereTheHandlerRan) {
    Harness h;
    ASSERT_TRUE(h.dir.isValid());
    ASSERT_TRUE(h.start());

    std::atomic<QThread *> handlerThread{nullptr};
    h.ci.registerToolProvider(
        QStringLiteral("ants_async_probe"),
        ClaudeIntegration::CallerCwdContract::Required,
        ClaudeIntegration::OffThreadHandler{[&handlerThread](const QJsonObject &) -> QString {
            handlerThread.store(QThread::currentThread());
            return QStringLiteral("{\"ok\":true}");
        }});
    h.ci.registerToolProvider(
        QStringLiteral("ants_inline_probe"),
        ClaudeIntegration::CallerCwdContract::Required,
        ClaudeIntegration::ToolHandler{[](const QJsonObject &) -> QString {
            return QStringLiteral("{\"ok\":true}");
        }});

    ClaudeIntegration::resetReplyTransformThreadForTest();
    ASSERT_FALSE(callVerb(h.sockPath, QStringLiteral("ants_async_probe"),
                          h.dir.path()).isEmpty());
    ASSERT_NE(handlerThread.load(), nullptr) << "the handler never ran";
    ASSERT_NE(handlerThread.load(), QThread::currentThread())
        << "setup: the OffThreadHandler verb ran on the GUI thread";
    EXPECT_EQ(ClaudeIntegration::lastReplyTransformThreadForTest(),
              handlerThread.load())
        << "the reply transforms of an off-thread verb did not run on the "
           "worker that ran its handler";

    ClaudeIntegration::resetReplyTransformThreadForTest();
    ASSERT_FALSE(callVerb(h.sockPath, QStringLiteral("ants_inline_probe"),
                          h.dir.path()).isEmpty());
    EXPECT_EQ(ClaudeIntegration::lastReplyTransformThreadForTest(),
              QThread::currentThread())
        << "a bare ToolHandler verb's reply transforms did not run on the GUI "
           "thread";
}

// INV-18 (ANTS-5072, ANTS-4659) — an off-thread verb is refused for an
// undeclared argument like any other, before it reaches the worker. The keys
// read m_toolParamKeys, which only tools/list fills, so the dispatcher
// computes them on the GUI thread. The probe takes a listed verb's name so
// the list declares its parameters.
TEST(McpAsyncDispatch, Inv18OffThreadVerbRefusesAnUndeclaredArgument) {
    Harness h;
    ASSERT_TRUE(h.dir.isValid());
    ASSERT_TRUE(h.start());

    std::atomic<QThread *> handlerThread{nullptr};
    h.ci.registerToolProvider(
        QStringLiteral("git_state"),
        ClaudeIntegration::CallerCwdContract::Required,
        ClaudeIntegration::OffThreadHandler{[&handlerThread](const QJsonObject &) -> QString {
            handlerThread.store(QThread::currentThread());
            return QStringLiteral("{\"ok\":true}");
        }});

    QJsonObject list;
    list["jsonrpc"] = "2.0";
    list["id"]      = 1;
    list["method"]  = "tools/list";
    ASSERT_TRUE(callRemote(h.sockPath, list).contains("\"git_state\""))
        << "setup: tools/list does not declare git_state";

    QJsonObject args;
    args["caller_cwd"]     = h.dir.path();
    args["ants_bogus_arg"] = 1;
    QJsonObject params;
    params["name"]      = "git_state";
    params["arguments"] = args;
    QJsonObject call;
    call["jsonrpc"] = "2.0";
    call["id"]      = 2;
    call["method"]  = "tools/call";
    call["params"]  = params;
    const QByteArray reply = callRemote(h.sockPath, call);

    EXPECT_EQ(handlerThread.load(), nullptr)
        << "the verb ran although an argument was undeclared";
    EXPECT_TRUE(reply.contains("bad_args") && reply.contains("ants_bogus_arg"))
        << "an off-thread verb's call was not refused; got: "
        << reply.constData();

    // Control: the same call without the argument runs, off the GUI thread.
    args.remove("ants_bogus_arg");
    params["arguments"] = args;
    call["params"]      = params;
    callRemote(h.sockPath, call);
    ASSERT_NE(handlerThread.load(), nullptr) << "the handler never ran";
    EXPECT_NE(handlerThread.load(), QThread::currentThread())
        << "the OffThreadHandler verb ran on the GUI thread";
}

// INV-14 (ANTS-5090) — a dispatch_queue_full refusal is not stored in the
// idempotent-read cache. The probe takes last_audit_summary's name, a cached
// verb, so a stored refusal would answer the call made after the queue drains.
TEST(McpAsyncDispatch, Inv14QueueFullRefusalIsNotCached) {
    std::atomic<bool> holding{false};
    std::atomic<bool> release{false};
    std::atomic<int> fillersRan{0};
    std::atomic<int> summaryRan{0};
    Harness h;
    ASSERT_TRUE(h.dir.isValid());
    ASSERT_TRUE(h.start());
    // Every exit path lets the held job finish, or ~ClaudeIntegration's join
    // would wait for it forever.
    const auto releaseOnExit = qScopeGuard([&release]() { release.store(true); });

    h.ci.registerToolProvider(
        QStringLiteral("ants_hold_probe"),
        ClaudeIntegration::CallerCwdContract::Required,
        ClaudeIntegration::OffThreadHandler{
            [&holding, &release](const QJsonObject &) -> QString {
                holding.store(true);
                while (!release.load()) QThread::msleep(5);
                return QStringLiteral("{\"ok\":true}");
            }});
    h.ci.registerToolProvider(
        QStringLiteral("last_audit_summary"),
        ClaudeIntegration::CallerCwdContract::Required,
        ClaudeIntegration::OffThreadHandler{[&summaryRan](const QJsonObject &) -> QString {
            ++summaryRan;
            return QStringLiteral("{\"ok\":true,\"summary\":\"fresh\"}");
        }});

    QLocalSocket mcp;
    mcp.connectToServer(h.sockPath);
    ASSERT_TRUE(mcp.waitForConnected(2000));
    mcp.write(toolsCall(QStringLiteral("ants_hold_probe"), h.dir.path()));
    mcp.flush();
    QElapsedTimer clock;
    clock.start();
    while (!holding.load() && clock.elapsed() < 5000)
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
    ASSERT_TRUE(holding.load()) << "setup: the held MCP call never started";
    for (int i = 1; i < 64; ++i) {
        ASSERT_TRUE(h.ci.postWorkerJob([&fillersRan]() { ++fillersRan; }))
            << "setup: job " << i + 1 << " was refused below the cap";
    }

    const QByteArray refused = callVerb(
        h.sockPath, QStringLiteral("last_audit_summary"), h.dir.path(), 3000);
    ASSERT_TRUE(refused.contains("dispatch_queue_full"))
        << "setup: expected a dispatch_queue_full refusal; got: "
        << refused.constData();

    release.store(true);
    clock.restart();
    while (fillersRan.load() < 63 && clock.elapsed() < 5000)
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
    ASSERT_EQ(fillersRan.load(), 63) << "setup: the queue never drained";

    const QByteArray served = callVerb(
        h.sockPath, QStringLiteral("last_audit_summary"), h.dir.path());
    EXPECT_EQ(summaryRan.load(), 1)
        << "the call after the queue drained was answered from the cache; got: "
        << served.constData();
    EXPECT_FALSE(served.contains("dispatch_queue_full"))
        << "the cached dispatch_queue_full refusal was served again";
}

// ANTS-5104 — calls naming no registered tool share one token-tracker entry,
// so arbitrary names cannot grow the tracker (ANTS-1284 INV-8). Driven through
// the real dispatcher because that is where the tool name is chosen.
TEST(McpAsyncDispatch, Ants5104UnknownToolNamesShareOneTrackerEntry) {
    Harness h;
    ASSERT_TRUE(h.dir.isValid());
    ASSERT_TRUE(h.start());

    for (int i = 0; i < 5; ++i) {
        const QByteArray reply = callVerb(
            h.sockPath, QStringLiteral("ants_no_such_verb_%1").arg(i), h.dir.path());
        ASSERT_TRUE(reply.contains("-32602"))
            << "setup: expected an unknown-tool error; got: " << reply.constData();
    }
    const TokenUsageEngine::Snapshot snap = h.ci.tokenUsageReport(true);
    EXPECT_EQ(snap.toolsCalled, 1)
        << "each unknown tool name added its own tracker entry";
    ASSERT_EQ(snap.calls.size(), 1);
    EXPECT_EQ(snap.calls.first().failedCalls, 5)
        << "the unknown-tool calls were not all counted as failures";
}

namespace {

// Write one tools/call on `s` without waiting for its reply.
void sendCall(QLocalSocket &s, const QString &sockPath, const QString &verb,
              const QString &callerCwd) {
    s.connectToServer(sockPath);
    ASSERT_TRUE(s.waitForConnected(2000));
    s.write(toolsCall(verb, callerCwd));
    s.flush();
}

bool pumpUntil(const std::function<bool()> &done, int timeoutMs) {
    QElapsedTimer clock;
    clock.start();
    while (!done() && clock.elapsed() < timeoutMs)
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
    return done();
}

}  // namespace

// INV-19 (ANTS-5086) — a verb on the shared lane replies while a verb on the
// bulk lane is still running. On one worker the shared call queues behind the
// blocked bulk verb and gets no reply inside the window.
TEST(McpAsyncDispatch, Ants5086Inv19SharedLaneRepliesWhileBulkLaneRuns) {
    Harness h;
    ASSERT_TRUE(h.dir.isValid());
    ASSERT_TRUE(h.start());

    std::atomic<bool> release{false}, bulkEntered{false}, bulkDone{false};
    h.ci.registerToolProvider(
        QStringLiteral("ants_bulk_probe"),
        ClaudeIntegration::CallerCwdContract::Required,
        ClaudeIntegration::OffThreadHandler{[&](const QJsonObject &) -> QString {
            bulkEntered = true;
            QElapsedTimer t;
            t.start();
            while (!release && t.elapsed() < 5000) QThread::msleep(5);
            bulkDone = true;
            return QStringLiteral("{\"ok\":true}");
        }, true, Lane::Bulk});
    h.ci.registerToolProvider(
        QStringLiteral("ants_async_probe"),
        ClaudeIntegration::CallerCwdContract::Required,
        ClaudeIntegration::OffThreadHandler{[](const QJsonObject &) -> QString {
            return QStringLiteral("{\"ok\":true}");
        }});

    QLocalSocket bulkClient;
    sendCall(bulkClient, h.sockPath, QStringLiteral("ants_bulk_probe"), h.dir.path());
    ASSERT_TRUE(pumpUntil([&] { return bulkEntered.load(); }, 3000))
        << "the bulk verb never started";

    const QByteArray fast = callVerb(h.sockPath, QStringLiteral("ants_async_probe"),
                                     h.dir.path(), 2000);
    EXPECT_TRUE(fast.contains("\"result\""))
        << "the shared-lane verb got no reply while the bulk verb ran; "
           "the two lanes share one worker";
    EXPECT_FALSE(bulkDone.load()) << "setup: the bulk verb finished early";

    release = true;
    QByteArray bulkReply;
    pumpUntil([&] { bulkReply += bulkClient.readAll(); return bulkReply.endsWith('\n'); },
              3000);
    EXPECT_TRUE(bulkReply.contains("\"result\"")) << bulkReply.constData();
}

// INV-23 (ANTS-7344) — read-lane verbs run side by side. Each of three calls
// waits until all three have started; on one thread the first waits alone,
// so no two ever run at once.
TEST(McpAsyncDispatch, Ants7344Inv23ReadLaneCallsRunSideBySide) {
    // Declared before the harness, so a job still running at teardown never
    // reads them after they are gone.
    std::atomic<int> entered{0}, concurrent{0}, maxConcurrent{0};
    Harness h;
    ASSERT_TRUE(h.dir.isValid());
    ASSERT_TRUE(h.start());

    h.ci.registerToolProvider(
        QStringLiteral("ants_read_probe"),
        ClaudeIntegration::CallerCwdContract::Required,
        ClaudeIntegration::OffThreadHandler{[&](const QJsonObject &) -> QString {
            ++entered;
            const int now = ++concurrent;
            int seen = maxConcurrent.load();
            while (now > seen && !maxConcurrent.compare_exchange_weak(seen, now)) {}
            QElapsedTimer t;
            t.start();
            while (entered.load() < 3 && t.elapsed() < 1500) QThread::msleep(5);
            --concurrent;
            return QStringLiteral("{\"ok\":true}");
        }, true, Lane::Read});

    QLocalSocket a, b, c;
    QLocalSocket *socks[] = {&a, &b, &c};
    for (QLocalSocket *s : socks)
        sendCall(*s, h.sockPath, QStringLiteral("ants_read_probe"), h.dir.path());
    QByteArray replies[3];
    pumpUntil([&] {
        bool all = true;
        for (int i = 0; i < 3; ++i) {
            replies[i] += socks[i]->readAll();
            all = all && replies[i].endsWith('\n');
        }
        return all;
    }, 8000);
    for (const QByteArray &r : replies)
        EXPECT_TRUE(r.contains("\"result\"")) << r.constData();
    EXPECT_EQ(maxConcurrent.load(), 3)
        << "the read lane ran its calls one at a time";
}

// INV-25 (ANTS-7344) — a bulk-lane verb replies while a verify-lane verb is
// still running, as a trust prompt left unanswered would keep it.
TEST(McpAsyncDispatch, Ants7344Inv25BulkLaneRepliesWhileVerifyLaneWaits) {
    // Declared before the harness, as in INV-23.
    std::atomic<bool> release{false}, verifyEntered{false}, verifyDone{false};
    Harness h;
    ASSERT_TRUE(h.dir.isValid());
    ASSERT_TRUE(h.start());

    h.ci.registerToolProvider(
        QStringLiteral("ants_verify_probe"),
        ClaudeIntegration::CallerCwdContract::Required,
        ClaudeIntegration::OffThreadHandler{[&](const QJsonObject &) -> QString {
            verifyEntered = true;
            QElapsedTimer t;
            t.start();
            while (!release && t.elapsed() < 5000) QThread::msleep(5);
            verifyDone = true;
            return QStringLiteral("{\"ok\":true}");
        }, true, Lane::Verify});
    h.ci.registerToolProvider(
        QStringLiteral("ants_bulk_probe"),
        ClaudeIntegration::CallerCwdContract::Required,
        ClaudeIntegration::OffThreadHandler{[](const QJsonObject &) -> QString {
            return QStringLiteral("{\"ok\":true}");
        }, true, Lane::Bulk});

    QLocalSocket verifyClient;
    sendCall(verifyClient, h.sockPath, QStringLiteral("ants_verify_probe"), h.dir.path());
    ASSERT_TRUE(pumpUntil([&] { return verifyEntered.load(); }, 3000))
        << "the verify verb never started";

    const QByteArray bulk = callVerb(h.sockPath, QStringLiteral("ants_bulk_probe"),
                                     h.dir.path(), 2000);
    EXPECT_TRUE(bulk.contains("\"result\""))
        << "the bulk-lane verb got no reply while the verify verb waited";
    EXPECT_FALSE(verifyDone.load()) << "setup: the verify verb finished early";

    release = true;
    QByteArray verifyReply;
    pumpUntil([&] { verifyReply += verifyClient.readAll(); return verifyReply.endsWith('\n'); },
              3000);
    EXPECT_TRUE(verifyReply.contains("\"result\"")) << verifyReply.constData();
}

// INV-8(b) (ANTS-5086) — destroying ClaudeIntegration with a job parked in
// onGuiThread on EACH lane returns promptly and runs neither marshal's
// callable. Both are parked so a teardown that refuses either lane late is
// caught, whichever lane it joins first.
TEST(McpAsyncDispatch, Ants5086Inv8bTeardownRefusesBothLanesMarshals) {
    auto h = std::make_unique<Harness>();
    ASSERT_TRUE(h->dir.isValid());
    ASSERT_TRUE(h->start());

    std::atomic<int> entered{0}, callablesRan{0}, returned{0};
    std::atomic<bool> go{false};
    const int parkedBefore = ants::g_guiMarshalsParking.load();
    const auto probe = [&](const QJsonObject &) -> QString {
        ++entered;
        QElapsedTimer t;
        t.start();
        while (!go && t.elapsed() < 5000) QThread::msleep(5);
        (void)ants::onGuiThread([&]() { ++callablesRan; return 1; });
        ++returned;
        return QStringLiteral("{\"ok\":true}");
    };
    h->ci.registerToolProvider(QStringLiteral("ants_teardown_shared"),
                               ClaudeIntegration::CallerCwdContract::Required,
                               ClaudeIntegration::OffThreadHandler{probe});
    h->ci.registerToolProvider(QStringLiteral("ants_teardown_bulk"),
                               ClaudeIntegration::CallerCwdContract::Required,
                               ClaudeIntegration::OffThreadHandler{probe, true, Lane::Bulk});

    QLocalSocket a, b;
    sendCall(a, h->sockPath, QStringLiteral("ants_teardown_shared"), h->dir.path());
    sendCall(b, h->sockPath, QStringLiteral("ants_teardown_bulk"), h->dir.path());
    const bool bothRunning = pumpUntil([&] { return entered.load() == 2; }, 3000);
    go = true;   // released on both paths, so a red run does not stall teardown
    ASSERT_TRUE(bothRunning)
        << "both lanes' jobs must be running at once; entered=" << entered.load();
    // Not pumpUntil: pumping would serve the marshals. A worker that had not
    // passed onGuiThread's refusal check would meet a refusing teardown, return
    // without parking, and prove nothing.
    const auto parked = [&] { return ants::g_guiMarshalsParking.load() - parkedBefore; };
    QElapsedTimer arrive;
    arrive.start();
    while (parked() < 2 && arrive.elapsed() < 10000) QThread::msleep(1);
    ASSERT_EQ(parked(), 2);

    QElapsedTimer clock;
    clock.start();
    h.reset();
    EXPECT_LT(clock.elapsed(), 5000) << "teardown did not return promptly";
    EXPECT_EQ(callablesRan.load(), 0) << "a parked marshal's callable ran during teardown";
    EXPECT_EQ(returned.load(), 2) << "a worker was not released";
}

namespace {

// A temporary ants-v1 project with one bullet and a subdirectory. Returns the
// canonical root, or empty when the fixture could not be written.
QString seedBusyProject(const QString &root) {
    QDir(root).mkpath(QStringLiteral("sub"));
    QFile f(QDir(root).filePath(QStringLiteral("ROADMAP.md")));
    if (!f.open(QIODevice::WriteOnly)) return {};
    f.write("# Roadmap\n\n## Now\n\n"
            "- \xF0\x9F\x93\x8B [BUSY-0001] **An item.**\n  Source: seed.\n");
    f.close();
    return QFileInfo(root).canonicalFilePath();
}

}  // namespace

// INV-21 (a) (ANTS-5086) — a root held exclusively refuses a writer
// roadmap_busy and writes nothing; released, the same call succeeds. The
// flip is called from the root, because roadmap_log reads the roadmap at
// caller_cwd itself and refuses no_roadmap in a subdirectory.
TEST(McpAsyncDispatch, Ants5086Inv21ExclusiveHoldRefusesWriters) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString root = seedBusyProject(dir.path());
    ASSERT_FALSE(root.isEmpty());
    const QString file = QDir(root).filePath(QStringLiteral("ROADMAP.md"));

    EXPECT_EQ(RemoteControl::roadmapWriterRoot(root), root)
        << "the writer's key is not the root the migration holds";

    RemoteControl rc(nullptr);
    QJsonObject req;
    req[QStringLiteral("caller_cwd")] = root;
    req[QStringLiteral("op")]         = QStringLiteral("flip");
    req[QStringLiteral("id")]         = QStringLiteral("BUSY-0001");
    req[QStringLiteral("to_status")]  = QStringLiteral("in-progress");

    ASSERT_TRUE(RemoteControl::tryHoldRoadmapExclusive(root, 0));
    const QByteArray before = ants_test::slurpBytes(file);
    const QJsonObject busy = rc.cmdRoadmapLog(req).object();
    RemoteControl::releaseRoadmapExclusive(root);
    EXPECT_EQ(busy.value(QStringLiteral("code")).toString(), QStringLiteral("roadmap_busy"))
        << QJsonDocument(busy).toJson().constData();
    EXPECT_GT(busy.value(QStringLiteral("retry_after_ms")).toInt(), 0);
    EXPECT_EQ(ants_test::slurpBytes(file), before) << "a refused write changed the roadmap file";

    const QJsonObject ok = rc.cmdRoadmapLog(req).object();
    EXPECT_TRUE(ok.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(ok).toJson().constData();
}

// INV-21 (b) (ANTS-5086) — a live shared hold refuses the exclusive hold once
// its wait expires, and an exclusive hold refuses a shared one. A writer that
// only CHECKED the root would leave the exclusive hold free here.
TEST(McpAsyncDispatch, Ants5086Inv21SharedAndExclusiveHoldsExclude) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString root = QFileInfo(dir.path()).canonicalFilePath();

    ASSERT_TRUE(RemoteControl::tryHoldRoadmapShared(root));
    ASSERT_TRUE(RemoteControl::tryHoldRoadmapShared(root)) << "shared holds stack";
    QElapsedTimer clock;
    clock.start();
    EXPECT_FALSE(RemoteControl::tryHoldRoadmapExclusive(root, 50));
    EXPECT_GE(clock.elapsed(), 40) << "the exclusive hold did not wait";
    RemoteControl::releaseRoadmapShared(root);
    EXPECT_FALSE(RemoteControl::tryHoldRoadmapExclusive(root, 0)) << "one shared hold is live";
    RemoteControl::releaseRoadmapShared(root);

    ASSERT_TRUE(RemoteControl::tryHoldRoadmapExclusive(root, 0));
    EXPECT_FALSE(RemoteControl::tryHoldRoadmapShared(root));
    EXPECT_FALSE(RemoteControl::tryHoldRoadmapExclusive(root, 0));
    RemoteControl::releaseRoadmapExclusive(root);
    EXPECT_TRUE(RemoteControl::tryHoldRoadmapShared(root));
    RemoteControl::releaseRoadmapShared(root);
}

// INV-22 (a) (ANTS-5420) — writers to one root take turns, so every write that
// reports ok is in the file. Eight threads each flip their own bullet of an
// unmigrated markdown roadmap at once, each on its own RemoteControl, as two
// windows are. A writer that read the file before another's commit and wrote
// after it would drop that flip while both report ok.
TEST(McpAsyncDispatch, Ants5420Inv22ConcurrentWritersLoseNoUpdate) {
    constexpr int kWriters = 8;
    constexpr int kRounds = 5;
    for (int round = 0; round < kRounds; ++round) {
        QTemporaryDir dir;
        ASSERT_TRUE(dir.isValid());
        const QString root = QFileInfo(dir.path()).canonicalFilePath();
        const QString file = QDir(root).filePath(QStringLiteral("ROADMAP.md"));
        {
            QFile f(file);
            ASSERT_TRUE(f.open(QIODevice::WriteOnly));
            f.write("# Roadmap\n\n## Now\n\n");
            for (int i = 1; i <= kWriters; ++i)
                f.write("- \xF0\x9F\x93\x8B " +   // the planned emoji, as bytes
                        QStringLiteral("[BUSY-%1] **Item %1.**\n  Source: seed.\n")
                            .arg(i, 4, 10, QLatin1Char('0')).toUtf8());
        }

        std::atomic<bool> go{false};
        std::atomic<int> okCount{0};
        QMutex refusalMutex;
        QByteArray firstRefusal;
        std::vector<std::thread> writers;
        for (int i = 1; i <= kWriters; ++i) {
            writers.emplace_back([&, i] {
                RemoteControl rc(nullptr);
                QJsonObject req;
                req[QStringLiteral("caller_cwd")] = root;
                req[QStringLiteral("op")]         = QStringLiteral("flip");
                req[QStringLiteral("id")]         =
                    QStringLiteral("BUSY-%1").arg(i, 4, 10, QLatin1Char('0'));
                req[QStringLiteral("to_status")]  = QStringLiteral("in-progress");
                while (!go.load()) std::this_thread::yield();
                const QJsonDocument reply = rc.cmdRoadmapLog(req);
                if (reply.object().value(QStringLiteral("ok")).toBool()) {
                    ++okCount;
                } else {
                    const QMutexLocker lock(&refusalMutex);
                    if (firstRefusal.isEmpty()) firstRefusal = reply.toJson(QJsonDocument::Compact);
                }
            });
        }
        go.store(true);
        for (auto &t : writers) t.join();

        EXPECT_EQ(okCount.load(), kWriters) << "round " << round << ": a writer was refused: " << firstRefusal.constData();
        const int flipped = ants_test::slurpBytes(file).count("\xF0\x9F\x9A\xA7");   // the in-progress emoji
        EXPECT_EQ(flipped, okCount.load())
            << "round " << round << ": " << okCount.load() << " flips reported ok and "
            << flipped << " are in the file";
    }
}

// ANTS-5098 / ANTS-2132 § 2.5 — a host that answers "nothing" for the fallback
// root (a refused marshal at shutdown, or no focused tab) must make the verb
// refuse, never anchor it on the terminal process's own cwd. Only a NULL
// provider (no host at all, the handler-test setup) keeps the process cwd.
namespace {
class EmptyRootProvider final : public ants::RootProvider {
public:
    QString fallbackRoot() const override { return QString(); }
    QString fallbackRoadmapPath() const override { return QString(); }
    std::optional<int> fallbackTab() const override { return std::nullopt; }
    ants::ResolvedRoot::Source fallbackSource() const override {
        return ants::ResolvedRoot::Source::EmptyFallback;
    }
    std::optional<int> tabForCwd(const QString &) const override {
        return std::nullopt;
    }
};
}  // namespace

TEST(McpAsyncDispatch, Ants5098EmptyHostAnswerRefusesInsteadOfProcessCwd) {
    const QString processCwd = QFileInfo(QDir::currentPath()).canonicalFilePath();
    ASSERT_FALSE(processCwd.isEmpty());

    EmptyRootProvider empty;
    EXPECT_EQ(rcdetail::resolveRootCanonical(&empty), QString())
        << "an empty host answer must not become the process cwd";
    EXPECT_EQ(rcdetail::resolveRootCanonical(&empty, QJsonObject()), QString());
    EXPECT_EQ(rcdetail::resolveRootCanonical(nullptr), processCwd)
        << "a null provider keeps the process cwd (handler tests rely on it)";

    RemoteControl rc(nullptr, nullptr, &empty);
    QJsonObject req;
    req[QStringLiteral("pattern")] = QStringLiteral("Ants5098Marker");
    const QJsonObject ws = rc.cmdWorkspaceSearch(req).object();
    ASSERT_TRUE(ws.value(QStringLiteral("ok")).isBool())
        << QJsonDocument(ws).toJson(QJsonDocument::Compact).toStdString();
    EXPECT_FALSE(ws.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(ws).toJson(QJsonDocument::Compact).toStdString();
    EXPECT_EQ(ws.value(QStringLiteral("code")).toString(),
              QStringLiteral("bad_path"));

    QJsonObject cb;
    cb[QStringLiteral("target")] = QStringLiteral("README.md");
    const QJsonObject cited = rc.cmdCitedBy(cb).object();
    ASSERT_TRUE(cited.value(QStringLiteral("ok")).isBool())
        << QJsonDocument(cited).toJson(QJsonDocument::Compact).toStdString();
    EXPECT_FALSE(cited.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(cited).toJson(QJsonDocument::Compact).toStdString();
}

// ANTS-5141 — the cached store is a QSqlDatabase connection, usable only on
// the thread that opened it. Opened on a worker, it is released when that
// worker finishes; opened on this (GUI) thread, it stays cached.
TEST(McpAsyncDispatch, Ants5141StoreOpenedOnAWorkerIsReleasedWhenItFinishes) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ants_test::XdgGuard guard;
    guard.setEnv("XDG_DATA_HOME",
                 QDir(tmp.path()).filePath(QStringLiteral("xdg")).toUtf8());
    const QString path = RoadmapStore::defaultPath();
    // Never touch the developer's real store.
    ASSERT_TRUE(path.startsWith(tmp.path())) << path.toStdString();
    ASSERT_TRUE(QDir().mkpath(QFileInfo(path).absolutePath()));
    {
        RoadmapStore seed(path, RoadmapStore::kDefaultHistoryCapBytes,
                          RoadmapStore::Access::Interactive);
        QString err;
        ASSERT_TRUE(seed.open(&err)) << err.toStdString();
    }

    RemoteControl rc(nullptr);
    std::atomic<bool> opened{false};
    std::unique_ptr<QThread> worker(QThread::create(
        [&rc, &opened] { opened.store(rc.openRoadmapStoreForTest()); }));
    worker->start();
    ASSERT_TRUE(worker->wait(5000));
    ASSERT_TRUE(opened.load()) << "the worker could not open the store";
    EXPECT_FALSE(rc.roadmapStoreHeldForTest())
        << "the store opened on the worker outlived it, so it would be "
           "closed on another thread";

    ASSERT_TRUE(rc.openRoadmapStoreForTest());
    std::unique_ptr<QThread> idle(QThread::create([] {}));
    idle->start();
    ASSERT_TRUE(idle->wait(5000));
    EXPECT_TRUE(rc.roadmapStoreHeldForTest())
        << "a store opened on the GUI thread must stay cached";
}

// ANTS-8074 — MCP `ping` is answered with an empty result.
TEST(McpAsyncDispatch, Ants8074PingIsAnswered) {
    Harness h;
    ASSERT_TRUE(h.dir.isValid());
    ASSERT_TRUE(h.start());
    const QByteArray reply = callRemote(
        h.sockPath, QJsonObject{{"jsonrpc", "2.0"}, {"id", 7}, {"method", "ping"}});
    const QJsonObject o = QJsonDocument::fromJson(reply).object();
    EXPECT_TRUE(o.value(QStringLiteral("result")).isObject()) << reply.constData();
    EXPECT_TRUE(o.value(QStringLiteral("result")).toObject().isEmpty());
    EXPECT_FALSE(o.contains(QStringLiteral("error"))) << reply.constData();
}

// ANTS-8074 — bytes sent after the request are dropped, not buffered.
TEST(McpAsyncDispatch, Ants8074BytesAfterTheRequestAreDrained) {
    Harness h;
    ASSERT_TRUE(h.dir.isValid());
    ASSERT_TRUE(h.start());
    std::function<void(QString)> pending;
    h.ci.registerToolProvider(
        QStringLiteral("ants_held_probe"),
        ClaudeIntegration::CallerCwdContract::Required,
        ClaudeIntegration::DeferredToolHandler{
            [&pending](const QJsonObject &, const std::function<void(QString)> &reply) {
                pending = reply;
            }});

    QLocalSocket client;
    client.connectToServer(h.sockPath);
    ASSERT_TRUE(client.waitForConnected(2000));
    client.write(toolsCall(QStringLiteral("ants_held_probe"), h.dir.path()));
    QElapsedTimer clock;
    clock.start();
    while (!pending && clock.elapsed() < 5000)
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
    ASSERT_TRUE(pending) << "the request never reached the verb";

    client.write(QByteArray(4 * 1024 * 1024, 'x'));
    clock.restart();
    while ((client.bytesToWrite() > 0 || clock.elapsed() < 500) && clock.elapsed() < 10000)
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);

    const auto served = h.ci.findChildren<QLocalSocket *>();
    ASSERT_FALSE(served.isEmpty());
    for (const QLocalSocket *s : served) EXPECT_LT(s->bytesAvailable(), 1024 * 1024);
    pending(QStringLiteral("{\"ok\":true}"));
}
