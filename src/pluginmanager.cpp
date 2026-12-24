#include "pluginmanager.h"
#include "pluginpermissions.h"

#include <QCoreApplication>
#include <QDeadlineTimer>
#include <QDateTime>
#include <QDebug>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QFileSystemWatcher>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QMutexLocker>
#include <QThread>
#include <QTimer>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <utility>

namespace {
// Handler execution time is measured on the monotonic clock: a wall-clock
// step (an NTP correction) during a handler would otherwise read as that
// handler running for the size of the step, and demote a healthy plugin.
qint64 monotonicMs() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

// ANTS-5107 — the name, size and modification time of every file under a
// plugin's directory. Two equal results mean its files have not changed.
QString filesFingerprint(const QString &dir) {
    QStringList entries;
    QDirIterator it(dir, QDir::Files | QDir::Hidden | QDir::NoDotAndDotDot,
                    QDirIterator::Subdirectories);
    while (it.hasNext()) {
        it.next();
        const QFileInfo fi = it.fileInfo();
        entries << QStringLiteral("%1\t%2\t%3")
                       .arg(fi.filePath())
                       .arg(fi.size())
                       .arg(fi.lastModified().toMSecsSinceEpoch());
    }
    entries.sort();
    return entries.join(QLatin1Char('\n'));
}
}  // namespace

bool PluginManager::devMode() {
    // Cached per-process: env var is read once at first call
    static const bool enabled = []() {
        const char *v = std::getenv("ANTS_PLUGIN_DEV");
        return v && v[0] && v[0] != '0';
    }();
    return enabled;
}

PluginManager::PluginManager(QObject *parent) : QObject(parent) {
    // Hot-reload watcher — only used when ANTS_PLUGIN_DEV=1. Idle cost is
    // zero because we never call addPath() in the non-dev path.
    m_watcher = new QFileSystemWatcher(this);
    // Debounce: editors often write-truncate-write, and a save can touch
    // several files. Each change restarts one timer, so a burst of changes
    // reloads once, 150 ms after the last (ANTS-5107).
    m_devReloadTimer = new QTimer(this);
    m_devReloadTimer->setSingleShot(true);
    m_devReloadTimer->setInterval(150);
    connect(m_devReloadTimer, &QTimer::timeout, this,
            [this]() { reloadAll(m_watchedEnabled, m_watchedDisabled); });
    connect(m_watcher, &QFileSystemWatcher::fileChanged, this, [this](const QString &path) {
        // ANTS-1788 — never reload outside dev mode. Inert today (no
        // paths are watched in the non-dev path) but a future watch
        // added outside dev mode would otherwise trigger a surprise
        // reloadAll teardown of live plugins.
        if (!devMode()) return;
        emit logMessage(QString("[plugin-dev] file changed: %1").arg(path));
        m_devReloadTimer->start();
    });
    connect(m_watcher, &QFileSystemWatcher::directoryChanged, this, [this](const QString &path) {
        if (!devMode()) return;  // ANTS-1788 — see fileChanged above
        emit logMessage(QString("[plugin-dev] dir changed: %1").arg(path));
        m_devReloadTimer->start();
    });

    // ANTS-1750 — self-owned 2 s health tick. Each plugin VM runs on its own
    // worker thread; the GUI controller cannot interrupt a single
    // uninterruptible C call mid-flight, so it detects one here (execution
    // time past budget + grace) and demotes the plugin to observe-only. This
    // is deliberately PluginManager's own timer, not MainWindow's status
    // timer (which the controller can't reach). See healthTick().
    m_healthTimer = new QTimer(this);
    m_healthTimer->setInterval(2000);
    connect(m_healthTimer, &QTimer::timeout, this, &PluginManager::healthTick);
    m_healthTimer->start();
}

PluginManager::~PluginManager() {
    unloadAll();
}

void PluginManager::setPluginDir(const QString &dir) {
    m_pluginDir = dir;
    QDir().mkpath(dir);
}

