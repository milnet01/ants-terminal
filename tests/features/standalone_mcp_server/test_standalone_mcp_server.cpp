// ANTS-4932 — ants-mcpd, the standalone MCP server. Contract: spec.md here,
// which cites docs/specs/ANTS-4932-standalone-mcp-server.md § 3.
//
// Every case but INV-2 runs the built ants-mcpd as a child process, because
// what is under test is that binary: its link closure, its stdio protocol, its
// root fallback, its forwarding and its writes to the shared store.

#include "mcpd_session.h"
#include "stub_terminal.h"

#include "claudeintegration.h"
#include "mcpdsocket.h"
#include "mcpdforwarder.h"
#include "mcptoolregistry.h"
#include "remotecontrol.h"
#include "roadmapmigrate.h"
#include "roadmapmigrateload.h"
#include "quitsignals.h"
#include "roadmapstore.h"
#include "rootprovider.h"

#include <gtest/gtest.h>

#include "../../_support/srcgrep.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QEventLoop>
#include <QLocalServer>
#include <QLocalSocket>
#include <QTimer>
#include <QProcess>
#include <QRegularExpression>
#include <QSet>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QTemporaryDir>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <memory>
#include <thread>
#include <stdexcept>

#include <cstring>

#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#ifndef ANTS_TERMINAL_BIN
#error "ANTS_TERMINAL_BIN compile definition required"
#endif
#ifndef ANTS_SOURCE_DIR
#error "ANTS_SOURCE_DIR compile definition required"
#endif

using ants_test::McpdSession;

namespace {

// A socket path with no listener: the "no terminal running" case.
QString deadSocket(const QTemporaryDir &tmp) {
    return tmp.filePath(QStringLiteral("no-terminal.sock"));
}

// readelf ships in binutils, which the compiler toolchain every suite-running
// carrier installs already depends on, so it is not in ci_workflow_deps'
// REQUIRED set. An empty result fails the case rather than skipping it.
QString readelfNeeded(const QString &binary) {
    QProcess p;
    p.start(QStringLiteral("readelf"), {QStringLiteral("-d"), binary});
    if (!p.waitForFinished(20000)) return {};
    return QString::fromUtf8(p.readAllStandardOutput());
}

class RecordingSink : public mcp::ToolSink {
public:
    QStringList names;
    void registerToolProvider(const QString &n, mcp::CallerCwdContract,
                              mcp::ToolHandler) override { names << n; }
    void registerToolProvider(const QString &n, mcp::CallerCwdContract,
                              mcp::OffThreadHandler) override { names << n; }
    void registerToolProvider(const QString &n, mcp::CallerCwdContract,
                              mcp::DeferredToolHandler) override { names << n; }
};

QSet<QString> terminalScoped() {
    QSet<QString> s;
    for (const QString &n : mcp::terminalScopedVerbNames()) s.insert(n);
    return s;
}

// A migrated fixture project in the sandbox store, with a `work` section. Each
// call registers its own export slug (`slugOut`), so tests sharing a process
// and its store do not collide.
QString seedMigratedProject(const QTemporaryDir &tmp, QString *slugOut = nullptr) {
    static int seeds = 0;
    const QString slug = QStringLiteral("demo-4932-%1").arg(++seeds);
    if (slugOut) *slugOut = slug;
    QByteArray md =
        "<!-- ants-roadmap-format: 1 -->\n\n# Demo \xE2\x80\x94 Roadmap\n\n";
    // The roadmap_log write paths refuse a file under 1 KiB.
    for (int i = 0; i < 20; ++i)
        md += "Padding line so the fixture clears the minimum parseable size.\n";
    md += "\n## Work\n\n"
          "- \xF0\x9F\x93\x8B [DEMO-0001] **An open item.**\n"
          "  Layman: A thing.\n  Kind: implement.\n  Source: seed.\n\n";
    const QString raw = tmp.filePath(QStringLiteral("proj"));
    QDir().mkpath(raw);
    QFile f(raw + QStringLiteral("/ROADMAP.md"));
    if (!f.open(QIODevice::WriteOnly) || f.write(md) != md.size()) return {};
    f.close();
    QString root = QFileInfo(raw).canonicalFilePath();

    RoadmapStore store(RoadmapStore::defaultPath(),
                       RoadmapStore::kDefaultHistoryCapBytes,
                       RoadmapStore::Access::Bulk);
    QString err;
    if (!store.open(&err)) { ADD_FAILURE() << err.toStdString(); return {}; }
    const auto disc = RoadmapMigrate::findRoadmaps(root, &err);
    if (!disc) { ADD_FAILURE() << err.toStdString(); return {}; }
    const auto plan = RoadmapMigrate::planFrom(*disc, QStringLiteral("Demo"), slug);
    RoadmapMigrateLoad::Options opts;
    opts.changedAt   = QStringLiteral("2026-09-24T10:00:00Z");
    opts.projectRoot = root;
    const auto out = RoadmapMigrateLoad::load(store, plan, opts);
    if (!out.ok) { ADD_FAILURE() << out.error.toStdString(); return {}; }
    return root;
}

QJsonObject appendArgs(const QString &root, const QString &headline) {
    return QJsonObject{{"caller_cwd", root},      {"op", "append"},
                       {"section", "work"},        {"status", "planned"},
                       {"headline", headline},     {"kind", "implement"},
                       {"source", "test"},         {"layman", "A new thing."}};
}

}  // namespace

