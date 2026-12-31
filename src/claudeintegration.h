// Follows Claude Code in the active tab, and defines and dispatches the MCP
// tools.

#pragma once

#include <QObject>
#include <QTimer>
#include <QJsonObject>
#include <QJsonArray>
#include <QFileSystemWatcher>
#include <QHash>
#include <QSet>
#include <QList>
#include <QQueue>
#include <QMutex>
#include <QLocalServer>
#include <QLocalSocket>
#include <QDateTime>

#include <algorithm>
#include <QPointer>
#include <QAtomicInt>
#include <QThread>
#include <QElapsedTimer>
#include <QJsonValue>
#include <QJsonDocument>

#include <optional>

#include "mcptoolsink.h"   // ANTS-4932 § 2.3
#include "tokenusageengine.h"
// ANTS-3611 — for AuditRunner::kAggregateCapMs. Header-only constant; no
// link dependency on ants_audit_lib is implied.
#include "auditrunner.h"

#include <array>
#include <functional>
#include <map>

class TerminalWidget;

// Metadata for a single Claude Code session
struct ClaudeSession {
    QString sessionId;
    QString projectPath;     // decoded real path (e.g. $HOME/projects/myapp)
    QString projectEncoded;  // encoded dir name (e.g. -home-user-projects-myapp)
    QString transcriptPath;  // full path to .jsonl file
    QString name;            // session name (from metadata, if any)
    QString firstMessage;    // first user message (summary)
    QDateTime lastModified;
    qint64 sizeBytes = 0;
    bool isActive = false;   // currently running
    // ANTS-5092 — the Projects dialog looked the summary up already, so an
    // empty firstMessage is the answer, not a reason to read again.
    bool summaryLoaded = false;
};

// A project with its sessions
struct ClaudeProject {
    QString path;            // decoded real path
    QString encodedName;     // encoded dir name
    QString memorySnippet;   // first few lines of MEMORY.md
    QList<ClaudeSession> sessions;
    QDateTime lastActivity;  // most recent session date
};

// Claude Code state detected from process inspection + hooks
enum class ClaudeState {
    NotRunning,
    Idle,
    Thinking,
    ToolUse,
    Compacting,   // /compact in flight — detected from transcript or PreCompact hook
};

// Result of parsing a transcript tail. Populated by
// ClaudeIntegration::parseTranscriptTail — a pure helper shared by the
// active-tab ClaudeIntegration (which emits stateChanged etc.) and the
// per-tab ClaudeTabTracker (which stores one of these per tab without
// any emit).
struct ClaudeTranscriptSnapshot {
    bool hasEvents = false;        // true iff tail parsed at least one event
    bool stateDetermined = false;  // true iff the tail holds an assistant/user/human/attachment record
    ClaudeState state = ClaudeState::NotRunning;
    QString tool;                  // non-empty iff state == ToolUse
    QString detail;                // short human-readable label ("thinking", "Bash", …)
    // Tokens in the context: input + cache_creation_input + cache_read_input
    // + output of the newest event carrying usage, plus an estimate for the
    // user and tool-result records after it (ANTS-5682); -1 when none was
    // observed.
    qint64 contextTokens = -1;
    // True when contextTokens includes that estimate.
    bool contextEstimated = false;
    bool planMode = false;         // result of the latch + most-recent permission-mode
    bool auditing = false;         // /audit turn in flight
    QJsonObject toolUseBlock;      // raw tool_use block for updateTouchedFiles; empty if N/A
};

// ANTS-4932 — where MCP replies go. The terminal makes one per connected
// socket (one request, one reply, then the connection closes); ants-mcpd makes
// one for stdout that lives the whole session. The pipeline holds it through a
// QPointer, so a peer that has gone takes its channel with it.
class McpReplyChannel : public QObject {
public:
    using Writer = std::function<void(const QByteArray &line)>;
    McpReplyChannel(Writer write, std::function<void()> finish,
                    std::function<bool()> open, QObject *parent = nullptr)
        : QObject(parent), m_write(std::move(write)),
          m_finish(std::move(finish)), m_open(std::move(open)) {}
    bool isOpen() const { return m_open(); }
    // Writes one reply line, terminator included, and ends the request.
    void reply(const QByteArray &line) { m_write(line); }
    // Ends the request with no reply (a JSON-RPC notification).
    void finish() { m_finish(); }
private:
    Writer m_write;
    std::function<void()> m_finish;
    std::function<bool()> m_open;
};

// Comprehensive Claude Code integration for Ants Terminal
class ClaudeIntegration : public QObject, public mcp::ToolSink {
    Q_OBJECT

public:
    explicit ClaudeIntegration(QObject *parent = nullptr);
    ~ClaudeIntegration() override;

    // Process detection: check if Claude Code is running under given shell PID
    void setShellPid(pid_t pid);

    // ANTS-1131 — prune the per-PID plan-mode cache when a tab closes.
    // Without this, m_planModeByPid grows monotonically over a long
    // session and Linux PID reuse can poison a fresh shell with a
    // stale plan-mode flag from a closed Claude tab. MainWindow::closeTab
    // calls this alongside m_claudeTabTracker->untrackShell(pid).
    void forgetShell(pid_t pid);
    ClaudeState currentState() const { return m_state; }
    const QString &currentTool() const { return m_currentTool; }
    int contextPercent() const { return m_contextPercent; }
    // Tokens the focused session's context holds; 0 when none is known.
    qint64 contextTokens() const { return m_contextTokens; }
    // True when contextTokens() includes an estimate (ANTS-5682).
    bool contextEstimated() const { return m_contextEstimated; }
    // How full a chat of `tokens` is, in whole percent up to 100.
    static int contextPercentOf(qint64 tokens, qint64 window) {
        return static_cast<int>(std::min<qint64>(100, tokens * 100 / window));
    }
    // The window contextPercent is measured against: the chat's own, or the
    // setting where Claude Code has not told it. Setting it recomputes the
    // percentage and re-emits contextUpdated.
    static constexpr qint64 kDefaultContextWindowTokens = 1'000'000;
    qint64 contextWindowTokens() const { return m_contextWindowTokens; }
    void setContextWindowTokens(qint64 tokens);
    // ANTS-5683 — drop the reading when the Claude it came from is gone
    // (exited or replaced), and emit contextUpdated(0) so the meter hides.
    void clearContextReading();
    // ANTS-5747 — set the reading from one kept elsewhere (the tab tracker's
    // copy for the newly focused tab) and emit contextUpdated. A seed of zero
    // or less changes nothing.
    void seedContextReading(qint64 tokens, bool estimated);
    bool planMode() const { return m_planMode; }

    // session_id from the most recent hook event. Updated before any
    // signal is emitted by processHookEvent, so handlers of those
    // signals (e.g. permissionRequested) can read it to route the event
    // to the correct per-shell tracker entry in multi-Claude layouts.
    // Empty if no hook has fired yet.
    const QString &lastHookSessionId() const { return m_lastHookSessionId; }

    // Session transcript. `projectCwd` scopes the lookup to the
    // Claude project directory matching the caller's working tree —
    // walks up `projectCwd` and checks each ancestor's encoded form
    // against `~/.claude/projects/<encoded>/`, returning the newest
    // `*.jsonl` from the deepest match. Empty `projectCwd` returns
    // empty (ANTS-5092): there is no unscoped fallback.
    QString activeSessionPath(const QString &projectCwd) const;
    // Project-scoped form of the lookup, exposed as a free static so
    // ClaudeTabTracker (and any future caller without a ClaudeIntegration
    // handle) can resolve a per-shell transcript without drilling into
    // private state. Same walk-up semantics as activeSessionPath's
    // non-empty branch — returns empty if no ancestor has an encoded
    // project directory under `~/.claude/projects/`.
    //
    // ANTS-1163 (2026-05-07) — two-layer freshness filter:
    //
    //   * `minLastEventMs` (process-anchored identity): when > 0, drop
    //     candidate JSONLs whose effective last-event ms is < this
    //     boundary. Pass `processStartTimeMs(claudePid)` here.
    //   * `nowMs` (liveness floor): when > 0, drop candidate JSONLs
    //     whose effective last-event ms is older than `nowMs` less 24 h
    //     (kStaleMaxMsWithPid), or less 5 minutes (kStaleMaxMsNoPid) when
    //     `minLastEventMs` is 0.
    //
    // "Effective last-event ms" is `lastEventTimestampMs(path)` if it
    // returns > 0, else `QFileInfo::lastModified()`. Surviving
    // candidate with the largest effective ms wins.
    //
    // Both default to 0 → legacy newest-by-mtime behaviour.
    static QString sessionPathForCwd(const QString &projectCwd,
                                      qint64 minLastEventMs = 0,
                                      qint64 nowMs = 0);