void PluginManager::unloadAll() {
    // ANTS-1750 — tear down each worker. teardownEngine posts Unload +
    // shutdown + quit to the worker (FIFO); finishTeardown waits; a worker
    // stuck in an uninterruptible C call is detached into m_zombies rather
    // than joined (INV-4) and every lua_close stays on the worker (INV-12).
    // The ANTS-1173 re-entrancy UAF is gone for free: an Unload handler now
    // runs on the worker and can only signal the GUI via queued connections,
    // so it cannot synchronously re-enter fireEvent against a half-torn-down
    // m_engines.
    reportDroppedMessages();
    const auto names = m_engines.keys();
    for (const QString &name : names) {
        teardownEngine(m_engines.value(name, nullptr),
                       m_threads.value(name, nullptr));
    }
    // ANTS-5107 — one deadline for every worker, not one each, so N stuck
    // plugins still end teardown within m_teardownMs (INV-4).
    const QDeadlineTimer deadline(m_teardownMs);
    for (const QString &name : names) {
        finishTeardown(m_engines.value(name, nullptr),
                       m_threads.value(name, nullptr), deadline);
    }
    m_engines.clear();
    m_threads.clear();
    m_execStart.clear();
    m_demoted.clear();
    m_loadedFiles.clear();
}

void PluginManager::teardownEngine(LuaEngine *engine, QThread *thread) {
    if (!engine && !thread) return;
    if (!thread) {            // engine without a worker — should not happen
        delete engine;        // safe: never moved, lives on the GUI thread
        return;
    }
    if (engine) {
        // The settings.get and settings.set edges stay connected: an Unload
        // handler reads and saves its state through them, and
        // waitServicingCalls answers those blocking calls during the wait
        // (spec S5b, ANTS-6024).

        // ANTS-5107 — skip the worker's queued backlog and end its running
        // handler, so Unload is not held past the deadline.
        engine->beginTeardown();

        // FIFO on the worker: run the Unload handler, then shutdown
        // (lua_close on the worker — INV-12), then quit the worker's own
        // event loop from inside it so the two posted calls are guaranteed
        // to run first. The quit is posted to the ENGINE (worker affinity),
        // not to the QThread (GUI affinity) — posting to the thread object
        // would queue onto the GUI loop, which is not running during wait().
        QMetaObject::invokeMethod(engine, "dispatchEvent", Qt::QueuedConnection,
                                  Q_ARG(int, int(PluginEvent::Unload)),
                                  Q_ARG(QString, engine->pluginName()));
        QMetaObject::invokeMethod(engine, "shutdown", Qt::QueuedConnection);
        QMetaObject::invokeMethod(engine, [thread]() { thread->quit(); },
                                  Qt::QueuedConnection);
    } else {
        thread->quit();
    }
}

bool PluginManager::waitServicingCalls(QThread *thread,
                                       const QDeadlineTimer &deadline) {
    // ANTS-5107 — a worker blocked in settings.get or settings.set waits on
    // this thread. Deliver those calls between short waits, or the worker
    // and this thread wait on each other until the deadline. Only calls
    // addressed to this PluginManager are delivered; no other GUI work runs.
    for (;;) {
        QCoreApplication::sendPostedEvents(this, QEvent::MetaCall);
        const qint64 slice =
            std::min<qint64>(kServiceSliceMs, deadline.remainingTime());
        if (thread->wait(QDeadlineTimer(slice))) return true;
        if (deadline.hasExpired()) return false;
    }
}

