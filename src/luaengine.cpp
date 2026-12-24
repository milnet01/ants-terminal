#include "luaengine.h"
#include "antsversion.h"

#include "config.h"          // ANTS-5419 — plugin settings limits
#include "pathvalidation.h"
#include "pluginpermissions.h"

// Unqualified on purpose (ANTS-3727): the directory comes from
// LUA_INCLUDE_DIRS, which CMakeLists.txt puts on this target's include path.
// openSUSE ships the headers in /usr/include/lua5.4, Fedora in /usr/include —
// so the <lua5.4/...> prefix that worked here resolved only on openSUSE and
// broke the Fedora build even though CMake had found Lua correctly.
#include <climits>
#include <lua.hpp>
#include <atomic>
#include <chrono>
#include <QDateTime>
#include <QDeadlineTimer>
#include <QDebug>
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMutex>
#include <QMutexLocker>
#include <QThread>
#include <QVector>
#include <algorithm>
#include <cmath>
#include <cstdlib>

// The engine that owns `L`, kept in Lua's per-state extra space (set in
// buildVm). Not a registry field: the line hook reads it once per Lua source
// line (ANTS-7955).
static LuaEngine *&engineSlot(lua_State *L) {
    static_assert(LUA_EXTRASPACE >= sizeof(LuaEngine *));
    return *static_cast<LuaEngine **>(lua_getextraspace(L));
}

static LuaEngine *getEngine(lua_State *L) { return engineSlot(L); }

// Panic handler. PLUGINS.md guarantees the terminal will never crash
// from a plugin; the per-plugin `lua_State`'s default panic handler
// calls `abort()`, which would breach that contract on any unhandled
// Lua error escaping a `pcall`. Log + return 0 — Lua treats a non-jump
// return from atpanic as fatal anyway, so the process still aborts,
// but at least the user sees an actionable diagnostic instead of a
// bare SIGABRT.
static int luaPanicHandler(lua_State *L) {
    const char *msg = lua_tostring(L, -1);
    qCritical().nospace()
        << "ants: Lua plugin VM panic (unhandled error outside pcall): "
        << (msg ? msg : "<no message>");
    return 0;
}

// ANTS-4442 — push a handler and its argument from INSIDE a protected call.
//
// A non-jump return from atpanic is still fatal (see the panic handler
// above), and lua_pushlstring allocates: at the heap
// budget the capped allocator returns NULL, Lua raises a memory error, and
// with no protected frame the process aborts — breaching PLUGINS.md's "The
// terminal will never crash because of your plugin", for a state that same
// document describes as one a plugin merely lives in.
//
// Setting the protected frame up cannot itself raise: lua_checkstack
// reports failure by returning 0, and pushing a C function with no
// upvalues, or a light userdata, stores a value directly without
// allocating a Lua object.
namespace {
struct HandlerPushCtx {
    int         ref;
    const char *data;
    size_t      len;
};
}  // namespace

static int luaPushHandlerAndArg(lua_State *L) {
    auto *ctx = static_cast<HandlerPushCtx *>(lua_touserdata(L, 1));
    lua_rawgeti(L, LUA_REGISTRYINDEX, ctx->ref);
    lua_pushlstring(L, ctx->data, ctx->len);
    return 2;   // the handler, then its string argument
}

// ANTS-5070 — the same protected-push pattern for a callback's result. A
// push that runs out of memory raises; raised in the callback's own frame it
// would longjmp past that frame's C++ objects. Inside lua_pcall it comes
// back as a return code, and the callback raises once its objects are gone.
namespace {
struct BytesPushCtx {
    const char *data;
    size_t      len;
};
}  // namespace

static int luaPushBytes(lua_State *L) {
    auto *ctx = static_cast<BytesPushCtx *>(lua_touserdata(L, 1));
    lua_pushlstring(L, ctx->data, ctx->len);
    return 1;
}

// True with the string on the stack; false with nothing left on it.
static bool pushBytesProtected(lua_State *L, const char *data, size_t len) {
    if (!lua_checkstack(L, 3)) return false;
    BytesPushCtx ctx{data, len};
    lua_pushcfunction(L, luaPushBytes);
    lua_pushlightuserdata(L, &ctx);
    if (lua_pcall(L, 1, 1, 0) != LUA_OK) {
        lua_pop(L, 1);  // the error object
        return false;
    }
    return true;
}

// Builds a sequence of strings; the loop holds no C++ object that owns memory.
static int luaPushStringList(lua_State *L) {
    const auto *rels = static_cast<const QList<QByteArray> *>(lua_touserdata(L, 1));
    lua_createtable(L, static_cast<int>(rels->size()), 0);
    int i = 1;
    for (const QByteArray &r : *rels) {
        lua_pushlstring(L, r.constData(), static_cast<size_t>(r.size()));
        lua_rawseti(L, -2, i++);
    }
    return 1;
}

// Custom Lua allocator with memory limit (prevents string.rep OOM)
void *LuaEngine::luaAlloc(void *ud, void *ptr, size_t osize, size_t nsize) {
    auto *engine = static_cast<LuaEngine *>(ud);
    if (nsize == 0) {
        // Free — guard against unsigned underflow from accounting drift
        if (osize <= engine->m_luaMemUsage)
            engine->m_luaMemUsage -= osize;
        else
            engine->m_luaMemUsage = 0;
        free(ptr);
        return nullptr;
    }
    // Per Lua 5.4 manual: when ptr == NULL, `osize` encodes the OBJECT TYPE
    // being allocated (LUA_TSTRING/TABLE/etc., a small int 0..8), not a
    // byte count. Treating it as bytes drifts m_luaMemUsage downward on
    // every fresh allocation, silently letting plugins exceed MAX_LUA_MEMORY.
    if (ptr == nullptr) osize = 0;
    // Check memory limit on allocate/realloc. Guard the subtraction against
    // unsigned underflow the same way the free path does — if accounting has
    // drifted such that osize > tracked usage, a wrap would spuriously deny a
    // legit shrink or (worse) let a plugin slip past the cap. indie-review-2026-05-21.
    const size_t base =
        (osize <= engine->m_luaMemUsage) ? engine->m_luaMemUsage - osize : 0;
    size_t newTotal = base + nsize;
    if (newTotal > MAX_LUA_MEMORY) {
        return nullptr; // Lua treats NULL return as allocation failure
    }
    void *result = realloc(ptr, nsize);
    if (result) {
        engine->m_luaMemUsage = newTotal;
    }
    return result;
}

static bool eventFromString(const char *name, PluginEvent &out) {
    if (strcmp(name, "output") == 0) { out = PluginEvent::Output; return true; }
    if (strcmp(name, "line") == 0) { out = PluginEvent::Line; return true; }
    if (strcmp(name, "prompt") == 0) { out = PluginEvent::Prompt; return true; }
    if (strcmp(name, "keypress") == 0) { out = PluginEvent::KeyPress; return true; }
    if (strcmp(name, "title_changed") == 0) { out = PluginEvent::TitleChanged; return true; }
    if (strcmp(name, "tab_created") == 0) { out = PluginEvent::TabCreated; return true; }
    if (strcmp(name, "tab_closed") == 0) { out = PluginEvent::TabClosed; return true; }
    if (strcmp(name, "keybinding") == 0) { out = PluginEvent::Keybinding; return true; }
    if (strcmp(name, "load") == 0) { out = PluginEvent::Load; return true; }
    if (strcmp(name, "unload") == 0) { out = PluginEvent::Unload; return true; }
    // 0.6.9 — trigger system bundle
    if (strcmp(name, "command_finished") == 0) { out = PluginEvent::CommandFinished; return true; }
    if (strcmp(name, "pane_focused") == 0) { out = PluginEvent::PaneFocused; return true; }
    if (strcmp(name, "theme_changed") == 0) { out = PluginEvent::ThemeChanged; return true; }
    if (strcmp(name, "window_config_reloaded") == 0) { out = PluginEvent::WindowConfigReloaded; return true; }
    if (strcmp(name, "user_var_changed") == 0) { out = PluginEvent::UserVarChanged; return true; }
    if (strcmp(name, "palette_action") == 0) { out = PluginEvent::PaletteAction; return true; }
    return false;
}

LuaEngine::LuaEngine(QObject *parent) : QObject(parent) {}

QString LuaEngine::luaVersion() {
    return QStringLiteral(LUA_RELEASE).section(QLatin1Char(' '), 1);   // "Lua 5.5.1"
}

LuaEngine::~LuaEngine() {
    shutdown();
}

bool LuaEngine::initialize() {
    // INV-1 — the lua_State is created and only ever touched on the owning
    // worker thread. In the non-threaded unit tests thread() == the calling
    // thread, so this also holds there.
    Q_ASSERT(thread() == QThread::currentThread());
    if (m_state) return true;
    return buildVm(/*queryMode=*/false, QString());
}

