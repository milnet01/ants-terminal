// The main window: its tabs, panes, menus and status bar.

#pragma once

#include <memory>
#include "config.h"
#include "commandledger.h"
#include "claudecontextreport.h"  // ANTS-5174 — ClaudeFillWatch member
#include "claudeintegration.h"  // for ClaudeState (member-typed in ANTS-1146 controller; comments below also reference it)
#include "elidedlabel.h"        // ElidedLabel — status-bar text slots

#include <QMainWindow>
#include <QTabWidget>
#include <QActionGroup>
#include <QLabel>
#include <QTimer>
#include <QProgressBar>
#include <QPushButton>
#include <QPropertyAnimation>
#include <QFileSystemWatcher>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QShortcut>
#include <QHash>
#include <QPointer>

class QDialog;
class QMenu;
struct Theme;
class QNetworkAccessManager;
class TitleBar;
class OpaqueMenuBar;
class OpaqueStatusBar;
class TerminalWidget;
namespace diffcomments { struct Comment; }
namespace terminalref { struct Reference; }
class CommandPalette;
class AiDialog;
class SshDialog;
class SettingsDialog;
class ClaudeAllowlistDialog;
class ClaudeProjectsDialog;
class ClaudeTranscriptDialog;
class ClaudeIntegration;
#include "repobadge.h"      // ANTS-6295 — RepoVisibilityCache member
#include "rootprovider.h"   // ANTS-4932 — complete type for m_rootProvider
#include "tokenusageengine.h"   // ANTS-5311 — PeerUsage in tokenSavingsSummary()
#include "updatedialog.h"       // ANTS-5560 — UpdateDialog::Release member
#include "whatsnew.h"           // ANTS-2171 — QList<WhatsNew::Release> parameter
#include "dialogfocus.h"        // ANTS-7331 — ShownDialogs member
#include "sessionmanager.h"     // ANTS-7934 — SleepingTab's decode future
class ClaudeTabTracker;
class SessionManagerController;
class ClaudeSessionRequests;
class ClaudeBgTaskTracker;
class ClaudeStatusBarController;
class ColoredTabBar;
class ColoredTabWidget;
class ClaudeDrawings;
struct ClaudeIdleTab;
class ClaudeWaitingPage;
class ClaudePanel;
class ClaudeWaitAlerts;
class PermissionNotices;
class TabListPanel;
struct TabListEntry;
class QSplitter;
class QFrame;
class KWinPositionTracker;
class GlobalShortcutsPortal;
class RemoteControl;
namespace ColonySpawn { struct Facts; }
#ifdef ANTS_LUA_PLUGINS
class PluginManager;
#endif

// ANTS-3572 — snapshot of the persisted tokens-saved aggregate + the live
// session, assembled by MainWindow::tokenSavingsSummary() for the token_usage
// MCP verb. Each scalar period is stored + live session; `monthly` is the
// folded buckets only, recent-first. See docs/specs/ANTS-3572-mcp-tokens-saved-status-bar.md.
struct TokenSavingsSummary {
    qint64     month    = 0;
    qint64     ytd      = 0;
    qint64     lifetime = 0;
    QJsonArray monthly;   // [{ "month": "YYYY-MM", "saved": n }, …]
};

class MainWindow : public QMainWindow {
    Q_OBJECT

public:
    explicit MainWindow(bool quakeMode = false, bool e2eMode = false,
                        QWidget *parent = nullptr);
    ~MainWindow() override;
    bool eventFilter(QObject *watched, QEvent *event) override;

protected:
    void closeEvent(QCloseEvent *event) override;
    void showEvent(QShowEvent *event) override;
    void moveEvent(QMoveEvent *event) override;
    bool event(QEvent *event) override;

private slots:
    void onTitleChanged(const QString &title);
    // ANTS-3572 — fold the just-ended MCP session's savings into config.json.
    // Connected to ClaudeIntegration::tokenSessionEnding (synchronous, before
    // the counter resets) and called from closeEvent at app quit.
    void foldTokenSavingsIntoConfig();
    // ANTS-5311 — fold the usage snapshots of ants-mcpd processes that have
    // exited. Runs on every change to the snapshot directory and once at
    // construction; saves config only when a value changed, or when
    // `configChanged` says the caller already changed one (ANTS-7410).
    void foldDeadPeers(bool configChanged = false);
    // ANTS-7887 — apply the config moves a reroot queued. Runs on every change
    // to the request directory and once at construction, after foldDeadPeers.
    void applyConfigMoves();
    void toggleMaximize();

    void newTab();
    void closeTab(int index);
    void closeCurrentTab();

    // ANTS-1102: confirm-on-close helpers. closeTab() does the
    // descendant-process probe and routes through showCloseTabConfirmDialog
    // when a non-shell descendant is found; both confirm and silent
    // paths land in performTabClose for the actual teardown.
    void performTabClose(int index);
    void showCloseTabConfirmDialog(QWidget *tabWidget,
                                   const QString &processName);
    // ANTS-5120 — asks before a window close ends a running program.
    void showCloseWindowConfirmDialog(const QString &processName);
    void onTabChanged(int index);

    // Split pane
    void splitHorizontal();
    void splitVertical();
    void closeFocusedPane();

    // SSH connection
    void onSshConnect(const QString &sshCommand, bool newTab);

private:
    // One setup function per menu, so each menu's action wiring reads on
    // its own. setupMenus() calls them, then installs the stay-open filter.
    void setupMenus();
    void setupFileMenu();
    void setupEditMenu();
    void setupViewMenu();
    // ANTS-6186 — fills View → Themes; also rebuilt by reloadThemes().
    void addThemeActions();
    // Reads the user's themes again and shows them in every window.
    void reloadThemes();
    void showReloadedThemes();
    // ANTS-7878 — adds a theme file to the user's own, once they agree to what
    // the checks found.
    Q_INVOKABLE void importTheme(const QString &file);
    void saveCurrentTheme();
    void setThemePreview(const Theme *theme);
    const Theme &displayTheme() const;
    void setupSplitMenu();
    void setupToolsMenu();
    void setupSettingsMenu();
    void setupHelpMenu();
    void setupDonateMenu();
    // ANTS-6727 — asks every Claude Code session to start its Ants MCP server
    // again, so a rebuilt one is used.
    void reconnectAntsMcp();
    // ANTS-6838 — which model and effort new Claude Code sessions use, in the
    // focused tab's project and in every project.
    void showClaudeModelChoice();
    // ANTS-2171 — opens What's New with these releases.
    void showWhatsNew(const QList<WhatsNew::Release> &releases);
    // ANTS-5558 — opens the welcome dialog, or raises the open one.
    void showWelcome();
    // ANTS-6489 — Unsaved shows a theme without writing it to config.json:
    // an auto-profile rule's theme, which must not replace the user's.
    // Reread repaints the theme on screen after its file changed; it saves
    // nothing, and each terminal keeps its opacity. Preview only repaints
    // this window, with the same opacity and selected theme name.
    enum class ThemeSave : quint8 { Saved, Unsaved, Reread, Preview };
    void applyTheme(const QString &name, ThemeSave save = ThemeSave::Saved);
    void centerWindow();
    // ANTS-6742 — size the window so the current terminal shows cols ×
    // rows; the window's other parts keep their size. Not in quake mode.
    void resizeToCells(int cols, int rows);
    // Applies the config's fixed size when it is on, and only when it
    // changed since the last apply, unless `force`.
    void applyFixedWindowSize(bool force);
    // View > Resize Window...: asks for columns and rows, resizes once.
    void showResizeWindowDialog();
    void moveViaKWin(int targetX, int targetY);
    void changeFontSize(int delta);
    void applyFontSizeToAll(int size);
public:
    // ANTS-5655 — the save closeEvent makes, for a quit that skips it
    // (SIGTERM at shutdown or logout; see main.cpp).
    void saveSessionsForShutdown();