    // ANTS-6747, ANTS-6751 — the transcript of the session `claudePid` is in now, when
    // that is not `boundPath`: `<boundPath's dir>/<sessionId>.jsonl`, with
    // the id read from `<sessionsDir>/<claudePid>.json`, which Claude Code
    // rewrites on /clear. Empty when the id is unchanged, missing or not a
    // plain session id, or when that transcript does not exist yet.
    static QString liveSessionTranscript(const QString &boundPath, pid_t claudePid,
                                         const QString &sessionsDir);

    // ANTS-7918 — whether the Claude Code process `claudePid` is waiting on
    // the user, from the "status" Claude Code writes to
    // `<sessionsDir>/<claudePid>.json`: true for "waiting", false for "busy"
    // or "idle". The field is undocumented, so anything else gives nothing:
    // no file, no field, another value, or a "procStart" that is not this
    // process's start time (a file left behind under a reused PID).
    static std::optional<bool> sessionWaiting(pid_t claudePid, const QString &sessionsDir);

    // ANTS-7883 — the session `claudePid` is in now and whether it is idle,
    // from the same file and with the same checks. An empty id when it
    // records none.
    struct RecordedSession { QString id; bool idle = false; };
    static RecordedSession recordedSession(pid_t claudePid, const QString &sessionsDir);

    // ANTS-4457 — whether Claude Code's own records place `sessionId` in
    // another tab of this Ants: a process recording that id in `sessionsDir`
    // descends from Ants but from none of `tabShells`, the shells of the
    // current tab's panes. False when it is this tab's, or when nothing says
    // whose it is (no record yet, or a Claude under a tmux server).
    static bool sessionInAnotherTab(const QString &sessionId,
                                    const QList<pid_t> &tabShells,
                                    const QString &sessionsDir);

    // `pid`'s start, field 22 of /proc/<pid>/stat (clock ticks since boot);
    // nothing when the process is gone or the line does not parse.
    static std::optional<qulonglong> processStartTicks(pid_t pid);

    // Wall-clock epoch ms when `pid` started, derived from
    // /proc/<pid>/stat field 22 (starttime in clock ticks since boot)
    // and /proc/stat's `btime` (boot time epoch). Returns 0 if the
    // PID is dead, /proc isn't mounted, or parsing fails. Stateless,
    // safe to call from any thread.
    // Also keep the exact start tick when the caller needs to check identity later.
    static qint64 processStartTimeMs(pid_t pid, qulonglong *ticks = nullptr);

    // Most recent ISO 8601 `timestamp` field in the JSONL tail at
    // `path`. Walks backwards from EOF over the last 32 KB (widening
    // when that holds no timestamped record), parsing
    // each line as JSON, returning the first `timestamp` that parses
    // successfully (skipping metadata events like `last-prompt`,
    // `permission-mode`, `file-history-snapshot`, `ai-title` that
    // have no `timestamp` field). Returns 0 if no timestamped event
    // is found in the tail window. Used by sessionPathForCwd to
    // anchor freshness against transcript content rather than mtime.
    static qint64 lastEventTimestampMs(const QString &path);

    // Walk the children of `shellPid` via /proc/<pid>/task/<pid>/children
    // and return the pid of the first child that looks like a Claude Code
    // process — argv[0] basename matches `claude` / `claude-code`, OR a
    // node/deno/bun launcher with a `claude`/`claude-code` script in
    // argv[1..]. Returns 0 if no such child exists or if /proc isn't
    // mounted. Stateless, safe to call from any thread.
    //
    // Extracted from
    // ClaudeIntegration::pollClaudeProcess and
    // ClaudeTabTracker::detectClaudeChild, which carried two near-
    // identical copies of this walk. Rule of three (two near-identical
    // copies plus the obvious next caller — the planned local-subagent
    // framework) says extract now.
    // ANTS-5089 — `scanOrphans` false skips the /proc ppid scan, which reads
    // every process's stat file; the per-thread children fast path still
    // runs. The periodic callers ask for the scan only while a Claude child
    // is tracked or once every kOrphanScanEveryPolls polls.
    // ANTS-7343 — the scan reads a parent-to-children map of /proc. A poll
    // over several tabs passes `procCache`: the first scan that needs the map
    // builds it there, and the rest of that poll reuse it.
    using ProcChildren = QHash<pid_t, QList<pid_t>>;
    // Whether a /proc/<pid>/cmdline is Claude Code's.
    static bool isClaudeCommandLine(const QByteArray &cmdline);
    static ProcChildren procChildren();
    static pid_t findClaudeChildPid(pid_t shellPid, bool scanOrphans = true,
                                    std::optional<ProcChildren> *procCache = nullptr);
    static constexpr int kOrphanScanEveryPolls = 5;

    // ANTS-7343 — whether a transcript lookup for `projectCwd` can find
    // anything the last one did not. sessionPathForCwd lists and stats every
    // transcript in the project folder, and the polls retry it while none is
    // bound. A retry is due when the folders the lookup reads changed (a new
    // transcript), or the transcript ~/.claude/sessions/<claudePid>.json names
    // changed (a resumed session writing to an old one), and every
    // kBackstopPolls polls whatever changed. Each yes restarts that count;
    // a new gate's first answer is yes.
    class TranscriptLookupGate {
    public:
        static constexpr int kBackstopPolls = 5;
        bool shouldLookUp(const QString &projectCwd, pid_t claudePid);
    private:
        QString m_inputs;
        int m_countdown = 0;
    };

    QJsonArray loadTranscript(const QString &path) const;
    // ANTS-5089 — the last `maxEntries` records only, for the transcript
    // dialog, which renders no more than that. Earlier records are counted by
    // walking record boundaries, not JSON-parsed, so a large transcript is not
    // parsed whole on the GUI thread. `*totalRecords` counts every non-empty
    // record, a malformed one included. ANTS-5092 — the kept records also
    // fit in `maxBytes` of transcript, oldest dropped first; the newest
    // record is always kept.
    QJsonArray loadTranscriptTail(const QString &path, int maxEntries,
                                  qint64 maxBytes, int *totalRecords) const;
    // The 20 most recently written transcripts of all projects, newest first.
    QStringList recentSessions() const;
    // ANTS-1168: project-scoped variant. When projectCwd is non-empty,
    // restrict the result to the encoded project directory matching
    // that path (or any of its ancestors); otherwise behave like the
    // unscoped recentSessions(). Used by the transcript dialog so a
    // dialog shown from tab A doesn't surface tab B's most-recently-
    // touched session.
    QStringList recentSessionsForCwd(const QString &projectCwd) const;

    // ANTS-5169 — a file whose name marks it as holding secrets: .env*,
    // *.pem, id_*. The name only, never the directory.
    static bool isSecretFileName(const QString &path);

    // Hook server (receives events from Claude Code hooks). ANTS-5144 — the
    // path is a parameter so a test can bind its own.
    static QString defaultHookSocketPath();
    bool startHookServer(const QString &socketPath = defaultHookSocketPath());
    void stopHookServer();

    // MCP server for terminal capabilities
    bool startMcpServer(const QString &socketPath);
    void stopMcpServer();

    // ANTS-5144 — whether this integration's window is on screen. The shared
    // listener prefers a visible window when it picks who serves a
    // connection. Read each time; unset reads as visible.
    void setWindowVisibleProbe(std::function<bool()> probe) {
        m_windowVisibleProbe = std::move(probe);
    }
    // ANTS-5144 — whether this integration's window tracks a Claude session.
    // A hook event goes to the window that claims its session_id. Read each
    // time; unset claims nothing.
    void setSessionOwnerProbe(std::function<bool(const QString &)> probe) {
        m_sessionOwnerProbe = std::move(probe);
    }
    // ANTS-4457 — the shells of the current tab's panes, which
    // sessionInAnotherTab() compares with. Read each time; unset, no session
    // is taken for another tab's.
    void setTabShellsProbe(std::function<QList<pid_t>()> probe) {
        m_tabShellsProbe = std::move(probe);
    }