// ANTS-2093 — shared VM construction. The plugin path (initialize) and the
// query path (runQuery) both come through here so the sandbox setup — the
// 5-lib allowlist, the memory allocator, the instruction/wall-clock hook —
// has ONE definition and the two can't drift apart on a future hardening
// fix. The ONLY difference is which API table is installed: registerApi()
// (the write-capable ants.*) for a plugin, registerQueryApi() (read-only
// project.*) for a query.
bool LuaEngine::buildVm(bool queryMode, const QString &queryRoot) {
    m_luaMemUsage = 0;
    m_timedOut = false;
    m_killed = false;
#if LUA_VERSION_NUM >= 505
    // 5.5 takes the string-hash seed here; before that Lua made its own.
    m_state = lua_newstate(luaAlloc, this, luaL_makeseed(nullptr));
#else
    m_state = lua_newstate(luaAlloc, this);
#endif
    if (!m_state) return false;
    engineSlot(m_state) = this;
    lua_atpanic(m_state, &luaPanicHandler);

    // Load safe standard libraries
    luaL_requiref(m_state, "string", luaopen_string, 1); lua_pop(m_state, 1);
    luaL_requiref(m_state, "table", luaopen_table, 1); lua_pop(m_state, 1);
    luaL_requiref(m_state, "math", luaopen_math, 1); lua_pop(m_state, 1);
    luaL_requiref(m_state, "utf8", luaopen_utf8, 1); lua_pop(m_state, 1);
    luaL_requiref(m_state, "_G", luaopen_base, 1); lua_pop(m_state, 1);

    // Register our API — write-capable ants.* (plugin) or read-only
    // project.* (query). ANTS-2093: a query VM never sees registerApi()'s
    // side-effecting callbacks (INV-1).
    if (queryMode)
        registerQueryApi(queryRoot);
    else
        registerApi();

    // Sandbox: remove dangerous functions
    sandboxEnvironment();

    // ANTS-1172: instruction-count + per-line + wall-clock watchdog.
    // The instruction-count hook (100k instructions) bounds pure-Lua
    // busy loops; the line hook fires per Lua source line so a tight
    // C-call-in-loop pattern (e.g. `for i=1,N do string.find(...) end`)
    // hits the deadline check more often than once per 100k ops; the
    // wall-clock check inside the hook closes the case where a plugin
    // burns time across mostly-C surfaces and the instruction count
    // alone wouldn't accumulate fast enough to fire before a freeze
    // is felt by the user. A SINGLE C call (one giant gsub) can't be
    // preempted: the hook acts only at the next bytecode boundary.
    // A plugin stuck in one is PluginManager::healthTick's job.
    //
    // ANTS-1332: the hook callback is the named static
    // LuaEngine::instructionHook so it can re-arm lua_sethook from
    // inside its own body once the wall budget is breached.
    lua_sethook(m_state, &LuaEngine::instructionHook,
                LUA_MASKCOUNT | LUA_MASKLINE, 100000);

    return true;
}

void LuaEngine::instructionHook(lua_State *L, lua_Debug * /*ar*/) {
    LuaEngine *eng = getEngine(L);
    if (!eng) {
        luaL_error(L, "Script execution timeout exceeded");
        return;
    }
    // ANTS-1750 — GUI-set abort. The controller sets m_abortRequested when
    // it demotes a plugin whose handler ran past budget + grace; raise at
    // the next hook fire (bounded by the 100k-instruction / per-line
    // cadence, i.e. sub-millisecond for pure-Lua / C-in-loop runaways). It
    // does nothing for a single uninterruptible C call — the hook is dormant
    // then — which is exactly why PluginManager's detach path exists. INV-5.
    if (eng->m_abortRequested.load(std::memory_order_relaxed)) {
        luaL_error(L, "Plugin aborted by host (unresponsive handler)");
        return;
    }
    // ANTS-5107 — teardown ends any running handler except Unload's.
    if (!eng->m_inUnload && eng->m_tearingDown.load(std::memory_order_relaxed)) {
        luaL_error(L, "Plugin is unloading");
        return;
    }
    // ANTS-1332 — sticky-kill latch. Once a wall-clock timeout has
    // fired for this pcall, every subsequent hook fire raises
    // luaL_error unconditionally. A Lua-level inner pcall in the
    // plugin will still catch the longjmp, but with the count-mask
    // threshold dropped to 1 below (see the `wallExpired` branch) the
    // plugin gets at most one VM instruction or one line-change
    // between catches. Loop-nested attacks unwind through the
    // engine's outer lua_pcall the moment the post-catch instruction
    // is outside any inner pcall; source-nested attacks unwind one
    // frame at a time until LUAI_MAXCCALLS bounds the depth.
    if (eng->m_killed) {
        luaL_error(L, "Script wall-clock budget exceeded (latched)");
        return;
    }
    // ANTS-2205 — monotonic elapsed vs budget (was epoch-ms now > deadline).
    // !isValid() == unarmed (startPcallBudget not yet called).
    const bool wallExpired =
        eng->m_pcallBudgetMs > 0 && eng->m_pcallTimer.isValid()
        && eng->m_pcallTimer.elapsed() - eng->m_pcallWaitedMs.load() > eng->m_pcallBudgetMs;
    if (wallExpired) {
        eng->m_timedOut = true;
        eng->m_killed = true;
        // Re-arm with count=1 BEFORE luaL_error — luaL_error longjmps
        // and any statement after it is unreachable (ANTS-1332
        // Invariants 3 + 5). Keep both mask bits set so line-changes
        // still trip the hook in the unlikely case the plugin
        // spans multiple source lines between count-1 fires.
        lua_sethook(L, &LuaEngine::instructionHook,
                    LUA_MASKCOUNT | LUA_MASKLINE, 1);
        luaL_error(L, "Script wall-clock budget exceeded");
    }
}

void LuaEngine::startPcallBudget() {
    if (!m_state) return;
    // ANTS-1332 — clear the sticky-kill latch and restore the normal
    // count-mask threshold before the next pcall runs. Cheap on the
    // well-behaved-plugin hot path (one bool store + one lua_sethook
    // call, both touching the same lua_State cache line).
    m_killed = false;
    // ANTS-6645 — and the timed-out flag: a script that caught the last
    // budget kill and returned normally left it set, so the next handler
    // was stopped as if it had timed out.
    m_timedOut = false;
    lua_sethook(m_state, &LuaEngine::instructionHook,
                LUA_MASKCOUNT | LUA_MASKLINE, 100000);
    // The default budget and why it is that size: see m_pcallBudgetMs.
    m_pcallTimer.start();  // ANTS-2205 — monotonic budget clock
    m_pcallWaitedMs = 0;
}

namespace {
qint64 steadyMs() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}
}  // namespace

void LuaEngine::beginGuiWait() {
    m_waitSinceMs = steadyMs();
}

void LuaEngine::endGuiWait() {
    // Added before the start is cleared, so a reader never misses the wait.
    m_pcallWaitedMs += steadyMs() - m_waitSinceMs.load();
    m_waitSinceMs = -1;
}

qint64 LuaEngine::guiWaitedMs() const {
    const qint64 since = m_waitSinceMs.load();   // first: see endGuiWait()
    const qint64 done = m_pcallWaitedMs.load();
    return since < 0 ? done : done + steadyMs() - since;
}

int LuaEngine::timedPcall(int nargs, int nresults) {
    // eventStarted/eventCompleted bracket one budgeted pcall so
    // PluginManager's health tick measures what the budget measures (not
    // queue wait, and not a whole multi-handler event): a worker stuck in
    // one uninterruptible C call emits eventStarted then never
    // eventCompleted, ageing past budget + grace; a healthy worker pairs
    // them per handler, so it is not demoted. ANTS-5107.
    const quint64 seq = ++m_seq;
    emit eventStarted(seq);
    startPcallBudget();
    const int result = lua_pcall(m_state, nargs, nresults, 0);
    emit eventCompleted(seq);
    return result;
}

void LuaEngine::registerApi() {
    // Create 'ants' table
    lua_newtable(m_state);

    // --- Always-on surface (no permission required) ---
    // ants.send(text)
    lua_pushcfunction(m_state, lua_ants_send);
    lua_setfield(m_state, -2, "send");

    // ants.notify(title, message)
    lua_pushcfunction(m_state, lua_ants_notify);
    lua_setfield(m_state, -2, "notify");

    // ants.get_cwd()
    lua_pushcfunction(m_state, lua_ants_get_cwd);
    lua_setfield(m_state, -2, "get_cwd");

    // ants.set_status(text)
    lua_pushcfunction(m_state, lua_ants_set_status);
    lua_setfield(m_state, -2, "set_status");

    // ants.on(event, callback)
    lua_pushcfunction(m_state, lua_ants_on);
    lua_setfield(m_state, -2, "on");

    // ants.log(message)
    lua_pushcfunction(m_state, lua_ants_log);
    lua_setfield(m_state, -2, "log");

    // ants._version — terminal version string (lets plugins feature-detect)
    lua_pushstring(m_state, ANTS_VERSION);
    lua_setfield(m_state, -2, "_version");

    // ants._plugin_name — plugin's declared name (manifest.json "name")
    lua_pushstring(m_state, m_pluginName.toUtf8().constData());
    lua_setfield(m_state, -2, "_plugin_name");

    // --- Permissioned surface ---
    // Each capability exposes one or more functions gated by the plugin's
    // manifest "permissions" array. Functions absent from the env when the
    // permission is missing (not stubbed with nil) so plugins can feature-
    // detect with `if ants.clipboard then ...`.

    // clipboard.write — requires "clipboard.write"
    if (hasPermission(PluginPermission::kClipboardWrite)) {
        lua_newtable(m_state);
        lua_pushcfunction(m_state, lua_ants_clipboard_write);
        lua_setfield(m_state, -2, "write");
        lua_setfield(m_state, -2, "clipboard");
    }

    // ants.get_output(n) — requires "terminal.read", as the "output" and
    // "line" events do: it reads what the terminal printed (ANTS-6645).
    if (hasPermission(PluginPermission::kTerminalRead)) {
        lua_pushcfunction(m_state, lua_ants_get_output);
        lua_setfield(m_state, -2, "get_output");
    }

    // settings.get / settings.set — requires "settings"
    if (hasPermission(PluginPermission::kSettings)) {
        lua_newtable(m_state);
        lua_pushcfunction(m_state, lua_ants_settings_get);
        lua_setfield(m_state, -2, "get");
        lua_pushcfunction(m_state, lua_ants_settings_set);
        lua_setfield(m_state, -2, "set");
        lua_setfield(m_state, -2, "settings");
    }

    // palette.register({title, action, hotkey}) — always-on. Adds a UI entry
    // visible only via the user's existing Ctrl+Shift+P, no privileged
    // capability is granted; rejected at registration if the entry shape is
    // invalid. Hotkey wiring happens in MainWindow (QShortcut). The plugin
    // receives a `palette_action` event with `action` as payload when fired.
    {
        lua_newtable(m_state);
        lua_pushcfunction(m_state, lua_ants_palette_register);
        lua_setfield(m_state, -2, "register");
        lua_setfield(m_state, -2, "palette");
    }

    lua_setglobal(m_state, "ants");
}