// INV-1 — no GUI library in ants-mcpd's link closure; ants-terminal is the
// positive control that the probe can see one.
TEST(StandaloneMcpServer, Inv1LinksNoGuiLibrary) {
    const QString mcpd = readelfNeeded(QStringLiteral(ANTS_MCPD_BIN));
    const QString term = readelfNeeded(QStringLiteral(ANTS_TERMINAL_BIN));
    ASSERT_TRUE(mcpd.contains(QStringLiteral("libQt6Core"))) << "readelf saw nothing";
    for (const char *lib : {"libQt6Gui", "libQt6Widgets", "libQt6DBus"}) {
        EXPECT_FALSE(mcpd.contains(QLatin1String(lib))) << "ants-mcpd needs " << lib;
        EXPECT_TRUE(term.contains(QLatin1String(lib)))
            << "positive control: ants-terminal should need " << lib;
    }
}

// INV-2 — the registry registers no terminal-scoped verb, and mainwindow.cpp
// registers nothing else.
TEST(StandaloneMcpServer, Inv2OneEnumerationOfTheProjectScopedSet) {
    RecordingSink sink;
    mcp::registerProjectScopedVerbs(sink, [] { return nullptr; });
    ASSERT_FALSE(sink.names.isEmpty());
    const QSet<QString> terminal = terminalScoped();
    for (const QString &n : sink.names)
        EXPECT_FALSE(terminal.contains(n)) << n.toStdString()
            << " is registered by the shared list but is terminal-scoped";

    // ANTS-1677 INV-3 — MainWindow's own source list, without the registry
    // that slurpMainWindow() appends.
    const QString src = QString::fromStdString(
        ants_test::slurpSourceList(ANTS_MAINWINDOW_SOURCES));
    static const QRegularExpression rx(QStringLiteral(R"RX(registerToolProvider\(\s*"([^"]+)")RX"));
    int seen = 0;
    for (auto it = rx.globalMatch(src); it.hasNext(); ++seen) {
        const QString n = it.next().captured(1);
        EXPECT_TRUE(terminal.contains(n)) << n.toStdString()
            << " is registered in mainwindow.cpp but is not terminal-scoped";
    }
    EXPECT_GT(seen, 0) << "no registration found in mainwindow.cpp";
}

// INV-3 — both hosts answer tools/list alike: the same names, and the same
// input schema for each.
TEST(StandaloneMcpServer, Inv3ToolsListAgreesWithTheTerminalPipeline) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    McpdSession mcpd(QStringLiteral(ANTS_SOURCE_DIR), deadSocket(tmp));
    ASSERT_TRUE(mcpd.started());
    const QJsonArray remote = mcpd.await(mcpd.send(QStringLiteral("tools/list")))
                                  .value(QStringLiteral("result")).toObject()
                                  .value(QStringLiteral("tools")).toArray();
    ASSERT_FALSE(remote.isEmpty()) << mcpd.stderrText().toStdString();

    ClaudeIntegration ci;
    QByteArray line;
    McpReplyChannel out([&line](const QByteArray &l) { line = l; }, [] {},
                        [] { return true; });
    ci.handleMcpLine(R"({"jsonrpc":"2.0","id":1,"method":"tools/list"})", &out);
    const QJsonArray local = QJsonDocument::fromJson(line).object()
                                 .value(QStringLiteral("result")).toObject()
                                 .value(QStringLiteral("tools")).toArray();
    ASSERT_FALSE(local.isEmpty());

    QHash<QString, QJsonObject> localByName;
    for (const QJsonValue &v : local)
        localByName.insert(v.toObject().value(QStringLiteral("name")).toString(),
                           v.toObject());
    // The verbs only ants-mcpd registers, which the terminal's list omits
    // by design (ANTS-5734 INV-13, ANTS-7223, ANTS-5172). INV-3 binds the shared verbs.
    const QSet<QString> mcpdOnly{QStringLiteral("trace"), QStringLiteral("request_secret"),
                                 QStringLiteral("processes")};
    int remoteOnly = 0;
    for (const QJsonValue &v : remote) {
        const QJsonObject t = v.toObject();
        const QString name = t.value(QStringLiteral("name")).toString();
        if (mcpdOnly.contains(name) && !localByName.contains(name)) {
            ++remoteOnly;
            continue;
        }
        ASSERT_TRUE(localByName.contains(name)) << name.toStdString()
            << " is listed by ants-mcpd only";
        EXPECT_EQ(t.value(QStringLiteral("inputSchema")),
                  localByName.value(name).value(QStringLiteral("inputSchema")))
            << name.toStdString() << ": the input schemas differ";
    }
    EXPECT_EQ(remote.size() - remoteOnly, local.size());
}

// INV-5 — with no terminal, a forwarded verb refuses no_terminal and a
// project-scoped verb still answers.
TEST(StandaloneMcpServer, Inv5NoTerminalRefusesForwardedVerbsOnly) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    McpdSession mcpd(QStringLiteral(ANTS_SOURCE_DIR), deadSocket(tmp));
    ASSERT_TRUE(mcpd.started());
    const QJsonObject tabs = mcpd.call(QStringLiteral("tab_list"), {});
    EXPECT_EQ(tabs.value(QStringLiteral("code")).toString(), QStringLiteral("no_terminal"))
        << QJsonDocument(tabs).toJson().toStdString();
    // ANTS-5339 — a one-file project, not the real tree: the invariant is that
    // a project-scoped verb still answers with no terminal, and linting the
    // repo's own spec made the call's cost grow with the repo. Under a loaded
    // pre-push run it exceeded the 20 s wait once.
    const QString proj = tmp.filePath(QStringLiteral("proj"));
    ASSERT_TRUE(QDir().mkpath(proj + QStringLiteral("/docs/specs")));
    QFile spec(proj + QStringLiteral("/docs/specs/T-1-demo.md"));
    ASSERT_TRUE(spec.open(QIODevice::WriteOnly));
    spec.write("# T-1 Demo\n\n## Invariants\n\n- **INV-1** — a rule.\n");
    spec.close();
    const QJsonObject lint = mcpd.call(QStringLiteral("spec_lint"),
        QJsonObject{{"caller_cwd", proj},
                    {"path", "docs/specs/T-1-demo.md"}});
    EXPECT_TRUE(lint.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(lint).toJson().toStdString();
}

// ANTS-5339 — the harness itself: a call that gets no reply inside its wait
// reports `test_timeout` with the time waited, so a slow server is never read
// as a refusal (`{}` gave `ok:false` and nothing else).
TEST(StandaloneMcpServer, HarnessReportsATimeoutAsSuch) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    McpdSession mcpd(QStringLiteral(ANTS_SOURCE_DIR), deadSocket(tmp));
    ASSERT_TRUE(mcpd.started());
    const QJsonObject r = mcpd.call(QStringLiteral("tab_list"), {}, /*timeoutMs=*/0);
    EXPECT_TRUE(r.value(QStringLiteral("test_timeout")).toBool())
        << QJsonDocument(r).toJson().toStdString();
    EXPECT_TRUE(r.contains(QStringLiteral("elapsed_ms")));
}

// INV-6 — no caller_cwd resolves to the server's own cwd, reported ServerCwd.
TEST(StandaloneMcpServer, Inv6FallbackIsTheServerCwd) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString fixture = tmp.filePath(QStringLiteral("fixture"));
    ASSERT_TRUE(QDir().mkpath(fixture));
    McpdSession mcpd(fixture, deadSocket(tmp));
    ASSERT_TRUE(mcpd.started());
    const QJsonObject info = mcpd.call(QStringLiteral("caller_cwd_info"), {});
    EXPECT_EQ(info.value(QStringLiteral("source")).toString(), QStringLiteral("ServerCwd"));
    EXPECT_EQ(info.value(QStringLiteral("resolved_cwd")).toString(),
              QFileInfo(fixture).canonicalFilePath());
}