void PluginManager::finishTeardown(LuaEngine *engine, QThread *thread,
                                   const QDeadlineTimer &deadline) {
    if (!thread) return;      // teardownEngine already deleted the engine
    if (waitServicingCalls(thread, deadline)) {
        // Clean exit — the worker drained Unload + shutdown (m_state now
        // null) and quit. Deleting the engine on the GUI thread is safe now
        // the worker has finished; ~LuaEngine's shutdown() is a no-op (no
        // lua_close on the GUI thread). INV-11 / INV-12.
        // ANTS-1803 — drop the health-bookkeeping keys BEFORE delete so a
        // reused heap address can't make the next-loaded engine alias a stale
        // "demoted" entry (the keys are raw LuaEngine* pointers).
        m_demoted.remove(engine);
        m_execStart.remove(engine);
        delete engine;
        delete thread;
    } else {
        // Worker stuck in an uninterruptible C call — detach. Do NOT delete
        // or shutdown (its lua_State is owned by the stuck C frame); hold the
        // pair until process exit. The thread is parentless so PM destruction
        // never deletes a still-running QThread. INV-4.
        // ANTS-1804 — sever the zombie's signals to this PluginManager first.
        // A worker that returns from its stuck C call after detach would
        // otherwise deliver queued sendToTerminal/eventCompleted/etc. into a
        // PluginManager that may already be destroyed (it is parented to
        // MainWindow, torn down at app exit while zombies are never joined).
        if (engine) QObject::disconnect(engine, nullptr, this, nullptr);
        m_demoted.remove(engine);
        m_execStart.remove(engine);
        m_zombies.append(Zombie{thread, engine});
        // ANTS-5107 — scanAndLoad loads this plugin again only once its
        // files differ from the ones it was loaded from, so a plugin that
        // wedges does not leave a new zombie on every reload.
        if (engine) {
            const QString &name = engine->pluginName();
            m_wedgedFiles.insert(name, m_loadedFiles.value(name));
        }
        // ANTS-2194 — include the running zombie count so a wedge-loop (a plugin
        // class that reliably hangs on teardown) is observable as a climbing
        // number rather than a silent per-event leak.
        emit logMessage(QString("Plugin worker did not stop in %1ms — "
                                "detached: %2 (%3 plugin workers now leaked)")
                            .arg(m_teardownMs)
                            .arg(engine ? engine->pluginName() : QString())
                            .arg(m_zombies.size()));
    }
}

void PluginManager::wireEngine(LuaEngine *engine) {
    // Outbound signals — Auto connections become queued automatically once
    // the engine lives on a worker thread (evaluated at emit time), so these
    // need no change beyond the engine's affinity.
    connect(engine, &LuaEngine::sendToTerminal, this, &PluginManager::sendToTerminal);
    connect(engine, &LuaEngine::showNotification, this, &PluginManager::showNotification);
    connect(engine, &LuaEngine::logMessage, this, &PluginManager::logMessage);
    // ANTS-5107 — status text and palette entries arrive latest-only: one
    // queued call takes whatever is waiting when it runs. The lambda holds
    // the box, not the engine, so it is safe however late it runs.
    connect(engine, &LuaEngine::uiUpdatesPending, this,
            [this, ui = engine->uiUpdates(), name = engine->pluginName()]() {
        bool hasStatus = false;
        QString status;
        QList<LuaEngine::PaletteEntry> palette;
        {
            QMutexLocker lock(&ui->mutex);
            ui->pending = false;
            hasStatus = std::exchange(ui->hasStatus, false);
            status.swap(ui->status);
            palette.swap(ui->palette);
        }
        if (hasStatus) emit statusMessage(status);
        for (const auto &e : palette)
            emit paletteEntryRegistered(name, e.title, e.action, e.hotkey);
    });
    connect(engine, &LuaEngine::clipboardWriteRequested,
            this, &PluginManager::clipboardWriteRequested);
    // ANTS-1750 § 2.3 — settings.get is the one synchronous worker→GUI read.
    // BlockingQueuedConnection: the WORKER blocks until the GUI fills
    // QString &out (Config is touched only on the GUI/Config thread). The
    // GUI never blocks on a worker (§ 2.4), so the directions are acyclic —
    // no deadlock. Intentionally unbounded (§ 2.3): only the plugin waits,
    // never the UI. The second hop (PM → MainWindow lambda) stays a direct
    // same-thread call that runs inside this block, so `out` is filled before
    // the worker resumes.
    connect(engine, &LuaEngine::settingsGetRequested,
            this, &PluginManager::settingsGetRequested,
            Qt::BlockingQueuedConnection);
    // ANTS-5419 — settings.set now waits for the store's answer, so a
    // refused write raises in the plugin. Same direction as settings.get:
    // only the worker blocks, never the GUI.
    connect(engine, &LuaEngine::settingsSetRequested,
            this, &PluginManager::settingsSetRequested,
            Qt::BlockingQueuedConnection);
    // ANTS-1750 — execution-time bracketing for healthTick(). These slots
    // run on the GUI thread (queued from the worker); m_execStart is touched
    // only here and in healthTick(). INV-3.
    connect(engine, &LuaEngine::eventStarted, this, [this, engine](quint64) {
        m_execStart.insert(engine, monotonicMs());
    });
    connect(engine, &LuaEngine::eventCompleted, this, [this, engine](quint64) {
        m_execStart.remove(engine);
    });
}