    // ANTS-1901 — master MCP gate mirror. MainWindow seeds this from
    // Config::claudeMcpEnabled() at startup and updates it on a live
    // Settings toggle. When false, the tools/call dispatcher refuses
    // every verb with `mcp_disabled` (so a runtime toggle-off stops
    // observation immediately, without a mid-call socket teardown).
    void setMcpEnabled(bool enabled) { m_mcpEnabled = enabled; }

    // ANTS-1253: single tool-provider registry. Each handler receives
    // the JSON-RPC `arguments` object and returns the tool's response
    // as a JSON string (the dispatcher wraps it into a text content
    // block). Absorbs the per-tool setter/member triples that
    // ANTS-1244..1251 each added (12 setters → 1 registrar). The tools
    // in kInlineTools stay inline in the dispatcher — they read
    // ClaudeIntegration's own state, not an external delegate.
    //
    // ANTS-1419 — registration takes the per-tool CallerCwdContract
    // as a 2nd positional argument so the security contract is a
    // visible part of every registration block, not a separate
    // table lookup. The dispatcher consults the stored contract on
    // the registered entry; the static `callerCwdContractFor`
    // helper is preserved as a back-compat accessor for tests and
    // for tools dispatched inline (get_session_info, tool_info).
    // registerToolProvider asserts the passed contract matches the
    // static table so drift between call-site and table is loud.
    // ANTS-4932 § 2.3 — the handler and contract types live in
    // mcptoolsink.h so the registration list can run against any sink.
    using ToolHandler = mcp::ToolHandler;
    using CallerCwdContract = mcp::CallerCwdContract;
    using DispatchLane = mcp::DispatchLane;
    using OffThreadHandler = mcp::OffThreadHandler;
    using DeferredToolHandler = mcp::DeferredToolHandler;
    void registerToolProvider(const QString &name,
                              CallerCwdContract contract,
                              ToolHandler handler) override;
    // ANTS-2132 — the rc-factory overload: the handler may run off the GUI
    // thread (see OffThreadHandler in mcptoolsink.h).
    void registerToolProvider(const QString &name,
                              CallerCwdContract contract,
                              OffThreadHandler handler) override;
    // ANTS-2132 § 2.8 — a verb that replies later. Not counted against the
    // dispatch queue cap.
    void registerToolProvider(const QString &name,
                              CallerCwdContract contract,
                              DeferredToolHandler handler) override;

    // ANTS-2132 § 2.7 — runs `job` on the dispatch worker, behind any queued
    // MCP job. Counts against the § 2.6 cap until `job` returns. Returns false,
    // and `job` never runs, when the queue is full or shutdown has begun. The
    // remote-control socket's worker routes post here. ANTS-5086 — `lane`
    // picks the worker; every lane shares the one cap (§ 2.10).
    bool postWorkerJob(std::function<void()> job,
                       DispatchLane lane = DispatchLane::Shared);
    // ANTS-5208 — runs on the shared-lane worker each time that lane has no
    // job left, so it can drop what the jobs cached on that thread. Install
    // it before the first job is posted; it is read on the worker unlocked.
    void setSharedLaneIdleHook(std::function<void()> hook) {
        m_sharedLaneIdleHook = std::move(hook);
    }

    // ANTS-2132 — everything the response pipeline needs after the tool
    // handler has produced its body. Captured by value so the reply can be
    // finished later, on the GUI thread, once the handler has run off it.
    // See docs/specs/ANTS-2132-async-mcp-dispatch.md § 2.2.
    struct McpCallContext {
        QPointer<McpReplyChannel> socket;   // ANTS-4932 — the reply channel
        QJsonValue    requestId;
        QString       toolName;
        QJsonObject   args;
        qint64        requestBytes = 0;
        bool          cachedHit    = false;
        bool          cacheable    = false;
        bool          toolHandled  = false;
        QString       dispatchResult;
        QElapsedTimer traceTimer;
        // The call's undeclared arguments, for the ANTS-4659 ledger. Computed
        // on the GUI thread (they read m_toolParamKeys); a call that has any
        // was refused before dispatch.
        QStringList   ignoredArgKeys;
        QString       toolUseId;   // ANTS-4937, see McpTraceRecord
    };

    // ANTS-5072 — what transformReply hands finishToolDispatch: the reply
    // after every body transform, plus what the GUI-thread half still needs.
    // See docs/specs/ANTS-2132-async-mcp-dispatch.md § 2.9.
    struct ReplyTransform {
        QString cacheBody;      // a handled, cacheable, uncached call only: the body
                                // after the ignored-args advisory, before the ETag step
        QString wrapped;
        bool    etagUnchanged = false;
        QString refusalCode;    // handlerRefusalCode of the transformed body; "" when none
        qint64  argBytes = 0; qint64 outBytes = 0; qint64 wrapBytes = 0;
    };
    // ANTS-5072 — the reply transforms. Reads no member, so it runs on the
    // dispatch worker for an off-thread verb and on the GUI thread otherwise.
    static ReplyTransform transformReply(const McpCallContext &ctx,
                                         QString responseText);
    // The keys McpCallContext::ignoredArgKeys carries; non-empty refuses the
    // call (ANTS-4659).
    QStringList ignoredArgKeysFor(const QString &toolName,
                                  const QJsonObject &argsObj) const;
    // ANTS-5506 — the conditional dispatch args `toolName` honours. One set
    // for the check above and for verbArgsSnapshot(), so doc_facts and the
    // dispatcher can never disagree about what a verb accepts.
    static QSet<QString> honouredDispatchArgs(const QString &toolName);
    // ANTS-5506 — verb -> every top-level argument it accepts: its schema
    // properties plus the dispatch args. A COPY published by the tools/list
    // handler under m_verbArgsMutex, so doc_lint's worker never touches
    // m_toolParamKeys (spec ANTS-3663 § 2.6). Empty before the first list.
    QHash<QString, QSet<QString>> verbArgsSnapshot() const;


    // ANTS-3661 — every MCP verb name this build answers to: the registry's
    // keys plus the ones dispatched inline (kInlineTools), which are not in it. doc_symbols excludes these from its candidate
    // harvest — they are registered by STRING and declared nowhere, so every
    // one resolves nowhere and would be reported forever. Live rather than a
    // static list, so a new verb never becomes a new false candidate.
    QStringList registeredToolNames() const;

    // ANTS-4932 — one complete request line in, its reply written to `out`
    // (now or later). The socket path and ants-mcpd's stdin both enter here.
    void handleMcpLine(const QByteArray &line, McpReplyChannel *out);

    // `args` with each value turned into the type `toolName` declares for it,
    // such as "true" into true.
    QJsonObject coerceArgsFor(const QString &toolName, const QJsonObject &args) const;

    // ANTS-4932 § 2.3 / § 2.5 — ants-mcpd only. A verb named in `names` runs
    // the master, caller_cwd and TabSpecific gates, then goes to `forwarder`
    // whole; its reply line is emitted unchanged, since the terminal's own
    // pipeline already rate-limited, cached and wrapped it. A failure comes
    // back as an envelope and is wrapped like any other refusal.
    using ForwardReplyFn = std::function<void(const QByteArray &replyLine)>;
    using ForwardFailFn  = std::function<void(const QString &envelopeJson)>;
    using Forwarder = std::function<void(const QByteArray &requestLine,
                                         ForwardReplyFn, ForwardFailFn)>;
    void setForwarder(const QSet<QString> &names, Forwarder forwarder) {
        m_forwardedTools = names;
        m_forwarder = std::move(forwarder);
    }
    // ANTS-4932 — serverInfo.name in the initialize reply.
    void setServerName(const QString &name) { m_serverName = name; }
    // ANTS-5736 — the initialize reply's `instructions`; empty, the default,
    // sends none.
    void setInitializeInstructions(const QString &text) { m_initializeInstructions = text; }
    // ANTS-4659 — where a call's undeclared argument names are recorded
    // (McpUndeclaredArgs). Empty, the default, records nothing, so a test
    // that dispatches never writes the user's survey file.
    void setUndeclaredArgsLedgerPath(const QString &path) {
        m_undeclaredArgsLedgerPath = path;
    }