// ANTS-7941 — ants-mcpd has no tabs: its gate refusal names the folder the
// session started in, and caller_cwd_info says why every folder is NoMatch.
TEST(StandaloneMcpServer, Ants7941RefusalNamesTheStartFolder) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString fixture = tmp.filePath(QStringLiteral("fixture"));
    const QString other = tmp.filePath(QStringLiteral("other"));
    ASSERT_TRUE(QDir().mkpath(fixture));
    ASSERT_TRUE(QDir().mkpath(other));
    McpdSession mcpd(fixture, deadSocket(tmp));
    ASSERT_TRUE(mcpd.started());

    const QJsonObject r = mcpd.call(QStringLiteral("workflow_state"),
        QJsonObject{{"op", "clear"}, {"skill", "t"}, {"caller_cwd", other}});
    EXPECT_EQ(r.value(QStringLiteral("code")).toString(), QStringLiteral("cwd_mismatch"));
    const QString err = r.value(QStringLiteral("error")).toString();
    EXPECT_FALSE(err.contains(QStringLiteral("focused tab"))) << err.toStdString();
    EXPECT_TRUE(err.contains(QStringLiteral("started in"))) << err.toStdString();
    EXPECT_TRUE(err.contains(QFileInfo(fixture).canonicalFilePath())) << err.toStdString();

    const QJsonObject info = mcpd.call(QStringLiteral("caller_cwd_info"),
                                       QJsonObject{{"caller_cwd", other}});
    EXPECT_EQ(info.value(QStringLiteral("source")).toString(), QStringLiteral("NoMatch"));
    EXPECT_TRUE(info.value(QStringLiteral("note")).toString()
                    .contains(QStringLiteral("no tab list")))
        << QJsonDocument(info).toJson().toStdString();
}

