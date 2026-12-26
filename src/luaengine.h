// Runs one plugin's Lua code in a sandbox, on its own thread.

#pragma once

#include <QString>
#include <QStringList>
#include <QObject>
#include <QHash>
#include <QJsonObject>
#include <QJsonValue>
#include <QElapsedTimer>
#include <QList>
#include <QSet>
#include <QMutex>
#include <atomic>
#include <memory>
#include <vector>

// Forward declare Lua state + activation record
struct lua_State;
struct lua_Debug;

// Event types for plugin hooks
enum class PluginEvent {
    Output,       // Terminal received output data
    Line,         // Complete line received
    Prompt,       // OSC 133 prompt detected
    KeyPress,     // Key sent to the PTY — watch-only, never cancels; needs
                  // "input.keys" (ANTS-4272; a veto is not planned, ANTS-6770)
    TitleChanged, // Window title changed
    TabCreated,   // New tab created
    TabClosed,    // Tab closed
    Keybinding,   // A manifest keybinding fired — data = action id
    Load,         // Plugin loaded (fires once per plugin VM init)
    Unload,       // Plugin about to unload (save state, cleanup)
    // 0.6.9 — trigger system bundle
    CommandFinished,      // OSC 133 D — payload "exit_code=N&duration_ms=N"; no exit_code on a bare D (ANTS-7083)
    PaneFocused,          // Tab/pane focus changed — payload = tab title
    ThemeChanged,         // Theme switched — payload = theme name
    WindowConfigReloaded, // Settings applied / config.json reloaded
    UserVarChanged,       // OSC 1337;SetUserVar=NAME=value — payload "NAME=value"
    PaletteAction,        // ants.palette.register() entry triggered — payload = action id;
                          // also a run_script trigger action, sent to every
                          // plugin with payload "actionId\tmatched"
};

// Lua scripting engine with sandboxed API.
// One instance per loaded plugin (per-plugin VM isolation) — memory budget,
// instruction hook, and event handlers all belong to this VM alone, so a
// misbehaving plugin cannot destabilize others. See PluginManager.
class LuaEngine : public QObject {
    Q_OBJECT

public:
    explicit LuaEngine(QObject *parent = nullptr);
    ~LuaEngine() override;

    // The Lua this build links, such as "5.5.1".
    static QString luaVersion();

    // Set before initialize() to tag the VM with its plugin identity + grant
    // set. Permissions are capability strings (see PLUGINS.md). An empty
    // permission list means "default surface" (the legacy API pre-v2).
    void setPluginName(const QString &name) { m_pluginName = name; }
    const QString &pluginName() const { return m_pluginName; }
    void setPermissions(const QStringList &perms) { m_permissions = perms; }
    bool hasPermission(const QString &perm) const { return m_permissions.contains(perm); }

    bool isInitialized() const { return m_state != nullptr; }

    // Memory limit for Lua allocations (default 10MB per-VM)
    static constexpr size_t MAX_LUA_MEMORY = 10 * 1024 * 1024;

    // Fire events to all registered handlers. Returns false if any handler
    // requests cancellation; no caller acts on it (a veto is not planned,
    // ANTS-6770). Runs
    // the lua_pcall loop on the owning thread; dispatchEvent() is the queued
    // worker-side wrapper. Each handler runs inside timedPcall().
    bool fireEvent(PluginEvent event, const QString &data = QString());

    // ANTS-1750 — the GUI controller (PluginManager) sets the abort flag
    // when it demotes a runaway plugin; instructionHook reads it and raises
    // luaL_error at the next VM boundary. Atomic, like the other state the
    // GUI thread touches: m_tearingDown, the dropped-message counts,
    // m_handledEvents, and uiUpdates() under its mutex. INV-5.
    void requestAbort() { m_abortRequested.store(true); }
    // ANTS-5107 — set by the controller when it starts tearing this plugin
    // down. dispatchEvent skips every queued event but Unload, and
    // instructionHook ends a running handler, so a backlog cannot hold
    // Unload past the teardown deadline.
    void beginTeardown() { m_tearingDown.store(true); }
    // Per-pcall wall-clock budget (ms). Read by the controller's health tick
    // to derive the execution-time deadline (budget + grace). Set-once,
    // before the engine is threaded.
    qint64 pcallBudgetMs() const { return m_pcallBudgetMs; }

    // ANTS-8075 — how long the current handler has waited on the GUI thread,
    // a wait still in progress included. Any thread.
    qint64 guiWaitedMs() const;