    // ANTS-5464 § 2.1 — answers `ants/verifyTrustPrompt` (not a tool). It
    // runs on the Bulk worker and may block there while a prompt is open; its
    // return value is the reply's `result`. A host with none answers -32601.
    using VerifyTrustPromptHandler =
        std::function<QJsonObject(const QJsonObject &params)>;
    void setVerifyTrustPromptHandler(VerifyTrustPromptHandler handler) {
        m_verifyTrustPromptHandler = std::move(handler);
    }

    // ANTS-1404 — return the classification for `toolName`. Static
    // table inside claudeintegration_callpolicy.cpp. ANTS-1520 flipped the
    // fall-through default to Required so a new tool fails CLOSED:
    // an unclassified name refuses without caller_cwd rather than
    // silently anchoring to the focused tab. See docs/specs/ANTS-1404-per-tool-caller-cwd-contracts.md.
    static CallerCwdContract callerCwdContractFor(const QString &toolName);

    // ANTS-1357 — shared with the MainWindow lambdas that emit this
    // exact envelope when m_remoteControl is null (transient startup
    // window). The idempotent-read cache rejects this literal at
    // insert time (INV-5(b)).
    static constexpr const char *kMcpRcUnavailable =
        "{\"ok\":false,\"error\":\"remote-control unavailable\","
        "\"code\":\"no_remote_control\"}";

    // ANTS-1356 — MCP per-tool rate-limit / quota.
    //
    // Five tiers: SharedLookup, Cheap (the default), BriefAssembly,
    // Expensive and ControlPlane (uncapped). rateLimitClassFor(toolName) holds which
    // verb is in which; the caps are the kRateLimit*Cap constants.
    //
    // Sliding-window bucket per (toolName, callerCwd). Monotonic
    // clock in production via s_rateLimitClock; tests pass synthetic
    // nowMs. See docs/specs/ANTS-1356-mcp-per-tool-rate-limit.md.
    // ANTS-1629 — BriefAssembly tier. Higher cap (30/min) for brief-
    // generation verbs that fan out one-call-per-lane during a single
    // /cold-eyes (or sibling) sweep. The default `/cold-eyes` Phase-2
    // step dispatches 12-16 cold_eyes_brief calls in a single parallel
    // batch; the 10/min Expensive cap blocked the recommended pattern.
    // Cost shape: file reads + template assembly (no shell-out, no
    // subagent dispatch) — semantically closer to Cheap than Expensive,
    // but the per-call I/O justifies a tier below Cheap (60/min).
    // ANTS-7306 — SharedLookup tier (480/min) for roadmap_query, and since
    // ANTS-7815 for the code-reading verbs: parallel helpers share one caller_cwd and so one bucket, and seven of them hit
    // the 60/min Cheap cap. 480 lets eight each keep the Cheap rate.
    enum class RateLimitClass {
        Cheap, BriefAssembly, Expensive, ControlPlane, SharedLookup };
    struct RateLimitTier { int capPerWindow; qint64 windowMs; };
    static RateLimitClass rateLimitClassFor(const QString &toolName);
    static RateLimitTier  rateLimitTierFor(RateLimitClass cls);
    // ANTS-7826 — the rate_limited refusal's error text.
    static QString rateLimitMessage(const QString &toolName, const RateLimitTier &tier,
                                    qint64 retryAfterMs);

    // Returns 0 if the call is accepted (timestamp appended to bucket
    // as side-effect). Returns retry_after_ms (> 0) if refused.
    // `nowMs` is parameterised so tests can drive synthetic time.
    qint64 rateLimitCheck(const QString &toolName,
                          const QString &callerCwd,
                          qint64 nowMs);

    // ANTS-1771 — canonicalise a caller_cwd into a stable rate-limit
    // bucket key (existing path → canonicalFilePath; non-existent →
    // QDir::cleanPath lexical fallback so synonyms still collapse).
    // Static + pure so the dedup logic is unit-testable.
    static QString canonicaliseCallerKey(const QString &callerCwd);

    // Test-only probes (mirror the existing *ForTest convention).
    int rateLimitBucketCountForTest() const {
        return m_rateLimitBuckets.size();
    }
    int callerKeyMemoSizeForTest() const { return m_callerKeyMemo.size(); }
    static int callerKeyMemoCapForTest() { return kCallerKeyMemoCap; }
    int rateLimitBucketDepthForTest(const QString &toolName,
                                    const QString &callerCwd) const {
        const auto it = m_rateLimitBuckets.constFind(
            qMakePair(toolName, callerCwd));
        return (it == m_rateLimitBuckets.cend()) ? 0 : it->tsMs.size();
    }
    // Override per-tier caps for the duration of a test. Reset to
    // restore the kRateLimit*Cap defaults.
    static void setRateLimitCapsForTest(int cheap, int expensive);
    // ANTS-1629 — additive 3-arg overload covers the BriefAssembly tier.
    static void setRateLimitCapsForTest(
        int cheap, int briefAssembly, int expensive);
    static void resetRateLimitCapsForTest();

    // ANTS-1357 — direct cache API (test-only seam). The integration
    // with the MCP dispatch is exercised in
    // tests/features/mcp_idempotent_read_cache via these methods,
    // bypassing the QLocalSocket round-trip. See docs/specs/ANTS-1357-mcp-idempotent-read-response-cache.md.
    QString tryGetIdempotentReadCacheForTest(
        const QString &toolName, const QJsonObject &args) const {
        return tryGetIdempotentReadCache(toolName, args);
    }
    void putIdempotentReadCacheForTest(
        const QString &toolName, const QJsonObject &args,
        const QString &response) {
        maybeInsertIdempotentReadCache(toolName, args, response);
    }
    int idempotentReadCacheSizeForTest() const {
        return m_idempotentReadCache.size();
    }
    QStringList idempotentReadCacheLruForTest() const {
        return QStringList(m_idempotentReadLru.cbegin(),
                           m_idempotentReadLru.cend());
    }

    // ANTS-1284 — in-process MCP dispatch counter. recordCall is
    // invoked from the dispatch site (private member access);
    // reset/buildReport are exposed for RemoteControl::cmdTokenUsage
    // and for tests. Reset additionally fires on MCP `initialize`
    // (Claude Code session start) — wired in mcpInitialize.
    TokenUsageEngine::Snapshot tokenUsageReport(bool includeZero) const {
        return m_tokenUsage.buildReport(includeZero);
    }
    // ANTS-5311 — the raw counters ants-mcpd writes to its usage snapshot.
    const QHash<QString, TokenUsageEngine::ToolCounter> &tokenUsageCounters() const {
        return m_tokenUsage.counters();
    }
    void resetTokenUsage() { endTokenSession(); }  // ANTS-3572 — folds first
    // ANTS-3572 — the single production reset path: emits tokenSessionEnding
    // (a synchronous fold on MainWindow), resets the counter, then blanks the
    // chip. Every reset routes through here so the fold-before-reset ordering
    // lives in one place and a repeat call folds a 0 total (idempotent).
    void endTokenSession();
    // Test-only convenience: drive recordCall without the full MCP
    // dispatch path. Mirrors processHookEventForTest's pattern.
    // ANTS-1355 — wrapBytes + durationUs defaulted to preserve v1
    // test-callsite compatibility.
    // ANTS-1432 — `success` defaulted to true preserves v2 callsite
    // compatibility; failed-branch tests pass false explicitly.
    void recordTokenUsageForTest(const QString &toolName,
                                 qint64 bytesIn, qint64 bytesOut,
                                 qint64 wrapBytes = 0,
                                 qint64 durationUs = 0,
                                 bool   success    = true) {
        m_tokenUsage.recordCall(toolName, bytesIn, bytesOut,
                                wrapBytes, durationUs, success);
    }