    // Remote-control data accessors — public because RemoteControl is
    // a sibling class (not a friend) and each contract below is a
    // narrow, intentional seam for rc_protocol commands. Every new
    // rc_protocol command adds one accessor here so the lookup /
    // dispatch split stays clean.
    //
    // `currentTerminal()` — the active TerminalWidget (focused pane
    // in split layouts, else the first pane). Used as the default
    // target for commands that don't specify a tab.
    TerminalWidget *currentTerminal() const;
    // The focused pane of the current tab, else the current tab's active
    // terminal. Null only when there is no current tab or it holds no
    // terminal, when currentTerminal() is null too, so it needs no
    // fallback.
    TerminalWidget *focusedTerminal() const;
    // The focused terminal's shell cwd, else the process cwd.
    QString focusedCwdOrCurrentPath() const;

    // ANTS-1284 — exposed to RemoteControl::cmdTokenUsage so the MCP
    // tool can read the per-tool dispatch tracker on
    // m_claudeIntegration. Non-owning pointer; may be null if the
    // Claude integration subsystem was never constructed.
    ClaudeIntegration *claudeIntegration() const { return m_claudeIntegration; }

    // ANTS-3572 — exposed to RemoteControl::cmdTokenUsage for the verb's
    // month_saved / ytd_saved / lifetime_saved / monthly[] fields. Reads
    // m_config + the engine; each period is stored + live session.
    // ANTS-5311 — `peers` is the caller's one read of the ants-mcpd snapshots;
    // their savings add to the live-session term.
    TokenSavingsSummary tokenSavingsSummary(const TokenUsageEngine::PeerUsage &peers) const;

    // `tabListForRemote()` returns one JSON object per tab with
    // `index`, `title`, `cwd`, `active` (used by the `ls` command).
    QJsonArray tabListForRemote() const;

    // `tabsAsJson()` is the richer surface used by the `tab-list` IPC
    // verb (ANTS-1117). Returns one JSON object per tab with the same
    // `index`/`title`/`cwd` plus `shell_pid` (for process scripting),
    // `claude_running` (true iff `ClaudeTabTracker::shellState(pid)
    // .state != ClaudeState::NotRunning`), and `color` (the per-tab
    // colored-tab-bar override colour, or empty when default). The
    // `ls` verb's narrow shape stays unchanged for backward compat.
    QJsonArray tabsAsJson() const;

    // `roadmapPathForRemote()` exposes `m_roadmapPath` (the cached
    // ROADMAP.md path probed by `refreshRoadmapButton`) to the
    // `roadmap-query` IPC verb. Returns empty when no ROADMAP.md was
    // detected for the active tab's CWD. Const-ref return — member
    // outlives the call (ANTS-1122 audit-fold-in 2026-04-30).
    const QString &roadmapPathForRemote() const;

    // `terminalAtTab(i)` returns the "active" terminal inside the
    // tab at index `i` (for split layouts that's the focused pane,
    // else the first). Returns nullptr on out-of-range index or
    // when no terminal is attached. Used by the `send-text` command;
    // subsequent commands (`get-text`, `select-window`, etc.) will
    // share this accessor.
    TerminalWidget *terminalAtTab(int index) const;
    // ANTS-5225 — terminalAtTab, after waking the tab if it is a restored
    // tab still asleep. Every RemoteControl site that resolves an explicit
    // `tab` index uses this, so a command never reaches a tab with no shell.
    TerminalWidget *wakeTerminalAtTab(int index);

    // ANTS-1401 — total open-tab count for the central
    // `resolveCallerCwdRoot` helper (free function defined in
    // remotecontrol.cpp, declared in resolvedroot.h). The helper
    // iterates tabs from outside this class; this is the only new
    // public surface the refactor introduces.
    int tabCount() const;

    // ANTS-1392 — caller-anchored terminal lookup for MCP read verbs.
    // If `callerCwd` is non-empty, walks the tab list looking for a
    // terminal whose canonical `shellCwd()` matches the canonical
    // `callerCwd` and returns it. An empty callerCwd returns
    // `focusedTerminal()`; a callerCwd matching no tab returns nullptr.
    // Used by the get_scrollback / get_last_command / get_git_status /
    // get_environment / get_text MCP tools so a Claude session in tab N
    // gets its own terminal state rather than whichever tab is focused.
    TerminalWidget *terminalForCaller(const QString &callerCwd) const;

    // `selectTabForRemote(i)` switches the active tab to `i`. Returns
    // false if the index is out of range — caller propagates as an
    // error envelope to the rc_protocol client. Focuses the new tab's
    // terminal after switching so subsequent `send-text` calls without
    // an explicit `tab` field hit the expected pane.
    bool selectTabForRemote(int index);

    // `currentTabIndexForRemote()` returns the active tab's 0-based
    // index, or -1 when there are no tabs (theoretical — MainWindow
    // always keeps ≥ 1). Used by rc_protocol commands that take an
    // optional `tab` field and need to resolve "active" to an index.
    int currentTabIndexForRemote() const;

    // `setTabTitleForRemote(i, title)` sets the tab label and pins it
    // — the pin survives both the per-shell `titleChanged` signal
    // (OSC 0/2 from the inferior) and the 2 s `updateTabTitles`
    // refresh. Empty `title` removes the pin and lets the auto-title
    // mechanism take over again. Returns false on out-of-range index.
    bool setTabTitleForRemote(int index, const QString &title);