void LuaEngine::sandboxEnvironment() {
    // ANTS-1268 — allowlist the globals rather than denylisting them.
    // A denylist silently admits any NEW global a future Lua release
    // adds (Lua 5.4 already added `warn`; a later patch could add
    // more), so the sandbox must close by default: enumerate `_G` and
    // nil every name that is NOT on the documented-safe allowlist
    // (PLUGINS.md § Sandbox Boundaries). The kept set is exactly the
    // previously-allowed surface — the base safe globals + the four
    // stdlib tables loaded above + our `ants` API — so no current
    // plugin breaks, and the removed set still covers everything the
    // old denylist did (os/io/load*/raw*/*metatable/collectgarbage/
    // require/package/debug/coroutine).
    static const char *const kAllowed[] = {
        // base safe globals (Lua 5.4 luaopen_base, minus the unsafe)
        "_G", "_VERSION", "assert", "error", "ipairs", "next",
        "pairs", "pcall", "print", "select", "tonumber", "tostring",
        "type", "warn", "xpcall",
        // safe standard libraries loaded above
        "string", "table", "math", "utf8",
        // Ants plugin API
        "ants",
        // ANTS-2093 — read-only query API (registerQueryApi). A no-op in
        // plugin mode (no `project` global exists there); kept so the query
        // VM's `project` table survives the _G purge.
        "project",
        nullptr,
    };
    auto isAllowed = [&](const char *name) {
        for (int i = 0; kAllowed[i]; ++i)
            if (qstrcmp(name, kAllowed[i]) == 0) return true;
        return false;
    };
    // Collect the disallowed names first — modifying `_G` while
    // iterating it with lua_next is fragile (setting existing fields
    // to nil mid-traversal is permitted, but collect-then-remove is
    // unambiguous). The LUA_TSTRING guard keeps lua_tostring from
    // mutating a numeric key in place (which would corrupt lua_next).
    QList<QByteArray> toRemove;
    lua_getglobal(m_state, "_G");
    lua_pushnil(m_state);
    while (lua_next(m_state, -2) != 0) {
        if (lua_type(m_state, -2) == LUA_TSTRING) {
            const char *name = lua_tostring(m_state, -2);
            if (name && !isAllowed(name)) toRemove.append(QByteArray(name));
        }
        lua_pop(m_state, 1);  // pop value, keep key for the next lua_next
    }
    lua_pop(m_state, 1);      // pop _G
    for (const QByteArray &name : toRemove) {
        lua_pushnil(m_state);
        lua_setglobal(m_state, name.constData());
    }

    // Strip string.dump. It returns the bytecode for a Lua function;
    // Lua 5.4 has no bytecode verifier, so crafted bytecode can corrupt
    // memory and escape the sandbox. `load`/`loadstring`/`loadfile` are
    // already nil'd above, so there's no supported path back from
    // bytecode to an executing function — but any future C API added
    // to `ants.*` that calls luaL_loadbuffer on plugin-supplied data
    // would reopen the attack surface. Defense-in-depth: close the
    // primitive at the sandbox layer where the rule is checked, not
    // at the API call site where the rule is easy to forget.
    lua_getglobal(m_state, "string");
    if (lua_istable(m_state, -1)) {
        lua_pushnil(m_state);
        lua_setfield(m_state, -2, "dump");
    }
    lua_pop(m_state, 1);

    // Indie-review-2026-05-14 lane-6 M-3: redirect `print` to ants.log.
    // PLUGINS.md § Sandbox Boundaries says "print() is typically
    // redirected to ants.log" — but pre-fix nothing actually
    // overrode the base-lib `print`, so plugin output went to the
    // host process's stdout (terminal-emulator stdout or systemd
    // journal). Information-disclosure surface is small but the doc
    // contract was wrong. print() takes any values, as Lua's own does.
    lua_pushcfunction(m_state, lua_ants_print);
    lua_setglobal(m_state, "print");

    // ANTS-2001 — the Lua 5.4 base-lib `warn` writes to the host process's
    // stderr, escaping the sandbox (same information-disclosure shape the
    // `print` redirect above closes; PLUGINS.md § Sandbox Boundaries promises
    // plugin diagnostics go to ants.log). Override it to route to the
    // structured log too.
    lua_pushcfunction(m_state, lua_ants_warn);
    lua_setglobal(m_state, "warn");
}

bool LuaEngine::loadScript(const QString &path) {
    Q_ASSERT(thread() == QThread::currentThread());  // INV-1
    if (!m_state) return false;

    // Reject compiled bytecode — Lua 5.4 has no bytecode verifier, so
    // crafted bytecode can corrupt memory and escape the sandbox.
    QFile check(path);
    if (check.open(QIODevice::ReadOnly)) {
        char first = 0;
        if (check.read(&first, 1) == 1 && first == '\x1b') {
            emit logMessage(QString("Rejected binary bytecode: %1").arg(path));
            return false;
        }
        check.close();
    }

    // luaL_dofile is luaL_loadfile + lua_pcall; luaL_loadfile forwards to
    // luaL_loadfilex with mode nullptr, which accepts BOTH text and binary
    // bytecode. The 0x1b peek above is our first gate, but duplicate the
    // check at the Lua-loader level by forcing mode "t" (text-only). A
    // future refactor that drops the peek still gets a rejection here.
    const QByteArray pathUtf8 = path.toUtf8();
    int result = luaL_loadfilex(m_state, pathUtf8.constData(), "t");
    // nresults 0: a chunk's return values are discarded, so a successful
    // load leaves the stack as it found it (ANTS-7007).
    if (result == LUA_OK)
        result = timedPcall(0, 0);
    if (result != LUA_OK) {
        const char *err = lua_tostring(m_state, -1);
        emit logMessage(QString("Lua error in %1: %2").arg(path, err ? err : "unknown"));
        lua_pop(m_state, 1);
        // ANTS-1750 § 2.2.2 — a half-loaded VM must not receive the queued
        // Load event. Tear it down here, on the worker, so the FIFO-following
        // Load no-ops on fireEvent's null-m_state guard and lua_close stays
        // off the GUI thread (INV-12). In the threaded flow a failed init.lua
        // means a dead plugin; recovery semantics (ANTS-1332) live on the
        // per-handler pcall path inside fireEvent, not on re-loading a chunk.
        shutdown();
        return false;
    }
    // ANTS-5107 — init.lua has registered its handlers; from now on a
    // broadcast reaches this plugin only for events it handles.
    quint32 handled = 0;
    for (auto it = m_handlers.cbegin(); it != m_handlers.cend(); ++it)
        handled |= eventBit(it.key());
    m_handledEvents.store(handled, std::memory_order_relaxed);
    return true;
}

void LuaEngine::shutdown() {
    if (m_state) {
        m_handlers.clear();
        m_handledEvents.store(0, std::memory_order_relaxed);  // ANTS-5107
        // Clear the instruction-count hook before lua_close runs.
        // lua_close executes every __gc metamethod in dependency order;
        // metamethods can run arbitrary Lua code, which the count hook
        // observes. If the hook fires mid-close and walks back into
        // registry data that has already been finalized (or into the
        // LuaEngine pointer whose Qt signal connections are tearing
        // down), we get a UAF window. Clearing the hook first makes
        // lua_close purely C-side cleanup from the Ants perspective.
        lua_sethook(m_state, nullptr, 0, 0);
        lua_close(m_state);
        m_state = nullptr;
        m_luaMemUsage = 0;
        m_timedOut = false;
        m_killed = false;
    }
}