    // ANTS-3579 — per-project session saved-BYTES (divided to tokens at display /
    // fold). sessionSavedBytesForProject returns 0 for an unknown root;
    // sessionSavedBytesByProject is the whole-map snapshot MainWindow's fold
    // iterates (the live map is private). See docs/specs/ANTS-3579-scope-tokens-saved-status-bar.md § 2.1/2.3.
    qint64 sessionSavedBytesForProject(const QString &root) const {
        return m_sessionSavedBytesByProject.value(root, 0);
    }
    QHash<QString, qint64> sessionSavedBytesByProject() const {
        return m_sessionSavedBytesByProject;
    }
    // ANTS-7887 — a rerooted project's live bytes follow it: each root at or
    // under `from` moves to the same path under `to`, adding to any entry
    // there; the touch sequence keeps the later value.
    void moveSessionProject(const QString &from, const QString &to);
    void addSessionSavedBytesForTest(const QString &root, qint64 bytes) {
        m_sessionSavedBytesByProject[root] += bytes;
        m_projectTouchSeq[root] = ++m_projectTouchCounter;
    }

    // ANTS-4457 — the two token_usage accounting rules, exposed as
    // statics so each is testable without driving a dispatch.
    // dispatchResultIsSuccess is a WHITELIST: a result added later
    // defaults to failure rather than silently counting as success.
    static bool dispatchResultIsSuccess(const QString &result);
    // Returns the refusal code a handler's own envelope carries, or an
    // empty string when the body is not a refusal, whatever its size; see
    // tests/features/dispatch_result_accounting/spec.md.
    static QString handlerRefusalCode(const QString &responseText);
    // ANTS-5090 — the tools/call `result` object: the wrapped body as one
    // text block, plus isError:true when refusalCode is non-empty
    // (docs/standards/mcp-error-codes.md § How a refusal reaches the client).
    static QJsonObject toolCallResult(const QString &wrapped,
                                      const QString &refusalCode);

    // ANTS-1294 — frame user-supplied MCP content as data. Wraps a
    // tools/call response payload in <ants_mcp_data tool="..."> so
    // a consuming model can syntactically distinguish "data the
    // server returned" from "instructions from the user". Embedded
    // </ants_mcp_data> close tags in the payload are replaced with
    // a sentinel to neutralise breakout. See docs/specs/ANTS-1294-mcp-output-sanitisation-frame-user.md.
    static QString wrapMcpData(const QString &toolName,
                               const QString &payload);

    // ANTS-2218 — opt-in verbatim framing for content reads (raw:true).
    // Unlike wrapMcpData, the payload is NOT scrubbed: it is emitted byte-for-
    // byte inside an unforgeable per-call nonce frame, so an agent reading
    // frame-sensitive source gets true bytes to Edit from. The default scrub
    // stays intentionally lossy/irreversible (a reversible escape a good agent
    // could invert, a hostile normalising tokeniser could invert too). See the
    // .cpp and tests/features/mcp_raw_read.
    static QString wrapMcpDataRaw(const QString &toolName,
                                  const QString &payload);

    // ANTS-1499 — ETag "304 Not Modified" pattern for read tools.
    // isEtagSupportedTool holds the allowlist. etagFor returns the sha256-hex16
    // fingerprint of the raw response bytes (stable across runs).
    // applyEtagPattern injects an `etag` field into a parseable JSON
    // envelope; when the caller passes `etag_match` matching the
    // current etag, returns a short {ok:true,unchanged:true,etag:"…"}
    // envelope instead of the full body. *unchanged is true iff the
    // short envelope path was taken (used by token_usage so cache-hit
    // accounting reflects the smaller payload).
    static bool isEtagSupportedTool(const QString &toolName);
    static QString etagFor(const QString &payload);
    static QString applyEtagPattern(const QString &toolName,
                                    const QJsonObject &args,
                                    const QString &responseText,
                                    bool *unchanged);

    // ANTS-1360 — MCP debug-log tap. The registered `mcp_trace`
    // provider lambda calls this to read a slice of the ring.
    // Filter: id >= since (INV-3 inclusive). Result envelope shape:
    //   {ok, records, next_id, ring_capacity, ring_size}
    // See docs/specs/ANTS-1360-mcp-debug-log-tap-mcp.md.
    // ANTS-4937 — with `onlyToolUses`, only the calls whose tool-use id it holds.
    QJsonObject queryMcpTrace(quint64 since, int limit,
                              const QSet<QString> *onlyToolUses = nullptr) const;

    // ANTS-1360 — test-only seam. Drive record/query/clear without
    // standing up the QLocalSocket round-trip. Mirrors ANTS-1357's
    // tryGet/maybeInsert pattern.
    void recordMcpTraceForTest(
        const QString &toolName, const QJsonObject &args,
        qint64 argBytes, qint64 respBytes, qint64 durationUs,
        bool cacheHit, const QString &result, qint64 rawBytes = -1,
        const QString &toolUseId = {}) {
        // rawBytes trails with a default so the ANTS-1360 tests that
        // predate ANTS-2135 compile unchanged; the ANTS-2135 test passes
        // it explicitly to exercise the raw-frame-size field.
        recordMcpTrace(toolName, args, argBytes, rawBytes, respBytes,
                       durationUs, cacheHit, toolUseId, result);
    }
    QJsonObject queryMcpTraceForTest(quint64 since, int limit,
                                     const QSet<QString> *onlyToolUses = nullptr) const {
        return queryMcpTrace(since, limit, onlyToolUses);
    }
    int mcpTraceSizeForTest() const {
        return m_mcpTraceRing.size();
    }
    // ANTS-5072 — the thread transformReply last ran on (ANTS-2132 § 2.9,
    // INV-18). Reset before a call so a transform that bypassed it reads null.
    static QThread *lastReplyTransformThreadForTest();
    static void resetReplyTransformThreadForTest();
    void clearMcpTraceForTest() {
        m_mcpTraceRing.clear();
        m_mcpTraceNextId = 1;
    }

    // Project/session discovery
    // ANTS-7343 — static, so the Projects dialog can run them on a worker.
    static QList<ClaudeProject> discoverProjects();
    static QString sessionSummary(const QString &transcriptPath);
    static QString projectMemory(const QString &projectEncoded);
    static QString decodeProjectPath(const QString &encoded);
    static QString encodeProjectPath(const QString &path);

    // Exposed for tests/features/claude_status_bar/. Driving the transcript
    // parser directly with a synthetic .jsonl file is how the feature test
    // exercises the full (last-event → ClaudeState) mapping without
    // spawning a real Claude Code process. Safe to call from production
    // code too (the file-watcher path uses it directly).
    void parseTranscriptForState(const QString &path);

    // Exposed for tests/features/claude_status_bar_per_tab/. Same pattern
    // as parseTranscriptForState — drives the hook dispatch that
    // onHookConnection feeds in production, so the per-tab session-id
    // gate (ANTS-1161) can be exercised without standing up a real UDS.
    void processHookEventForTest(const QJsonObject &event) {
        processHookEvent(event);
    }
    // ANTS-5144 — calls into processHookEvent, counted on entry before any
    // gate, so a test can see which of two windows received a hook event.
    int hookEventsProcessedForTest() const { return m_hookEventsProcessed; }
    // Exposed so the same test can seed a focused-tab transcript path
    // without staging a real Claude process under /proc.
    void setTranscriptPathForTest(const QString &path) {
        m_transcriptPath = path;
    }
    // ANTS-7269 — what the transcript watcher holds, and a way to add to it,
    // so a test can see a tab switch release every watched file.
    void watchTranscriptForTest(const QString &path) { m_transcriptWatcher.addPath(path); }
    QStringList watchedTranscriptsForTest() const { return m_transcriptWatcher.files(); }
    // ANTS-6533 — stands in for a poll that found the focused tab's Claude
    // but has not resolved its transcript yet.
    void setClaudePidForTest(pid_t pid) { m_claudePid = pid; }