    // Per-pcall wall-clock budget (default at m_pcallBudgetMs). Plugins
    // keep the default. runQuery sets it as the project_query per-call
    // timeout, and timeout-enforcement tests drop it to a small value to
    // assert the kill path without sleeping. Applies to the next call to
    // `startPcallBudget()` (i.e. the next outer pcall launched by
    // `loadScript` or an event firing).
    void setPcallBudgetMs(qint64 ms) { m_pcallBudgetMs = ms; }

    // ANTS-5107 — per-plugin caps on what reaches the GUI thread, per
    // one-second window: ants.log (with print and warn) and ants.notify.
    // Past a cap the message is dropped and counted; the GUI controller
    // collects the counts with takeDroppedMessages() and reports them.
    static constexpr int kMaxLogsPerSecond = 100;
    static constexpr int kMaxNotificationsPerSecond = 5;
    // ANTS-6506 — distinct ants.palette.register entries one plugin may hold;
    // the next distinct one raises a Lua error.
    static constexpr int kMaxPaletteEntries = 64;
    // ANTS-8075 — the longest title, action and hotkey, in bytes, of one
    // palette entry: each is part of a one-line menu row.
    static constexpr int kMaxPaletteTitleBytes = 200;
    static constexpr int kMaxPaletteActionBytes = 200;
    static constexpr int kMaxPaletteHotkeyBytes = 64;
    // ANTS-6507 — ants.send: one message over kMaxSendBytes raises a Lua
    // error; past kMaxSendBytesPerSecond sends are dropped and counted.
    static constexpr int kMaxSendBytes = 64 * 1024;
    static constexpr int kMaxSendBytesPerSecond = 256 * 1024;
    // ANTS-8057 — a log line, or a notification's title or message, is cut to
    // this many bytes before it is queued for the GUI thread.
    static constexpr int kMaxMessageBytes = 8 * 1024;
    // ants.clipboard.write, limited as ants.send is.
    static constexpr int kMaxClipboardBytes = 1024 * 1024;
    static constexpr int kMaxClipboardBytesPerSecond = 4 * 1024 * 1024;
    static constexpr int kMaxClipboardWritesPerSecond = 100;
    // ANTS-7375 — events PluginManager::fireEvent has posted that the worker
    // has not run yet. Past kMaxQueuedEvents an event is dropped and counted,
    // so a slow handler cannot grow the queue without bound.
    static constexpr int kMaxQueuedEvents = 1024;
    bool tryQueueEvent() {
        if (m_queuedEvents.fetch_add(1, std::memory_order_relaxed) >= kMaxQueuedEvents) {
            m_queuedEvents.fetch_sub(1, std::memory_order_relaxed);
            m_droppedEvents.fetch_add(1, std::memory_order_relaxed);
            return false;
        }
        return true;
    }
    struct DroppedMessages {
        int logs = 0; int notifications = 0; int sends = 0; int events = 0;
        int clipboardWrites = 0;
    };
    DroppedMessages takeDroppedMessages() {
        return {m_droppedLogs.exchange(0), m_droppedNotifications.exchange(0),
                m_droppedSends.exchange(0), m_droppedEvents.exchange(0),
                m_droppedClipboardWrites.exchange(0)};
    }

    // ANTS-5107 — status text and palette entries wait here until the GUI
    // thread takes them, keeping only the latest status and the latest of
    // each palette entry (MainWindow keys entries by title and action). The
    // worker emits uiUpdatesPending only when the box goes from empty to
    // pending, so a flood queues one call, not one per update. Shared
    // between the worker and the GUI thread, under `mutex`.
    struct PaletteEntry { QString title; QString action; QString hotkey; };
    struct UiUpdates {
        QMutex mutex;
        bool pending = false;
        bool hasStatus = false;
        QString status;
        QList<PaletteEntry> palette;
    };
    std::shared_ptr<UiUpdates> uiUpdates() const { return m_ui; }

    // ANTS-5107 — whether `event` reaches a handler, so a broadcast can skip
    // a plugin with none. True for every event until init.lua has run, so
    // an event fired while the plugin loads still arrives.
    bool handlesEvent(PluginEvent event) const {
        return (m_handledEvents.load(std::memory_order_relaxed) & eventBit(event)) != 0;
    }

    // ===================================================================
    // ANTS-2093 — project_query: run an agent-supplied READ-ONLY Lua
    // snippet server-side and return only its marshalled result. Reuses
    // the plugin sandbox (5-lib allowlist + sandboxEnvironment() +
    // allocator + hook) but installs ONLY the read-only `project.*` API
    // (registerQueryApi) — none of registerApi()'s write callbacks.
    // See docs/specs/ANTS-2093-sandboxed-server-side-query-verb.md.
    // ===================================================================