    // `newTabForRemote` opens a new tab and returns its index. Used
    // by the `new-tab` rc_protocol command.
    //
    //   `cwd`     — empty string → inherit from the focused / current
    //               terminal (same default as the menu-driven newTab()
    //               slot). Non-empty → start the tab's shell in that
    //               directory.
    //   `command` — empty → no-op after shell start. Non-empty → write
    //               the string as a command into the new shell after
    //               a 200 ms settle (same pattern as onSshConnect
    //               uses for shell wiring). Callers are responsible
    //               for line terminators in `command`; the shell
    //               won't execute until a newline lands.
    //   `background` — true leaves the current tab and the keyboard
    //               focus as they are (ANTS-4909).
    int newTabForRemote(const QString &cwd, const QString &command,
                         bool *shellStarted = nullptr, bool background = false);

    // ANTS-4909 — what the `colony_spawn` verb decides on, but for the
    // caller's main checkout: the folder of every shell in every window of
    // this terminal, the shell a new tab runs, and the configured cap.
    ColonySpawn::Facts colonySpawnFactsForRemote() const;

private:

    // Split helpers
    TerminalWidget *createTerminal();
    void connectTerminal(TerminalWidget *terminal);
    // Lights the tab whose scroll scan found a permission prompt and, for the
    // tab in front, shows the "Add to allowlist" status-bar button with every
    // retraction path wired.
    void showScrollScanPermissionButton(TerminalWidget *terminal,
                                        const QString &rawRule);
    void splitCurrentPane(Qt::Orientation orientation);
    // Adds a "Shell" tab holding a new connected terminal, under `tabId`.
    // Starts no shell: session restore starts its shells after layout.
    TerminalWidget *addShellTab(const QString &tabId);
    // The one way to open a tab with a running shell: adds it, makes it
    // current, starts the shell in `cwd` (empty inherits the focused
    // terminal's), tracks it, fires tab_created and saves the tab order.
    // `background` skips making it current and giving it the focus.
    TerminalWidget *openShellTab(const QString &cwd, bool *shellStarted = nullptr,
                                 bool background = false);
    // The folder a pane's shell is in, or is about to be in when the pane is
    // still opening or is a sleeping restored tab.
    QString shellFolderOf(TerminalWidget *pane) const;
    // ANTS-5079 — register a terminal's shell with the per-tab Claude
    // tracker and the background-task tracker, and release it again.
    void trackTerminalShell(TerminalWidget *terminal);
    void releaseTerminalShell(TerminalWidget *terminal);
    // ANTS-7410 — closes one pane of a split tab: releases its shell, fires
    // tab_closed, deletes it and removes the splitters it leaves empty.
    void removePane(TerminalWidget *pane, QWidget *tabPage);
    QSplitter *findParentSplitter(QWidget *w) const;
    void cleanupEmptySplitters(QWidget *tabRoot);
    // Moves the tab-root-keyed session id, title pin and full title from one
    // root to the next when a split or unsplit replaces the tab root widget.
    void moveTabRootKeys(QWidget *from, QWidget *to);

    // Apply settings from config to a terminal
    void applyConfigToTerminal(TerminalWidget *terminal);

    // Session persistence
    // ANTS-5030 — `force` writes every tab regardless of the unchanged-tab
    // skip below. Set on the close path, where a redundant write costs one
    // shutdown and a missed one costs the user's scrollback.
    void saveAllSessions(bool force = false);
    void restoreSessions();
    // ANTS-5225 — loads a sleeping restored tab's history and starts its
    // shell; a no-op for any other tab. Waits for a decode beginTabWake
    // started.
    void wakeRestoredTab(TerminalWidget *t);
    // ANTS-7934 — decodes a sleeping tab's history on a worker, then calls
    // wakeRestoredTab when it lands; a no-op for any other tab.
    void beginTabWake(TerminalWidget *t);
    // ANTS-1159 — cheap tab-order-only save, called on every tab
    // create / close / reorder so the tab list survives a crash
    // even when the periodic timer hasn't ticked yet. Subset of
    // saveAllSessions: writes this window's tab order + active index
    // through saveProcessTabOrder. Honors the same
    // sessionPersistence + 5 s uptime guards.
    void saveTabOrderOnly();
    // ANTS-5032 — every window's tabs go into the one tab_order.txt.
    QStringList sessionTabIds(int *activeIndex = nullptr) const;
    void saveProcessTabOrder(QStringList tabOrder, int activeIndex) const;
    // ANTS-5118 — another visible MainWindow stays open after this closes.
    bool anotherWindowStaysOpen() const;
    // ANTS-5120 — set by the window-close dialog's Close anyway, so the
    // re-close it triggers does not ask again.
    bool m_closeConfirmed = false;

    TitleBar *m_titleBar = nullptr;
    OpaqueMenuBar *m_menuBar = nullptr;
    OpaqueStatusBar *m_statusBar = nullptr;
    ColoredTabWidget *m_tabWidget = nullptr;
    ColoredTabBar *m_coloredTabBar = nullptr;  // = m_tabWidget->coloredTabBar()
    Config m_config;
    CommandLedger m_commandLedger;
    QString m_currentTheme;
    std::unique_ptr<Theme> m_themePreview;
    QPointer<QDialog> m_themeImportDialog;
    QPointer<QPushButton> m_tryThemeButton;

    QMenu *m_themesMenu = nullptr;
    QActionGroup *m_themeGroup = nullptr;
    QActionGroup *m_scrollbackGroup = nullptr;
    QActionGroup *m_opacityGroup = nullptr;

    // ANTS-1182: maintain a flat list of every TerminalWidget under
    // m_tabWidget so the broadcast / iterate-all sites don't each
    // walk the QObject child tree per call. Updated on connectTerminal
    // (append); compacted lazily on each liveTerminals() read via the
    // QPointer auto-null safety net. ANTS-1324: we deliberately do NOT
    // remove eagerly from a destroyed() slot — that slot fires from
    // inside QWidget::~QWidget(), where QPointer<TerminalWidget>::data()
    // would static_cast<TerminalWidget*>(QObject*) on an object whose
    // vptr has already demoted to QWidget, tripping UBSan
    // -fsanitize=vptr (qpointer.h:75 downcast).
    mutable QList<QPointer<TerminalWidget>> m_allTerminals;
    // Compact m_allTerminals by erasing nulled QPointers + return
    // the live set in one pass. Inline in the .cpp; declared here so
    // every iterate-all site can call it without a public API surface
    // expansion.
    QList<TerminalWidget *> liveTerminals() const;