// INV-8 — the forwarded request keeps caller_cwd byte-identical, and adds none.
TEST(StandaloneMcpServer, Inv8ForwardNeverSynthesisesCallerCwd) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ants_test::StubTerminal stub(tmp.filePath(QStringLiteral("stub.sock")));
    ASSERT_TRUE(stub.listening());
    McpdSession mcpd(QStringLiteral(ANTS_SOURCE_DIR), stub.path());
    ASSERT_TRUE(mcpd.started());

    // A tab index and no caller_cwd: the gate lets it through, and the
    // forwarded arguments must still have no caller_cwd.
    const QJsonObject r1 = mcpd.call(QStringLiteral("get_text"), QJsonObject{{"tab", 0}});
    ASSERT_EQ(stub.requests().size(), 1) << QJsonDocument(r1).toJson().toStdString();
    const QJsonObject a1 = stub.requests().at(0).value(QStringLiteral("params")).toObject()
                               .value(QStringLiteral("arguments")).toObject();
    EXPECT_FALSE(a1.contains(QStringLiteral("caller_cwd")));
    EXPECT_EQ(a1.value(QStringLiteral("tab")).toInt(-1), 0);
    EXPECT_TRUE(r1.value(QStringLiteral("stub")).toBool()) << "reply not relayed";

    const QString cwd = QStringLiteral("/some/where/else");
    mcpd.call(QStringLiteral("get_text"), QJsonObject{{"caller_cwd", cwd}});
    ASSERT_EQ(stub.requests().size(), 2);
    EXPECT_EQ(stub.requests().at(1).value(QStringLiteral("params")).toObject()
                  .value(QStringLiteral("arguments")).toObject()
                  .value(QStringLiteral("caller_cwd")).toString(), cwd);
}

// INV-9 — writes from both hosts to one project: nothing lost, nothing broken.
TEST(StandaloneMcpServer, Inv9ConcurrentWritesFromBothHosts) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    QString slug;
    const QString root = seedMigratedProject(tmp, &slug);
    ASSERT_FALSE(root.isEmpty());

    constexpr int kPerHost = 8;
    McpdSession mcpd(root, deadSocket(tmp));
    ASSERT_TRUE(mcpd.started());
    QList<int> ids;
    for (int i = 0; i < kPerHost; ++i)
        ids << mcpd.sendCall(QStringLiteral("roadmap_log"),
                             appendArgs(root, QStringLiteral("From ants-mcpd %1.").arg(i)));

    // The other host: this process, as the terminal runs it — a RemoteControl
    // driven from a worker thread, concurrently with the child.
    std::atomic<int> localOk{0};
    std::thread local([&] {
        ants::ServerCwdRootProvider roots;
        RemoteControl rc(nullptr, nullptr, &roots);
        for (int i = 0; i < kPerHost; ++i) {
            const QJsonObject r = rc.cmdRoadmapLog(
                appendArgs(root, QStringLiteral("From the terminal %1.").arg(i))).object();
            if (r.value(QStringLiteral("ok")).toBool()) ++localOk;
        }
    });
    int remoteOk = 0;
    for (int id : ids)
        if (McpdSession::payload(mcpd.await(id)).value(QStringLiteral("ok")).toBool())
            ++remoteOk;
    local.join();

    EXPECT_GE(remoteOk, 1) << "no append succeeded through ants-mcpd";
    EXPECT_GE(localOk.load(), 1) << "no append succeeded in-process";

    {
        QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"),
                                                    QStringLiteral("inv9"));
        db.setDatabaseName(RoadmapStore::defaultPath());
        ASSERT_TRUE(db.open());
        QSqlQuery q(db);
        ASSERT_TRUE(q.exec(QStringLiteral("PRAGMA integrity_check")) && q.next());
        EXPECT_EQ(q.value(0).toString(), QStringLiteral("ok"));
        ASSERT_TRUE(q.prepare(QStringLiteral(
            "SELECT COUNT(*) FROM item i JOIN project p ON p.project_id = i.project_id "
            "WHERE p.export_slug = ?")));
        q.addBindValue(slug);
        ASSERT_TRUE(q.exec() && q.next());
        // The seeded item plus one per successful append.
        EXPECT_EQ(q.value(0).toInt(), 1 + remoteOk + localOk.load());
        q.finish();
        db.close();
    }
    QSqlDatabase::removeDatabase(QStringLiteral("inv9"));
}

// INV-11 — both uid checks refuse a uid other than the expected one.
TEST(StandaloneMcpServer, Inv11UidChecksRefuseAnotherUid) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    QLocalServer server;
    const QString path = tmp.filePath(QStringLiteral("own.sock"));
    ASSERT_TRUE(server.listen(path));
    const uid_t me = ::getuid();
    EXPECT_TRUE(mcpd::socketOwnedBy(path, me));
    EXPECT_FALSE(mcpd::socketOwnedBy(path, me + 1));
    // A symlink to a socket this uid owns is not that socket: another user
    // can plant one in /tmp, and stat() would follow it and pass the check.
    const QString link = tmp.filePath(QStringLiteral("link.sock"));
    ASSERT_TRUE(QFile::link(path, link));
    EXPECT_FALSE(mcpd::socketOwnedBy(link, me))
        << "socketOwnedBy followed a symlink to an owned socket";

    int fds[2] = {-1, -1};
    ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM, 0, fds), 0);
    EXPECT_TRUE(mcpd::peerUidIs(fds[0], me));
    EXPECT_FALSE(mcpd::peerUidIs(fds[0], me + 1));
    EXPECT_FALSE(mcpd::peerUidIs(-1, me)) << "an unreadable peer must fail closed";
    // ANTS-6222 — the reason the remote-control log prints.
    QString why;
    EXPECT_FALSE(mcpd::peerUidIs(fds[0], me + 1, &why));
    EXPECT_TRUE(why.startsWith(QStringLiteral("peer UID mismatch"))) << qPrintable(why);
    EXPECT_FALSE(mcpd::peerUidIs(-1, me, &why));
    EXPECT_TRUE(why.startsWith(QStringLiteral("no socket fd"))) << qPrintable(why);
    ::close(fds[0]);
    ::close(fds[1]);
}