bool LuaEngine::fireEvent(PluginEvent event, const QString &data) {
    if (!m_state) return true;

    auto it = m_handlers.find(event);
    if (it == m_handlers.end()) return true;

    // A handler may call ants.on(), which can rehash m_handlers (new event ->
    // every value relocates) or reallocate this vector (same event); either
    // dangles the range-for's cached begin/end. Iterate a copy (ANTS-4441).
    const std::vector<int> handlers = it.value();  // NOLINT(performance-unnecessary-copy-initialization)

    bool allow = true;
    QByteArray dataUtf8 = data.toUtf8();

    for (int ref : handlers) {
        // ANTS-4442 — both pushes happen inside luaPushHandlerAndArg's
        // protected call. Done here directly they run outside any pcall, and
        // a plugin sitting at its documented heap budget takes the terminal
        // down with it. Only stack space is secured unprotected, which
        // lua_checkstack reports rather than raises.
        if (!lua_checkstack(m_state, 4)) {
            emit logMessage(
                QStringLiteral("Plugin error: out of Lua stack — event "
                               "handler skipped"));
            continue;
        }
        HandlerPushCtx ctx{ ref, dataUtf8.constData(),
                            static_cast<size_t>(dataUtf8.size()) };
        lua_pushcfunction(m_state, &luaPushHandlerAndArg);
        lua_pushlightuserdata(m_state, &ctx);
        if (lua_pcall(m_state, 1, 2, 0) != LUA_OK) {
            const char *perr = lua_tostring(m_state, -1);
            emit logMessage(QStringLiteral("Plugin error: %1")
                                .arg(perr ? QString::fromUtf8(perr)
                                          : QStringLiteral(
                                                "out of memory preparing "
                                                "event handler")));
            lua_pop(m_state, 1);
            continue;
        }

        if (timedPcall(1, 1) != LUA_OK) {
            const char *err = lua_tostring(m_state, -1);
            emit logMessage(QString("Plugin error: %1").arg(err ? err : "unknown"));
            lua_pop(m_state, 1);

            // If timed out, stop all handler execution (pcall cannot escape timeout)
            if (m_timedOut) {
                emit logMessage("Plugin timed out — execution stopped");
                m_timedOut = false;
                break;
            }
            continue;
        }

        // Check return value: if false, cancel the event
        if (lua_isboolean(m_state, -1) && !lua_toboolean(m_state, -1)) {
            allow = false;
        }
        lua_pop(m_state, 1);

        // Also check timeout after successful pcall (script may have caught it internally)
        if (m_timedOut) {
            emit logMessage("Plugin timed out — execution stopped");
            m_timedOut = false;
            break;
        }
    }

    return allow;
}

void LuaEngine::dispatchEvent(int event, const QString &data) {
    // INV-1 — Lua C API must only run on the owning worker thread.
    Q_ASSERT(thread() == QThread::currentThread());
    const auto ev = static_cast<PluginEvent>(event);
    // ANTS-5107 — once teardown has begun, only Unload still runs.
    if (m_tearingDown.load(std::memory_order_relaxed) && ev != PluginEvent::Unload)
        return;
    m_inUnload = (ev == PluginEvent::Unload);
    fireEvent(ev, data);
    m_inUnload = false;
}

void LuaEngine::dispatchQueuedEvent(int event, const QString &data) {
    m_queuedEvents.fetch_sub(1, std::memory_order_relaxed);
    dispatchEvent(event, data);
}

void LuaEngine::setRecentOutput(const QString &output) {
    m_recentOutput = output;
}

void LuaEngine::setCwd(const QString &cwd) {
    m_cwd = cwd;
}

// --- Lua C API callbacks ---

namespace {

// At most LuaEngine::kMaxMessageBytes of `text`, never ending inside a
// character, with … where it was cut.
QString cutMessage(const char *text, size_t len) {
    if (len <= static_cast<size_t>(LuaEngine::kMaxMessageBytes))
        return QString::fromUtf8(text, static_cast<qsizetype>(len));
    qsizetype keep = LuaEngine::kMaxMessageBytes;
    while (keep > 0 && (static_cast<unsigned char>(text[keep]) & 0xC0) == 0x80) --keep;
    return QString::fromUtf8(text, keep) + QChar(0x2026);
}

}  // namespace

int LuaEngine::lua_ants_send(lua_State *L) {
    LuaEngine *engine = getEngine(L);
    size_t len = 0;
    const char *text = luaL_checklstring(L, 1, &len);
    // ANTS-6507 — refused before anything is copied to the GUI thread.
    if (len > static_cast<size_t>(kMaxSendBytes))
        return luaL_error(L, "ants.send: text is %d bytes; the limit is %d",
                          static_cast<int>(qMin<size_t>(len, INT_MAX)), kMaxSendBytes);
    // ANTS-8075 — nothing to write, and no cost for the rate cap to count.
    if (len == 0) return 0;
    if (engine && engine->admitMessage(engine->m_sendBytesInWindow, kMaxSendBytesPerSecond,
                                       engine->m_droppedSends, static_cast<int>(len))) {
        // ANTS-7291 — the length, so a zero byte does not end the text.
        emit engine->sendToTerminal(QString::fromUtf8(text, static_cast<qsizetype>(len)));
    }
    return 0;
}

int LuaEngine::lua_ants_notify(lua_State *L) {
    LuaEngine *engine = getEngine(L);
    size_t titleLen = 0;
    size_t messageLen = 0;
    const char *title = luaL_checklstring(L, 1, &titleLen);
    const char *message = luaL_optlstring(L, 2, "", &messageLen);
    if (engine && engine->admitMessage(engine->m_notificationsInWindow,
                                       kMaxNotificationsPerSecond,
                                       engine->m_droppedNotifications)) {
        emit engine->showNotification(cutMessage(title, titleLen),
                                      cutMessage(message, messageLen));
    }
    return 0;
}

bool LuaEngine::admitMessage(int &sentInWindow, int cap, std::atomic<int> &dropped,
                             int cost) {
    if (!m_messageWindow.isValid() || m_messageWindow.elapsed() >= 1000) {
        m_messageWindow.start();
        // Every counter passed as sentInWindow must be reset here.
        m_logsInWindow = 0;
        m_notificationsInWindow = 0;
        m_sendBytesInWindow = 0;
        m_clipboardBytesInWindow = 0;
    }
    if (cost <= cap - sentInWindow) {
        sentInWindow += cost;
        return true;
    }
    dropped.fetch_add(1, std::memory_order_relaxed);
    return false;
}

template <class Update>
void LuaEngine::postUiUpdate(Update update) {
    bool wasEmpty = false;
    {
        QMutexLocker lock(&m_ui->mutex);
        update(*m_ui);
        wasEmpty = !m_ui->pending;
        m_ui->pending = true;
    }
    if (wasEmpty) emit uiUpdatesPending();
}

// ANTS-1802 — every string getter pushes a length-counted Lua string, never
// lua_pushstring: that stops at the first embedded '\0', and terminal output
// (m_recentOutput) is attacker-influenced, so one NUL byte would silently
// blind any plugin scanning get_output. ANTS-5070 — each getter builds its
// bytes in a scope and pushes them through pushBytesProtected, so a push
// that runs out of memory raises only once the C++ buffer is gone.

int LuaEngine::lua_ants_get_output(lua_State *L) {
    LuaEngine *engine = getEngine(L);
    if (engine && engine->hasPermission(PluginPermission::kTerminalRead)) {
        int n = luaL_optinteger(L, 1, 50);
        if (n < 0) n = 0;  // negative count would over-run lines.mid()
        // ANTS-5070 — build the result in a scope and push it protected, so
        // a push that runs out of memory raises only once the list is gone.
        bool pushed = false;
        {
            QStringList lines = engine->m_recentOutput.split('\n');
            if (lines.size() > n) {
                lines = lines.mid(lines.size() - n);
            }
            const QByteArray ba = lines.join('\n').toUtf8();
            pushed = pushBytesProtected(L, ba.constData(), static_cast<size_t>(ba.size()));
        }
        if (!pushed) return luaL_error(L, "ants.get_output: not enough memory");
    } else {
        lua_pushstring(L, "");
    }
    return 1;
}

int LuaEngine::lua_ants_get_cwd(lua_State *L) {
    LuaEngine *engine = getEngine(L);
    if (engine) {
        bool pushed = false;
        {
            const QByteArray ba = engine->m_cwd.toUtf8();
            pushed = pushBytesProtected(L, ba.constData(), static_cast<size_t>(ba.size()));
        }
        if (!pushed) return luaL_error(L, "ants.get_cwd: not enough memory");
    } else {
        lua_pushstring(L, "");
    }
    return 1;
}

int LuaEngine::lua_ants_set_status(lua_State *L) {
    LuaEngine *engine = getEngine(L);
    size_t len = 0;
    const char *text = luaL_checklstring(L, 1, &len);
    if (engine) {
        engine->postUiUpdate([text, len](UiUpdates &ui) {
            ui.status = QString::fromUtf8(text, static_cast<qsizetype>(len));
            ui.hasStatus = true;
        });
    }
    return 0;
}

int LuaEngine::lua_ants_on(lua_State *L) {
    LuaEngine *engine = getEngine(L);
    const char *eventName = luaL_checkstring(L, 1);
    luaL_checktype(L, 2, LUA_TFUNCTION);

    if (engine) {
        PluginEvent event;
        if (!eventFromString(eventName, event))
            return luaL_error(L, "unknown event: %s", eventName);
        // Per-event handler cap. A plugin that called ants.on(event, fn)
        // in a loop would grow this list until the heap cap fired —
        // a real cap here surfaces the bug directly. kMaxHandlersPerEvent
        // is far above any legitimate plugin's needs.
        constexpr int kMaxHandlersPerEvent = 64;
        auto &handlers = engine->m_handlers[event];
        if (handlers.size() >= kMaxHandlersPerEvent) {
            return luaL_error(L, "ants.on: too many handlers for event %s "
                              "(cap %d)", eventName, kMaxHandlersPerEvent);
        }
        // Store function reference in registry
        lua_pushvalue(L, 2);
        int ref = luaL_ref(L, LUA_REGISTRYINDEX);
        handlers.push_back(ref);
        engine->m_handledEvents.fetch_or(eventBit(event), std::memory_order_relaxed);
    }
    return 0;
}