void PluginManager::firePaletteAction(const QString &pluginName, const QString &actionId) {
    // ANTS-1750 INV-10 — targeted dispatch must not run lua_* on the GUI
    // thread; route through the queued dispatchTo().
    dispatchTo(pluginName, PluginEvent::PaletteAction, actionId);
}

void PluginManager::dispatchTo(const QString &pluginName, PluginEvent event,
                               const QString &data) {
    LuaEngine *engine = m_engines.value(pluginName, nullptr);
    if (!mayReceive(engine, event)) return;
    QMetaObject::invokeMethod(engine, "dispatchEvent", Qt::QueuedConnection,
                              Q_ARG(int, int(event)), Q_ARG(QString, data));
}

QList<LuaEngine *> PluginManager::healthyEngines() const {
    QList<LuaEngine *> out;
    out.reserve(m_engines.size());
    for (auto *engine : m_engines) {
        if (engine && !m_demoted.contains(engine)) out << engine;
    }
    return out;
}

void PluginManager::reportDroppedMessages() {
    for (auto *engine : std::as_const(m_engines)) {
        if (!engine) continue;
        const LuaEngine::DroppedMessages d = engine->takeDroppedMessages();
        if (d.logs != 0 || d.notifications != 0)
            emit logMessage(QString("Plugin %1 sent messages too fast: dropped %2 log "
                                    "and %3 notification messages")
                                .arg(engine->pluginName())
                                .arg(d.logs)
                                .arg(d.notifications));
        // ANTS-6507
        if (d.sends != 0)
            emit logMessage(QString("Plugin %1 sent text too fast: dropped %2 ants.send calls")
                                .arg(engine->pluginName())
                                .arg(d.sends));
        if (d.clipboardWrites != 0)
            emit logMessage(QString("Plugin %1 wrote to the clipboard too fast: dropped %2 writes")
                                .arg(engine->pluginName())
                                .arg(d.clipboardWrites));
        // ANTS-7375
        if (d.events != 0)
            emit logMessage(QString("Plugin %1 fell behind: dropped %2 events")
                                .arg(engine->pluginName())
                                .arg(d.events));
    }
}

void PluginManager::healthTick() {
    reportDroppedMessages();
    if (m_execStart.isEmpty()) return;
    const qint64 now = monotonicMs();
    // Collect first so demotion doesn't mutate m_execStart mid-iteration.
    QList<LuaEngine *> toDemote;
    for (auto it = m_execStart.cbegin(); it != m_execStart.cend(); ++it) {
        LuaEngine *engine = it.key();
        if (!engine || m_demoted.contains(engine)) continue;
        // Execution time, not queue wait: a backed-up but healthy worker
        // re-arms eventStarted per handler so each stays short; a worker stuck
        // in one C call emits eventStarted then never eventCompleted, so its
        // execution time ages past the deadline. INV-3.
        // ANTS-8075 — time spent waiting on this thread is not the plugin's.
        const qint64 ran = now - it.value() - engine->guiWaitedMs();
        if (ran > engine->pcallBudgetMs() + m_healthGraceMs)
            toDemote << engine;
    }
    for (LuaEngine *engine : toDemote) {
        engine->requestAbort();   // raises luaL_error if the hook can fire
        m_demoted.insert(engine);
        emit logMessage(QString("Plugin demoted (handler exceeded %1ms): %2")
                            .arg(engine->pcallBudgetMs() + m_healthGraceMs)
                            .arg(engine->pluginName()));
    }
}