// INV-13 — a migration hold taken in this process refuses ants-mcpd's write.
TEST(StandaloneMcpServer, Inv13HoldIsSeenAcrossProcesses) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = seedMigratedProject(tmp);
    ASSERT_FALSE(root.isEmpty());
    McpdSession mcpd(root, deadSocket(tmp));
    ASSERT_TRUE(mcpd.started());

    const QString key = RemoteControl::roadmapWriterRoot(root);
    ASSERT_TRUE(RemoteControl::tryHoldRoadmapExclusive(key, 0));
    const QJsonObject busy = mcpd.call(QStringLiteral("roadmap_log"),
                                       appendArgs(root, QStringLiteral("While held.")));
    RemoteControl::releaseRoadmapExclusive(key);
    EXPECT_EQ(busy.value(QStringLiteral("code")).toString(), QStringLiteral("roadmap_busy"))
        << QJsonDocument(busy).toJson().toStdString();

    const QJsonObject ok = mcpd.call(QStringLiteral("roadmap_log"),
                                     appendArgs(root, QStringLiteral("After release.")));
    EXPECT_TRUE(ok.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(ok).toJson().toStdString();
}

// ANTS-2132 INV-22 (b) (ANTS-5420) — a writer's turn held in this process
// makes ants-mcpd's write wait for it, then land.
TEST(StandaloneMcpServer, Ants5420WriterTurnIsSeenAcrossProcesses) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = seedMigratedProject(tmp);
    ASSERT_FALSE(root.isEmpty());
    McpdSession mcpd(root, deadSocket(tmp));
    ASSERT_TRUE(mcpd.started());

    // The write is absent while the turn is held and present after it: elapsed
    // time alone would also pass on a slow round trip that ignored the turn.
    const auto written = [&root] {
        QFile md(root + QStringLiteral("/ROADMAP.md"));
        return md.open(QIODevice::ReadOnly) && md.readAll().contains("Behind a turn.");
    };
    auto turn = std::make_unique<RemoteControl::RoadmapWriterTurn>(root, 0);
    ASSERT_TRUE(turn->held());
    const int id = mcpd.sendCall(QStringLiteral("roadmap_log"),
                                 appendArgs(root, QStringLiteral("Behind a turn.")));
    // Well inside the server's 5 s wait for the turn.
    EXPECT_TRUE(mcpd.await(id, 1500).value(QStringLiteral("test_timeout")).toBool())
        << "ants-mcpd replied while this process held the turn";
    EXPECT_FALSE(written()) << "ants-mcpd wrote while this process held the turn";
    turn.reset();
    const QJsonObject ok = McpdSession::payload(mcpd.await(id));
    EXPECT_TRUE(ok.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(ok).toJson().toStdString();
    EXPECT_TRUE(written()) << "the append did not land after the release";

    // And a turn that outlasts the wait refuses, where one is free at once.
    {
        const RemoteControl::RoadmapWriterTurn held(root, 0);
        ASSERT_TRUE(held.held());
        EXPECT_FALSE(RemoteControl::RoadmapWriterTurn(root, 50).held());
    }
    EXPECT_TRUE(RemoteControl::RoadmapWriterTurn(root, 0).held());
}

// A verb whose handler throws answers `handler_failed` instead of
// terminating the process, on the sync and the deferred path alike.
TEST(StandaloneMcpServer, ThrowingVerbRefusesHandlerFailed) {
    ClaudeIntegration ci;
    const QString syncName = QStringLiteral("zz_test_throws");
    const QString defName  = QStringLiteral("zz_test_throws_deferred");
    ci.registerToolProvider(syncName, ClaudeIntegration::callerCwdContractFor(syncName),
        ClaudeIntegration::ToolHandler([](const QJsonObject &) -> QString {
            throw std::out_of_range("boom");
        }));
    ci.registerToolProvider(defName, ClaudeIntegration::callerCwdContractFor(defName),
        ClaudeIntegration::DeferredToolHandler(
            [](const QJsonObject &, const std::function<void(QString)> &) {
                throw std::runtime_error("later boom");
            }));
    for (const QString &name : {syncName, defName}) {
        QByteArray line;
        McpReplyChannel out([&line](const QByteArray &l) { line = l; }, [] {},
                            [] { return true; });
        const QJsonObject req{
            {"jsonrpc", "2.0"}, {"id", 7}, {"method", "tools/call"},
            {"params", QJsonObject{{"name", name}, {"arguments", QJsonObject{
                {"caller_cwd", QStringLiteral(ANTS_SOURCE_DIR)}}}}}};
        ci.handleMcpLine(QJsonDocument(req).toJson(QJsonDocument::Compact), &out);
        ASSERT_FALSE(line.isEmpty()) << name.toStdString() << ": no reply";
        EXPECT_TRUE(line.contains("handler_failed"))
            << name.toStdString() << ": " << line.toStdString();
    }
}