    // Marshalled outcome of one snippet run. Invariant: code/error are
    // non-empty iff ok==false; a success carries neither, a refusal both.
    struct QueryResult {
        bool       ok = false;
        QJsonValue result;     // §2.4 marshal of the snippet's return value
        QString    code;       // refusal code — set iff !ok (INV-8)
        QString    error;      // operator-facing message — set iff !ok
        qint64     elapsedMs = 0;  // wall-clock around the lua_pcall
        qint64     marshalNodes = 0;  // values the §2.4 marshal visited (ANTS-5069)
    };

    // Install ONLY the read-only `project` table (read/list/root, §2.2)
    // for query mode. `root` is the canonicalised caller_cwd that scopes
    // every project.* file access (§2.3, FS confinement via validatePath).
    void registerQueryApi(const QString &root);

    // Run `code` text-only under the budget on THIS fresh VM configured
    // for `root`, marshalling the single top-of-stack return value under
    // `resultCapBytes`. Synchronous; must run on the engine's own thread.
    // Pure outcome — no signals emitted in query mode (§2.4).
    QueryResult runQuery(const QString &code, const QString &root,
                         qint64 timeoutMs, int resultCapBytes);

    // ANTS-2093 §2.4 — orchestrate runQuery() on a fresh ephemeral worker
    // thread with a BOUNDED join (timeout + kQueryJoinGraceMs). A snippet stuck
    // in an uninterruptible C call (which the hook can't preempt) is
    // DETACHED at the deadline — the call returns query_timeout and the
    // caller's thread resumes; the worker is kept as a zombie while it runs
    // (its lua_State is owned by the stuck C frame). Each call first deletes
    // zombies that have finished, and refuses while kMaxQueryZombies are
    // still running. Called on the MCP dispatch worker (ANTS-4682), one
    // per window, so a mutex guards the zombie list.
    static QueryResult runQueryThreaded(const QString &code,
                                        const QString &root,
                                        qint64 timeoutMs, int resultCapBytes);

    // ANTS-2093 §2.5 — full `project_query` verb body: feature-gate FIRST
    // (off → query_disabled, before any arg validation), then caller_cwd /
    // code validation, then runQueryThreaded, then the success/refusal
    // envelope. Pure — no MainWindow/RemoteControl needed (so it lives in
    // ants_lua_lib where LuaEngine + PathValidation are both visible; the
    // core-lib RemoteControl cannot see LuaEngine).
    static QJsonObject projectQueryVerb(const QJsonObject &req, bool enabled,
                                        qint64 timeoutMs, int resultCapBytes);

    // §2.4 join grace added to the timeout before the worker is detached.
    static constexpr int kQueryJoinGraceMs = 250;

    // INV-9 — stack size of every Lua worker thread: each plugin's and each
    // project query's. Lua bounds C-call depth at LUAI_MAXCCALLS = 200, but
    // nested string.gsub callbacks at that depth use about 400 KiB of stack
    // (ANTS-6645), so this keeps twice that.
    static constexpr int kWorkerStackBytes = 1024 * 1024;

    // ANTS-5107 — project.list stops after this many entries visited and
    // raises, rather than walking a huge tree in full. Tests lower it; 0
    // restores the default.
    static constexpr int kProjectListMaxEntries = 200000;
    static void setProjectListEntryCapForTest(int cap);

public slots:
    // Worker-side entry points (ANTS-1750). After the engine is moved onto
    // its worker QThread, PluginManager invokes these across the thread
    // boundary with Qt::QueuedConnection so the GUI thread never blocks on a
    // plugin. All are also safe to call directly on the owning thread (the
    // non-threaded unit tests do exactly that).
    bool initialize();
    bool loadScript(const QString &path);
    void shutdown();
    // Run the handlers for `event` (a PluginEvent cast to int for the
    // queued-call metatype) on the worker. Async — any veto return is
    // ignored (§ 2.6).
    void dispatchEvent(int event, const QString &data);
    // ANTS-7375 — dispatchEvent for an event tryQueueEvent() admitted.
    void dispatchQueuedEvent(int event, const QString &data);
    // Context setters — queued so m_recentOutput / m_cwd are mutated on the
    // worker thread only (no GUI-write / worker-read race). INV-6.
    void setRecentOutput(const QString &output);
    void setCwd(const QString &cwd);

signals:
    void sendToTerminal(const QString &text);
    void showNotification(const QString &title, const QString &message);
    // ANTS-5107 — ants.set_status / ants.palette.register left something in
    // uiUpdates(). Emitted once per empty-to-pending change.
    void uiUpdatesPending();
    void logMessage(const QString &msg);
    // Emitted when a permissioned API is called. Handlers can perform the
    // privileged work (e.g. write the system clipboard for clipboard.write).
    void clipboardWriteRequested(const QString &text);
    // Plugin settings — per-plugin key/value with JSON-Schema backed UI.
    // Handlers (PluginManager / MainWindow) forward to the Config layer.
    void settingsGetRequested(const QString &pluginName, const QString &key, QString &outValue);
    void settingsSetRequested(const QString &pluginName, const QString &key, const QString &value,
                              QString &error);
    // ANTS-1750 — execution-time bracketing for the single-uninterruptible-
    // C-call health check. Emitted by timedPcall() around each handler and
    // around init.lua (ANTS-5107: per handler, because the budget restarts
    // per handler); PluginManager records the execution start time from
    // eventStarted and clears it on eventCompleted, so the health tick
    // measures one handler's execution time, not queue wait.
    void eventStarted(quint64 seq);
    void eventCompleted(quint64 seq);

private:
    // ANTS-1332: instruction-count + line + wall-clock hook, installed by
    // buildVm. A named static (not a lambda) so it can re-arm `lua_sethook` from inside its own body once the wall budget
    // is breached (drops the count-mask threshold from 100000 to 1).
    static void instructionHook(lua_State *L, lua_Debug *ar);