static void parseManifestInto(PluginInfo &info, const QJsonObject &obj) {
    // Indie-review-2026-05-14 lane-6 C-1: do NOT let the manifest
    // override `info.name`. The on-disk directory name is the safe
    // primary key — it gates the grant store, the engine registry,
    // and the permission prompt. A spoofed manifest name would let an
    // attacker plugin inherit another plugin's grants. The optional
    // human-readable form lives in `displayName` instead.
    info.displayName = obj["name"].toString(info.name);
    info.description = obj["description"].toString();
    info.version = obj["version"].toString("0.1.0");
    info.author = obj["author"].toString();
    if (obj.contains("permissions") && obj["permissions"].isArray()) {
        QStringList perms;
        for (const auto elems = obj["permissions"].toArray(); const auto &v : elems) {
            if (!v.isString()) continue;
            const QString p = v.toString();
            // Drop a permission no gate checks, so the prompt never asks
            // the user to grant something a plugin cannot use.
            if (PluginPermission::isKnown(p)) perms << p;
        }
        info.permissions = perms;
    }
    if (obj.contains("settings_schema") && obj["settings_schema"].isObject()) {
        info.settingsSchema = obj["settings_schema"].toObject();
    }
    if (obj.contains("keybindings") && obj["keybindings"].isObject()) {
        info.keybindings = obj["keybindings"].toObject();
    }
}

// Fills `info` from the plugin's optional manifest.json. A missing,
// unreadable, oversized or unparseable manifest leaves `info` as it is, and
// so does one that is not a regular file (ANTS-6645: opening a FIFO here
// would block the GUI thread at every startup).
static void readManifestInto(PluginInfo &info, const QString &manifestPath) {
    if (!QFileInfo(manifestPath).isFile()) return;
    QFile f(manifestPath);
    if (!f.open(QIODevice::ReadOnly)) return;
    // 0.7.33: cap manifest size before reading. Pre-fix `f.readAll()`
    // allocated whatever the on-disk file claimed it had — a 4 GB manifest
    // would OOM the process before QJsonDocument::fromJson got a chance to
    // reject it. 1 MiB is ~250 plugins worth of permissions/description
    // text; legitimate manifests are <10 KiB.
    constexpr qint64 kMaxManifestBytes = 1024 * 1024;  // 1 MiB
    if (f.size() > kMaxManifestBytes) {
        qWarning("Ants: plugin manifest %s exceeds %lld-byte cap "
                 "(%lld bytes on disk) — skipped",
                 qUtf8Printable(manifestPath),
                 static_cast<long long>(kMaxManifestBytes),
                 static_cast<long long>(f.size()));
        return;
    }
    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(
        f.read(kMaxManifestBytes), &err);
    if (doc.isObject()) {
        parseManifestInto(info, doc.object());
        return;
    }
    qWarning("Ants: plugin manifest %s failed to parse: %s (byte offset %d)",
             qUtf8Printable(manifestPath),
             qUtf8Printable(err.errorString()), err.offset);
}

void PluginManager::scanAndLoad(const QStringList &enabledList, const QStringList &disabledList) {
    m_watchedEnabled = enabledList;  // the newest request, for hot-reload too
    m_watchedDisabled = disabledList;
    // ANTS-8075 — a permission prompt runs a nested event loop, so a reload
    // can be asked for inside a scan. It runs once that scan has ended.
    if (m_scanning) {
        m_rescanWanted = true;
        return;
    }
    m_scanning = true;
    do {
        m_rescanWanted = false;
        // Copies: a request made during the scan overwrites the members.
        const QStringList enabled = m_watchedEnabled;
        const QStringList disabled = m_watchedDisabled;
        scanOnce(enabled, disabled);
    } while (m_rescanWanted);
    m_scanning = false;
}