    CommandPalette *m_commandPalette = nullptr;
    // ANTS-1174: parent for proxy QActions created on every
    // rebuildCommandPalette(). Replaced (deleted + recreated) at the
    // start of each rebuild so previous proxies are destroyed
    // together rather than leaking onto the MainWindow's child list
    // and accumulating across plugin reloads / config refreshes.
    QObject *m_paletteProxyHolder = nullptr;
    void collectActions(QMenu *menu, QObject *proxyParent,
                        QList<QAction *> &out);

    // AI assistant
    AiDialog *m_aiDialog = nullptr;

    // SSH manager
    SshDialog *m_sshDialog = nullptr;

    // Settings dialog
    SettingsDialog *m_settingsDialog = nullptr;
    // ANTS-8090 — config.json changed while the dialog was open, so it is
    // rebuilt the next time it is asked for.
    bool m_settingsDialogStale = false;
    void dropSettingsDialog();
    // A setting changed outside the dialog: drop it now, or on close if open.
    void retireSettingsDialog();

    // Broadcast mode. ANTS-5223 — starts off on every launch; never saved.
    bool m_broadcastMode = false;
    QAction *m_broadcastAction = nullptr;
    // Status-bar chip shown while broadcast is on; styled from the theme.
    QLabel *m_broadcastChip = nullptr;
    void refreshBroadcastChip();

    // Status bar widgets. Layout principle (from user feedback 2026-04-18):
    // only the transient notification slot (m_statusMessage) is elastic and
    // elides with "…"; every other widget on the bar is **fixed** — it
    // reports its natural sizeHint with a horizontally-Fixed size policy
    // and must never be squeezed to cater for the notification. That
    // guarantees the git branch name, foreground-process name, Claude
    // status, and both transient buttons always display in full. Past
    // elide-to-"…" regressions on the branch label were all traced back
    // to ElidedLabel under QBoxLayout pressure; using plain QLabel with
    // Fixed horizontal policy makes the widget unsqueezable.
    QLabel *m_statusGitBranch = nullptr;
    QFrame *m_statusGitSep = nullptr;     // vertical divider after branch chip
    ElidedLabel *m_statusMessage = nullptr;
    QLabel *m_statusProcess = nullptr;
    QTimer *m_statusTimer = nullptr;
    QTimer *m_statusMessageTimer = nullptr;
    void updateStatusBar();
    void updateTabTitles();
    // ANTS-5645 — the one place a tab label is cut to fit the tab bar.
    // Records the whole title for the side tab list first.
    void setTabLabel(int index, const QString &full);
    // ANTS-5645 — the side tab list panel: shown, hidden, refreshed.
    void applyTabListPanelConfig();
    // ANTS-7218 — the Claude panel, shown or hidden as the config says.
    void applyClaudePanelConfig();
    void makeClaudePanel();
    QList<ClaudeIdleTab> idleClaudeTabs() const;   // ANTS-7220
    void makeClaudeWaitAlerts();   // ANTS-5181
    void makePermissionNotices();   // ANTS-8109
    // Tells the user when a chat has just filled up (ANTS-5174), or goes round
    // in circles (ANTS-5164).
    void warnAboutChats();
    void goToTerminal(QObject *terminal);
    void answerClaude(ClaudeWaitingPage *page, QObject *terminal, const QString &answer);   // ANTS-7222
    // Every side panel that shows, at its side and width; and those widths
    // back to the config after a drag.
    void arrangeSidePanels();
    void saveSidePanelWidths();
    // ANTS-5659 — show the tab bar only for two or more tabs, and not
    // while the side tab list is set to hide it.
    void updateTabBarVisibility();
    void scheduleTabListRefresh();
    void refreshTabList();
    TabListEntry tabListEntry(int index) const;
    void noteProgramStatus();   // ANTS-8107 — one changed, or another pane speaks for its tab
    // ANTS-5646 — the command palette in tab mode: type, Enter, switch.
    void showTabSwitcher();
    // Git branch cache — avoid synchronous .git/HEAD tree walk on every poll
    QString m_gitCacheCwd;
    QString m_gitCacheBranch;
    qint64 m_gitCacheMs = 0;
    // Route status messages to m_statusMessage instead of statusBar()->showMessage(),
    // which would hide the git branch and cwd labels while displayed.
    // Timeout semantics:
    //   timeoutMs  < 0 (default): use config.notificationTimeoutMs()
    //                             (user-configurable, default 5000 ms).
    //   timeoutMs == 0          : pin the message — never auto-clear.
    //                             Used for the Claude permission prompt
    //                             which must stay visible until the user
    //                             approves/declines.
    //   timeoutMs  > 0          : clear after that many milliseconds.
    void showStatusMessage(const QString &msg, int timeoutMs = -1);
    // ANTS-6849 — plugin text can arrive during a start-up permission
    // prompt, before setupStatusWidgets creates m_statusMessage. It is
    // held (the latest only) and shown once the label exists.
    void showPluginStatus(const QString &msg, int timeoutMs);
    QString m_pendingPluginStatus;
    int m_pendingPluginStatusMs = 0;
    // ANTS-4273 — shared by the OSC 9/777 handler and ants.notify(). Tray
    // icon first, else notify-send. The trigger "notify" action (D-Bus) and
    // the command-failed notice in terminalwidget.cpp (notify-send) do not
    // use it. Returns false when neither the tray nor notify-send took it,
    // so a caller that has a fallback (the plugin API promises the status
    // bar) can use one.
    bool showDesktopNotification(const QString &title, const QString &body);
    void clearStatusMessage();

    // Quake mode
    bool m_quakeMode = false;
    bool m_quakeVisible = false;
    QPropertyAnimation *m_quakeAnim = nullptr;
    // 0.6.39: Freedesktop Portal GlobalShortcuts client (owned). Nullptr
    // when no hotkey is set or the portal service isn't registered (no
    // xdg-desktop-portal). A rejected bind (e.g. GNOME Shell, which
    // hasn't implemented the GlobalShortcuts portal) keeps the object and
    // reports sessionFailed. Either way the in-app QShortcut from 0.6.38
    // stays as the activation path.
    GlobalShortcutsPortal *m_gsPortal = nullptr;
    // Wall-clock ms of the last Quake toggle, from either path. Used to
    // debounce the portal-vs-QShortcut double-fire when Ants is focused
    // and both paths route the same key press.
    qint64 m_lastQuakeToggleMs = 0;
    void setupQuakeMode();
    void wireQuakeHotkey();
    void toggleQuakeVisibility();