int LuaEngine::lua_ants_log(lua_State *L) {
    LuaEngine *engine = getEngine(L);
    size_t len = 0;
    const char *msg = luaL_checklstring(L, 1, &len);
    if (engine && engine->admitMessage(engine->m_logsInWindow, kMaxLogsPerSecond,
                                       engine->m_droppedLogs)) {
        emit engine->logMessage(cutMessage(msg, len));
    }
    return 0;
}

int LuaEngine::lua_ants_warn(lua_State *L) {
    // Mirror of lua_ants_log for the base-lib `warn` (ANTS-2001). Lua 5.4
    // `warn(msg1, ...)` takes one-or-more string args; a first arg starting
    // with '@' is a control message ("@on"/"@off"), not output. Swallow
    // control messages (warnings always log here, no on/off state) and
    // concatenate the rest into one ants.log line — never the host stderr.
    const int n = lua_gettop(L);
    if (n >= 1) {
        const char *first = lua_tostring(L, 1);
        if (first && first[0] == '@')
            return 0;  // control message — ignore
    }
    logJoined(L, "");
    return 0;
}

int LuaEngine::lua_ants_print(lua_State *L) {
    logJoined(L, "\t");
    return 0;
}

void LuaEngine::logJoined(lua_State *L, const char *separator) {
    const int n = lua_gettop(L);
    LuaEngine *engine = getEngine(L);
    if (!engine || !engine->admitMessage(engine->m_logsInWindow, kMaxLogsPerSecond,
                                         engine->m_droppedLogs))
        return;
    // ANTS-5070 — join the arguments on the Lua side. luaL_tolstring
    // allocates and so can raise, and a raise must find no C++ object alive
    // in this frame; the message becomes a QString only after the last call
    // that can raise.
    luaL_Buffer b;
    luaL_buffinit(L, &b);
    for (int i = 1; i <= n; ++i) {
        if (i > 1) luaL_addstring(&b, separator);
        luaL_tolstring(L, i, nullptr);  // coerce + push
        luaL_addvalue(&b);
    }
    luaL_pushresult(&b);
    size_t len = 0;
    const char *s = lua_tolstring(L, -1, &len);
    emit engine->logMessage(cutMessage(s, len));
}

int LuaEngine::lua_ants_clipboard_write(lua_State *L) {
    LuaEngine *engine = getEngine(L);
    size_t len = 0;
    const char *text = luaL_checklstring(L, 1, &len);
    if (!engine || !engine->hasPermission(PluginPermission::kClipboardWrite)) return 0;
    if (len > static_cast<size_t>(kMaxClipboardBytes))
        return luaL_error(L, "ants.clipboard.write: text is %d bytes; the limit is %d",
                          static_cast<int>(qMin<size_t>(len, INT_MAX)), kMaxClipboardBytes);
    // ANTS-8081 — a short text costs a share of the second's bytes, so writes
    // are bounded in number too. An empty one clears the clipboard.
    constexpr int kLeastCost = kMaxClipboardBytesPerSecond / kMaxClipboardWritesPerSecond;
    if (engine->admitMessage(engine->m_clipboardBytesInWindow, kMaxClipboardBytesPerSecond,
                             engine->m_droppedClipboardWrites,
                             qMax(static_cast<int>(len), kLeastCost))) {
        emit engine->clipboardWriteRequested(
            QString::fromUtf8(text, static_cast<qsizetype>(len)));
    }
    return 0;
}

int LuaEngine::lua_ants_settings_get(lua_State *L) {
    LuaEngine *engine = getEngine(L);
    const char *key = luaL_checkstring(L, 1);
    if (engine && engine->hasPermission(PluginPermission::kSettings)) {
        // ANTS-5070 — the value is pushed protected, so running out of
        // memory raises only once `out` and its bytes are gone.
        bool isNull = false;
        bool pushed = false;
        {
            QString out;
            engine->beginGuiWait();   // ANTS-5107
            emit engine->settingsGetRequested(engine->pluginName(),
                                               QString::fromUtf8(key), out);
            engine->endGuiWait();
            isNull = out.isNull();
            if (!isNull) {
                // ANTS-1802 — NUL-safe length-counted push
                const QByteArray ba = out.toUtf8();
                pushed = pushBytesProtected(L, ba.constData(),
                                            static_cast<size_t>(ba.size()));
            }
        }
        if (isNull) {
            lua_pushnil(L);
        } else if (!pushed) {
            return luaL_error(L, "ants.settings.get: not enough memory");
        }
        return 1;
    }
    lua_pushnil(L);
    return 1;
}

int LuaEngine::lua_ants_settings_set(lua_State *L) {
    LuaEngine *engine = getEngine(L);
    size_t keyLen = 0;
    size_t valueLen = 0;
    const char *key = luaL_checklstring(L, 1, &keyLen);
    const char *value = luaL_checklstring(L, 2, &valueLen);
    if (!engine || !engine->hasPermission(PluginPermission::kSettings)) return 0;
    // ANTS-5419 — refuse an oversized key or value here, before it is
    // copied to the GUI thread. The store checks again, with the total.
    if (keyLen > static_cast<size_t>(Config::kPluginSettingKeyMaxBytes))
        return luaL_error(L, "ants.settings.set: key is %d bytes; the limit is %d",
                          static_cast<int>(keyLen),
                          static_cast<int>(Config::kPluginSettingKeyMaxBytes));
    if (valueLen > static_cast<size_t>(Config::kPluginSettingValueMaxBytes))
        return luaL_error(L, "ants.settings.set: value is %d bytes; the limit is %d",
                          static_cast<int>(valueLen),
                          static_cast<int>(Config::kPluginSettingValueMaxBytes));
    // luaL_error longjmps past C++ destructors, so the refusal is copied
    // into a plain buffer and every QString is gone before it is raised.
    char refusal[256] = {};
    {
        QString error;
        engine->beginGuiWait();   // ANTS-5107
        emit engine->settingsSetRequested(
            engine->pluginName(),
            QString::fromUtf8(key, static_cast<qsizetype>(keyLen)),
            QString::fromUtf8(value, static_cast<qsizetype>(valueLen)), error);
        engine->endGuiWait();
        if (!error.isEmpty())
            qstrncpy(refusal, error.toUtf8().constData(), sizeof refusal);
    }
    if (refusal[0] != '\0')
        return luaL_error(L, "ants.settings.set: %s", refusal);
    return 0;
}

int LuaEngine::lua_ants_palette_register(lua_State *L) {
    LuaEngine *engine = getEngine(L);
    luaL_checktype(L, 1, LUA_TTABLE);

    // Pull title / action / hotkey out of the table — all strings, hotkey
    // optional. action is the payload echoed back via PaletteAction event;
    // title is the visible label; hotkey is a Qt key sequence string.
    size_t titleLen = 0;
    size_t actionLen = 0;
    size_t hotkeyLen = 0;
    lua_getfield(L, 1, "title");
    const char *title = lua_tolstring(L, -1, &titleLen);
    lua_getfield(L, 1, "action");
    const char *action = lua_tolstring(L, -1, &actionLen);
    lua_getfield(L, 1, "hotkey");
    const char *hotkey = lua_tolstring(L, -1, &hotkeyLen);

    if (!title || !title[0] || !action || !action[0]) {
        lua_pop(L, 3);
        return luaL_error(L, "ants.palette.register requires non-empty 'title' and 'action'");
    }

    // ANTS-8075 — the entry is held outside the Lua heap cap, so each field
    // is bounded before anything is copied.
    const struct { const char *name; size_t len; int limit; } fields[] = {
        {"title", titleLen, kMaxPaletteTitleBytes},
        {"action", actionLen, kMaxPaletteActionBytes},
        {"hotkey", hotkeyLen, kMaxPaletteHotkeyBytes},
    };
    for (const auto &field : fields) {
        if (field.len <= static_cast<size_t>(field.limit)) continue;
        lua_pop(L, 3);
        return luaL_error(L, "ants.palette.register: '%s' is %d bytes; the limit is %d",
                          field.name, static_cast<int>(qMin<size_t>(field.len, INT_MAX)),
                          field.limit);
    }

    // ANTS-6506 — a new title and action past the cap is refused; one the
    // plugin already holds may still be replaced. luaL_error longjmps past
    // C++ destructors, so the key's scope ends before it is raised.
    bool overCap = false;
    if (engine) {
        QString key = QString::fromUtf8(title) + QLatin1Char('\n') + QString::fromUtf8(action);
        if (!engine->m_paletteKeys.contains(key)) {
            if (engine->m_paletteKeys.size() >= kMaxPaletteEntries) overCap = true;
            else engine->m_paletteKeys.insert(std::move(key));
        }
    }
    if (overCap) {
        lua_pop(L, 3);
        return luaL_error(L, "ants.palette.register: this plugin already holds the "
                             "limit of %d entries", kMaxPaletteEntries);
    }

    if (engine) {
        PaletteEntry entry{QString::fromUtf8(title), QString::fromUtf8(action),
                           hotkey ? QString::fromUtf8(hotkey) : QString()};
        engine->postUiUpdate([&entry](UiUpdates &ui) {
            for (PaletteEntry &e : ui.palette) {
                if (e.title == entry.title && e.action == entry.action) {
                    e = std::move(entry);
                    return;
                }
            }
            ui.palette.append(std::move(entry));
        });
    }
    lua_pop(L, 3);
    return 0;
}