void PluginManager::scanOnce(const QStringList &enabledList, const QStringList &disabledList) {
    emit pluginsAboutToLoad();   // ANTS-6846 — before any plugin can run
    unloadAll();
    m_plugins.clear();

    if (m_pluginDir.isEmpty()) return;

    // 0.7.33: anchor to the canonical path so a symlink pointing the
    // plugin directory at /etc, ~/.ssh, or anywhere else can't trick
    // the scan into loading code from outside the user's plugin tree.
    // canonicalFilePath returns "" if the path doesn't exist or
    // resolves outside readable scope; fall back to the literal path
    // in that case (the dir.exists() check below handles the
    // non-existent case identically pre- and post-canonicalization).
    QString canonicalRoot =
        QFileInfo(m_pluginDir).canonicalFilePath();
    if (canonicalRoot.isEmpty()) canonicalRoot = m_pluginDir;
    const QString canonicalRootPrefix = canonicalRoot
        + QStringLiteral("/");

    QDir dir(canonicalRoot);
    if (!dir.exists()) return;

    if (devMode()) {
        emit logMessage(QString("[plugin-dev] scanning %1 (enabled=%2)")
                        .arg(canonicalRoot, enabledList.join(',')));
    }

    // Scan for plugin directories containing init.lua. NoSymLinks
    // rejects sub-entries whose name resolves through a symlink
    // (the per-entry canonical-path check below is a backstop that
    // catches symlinks only; NoSymLinks is the cheap first-pass filter).
    QStringList dirs = dir.entryList(
        QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks);

    // Reset watcher (removes old paths)
    if (devMode() && m_watcher) {
        if (!m_watcher->files().isEmpty()) m_watcher->removePaths(m_watcher->files());
        if (!m_watcher->directories().isEmpty()) m_watcher->removePaths(m_watcher->directories());
    }

    for (const QString &pluginDirName : dirs) {
        QString pluginPath = canonicalRoot + "/" + pluginDirName;

        // 0.7.33: confirm the entry's canonical path is anchored
        // INSIDE the canonical plugin root. NoSymLinks above filters
        // most escape patterns; this check is a backstop that catches
        // symlinks only (canonicalFilePath follows symlinks; it cannot
        // see a bind mount). Reject silently — a plugin tree shouldn't
        // contain anything that needs canonicalization beyond a
        // single component.
        const QString canonicalPlugin =
            QFileInfo(pluginPath).canonicalFilePath();
        if (canonicalPlugin.isEmpty() ||
            !canonicalPlugin.startsWith(canonicalRootPrefix)) {
            qWarning("Ants: plugin entry %s resolves outside the plugin "
                     "root (%s) — skipped",
                     qUtf8Printable(pluginPath),
                     qUtf8Printable(canonicalRoot));
            continue;
        }

        QString initLua = canonicalPlugin + "/init.lua";

        // ANTS-6645 — a regular file only: opening a FIFO blocks until a
        // writer appears, which would wedge the plugin's worker.
        if (!QFileInfo(initLua).isFile()) {
            // ANTS-8081 — an editor may replace the file by a delete and a
            // write: watch the folder, so the file's return loads the plugin.
            if (devMode() && m_watcher) m_watcher->addPath(canonicalPlugin);
            continue;
        }

        // Reject a symlinked init.lua. The plugin directory is already
        // canonicalised, but a symlink at init.lua itself could point
        // at /etc/passwd, ~/.ssh/id_rsa, or any other file the user can
        // read; parsing fails harmlessly, but Lua's error string would
        // leak the file's first line via lua_tostring(err) when the
        // parse fails.
        if (QFileInfo(initLua).isSymLink()) {
            qWarning("Plugin %s: init.lua is a symlink — rejected",
                     qUtf8Printable(pluginDirName));
            continue;
        }

        PluginInfo info;
        info.path = canonicalPlugin;
        info.name = pluginDirName;

        const QString manifestPath = canonicalPlugin + "/manifest.json";
        readManifestInto(info, manifestPath);

        info.enabled = !disabledList.contains(pluginDirName) &&
                       (enabledList.isEmpty() || enabledList.contains(pluginDirName));
        m_plugins.append(info);

        if (info.enabled) {
            if (stillWedged(info)) {
                emit logMessage(QString("Plugin %1 not reloaded: it stopped "
                                        "responding, and its files have not "
                                        "changed since. Edit them to load it.")
                                    .arg(info.name));
            } else {
                loadPlugin(info);
            }
            if (devMode() && m_watcher) {
                // Watch init.lua + manifest.json for edits
                m_watcher->addPath(initLua);
                if (QFile::exists(manifestPath)) m_watcher->addPath(manifestPath);
                m_watcher->addPath(canonicalPlugin);
            }
        }
    }

    emit pluginsReloaded();
}

void PluginManager::reloadAll(const QStringList &enabledList, const QStringList &disabledList) {
    scanAndLoad(enabledList, disabledList);
}

void PluginManager::applyLists(const QStringList &enabledList, const QStringList &disabledList) {
    if (enabledList != m_watchedEnabled || disabledList != m_watchedDisabled)
        reloadAll(enabledList, disabledList);
}