    // Undo close tab
    struct ClosedTabInfo {
        QString cwd;
        QString title;
    };
    QList<ClosedTabInfo> m_closedTabs; // max 10

    // Tab color groups — storage lives in m_coloredTabBar (QTabBar::tabData
    // per tab); MainWindow only exposes the context-menu entry point.
    // `fromPanel`: opened from the tab list panel, so Rename edits there;
    // the tab bar may be hidden.
    void showTabColorMenu(int tabIndex, bool fromPanel = false);

    // Persist per-tab colour choices across restarts. Storage lives in the
    // `tab_groups` config key as a JSON object mapping the tab's UUID
    // (m_tabSessionIds value) to an "#rrggbbaa" hex string. Keyed by UUID
    // rather than index so drag-reorder doesn't invalidate entries, and
    // rather than tab title so rename doesn't silently orphan them.
    // Persistence is unconditional (not gated on session_persistence) —
    // user requested colours survive even with session restore disabled.
    void persistTabColor(QWidget *tabRoot, const QColor &color);
    // ANTS-5238 — View > Give Each Tab a Different Colour.
    void colorTabsDistinctly();
    void applyPersistedTabColor(QWidget *tabRoot);
    // Persist the full current tab color list (by index) to
    // config.tab_color_sequence. Called after any tab-color mutation
    // and on app close. Independent of session persistence — the
    // ordered list survives restart regardless. Only the copy of Ants that
    // owns the saved tabs writes it (ANTS-8089).
    void saveTabColorSequence();
    // ANTS-7333 — the list saveTabColorSequence stores, and one tab's entry in
    // a tab_groups object (an invalid colour removes it).
    QJsonArray tabColorSequenceShown() const;
    void putTabColor(QJsonObject &groups, QWidget *tabRoot, const QColor &color) const;
    // Apply the ordered color list from config.tab_color_sequence to
    // tabs by index. Called after the initial tab set is created
    // (either via restoreSessions or the single default newTab), as a
    // fallback for when UUID-keyed persistTabColor couldn't match
    // (session persistence off → UUIDs regenerated on restart).
    void applyTabColorSequence();

    // Handle trigger signals from terminals
    void onTriggerFired(const QString &pattern, const QString &actionType, const QString &actionValue);

    // ANTS-4272 — fire the `tab_created` / `tab_closed` plugin event, payload
    // "index=N&split=0|1". A no-op in a build without Lua plugins.
    void firePluginTabEvent(bool created, int tabIndex, bool split);

    // 0.6.9 — palette entries registered by plugins via ants.palette.register({...}).
    // Maintained as a parallel list to the menu-derived QActions; whenever this
    // changes (plugin load/reload/unload, new register call) we rebuild the
    // CommandPalette's full action list. Hotkey strings, when non-empty, get
    // QShortcut wrappers that route through PluginManager::firePaletteAction.
#ifdef ANTS_LUA_PLUGINS
    struct PluginPaletteEntry {
        QString plugin;     // owning plugin name
        QString title;      // visible label
        QString action;     // payload echoed back to plugin
        QString hotkey;     // empty if no shortcut
        QAction *qaction = nullptr;     // owned by `this`
        QShortcut *shortcut = nullptr;  // owned by `this`, optional
        // Schedule qaction and shortcut for deletion.
        void release() const;
    };
    QList<PluginPaletteEntry> m_pluginPaletteEntries;
    void rebuildCommandPalette();
    void onPluginPaletteRegistered(const QString &pluginName, const QString &title,
                                    const QString &action, const QString &hotkey);
    void clearPluginPaletteEntriesFor(const QString &pluginName);
#endif

