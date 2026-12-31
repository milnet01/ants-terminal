// ANTS-4932 — ants-mcpd: the project-scoped Ants MCP verbs, served over stdio.
//
// Claude Code launches this as its Ants MCP server. It answers every
// verb that reads no tab or terminal state itself, and forwards the rest to a
// running terminal. Because the client starts it, a rebuilt ants-mcpd is
// picked up by a client reconnect: no terminal relaunch, so no Claude Code
// session in any tab is killed (docs/specs/ANTS-4932-standalone-mcp-server.md).
//
// stdout carries the protocol and nothing else: one JSON-RPC reply per line.
// Diagnostics go to stderr. `--call` (ANTS-5506) runs one verb instead and
// prints its unwrapped result; docs/specs/ANTS-5506-mcpd-call.md.

#include "claudeintegration.h"
#include "antsversion.h"
#include "appimageenv.h"
#include "cachesweep.h"
#include "config.h"
#include "debuglog.h"
#include "mcpdcall.h"
#include "mcpdforwarder.h"
#include "mcpdtrustclient.h"
#include "mcpdversion.h"
#include "mcploadhint.h"
#include "mcpprojection.h"
#include "mcpspill.h"
#include "mcptoolregistry.h"
#include "mcpundeclaredargs.h"
#include "quitsignals.h"
#include "remotecontrol.h"
#include "rootprovider.h"
#include "secretrequests.h"
#include "secureio.h"
#include "tokenusageengine.h"
#include "trace/traceverb.h"
#include "turnsnapshot.h"
#include "verifyengine.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QSocketNotifier>
#include <QTimer>

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

