// Finds, loads and unloads Lua plugins, and asks the user about their
// permissions.

#pragma once

#include "luaengine.h"

#include <QObject>
#include <QString>
#include <QStringList>
#include <QList>
#include <QMap>
#include <QHash>
#include <QSet>
#include <QJsonObject>

class QDeadlineTimer;
class QFileSystemWatcher;
class QThread;
class QTimer;

struct PluginInfo {
    QString name;          // On-disk directory name — primary key (security-critical)
    QString displayName;   // Human-readable label from manifest "name" field (ANTS-1295 indie-review C-1)
    QString description;
    QString version;
    QString author;
    QString path;          // Directory path
    QStringList permissions; // Manifest v2 "permissions" array
    QJsonObject settingsSchema; // Manifest v2 "settings_schema" (JSON Schema subset)
    QJsonObject keybindings; // Manifest v2 "keybindings" { "action-id": "Ctrl+Shift+X", ... }
    bool enabled = true;
    // ANTS-8075 — filled only for the permission prompt: requested
    // permissions the user has already refused.
    QStringList refusedPermissions;
};

// Discovers, loads, and manages Lua plugins
class PluginManager : public QObject {
    Q_OBJECT

public:
    explicit PluginManager(QObject *parent = nullptr);
    ~PluginManager() override;

    // ANTS_PLUGIN_DEV=1 enables verbose logging + hot reload for plugin authors
    static bool devMode();

    void setPluginDir(const QString &dir);
    const QString &pluginDir() const { return m_pluginDir; }

    // Scan for plugins and load enabled ones. An EMPTY enabledList enables
    // every plugin found; it does not disable them all. One in disabledList is
    // listed by plugins() and not loaded.
    void scanAndLoad(const QStringList &enabledList, const QStringList &disabledList = {});
    // reloadAll, when the lists differ from the last load's (ANTS-8058).
    void applyLists(const QStringList &enabledList, const QStringList &disabledList);
    // Test-only: the teardown deadline and the health check's grace.
    void setTeardownMsForTest(int ms) { m_teardownMs = ms; }
    void setHealthGraceMsForTest(qint64 ms) { m_healthGraceMs = ms; }
    void reloadAll(const QStringList &enabledList, const QStringList &disabledList = {});

    // Plugin list
    const QList<PluginInfo> &plugins() const { return m_plugins; }
    int pluginCount() const { return m_plugins.size(); }

    // Post the event asynchronously to every healthy plugin that handles it
    // and holds the permission it needs. Always returns true: nothing can
    // veto, and a veto is not planned (ANTS-6770).
    bool fireEvent(PluginEvent event, const QString &data = QString());

    // ANTS-4272 — the permission an event needs, or empty.
    // Output, Line -> "terminal.read"; KeyPress -> "input.keys"; else "".
    static QString permissionFor(PluginEvent e);
    // ANTS-4272 — true when a healthy engine handles `e` and, where
    // permissionFor(e) is non-empty, holds that permission. Lets an emit
    // site skip its work when nobody listens.
    bool wants(PluginEvent e) const;

    // Update context for all plugins
    void setRecentOutput(const QString &output);
    void setCwd(const QString &cwd);

    // Access to the engine for a given plugin (nullptr if not loaded)
    LuaEngine *engineFor(const QString &pluginName) const {
        return m_engines.value(pluginName, nullptr);
    }

    // Load-time acceptance callback: invoked when a plugin requests a
    // non-empty permission set and hasn't been granted in config yet.
    // Return the subset the user accepted (empty list to deny all).
    using PermissionPrompt = std::function<QStringList(const PluginInfo &info,
                                                       const QStringList &requested)>;
    void setPermissionPrompt(PermissionPrompt p) { m_permissionPrompt = std::move(p); }

    // Fire a palette_action event to a specific plugin's VM. Used by MainWindow
    // when the user triggers a plugin-registered palette entry (via click or
    // shortcut). Targeted, not broadcast — only the registering plugin sees it.
    void firePaletteAction(const QString &pluginName, const QString &actionId);