    // Claude Code integration
    ClaudeIntegration *m_claudeIntegration = nullptr;
    // Per-tab state tracker for the tab-bar activity glyph. Separate
    // from m_claudeIntegration (which tracks one active tab at a time
    // for the bottom status bar) — this maintains state for every tab
    // with a Claude child simultaneously. See
    // tests/features/claude_tab_status_indicator/spec.md.
    ClaudeTabTracker *m_claudeTabTracker = nullptr;
    SessionManagerController *m_sessionManager = nullptr;
    QAction *m_sessionManagerAction = nullptr;
    void makeSessionManager();
    ClaudeAllowlistDialog *m_claudeDialog = nullptr;
    ClaudeProjectsDialog *m_claudeProjects = nullptr;
    ClaudeTranscriptDialog *m_claudeTranscript = nullptr;
    // ANTS-1146 — Claude status-bar widgets + per-session render
    // state + the permission-button-group factory live on the
    // controller; MainWindow holds it but doesn't reach inside.
    // Legacy refresh paths use accessors (reviewButton(),
    // bgTasksButton()); manual state pokes use setters
    // (setPromptActive, setPlanMode, setAuditing, setError,
    // resetForTabSwitch). Theme changes route through applyTheme.
    ClaudeStatusBarController *m_claudeStatusBarController = nullptr;
    // ANTS-1013 indie-review-2026-04-27: in-flight de-dup for the
    // 2 s `git status --porcelain=v1 -b` probe. The status timer used
    // to spawn a fresh QProcess every tick even while the previous
    // probe was still alive — visible cost on slow filesystems or
    // pathologically large repos (the user's repo took ~600ms on a
    // cold cache once). Guard skips the spawn while a probe is in
    // flight; cleared by both the finished and errorOccurred handlers.
    bool m_reviewProbeInFlight = false;
    // ANTS-5080 — the cwd the in-flight probe is for. A probe's result is
    // shown only while the active tab still has that cwd.
    QString m_reviewProbeCwd;
    // ANTS-1147 — cache-and-compare guard for the branch-chip
    // restyle. The 2 s status timer used to call setStyleSheet
    // every tick even when neither theme nor primary-branch flag
    // changed; now the tick computes the new QSS via
    // themedstylesheet::buildChipStylesheet and only calls
    // setStyleSheet when the resulting string differs from the
    // cached value. The QSS string itself encodes the
    // (theme × primary × margin) triple so a single string compare
    // is sufficient. m_lastBranchChipValid handles the first-tick
    // case where the cached string is empty.
    bool m_lastBranchChipValid = false;
    QString m_lastBranchChipQss;
    // 0.7.39 — status-bar Roadmap viewer button. Visible iff
    // RemoteControl::roadmapFileFor finds a roadmap for the active
    // tab's cwd.
    // Click → RoadmapDialog (live-watching, filterable, current-work
    // highlight from CHANGELOG [Unreleased] + recent commits).
    QPushButton *m_roadmapBtn = nullptr;
    QString m_roadmapPath;  // last canonical path the button was wired against
    QPushButton *m_fileMapBtn = nullptr;
    // 0.7.45 — Repo visibility badge. Small Public/Private indicator
    // for the active tab's GitHub repo. Hidden when the cwd isn't a
    // GitHub repo or `gh` is unavailable.
    QLabel *m_repoVisibilityLabel = nullptr;
    // ANTS-6295 — its open pull requests and issues, each a link to the list
    // on GitHub. Hidden with the badge above, and when nothing is open.
    QLabel *m_repoOpenWorkLabel = nullptr;
    QLabel *m_repoChecksLabel = nullptr;   // ANTS-7221
    struct RepoVisibilityCache {
        RepoBadge::Stats stats;  // empty visibility = the query failed
        QString branch;          // the one its checks are of
        qint64 fetchedAt = 0;  // ms since epoch
    };
    QHash<QString /*repoRoot*/, RepoVisibilityCache> m_repoVisibilityCache;
    // ANTS-1137 — in-flight guard mirroring m_reviewProbeInFlight.
    // Drops redundant `gh` probes when a fast tab-switch
    // would otherwise race two QProcesses against the same repoRoot.
    QHash<QString /*repoRoot*/, bool> m_repoVisibilityProbeInFlight;
    bool m_ghAvailable = false;        // probed once at startup
    bool m_ghAvailableProbed = false;  // probe-once flag
    // 0.7.62 (ANTS-1124) — Update-available notifier moved from a
    // status-bar QLabel to a top-level menu-bar QAction. Sits to
    // the right of &Help by call order; surfaced when the
    // version-check probe finds a newer release. URL is stored on
    // the action via setData; the triggered slot replays it
    // through handleUpdateClicked().
    QAction *m_updateAvailableAction = nullptr;
    QString m_latestRemoteVersion;  // last seen tag_name from GitHub
    QNetworkAccessManager *m_updateNam = nullptr;
    // ANTS-5560 — the release the last check found (notes + asset URLs, for
    // UpdateDialog), the version swapped in and awaiting a restart, and the
    // open update dialog.
    UpdateDialog::Release m_latestRelease;
    QString m_updateInstalledVersion;
    QPointer<UpdateDialog> m_updateDialog;
    // Single entry point that refreshes every per-tab status-bar widget
    // (branch chip, notification, process label, Claude state, Review
    // Changes button, Add-to-allowlist button) against the currently
    // active tab's terminal. Its only caller is onTabChanged. Replaces
    // the scatter of direct
    // updateStatusBar / refreshReviewButton / applyClaudeStatusLabel
    // calls that accumulated in onTabChanged and let per-tab state
    // bleed from tab A to tab B. (ANTS-1146 — applyClaudeStatusLabel
    // is now `m_claudeStatusBarController->setPlanMode/setAuditing/...`
    // routing through the controller's private `apply()`.)
    void refreshStatusBarForActiveTab();
    void openClaudeAllowlistDialog(const QString &prefillRule = QString());
    void openClaudeProjectsDialog();
    // ANTS-1057 — the New Project window, starting in `parentDir` when given.
    // The project it makes opens in a new tab.
    void openNewProjectDialog(const QString &parentDir = QString());
    void startWorktreeSession();
    void finishWorktreeSession(const QString &folder, bool afterClose);
    // ANTS-5728 — the `claude` command Ants types for a session started in
    // `dir`, with --chrome when that project opts in (claude_chrome in its
    // .ants/project.json, read at each launch). `args` follows, unquoted.
    static QString claudeLaunch(const QString &dir, const QString &args = {});
    // ANTS-7409 — creates the Claude Code services (ClaudeIntegration,
    // ClaudeTabTracker, the Claude status-bar controller, the peer-usage
    // watcher, the MCP providers via setupClaudeMcpProviders). Must run
    // before the first newTab().
    void setupClaudeServices();
    // The status bar's right-hand items. Runs after setupClaudeServices().
    void setupStatusBarChrome();
    // ANTS-6184 — the status bar's left-hand widgets and the 2 s timer that
    // refreshes the whole bar. Needs setupClaudeServices() and
    // setupStatusBarChrome() run first.
    void setupStatusWidgets();
    // ANTS-7409 — moves focus that lands on chrome back to the terminal.
    void redirectChromeFocus(QWidget *now);
    // ANTS-7409 — true for cursor motion inside the open menu-bar item.
    bool swallowIntraMenuMotion(QObject *watched, QEvent *event) const;
    // ANTS-6184 — load the Lua plugins and wire their signals; a no-op in a
    // build without ANTS_LUA_PLUGINS. Needs the command palette to exist.
    void setupPlugins();
    // ANTS-1146 — MCP-provider plumbing for ClaudeIntegration
    // (scrollback / cwd / lastCommand / git-status / environment
    // providers + startHookServer). Called by setupClaudeServices().
    void setupClaudeMcpProviders();
    // ANTS-6185 / ANTS-7070 — the tab-reading MCP providers, registered there.
    // ANTS-7332 — replies through `reply`, maybe after a worker job.
    void mcpGetScrollback(const QJsonObject &args,
                          const std::function<void(QString)> &reply);
    QString mcpGetCwd(const QJsonObject &args);
    QString mcpGetLastCommand(const QJsonObject &args);
    QString mcpGetEnvironment(const QJsonObject &args);
    QString mcpGetText(const QJsonObject &args);
    void showDiffViewer();
    void openTurnUndo(const TerminalWidget *pane, const QString &folder);  // ANTS-5171
    // ANTS-7882 — opens the commit or roadmap item the user picked in
    // `terminal`, or says in the status bar that there is none.
    void openReference(TerminalWidget *terminal, const terminalref::Reference &reference);
    void openCommit(const QString &cwd, const QString &hash);
    void openRoadmapItem(const QString &cwd, const QString &id);
    // ANTS-7883 — adds "Start Fresh Claude Session With Selection" to a tab's
    // context menu when Claude Code runs in it and text is selected.
    void offerFreshClaudeStart(TerminalWidget *terminal, QMenu *menu);
    // ANTS-5180 — adds "Give Output to Claude" for one command of `from`: the
    // output goes into a file, and a line naming it into the chat, unsent.
    void offerOutputToClaude(TerminalWidget *from, quint64 blockId, QMenu *menu);
    void giveOutputToClaude(TerminalWidget *from, quint64 blockId, TerminalWidget *to);
    // ANTS-8110 — puts the comments made in Review Changes into the chat of
    // `to`, unsent. Returns why it could not, or nothing.
    QString giveComments(TerminalWidget *to, const QList<diffcomments::Comment> &comments);
    enum class ChatState { None, Asking, Ready };
    ChatState chatStateOf(TerminalWidget *pane) const;
    // Re-check git diff state and enable/disable the Review Changes
    // button accordingly. Async (QProcess) so it never blocks the UI
    // thread. Called on fileChanged events, tab switches, and after
    // the diff viewer finds no changes (to avoid clicking a button
    // that then shows "no changes" again).
    void refreshReviewButton();
    void showBgTasksDialog();
    // ANTS-1158 — open the task-list dialog against the focused tab's
    // ClaudeTaskListTracker. Non-modal, mirrors showBgTasksDialog.
    void showTaskListDialog();
    // ANTS-7215 — opens the list of permission checks in `terminal`'s chat.
    void showClaudePermissions(TerminalWidget *terminal);
    // Ask RemoteControl::roadmapFileFor for the active tab's roadmap
    // and show/hide the Roadmap button. Called by the 2 s status timer,
    // refreshStatusBarForActiveTab, showRoadmapDialog and at start-up.
    void refreshRoadmapButton();
    // Open the Roadmap dialog against m_roadmapPath. Non-modal so the
    // user can keep typing in the terminal while reading.
    void showRoadmapDialog();
    // ANTS-7900 — shows the File Map button when the active tab is in a git
    // repository, and opens the map of that repository.
    void refreshFileMapButton();
    void showFileMap();
    // ANTS-1108 — the Workflow window for the focused tab's project. Its two
    // buttons call these with that project's folder.
    using OpenFor = std::function<void(const QString &root)>;
    void showWorkflow(const OpenFor &openAudit, const OpenFor &openReview);
    // 0.7.45 — Probe the active tab's cwd for a `.git` ancestor,
    // parse `[remote "origin"]` from `.git/config` to extract
    // owner/repo, and show a "Public" / "Private" badge resolved via
    // `gh`. Result cached by repoRoot for 2 minutes;
    // failures (no .git, non-GitHub origin, gh missing, gh
    // unauthenticated, network) all hide the label.
    // The same query counts the open pull requests and issues (ANTS-6295)
    // and reads how the branch's latest checks went (ANTS-7221).
    void refreshRepoVisibility();
    void showRepoBadges(const RepoBadge::Stats &stats, const QString &slug);
    void hideRepoBadges();
    // 0.7.45 — Hit GitHub's `releases/latest` endpoint via QNAM,
    // compare `tag_name` against ANTS_VERSION, and surface a
    // menu-bar action when newer. No-op silently on
    // network failure or rate-limit. `userInitiated` (added 0.7.47)
    // enables status-bar feedback for the "no update available" /
    // "network error" cases — startup probes stay silent so the
    // launch path doesn't surface negative results that the user
    // didn't ask for.
    void checkForUpdates(bool userInitiated = false);
    // ANTS-5560 — Click handler for the update indicator. A self-updatable
    // AppImage opens UpdateDialog (a read-only one opens it to say why it
    // cannot update); any other install opens `url`, the release page. After
    // an update is swapped in, it offers the restart again.
    void handleUpdateClicked(const QString &url);
    // ANTS-5560 § 2.4 step 6 — Restart now: close every window through the
    // normal path, and relaunch the new AppImage once the quit is committed.
    void restartForUpdate();