// =====================================================================
// ANTS-2093 — project_query: server-side read-only Lua snippet runner.
// =====================================================================

namespace {

// Minimal strict UTF-8 validator (rejects overlongs, surrogates,
// > U+10FFFF, truncated sequences). Lua strings are raw byte arrays, so
// a snippet can build or `project.read` a non-UTF-8 string; the JSON
// result must be valid UTF-8, so an invalid one is refused at marshal
// time (INV-6) rather than silently lossy-converted to U+FFFD.
bool isValidUtf8(const char *s, size_t len) {
    const auto *p = reinterpret_cast<const unsigned char *>(s);
    size_t i = 0;
    while (i < len) {
        const unsigned char c = p[i];
        if (c < 0x80) { ++i; continue; }
        int n;                              // continuation-byte count
        unsigned char lo = 0x80, hi = 0xBF; // bounds for the 1st cont. byte
        if ((c & 0xE0) == 0xC0) { n = 1; if (c < 0xC2) return false; }
        else if ((c & 0xF0) == 0xE0) { n = 2; if (c == 0xE0) lo = 0xA0; if (c == 0xED) hi = 0x9F; }
        else if ((c & 0xF8) == 0xF0) { n = 3; if (c == 0xF0) lo = 0x90; if (c == 0xF4) hi = 0x8F; if (c > 0xF4) return false; }
        else return false;
        if (i + static_cast<size_t>(n) >= len) return false;  // truncated
        for (int k = 1; k <= n; ++k) {
            const unsigned char cc = p[i + k];
            const unsigned char rlo = (k == 1) ? lo : 0x80;
            const unsigned char rhi = (k == 1) ? hi : 0xBF;
            if (cc < rlo || cc > rhi) return false;
        }
        i += static_cast<size_t>(n) + 1;
    }
    return true;
}

// §2.4 marshalling. Table nesting is bounded at kMarshalMaxDepth — also
// what stops a circular table (t.self=t) from looping the encoder (caught
// by the bound, not a separate cycle check). `err` is sticky: once set, every
// recursive call short-circuits and the caller refuses with query_error.
constexpr int kMarshalMaxDepth = 32;

// ANTS-5069 — per-query marshal accounting. runQuery runs each query on its
// own worker thread, so thread-local state is per query. Each value charges
// a lower bound of its serialised size against resultCapBytes, so a result is
// refused only when its JSON is certainly over the cap, and the walk stops
// as soon as it is — a table shared along many paths cannot run it away.
thread_local qint64 t_marshalNodes = 0;
thread_local qint64 t_marshalBudget = 0;
thread_local bool   t_marshalOverBudget = false;
// ANTS-8081 — the walk's deadline. An emptied table costs two bytes and still
// has every slot it ever had, so bytes alone do not bound the time.
thread_local QDeadlineTimer t_marshalDeadline;
thread_local bool   t_marshalLate = false;

bool chargeMarshal(qint64 bytes, QString &err) {
    t_marshalBudget -= bytes;
    if (t_marshalBudget >= 0) return true;
    t_marshalOverBudget = true;
    err = QStringLiteral("result is over the byte cap");
    return false;
}

QJsonValue marshalLuaValue(lua_State *L, int idx, int depth, QString &err);

QJsonValue marshalLuaTable(lua_State *L, int idx, int depth, QString &err) {  // NOLINT(misc-no-recursion): depth capped at kMarshalMaxDepth
    // Bound only TABLE nesting (a scalar leaf at any depth is harmless).
    if (depth > kMarshalMaxDepth) {
        err = QStringLiteral("table nested deeper than %1 levels").arg(kMarshalMaxDepth);
        return {};
    }
    // Each nesting level keeps a key+value pair on the Lua value stack while
    // recursing, so a deep (or circular) table can exhaust the default stack
    // — ensure headroom rather than push blindly into undefined behaviour.
    if (!lua_checkstack(L, 4)) {
        err = QStringLiteral("marshal: Lua stack exhausted");
        return {};
    }
    if (t_marshalDeadline.hasExpired()) {
        t_marshalLate = true;
        err = QStringLiteral("converting the result ran out of time");
        return {};
    }
    idx = lua_absindex(L, idx);
    const lua_Integer n = static_cast<lua_Integer>(lua_rawlen(L, idx));

    // Array-like iff every key is an integer in 1..n and the key count
    // equals n (no holes, no extra string keys). An empty table is
    // array-like, so it marshals as [], never {}.
    bool arrayLike = true;
    lua_Integer keyCount = 0;
    lua_pushnil(L);
    while (lua_next(L, idx) != 0) {
        ++keyCount;
        if (lua_type(L, -2) == LUA_TNUMBER && lua_isinteger(L, -2)) {
            const lua_Integer k = lua_tointeger(L, -2);
            if (k < 1 || k > n) arrayLike = false;
        } else {
            arrayLike = false;
        }
        lua_pop(L, 1);  // pop value, keep key for next lua_next
    }

    if (arrayLike && keyCount == n) {
        QJsonArray arr;
        for (lua_Integer i = 1; i <= n; ++i) {
            lua_rawgeti(L, idx, i);
            arr.append(marshalLuaValue(L, -1, depth + 1, err));
            lua_pop(L, 1);
            if (!err.isEmpty()) return {};
        }
        return arr;
    }

    // Otherwise a string-keyed object; a non-string key refuses (INV-6).
    QJsonObject obj;
    lua_pushnil(L);
    while (lua_next(L, idx) != 0) {
        if (lua_type(L, -2) != LUA_TSTRING) {
            lua_pop(L, 2);  // pop value + key, abandon iteration
            err = QStringLiteral("table has a non-string key");
            return {};
        }
        size_t klen = 0;
        const char *ks = lua_tolstring(L, -2, &klen);  // key is a string ⇒ no mutation
        if (!isValidUtf8(ks, klen)) {
            lua_pop(L, 2);
            err = QStringLiteral("object key is not valid UTF-8");
            return {};
        }
        // ANTS-5069 — a key costs its bytes plus its quotes and colon.
        if (!chargeMarshal(static_cast<qint64>(klen) + 3, err)) {
            lua_pop(L, 2);
            return {};
        }
        const QString key = QString::fromUtf8(ks, static_cast<int>(klen));
        const QJsonValue v = marshalLuaValue(L, -1, depth + 1, err);
        lua_pop(L, 1);  // pop value, keep key for next lua_next
        if (!err.isEmpty()) { lua_pop(L, 1); return {}; }
        obj.insert(key, v);
    }
    return obj;
}

QJsonValue marshalLuaValue(lua_State *L, int idx, int depth, QString &err) {  // NOLINT(misc-no-recursion): depth capped at kMarshalMaxDepth
    if (!err.isEmpty()) return {};
    ++t_marshalNodes;
    // A lower bound of the value's JSON size: null or a boolean 4, a number
    // 1, a string its bytes plus quotes, a table its brackets.
    const int type = lua_type(L, idx);
    qint64 cost = 1;
    if (type == LUA_TNIL || type == LUA_TNONE || type == LUA_TBOOLEAN) cost = 4;
    else if (type == LUA_TSTRING) cost = static_cast<qint64>(lua_rawlen(L, idx)) + 2;
    else if (type == LUA_TTABLE) cost = 2;
    if (!chargeMarshal(cost, err)) return {};
    switch (type) {
        case LUA_TNIL:
        case LUA_TNONE:
            return QJsonValue(QJsonValue::Null);
        case LUA_TBOOLEAN:
            return QJsonValue(static_cast<bool>(lua_toboolean(L, idx)));
        case LUA_TNUMBER:
            if (lua_isinteger(L, idx))
                return QJsonValue(static_cast<qint64>(lua_tointeger(L, idx)));
            else {
                const double d = lua_tonumber(L, idx);
                if (!std::isfinite(d)) {  // NaN/Inf has no JSON form (would serialise to null)
                    err = QStringLiteral("non-finite number");
                    return {};
                }
                return QJsonValue(d);
            }
        case LUA_TSTRING: {
            size_t len = 0;
            const char *s = lua_tolstring(L, idx, &len);
            if (!isValidUtf8(s, len)) {
                err = QStringLiteral("string is not valid UTF-8");
                return {};
            }
            return QJsonValue(QString::fromUtf8(s, static_cast<int>(len)));
        }
        case LUA_TTABLE:
            return marshalLuaTable(L, idx, depth, err);
        default:  // function / userdata / thread
            err = QStringLiteral("unsupported return type");
            return {};
    }
}

// Serialise a marshalled value to its compact UTF-8 bytes for the output
// cap (§2.4). QJsonDocument only wraps object/array, so a scalar is wrapped
// in a one-element array and the enclosing brackets stripped.
QByteArray serializeJsonValue(const QJsonValue &v) {
    if (v.isObject())
        return QJsonDocument(v.toObject()).toJson(QJsonDocument::Compact);
    if (v.isArray())
        return QJsonDocument(v.toArray()).toJson(QJsonDocument::Compact);
    const QByteArray wrapped =
        QJsonDocument(QJsonArray{v}).toJson(QJsonDocument::Compact);
    return wrapped.mid(1, wrapped.size() - 2);  // strip "[" … "]"
}

// §2.4 — detached query workers. A worker stuck in an uninterruptible C call
// owns its lua_State frame and can't be safely joined or freed while it runs;
// runQueryThreaded deletes it once its thread has finished (ANTS-5107). RAM
// consequence in spec §4. ANTS-8075 — each window has its own dispatch
// worker, so every access holds g_queryZombiesMutex, never across a join.
// ANTS-5632 — each zombie keeps the heap result slot its worker writes, so
// reaping frees both; the slot can hold a result up to result_cap_bytes.
struct QueryZombie {
    QThread *worker;
    LuaEngine::QueryResult *slot;
};
QMutex g_queryZombiesMutex;
QVector<QueryZombie> g_queryZombies;
// ANTS-2194 — hard ceiling on wedged query workers. A worker can't be reaped
// while it is wedged, so an unbounded wedge-loop would leak, per wedged
// worker, its stack (LuaEngine::kWorkerStackBytes), its LuaEngine's Lua heap
// (up to MAX_LUA_MEMORY) and its result slot. Past
// this cap runQueryThreaded refuses new threaded queries (and logs the count) so
// the leak is bounded and the pathology observable rather than silent.
constexpr int kMaxQueryZombies = 64;

// ANTS-5107 — see LuaEngine::kProjectListMaxEntries.
std::atomic<int> g_projectListEntryCap{LuaEngine::kProjectListMaxEntries};

}  // namespace