    // Lua C API callbacks (static; each finds its engine with getEngine(),
    // which reads the state's extra space — they have no upvalues)
    static int lua_ants_send(lua_State *L);
    static int lua_ants_notify(lua_State *L);
    static int lua_ants_get_output(lua_State *L);
    static int lua_ants_get_cwd(lua_State *L);
    static int lua_ants_set_status(lua_State *L);
    static int lua_ants_on(lua_State *L);
    static int lua_ants_log(lua_State *L);
    static int lua_ants_print(lua_State *L);  // ANTS-8081 — any values, tab-separated
    // The arguments as one ants.log line. A raise longjmps out of the caller,
    // so the caller holds no C++ object.
    static void logJoined(lua_State *L, const char *separator);
    static int lua_ants_warn(lua_State *L);   // ANTS-2001 — warn → ants.log
    static int lua_ants_clipboard_write(lua_State *L);
    static int lua_ants_settings_get(lua_State *L);
    static int lua_ants_settings_set(lua_State *L);
    static int lua_ants_palette_register(lua_State *L);

    // ANTS-2093 — read-only query API callbacks (project.*). Each anchors
    // its path argument to m_queryRoot via PathValidation::validatePath
    // (§2.3) and raises a Lua error on escape / missing file.
    static int lua_project_read(lua_State *L);
    static int lua_project_list(lua_State *L);
    static int lua_project_root(lua_State *L);

    void registerApi();
    void sandboxEnvironment();

    // ANTS-2093 — shared VM construction extracted from initialize() so the
    // query path reuses the EXACT sandbox setup (allowlist + allocator +
    // hook) and the two can't drift on a security fix. queryMode picks
    // registerQueryApi(queryRoot) over registerApi().
    bool buildVm(bool queryMode, const QString &queryRoot);

    // Custom memory allocator with limit
    static void *luaAlloc(void *ud, void *ptr, size_t osize, size_t nsize);

    // ANTS-1172: start the wall-clock budget for the next pcall on this
    // plugin's worker thread. The hook checks it at each bytecode
    // boundary, so a pcall that runs many C calls is stopped soon after
    // the budget expires. A single long C call (string.gsub with a
    // catastrophic pattern) is checked only once it returns; a plugin
    // stuck inside one is PluginManager::healthTick's job.
    void startPcallBudget();
    // ANTS-5107 — startPcallBudget() + lua_pcall, bracketed by
    // eventStarted/eventCompleted so the health tick times exactly what
    // the budget times: one handler, or init.lua.
    int timedPcall(int nargs, int nresults);

    // ANTS-5107 — counts one message against `sentInWindow` and its cap;
    // false (and one more in `dropped`) once the cap is reached this second.
    // The window reset clears each m_…InWindow counter by name: a new one
    // passed here must be added to that reset.
    // ANTS-6507 — `cost` is what the message counts for: 1, or its bytes.
    bool admitMessage(int &sentInWindow, int cap, std::atomic<int> &dropped, int cost = 1);
    // ANTS-5107 — applies `update` to uiUpdates() under its mutex, emitting
    // uiUpdatesPending if nothing was pending before.
    template <class Update> void postUiUpdate(Update update);
    static quint32 eventBit(PluginEvent event) {
        return 1u << static_cast<int>(event);
    }
    // PaletteAction must stay the LAST PluginEvent value, or this guard stops
    // covering the newer ones.
    static_assert(static_cast<int>(PluginEvent::PaletteAction) < 32,
                  "m_handledEvents holds one bit per PluginEvent");