    // Plugin manager
#ifdef ANTS_LUA_PLUGINS
    PluginManager *m_pluginManager = nullptr;
    QList<QShortcut *> m_pluginShortcuts; // shortcuts registered via manifest "keybindings"
#endif

    // Tab UUIDs for session persistence, keyed on the tab's ROOT widget:
    // the terminal of a single-pane tab, the top QSplitter of a split one.
    // splitCurrentPane and cleanupEmptySplitters move the entry when the
    // root changes, so m_tabSessionIds.value(tabRoot) is the whole lookup.
    QHash<QWidget *, QString> m_tabSessionIds;

    // ANTS-5030 — what was last written to each tab's session blob. The
    // 30 s timer re-serialised every tab's whole scrollback, compressed,
    // hashed and fsynced it on the GUI thread whether or not anything had
    // changed; an idle tab now compares equal here and is skipped. Every
    // field the blob carries is in the key, so equality means the bytes
    // would be identical. Pruned to the live tab set on each save.
    struct SessionSaveKey {
        quint64 revision = 0;
        quint64 scrollbackPushed = 0;
        int rows = -1;
        int cols = -1;
        int cursorRow = -1;
        int cursorCol = -1;
        QString title;
        QString cwd;
        QString pinnedTitle;
        bool screenUsed = false;
        bool operator==(const SessionSaveKey &o) const {
            return revision == o.revision
                   && scrollbackPushed == o.scrollbackPushed
                   && rows == o.rows && cols == o.cols
                   && cursorRow == o.cursorRow && cursorCol == o.cursorCol
                   && title == o.title && cwd == o.cwd
                   && pinnedTitle == o.pinnedTitle
                   && screenUsed == o.screenUsed;
        }
    };
    QHash<QString, SessionSaveKey> m_sessionSaveKeys;
    // ANTS-7323 — a timer save put off a tab while the save worker was busy,
    // and a retry is queued.
    bool m_sessionSaveRetryQueued = false;

    // Per-tab manual title pins (set by rc_protocol `set-title`).
    // When a tab's QWidget* is in this map, the per-shell
    // `titleChanged` handler and the 2 s `updateTabTitles` refresh
    // both leave that tab's label alone — the pinned value sticks
    // until rc_protocol clears it (empty `title` → remove from map).
    // Cleaned up alongside `m_tabSessionIds` at tab destruction.
    QHash<QWidget *, QString> m_tabTitlePins;

    // ANTS-5225 — restored tabs whose history is not loaded and whose shell
    // has not started. An entry leaves at wake or at tab close. `decode` is
    // valid once beginTabWake has started reading the history (ANTS-7934).
    struct SleepingTab {
        QString tabId;
        QString cwd;
        QFuture<SessionManager::Decoded> decode;
    };
    QHash<TerminalWidget *, SleepingTab> m_sleepingTabs;

    // ANTS-4909 — a background tab newTabForRemote just opened, and its folder,
    // until its command is typed: the shell starts in the terminal's own folder and only
    // then moves. A key may outlive its widget by that moment; look it up only
    // for a pane that exists.
    QHash<const TerminalWidget *, QString> m_untypedTabs;