    // Pure tail parser. Reads a 32 KiB suffix, growing up to the per-record cap
    // (kMaxTranscriptRecordBytes), of the
    // transcript file and derives the Claude Code state the tail implies.
    // latchedPlanMode is the caller's current plan-mode state: plan mode
    // persists across many turns, so if the tail window doesn't contain
    // any permission-mode event we retain the latch rather than reset.
    // Stateless — safe to call concurrently from multiple trackers.
    static ClaudeTranscriptSnapshot parseTranscriptTail(
        const QString &path, bool latchedPlanMode);

signals:
    void stateChanged(ClaudeState state, const QString &detail);
    void toolStarted(const QString &toolName, const QString &input);
    void toolFinished(const QString &toolName, bool success);
    void sessionStarted(const QString &sessionId);
    void sessionStopped(const QString &reason);
    // The first time Claude reads, edits or writes a file this session, and
    // the first Edit or Write of a file it had only read (updateTouchedFiles).
    // `edited` is true for an Edit or Write. m_touchedFiles holds the recent
    // paths, m_editedFiles the recent edited ones.
    void fileTouched(const QString &filePath, bool edited);
    // ANTS-5169 — Claude read a file isSecretFileName() matches. Fires once
    // per read the PostToolUse hook reports, not once per path like
    // fileTouched; a transcript re-parse never fires it.
    void sensitiveFileRead(const QString &filePath);
    void contextUpdated(int percent);
    // ANTS-3572 — MCP tokens-saved surfacing. tokensSavedUpdated drives the
    // status-bar chip (carries the live session total; 0 blanks it at a
    // session boundary). tokenSessionEnding is emitted synchronously by
    // endTokenSession() just before the counter resets, so MainWindow can fold
    // the still-intact total into the persisted aggregate. See ANTS-3572.
    void tokensSavedUpdated(qint64 sessionSaved);
    void tokenSessionEnding();
    void permissionRequested(const QString &tool, const QString &input);
    // ANTS-8109 — Ants's add-on sent a permission question of any session, for a
    // notice to ask it. PermissionAsk::read() reads the event.
    void permissionOffered(const QJsonObject &event);
    // ANTS-7917 — a question (AskUserQuestion) in session `sessionId` was put
    // to the user (pending) or ended: answered, refused, or the turn
    // stopped. Sent for every session, whichever tab is
    // focused, and before the cold-start gate; the receiver routes it.
    void questionPending(const QString &sessionId, bool pending);
    // Plan mode is orthogonal to tool-use state — the user toggles it
    // with Shift+Tab in the Claude Code TUI. Detected from transcript
    // `permission-mode` metadata events (mode == "plan" / "plan_mode").
    // Surfaced separately so the status bar can show "Claude: planning"
    // even while Claude is running Read/Grep tools in plan mode.
    void planModeChanged(bool active);
    // Auditing: user invoked the /audit skill in the most recent user
    // message. Detected via the same transcript-scan shape as /compact.
    // Separate signal because auditing spans many tool-use turns and
    // needs its own status-bar label.
    void auditingChanged(bool active);

private slots:
    void pollClaudeProcess();
    void onHookConnection();
    void onMcpConnection();
    // ANTS-2132 / ANTS-5072 — the GUI-thread half of the reply: the
    // idempotent-read cache insert, recordDispatch and the socket write.
    // Every path reaches it with a transformReply result.
    void finishToolDispatch(const McpCallContext &ctx, const ReplyTransform &reply);
    // ANTS-4932 — a parsed request, dispatched by method; ANTS-6223 gave each
    // method its own member below.
    void handleMcpRequest(const QJsonDocument &doc, const QByteArray &buf,
                          const QPointer<McpReplyChannel> &guard);
    // ANTS-2132 — hand a verb to the dispatch worker and return immediately.
    // false = the queue is full and the caller must refuse; the reply is NOT
    // coming. On true the worker runs `handler` and transformReply, then
    // queues finishToolDispatch back onto the GUI thread.
    bool postToolDispatch(const McpCallContext &ctx, const ToolHandler &handler,
                          DispatchLane lane);
    // ANTS-2132 — stop accepting work, refuse in-flight GUI marshals, join.
    void shutdownDispatchWorker();
    // ANTS-2132 — the JSON-RPC envelope write, shared by every method.
    static void sendMcpResponse(const QPointer<McpReplyChannel> &socket,
                                const QJsonValue &requestId,
                                const QJsonObject *result,
                                const QJsonObject *error);

private:
    // ANTS-8132 — the calls a deferred verb has yet to answer. `ended` is set
    // by the reply, or by the client's cancellation, whichever comes first.
    struct DeferredCall {
        McpCallContext        ctx;
        std::shared_ptr<bool> ended;
    };
    QList<DeferredCall> m_deferredCalls;
    void endDeferredCall(const std::shared_ptr<bool> &ended);
    void cancelDeferredCall(const QJsonValue &requestId,
                            const QPointer<McpReplyChannel> &channel);

    // ANTS-6223 — one member per MCP method, called by handleMcpRequest.
    // The first two return the JSON-RPC result; the last two write their
    // own reply, now or from a worker.
    QJsonObject mcpInitialize();
    QJsonObject mcpToolsList(const QJsonObject &request);
    // tools/list's first pass; see its definition.
    static QSet<QString> decorateToolDescriptors(QJsonArray &tools);
    // Saves the decorated tools/list for tool_info and the argument checks.
    void snapshotToolsList(const QJsonArray &tools);
    void mcpToolsCall(const QJsonObject &request, const QJsonValue &reqId,
                      const QByteArray &buf,
                      const QPointer<McpReplyChannel> &guard);
    void mcpVerifyTrustPrompt(const QJsonObject &request, const QJsonValue &reqId,
                              const QPointer<McpReplyChannel> &guard);
    // ANTS-7422 — the tools mcpToolsCall answers itself, because each reads
    // this object's own state; no provider is registered for them. The
    // dispatcher, its known-tool check and registeredToolNames read this list.
    struct InlineTool {
        const char *name;
        QString (ClaudeIntegration::*reply)(const QJsonObject &args) const;
    };
    static const std::array<InlineTool, 2> kInlineTools;
    static const InlineTool *inlineTool(const QString &name);
    QString sessionInfoReply(const QJsonObject &args) const;
    QString toolInfoReply(const QJsonObject &argsObj) const;

    void processHookEvent(const QJsonObject &event);
    // parseTranscriptForState is declared above (public, for tests).
    // ANTS-4451 — takes the EXTRACTED name and input, never a raw event.
    // The two callers speak different dialects: a transcript tool_use block
    // carries name/input, a hook event carries tool_name/tool_input. Taking
    // one object here meant one of them was always read with the wrong keys.
    void updateTouchedFiles(const QString &toolName,
                            const QJsonObject &toolInput);
    // ANTS-1161 — gate hook events on the focused tab's session.
    // The hook server is one UDS shared across every Claude under any
    // tab, so without this gate Tab B's PreToolUse would clobber the
    // singleton's m_state/m_currentTool and the bottom Claude: <state>
    // widget would paint Tab B's tool name on Tab A's focused row.
    // Returns true when `sessionId` belongs to the focused tab —
    // matches the basename of m_transcriptPath against `sessionId`
    // (Claude Code stores transcripts as `<session-uuid>.jsonl`,
    // mirroring ClaudeTabTracker::shellForSessionId). Tolerant of
    // pre-poll state: empty sessionId or empty m_transcriptPath
    // returns true so first-event behaviour is unchanged.
    bool isFocusedTabSession(const QString &sessionId) const;

    pid_t m_shellPid = 0;
    int   m_orphanScanCountdown = 0;   // ANTS-5089 — see pollClaudeProcess
    TranscriptLookupGate m_lookupGate;  // ANTS-7343 — see pollClaudeProcess
    ClaudeState m_state = ClaudeState::NotRunning;
    QString m_currentTool;
    int m_contextPercent = 0;
    // Sets m_contextPercent from m_contextTokens against
    // m_contextWindowTokens (capped at 100) and emits contextUpdated.
    void publishContextPercent();
    qint64 m_contextTokens = 0;
    bool m_contextEstimated = false;
    qint64 m_contextWindowTokens = kDefaultContextWindowTokens;
    QStringList m_touchedFiles;
    QStringList m_editedFiles;   // ANTS-6914
    bool m_planMode = false;
    bool m_auditing = false;
    // Per-shellPid plan-mode cache.
    // setShellPid(pid) used to reset m_planMode unconditionally on tab
    // switch, then rely on the next pollClaudeProcess parse to re-derive
    // it. If the new tab's transcript-tail window didn't include the
    // permission-mode toggle event (event scrolled past the tail
    // bound), m_planMode silently stayed false and the bottom status
    // dropped the "plan mode" indicator until the user toggled again.
    // Cache lets us restore the latched state across tab flips.
    QHash<pid_t, bool> m_planModeByPid;
    // session_id from the most recent hook event. Read by handlers via
    // lastHookSessionId() — see that accessor's comment.
    QString m_lastHookSessionId;