// ANTS-1659 on stdio — a request over the 256 KiB ceiling gets one -32600
// reply (id null, since its id cannot be read), and its tail is skipped
// rather than parsed as a request of its own; the next request is served.
TEST(StandaloneMcpServer, OversizedStdinRequestIsRefusedOnce) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    McpdSession mcpd(QStringLiteral(ANTS_SOURCE_DIR), deadSocket(tmp));
    ASSERT_TRUE(mcpd.started());
    mcpd.writeRaw(QByteArray(qsizetype(300) * 1024, 'a') + '\n');
    const int list = mcpd.send(QStringLiteral("tools/list"));
    const QJsonObject listed = mcpd.await(list);
    EXPECT_TRUE(listed.contains(QStringLiteral("result")))
        << QJsonDocument(listed).toJson().toStdString();
    // An id:null reply lands under 0; a later one would overwrite it.
    const QJsonObject err = mcpd.await(0, 2000);
    EXPECT_EQ(err.value(QStringLiteral("error")).toObject()
                  .value(QStringLiteral("code")).toInt(), -32600)
        << QJsonDocument(err).toJson().toStdString();
    EXPECT_EQ(mcpd.repliesWithNoId(), 1);
}

// The same ceiling when the line arrives in pieces: the first 300 KiB with
// no newline trips it mid-line, and the tail sent later is skipped. With no
// id at the head, the refusal waits for the newline, where an id may sit.
TEST(StandaloneMcpServer, OversizedStdinRequestInPiecesIsRefusedOnce) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    McpdSession mcpd(QStringLiteral(ANTS_SOURCE_DIR), deadSocket(tmp));
    ASSERT_TRUE(mcpd.started());
    mcpd.writeRaw(QByteArray(qsizetype(300) * 1024, 'a'));
    mcpd.writeRaw(QByteArray(qsizetype(10) * 1024, 'a') + '\n');
    const QJsonObject err = mcpd.await(0, 60000);
    EXPECT_EQ(err.value(QStringLiteral("error")).toObject()
                  .value(QStringLiteral("code")).toInt(), -32600)
        << QJsonDocument(err).toJson().toStdString();
    const QJsonObject listed = mcpd.await(mcpd.send(QStringLiteral("tools/list")));
    EXPECT_TRUE(listed.contains(QStringLiteral("result")))
        << QJsonDocument(listed).toJson().toStdString();
    // ANTS-5802 — counted, since a second reply would land under the same key.
    // Stdin is read in order, so the tail's reply would precede tools/list's.
    EXPECT_EQ(mcpd.repliesWithNoId(), 1) << "the refusal repeated, or the tail was parsed";
}

namespace {
QByteArray oversizedPad() { return QByteArray(qsizetype(300) * 1024, 'a'); }
}

// ANTS-4709 — a client matches replies by id, so a refusal under id:null
// reaches none of them and the caller waits for its own timeout. The MCP
// SDK writes `id` as the last key, so the refusal waits for the newline and
// reads the id there.
TEST(StandaloneMcpServer, OversizedStdinRefusalCarriesTheTrailingId) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    McpdSession mcpd(QStringLiteral(ANTS_SOURCE_DIR), deadSocket(tmp));
    ASSERT_TRUE(mcpd.started());
    mcpd.writeRaw(R"({"method":"tools/call","params":{"name":"apply_edits",)"
                  R"("arguments":{"pad":")" + oversizedPad()
                  + R"("}},"jsonrpc":"2.0","id":4242})" + '\n');
    const QJsonObject err = mcpd.await(4242, 60000);
    EXPECT_EQ(err.value(QStringLiteral("error")).toObject()
                  .value(QStringLiteral("code")).toInt(), -32600)
        << QJsonDocument(err).toJson().toStdString();
    const QJsonObject listed = mcpd.await(mcpd.send(QStringLiteral("tools/list")));
    EXPECT_TRUE(listed.contains(QStringLiteral("result")))
        << QJsonDocument(listed).toJson().toStdString();
}

// An id at the head is readable once the ceiling trips, so the refusal goes
// out then, before the newline, and the tail is still skipped.
TEST(StandaloneMcpServer, OversizedStdinRefusalCarriesTheLeadingId) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    McpdSession mcpd(QStringLiteral(ANTS_SOURCE_DIR), deadSocket(tmp));
    ASSERT_TRUE(mcpd.started());
    mcpd.writeRaw(R"({"jsonrpc":"2.0","id":4343,"method":"tools/call",)"
                  R"("params":{"name":"apply_edits","arguments":{"pad":")"
                  + oversizedPad());
    const QJsonObject err = mcpd.await(4343, 60000);
    EXPECT_EQ(err.value(QStringLiteral("error")).toObject()
                  .value(QStringLiteral("code")).toInt(), -32600)
        << QJsonDocument(err).toJson().toStdString();
    mcpd.writeRaw(R"("}}})" + QByteArray("\n"));
    const QJsonObject listed = mcpd.await(mcpd.send(QStringLiteral("tools/list")));
    EXPECT_TRUE(listed.contains(QStringLiteral("result")))
        << QJsonDocument(listed).toJson().toStdString();
    // The tail is skipped: parsed, it would draw its own id:null parse error.
    EXPECT_EQ(mcpd.repliesWithNoId(), 0);
}