    QString m_pluginName;
    QStringList m_permissions;
    lua_State *m_state = nullptr;
    size_t m_luaMemUsage = 0;  // Current Lua memory usage in bytes
    bool m_timedOut = false;    // Set by instruction hook, checked after pcall
    // ANTS-1332: sticky-kill latch. Set in the hook on first wall-clock
    // expiry; once true, every subsequent hook fire raises luaL_error
    // unconditionally. Cleared in startPcallBudget() (next outer pcall
    // runs at normal cadence) and in shutdown(). Header default-init
    // matches the m_timedOut pattern above.
    bool m_killed = false;
    // ANTS-2205 — monotonic budget timer (was an epoch-ms deadline). The hook
    // reads it per instruction-batch; QElapsedTimer uses CLOCK_MONOTONIC, so it
    // is cheaper than QDateTime::currentMSecsSinceEpoch() and immune to wall-
    // clock steps (NTP / manual set) that could otherwise fire or defer the
    // budget kill spuriously. Started in startPcallBudget(); !isValid() == unarmed.
    QElapsedTimer m_pcallTimer;
    // ANTS-5107 — time this pcall spent blocked in settings.get / set,
    // waiting on the GUI thread. It is not the plugin's time, so the hook and
    // the health tick subtract it. Written by the worker, atomic because
    // guiWaitedMs() reads both from the GUI thread; reset in
    // startPcallBudget().
    std::atomic<qint64> m_pcallWaitedMs{0};
    std::atomic<qint64> m_waitSinceMs{-1};   // -1 when not waiting
    void beginGuiWait();
    void endGuiWait();
    // Default budget: big enough to let a normal plugin finish (most
    // fire-and-forget handlers complete in single-digit ms), small enough
    // that the user notices a stall as "snappy still" rather than "frozen."
    // runQuery and the kill-path tests set their own via setPcallBudgetMs().
    qint64 m_pcallBudgetMs   = 1500;
    QString m_recentOutput;
    QString m_cwd;
    // ANTS-2093 — canonical caller_cwd that scopes project.* reads in query
    // mode. Set by registerQueryApi(); empty for a normal plugin VM.
    QString m_queryRoot;

    // ANTS-1750 — GUI-set abort flag (see requestAbort()). Read in
    // instructionHook; never cleared — a demoted plugin is neutered for the
    // rest of the session and receives no further events.
    std::atomic<bool> m_abortRequested{false};
    // ANTS-5107 — see beginTeardown(). m_inUnload is worker-only: true while
    // the Unload handler runs, so instructionHook spares it.
    std::atomic<bool> m_tearingDown{false};
    bool m_inUnload = false;

    // ANTS-5107 — what this plugin sends the GUI thread. The window and its
    // counts are worker-only; the dropped counts are taken by the GUI.
    QElapsedTimer m_messageWindow;
    int m_logsInWindow = 0;
    int m_notificationsInWindow = 0;
    int m_sendBytesInWindow = 0;      // ANTS-6507
    int m_clipboardBytesInWindow = 0;
    std::atomic<int> m_droppedLogs{0};
    // ANTS-6506 — title + "\n" + action of each palette entry this plugin
    // registered. Read and written only on the plugin's own thread.
    QSet<QString> m_paletteKeys;
    std::atomic<int> m_droppedNotifications{0};
    std::atomic<int> m_droppedSends{0};
    std::atomic<int> m_droppedClipboardWrites{0};
    std::atomic<int> m_queuedEvents{0};    // ANTS-7375
    std::atomic<int> m_droppedEvents{0};   // ANTS-7375
    std::shared_ptr<UiUpdates> m_ui = std::make_shared<UiUpdates>();
    // ANTS-5107 — one bit per PluginEvent with a handler; all set until
    // loadScript has run init.lua. Written on the worker, read by the GUI.
    std::atomic<quint32> m_handledEvents{~0u};
    // ANTS-1750 — monotonic per-engine event sequence, worker-only. Tags
    // each eventStarted/eventCompleted pair (FIFO single-worker, so they
    // strictly alternate; the seq is for robustness + logging).
    quint64 m_seq = 0;

    // Event handlers: event -> list of Lua registry keys (function refs)
    QHash<PluginEvent, std::vector<int>> m_handlers;
};