bool PluginManager::stillWedged(const PluginInfo &info) {
    const auto it = m_wedgedFiles.find(info.name);
    if (it == m_wedgedFiles.end()) return false;
    if (it.value() == filesFingerprint(info.path)) return true;
    m_wedgedFiles.erase(it);
    return false;
}

void PluginManager::loadPlugin(const PluginInfo &info) {
    // ANTS-1370 (lane-6 L-4) — defensive duplicate-name guard. info.name is a
    // directory name from one entryList call, so two entries cannot share it
    // today; a second load under a taken name would collide silently on
    // m_engines.insert below and leak the first engine + worker thread.
    if (m_engines.contains(info.name)) {
        emit logMessage(QString("Skipping duplicate plugin name: %1").arg(info.name));
        return;
    }

    // Permission acceptance. If the manifest declares permissions and the user
    // hasn't granted them yet (per the GrantStore callback), prompt via
    // PermissionPrompt. With no prompt wired, a permission not already saved
    // is denied; saved grants the manifest still requests are honoured.
    QStringList granted;
    if (!info.permissions.isEmpty()) {
        QStringList saved = m_grantLoad ? m_grantLoad(info.name) : QStringList{};
        // ANTS-8075 — prompt only for a permission the user has not been
        // asked about; a saved grant counts as asked.
        QStringList asked = saved;
        if (m_askedLoad) asked += m_askedLoad(info.name);
        bool needsPrompt = false;
        for (const auto &p : info.permissions) {
            if (!asked.contains(p)) { needsPrompt = true; break; }
        }
        if (needsPrompt && m_permissionPrompt) {
            // Intersect the
            // prompt result with the requested set. The user-facing
            // prompt CAN return more permissions than the manifest
            // asked for (e.g. a buggy implementation that returns
            // every checkbox on the dialog regardless of source);
            // intersection prevents a manifest from acquiring
            // privileges it never declared. Also, since the manifest
            // is filtered against PluginPermission::kAll above, the
            // intersection here is automatically also filtered
            // against the canonical list — no path lets unknown
            // permission strings reach engine->setPermissions.
            PluginInfo shown = info;
            for (const QString &p : info.permissions) {
                if (asked.contains(p) && !saved.contains(p)) shown.refusedPermissions << p;
            }
            QStringList raw = m_permissionPrompt(shown, info.permissions);
            for (const QString &p : raw) {
                if (info.permissions.contains(p)) granted << p;
            }
            if (m_grantSave) m_grantSave(info.name, granted);
            if (m_askedAdd) m_askedAdd(info.name, info.permissions);
        } else {
            // Reached when nothing requested is new to the user, or when a
            // prompt is needed but none is wired.
            // Indie-review-2026-05-14 lane-6 M-2: filter the saved
            // grant list against the manifest's CURRENT permissions
            // before honouring it. Pre-fix, if a plugin shrunk its
            // requested permissions between sessions (manifest edited
            // from ["clipboard.write", "settings"] to just
            // ["clipboard.write"]), the engine still ran with both
            // grants because `saved` still contained the old one.
            // The hasPermission gates each ants.* call, but the
            // manifest-vs-engine asymmetry violates the documented
            // contract that the manifest is the source of truth.
            for (const QString &p : saved) {
                if (info.permissions.contains(p)) granted << p;
            }
        }
    }

    // ANTS-1750 — parentless engine (Qt refuses moveToThread on a parented
    // QObject) moved onto its own worker QThread. Lifetime is managed
    // explicitly: finishTeardown() deletes it on the GUI thread once its
    // worker has finished, or detaches it into m_zombies if the worker is
    // wedged. INV-11.
    m_loadedFiles.insert(info.name, filesFingerprint(info.path));
    auto *engine = new LuaEngine(nullptr);
    engine->setPluginName(info.name);
    engine->setPermissions(granted);
    wireEngine(engine);  // connect signals while the engine is still on the GUI thread

    // Parentless thread too — a zombie (stuck) thread must outlive PM, so it
    // can't be a PM child (deleting a running QThread aborts). finishTeardown
    // owns the clean-path delete; zombies leak until process exit by design.
    auto *thread = new QThread(nullptr);
    thread->setObjectName(QStringLiteral("ants-plugin-") + info.name);
    thread->setStackSize(LuaEngine::kWorkerStackBytes);   // INV-9
    engine->moveToThread(thread);
    thread->start();

    m_engines.insert(info.name, engine);
    m_threads.insert(info.name, thread);

    QString initLua = info.path + "/init.lua";
    if (devMode()) {
        emit logMessage(QString("[plugin-dev] loading %1 from %2 (granted: %3)")
                        .arg(info.name, initLua, granted.join(',')));
    }
    // Three queued posts to the same worker, processed FIFO:
    // initialize → loadScript(init.lua) → Load. Failure gating is worker-side
    // via the m_state latch (§ 2.2.2): a failed initialize leaves m_state
    // null so the following posts no-op; a loadScript script error calls
    // shutdown() on the worker, nulling m_state and gating Load. The GUI
    // never waits on any of the three.
    QMetaObject::invokeMethod(engine, "initialize", Qt::QueuedConnection);
    QMetaObject::invokeMethod(engine, "loadScript", Qt::QueuedConnection,
                              Q_ARG(QString, initLua));
    QMetaObject::invokeMethod(engine, "dispatchEvent", Qt::QueuedConnection,
                              Q_ARG(int, int(PluginEvent::Load)),
                              Q_ARG(QString, info.name));
    emit logMessage(QString("Loading plugin: %1 v%2").arg(info.name, info.version));
}