// ANTS-5320 — a client that pipes requests and closes stdin still gets every
// reply. A forwarded verb's reply lands through the event loop after the read
// that dispatched it, once the terminal answers; the server used to quit on
// EOF first and drop it. The stub terminal answers only while this process
// pumps events, so the forwarded reply is always late relative to the EOF.
TEST(StandaloneMcpServer, RepliesInFlightAtStdinEofAreStillSent) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ants_test::StubTerminal stub(tmp.filePath(QStringLiteral("stub.sock")));
    ASSERT_TRUE(stub.listening());
    McpdSession mcpd(QStringLiteral(ANTS_SOURCE_DIR), stub.path());
    ASSERT_TRUE(mcpd.started());
    const int forwarded = mcpd.sendCall(QStringLiteral("get_text"), QJsonObject{{"tab", 0}});
    const int list = mcpd.send(QStringLiteral("tools/list"));
    EXPECT_TRUE(mcpd.closeInputAndDrain()) << "ants-mcpd did not exit after stdin closed";
    EXPECT_TRUE(mcpd.hasReply(list)) << "tools/list's reply was dropped at EOF";
    EXPECT_TRUE(mcpd.hasReply(forwarded)) << "the forwarded get_text reply was dropped at EOF";
}

// ANTS-4845 — a terminal that took the request and did not answer in time is
// not a missing terminal. The forwarder called it `no_terminal`, whose hint
// says to start Ants Terminal: wrong advice for a slow verb that may still
// finish its write. The silent server here accepts and reads, and never
// answers.
TEST(StandaloneMcpServer, Ants4845SlowTerminalIsATimeoutNotNoTerminal) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString path = tmp.filePath(QStringLiteral("silent.sock"));
    QLocalServer silent;
    QLocalServer::removeServer(path);
    ASSERT_TRUE(silent.listen(path));
    QObject::connect(&silent, &QLocalServer::newConnection, &silent, [&silent] {
        while (QLocalSocket *s = silent.nextPendingConnection())
            QObject::connect(s, &QLocalSocket::readyRead, s, [s] { s->readAll(); });
    });
    const QByteArray oldSocket = qgetenv("ANTS_MCP_SOCKET");
    qputenv("ANTS_MCP_SOCKET", path.toUtf8());

    mcpd::Forwarder forwarder;
    forwarder.setTimeoutMs(300);
    QString failure;
    bool replied = false;
    QEventLoop loop;
    QTimer::singleShot(5000, &loop, &QEventLoop::quit);
    forwarder.forward(
        R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"tab_list"}})",
        [&](const QByteArray &) { replied = true; loop.quit(); },
        [&](const QString &env) { failure = env; loop.quit(); });
    loop.exec();
    if (oldSocket.isNull()) qunsetenv("ANTS_MCP_SOCKET");
    else qputenv("ANTS_MCP_SOCKET", oldSocket);

    ASSERT_FALSE(replied);
    ASSERT_FALSE(failure.isEmpty()) << "the forwarder never gave up";
    const QJsonObject env = QJsonDocument::fromJson(failure.toUtf8()).object();
    EXPECT_FALSE(env.value(QStringLiteral("ok")).toBool(true));
    EXPECT_EQ(env.value(QStringLiteral("code")).toString(),
              QStringLiteral("terminal_timeout")) << failure.toStdString();
    EXPECT_FALSE(env.value(QStringLiteral("hint")).toString()
                     .contains(QStringLiteral("start Ants Terminal")))
        << "a running terminal was told to be started: " << failure.toStdString();
}

// ANTS-5912 — a terminal that took the request and closed without a whole
// reply may have run it: not `no_terminal`.
TEST(StandaloneMcpServer, Ants5912SentThenClosedIsReplyLost) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString path = tmp.filePath(QStringLiteral("closing.sock"));
    QLocalServer closing;
    QLocalServer::removeServer(path);
    ASSERT_TRUE(closing.listen(path));
    QObject::connect(&closing, &QLocalServer::newConnection, &closing, [&closing] {
        while (QLocalSocket *s = closing.nextPendingConnection())
            QObject::connect(s, &QLocalSocket::readyRead, s, [s] {
                s->readAll();
                s->disconnectFromServer();
            });
    });
    const QByteArray oldSocket = qgetenv("ANTS_MCP_SOCKET");
    qputenv("ANTS_MCP_SOCKET", path.toUtf8());

    mcpd::Forwarder forwarder;
    QString failure;
    bool replied = false;
    QEventLoop loop;
    QTimer::singleShot(5000, &loop, &QEventLoop::quit);
    forwarder.forward(
        R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"tab_list"}})",
        [&](const QByteArray &) { replied = true; loop.quit(); },
        [&](const QString &env) { failure = env; loop.quit(); });
    loop.exec();
    if (oldSocket.isNull()) qunsetenv("ANTS_MCP_SOCKET");
    else qputenv("ANTS_MCP_SOCKET", oldSocket);

    ASSERT_FALSE(replied);
    const QJsonObject env = QJsonDocument::fromJson(failure.toUtf8()).object();
    EXPECT_EQ(env.value(QStringLiteral("code")).toString(),
              QStringLiteral("reply_lost")) << failure.toStdString();
}