namespace {

void writeStdout(const QByteArray &line) {
    std::fwrite(line.constData(), 1, static_cast<size_t>(line.size()), stdout);
    std::fflush(stdout);
}

// ANTS-4709 — an over-ceiling line is never parsed, but a client matches
// replies by id, so a refusal under id:null reaches nobody and the caller
// waits out its own timeout. The id is read where clients write it: first
// (after an optional "jsonrpc"), or as the last key, which is the MCP SDK's
// order. Anything else stays null: a guessed id would answer the wrong call.
constexpr qsizetype kIdWindowBytes = 256;

// Capture 1 is the id: a number or a JSON string.
QJsonValue idFrom(const QByteArray &window, const QRegularExpression &re) {
    const QRegularExpressionMatch m = re.match(QString::fromUtf8(window));
    if (!m.hasMatch()) return QJsonValue::Null;
    return QJsonDocument::fromJson("[" + m.captured(1).toUtf8() + "]").array().at(0);
}

QJsonValue idAtHead(const QByteArray &line) {
    static const QRegularExpression re(QStringLiteral(
        R"(^\s*\{\s*(?:"jsonrpc"\s*:\s*"2\.0"\s*,\s*)?"id"\s*:\s*(-?\d+|"(?:[^"\\]|\\.)*")\s*,)"));
    return idFrom(line.left(kIdWindowBytes), re);
}

QJsonValue idAtTail(const QByteArray &line) {
    static const QRegularExpression re(QStringLiteral(
        R"([,{]\s*"id"\s*:\s*(-?\d+|"(?:[^"\\]|\\.)*")\s*\}\s*$)"));
    return idFrom(line.right(kIdWindowBytes), re);
}

constexpr qsizetype kMaxRequestBytes = qsizetype{256} * 1024;  // ANTS-1659

// Written directly, not through the reply channel: no request was
// dispatched, so none ends here (ANTS-5320's in-flight count).
void refuseOversized(const QJsonValue &id) {
    const QJsonObject error{
        {"code", -32600},
        {"message",
         QStringLiteral("request exceeds the %1-byte ceiling; discarded").arg(kMaxRequestBytes)}};
    writeStdout(QJsonDocument(QJsonObject{{"jsonrpc", "2.0"}, {"id", id}, {"error", error}})
                    .toJson(QJsonDocument::Compact) + '\n');
}

// ANTS-1659 — splits stdin into request lines, under the same ceiling the
// socket enforces. The socket disconnects; stdio cannot reconnect, so an
// over-ceiling line is refused once and never parsed. It applies to a whole
// line in the buffer and to one still arriving, whose rest is then skipped up
// to its newline. The refusal carries the line's id where it can be read
// (ANTS-4709): at once from the head, else at the newline from the tail.
class RequestLineFramer {
public:
    template <typename OnLine>
    void feed(const char *data, qsizetype size, OnLine &&onLine) {
        m_pending.append(data, size);
        if (m_discarding && !finishDiscard()) return;
        qsizetype nl;
        while ((nl = m_pending.indexOf('\n')) >= 0) {
            if (nl > kMaxRequestBytes) {
                const QByteArray line = m_pending.left(nl);
                const QJsonValue head = idAtHead(line);
                refuseOversized(head.isNull() ? idAtTail(line) : head);
            } else {
                const QByteArray line = m_pending.left(nl).trimmed();
                if (!line.isEmpty()) onLine(line);
            }
            m_pending.remove(0, nl + 1);
        }
        if (m_pending.size() > kMaxRequestBytes) startDiscard();
    }

private:
    void startDiscard() {
        const QJsonValue head = idAtHead(m_pending);
        m_discardRefused = !head.isNull();
        if (m_discardRefused) refuseOversized(head);
        m_discardTail = m_pending.right(kIdWindowBytes);
        m_pending.clear();
        m_discarding = true;
    }

    // False while the over-ceiling line's newline has not arrived.
    bool finishDiscard() {
        const qsizetype nl = m_pending.indexOf('\n');
        m_discardTail = (m_discardTail + m_pending.left(nl < 0 ? m_pending.size() : nl))
                            .right(kIdWindowBytes);
        if (nl < 0) { m_pending.clear(); return false; }
        m_pending.remove(0, nl + 1);
        if (!m_discardRefused) refuseOversized(idAtTail(m_discardTail));
        m_discarding = false;
        return true;
    }

    QByteArray m_pending;
    bool m_discarding = false;      // inside an over-ceiling line
    bool m_discardRefused = false;  // its refusal already went out, by head id
    QByteArray m_discardTail;       // its last bytes, where a trailing id sits
};

// ANTS-6643 — a verb still running would hold ~ClaudeIntegration's worker join
// for ever, so a timed-out `--call` exits without unwinding.
int runCallOrExit(const mcpd::CallRequest &request, ClaudeIntegration &pipeline) {
    bool timedOut = false;
    const int code = mcpd::runCall(request, pipeline, mcpd::kCallReplyTimeoutMs, &timedOut);
    if (timedOut) {
        VerifyEngine::stopGates();
        std::fflush(nullptr);
        std::_Exit(code);
    }
    return code;
}

// At most kMaxPeerProjects roots: a new root displaces the one with the
// fewest bytes, but only when it holds more; otherwise it is dropped.
void addBytes(QHash<QString, qint64> &into, const QHash<QString, qint64> &from) {
    for (auto it = from.cbegin(); it != from.cend(); ++it) {
        if (!into.contains(it.key()) && into.size() >= TokenUsageEngine::kMaxPeerProjects) {
            // ANTS-6942 — `into` is full here, so never empty; GCC 13 cannot
            // see that through QHash's iterator and warns -Wnull-dereference
            // in qhash.h. Same class as ANTS-1554, closed the same way.
#if defined(__GNUC__) && !defined(__clang__)
#  pragma GCC diagnostic push
#  pragma GCC diagnostic ignored "-Wnull-dereference"
#endif
            auto smallest = std::min_element(into.begin(), into.end());
#if defined(__GNUC__) && !defined(__clang__)
#  pragma GCC diagnostic pop
#endif
            if (smallest == into.end() || *smallest >= it.value()) continue;
            into.erase(smallest);
        }
        into[it.key()] += it.value();
    }
}

// ANTS-5311 § 2.4 — this process's usage snapshot, so the terminal's
// token_usage and savings chip count the calls served here. The lock is
// held until exit and marks the snapshot live; O_CLOEXEC keeps `rg` and
// `git` children from inheriting it and outliving us with it.
class UsageSnapshot {
public:
    UsageSnapshot(ClaudeIntegration &pipeline, QCoreApplication &app)
        : m_pipeline(pipeline) {
        // ensurePrivateDir creates it 0700 from the start; mkpath + chmod left a
        // window at the umask's mode in which other users could list it.
        if (ensurePrivateDir(m_dir)) {
            const QByteArray lockPath = QFile::encodeName(filePath(QStringLiteral(".lock")));
            m_lock = ::open(lockPath.constData(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
            if (m_lock >= 0 && ::flock(m_lock, LOCK_EX) != 0) {
                ::close(m_lock);
                m_lock = -1;
            }
        }
        if (m_lock < 0)
            std::fprintf(stderr, "ants-mcpd: usage snapshots disabled (cannot lock in %s)\n",
                         qPrintable(m_dir));
        write();   // at once, so a lock with no json lasts only a moment

        m_flush.setSingleShot(true);
        m_flush.setInterval(2000);
        QObject::connect(&m_flush, &QTimer::timeout, &app, [this] { write(); });
        // Started, never restarted: a busy helper still writes every 2 s.
        QObject::connect(&pipeline, &ClaudeIntegration::tokensSavedUpdated, &app,
                         [this] { if (!m_flush.isActive()) m_flush.start(); });
        QObject::connect(&pipeline, &ClaudeIntegration::tokenSessionEnding, &app, [this] {
            TokenUsageEngine::addCounters(m_accTools, m_pipeline.tokenUsageCounters());
            addBytes(m_accBytes, m_pipeline.sessionSavedBytesByProject());
        });
        QObject::connect(&app, &QCoreApplication::aboutToQuit, &app, [this] { write(); });
    }

private:
    QString filePath(const QString &suffix) const {
        return m_dir + QLatin1Char('/') + m_stem + suffix;
    }

    void write() {
        if (m_lock < 0) return;
        QHash<QString, TokenUsageEngine::ToolCounter> tools = m_accTools;
        TokenUsageEngine::addCounters(tools, m_pipeline.tokenUsageCounters());
        QHash<QString, qint64> bytes = m_accBytes;
        addBytes(bytes, m_pipeline.sessionSavedBytesByProject());
        QSaveFile f(filePath(QStringLiteral(".json")));
        if (!f.open(QIODevice::WriteOnly)) return;
        f.write(QJsonDocument(TokenUsageEngine::snapshotToJson(
                    tools, bytes, QCoreApplication::applicationPid(), m_startedMs,
                    QDateTime::currentMSecsSinceEpoch(), m_parentPid, m_clientTag))
                    .toJson(QJsonDocument::Compact));
        f.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
        f.commit();
    }

    ClaudeIntegration &m_pipeline;
    const QString m_dir = TokenUsageEngine::peerSnapshotDir();
    const qint64 m_startedMs = QDateTime::currentMSecsSinceEpoch();
    const QString m_stem = QStringLiteral("%1-%2")
        .arg(QCoreApplication::applicationPid()).arg(m_startedMs);
    // ANTS-7802 — read once at start: a helper whose parent exits is adopted
    // by another process.
    const qint64 m_parentPid = getppid();
    const QString m_clientTag = qEnvironmentVariable("ANTS_CLIENT_TAG");
    int m_lock = -1;
    // Sessions ended by a second `initialize` in this process, so a reset of
    // the pipeline's tracker loses nothing.
    QHash<QString, TokenUsageEngine::ToolCounter> m_accTools;
    QHash<QString, qint64> m_accBytes;
    QTimer m_flush;
};

// ANTS-5171 — the prompt hook's half of Go Back. Prints nothing: its output
// would reach Claude.
int snapshotTurn() {
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    if (!Config().claudeTurnSnapshots()) return 0;
    QFile in;
    if (!in.open(stdin, QIODevice::ReadOnly)) return 0;
    const turnsnapshot::Taking what = turnsnapshot::fromHookPayload(in.readAll(), nowMs);
    if (!turnsnapshot::take(what).pruneDue) return 0;
    // Apart from this process, which Claude is waiting for.
    QProcess prune;
    prune.setProgram(QCoreApplication::applicationFilePath());
    prune.setArguments({QStringLiteral("--snapshot-prune"), what.cwd});
    prune.setStandardInputFile(QProcess::nullDevice());
    prune.setStandardOutputFile(QProcess::nullDevice());
    prune.setStandardErrorFile(QProcess::nullDevice());
    prune.startDetached();
    return 0;
}

}  // namespace

int main(int argc, char **argv) {
    AppImageEnv::dropForeignImage();
    // ANTS-5340 — before anything reads stdin or the config: Help → About
    // asks this on every open.
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--version") == 0) {
            writeStdout(mcpd::versionLine().toUtf8() + '\n');
            return 0;
        }
    }

    if (argc > 1 && std::strncmp(argv[1], "--snapshot-", 11) == 0) {
        const QCoreApplication app(argc, argv);
        if (std::strcmp(argv[1], "--snapshot-turn") == 0) return snapshotTurn();
        if (std::strcmp(argv[1], "--snapshot-prune") == 0 && argc == 3)
            turnsnapshot::prune(QString::fromLocal8Bit(argv[2]), QDateTime::currentMSecsSinceEpoch());
        return 0;
    }

    // ANTS-5506 — read before stdin, like --version: `--call` never serves stdio.
    QStringList cliArgs;
    for (int i = 1; i < argc; ++i) cliArgs << QString::fromLocal8Bit(argv[i]);
    const mcpd::CallRequest callRequest = mcpd::parseCallRequest(cliArgs);

    QCoreApplication app(argc, argv);
    // Same name as the terminal, so every AppConfigLocation path agrees.
    app.setApplicationName(QStringLiteral("Ants Terminal"));
    app.setApplicationVersion(QStringLiteral(ANTS_VERSION));

    const QByteArray debugSpec = qgetenv("ANTS_DEBUG");
    if (!debugSpec.isEmpty())
        DebugLog::setActive(DebugLog::parseCategories(
            QString::fromLocal8Bit(debugSpec)));

    // § 2.3 — the same config the terminal reads, including the master gate.
    // Read once: a Settings change reaches this process on the next client
    // reconnect, which starts a fresh one.
    // ANTS-5506 § 2.1 — `--call` turns terse responses and offload off, so a
    // script reads the whole envelope, empty `findings` included.
    const Config config;
    mcp::setTerseDefault(!callRequest.isCall && config.claudeMcpTerseResponses());
    mcp::setHintLatchEnabled(config.claudeMcpHintLatch());
    mcp::setOffloadConfig(!callRequest.isCall && config.claudeMcpOffloadLargeResults(),
                          config.claudeMcpOffloadThresholdBytes(),
                          config.claudeMcpOffloadHeadBytes());
    mcp::spillSweep();
    CacheSweep::sweepDerivedProjectCaches();
    const mcp::ProjectQueryConfig projectQuery{
        config.claudeMcpProjectQueryEnabled(),
        config.claudeMcpProjectQueryTimeoutMs(),
        config.claudeMcpProjectQueryResultCapBytes()};

    // ANTS-6939 — rc before pipeline, so it is destroyed after it: pipeline's
    // workers run verb jobs and the idle hook that call into rc, and
    // ~ClaudeIntegration joins them. rc's destructor never calls pipeline.
    ants::ServerCwdRootProvider roots;
    RemoteControl rc(nullptr, nullptr, &roots);

    ClaudeIntegration pipeline;
    pipeline.setMcpEnabled(config.claudeMcpEnabled());
    pipeline.setServerName(QStringLiteral("ants-mcpd"));

    // ANTS-1337 — verify_changes is served here, so it needs the trust gate
    // the terminal wires too. Without a client, VerifyEngine honours a repo's
    // .ants/verify.json unconditionally. There is no window to prompt from,
    // so ANTS-5464 asks the running terminal to prompt, and trusts only what
    // then lands in verify-trust.json. With no terminal the answer is
    // Headless and the engine falls back to auto-detect.
    rc.setVerifyTrustClient(std::make_unique<mcpd::ForwardingTrustClient>());
    rc.setMcpVerbVocabularyProvider(
        [&pipeline] { return pipeline.registeredToolNames(); });
    // ANTS-5506 — doc_facts' argument map: the copy tools/list publishes.
    rc.setMcpVerbArgsProvider([&pipeline] { return pipeline.verbArgsSnapshot(); });
    // ANTS-5208 — the shared lane fills rc's parse caches; it frees them once
    // it has nothing queued, so an idle server does not hold a whole roadmap.
    pipeline.setSharedLaneIdleHook([&rc] { rc.releaseIdleCaches(); });

    mcp::RegistryHost host;
    host.ci    = &pipeline;
    host.roots = &roots;
    host.projectQueryConfig = [projectQuery]() -> std::optional<mcp::ProjectQueryConfig> {
        return projectQuery;
    };
    mcp::registerProjectScopedVerbs(pipeline, [&rc] { return &rc; }, host);
    // ANTS-5734 § 2.8 — the verbs only this process serves, registered before
    // the `--call` return so the script form reaches them (INV-21). trace reads
    // roadmap_items the way roadmap_query does: the store, else the file.
    trace::Env traceEnv;
    traceEnv.roadmapBullets = [&rc](const QString &root, QString *error) {
        return rc.roadmapBulletsForTrace(root, error);
    };
    // ANTS-7223 — held here too, so that the end of input closes its windows.
    const auto secrets = std::make_shared<SecretRequests>();
    mcp::registerMcpdOnlyVerbs(pipeline, host, std::move(traceEnv), secrets);

    // ANTS-5506 — everything above is shared with stdio mode. `--call` builds
    // no forwarder and no usage snapshot, which is why it returns here.
    if (callRequest.isCall) {
        // ANTS-1108 — Ctrl+C, or the Workflow window's Stop, ends the check
        // being run too. Set up from the event loop, which only a verb on a
        // worker thread reaches: until then a signal ends the process at once,
        // where a handler would wait for stdin.
        QTimer::singleShot(0, &app, [&app] {
            ants::onQuitSignal(&app, [] {
                VerifyEngine::stopGates();
                std::_Exit(130);
            });
        });
        return runCallOrExit(callRequest, pipeline);
    }

    // ANTS-4659 — the undeclared-argument survey. Set after the `--call`
    // return, so tests that run `--call` never write the user's file.
    pipeline.setUndeclaredArgsLedgerPath(McpUndeclaredArgs::defaultLedgerPath());

    // § 2.5 — every terminal-scoped verb goes to the terminal, whole.
    mcpd::Forwarder forwarder;
    QSet<QString> forwarded;
    for (const QString &name : mcp::terminalScopedVerbNames()) forwarded.insert(name);
    pipeline.setForwarder(forwarded,
        [&forwarder, &pipeline](const QByteArray &line, ClaudeIntegration::ForwardReplyFn onReply,
                                ClaudeIntegration::ForwardFailFn onFail) {
            // ANTS-5262 — the terminal counts only its own calls, so its
            // token_usage reply gets this session's figures (INV-11). The
            // snapshot is taken now; a reset waits for the terminal's answer.
            // ANTS-6850 — the terminal answers whole and the narrowing is
            // done here, after the overlay (INV-12).
            const QJsonObject params = QJsonDocument::fromJson(line).object()
                                           .value(QStringLiteral("params")).toObject();
            if (params.value(QStringLiteral("name")).toString() != QLatin1String("token_usage")) {
                forwarder.forward(line, std::move(onReply), std::move(onFail));
                return;
            }
            const QJsonObject args = pipeline.coerceArgsFor(
                QStringLiteral("token_usage"), params.value(QStringLiteral("arguments")).toObject());
            const bool reset = args.value(QStringLiteral("reset")).toBool();
            TokenUsageEngine::Snapshot mine = pipeline.tokenUsageReport(
                args.value(QStringLiteral("include_zero")).toBool());
            // ANTS-5776 — this helper's parent is the Claude process the Bash
            // hook names in each tally row, so raw_side is this session's.
            QJsonObject raw = TokenUsageEngine::rawSideFromTally(
                TokenUsageEngine::rawTallyPath(), qint64(getppid()), mine.sinceUnixMs);
            onReply = [inner = std::move(onReply), &pipeline, reset, args,
                       mine = std::move(mine), raw = std::move(raw)](
                          const QByteArray &reply) {
                // A refused reset cleared nothing over there, so nothing here.
                if (reset && TokenUsageEngine::replyOk(reply)) pipeline.resetTokenUsage();
                inner(TokenUsageEngine::narrowForCaller(
                    TokenUsageEngine::overlaySessionOnReply(reply, mine, raw), args));
            };
            forwarder.forward(TokenUsageEngine::wholeReportRequest(line),
                              std::move(onReply), std::move(onFail));
        });

    // ANTS-5736 — after every verb, forwarded ones included, is registered.
    // Claude Code starts this process in the session's folder, so its cwd
    // names the project whose transcripts say which tools it loads.
    {
        const QStringList names = pipeline.registeredToolNames();
        pipeline.setInitializeInstructions(mcp::loadHintText(mcp::recentlyLoadedTools(
            mcp::transcriptDirFor(QDir::currentPath()),
            QSet<QString>(names.cbegin(), names.cend()))));
    }

    UsageSnapshot usage(pipeline, app);

    // SIGTERM / SIGINT reach aboutToQuit, so a client that stops the server by
    // signal still gets the final write.
    ants::onQuitSignal(&app, [] { QCoreApplication::quit(); });

    // ANTS-5320 — stdin EOF ends reading, not the process. Every dispatched
    // line ends in exactly one reply() or finish(); off-thread and forwarded
    // replies land through the event loop after the read that dispatched
    // them, so quitting on EOF dropped them. The server quits once nothing is
    // in flight, or after kEofGraceMs if a handler never ends its request.
    int inFlight = 0;
    bool stdinClosed = false;
    constexpr int kEofGraceMs = 60000;
    QTimer eofGrace;
    eofGrace.setSingleShot(true);
    QObject::connect(&eofGrace, &QTimer::timeout, &app, [&inFlight] {
        std::fprintf(stderr, "ants-mcpd: %d request(s) unanswered %d s after stdin closed; exiting\n",
                     inFlight, kEofGraceMs / 1000);
        QCoreApplication::quit();
    });
    const auto requestEnded = [&] {
        if (inFlight > 0) --inFlight;
        if (stdinClosed && inFlight == 0) QCoreApplication::quit();
    };

    // One channel for the whole session: replies may arrive out of order, and
    // JSON-RPC matches them by id.
    McpReplyChannel out(
        [&requestEnded](const QByteArray &line) { writeStdout(line); requestEnded(); },
        [&requestEnded] { requestEnded(); }, [] { return true; });

    RequestLineFramer framer;
    QSocketNotifier stdinNotifier(STDIN_FILENO, QSocketNotifier::Read);
    QObject::connect(&stdinNotifier, &QSocketNotifier::activated, &app,
                     [&](QSocketDescriptor, QSocketNotifier::Type) {
        char chunk[65536];
        const ssize_t n = ::read(STDIN_FILENO, chunk, sizeof(chunk));
        if (n < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK))
            return;  // nothing to read just now; the notifier fires again
        if (n <= 0) {
            // EOF or error: no more requests. Answer the ones in flight first
            // (ANTS-5320); a line with no newline before EOF is not a request.
            stdinNotifier.setEnabled(false);
            stdinClosed = true;
            secrets->closeAll();   // their calls are answered, and nobody waits
            if (inFlight == 0) QCoreApplication::quit();
            else eofGrace.start(kEofGraceMs);
            return;
        }
        framer.feed(chunk, n, [&](const QByteArray &line) {
            ++inFlight;
            pipeline.handleMcpLine(line, &out);
        });
    });

    const int exitCode = QCoreApplication::exec();
    // Teardown joins the workers, so a verb that never returns would keep this
    // process alive past stdin's end or a signal. A cancelled call's worker
    // still runs and is not in `inFlight` (ANTS-8132).
    constexpr unsigned kTeardownSeconds = 10;
    ants::armExitDeadline(kTeardownSeconds);
    return exitCode;
}