bool PluginManager::fireEvent(PluginEvent event, const QString &data) {
    // ANTS-1750 — non-blocking broadcast: post to each healthy worker and
    // return to the GUI event loop immediately (INV-2). No veto for async
    // events — every event is fire-and-forget, and the synchronous veto of
    // ANTS-1750 § 2.6 is not planned (ANTS-6770). ANTS-5107 — a plugin with no handler
    // for the event is not sent it. ANTS-4272 — nor one lacking the
    // permission the event needs.
    // ANTS-7375 — and not past its queue cap: the drop is counted and
    // reported by reportDroppedMessages.
    for (auto *engine : std::as_const(m_engines)) {
        if (!mayReceive(engine, event) || !engine->tryQueueEvent()) continue;
        QMetaObject::invokeMethod(engine, "dispatchQueuedEvent", Qt::QueuedConnection,
                                  Q_ARG(int, int(event)), Q_ARG(QString, data));
    }
    return true;
}

QString PluginManager::permissionFor(PluginEvent e) {
    switch (e) {
    case PluginEvent::Output:
    case PluginEvent::Line:
        return QString::fromLatin1(PluginPermission::kTerminalRead);
    case PluginEvent::KeyPress:
        return QString::fromLatin1(PluginPermission::kInputKeys);
    default:
        return {};
    }
}

bool PluginManager::mayReceive(LuaEngine *engine, PluginEvent e) const {
    if (!engine || m_demoted.contains(engine)) return false;
    if (!engine->handlesEvent(e)) return false;
    const QString perm = permissionFor(e);
    return perm.isEmpty() || engine->hasPermission(perm);
}

bool PluginManager::wants(PluginEvent e) const {
    for (auto *engine : std::as_const(m_engines)) {
        if (mayReceive(engine, e)) return true;
    }
    return false;
}

void PluginManager::setRecentOutput(const QString &output) {
    // ANTS-2001 — NB: no caller wires this yet, so ants.get_output() returns
    // empty in shipping builds (PLUGINS.md documents the gap). Reserved
    // producer for a future output-feed commit.
    // ANTS-1750 INV-6 — queued so m_recentOutput is mutated on the worker.
    for (auto *engine : healthyEngines())
        QMetaObject::invokeMethod(engine, "setRecentOutput", Qt::QueuedConnection,
                                  Q_ARG(QString, output));
}

void PluginManager::setCwd(const QString &cwd) {
    // ANTS-2001 — NB: no caller wires this yet, so ants.get_cwd() returns
    // empty in shipping builds (PLUGINS.md documents the gap). Reserved
    // producer for a future cwd-feed commit.
    // ANTS-1750 INV-6 — queued so m_cwd is mutated on the worker.
    for (auto *engine : healthyEngines())
        QMetaObject::invokeMethod(engine, "setCwd", Qt::QueuedConnection,
                                  Q_ARG(QString, cwd));
}