    // ANTS-5645 — each tab's whole title, as setTabLabel last wrote it.
    // A tab with no entry shows its tab text. Freed at tab close.
    QHash<QWidget *, QString> m_tabFullTitles;
    TabListPanel *m_tabListPanel = nullptr;
    QSplitter *m_tabSplitter = nullptr;
    QTimer *m_tabListRefreshTimer = nullptr;
    QAction *m_tabListPanelAction = nullptr;
    ClaudePanel *m_claudePanel = nullptr;
    ClaudeDrawings *m_claudeDrawings = nullptr;   // ANTS-7219 — made with the panel
    QAction *m_claudePanelAction = nullptr;
    ClaudeWaitAlerts *m_waitAlerts = nullptr;
    PermissionNotices *m_permissionNotices = nullptr;
    ClaudeFillWatch m_fillWatch;
    QTimer m_chatLook;   // between a state change and warnAboutChats()
    int m_claudesWaiting = 0;    // the count the window title starts with
    QString m_windowTitleText;   // onTitleChanged's last argument
    QAction *m_tabListHidesBarAction = nullptr;
    QAction *m_tabListRightAction = nullptr;  // ANTS-6743
    QActionGroup *m_tabListSortGroup = nullptr;  // ANTS-5656, data() = config key
    // ANTS-5646 — parent of the tab switcher's per-tab actions; deleted
    // after the palette closes, once a chosen action has fired.
    QObject *m_tabSwitcherActions = nullptr;
    // The theme's chrome colours, kept by applyTheme for a panel made later.
    QColor m_chromeBg;
    QColor m_chromeText;

    // First-show flag (per-instance, not static)
    bool m_firstShow = true;
    // ANTS-6742 — the fixed size last applied, as columns × rows; invalid
    // while the fixed size is off.
    QSize m_appliedFixedSize;
    // ANTS-5558 — the open welcome dialog, if any (it deletes on close).
    QPointer<class WelcomeDialog> m_welcomeDialog;
    QPointer<class QDialog> m_whatsNewDialog;
    // KWin D-Bus position tracker (Qt's pos()/moveEvent broken for frameless windows on KWin)
    KWinPositionTracker *m_posTracker = nullptr;

    // Hot-reload: watch config.json for external changes
    QFileSystemWatcher *m_configWatcher = nullptr;
    // ANTS-5311 — the ants-mcpd usage snapshot directory.
    QFileSystemWatcher *m_peerUsageWatcher = nullptr;
    QTimer m_peerFoldThrottle;  // ANTS-7331 — one fold per burst of snapshot renames

    // ANTS-7331 — eventFilter's pseudo-modal walk runs only while a dialog may show.
    dialogfocus::ShownDialogs m_shownDialogs;
    // ANTS-7887 — ConfigMove::requestDir().
    QFileSystemWatcher *m_configMoveWatcher = nullptr;
    // ANTS-5311 — fold claimed dead snapshots into m_config's three values
    // (no save). True when a value changed.
    bool foldClaimedPeersIntoConfig(const TokenUsageEngine::PeerUsage &dead);
    // ANTS-7015 — after the fold's save: release the claims when it wrote,
    // else undo the fold back to `before` and return the claims.
    void settleClaimedPeers(bool saved, const Config &before, const QString &peerDir,
                            const TokenUsageEngine::PeerUsage &dead,
                            const QList<int> &locks);
    void onConfigFileChanged(const QString &path);
    // Re-applies every live setting; the Settings dialog's Apply and
    // onConfigFileChanged both call it (ANTS-6173).
    void reapplyConfig();
    // ANTS-7912 — attach this window to the session socket while
    // claude.reply_pages_enabled is on, else let go of it.
    void syncClaudeSessionListener();
    // A Settings plugin switch's result, when its dialog has been dropped.
    void showPluginSwitchResult(bool on, const QString &text);
    // Re-entrancy guard for onConfigFileChanged. Set true on entry, cleared
    // by a deferred singleShot that fires after Qt's event loop has had a
    // chance to drain any inotify events queued by save() calls inside the
    // reload path. Without this, save()-from-applyTheme triggers a fresh
    // fileChanged after blockSignals(false), and the slot re-enters in a
    // loop. Prior 0.7.31 fix (blockSignals on the watcher) is ineffective
    // because the inotify event is dispatched after onConfigFileChanged
    // returns. See tests/features/config_reload_loop_safety/spec.md.
    bool m_inConfigReload = false;

    // Dark/light mode auto-switching
    void onSystemColorSchemeChanged();
    // The Dark and Light themes while automatic switching is on, else empty.
    QStringList autoThemes() const;
    // autoThemes() at the slot's last call, so reapplyConfig runs the slot
    // when the setting or either theme changes (ANTS-6989, ANTS-7047).
    QStringList m_autoThemesSeen;

    // Auto-profile switching
    void checkAutoProfileRules(TerminalWidget *terminal);
    // The rules generation of m_config the regex caches were last built for.
    quint64 m_autoProfileRulesGenSeen = 0;

    // Command snippets
    void showSnippetsDialog();

    // Uptime — skip session save if app ran < 5s (test/crash scenario)
    QElapsedTimer m_uptimeTimer;

    // Main-thread stall detector — a heartbeat QTimer that measures
    // the gap between consecutive firings. When the event loop is
    // blocked (expensive handler, synchronous I/O, Lua plugin
    // hanging, etc.) the actual gap exceeds the scheduled interval
    // by the blockage duration. Gated by ANTS_DEBUG=perf so the
    // hot path is a single bit-test when disabled.
    QTimer *m_stallTimer = nullptr;
    QElapsedTimer m_stallLastFire;
    qint64 m_stallWorstMs = 0;
    quint64 m_stallCount = 0;

    // ANTS-1159 — periodic session-save timer. 30 s cadence ⇒
    // worst-case crash loss is ~30 s of new scrollback / cwd /
    // pinned-title state. Tab list itself is cheaper and saved
    // synchronously on tab create / close / reorder (see
    // saveTabOrderOnly).
    QTimer *m_sessionSaveTimer = nullptr;

    // Remote-control JSON-over-Unix-socket server. Non-owning
    // pointer — MainWindow owns it via QObject parent/child tree.
    RemoteControl *m_remoteControl = nullptr;
    // ANTS-7912 — the session socket, listening while
    // claude.reply_pages_enabled is on (syncClaudeSessionListener).
    ClaudeSessionRequests *m_claudeSessionRequests = nullptr;
    // ANTS-4932 § 2.4 — answers the project-scoped verbs' host reads
    // (focused-tab fallback, tab match). Built before m_remoteControl,
    // which holds it non-owning.
    static std::unique_ptr<ants::RootProvider> makeRootProvider(const MainWindow *w);
    std::unique_ptr<ants::RootProvider> m_rootProvider = makeRootProvider(this);
};