void LuaEngine::registerQueryApi(const QString &root) {
    m_queryRoot = root;
    lua_newtable(m_state);
    lua_pushcfunction(m_state, lua_project_read);  lua_setfield(m_state, -2, "read");
    lua_pushcfunction(m_state, lua_project_list);  lua_setfield(m_state, -2, "list");
    lua_pushcfunction(m_state, lua_project_root);  lua_setfield(m_state, -2, "root");
    lua_setglobal(m_state, "project");
}

int LuaEngine::lua_project_read(lua_State *L) {
    LuaEngine *engine = getEngine(L);
    const char *rel = luaL_checkstring(L, 1);
    if (!engine) return luaL_error(L, "project.read: no engine");
    // ANTS-3847 — luaL_error longjmps, so no destructor in this frame runs.
    // Settle the outcome in a scope and raise only after its C++ objects are
    // gone; raising with `chk` alive leaked it on every refused read.
    // BadPath: validatePath refused the path — it escapes the root, holds a
    // control or backslash character, or the root is empty. The message
    // says "escapes project root" for all of them (Lua-visible text, kept).
    enum class Refusal : unsigned char {
        None, BadPath, Missing, NotRegular, Unopenable, TooLarge, NoMemory
    };
    Refusal refusal = Refusal::None;
    qint64 fileBytes = 0;
    qint64 roomBytes = 0;
    {
        const auto chk = PathValidation::validatePath(
            QString::fromUtf8(rel), engine->m_queryRoot,
            QStringLiteral("project_query"), QStringLiteral("path"));
        if (chk.bad) {
            refusal = Refusal::BadPath;
        } else if (chk.resolved.isEmpty()) {
            refusal = Refusal::Missing;
        } else if (!QFileInfo(chk.resolved).isFile()) {
            // ANTS-5107 — only a regular file. Opening a FIFO blocks until a
            // writer appears, which pinned the query worker indefinitely.
            refusal = Refusal::NotRegular;
        } else {
            // ANTS-5070 — a file larger than the query's Lua memory left is
            // refused before any of it is read: reading it whole would be an
            // allocation the Lua cap never sees.
            fileBytes = QFileInfo(chk.resolved).size();
            roomBytes = engine->m_luaMemUsage < MAX_LUA_MEMORY
                ? static_cast<qint64>(MAX_LUA_MEMORY - engine->m_luaMemUsage) : 0;
            QFile f(chk.resolved);
            if (fileBytes > roomBytes) {
                refusal = Refusal::TooLarge;
            } else if (!f.open(QIODevice::ReadOnly)) {
                refusal = Refusal::Unopenable;
            } else {
                const QByteArray data = f.read(roomBytes);  // bounded if the file grew
                if (!pushBytesProtected(L, data.constData(),
                                        static_cast<size_t>(data.size())))
                    refusal = Refusal::NoMemory;
            }
        }
    }
    switch (refusal) {
    case Refusal::BadPath:
        return luaL_error(L, "project.read: \"%s\" escapes project root", rel);
    case Refusal::Missing:
        return luaL_error(L, "project.read: no such file: %s", rel);
    case Refusal::NotRegular:
        return luaL_error(L, "project.read: %s is not a regular file", rel);
    case Refusal::Unopenable:
        return luaL_error(L, "project.read: cannot open %s", rel);
    case Refusal::TooLarge:
        return luaL_error(L, "project.read: %s is %I bytes, over the %I bytes of "
                             "query memory left", rel,
                          static_cast<lua_Integer>(fileBytes),
                          static_cast<lua_Integer>(roomBytes));
    case Refusal::NoMemory:
        return luaL_error(L, "project.read: not enough memory for %s", rel);
    case Refusal::None:
        break;
    }
    return 1;
}

int LuaEngine::lua_project_list(lua_State *L) {
    LuaEngine *engine = getEngine(L);
    if (!engine) return luaL_error(L, "project.list: no engine");
    const char *sub = (lua_gettop(L) >= 1 && !lua_isnoneornil(L, 1))
        ? luaL_checkstring(L, 1) : nullptr;
    // ANTS-3847 — as in lua_project_read: luaL_error longjmps past this
    // frame's destructors, so settle the refusal in a scope and raise with no
    // C++ object alive. `resolvedSub` stays null on every refusal, and a null
    // QString owns no heap memory.
    enum class Refusal : unsigned char { None, BadPath, NotADirectory };
    Refusal refusal = Refusal::None;
    QString resolvedSub;
    if (sub) {
        const auto chk = PathValidation::validatePath(
            QString::fromUtf8(sub), engine->m_queryRoot,
            QStringLiteral("project_query"), QStringLiteral("subdir"));
        if (chk.bad)
            refusal = Refusal::BadPath;
        else if (chk.resolved.isEmpty() || !QFileInfo(chk.resolved).isDir())
            refusal = Refusal::NotADirectory;
        else
            resolvedSub = chk.resolved;
    }
    switch (refusal) {
    case Refusal::BadPath:
        return luaL_error(L, "project.list: \"%s\" escapes project root", sub);
    case Refusal::NotADirectory:
        return luaL_error(L, "project.list: not a directory: %s", sub);
    case Refusal::None:
        break;
    }
    // ANTS-5070 — every C++ object that owns memory lives in this scope, and
    // the table is built inside a protected call, so a push that runs out of
    // memory raises only after the scope has ended.
    bool pushed = false;
    bool tooMany = false;   // ANTS-5107 — raised after this scope, like OOM
    const int entryCap = g_projectListEntryCap.load();
    {
        const QString base = sub ? resolvedSub : engine->m_queryRoot;
        // Enumerate regular files (incl. dotfiles like .gitignore — project
        // content), skipping only .git/ (internal metadata; perf on big repos).
        const QDir rootDir(engine->m_queryRoot);
        // ANTS-2203 — canonical root for the per-entry containment check below.
        const QString canonRoot = QFileInfo(engine->m_queryRoot).canonicalFilePath();
        QList<QByteArray> rels;
        QDirIterator it(base,
                        QDir::Files | QDir::NoDotAndDotDot | QDir::Hidden,
                        QDirIterator::Subdirectories);
        int visited = 0;
        while (it.hasNext()) {
            const QString abs = it.next();
            // ANTS-5107 — bounded: a huge tree raises instead of being
            // walked in full. Counted before any skip, so .git/ counts too.
            if (++visited > entryCap) { tooMany = true; break; }
            const QString rel = rootDir.relativeFilePath(abs);
            if (rel == QStringLiteral(".git") ||
                rel.startsWith(QStringLiteral(".git/")) ||
                rel.contains(QStringLiteral("/.git/")))
                continue;
            // ANTS-2203 — re-validate each entry's canonical path against the
            // root so a symlink (leaf file OR an ancestor dir QDirIterator
            // followed) whose target escapes the project is not disclosed even
            // by name. project.read already canonicalises+validates, so this
            // keeps list ⊆ read-acceptable; an empty canonical path
            // (broken/escaping link) is skipped.
            const QString canon = QFileInfo(abs).canonicalFilePath();
            if (canon.isEmpty() ||
                (canon != canonRoot &&
                 !canon.startsWith(canonRoot + QLatin1Char('/'))))
                continue;
            rels.append(rel.toUtf8());
        }
        // Sort by raw UTF-8 bytes (QByteArray operator< is memcmp) — codepoint
        // order, locale-independent, so identical snapshots yield identical
        // bytes regardless of the runner's collation (INV-7; guards ANTS-2120).
        std::sort(rels.begin(), rels.end());
        if (!tooMany && lua_checkstack(L, 3)) {
            lua_pushcfunction(L, luaPushStringList);
            lua_pushlightuserdata(L, &rels);
            if (lua_pcall(L, 1, 1, 0) == LUA_OK)
                pushed = true;
            else
                lua_pop(L, 1);  // the error object
        }
    }
    if (tooMany) {
        resolvedSub = QString();  // a null QString owns no heap memory
        return luaL_error(L, "project.list: more than %d entries; list a "
                             "subdirectory instead", entryCap);
    }
    if (!pushed) {
        resolvedSub = QString();  // a null QString owns no heap memory
        return luaL_error(L, "project.list: not enough memory");
    }
    return 1;
}