    // Process polling
    QTimer m_pollTimer;
    pid_t m_claudePid = 0;

    // Transcript parsing is event-driven (QFileSystemWatcher -> inotify) with a
    // debounce timer to coalesce streaming-output bursts, plus a slow backstop
    // tick counter that forces a re-parse every N poll cycles in case the
    // watcher missed a file-replaced event.
    QTimer m_transcriptDebounce;
    int m_transcriptBackstopTicks = 0;

    // Hook server. ANTS-5144 — non-owning: ants::LocalSocketHub owns it, and
    // other windows may be serving it.
    QLocalServer *m_hookServer = nullptr;
    QString m_hookSocketPath;
    int m_hookEventsProcessed = 0;
    int m_liveHookConnections = 0;  // ANTS-5089

    // MCP server (non-owning, as above)
    QLocalServer *m_mcpServer = nullptr;
    QString m_mcpSocketPath;
    int m_liveMcpConnections = 0;  // ANTS-5089
    // ANTS-5144 — see setWindowVisibleProbe / setSessionOwnerProbe.
    std::function<bool()> m_windowVisibleProbe;
    std::function<bool(const QString &)> m_sessionOwnerProbe;
    std::function<QList<pid_t>()> m_tabShellsProbe;   // ANTS-4457
    // ANTS-1901 — master MCP gate mirror (default true). See setMcpEnabled().
    bool m_mcpEnabled = true;
    // ANTS-4932 — see setForwarder() / setServerName().
    QSet<QString> m_forwardedTools;
    Forwarder m_forwarder;
    QString m_serverName = QStringLiteral("ants-terminal");
    QString m_initializeInstructions;   // ANTS-5736
    QString m_undeclaredArgsLedgerPath;   // ANTS-4659
    VerifyTrustPromptHandler m_verifyTrustPromptHandler;   // ANTS-5464
    // ANTS-1253: per-tool providers consolidated into a single
    // name-keyed registry. See registerToolProvider() above.
    // ANTS-1419: value type carries the per-tool CallerCwdContract
    // alongside the handler so the dispatcher can read the
    // call-site declaration without a separate table lookup.
    struct RegisteredTool {
        ToolHandler handler;
        CallerCwdContract contract = CallerCwdContract::Optional;
        // ANTS-2132 — may the dispatcher run this handler off the GUI thread?
        // Set at registration from the handler's provenance AND its contract;
        // a TabSpecific verb reads live terminal state and never qualifies.
        bool offThread = false;
        // ANTS-5086 — the worker `offThread` runs on; meaningless otherwise.
        DispatchLane lane = DispatchLane::Shared;
        // ANTS-2132 § 2.8 — set only by the DeferredToolHandler overload. When
        // set, the dispatcher calls it instead of `handler`, which is empty.
        DeferredToolHandler deferred;
    };
    std::map<QString, RegisteredTool> m_toolProviders;

    // ANTS-2132 — the dispatch workers, each started lazily on its first job
    // and joined in shutdownDispatchWorker(). The shared lane is ONE thread,
    // so its verbs run one at a time in arrival order. The bulk and verify
    // lanes have one thread each (§ 2.10, § 2.11); the read lane is a pool of
    // kReadLaneThreads. The sink lives on its thread and is what queued jobs
    // target.
    struct DispatchWorker {
        QThread *thread = nullptr;
        QObject *sink   = nullptr;
        QAtomicInt outstanding{0};   // queued plus running
    };
    static constexpr int kReadLaneThreads = 3;
    static constexpr int kFirstReadWorker = 3;   // after shared, bulk, verify
    std::array<DispatchWorker, kFirstReadWorker + kReadLaneThreads> m_workers;
    DispatchWorker &workerFor(DispatchLane lane);
    QAtomicInt m_dispatchInFlight{0};
    std::function<void()> m_sharedLaneIdleHook;     // ANTS-5208
    bool m_dispatchShuttingDown = false;
    // Counts the executing job too, so the 65th outstanding call is the first
    // refused and the boundary is stateable in a test.
    static constexpr int kMaxDispatchQueue = 64;

    // ANTS-1284 — per-tool MCP dispatch byte counters. Resets on
    // MCP `initialize` and on explicit token_usage(reset:true).
    TokenUsageEngine::Tracker m_tokenUsage;

    // ANTS-3579 — per-project session accumulator + LRU touch-seq + a bounded
    // caller_cwd→root canonicalisation memo (perf, § 6). All capped at
    // kMaxTokenProjects and cleared AFTER the fold in endTokenSession (INV-12).
    QHash<QString, qint64>  m_sessionSavedBytesByProject;  // canonicalRoot → bytes
    QHash<QString, quint64> m_projectTouchSeq;             // canonicalRoot → last touch
    QHash<QString, QString> m_callerCwdRootMemo;           // caller_cwd → canonicalRoot
    quint64                 m_projectTouchCounter = 0;
    static constexpr int    kMaxTokenProjects = TokenUsageEngine::kMaxPeerProjects;

    // ANTS-1399 — snapshot of the last `tools/list` array build,
    // populated at the end of the `tools/list` handler. `tool_info`
    // reads from this snapshot to return a single descriptor slice
    // without rebuilding the array. Lifetime: process; the
    // descriptors are built from compile-time literals so the
    // snapshot never goes stale in practice.
    mutable QJsonArray m_lastToolsList;
    // ANTS-7946 — verbs tools/list declared without `compact`; tool_info
    // leaves it out for them too.
    mutable QSet<QString> m_compactOffWire;

    // ANTS-2175 — per-verb declared inputSchema property names, rebuilt in
    // lockstep with m_lastToolsList at the end of the `tools/list` handler.
    // The dispatcher diffs an incoming call's arg keys against this set (plus
    // the universal dispatch-layer args in mcp::undeclaredArgs) and refuses a
    // call naming an undeclared one (ANTS-4659). Empty until the first
    // tools/list (Claude Code and `ants-mcpd --call` list before any call);
    // while it is empty no call is refused on this ground.
    mutable QHash<QString, QSet<QString>> m_toolParamKeys;
    // ANTS-6325 — each verb's full `properties`, for mcp::coerceArgTypes.
    mutable QHash<QString, QJsonObject> m_toolParamSchemas;
    // ANTS-5506 — see verbArgsSnapshot().
    mutable QMutex                        m_verbArgsMutex;
    QHash<QString, QSet<QString>>         m_verbArgsPublished;

    // ANTS-1357 — short-TTL idempotent-read cache.
    // Allowlist: get_cwd / get_environment / tab_list / last_audit_summary.
    // Key: SHA256-hex16(toolName + '\0' + QJsonDocument(args).toJson(Compact)).
    // INVs in docs/specs/ANTS-1357-mcp-idempotent-read-response-cache.md.
    struct IdempotentReadEntry {
        qint64  stampMs = 0;   // monotonicNowMs() (ANTS-5090)
        QString response;
    };
    mutable QHash<QString, IdempotentReadEntry> m_idempotentReadCache;
    mutable QList<QString>                      m_idempotentReadLru;
    static constexpr int    kIdempotentReadCacheCap = 32;
    static constexpr qint64 kIdempotentReadTtlMs    = 100;

    // ANTS-1356 — MCP per-tool rate-limit / quota. Per-(toolName,
    // callerCwd) sliding-window bucket. Pruned on access; empty
    // buckets auto-evict to keep the map size proportional to active
    // load. kRateLimitMapCap bounds map growth via LRU eviction.
    // See docs/specs/ANTS-1356-mcp-per-tool-rate-limit.md.
    struct RateLimitBucket {
        QQueue<qint64> tsMs;  // monotonic ms, strictly ascending
    };
    QHash<QPair<QString, QString>, RateLimitBucket> m_rateLimitBuckets;
    // ANTS-5090 — raw caller_cwd → canonical bucket key, so a repeat call
    // skips canonicaliseCallerKey's stat on the GUI thread. Stamped with the
    // rateLimitCheck clock; cleared when full.
    struct CallerKeyMemo {
        QString canon;
        qint64  stampMs = 0;
    };
    QHash<QString, CallerKeyMemo> m_callerKeyMemo;
    static constexpr int    kCallerKeyMemoCap   = 256;
    static constexpr qint64 kCallerKeyMemoTtlMs = 30'000;
    static constexpr int kRateLimitMapCap       = 256;
    static constexpr int kRateLimitSharedLookupCap  = 480;
    static constexpr int kRateLimitCheapCap         = 60;
    static constexpr int kRateLimitBriefAssemblyCap = 30;
    static constexpr int kRateLimitExpensiveCap     = 10;
    static constexpr qint64 kRateLimitWindowMs      = 60'000;