    // ANTS-1750 — targeted dispatch to one named plugin's worker (the
    // queued twin of fireEvent's broadcast loop; it filters through
    // mayReceive() as fireEvent does). The only supported entry into a worker
    // from the GUI thread; it queues and never blocks. Callers must NOT
    // use engineFor() to invoke a
    // lua_*-touching method on the GUI thread. firePaletteAction() and the
    // MainWindow keybinding shortcut both route through here. INV-10.
    void dispatchTo(const QString &pluginName, PluginEvent event,
                    const QString &data);
    // Persisted per-plugin grants (plugin -> permission list). Called back by
    // the permission prompt and used for subsequent loads without asking.
    using GrantStore = std::function<QStringList(const QString &pluginName)>;
    using GrantSave  = std::function<void(const QString &pluginName,
                                          const QStringList &granted)>;
    void setGrantStore(GrantStore load, GrantSave save) {
        m_grantLoad = std::move(load);
        m_grantSave = std::move(save);
    }
    // ANTS-8075 — the permissions the user has already been asked about,
    // refused ones included. `add` adds to the plugin's list. Unset, only
    // granted permissions count as asked.
    void setAskedStore(GrantStore load, GrantSave add) {
        m_askedLoad = std::move(load);
        m_askedAdd = std::move(add);
    }

signals:
    void sendToTerminal(const QString &text);
    void showNotification(const QString &title, const QString &message);
    void statusMessage(const QString &msg);
    void logMessage(const QString &msg);
    void clipboardWriteRequested(const QString &text);
    // Forwarded from engines — MainWindow wires these to the Config store
    void settingsGetRequested(const QString &pluginName, const QString &key, QString &out);
    void settingsSetRequested(const QString &pluginName, const QString &key, const QString &value,
                              QString &error);
    // ANTS-6846 — scanAndLoad() is starting: no plugin of this load has
    // run yet. A receiver drops what the last load registered here, not on
    // pluginsReloaded, which a permission prompt's nested event loop can
    // follow with entries this load already sent.
    void pluginsAboutToLoad();
    void pluginsReloaded();
    // 0.6.9 — ants.palette.register() forward. MainWindow rebuilds the
    // Ctrl+Shift+P palette + (when hotkey is non-empty) wires a QShortcut
    // that calls back into PluginManager::firePaletteAction(plugin, action).
    void paletteEntryRegistered(const QString &pluginName, const QString &title,
                                const QString &action, const QString &hotkey);

private slots:
    // ANTS-1750 — 2 s self-owned tick (NOT MainWindow's status timer).
    // Demotes any plugin whose currently-executing handler has run past
    // budget + grace (single-uninterruptible-C-call detection): sets the
    // engine's abort flag, drops it from healthyEngines(), logs it. INV-3.
    // ANTS-5107 — also reports the messages each plugin had dropped.
    void healthTick();

private:
    void scanOnce(const QStringList &enabledList, const QStringList &disabledList);
    void loadPlugin(const PluginInfo &info);
    void unloadAll();
    void wireEngine(LuaEngine *engine);
    // ANTS-1750 — loaded engines minus the demoted set.
    QList<LuaEngine *> healthyEngines() const;
    // The one "may this engine receive `e`" check: loaded, not demoted,
    // handles `e`, and holds permissionFor(e) where that is non-empty.
    // fireEvent, wants and dispatchTo all use it.
    bool mayReceive(LuaEngine *engine, PluginEvent e) const;
    // ANTS-1750 — posts Unload, shutdown and quit to the worker without
    // waiting. finishTeardown then waits; on a clean exit it destroys the
    // engine + thread, on timeout it detaches the pair into m_zombies. Keeps
    // all lua_close on the worker (INV-12) and bounds teardown (INV-4).
    void teardownEngine(LuaEngine *engine, QThread *thread);
    void finishTeardown(LuaEngine *engine, QThread *thread,
                        const QDeadlineTimer &deadline);
    // ANTS-5107 — waits for `thread`, delivering the blocking settings calls
    // a worker makes to this object meanwhile. False once `deadline` passes.
    bool waitServicingCalls(QThread *thread, const QDeadlineTimer &deadline);
    // ANTS-5107 — true while `info`'s files are those its abandoned worker
    // was loaded from. A change clears the record, so the plugin loads.
    bool stillWedged(const PluginInfo &info);
    // ANTS-5107 — log lines per plugin for what was dropped since the last
    // report: one for log and notify messages, one for ants.send calls
    // (ANTS-6507), one for events (ANTS-7375).
    void reportDroppedMessages();

    static constexpr int kServiceSliceMs = 10;   // wait between deliveries
    int m_teardownMs = 2000;        // INV-4 teardown deadline
    qint64 m_healthGraceMs = 1000;  // budget + grace slack

    QString m_pluginDir;
    QList<PluginInfo> m_plugins;
    QMap<QString, LuaEngine *> m_engines;  // keyed by plugin name
    QMap<QString, QThread *> m_threads;    // worker per plugin (parallel key)
    QFileSystemWatcher *m_watcher = nullptr;
    QTimer *m_devReloadTimer = nullptr;  // dev-mode reload debounce
    // The last load's lists, for hot-reload and applyLists.
    QStringList m_watchedEnabled;
    QStringList m_watchedDisabled;

    // ANTS-1750 — health bookkeeping. m_execStart: per-engine handler
    // execution-start ms on the monotonic clock (set on eventStarted,
    // cleared on eventCompleted),
    // touched only on the GUI thread. m_demoted: engines neutered this
    // session. m_zombies: detached worker pairs from a stuck-C-call
    // teardown — never joined, never deleted (bounded by runaways/session).
    QHash<LuaEngine *, qint64> m_execStart;
    QSet<LuaEngine *> m_demoted;
    struct Zombie { QThread *thread; LuaEngine *engine; };
    QList<Zombie> m_zombies;
    QTimer *m_healthTimer = nullptr;
    // ANTS-5107 — plugin name -> fingerprint of its files: m_loadedFiles as
    // each loaded plugin was loaded, m_wedgedFiles for each plugin whose
    // worker became a zombie. m_wedgedFiles outlives reloads; an entry is
    // dropped when the plugin's files no longer match it.
    QHash<QString, QString> m_loadedFiles;
    QHash<QString, QString> m_wedgedFiles;

    PermissionPrompt m_permissionPrompt;
    GrantStore m_grantLoad;
    GrantSave m_grantSave;
    GrantStore m_askedLoad;
    GrantSave m_askedAdd;

    bool m_scanning = false;      // ANTS-8075 — see scanAndLoad()
    bool m_rescanWanted = false;
};