// ANTS-5912 — the same call would give the same oversize reply, so its hint
// asks for less and does not say a read can be retried unchanged.
TEST(StandaloneMcpServer, Ants5912OversizeReplyHintAsksForLess) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString path = tmp.filePath(QStringLiteral("big.sock"));
    QLocalServer big;
    QLocalServer::removeServer(path);
    ASSERT_TRUE(big.listen(path));
    QObject::connect(&big, &QLocalServer::newConnection, &big, [&big] {
        while (QLocalSocket *s = big.nextPendingConnection())
            QObject::connect(s, &QLocalSocket::readyRead, s, [s] {
                s->readAll();
                s->write(QByteArray(11 * 1024 * 1024, 'x'));
            });
    });
    const QByteArray oldSocket = qgetenv("ANTS_MCP_SOCKET");
    qputenv("ANTS_MCP_SOCKET", path.toUtf8());

    mcpd::Forwarder forwarder;
    QString failure;
    bool replied = false;
    QEventLoop loop;
    QTimer::singleShot(10000, &loop, &QEventLoop::quit);
    forwarder.forward(
        R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"tab_list"}})",
        [&](const QByteArray &) { replied = true; loop.quit(); },
        [&](const QString &env) { failure = env; loop.quit(); });
    loop.exec();
    if (oldSocket.isNull()) qunsetenv("ANTS_MCP_SOCKET");
    else qputenv("ANTS_MCP_SOCKET", oldSocket);

    ASSERT_FALSE(replied);
    const QJsonObject env = QJsonDocument::fromJson(failure.toUtf8()).object();
    EXPECT_EQ(env.value(QStringLiteral("code")).toString(),
              QStringLiteral("reply_lost")) << failure.toStdString();
    const QString hint = env.value(QStringLiteral("hint")).toString();
    EXPECT_TRUE(hint.contains(QStringLiteral("ask for less"))) << failure.toStdString();
    EXPECT_FALSE(hint.contains(QStringLiteral("retried unchanged")));
}

// ANTS-7347 — a long reply reaches the forwarder over many reads, and each
// read searched everything received so far for the newline. A server thread
// writes an 8 MiB reply in 4 KiB pieces; it must arrive whole.
TEST(StandaloneMcpServer, Ants7347LongReplyInPiecesIsRelayedWhole) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QByteArray path = QFile::encodeName(tmp.filePath(QStringLiteral("long.sock")));
    sockaddr_un addr{};
    ASSERT_LT(path.size(), static_cast<qsizetype>(sizeof(addr.sun_path)));
    addr.sun_family = AF_UNIX;
    std::memcpy(addr.sun_path, path.constData(), static_cast<size_t>(path.size()));
    const int listener = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    ASSERT_GE(listener, 0);
    ASSERT_EQ(::bind(listener, reinterpret_cast<const sockaddr *>(&addr), sizeof(addr)), 0);
    ASSERT_EQ(::listen(listener, 1), 0);

    const QByteArray expected = "{\"r\":\"" + QByteArray(8 * 1024 * 1024, 'x') + "\"}\n";
    std::thread server([listener, &expected] {
        const int c = ::accept(listener, nullptr, nullptr);
        if (c < 0) return;
        char ch = 0;
        while (::read(c, &ch, 1) == 1 && ch != '\n') {}
        for (qsizetype at = 0; at < expected.size();) {
            const ssize_t n = ::write(c, expected.constData() + at,
                                      static_cast<size_t>(std::min<qsizetype>(4096, expected.size() - at)));
            if (n <= 0) break;
            at += n;
        }
        ::close(c);
    });

    const QByteArray oldSocket = qgetenv("ANTS_MCP_SOCKET");
    qputenv("ANTS_MCP_SOCKET", path);
    mcpd::Forwarder forwarder;
    forwarder.setTimeoutMs(30000);
    QByteArray reply;
    QString failure;
    QEventLoop loop;
    QElapsedTimer clock;
    clock.start();
    forwarder.forward(
        R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"tab_list"}})",
        [&](const QByteArray &r) { reply = r; loop.quit(); },
        [&](const QString &env) { failure = env; loop.quit(); });
    if (reply.isEmpty() && failure.isEmpty()) loop.exec();
    const qint64 ms = clock.elapsed();
    if (oldSocket.isNull()) qunsetenv("ANTS_MCP_SOCKET");
    else qputenv("ANTS_MCP_SOCKET", oldSocket);
    server.join();
    ::close(listener);

    ASSERT_TRUE(failure.isEmpty()) << failure.toStdString();
    EXPECT_EQ(reply.size(), expected.size());
    EXPECT_TRUE(reply == expected) << "the relayed reply differs from what was sent";
    RecordProperty("relay_ms", static_cast<int>(ms));
}

// ANTS-8074 — a teardown stuck on a verb that never returns still ends.
TEST(StandaloneMcpServer, Ants8074HungTeardownIsKilledByItsDeadline) {
    EXPECT_EXIT(
        {
            ants::armExitDeadline(1);
            for (;;) pause();
        },
        ::testing::KilledBySignal(SIGALRM), "");
    const std::string main =
        ants_test::slurpFile(std::string(ANTS_SOURCE_DIR) + "/src/mcpdmain.cpp");
    // Always: a cancelled call's worker still runs and is not counted (ANTS-8132).
    EXPECT_NE(main.find("\n    ants::armExitDeadline("), std::string::npos)
        << "ants-mcpd does not arm the deadline at every exit";
}