    // ANTS-1351 § 2.4 — inline in-flight gate. Consumers are `audit_run`
    // and `indie_review_dispatch`. (ANTS-1397's `test_audit_partition`
    // was a designed third consumer but was never wired — its INV-12 is
    // marked NOT IMPLEMENTED, 2026-07-25.) Key:
    // (verb, canonicalProjectRoot) → start time (ms epoch). RAII
    // guard removes the slot on return; stale-slot reaper sweeps
    // entries older than aggregate-cap + 30 s on each tryAcquire
    // so a worker-death orphan can't permanently brick the slot.
    struct InFlightSlot {
        qint64 startedMonoMs = 0;   // ANTS-5090 — the wall clock can step
    };
    mutable QHash<QPair<QString, QString>, InFlightSlot> m_verbInFlight;
    mutable QMutex                                 m_verbInFlightMutex;
    // ANTS-3611 — DERIVED from the runner's aggregate cap, never hardcoded.
    // A run may legitimately occupy its slot for the whole aggregate cap;
    // reaping earlier frees the slot under a live worker and lets a second
    // audit_run for the same root start concurrently (defeats INV-11).
    // The +30 s is worker-teardown slack.
    static constexpr qint64 kVerbInFlightReapMs =
        static_cast<qint64>(AuditRunner::kAggregateCapMs) + 30'000;
public:
    // Public for the dispatch lambdas in mainwindow.cpp. Returns
    // -1 if the slot was free (and reserved on the caller's behalf);
    // otherwise returns how many ms the run holding it has been going, which
    // the caller reports as `already_running` with running_since_ms.
    qint64 verbInFlightTryAcquire(const QString &verb,
                                  const QString &projectRoot);
    void   verbInFlightRelease(const QString &verb,
                               const QString &projectRoot);

    // ANTS-3396 — opt-in async audit_run job registry. Bounded,
    // mutex-guarded, process-lifetime (no persistence; a job_id minted
    // before a restart resolves to `expired` after). Modelled on the
    // in-flight gate above. The registry holds liveness + a cache path +
    // compact counts only — the multi-MB SARIF stays on disk in
    // `.audit_cache`. See docs/specs/ANTS-3396-opt-async-audit-run-job.md.
    struct AuditJob {
        QString     status;        // stored: "running" | "done" | "error"
                                   // ("expired" is synthesised at poll time)
        QString     root;          // canonical project root (in-flight key)
        QString     code, error;   // set on error
        qint64      startedMs = 0;
        qint64      startedMonoMs = 0;  // ANTS-5090 — reap and elapsed_ms clock
        // ANTS-6221 — set on done: AuditRunner::doneEnvelope(r), the fields
        // the synchronous reply carries, so the poll reports the same run.
        QJsonObject done;
    };
    // Register a new running job for `root`; returns its "audit-N" id, or
    // an empty string when the bounded registry is saturated with running
    // entries (caller emits `too_many_jobs`). Reaps stale entries and
    // evicts the oldest terminal entry to make room (INV-4).
    QString     auditJobRegister(const QString &root, qint64 startedMs);
    // Flip a running job to its terminal state (done/error). No-op if the
    // entry was already reaped/evicted (result stays durable on disk).
    void        auditJobComplete(const QString &jobId, const AuditJob &result);
    // Build the audit_poll envelope for `jobId`
    // (running/done/error/expired). Never refuses; a registry miss is the
    // terminal `expired` status (ok:true), not an error. `callerRoot` is the
    // caller's canonical project root: a job registered under a DIFFERENT
    // root reads as `expired` too (the process-global registry is scoped to
    // the caller's own project — no cross-project cache_path leak, and the
    // miss is indistinguishable from a genuine one so existence never leaks).
    QJsonObject auditJobPollEnvelope(const QString &jobId,
                                     const QString &callerRoot) const;
private:
    mutable QHash<QString /*job_id*/, AuditJob> m_auditJobs;
    mutable QMutex                              m_auditJobsMutex;
    quint64                 m_auditJobNextId  = 1;   // guarded by mutex
    static constexpr int    kAuditJobsMax     = 16;
    // ANTS-3611 — same derivation, same reason (see kVerbInFlightReapMs).
    static constexpr qint64 kAuditJobReapMs   = kVerbInFlightReapMs;


    // Private helpers — the test-only methods in the public section
    // delegate here, and the dispatch site in mcpToolsCall uses them
    // directly.
    static bool isIdempotentReadTool(const QString &toolName);
    static QString idempotentReadCacheKey(
        const QString &toolName, const QJsonObject &args);
    QString tryGetIdempotentReadCache(
        const QString &toolName, const QJsonObject &args) const;
    void maybeInsertIdempotentReadCache(
        const QString &toolName, const QJsonObject &args,
        const QString &response);

    // ANTS-1360 — MCP debug-log tap. Ring buffer of last
    // kMcpTraceCap tools/call dispatches. Single-threaded by INV-10
    // (Qt main thread, QLocalSocket readyRead). See
    // docs/specs/ANTS-1360-mcp-debug-log-tap-mcp.md.
    struct McpTraceRecord {
        quint64     id          = 0;
        qint64      tsMs        = 0;
        QString     tool;
        QJsonObject argKeys;
        qint64      argBytes    = 0;
        // ANTS-2135 — raw inbound JSON-RPC frame size (`buf.size()` at the
        // socket), distinct from argBytes (the post-parse `arguments` object).
        // A large-body drop shows a SMALL rawBytes (the body never arrived ⇒
        // upstream serialisation, not Ants); a large rawBytes with argBytes==2
        // would instead point at an Ants-side parse loss. -1 = not captured
        // (the test seam / non-socket callers).
        qint64      rawBytes    = -1;
        QString     argsSha16;
        qint64      respBytes   = 0;
        qint64      durationUs  = 0;
        bool        cacheHit    = false;
        QString     result;
        // ANTS-4937 — the client's id for the call (`_meta`
        // "claudecode/toolUseId"). A session and its helper agents share one
        // connection, and only the transcript of the caller holds this id.
        QString     toolUseId;
    };
    QList<McpTraceRecord>  m_mcpTraceRing;
    quint64                m_mcpTraceNextId = 1;
    static constexpr int   kMcpTraceCap     = 200;

    void recordMcpTrace(
        const QString &toolName, const QJsonObject &args,
        qint64 argBytes, qint64 rawBytes, qint64 respBytes,
        qint64 durationUs, bool cacheHit, const QString &toolUseId,
        const QString &result);

    // ANTS-1402 — single dispatch-observation hook. Both
    // m_tokenUsage.recordCall and recordMcpTrace see byte-
    // identical input. `result` is "ok" on the success path
    // and the failure code (e.g. "tool_not_found") on the
    // failure path. Every call is recorded; dispatchResultIsSuccess
    // decides which count as successful.
    void recordDispatch(
        const QString &toolName, const QJsonObject &argsObj,
        qint64 argBytes, qint64 rawBytes, qint64 outBytes,
        qint64 wrapBytes, qint64 durUs, bool cachedHit,
        const QString &toolUseId, const QString &result);
    static QJsonObject argShapeOf(const QJsonObject &args);
    static QString argsSha16Of(const QJsonObject &args);
    static QJsonObject recordToJson(const McpTraceRecord &r);

    // Session tracking
    QString m_activeSessionId;
    QString m_transcriptPath;
    QFileSystemWatcher m_transcriptWatcher;
    // Forget the followed transcript and unwatch every watched file.
    void dropTranscript();
    // ANTS-1225-INV-2 — follow `path`: drop the old transcript, watch the
    // new one, then seed state from its tail, so the UI does not show Idle
    // until the next write. The watch goes on before the parse, so a write
    // during the parse still re-arms the debounce.
    void followTranscript(const QString &path);
};