void LuaEngine::setProjectListEntryCapForTest(int cap) {
    g_projectListEntryCap.store(cap > 0 ? cap : kProjectListMaxEntries);
}

int LuaEngine::lua_project_root(lua_State *L) {
    LuaEngine *engine = getEngine(L);
    bool pushed = false;
    {
        const QByteArray r = engine ? engine->m_queryRoot.toUtf8() : QByteArray();
        pushed = pushBytesProtected(L, r.constData(), static_cast<size_t>(r.size()));
    }
    if (!pushed) return luaL_error(L, "project.root: not enough memory");
    return 1;
}

LuaEngine::QueryResult LuaEngine::runQuery(const QString &code, const QString &root,
                                           qint64 timeoutMs, int resultCapBytes) {
    Q_ASSERT(thread() == QThread::currentThread());  // INV-1 — own thread only
    QueryResult qr;
    QElapsedTimer timer;
    timer.start();

    if (m_state) shutdown();  // fresh VM per call (INV-5) even on a reused engine
    setPcallBudgetMs(timeoutMs);
    if (!buildVm(/*queryMode=*/true, root)) {
        qr.code  = QStringLiteral("query_error");
        qr.error = QStringLiteral("project_query: VM construction failed");
        return qr;
    }

    auto fail = [&](const QString &codeStr, const QString &msg) -> QueryResult {
        qr.ok = false; qr.code = codeStr; qr.error = msg;
        qr.elapsedMs = timer.elapsed();
        shutdown();
        return qr;
    };

    // Load text-only (mode "t") — mirrors loadScript's bytecode rejection.
    const QByteArray codeUtf8 = code.toUtf8();
    int lr = luaL_loadbufferx(m_state, codeUtf8.constData(),
                              static_cast<size_t>(codeUtf8.size()),
                              "=project_query", "t");
    if (lr != LUA_OK) {
        const char *e = lua_tostring(m_state, -1);
        const QString msg = QStringLiteral("project_query: %1")
                                .arg(e ? QString::fromUtf8(e) : QStringLiteral("load error"));
        return fail(lr == LUA_ERRMEM ? QStringLiteral("query_oom")
                                     : QStringLiteral("query_error"), msg);
    }

    startPcallBudget();
    const int pr = lua_pcall(m_state, 0, 1, 0);  // exactly one result (§2.4)
    qr.elapsedMs = timer.elapsed();
    if (pr != LUA_OK) {
        const char *e = lua_tostring(m_state, -1);
        const QString msg = QStringLiteral("project_query: %1")
                                .arg(e ? QString::fromUtf8(e) : QStringLiteral("runtime error"));
        // m_timedOut (set by the wall-clock hook) wins over the LUA_ERRMEM
        // status so a budget kill never misreports as OOM.
        QString refusal = QStringLiteral("query_error");
        if (m_timedOut)              refusal = QStringLiteral("query_timeout");
        else if (pr == LUA_ERRMEM)   refusal = QStringLiteral("query_oom");
        return fail(refusal, msg);
    }

    // Marshal the single top-of-stack value.
    QString merr;
    t_marshalNodes = 0;
    t_marshalBudget = resultCapBytes;
    t_marshalOverBudget = false;
    // Inside the join's grace, so the caller is answered by this worker.
    t_marshalLate = false;
    t_marshalDeadline = timeoutMs > 0
        ? QDeadlineTimer(qMax<qint64>(0, timeoutMs + kQueryJoinGraceMs / 2 - timer.elapsed()))
        : QDeadlineTimer(QDeadlineTimer::Forever);
    const QJsonValue value = marshalLuaValue(m_state, lua_gettop(m_state), 1, merr);
    qr.marshalNodes = t_marshalNodes;
    if (t_marshalOverBudget)
        return fail(QStringLiteral("result_too_large"),
                    QStringLiteral("project_query: result is over the cap of %1 bytes — "
                                   "aggregate further (return a count, not the rows)")
                        .arg(resultCapBytes));
    if (t_marshalLate)
        return fail(QStringLiteral("query_timeout"), QStringLiteral("project_query: ") + merr);
    if (!merr.isEmpty())
        return fail(QStringLiteral("query_error"),
                    QStringLiteral("project_query: %1").arg(merr));

    const QByteArray bytes = serializeJsonValue(value);
    if (bytes.size() > resultCapBytes)
        return fail(QStringLiteral("result_too_large"),
                    QStringLiteral("project_query: result is %1 bytes (cap %2) — "
                                   "aggregate further (return a count, not the rows)")
                        .arg(bytes.size()).arg(resultCapBytes));

    qr.ok = true;
    qr.result = value;
    shutdown();
    return qr;
}

LuaEngine::QueryResult LuaEngine::runQueryThreaded(const QString &code, const QString &root,
                                                   qint64 timeoutMs, int resultCapBytes) {
    // ANTS-5107 — a detached worker that has since finished is no longer
    // wedged. Never removed, finished workers filled the cap and every later
    // query was refused for the life of the process.
    QVector<QueryZombie> finished;
    qsizetype wedged = 0;
    {
        QMutexLocker lock(&g_queryZombiesMutex);
        for (auto it = g_queryZombies.begin(); it != g_queryZombies.end();) {
            if (it->worker->isFinished()) {
                finished.append(*it);
                it = g_queryZombies.erase(it);
            } else {
                ++it;
            }
        }
        wedged = g_queryZombies.size();
    }
    // Deleted unlocked: ~QThread can wait for a thread still winding down.
    for (const QueryZombie &done : std::as_const(finished)) {
        delete done.worker;
        delete done.slot;
    }
    // ANTS-2194 — back-pressure: if too many prior workers are already wedged,
    // refuse rather than spawn yet another doomed (unreapable) thread. Bounds the
    // leak under a pathological wedge-loop.
    if (wedged >= kMaxQueryZombies) {
        QueryResult out;
        out.ok    = false;
        out.code  = QStringLiteral("query_error");
        out.error = QStringLiteral("project_query: %1 query workers already wedged "
                                   "(cap %2) — refusing new threaded query")
                        .arg(wedged).arg(kMaxQueryZombies);
        return out;
    }

    // Heap result slot: the worker may outlive this call (detach path), so
    // it must NOT write into a stack local. `code`/`root` are copied into
    // the worker's functor (each thread owns its QString refs).
    auto *slot = new QueryResult();
    QThread *worker = QThread::create([slot, code, root, timeoutMs, resultCapBytes]() {
        LuaEngine eng;  // QObject affinity = this worker thread
        *slot = eng.runQuery(code, root, timeoutMs, resultCapBytes);
    });
    worker->setObjectName(QStringLiteral("ants-project-query"));
    worker->setStackSize(kWorkerStackBytes);
    worker->start();

    if (worker->wait(timeoutMs + kQueryJoinGraceMs)) {
        const QueryResult out = *slot;
        delete worker;
        delete slot;
        return out;
    }

    // Detached — the snippet is stuck in an uninterruptible C call past the
    // join deadline. Keep worker + slot alive (the worker still writes the
    // slot); the dispatch worker resumes now with query_timeout.
    {
        QMutexLocker lock(&g_queryZombiesMutex);
        g_queryZombies.append({worker, slot});
        wedged = g_queryZombies.size();
    }
    // ANTS-2194 — log the running zombie count so a wedge-loop is observable
    // (a steadily climbing number is the signal a snippet class reliably hangs).
    qWarning("project_query: detached wedged worker; %d now leaked (cap %d)",
             static_cast<int>(wedged), kMaxQueryZombies);
    QueryResult out;
    out.ok    = false;
    out.code  = QStringLiteral("query_timeout");
    out.error = QStringLiteral("project_query: snippet exceeded %1 ms (detached)")
                    .arg(timeoutMs);
    return out;
}

QJsonObject LuaEngine::projectQueryVerb(const QJsonObject &req, bool enabled,
                                        qint64 timeoutMs, int resultCapBytes) {
    auto refuse = [](const QString &code, const QString &msg) {
        QJsonObject o;
        o[QStringLiteral("ok")]    = false;
        o[QStringLiteral("code")]  = code;
        o[QStringLiteral("error")] = msg;
        return o;
    };

    // §2.5 — feature gate is the FIRST statement, before any arg validation,
    // so a feature-off call yields query_disabled regardless of arg state.
    if (!enabled)
        return refuse(QStringLiteral("query_disabled"),
                      QStringLiteral("project_query is disabled (Settings → General → "
                                     "\"Let Ants run read-only project queries for Claude\")"));

    const QString rawCaller = req.value(QStringLiteral("caller_cwd")).toString();
    const QString root = QFileInfo(rawCaller).canonicalFilePath();
    if (root.isEmpty() || !QFileInfo(root).isDir())
        return refuse(QStringLiteral("cwd_bad"),
                      QStringLiteral("project_query: caller_cwd \"%1\" is not a directory")
                          .arg(rawCaller));

    const QString code = req.value(QStringLiteral("code")).toString();
    if (code.isEmpty())
        return refuse(QStringLiteral("missing_field"),
                      QStringLiteral("project_query: \"code\" is required (a read-only "
                                     "Lua snippet that returns a value)"));

    const QueryResult qr = runQueryThreaded(code, root, timeoutMs, resultCapBytes);
    if (!qr.ok)
        return refuse(qr.code, qr.error);

    QJsonObject o;
    o[QStringLiteral("ok")]         = true;
    o[QStringLiteral("result")]     = qr.result;
    o[QStringLiteral("elapsed_ms")] = qr.elapsedMs;
    return o;
}
