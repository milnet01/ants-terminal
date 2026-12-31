#include "mainwindow.h"
#include "antsversion.h"
#include "mainwindow_internal.h"

#include "tokenusageengine.h"  // ANTS-3572 — foldMonthlyBucket / sumYear
#include "configmove.h"        // ANTS-7887
#include <QDate>
#include <QJsonObject>
#include "themes.h"             // ANTS-1325: include directly where Themes:: is called

#include "coloredtabbar.h"
#include "opaquemenubar.h"
#include "opaquestatusbar.h"
#include "terminalwidget.h"
#include "titlebar.h"
#include "commandpalette.h"
#include "dialogchrome.h"
#include "settingsdialog.h"
#include "pluginpermissions.h"  // ANTS-7404
#include "sessionlogs.h"
#include "sessionmanager.h"
#include "sessionmemory.h"
#include "remotecontrol.h"
#include "localsockethub.h"
#include "mcptoolregistry.h"   // ANTS-4932 § 2.3
#include "secureio.h"          // ANTS-4456 — ensurePrivateDir (0700)
#include "reviewbuttonstate.h" // ANTS-1874 — Review-button porcelain predicate
#include "gitwrap.h"           // ANTS-4999 — readOnlyEnvironment for git probes
#include "hostexec.h"          // ANTS-5598 — git and gh run on the host inside a Flatpak
#include "verifytrustmodal.h"  // ANTS-1337 Phase 2
#include "verifytrustprompt.h" // ANTS-5464
#include "workerthread.h"
#include "branchchip.h"           // ANTS-1109 helper
#include "gitrepo.h"              // ANTS-6187 — one finder, worktrees too
#include "clipboardguard.h"       // ANTS-1014 clipboard funnel
#include "dialogfocus.h"          // ANTS-1050 helper
#include "kwinpositiontracker.h"
#include "claudeallowlist.h"
#include "claudebgtasks.h"
#include "claudebgtasksdialog.h"
#include "claudepanel.h"
#include "claudepermissionsdialog.h"
#include "claudetasklist.h"
#include "claudetasklistdialog.h"
#include "roadmapdialog.h"
#include "claudeintegration.h"
#include "claudestatuswidgets.h"
#include "claudetabtracker.h"
#include "claudesessionrequest.h"  // ANTS-7912
#include "ptyhandler.h"            // ANTS-7912 — Pty::resolveShell
#include "tablistpanel.h"      // ANTS-5645 — side tab list
#include <QSplitter>
#include "mcpprojection.h"   // ANTS-2085 — mcp::setTerseDefault
#include "mcpspill.h"        // ANTS-2094 — mcp::setOffloadConfig / spillSweep
#include "mcporientation.h"  // ANTS-1901 — reapplyConfig removes the hook
#include "themedstylesheet.h"
#include "claudeprojects.h"
#include "claudetranscriptdialog.h"
#include "aboutdialogs.h"          // ANTS-1181 — About-Ants/About-Qt
#include "newprojectdialog.h"      // ANTS-1057 — File → New Project
#include "welcomedialog.h"         // ANTS-5558 — first-run welcome
#include "selfupdate.h"           // ANTS-5560 — the self-updater
#include "auditdialog.h"
#include "coldeyesdialog.h"   // ANTS-1721 — native cold-eyes review dialog.
#include "testauditdialog.h"  // ANTS-1722 — native test-suite review dialog.
#include "turnstore.h"         // ANTS-5171 — deleteOldStores
#include "turnundodialog.h"
#include "indiereviewdialog.h"  // ANTS-1258 — native independent code review.
#include "shellutils.h"
#include "projectsettings.h"    // ANTS-5728 — claude_chrome at launch
#include "elidedlabel.h"
#include "statusinfowindow.h"   // ANTS-5759 — a pill's tooltip in a window
#include "debuglog.h"
#include "dialogshowtracer.h"
#include "diffviewer.h"           // ANTS-1145 carve-out

using namespace mainwindowdetail;

#ifdef ANTS_LUA_PLUGINS
#include "pluginmanager.h"
#include "luaengine.h"  // ANTS-2093 — project_query provider lambda
#endif

#include <QAbstractButton>
#include <QApplication>
#include <QCoreApplication>
#include <QEvent>
#include <QCloseEvent>
#include <QDateTime>
#include <QDesktopServices>
#include <QUrl>
#include <QShowEvent>
#include <QSignalBlocker>
#include <QMoveEvent>
#include <QMouseEvent>
#include <QHoverEvent>
#include <QMenuBar>
#include <QMessageBox>
#include <QFrame>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPointer>
#include <QScrollBar>
#include <QStatusBar>
#include <QToolButton>
#include <QScreen>
#include <QStandardPaths>
#include <QDir>
#include <QProcess>
#include <QFile>
#include <QNetworkAccessManager>
#include <QNetworkRequest>
#include <QNetworkReply>
#include <QJsonDocument>
#include <QTemporaryFile>
#include <QVBoxLayout>
#include <QTabBar>
#include <QSplitter>
#include <QUuid>
#include <QTimer>
#include <QThread>  // ANTS-2103 — run audit_run on a worker thread (off-main-loop)
#include <QJsonArray>
#include <QJsonValue>
#include <QFileDialog>
#include <QTextStream>
#include <QTextEdit>
#include <QClipboard>
#include <QHBoxLayout>
#include <QPropertyAnimation>
#include <QEasingCurve>
#include <QCursor>
#include <QGuiApplication>
#include <QStyleHints>
#include <QInputDialog>
#include <QColorDialog>  // ANTS-1374 — custom per-tab colour picker
#include <QTableWidget>
#include <QHeaderView>
#include <QFormLayout>
#include <QDialog>
#include <QDialogButtonBox>
#include <QSpinBox>  // ANTS-6742 — Resize Window
#include <QRegularExpression>
#include <QPainter>
#include <QPen>
#include <QPolygonF>
#include <QScopeGuard>
#include <QSystemTrayIcon>
#include <QWindow>

// ANTS-1323: configure-time build-date / build-time macros for the
// window-title build-badge.
#include "build_info.h"

#ifdef ANTS_WAYLAND_LAYER_SHELL
#include <LayerShellQt/Window>
#endif

namespace mainwindowdetail {
// ANTS-5560 — set by Restart now, cleared if a window refuses to close; read
// once the quit is committed. Process-wide because Restart now closes every
// window.
bool g_relaunchOnQuit = false;
}  // namespace mainwindowdetail

namespace mainwindowdetail {
namespace {
// Names of shells that don't warrant a confirm-on-close prompt.
// If a tab's only descendants are these, the close is silent.
const QSet<QString> &safeShellNames() {
    static const QSet<QString> kSet = {
        QStringLiteral("bash"), QStringLiteral("zsh"),
        QStringLiteral("fish"), QStringLiteral("sh"),
        QStringLiteral("ksh"),  QStringLiteral("dash"),
        QStringLiteral("ash"),  QStringLiteral("tcsh"),
        QStringLiteral("csh"),  QStringLiteral("mksh"),
        QStringLiteral("yash"),
    };
    return kSet;
}
}  // namespace

// Return the comm of the first non-shell descendant of `shellPid`,
// or empty if every descendant is a safe shell (or there are no
// descendants). Walks the /proc/<pid>/task/<pid>/children tree
// transitively, capped at kMaxVisitedPids to avoid pathological
// cases. Linux-only (mirrors the existing claudeintegration probe).
QString firstNonShellDescendant(pid_t shellPid) {
    if (shellPid <= 0) return {};
    constexpr int kMaxVisitedPids = 256;
    QSet<pid_t> visited;
    QList<pid_t> queue;
    queue.append(shellPid);
    while (!queue.isEmpty() && visited.size() < kMaxVisitedPids) {
        const pid_t pid = queue.takeFirst();
        if (visited.contains(pid)) continue;
        visited.insert(pid);
        QFile childFile(QString("/proc/%1/task/%1/children").arg(pid));
        if (!childFile.open(QIODevice::ReadOnly)) continue;
        const QString children = QString::fromUtf8(childFile.readAll()).trimmed();
        childFile.close();
        for (const QString &cstr : children.split(' ', Qt::SkipEmptyParts)) {
            bool ok = false;
            const pid_t cpid = cstr.toInt(&ok);
            if (!ok || cpid <= 0) continue;
            QFile commFile(QString("/proc/%1/comm").arg(cpid));
            if (!commFile.open(QIODevice::ReadOnly)) continue;
            const QString comm = QString::fromUtf8(commFile.readAll()).trimmed();
            commFile.close();
            if (comm.isEmpty()) continue;
            if (!safeShellNames().contains(comm)) {
                return comm;
            }
            queue.append(cpid);
        }
    }
    return {};
}

// Sweep stale `/tmp/kwin_{pos,move,center}_ants_*.js` files. These are
// written by kwinpositiontracker and the mainwindow move/center helpers
// as `QTemporaryFile(autoRemove=false)` + chained-dbus removal on
// script-unload. A crash, SIGKILL, or dbus-send hang between write and
// unload orphans the file. No functional harm — KWin has already loaded
// its copy — but the files accumulate in /tmp. Sweep anything older
// than one hour on startup; that comfortably clears genuine orphans
// without racing an in-flight script that another instance just wrote.
// Runs once per process; a second MainWindow (File → New Window) does
// not re-sweep.
namespace {
void sweepKwinScriptOrphansOnce() {
    static bool swept = false;
    if (swept) return;
    swept = true;
    QDir tmp(QDir::tempPath());
    const QStringList patterns = {
        QStringLiteral("kwin_pos_ants_*.js"),
        QStringLiteral("kwin_move_ants_*.js"),
        QStringLiteral("kwin_center_ants_*.js"),
    };
    const QDateTime cutoff = QDateTime::currentDateTime().addSecs(-3600);
    const QFileInfoList stale = tmp.entryInfoList(
        patterns, QDir::Files | QDir::NoSymLinks);
    for (const QFileInfo &fi : stale) {
        if (fi.lastModified() < cutoff) {
            QFile::remove(fi.absoluteFilePath());
        }
    }
}
}  // namespace


// ANTS-1357: the literal lives at ClaudeIntegration::kMcpRcUnavailable
// — shared so the idempotent-read cache can reject the same bytes
// at insert time (INV-5(b)). Re-aliased here for local readability.
const char *const kRcUnavailable = ClaudeIntegration::kMcpRcUnavailable;

}  // namespace mainwindowdetail

MainWindow::MainWindow(bool quakeMode, bool e2eMode, QWidget *parent)
    : QMainWindow(parent) {
    // Start-up order. Each step relies on the ones before it:
    //  1. Window chrome: title bar, menu bar, tabs, the status bar, menus and
    //     the command palette. OpaqueStatusBar goes in before anything calls
    //     statusBar(), which would create a plain one.
    //  2. setupPlugins(): plugin palette entries go into step 1's palette.
    //  3. Theme, then setupClaudeServices() and setupStatusBarChrome():
    //     ClaudeIntegration, the status bar's right-hand widgets, and, when they are on, the MCP and hook
    //     socket paths exported into this process's environment.
    //  4. newTab() and restoreSessions(): the first shell inherits step 3's
    //     environment, and newTab() hands its PID to ClaudeIntegration.
    //  5. setupStatusWidgets(): the status bar's left-hand widgets and the
    //     2 s timer, which also drives step 3's controller.
    //  6. Stall detector, focus redirect, quake mode, config watching,
    //     session cleanup.
    //  7. RemoteControl last: it must be created after step 3's
    //     ClaudeIntegration (ANTS-5090, below).
    sweepKwinScriptOrphansOnce();

    // Disable QMainWindow's built-in QWidgetAnimator. It exists to
    // animate dock-widget resizes and rearrangements — we have no
    // dock widgets, and the animator drives a 60 Hz
    // QPropertyAnimation(target=QWidget, prop=geometry) cycle
    // continuously on an idle window (1129 DeferredDelete entries
    // for that animation in an 8 s debug log), which cascades a
    // LayoutRequest → UpdateRequest → full-widget-tree paint every
    // frame and surfaces as visible dropdown flicker when any menu
    // is open. Root cause of the flicker the user reported 2026-04-20
    // and we chased through eight failed fixes before instrumenting
    // the event loop.
    setAnimated(false);
    m_uptimeTimer.start();
    setWindowTitle("Ants Terminal");
    setWindowFlag(Qt::FramelessWindowHint);

    // Restore window size
    resize(m_config.windowWidth(), m_config.windowHeight());

    // Position tracker — bypasses Qt's broken pos()/moveEvent for frameless windows
    m_posTracker = new KWinPositionTracker(this);

    // Always enable translucent background — on X11, the window visual (RGB vs
    // ARGB) is determined at creation time and cannot be changed after show().
    // Without this, per-pixel alpha (background transparency, window opacity)
    // has no effect when toggled at runtime.
    //
    // Diagnostic escape hatch: ANTS_OPAQUE_WINDOW=1 skips the
    // WA_TranslucentBackground call. Used to isolate whether residual
    // popup / menubar / dropdown flicker on KWin + Wayland is a
    // translucent-parent interaction or something else. Trade-off:
    // per-pixel terminal-area transparency (the `opacity` config key)
    // has no effect with this env var set, since the toplevel window
    // is now opaque at the compositor level.
    const bool forceOpaque = qEnvironmentVariableIntValue("ANTS_OPAQUE_WINDOW") != 0;
    if (!forceOpaque) {
        setAttribute(Qt::WA_TranslucentBackground, true);
    }
    // WA_TranslucentBackground disables auto-fill for the entire widget tree.
    // WA_StyledBackground ensures the QMainWindow's stylesheet background-color
    // still paints, keeping the UI chrome opaque.
    setAttribute(Qt::WA_StyledBackground, true);

    // Custom title bar
    m_titleBar = new TitleBar(this);
    // ANTS-1323: route the initial title through onTitleChanged so
    // the version + build-date + build-time badge appears at startup,
    // not just after the first shell-title broadcast.
    onTitleChanged(QString());
    connect(m_titleBar, &TitleBar::minimizeRequested, this, &QWidget::showMinimized);
    connect(m_titleBar, &TitleBar::maximizeRequested, this, &MainWindow::toggleMaximize);
    connect(m_titleBar, &TitleBar::closeRequested, this, &QWidget::close);
    connect(m_titleBar->centerButton(), &QToolButton::clicked, this, &MainWindow::centerWindow);
    connect(m_titleBar, &TitleBar::windowMoved, this, [this](const QPoint &pos) {
        m_posTracker->updatePos(pos);
        m_titleBar->setKnownWindowPos(pos);
        // Save immediately — don't wait for closeEvent
        m_config.setWindowGeometry(pos.x(), pos.y(), width(), height());
    });

    // Standalone menu bar — uses OpaqueMenuBar (a QMenuBar subclass
    // whose paintEvent unconditionally fillRects the widget rect with
    // the theme's secondary bg color before delegating to QMenuBar's
    // own paint). Why a subclass and not a stack of attributes:
    //
    // The parent window has Qt::WA_TranslucentBackground (per-pixel
    // alpha for the terminal-area opacity feature). Under translucent
    // parents, none of these "make this widget paint opaquely"
    // attributes is reliable on every WM/style stack:
    //   * autoFillBackground is suppressed when WA_OpaquePaintEvent is
    //     set on the same widget.
    //   * QSS `QMenuBar { background-color: … }` is supposed to draw
    //     via QStyleSheetStyle::drawControl(CE_MenuBarEmptyArea), but
    //     on KWin + Breeze + Qt 6 this draw is skipped when
    //     WA_OpaquePaintEvent is set (the QSS engine assumes the
    //     widget owns those pixels).
    //   * QPalette::Window only feeds autoFillBackground, so it
    //     inherits the same suppression.
    //
    // Result before this fix (user report 2026-04-25): the menubar
    // strip rendered the desktop wallpaper through, with every QSS /
    // palette / autoFill safeguard already in place. The paintEvent
    // override in OpaqueMenuBar is the only path that actually keeps
    // the WA_OpaquePaintEvent contract honest under WA_TranslucentBackground.
    //
    // We still set WA_StyledBackground (so QSS sub-rules like
    // ::item:hover are polished on this widget) and WA_OpaquePaintEvent
    // (a hint to Qt's region tracking that suppresses the open-
    // dropdown compositor-damage flicker on KWin —
    // menubar_hover_stylesheet INV-3b). autoFillBackground is left in
    // place for paranoia: if a future Qt version ever stops respecting
    // WA_OpaquePaintEvent's auto-fill suppression, we'll get a second
    // opaque layer for free; if it keeps respecting it (today's
    // behavior), the call is a no-op.
    //
    // setNativeMenuBar(false) is explicit here so DE integrations that
    // try to export the menubar to a global-menu channel (Unity, KDE
    // appmenu dbusmenu) get told "no" — the menubar must render in
    // our frameless window or the File/Edit/View entries disappear.
    m_menuBar = new OpaqueMenuBar(this);
    m_menuBar->setNativeMenuBar(false);
    m_menuBar->setAutoFillBackground(true);
    m_menuBar->setAttribute(Qt::WA_StyledBackground, true);
    m_menuBar->setAttribute(Qt::WA_OpaquePaintEvent, true);

    // Tab widget with custom ColoredTabBar so per-tab colour groups
    // render independently of the QTabBar::tab { color: … } stylesheet
    // rule (which would otherwise pre-empt any setTabTextColor call
    // and silently suppress the user's chosen colour).
    m_tabWidget = new ColoredTabWidget(this);
    m_coloredTabBar = m_tabWidget->coloredTabBar();
    m_tabWidget->setTabsClosable(true);
    m_tabWidget->setMovable(true);
    connect(m_tabWidget, &QTabWidget::tabCloseRequested, this, &MainWindow::closeTab);
    connect(m_tabWidget, &QTabWidget::currentChanged, this, &MainWindow::onTabChanged);

    // Tab bar context menu for tab groups (color labels)
    m_coloredTabBar->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(m_coloredTabBar, &QWidget::customContextMenuRequested, this, [this](const QPoint &pos) {
        int tabIdx = m_coloredTabBar->tabAt(pos);
        if (tabIdx >= 0) showTabColorMenu(tabIdx);
    });

    // Layout: title bar -> menu bar -> tabs. The tabs sit in a splitter so
    // the ANTS-5645 tab list panel can open on their left.
    QWidget *central = new QWidget(this);
    QVBoxLayout *vbox = new QVBoxLayout(central);
    vbox->setContentsMargins(0, 0, 0, 0);
    vbox->setSpacing(0);
    vbox->addWidget(m_titleBar);
    vbox->addWidget(m_menuBar);
    m_tabSplitter = new QSplitter(Qt::Horizontal, central);
    m_tabSplitter->setChildrenCollapsible(false);
    m_tabSplitter->addWidget(m_tabWidget);
    // A drag fires splitterMoved per pixel; save once it settles.
    auto *widthSave = new QTimer(this);
    widthSave->setSingleShot(true);
    widthSave->setInterval(500);
    connect(widthSave, &QTimer::timeout, this, &MainWindow::saveSidePanelWidths);
    connect(m_tabSplitter, &QSplitter::splitterMoved, widthSave,
            [widthSave](int, int) { widthSave->start(); });
    vbox->addWidget(m_tabSplitter, 1);
    setCentralWidget(central);
    connect(m_tabWidget, &QTabWidget::currentChanged, this,
            [this](int) { scheduleTabListRefresh(); });
    connect(m_coloredTabBar, &ColoredTabBar::tabColorChanged, this,
            [this](int) { scheduleTabListRefresh(); });
    connect(m_tabWidget, &ColoredTabWidget::tabsChanged, this,
            [this] { scheduleTabListRefresh(); });

    // Tab-bar opaque background: same translucent-parent failure mode
    // as the menubar (see opaquemenubar.h). The fillRect override in
    // ColoredTabBar::paintEvent does the actual painting; setting
    // WA_OpaquePaintEvent + WA_StyledBackground here keeps the QSS
    // sub-rules (::tab, ::tab:selected, ::close-button) polished and
    // hints to Qt's region tracking that the widget owns its pixels,
    // which suppresses dropdown compositor-damage flicker on KWin
    // (mirrors the menubar setup at the m_menuBar construction site).
    // applyTheme() supplies the actual fill colour via setBackgroundFill.
    if (m_coloredTabBar) {
        m_coloredTabBar->setAutoFillBackground(true);
        m_coloredTabBar->setAttribute(Qt::WA_StyledBackground, true);
        m_coloredTabBar->setAttribute(Qt::WA_OpaquePaintEvent, true);
    }

    // Install OpaqueStatusBar before the first statusBar() call. Qt's
    // QMainWindow::statusBar() lazy-creates a plain QStatusBar on first
    // access — once that happens, setStatusBar() replaces it but we'd
    // already have a window of frames during construction painting the
    // wrong (translucent) bar. Installing first guarantees every paint
    // goes through the opaque subclass. Same WA_OpaquePaintEvent /
    // WA_StyledBackground / autoFillBackground belt-and-suspenders as
    // the menubar — the fillRect in OpaqueStatusBar::paintEvent is what
    // actually keeps the bar opaque under WA_TranslucentBackground.
    m_statusBar = new OpaqueStatusBar(this);
    m_statusBar->setAutoFillBackground(true);
    m_statusBar->setAttribute(Qt::WA_StyledBackground, true);
    m_statusBar->setAttribute(Qt::WA_OpaquePaintEvent, true);
    setStatusBar(m_statusBar);

    setupMenus();

    // Install the app-wide event filter once — it's cheap when the
    // DebugLog bit-test at the top of eventFilter() is false. Menu-
    // scoped install for the intra-action mouse-move suppression
    // happens later.
    qApp->installEventFilter(this);
    m_shownDialogs = dialogfocus::ShownDialogs();   // ANTS-7331 — dialogs shown before the install

    // Dropdown-flicker kill-switch: when any QMenu owned by the
    // menubar is about to show, install a global event filter on
    // QApplication; remove it on hide. The filter swallows MouseMove
    // events whose global position lands over the menubar action
    // that OWNS the currently-open popup (intra-action motion).
    // Cross-item motion (File → Edit switch) is passed through so
    // QMenuBar can still switch menus.
    //
    // Why app-level: when a QMenu opens via popup() it grabs the
    // mouse globally. Every subsequent MouseMove event is delivered
    // to the QMenu first (not to QMenuBar), so a filter installed
    // on m_menuBar alone never sees them. A filter on qApp runs
    // before QMenu::event() and can drop the event before QMenu's
    // internal hover tracking schedules a repaint — which is the
    // actual source of the flicker the user sees over the dropdown
    // (2026-04-20 report; survived stylesheet, menubar-attribute,
    // and per-menu-attribute fixes).
    // The previous iteration here set WA_NoSystemBackground,
    // WA_OpaquePaintEvent, and autoFillBackground on each dropdown
    // QMenu, plus an event-filter install / menubar setUpdatesEnabled
    // dance on aboutToShow/aboutToHide. That was chasing a symptom:
    // each attribute changed the menubar's background appearance
    // (theme drift the user flagged) without actually fixing the
    // dropdown flicker. Root cause was upstream — QOpenGLWidget's
    // default NoPartialUpdate mode forcing full-window repaints on
    // every terminal paint. Fixed in terminalwidget.cpp by switching
    // to QOpenGLWidget::PartialUpdate. With that fix, the per-menu
    // attribute hacks aren't needed and would only interfere with
    // theme propagation, so they're gone.

    // Command palette (Ctrl+Shift+P)
    m_commandPalette = new CommandPalette(central);
    m_commandPalette->hide();
    connect(m_commandPalette, &CommandPalette::closed, this, [this]() {
        if (auto *t = focusedTerminal()) t->setFocus();
        // ANTS-5646 — leaving tab mode: restore the command list. Deferred,
        // because the palette fires the chosen tab action after closed().
        if (m_tabSwitcherActions) {
            QTimer::singleShot(0, this, [this] {
                rebuildCommandPalette();
                // Not replaced here, so qt.md's replace-at-once carve-out
                // does not apply: let the event loop delete it.
                if (m_tabSwitcherActions) m_tabSwitcherActions->deleteLater();
                m_tabSwitcherActions = nullptr;
            });
        }
    });
    rebuildCommandPalette();

    setupPlugins();

    // ANTS-1842 — register Config for DialogChrome D3 size persistence
    // (mirrors the setActiveTheme broadcast). Must precede any dialog
    // construction so resizable dialogs can restore their saved size.
    DialogChrome::setConfig(&m_config);

    // Apply saved theme
    applyTheme(m_config.theme());

    // Claude Code integration — must be set up BEFORE newTab(), otherwise
    // the null-guarded m_claudeIntegration->setShellPid() call in newTab()
    // is a no-op for the first tab and polling never starts (so the
    // Claude status widget never appears in the status bar).
    setupClaudeServices();
    setupStatusBarChrome();

    // Create first tab (restoreSessions may replace it if there are saved sessions)
    newTab();

    // Restore saved sessions from previous run
    restoreSessions();

    // ANTS-1159 — periodic session save so a SIGSEGV / OOM-kill /
    // power loss can't discard everything since the last graceful
    // close. saveAllSessions() already short-circuits on
    // !sessionPersistence and on the 5 s uptime floor, so the
    // timer is a single Qt connect with no extra guards. Tab list
    // itself is also saved synchronously on tab create / close /
    // reorder (see saveTabOrderOnly) — this timer covers per-tab
    // scrollback / cwd / pinned-title.
    m_sessionSaveTimer = new QTimer(this);
    m_sessionSaveTimer->setInterval(30000);
    connect(m_sessionSaveTimer, &QTimer::timeout,
            this, [this] { saveAllSessions(); });
    m_sessionSaveTimer->start();

    // ANTS-1159 — tab-order saved on every tab move. (Create /
    // close are hooked from inside newTab + performTabClose
    // since those paths run setup/teardown that should complete
    // before the save fires.)
    connect(m_coloredTabBar, &QTabBar::tabMoved,
            this, [this](int, int) { saveTabOrderOnly(); scheduleTabListRefresh(); });

    // ANTS-5645 — the tab list panel, if the config shows it. After the
    // session restore above, so its first refresh sees every tab.
    applyTabListPanelConfig();
    applyClaudePanelConfig();

    // Apply ordered tab-color sequence from the previous run. Must run
    // AFTER all tabs are in place. For session-persistence ON, the
    // UUID-keyed path inside restoreSessions already colored matching
    // tabs; this call leaves those alone (see applyTabColorSequence's
    // "already colored" guard) and only paints the uncolored slots.
    // For session-persistence OFF, this is the ONLY path that colors
    // tabs on startup — UUIDs won't match so tab_groups looked empty.
    applyTabColorSequence();

    setupStatusWidgets();

    // Main-thread stall detector (ROADMAP § 0.8.0 "Terminal throughput
    // slowdowns" — user report 2026-04-20: "slow down experienced at
    // various times; when tab has been clear or has had lots of text").
    // A 200 ms heartbeat on the event loop. Each firing compares the
    // wall-clock gap since the previous firing to the scheduled
    // interval. Drift above `kStallThresholdMs` means the loop was
    // blocked by some handler (paint, timer, signal slot, Lua
    // callback, synchronous I/O) for that long — exactly the
    // signature of the "intermittent slowdown" the user feels.
    //
    // Gated by the `perf` debug category so the timer is only armed
    // when ANTS_DEBUG=perf (or "all") is set, and even then the log
    // is only written on threshold breach — zero output under normal
    // operation, concrete stall sites on reproduction.
    if (DebugLog::enabled(DebugLog::Perf)) {
        m_stallTimer = new QTimer(this);
        m_stallTimer->setInterval(200);
        m_stallLastFire.start();
        connect(m_stallTimer, &QTimer::timeout, this, [this]() {
            constexpr qint64 kInterval = 200;
            constexpr qint64 kStallThresholdMs = 100;  // report drift > 100 ms
            const qint64 gap = m_stallLastFire.restart();
            const qint64 drift = gap - kInterval;
            if (drift > kStallThresholdMs) {
                ++m_stallCount;
                if (drift > m_stallWorstMs) m_stallWorstMs = drift;
                ANTS_LOG(DebugLog::Perf,
                    "STALL: main-thread blocked for %lldms "
                    "(gap=%lldms, interval=%lldms, count=%llu, worst=%lldms)",
                    static_cast<long long>(drift),
                    static_cast<long long>(gap),
                    static_cast<long long>(kInterval),
                    static_cast<unsigned long long>(m_stallCount),
                    static_cast<long long>(m_stallWorstMs));
            }
        });
        m_stallTimer->start();
        ANTS_LOG(DebugLog::Perf,
            "stall detector armed: interval=200ms threshold=100ms");
    }

    // 0.6.26 — focus that lands on chrome goes back to the terminal; see
    // redirectChromeFocus.
    connect(qApp, &QApplication::focusChanged, this,
            [this](QWidget *, QWidget *now) {
        redirectChromeFocus(now);
        if (qobject_cast<TerminalWidget *>(now)) noteProgramStatus();
    });

    // Quake mode (from config or constructor flag)
    if (quakeMode || m_config.quakeMode()) {
        setupQuakeMode();
        wireQuakeHotkey();
    }

    // Hot-reload: watch config.json for external changes
    m_configWatcher = new QFileSystemWatcher(this);
    m_configWatcher->addPath(QStandardPaths::writableLocation(QStandardPaths::ConfigLocation)
                             + "/ants-terminal/config.json");
    connect(m_configWatcher, &QFileSystemWatcher::fileChanged, this, &MainWindow::onConfigFileChanged);

    // Dark/light mode auto-switching (Qt 6.5+ signal). Older Qt builds
    // (Ubuntu 22.04 / 24.04 LTS ship 6.2 / 6.4) lack the colorScheme()
    // accessor and colorSchemeChanged signal — feature self-disables there;
    // setting still appears in the UI but has no effect. No fallback wiring
    // (e.g. parsing GTK theme files) — too platform-specific to be worth it
    // when Qt 6.5+ is broadly available on Tumbleweed/Fedora/Arch and
    // becoming standard.
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
    // ANTS-6636 — wired whatever the setting, so turning it on later takes
    // effect; the slot checks it. Its first call applies the initial scheme.
    connect(QGuiApplication::styleHints(), &QStyleHints::colorSchemeChanged,
            this, [this]() { onSystemColorSchemeChanged(); });
    onSystemColorSchemeChanged();
#endif

    // Cleanup old sessions and session logs at startup, then once every 24 h
    // for long-running instances (desktop-wide Quake tile, tmux-like usage).
    const auto cleanUp = [this] {
        if (SessionManager::ownsSavedTabs()) SessionManager::cleanupOldSessions(30);
        // On a worker: one log can hold 1 GB, and deleting many takes a while.
        if (const int days = m_config.sessionLogKeepDays(); days > 0)
            startWaitedForAtQuit(QThread::create(
                [days, logs = SessionLogs::folder()] { SessionLogs::removeOlderThan(days, logs); }));
        // ANTS-5171 — the copies kept for a project nobody has used for a week.
        startWaitedForAtQuit(QThread::create(
            [] { turnsnapshot::deleteOldStores(QDateTime::currentMSecsSinceEpoch()); }));
    };
    cleanUp();
    auto *sessionCleanupTimer = new QTimer(this);
    sessionCleanupTimer->setInterval(24 * 60 * 60 * 1000);
    connect(sessionCleanupTimer, &QTimer::timeout, this, cleanUp);
    sessionCleanupTimer->start();

    // Remote-control server (first slice of the 0.8.0 Kitty-style
    // rc_protocol item). Listens on
    // `$ANTS_REMOTE_SOCKET` / `$XDG_RUNTIME_DIR/ants-terminal.sock`
    // and answers the commands RemoteControl::dispatch handles
    // (src/remotecontrol_terminal.cpp). Failure to bind (another Ants instance
    // already owns the socket) is non-fatal: the log notes it and
    // the main window boots normally.
    //
    // ANTS-5090 — keep this AFTER the status-bar chrome setup above, which
    // creates m_claudeIntegration. ~ClaudeIntegration must join the dispatch
    // worker before RemoteControl is destroyed, so an off-thread verb running
    // a cmd*() at teardown still finds it alive. ~MainWindow deletes the two
    // in that order (ANTS-6636); Qt's creation-order deletion of children is
    // the backstop. Locked by mcp_verb_offthread_guard INV-7.
    m_remoteControl = new RemoteControl(this, this, m_rootProvider.get());
    // ANTS-5144 — the listener is shared by every window and prefers a
    // visible one when it picks who serves a request.
    m_remoteControl->setWindowVisibleProbe([this] { return isVisible(); });
    // ANTS-7912 — a Resume in new session click opens its tab here; the
    // socket listens only while the Settings switch is on.
    m_claudeSessionRequests = new ClaudeSessionRequests(
        {[this](const QString &cwd, const QString &line, bool *started, pid_t *shellPid) {
             const int idx = newTabForRemote(cwd, line, started);
             auto *t = activeTerminalInTab(m_tabWidget->widget(idx));
             *shellPid = t ? t->shellPid() : pid_t(0);
             return idx;
         },
         [this] { return isVisible(); },
         [this] { return Pty::resolveShell(m_config.shellCommand()); }},
        this);
    // Claude seen in a tab deletes the message file its shell has read.
    connect(m_claudeTabTracker, &ClaudeTabTracker::shellStateChanged, this,
            [this](pid_t pid) {
                if (m_claudeTabTracker->shellState(pid).state != ClaudeState::NotRunning)
                    ClaudeSessionRequests::noteClaudeRunning(pid);
            });
    syncClaudeSessionListener();
    // ANTS-3661 § 2.4 / ANTS-3688 — inject the verb vocabulary doc_symbols
    // excludes from its candidate harvest. Here rather than in the MCP
    // provider-setup function, because that runs from setupClaudeServices
    // far earlier in this constructor, when m_remoteControl is still null: the
    // `if (m_remoteControl)` guard there failed silently and the provider was
    // never installed, so excludedNames held only the refusal codes and every
    // MCP verb name became an unresolved_symbol finding. The tool registrations
    // in that function survive the same ordering because rcDelegate derefs
    // m_remoteControl lazily at call time; this setter does not, which is why
    // it alone had to move. Read lazily on each call, so a verb registered
    // after this line is still covered.
    m_remoteControl->setMcpVerbVocabularyProvider([this] {
        return m_claudeIntegration ? m_claudeIntegration->registeredToolNames()
                                   : QStringList();
    });
    // ANTS-5506 — doc_facts' argument map, installed beside the vocabulary
    // provider for the same ordering reason. It returns the copy tools/list
    // publishes, never m_toolParamKeys (cmdDocLint runs on a worker).
    m_remoteControl->setMcpVerbArgsProvider([this] {
        return m_claudeIntegration ? m_claudeIntegration->verbArgsSnapshot()
                                   : QHash<QString, QSet<QString>>();
    });
    // ANTS-2049 — propagate the `--e2e` launch flag; this is the sole enabler
    // of the inject verbs (false on every normal launch and on secondary
    // File→New Window instances, which default e2eMode=false).
    m_remoteControl->setE2eMode(e2eMode);
    // ANTS-1337 Phase 2 — install the verify-changes trust client.
    // Chrome-layer VerifyTrust::ModalClient shows a QMessageBox when
    // verify_changes hits a .ants/verify.json whose SHA isn't
    // trusted; user can grant trust via "Trust this SHA" /
    // "Trust this repo". RemoteControl takes ownership.
    m_remoteControl->setVerifyTrustClient(
        std::make_unique<VerifyTrust::ModalClient>(this));
    // ANTS-5464 — ants-mcpd has no window, so it asks here; the same client
    // decides, from this process's own read of the config. Runs on the Bulk
    // worker, beside verify_changes, which uses the same client.
    if (m_claudeIntegration) {
        m_claudeIntegration->setVerifyTrustPromptHandler(
            [this](const QJsonObject &params) {
                return VerifyTrust::answerPromptRequest(
                    params, m_remoteControl ? m_remoteControl->verifyTrustClient()
                                            : nullptr);
            });
    }
    // ANTS-2132 § 2.7 — the socket's routes with an off-thread MCP twin run on
    // the MCP dispatch worker, so a --remote search no longer freezes the
    // window and RemoteControl's roadmap store stays on one thread (ANTS-5073,
    // ANTS-5051). Installed before start(), so no request is served inline
    // first.
    if (m_claudeIntegration) {
        m_remoteControl->setDispatchWorkerPoster(
            [ci = m_claudeIntegration](std::function<void()> job) {
                return ci->postWorkerJob(std::move(job));
            });
        // ANTS-5208 — that worker fills RemoteControl's parse caches, so it
        // frees them once it has nothing queued.
        m_claudeIntegration->setSharedLaneIdleHook(
            [rc = m_remoteControl] { rc->releaseIdleCaches(); });
    }
    // Gated by config: any process under the user's UID can otherwise
    // drive the terminal via the rc socket (including send-text
    // keystroke injection). Opt-in per 0.7.12 /indie-review finding.
    //
    // The gate snapshots once per process. A second MainWindow (File →
    // New Window) that reads the config after the user toggles the key
    // would otherwise try to bind the same socket and fail — the stale
    // first-window listener (or its absence) is what actually governs
    // accessibility. Cache the first-seen value so the "requires
    // restart" comment is honest for multi-window sessions too.
    // ANTS-2049 — `--e2e` forces the socket open past the default-false config
    // gate so a throwaway test instance is reachable without touching config.
    static const bool remoteControlGate = m_config.remoteControlEnabled();
    if (remoteControlGate || e2eMode) {
        m_remoteControl->start();
    }
}

MainWindow::~MainWindow() {
    // ANTS-7331 — eventFilter reads members (m_shownDialogs, m_menuBar); the
    // app-wide install would otherwise outlive them during teardown.
    qApp->removeEventFilter(this);
    // ~QWidget deactivates a window that has the focus, so focusChanged would
    // call back into a MainWindow whose own part is already gone.
    qApp->disconnect(this);

#ifdef ANTS_LUA_PLUGINS
    // ANTS-6535 — unload plugins while m_config still lives. As a child it
    // died after the members, and a plugin's unload settings.set wrote into
    // the destroyed Config through the grant-store and settings lambdas.
    delete m_pluginManager;
    m_pluginManager = nullptr;
#endif

    // ANTS-5036 — m_config dies with this window; dialogs opened from
    // another window must not persist their size through it.
    DialogChrome::releaseConfig(&m_config);

    // ANTS-1320 (review-button probe path): any in-flight QProcess
    // child (the `git status` review-changes probe, started by
    // refreshReviewButton) emits finished/errorOccurred from
    // its destructor when Qt's deleteChildren forcibly terminates the
    // child. Those connected lambdas capture QPointer<MainWindow> and
    // dereference `.data()` — a downcast that is UB once the derived
    // (MainWindow) destructor body has returned (vptr swapped to
    // QWidget). UBSan-confirmed 2026-05-14. Disconnect this MainWindow
    // as receiver and kill the child cleanly here, BEFORE the implicit
    // destruction chain emits the racy signal.
    for (QProcess *p : findChildren<QProcess *>()) {
        p->disconnect(this);
        if (p->state() != QProcess::NotRunning) {
            p->kill();
            p->waitForFinished(500);
        }
    }

    // An open window dies with the children, after this body: its destroyed()
    // handlers must not call into what is left of this object.
    for (QDialog *dialog : findChildren<QDialog *>()) dialog->disconnect(this);

    // ANTS-6636 — m_rootProvider, a member, dies as this body returns, and
    // ~QWidget deletes the children only after that. ~ClaudeIntegration
    // joins the dispatch worker, whose verbs read the provider through
    // RemoteControl, so both go here while it still lives, ClaudeIntegration
    // first (ANTS-5090: RemoteControl outlives the join).
    delete m_claudeIntegration;
    m_claudeIntegration = nullptr;
    delete m_remoteControl;
    m_remoteControl = nullptr;
}

void MainWindow::showWhatsNew(const QList<WhatsNew::Release> &releases) {
    // One at a time: the menu's window lists more than the one after an update.
    delete m_whatsNewDialog;
    m_whatsNewDialog = WhatsNew::createDialog(this, releases);
    QDialog *dlg = m_whatsNewDialog;
    dlg->show();
    dlg->raise();
    dlg->activateWindow();
}

// ANTS-5558 — one welcome dialog at a time: a second request raises it.
void MainWindow::showWelcome() {
    if (m_welcomeDialog) {
        m_welcomeDialog->raise();
        m_welcomeDialog->activateWindow();
        return;
    }
    WelcomeDialog::Options opts = WelcomeDialog::detect();
    // ANTS-5744 — the Claude Code installer runs in a new tab, typed into the
    // user's shell; the trailing newline runs it.
    opts.openInstallTab = [this](const QString &command) {
        newTabForRemote(QString(), command + QStringLiteral("\n"));
    };
    auto *dlg = new WelcomeDialog(QString(), opts, this);
    dlg->setAttribute(Qt::WA_DeleteOnClose);
    m_welcomeDialog = dlg;
    dlg->show();
    dlg->raise();
    dlg->activateWindow();
}

const Theme &MainWindow::displayTheme() const {
    return m_themePreview ? *m_themePreview : Themes::byName(m_currentTheme);
}

void MainWindow::setThemePreview(const Theme *theme) {
    if (!theme && !m_themePreview) return;
    m_themePreview = theme ? std::make_unique<Theme>(*theme) : nullptr;
    applyTheme(m_currentTheme, ThemeSave::Preview);
}

void MainWindow::refreshBroadcastChip() {
    if (!m_broadcastChip) return;
    const Theme &th = displayTheme();
    m_broadcastChip->setStyleSheet(
        themedstylesheet::buildChipStylesheet(th, th.ansi[1], /*leftMarginPx=*/4));
    m_broadcastChip->setVisible(m_broadcastMode);
}

void MainWindow::applyTheme(const QString &name, ThemeSave save) {
    // ANTS-1138 — early-return when the requested theme matches
    // the current one. Pre-fix code always rewrote the entire
    // QSS even on no-op, which made the auto-profile-rules path
    // (updateStatusBar tick → checkAutoProfileRules → applyTheme
    // → setTheme → onConfigFileChanged → applyTheme) re-entrant
    // by accident. Idempotent setTheme + this guard close the
    // loop without depending on m_inConfigReload latency.
    // ANTS-6489 — the theme may be showing unsaved (an auto-profile's), so
    // choosing it from the menu still saves it.
    const bool preview = save == ThemeSave::Preview;
    if (name == m_currentTheme && !m_currentTheme.isEmpty() && !m_themePreview
        && save != ThemeSave::Reread && !preview) {
        if (save == ThemeSave::Saved) m_config.setTheme(name);
        return;
    }

    // ANTS-2097 — never run the app-wide restyle while a popup menu's
    // nested event loop is live. `qApp->setStyleSheet()` walks Qt's
    // global widget set and re-polishes every widget; the View→Themes
    // QMenu is still the active popup when its QAction::triggered fires
    // (this runs synchronously inside the menu's mouse-event handler,
    // see the crash backtrace frames QAction::activate ← sendMouseEvent),
    // and as that menu tears down it reaps a deleteLater'd transient
    // status-bar widget (the ANTS-1893 toast / Undo button, or a Claude
    // permission prompt) mid-walk — invalidating Qt's iterator and
    // leaving a garbage widget pointer the polish loop dereferences
    // (confirmed: SIGSEGV at `testb $1,0x30(%rax)` with rax=0x31, a
    // freed pointer). The ANTS-2024 DeferredDelete reap below is not
    // enough on its own because it's the menu's OWN nested loop, not a
    // pending DeferredDelete, that does the teardown. Deferring to the
    // next event-loop turn lets the menu fully close and the event stack
    // unwind, so the restyle runs against a quiescent widget set.
    // Startup / programmatic callers (no active popup) stay synchronous.
    if (!preview && QApplication::activePopupWidget()) {
        QTimer::singleShot(0, this, [this, deferred = name, save]() { applyTheme(deferred, save); });
        return;
    }

    if (!preview) {
        if (m_themePreview && save != ThemeSave::Reread) {
            m_themePreview.reset();
            setStyleSheet({});
            const QSignalBlocker blocked(m_tryThemeButton);
            m_tryThemeButton->setChecked(false);
        }

        m_currentTheme = name;
        if (save == ThemeSave::Saved) m_config.setTheme(name);
        // ANTS-1242 — dialogs opened from here on theme their own title bar.
        DialogChrome::setActiveTheme(name);

        if (m_themeGroup) {
            for (QAction *a : m_themeGroup->actions()) {
                a->setChecked(a->data().toString() == name);
            }
        }
    }

    // UI chrome (title bar, menus, tabs, status bar) always uses opaque backgrounds.
    // The `opacity` config key only affects the terminal content area — this is
    // handled in TerminalWidget::paintEvent via m_backgroundOpacity, which
    // drives per-pixel terminal-area fillRect alpha, not Qt's whole-window
    // setWindowOpacity.

    // ANTS-1147 — QSS string-building moved into themedstylesheet::
    // helpers; the side-effecting setStyleSheet / setBackgroundFill /
    // re-polish calls stay here.
    //
    // ANTS-1128 (user reports 2026-04-30 of dropdown bg + Review Changes
    // dialog bg not matching the theme): apply the stylesheet at the
    // QApplication level, not the MainWindow level. Qt's stylesheet
    // engine only propagates through a widget's render subtree —
    // top-level QDialogs have their own paint chain and DO NOT inherit
    // the parent QWidget's stylesheet, even though they're QObject
    // children. qApp->setStyleSheet, by contrast, fans out to every
    // widget in the application including not-yet-constructed dialogs.
    // The selectors below (QMainWindow, QDialog, QMenu, etc.) are
    // scoped to specific widget types — they're still sourced from
    // the app-level stylesheet, just built by the helper now. The
    // previous setStyleSheet(this, ...) call was the comment's claim
    // to "Qt already propagates via the object tree", which is the
    // misconception the user's screenshots caught.
    //
    // ANTS-2024 — reap pending DeferredDelete events BEFORE the app-wide
    // restyle. setStyleSheet walks Qt's global widget collection; a
    // status-bar permission-prompt widget (claudestatuswidgets.cpp) that
    // was deleteLater()'d but not yet reaped can be torn down mid-walk
    // (e.g. by the theme QMenu's nested event loop), leaving a dangling
    // pointer in the set Qt iterates → SIGSEGV (d_ptr==NULL deref). Reaping
    // first makes the widget set quiescent so the snapshot Qt takes is
    // clean. NOTE: candidate fix — verify with a GUI repro (open a Claude
    // permission prompt, then change theme) before treating as closed.
    if (preview) {
        setStyleSheet(m_themePreview ? themedstylesheet::buildAppStylesheet(*m_themePreview) : QString());
    } else {
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        qApp->setStyleSheet(themedstylesheet::buildAppStylesheet(Themes::byName(name)));
    }
    const Theme &theme = displayTheme();

    // ANTS-1147 — invalidate the branch-chip cache. updateStatusBar's
    // tick will recompute and re-apply on the next call. Without
    // this, switching themes would leave the chip with the previous
    // theme's colours until the user changed branches (the QSS string
    // would still match the cache key).
    m_lastBranchChipValid = false;

    // Re-polish any already-open top-level dialog so live widgets pick
    // up the new palette without needing to re-instantiate. With qApp
    // as the stylesheet root, this is mostly redundant for new dialogs,
    // but cached singletons (m_settingsDialog, m_auditDialog …) need
    // the kick to refresh their already-styled state.
    for (QWidget *child : findChildren<QDialog *>()) {
        child->style()->unpolish(child);
        child->style()->polish(child);
        child->update();
    }

    m_titleBar->setThemeColors(theme.bgSecondary, theme.textPrimary,
                                theme.accent, theme.border, theme.ansi[1]);

    // Menubar: the OpaqueMenuBar subclass guarantees an opaque fill in
    // its paintEvent (the only thing Qt actually honors under
    // WA_TranslucentBackground + WA_OpaquePaintEvent on KWin / Breeze /
    // Qt 6 — see opaquemenubar.h for why every other path silently
    // dropped the background paint, surfacing as the desktop showing
    // through the menubar strip in the user report 2026-04-25).
    //
    // Palette + widget-local QSS are kept as belt-and-suspenders so
    // child widgets the menubar polishes (QToolButton, dropdown
    // arrows on style stacks that use them) inherit the right colors,
    // and so the QMenuBar::item :hover / :selected / :pressed rules
    // are scoped on the menubar itself rather than relying on the
    // top-level cascade reaching it. The fillRect in OpaqueMenuBar
    // is what actually paints the strip.
    if (m_menuBar) {
        m_menuBar->setBackgroundFill(theme.bgSecondary);
        QPalette p = m_menuBar->palette();
        p.setColor(QPalette::Window, theme.bgSecondary);
        p.setColor(QPalette::Base, theme.bgSecondary);
        p.setColor(QPalette::WindowText, theme.textPrimary);
        m_menuBar->setPalette(p);
        m_menuBar->setStyleSheet(themedstylesheet::buildMenuBarStylesheet(theme));
        m_menuBar->update();
    }

    // Tab bar + status bar: same translucent-parent class of bug as the
    // menubar above. The top-level QSS cascade still publishes the
    // QTabBar / QStatusBar background-color rules (so palette-derived
    // sub-elements that DO honor QSS — tabs, embedded labels — pick up
    // the right colour), but the actual bar-strip fill comes from each
    // widget's paintEvent override. setBackgroundFill is what the
    // override reads; without these calls the strip paints transparent
    // and the desktop wallpaper shows through to the right of the last
    // tab and across the entire status bar. User report 2026-04-25.
    if (m_coloredTabBar) {
        m_coloredTabBar->setBackgroundFill(theme.bgSecondary);
        m_coloredTabBar->setHoverFill(theme.bgPrimary);  // ANTS-4690
        // Tab close (×) glyph: resting muted text, hover textPrimary,
        // hover background ansi-red (will-click cue). Drawn on a real
        // QToolButton per tab — Qt6 QSS can't render the data-URI SVG the
        // close-button rule used to carry (ANTS-2098).
        m_coloredTabBar->setTabTextColors(themedstylesheet::mutedText(theme),
                                          theme.textPrimary,
                                          theme.ansi[1]);
        m_coloredTabBar->update();
    }
    m_chromeBg = theme.bgSecondary;
    m_chromeText = theme.textPrimary;
    if (m_tabListPanel) m_tabListPanel->setThemeColors(m_chromeBg, m_chromeText);
    if (m_claudePanel) m_claudePanel->setThemeColors(m_chromeBg, m_chromeText);
    if (m_tabSplitter)
        m_tabSplitter->setStyleSheet(QStringLiteral("QSplitter::handle { background-color: %1; }")
                                         .arg(theme.bgSecondary.name()));
    if (m_statusBar) {
        m_statusBar->setBackgroundFill(theme.bgSecondary);
        QPalette sp = m_statusBar->palette();
        sp.setColor(QPalette::Window, theme.bgSecondary);
        sp.setColor(QPalette::WindowText, themedstylesheet::mutedText(theme));
        m_statusBar->setPalette(sp);
        m_statusBar->update();
    }

    // Status bar labels — ANTS-1147 routes through themedstylesheet
    // helpers (null-guarded for first call during construction).
    if (m_statusGitBranch)
        m_statusGitBranch->setStyleSheet(themedstylesheet::buildChipStylesheet(
            theme, branchchip::chipColour(theme, m_gitCacheBranch),
            /*leftMarginPx=*/4));
    if (m_statusGitSep)
        m_statusGitSep->setStyleSheet(
            themedstylesheet::buildGitSeparatorStylesheet(theme));
    if (m_statusMessage)
        m_statusMessage->setStyleSheet(
            themedstylesheet::buildStatusMessageStylesheet(theme));
    if (m_statusProcess)
        m_statusProcess->setStyleSheet(
            themedstylesheet::buildStatusProcessStylesheet(theme));
    refreshBroadcastChip();

    // Restyle Claude integration widgets
    if (!preview && m_claudeStatusBarController)
        m_claudeStatusBarController->applyTheme(m_currentTheme);

    // Apply colors + window opacity to ALL terminal widgets
    double opacity = m_config.opacity();
    QList<TerminalWidget *> terminals = liveTerminals();
    for (auto *t : terminals) {
        t->applyThemeColors(theme);
        if (save == ThemeSave::Saved || save == ThemeSave::Unsaved) t->setBackgroundOpacity(opacity);
    }
    if (preview) return;

    // Color palette update notification (CSI ? 2031 h) — tell apps the scheme changed
    // 1=dark, 2=light (heuristic: dark themes have bg luminance < 128)
    int scheme = (theme.bgPrimary.lightnessF() < 0.5) ? 1 : 2;
    for (auto *t : terminals) {
        if (t->grid() && t->grid()->colorSchemeNotify()) {
            // Unsolicited report: CSI ? 997 ; scheme n
            t->grid()->sendResponse("\x1B[?997;" + std::to_string(scheme) + "n");
        }
    }

#ifdef ANTS_LUA_PLUGINS
    // 0.6.9 — fire `theme_changed` event so plugins can swap palette/icon
    // assets, redraw status-bar widgets, etc. Payload is the new theme name.
    if (m_pluginManager) m_pluginManager->fireEvent(PluginEvent::ThemeChanged, name);
#endif

    showStatusMessage(QString("Theme: %1").arg(name), 3000);
}

void MainWindow::moveViaKWin(int targetX, int targetY) {
    runKWinScript(this, kwinMoveScript(QApplication::applicationPid(),
                                       targetX, targetY),
                  QStringLiteral("move"));
}

void MainWindow::centerWindow() {
    if (QScreen *screen = this->screen()) {
        QRect geo = screen->availableGeometry();
        int cx = geo.x() + (geo.width() - width()) / 2;
        int cy = geo.y() + (geo.height() - height()) / 2;
        m_posTracker->setPosition(cx, cy);
        m_titleBar->setKnownWindowPos(QPoint(cx, cy));
        m_config.setWindowGeometry(cx, cy, width(), height());
    }

    // The geometry update above already moved the window via the
    // KWinPositionTracker abstraction; the kwin-script chain below is the
    // KDE-specific frameGeometry refresh.
    runKWinScript(this, kwinCenterScript(QApplication::applicationPid()),
                  QStringLiteral("center"));
}

void MainWindow::resizeToCells(int cols, int rows) {
    TerminalWidget *t = currentTerminal();
    if (m_quakeMode || !t) return;  // quake mode owns its own geometry
    if (isMaximized() || isFullScreen()) showNormal();
    // The tab's terminal area: its one terminal, or all its split panes.
    // The window's other parts (title bar, menus, tabs, side panel,
    // status bar) keep their size; only the terminal area's share changes.
    QWidget *area = m_tabWidget->currentWidget();
    const QSize want = size() + (t->sizeForGrid(cols, rows) - area->size());
    // resize() stops at minimumSize(); work out the grid the area gets.
    const QSize got = want.expandedTo(minimumSize()).boundedTo(maximumSize());
    const QSize grid = t->gridForSize(t->sizeForGrid(cols, rows) + (got - want));
    resize(want);
    if (grid != QSize(cols, rows))
        showStatusMessage(tr("The window can't take that size, so the terminal area is %1 × %2.")
                              .arg(grid.width()).arg(grid.height()),
                          8000);
}

void MainWindow::applyFixedWindowSize(bool force) {
    const QSize want = m_config.windowFixedSize()
                           ? QSize(m_config.windowColumns(), m_config.windowRows())
                           : QSize();
    if (!force && want == m_appliedFixedSize) return;
    m_appliedFixedSize = want;
    if (want.isValid()) resizeToCells(want.width(), want.height());
}

void MainWindow::showResizeWindowDialog() {
    TerminalWidget *t = currentTerminal();
    if (!t) return;
    // ANTS-7300 — start at what the whole terminal area holds, not one pane.
    QWidget *area = m_tabWidget->currentWidget();
    const QSize now = t->gridForSize(area->size());
    QDialog dlg(this);
    dlg.setWindowTitle(tr("Resize Window"));
    // ANTS-5681 — dialogs.md D1–D4.
    auto chrome = DialogChrome::install(&dlg, QString(), /*resizable=*/true,
                                        QStringLiteral("ResizeWindowDialog"));
    auto *form = new QFormLayout(chrome.contentArea);
    auto *cols = new QSpinBox(&dlg);
    cols->setRange(20, 1000);
    cols->setValue(now.width());
    auto *rows = new QSpinBox(&dlg);
    rows->setRange(5, 500);
    rows->setValue(now.height());
    form->addRow(tr("Columns:"), cols);
    form->addRow(tr("Rows:"), rows);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    form->addRow(buttons);
    if (dlg.exec() == QDialog::Accepted) resizeToCells(cols->value(), rows->value());
}

void MainWindow::toggleMaximize() {
    if (isMaximized()) {
        showNormal();
    } else {
        showMaximized();
    }
}

void MainWindow::changeFontSize(int delta) {
    int size = m_config.fontSize() + delta;
    size = qBound(Config::kMinFontSize, size, Config::kMaxFontSize);
    m_config.setFontSize(size);
    applyFontSizeToAll(size);
}

void MainWindow::applyFontSizeToAll(int size) {
    QList<TerminalWidget *> terminals = liveTerminals();
    for (auto *t : terminals) {
        t->setFontSize(size);
    }
    if (m_tabListPanel) m_tabListPanel->setFontPointSize(size);  // ANTS-5645
    if (m_claudePanel) m_claudePanel->setFontPointSize(size);
    showStatusMessage(QString("Font size: %1pt").arg(size), 3000);
}

void MainWindow::onTitleChanged(const QString &title) {
    m_windowTitleText = title;
    // ANTS-1323: append a compact `version \u00b7 build-date build-time`
    // suffix so the running build is visible at a glance, without
    // opening Help \u2192 About. The full SHA + build type stay in the
    // About dialog. Format chosen for readability under the frameless
    // title bar's typical width.
    const QString badge = QStringLiteral("%1 \u00b7 %2 %3")
        .arg(QString::fromLatin1(ANTS_VERSION),
             QString::fromLatin1(ANTS_BUILD_DATE),
             QString::fromLatin1(ANTS_BUILD_TIME));
    QString windowTitle;
    if (title.isEmpty()) {
        windowTitle = QStringLiteral("Ants Terminal \u2014 ") + badge;
    } else {
        windowTitle = title + QStringLiteral(" \u2014 Ants Terminal \u00b7 ")
                            + badge;
    }
    // ANTS-5181 — first, so the taskbar shows it however short its button is.
    if (m_claudesWaiting > 0) windowTitle.prepend(tr("(%1 waiting) ").arg(m_claudesWaiting));
    setWindowTitle(windowTitle);
    m_titleBar->setTitle(windowTitle);
}


void MainWindow::collectActions(QMenu *menu, QObject *proxyParent,
                                QList<QAction *> &out) {
    for (QAction *action : menu->actions()) {
        if (action->menu()) {
            // Recurse into submenus, prefix action names
            QString prefix = menu->title().remove('&') + " > ";
            for (QAction *sub : action->menu()->actions()) {
                if (sub->menu()) {
                    // One more level deep
                    QString prefix2 = prefix + action->menu()->title().remove('&') + " > ";
                    for (QAction *sub2 : sub->menu()->actions()) {
                        if (!sub2->isSeparator() && !sub2->text().isEmpty()) {
                            // Create a proxy action with prefixed name.
                            // Parent to proxyParent (transient holder)
                            // not `this` so previous-rebuild proxies
                            // get destroyed together. ANTS-1174.
                            auto *proxy = new QAction(prefix2 + sub2->text().remove('&'), proxyParent);
                            proxy->setShortcut(sub2->shortcut());
                            connect(proxy, &QAction::triggered, sub2, &QAction::trigger);
                            out.append(proxy);
                        }
                    }
                } else if (!sub->isSeparator() && !sub->text().isEmpty()) {
                    auto *proxy = new QAction(prefix + sub->text().remove('&'), proxyParent);
                    proxy->setShortcut(sub->shortcut());
                    connect(proxy, &QAction::triggered, sub, &QAction::trigger);
                    out.append(proxy);
                }
            }
        } else if (!action->isSeparator() && !action->text().isEmpty()) {
            out.append(action);
        }
    }
}

void MainWindow::showEvent(QShowEvent *event) {
    QMainWindow::showEvent(event);

    // Center window on first show via KWin scripting.
    // Qt's move()/pos() are broken for frameless windows on KWin compositor,
    // so we always center on open. KWin scripting is the only reliable positioning method.
    if (m_firstShow) {
        m_firstShow = false;
        QTimer::singleShot(150, this, [this]() {
            // ANTS-6742 — the terminal is laid out by now, so its size is real.
            applyFixedWindowSize(true);
            centerWindow();
        });
        // ANTS-5558 — once per config, after the window has settled.
        QTimer::singleShot(600, this, [this]() {
            // ANTS-2171 — before the welcome, which marks a first start as past.
            WhatsNew::maybeAutoShow(m_config, QStringLiteral(ANTS_VERSION),
                                    [this](const QList<WhatsNew::Release> &fresh) { showWhatsNew(fresh); });
            welcome::maybeAutoShow(m_config, [this] { showWelcome(); });
        });
    }
}

// 0.6.26 — auto-return focus to the active terminal whenever focus
// lands on "chrome" widgets (status bar buttons, tab bar, menu bar
// leftovers) without an active dialog. User report: "If there is no
// window open, please always ensure focus is set to the terminal
// prompt." Clicking a status bar button (Review Changes, Add to
// allowlist, etc.) previously left keyboard focus parked on the
// button or status bar, so subsequent keystrokes didn't reach the
// terminal until the user clicked it.
//
// Redirection rule: walk the new focus widget's parent chain.
//   - TerminalWidget / QDialog / QMenu / QMenuBar / CommandPalette
//     / text-input widgets → accept focus (user legitimately meant
//     to type into, or is interacting with, that widget).
//   - QStatusBar / QTabBar → mark for redirect.
//   - Everything else (bare QMainWindow, QWidget chrome) → redirect.
// Gated on !activeModalWidget() so a modal dialog's internal focus
// changes aren't hijacked.
void MainWindow::redirectChromeFocus(QWidget *now) {
    if (!now) return;                         // app-wide focus loss (Alt-Tab)
    if (QApplication::activeModalWidget()) return;  // modal dialog owns focus

    // Any visible top-level QDialog blocks the redirect, whether
    // modal or not. Reason: QMessageBox::exec() / QDialog::exec()
    // sets modality inside a brief handshake — activeModalWidget()
    // can return null for a tick during show(). If a focusChanged
    // event fires in that window (e.g. initial default-button focus,
    // or a mid-click focus bounce), the redirect would steal the
    // click from the dialog button. Symptom 2026-04-19: the paste-
    // confirmation dialog's "Paste" button swallowed mouse clicks —
    // only the &Paste keyboard shortcut worked.
    if (dialogfocus::visibleDialogBesides(this)) return;
    if (dialogfocus::menuEngaged()) return;

    // Never hijack focus from a button that is still handling a
    // click. QAbstractButton emits `clicked()` only if it retains
    // focus between mousePress and mouseRelease. When this
    // function queued a singleShot(0) to refocus the terminal on
    // button-press, the singleShot could fire between press and
    // release, ripping focus away and silently canceling the
    // click. Symptom: user clicks "Review Changes" and nothing
    // happens — no toast, no dialog — because showDiffViewer
    // never ran. Detected 2026-04-18. Buttons own their own
    // focus lifecycle; we accept the focus, and the next
    // legitimate focusChanged (when the user clicks elsewhere)
    // will run the redirect path.
    if (qobject_cast<QAbstractButton *>(now)) return;
    // Same reasoning for "mouse is currently down" — even for
    // non-button clicks, deferring until the user releases the
    // mouse avoids racing with any widget's press/release
    // handling.
    if (QApplication::mouseButtons() != Qt::NoButton) return;

    bool shouldRedirect = true;
    for (QWidget *w = now; w; w = w->parentWidget()) {
        if (qobject_cast<TerminalWidget *>(w)) { shouldRedirect = false; break; }
        if (w->inherits("QDialog"))            { shouldRedirect = false; break; }
        if (w->inherits("QMenu") ||
            w->inherits("QMenuBar"))           { shouldRedirect = false; break; }
        if (w->inherits("CommandPalette"))     { shouldRedirect = false; break; }
        if (qobject_cast<QLineEdit *>(w) ||
            qobject_cast<QTextEdit *>(w) ||
            qobject_cast<QPlainTextEdit *>(w)) { shouldRedirect = false; break; }
        if (w->inherits("QStatusBar") ||
            w->inherits("QTabBar"))            { break; }  // keep shouldRedirect = true
    }
    if (!shouldRedirect) return;

    // Defer one tick — the focusChanged signal fires *during* Qt's
    // focus-dispatch; calling setFocus() synchronously triggers an
    // immediate recursive focusChanged that can confuse some styles.
    if (auto *t = focusedTerminal()) {
        QPointer<TerminalWidget> guard(t);
        QTimer::singleShot(0, this, [guard]() {
            if (!guard) return;
            // Both checks again at fire time. A menu may have opened
            // since the queue (the user clicked File right after focus
            // bounced through chrome). And the status-bar button's
            // handler (showDiffViewer, openClaudeAllowlistDialog) may
            // have shown a dialog that did not exist at queue time;
            // refocusing the terminal would steal its input and, on KWin
            // with a frameless parent, raise the main window over it.
            if (dialogfocus::menuEngaged()) return;
            if (dialogfocus::visibleDialogBesides(guard->window())) return;
            guard->setFocus(Qt::OtherFocusReason);
        });
    }
}

void MainWindow::setupPlugins() {
#ifdef ANTS_LUA_PLUGINS
    QString pluginDir = m_config.pluginDir();
    if (pluginDir.isEmpty()) {
        pluginDir = QStandardPaths::writableLocation(QStandardPaths::ConfigLocation)
                    + "/ants-terminal/plugins";
    }
    m_pluginManager = new PluginManager(this);
    m_pluginManager->setPluginDir(pluginDir);

    // Persist + retrieve manifest v2 grants via Config
    m_pluginManager->setGrantStore(
        [this](const QString &name) { return m_config.pluginGrants(name); },
        [this](const QString &name, const QStringList &grants) {
            m_config.setPluginGrants(name, grants);
        });
    m_pluginManager->setAskedStore(
        [this](const QString &name) { return m_config.pluginAskedPermissions(name); },
        [this](const QString &name, const QStringList &perms) {
            m_config.addPluginAskedPermissions(name, perms);
        });

    // Permission prompt: dialog listing requested permissions with Accept/Deny.
    // Users get the browser-extension UX — explicit opt-in for each permission.
    m_pluginManager->setPermissionPrompt(
        [this](const PluginInfo &info, const QStringList &requested) -> QStringList {
            QDialog dlg(this);
            dlg.setWindowTitle(QString("Plugin permissions: %1").arg(info.name));
            // ANTS-5681 — dialogs.md D1–D4.
            auto chrome = DialogChrome::install(
                &dlg, QString(), /*resizable=*/true,
                QStringLiteral("PluginPermissionsDialog"));
            auto *layout = new QVBoxLayout(chrome.contentArea);
            auto *label = new QLabel(QString(
                "The plugin <b>%1</b> (v%2) is requesting the following "
                "permissions. Uncheck any you don't want to grant.")
                .arg(info.name, info.version), &dlg);
            label->setWordWrap(true);
            layout->addWidget(label);
            QList<QCheckBox *> boxes;
            for (const QString &p : requested) {
                auto *cb = new QCheckBox(p, &dlg);
                // ANTS-8075 — a refused one stays unticked.
                cb->setChecked(!info.refusedPermissions.contains(p));
                const QString tip = PluginPermission::describe(p);
                cb->setToolTip(tip.isEmpty() ? p : tip);
                layout->addWidget(cb);
                boxes << cb;
            }
            auto *btns = new QDialogButtonBox(
                QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
            btns->button(QDialogButtonBox::Ok)->setText("Accept");
            btns->button(QDialogButtonBox::Cancel)->setText("Deny all");
            connect(btns, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
            connect(btns, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
            layout->addWidget(btns);
            QStringList out;
            if (dlg.exec() == QDialog::Accepted) {
                for (int i = 0; i < boxes.size(); ++i) {
                    if (boxes[i]->isChecked()) out << requested[i];
                }
            }
            return out;
        });

    // Manifest v2: register plugin keybindings on every pluginsReloaded, the
    // first load's included, so hot-reload picks up newly-added or changed
    // shortcuts without restart.
    auto registerPluginKeybindings = [this]() {
        // Drop any previously-registered plugin shortcuts
        for (auto *sc : std::as_const(m_pluginShortcuts)) sc->deleteLater();
        m_pluginShortcuts.clear();
        for (const auto &info : m_pluginManager->plugins()) {
            if (!info.enabled) continue;
            const QJsonObject &kb = info.keybindings;
            for (auto it = kb.constBegin(); it != kb.constEnd(); ++it) {
                QString actionId = it.key();
                QString seq = it.value().toString();
                if (seq.isEmpty()) continue;
                QKeySequence ks(seq);
                if (ks.isEmpty()) {
                    showPluginStatus(QString("Plugin %1: invalid keybinding '%2' for '%3'")
                                      .arg(info.name, seq, actionId), 6000);
                    continue;
                }
                auto *sc = new QShortcut(ks, this);
                QString pluginName = info.name;
                connect(sc, &QShortcut::activated, this, [this, pluginName, actionId]() {
                    // ANTS-1750 INV-10 — route through the queued dispatchTo()
                    // so the keybinding handler runs on the plugin's worker,
                    // not lua_* on the GUI thread (engineFor()->fireEvent()
                    // would block the UI on a slow handler).
                    m_pluginManager->dispatchTo(pluginName, PluginEvent::Keybinding,
                                                actionId);
                });
                m_pluginShortcuts.append(sc);
            }
        }
    };
    connect(m_pluginManager, &PluginManager::pluginsReloaded, this, registerPluginKeybindings);
    connect(m_pluginManager, &PluginManager::sendToTerminal, this, [this](const QString &text) {
        // Verbatim, as PLUGINS.md promises: no Enter of ours (ANTS-6300).
        if (auto *t = focusedTerminal()) t->sendToPty(text.toUtf8());
    });
    // ANTS-4273 — PluginManager re-emits the engine's showNotification, and
    // nothing consumed it, so ants.notify() accepted its arguments and did
    // nothing. PLUGINS.md promises a desktop notification "or falls back to
    // the status bar", so the status bar is used when delivery fails rather
    // than as well as it.
    connect(m_pluginManager, &PluginManager::showNotification, this,
            [this](const QString &title, const QString &message) {
        if (!showDesktopNotification(title, message)) {
            showPluginStatus(title.isEmpty() ? message
                                             : title + QStringLiteral(" — ") + message,
                             5000);
        }
    });

    connect(m_pluginManager, &PluginManager::statusMessage, this, [this](const QString &msg) {
        showPluginStatus(msg, 5000);
    });
    connect(m_pluginManager, &PluginManager::logMessage, this, [this](const QString &msg) {
        showPluginStatus("Plugin: " + msg, 3000);
    });
    // ants.clipboard.write — capability-gated clipboard write.
    // ANTS-1014 — Lua plugins are untrusted (third-party code);
    // funnel through clipboardguard so the 1 MiB cap + NUL strip
    // apply uniformly with the OSC 52 path.
    connect(m_pluginManager, &PluginManager::clipboardWriteRequested, this,
            [](const QString &text) {
        clipboardguard::writeText(text,
            clipboardguard::Source::UntrustedPlugin);
    });
    // ants.settings.get / set — backed by Config::pluginSetting[s]
    connect(m_pluginManager, &PluginManager::settingsGetRequested, this,
            [this](const QString &pluginName, const QString &key, QString &out) {
                out = m_config.pluginSetting(pluginName, key);
            });
    connect(m_pluginManager, &PluginManager::settingsSetRequested, this,
            [this](const QString &pluginName, const QString &key, const QString &value,
                   QString &error) {
                error = m_config.setPluginSetting(pluginName, key, value);
            });
    // 0.6.9 — palette entries from ants.palette.register({...}). Each call
    // appends one entry and rebuilds the Ctrl+Shift+P list.
    connect(m_pluginManager, &PluginManager::paletteEntryRegistered, this,
            &MainWindow::onPluginPaletteRegistered);
    // Drop every plugin palette entry as a load starts, or each reload would
    // register every entry twice. Not on pluginsReloaded: a permission
    // prompt's exec() inside the load can deliver this load's first entries
    // before it ends (ANTS-6846).
    connect(m_pluginManager, &PluginManager::pluginsAboutToLoad, this, [this]() {
        for (const auto &e : std::as_const(m_pluginPaletteEntries)) e.release();
        m_pluginPaletteEntries.clear();
        rebuildCommandPalette();
    });

    // Last, so every connect above is in place should a permission prompt's
    // exec() deliver a plugin's signals inside the load (ANTS-6846). Its
    // pluginsReloaded registers the keybindings.
    m_pluginManager->scanAndLoad(m_config.enabledPlugins(), m_config.disabledPlugins());
#endif
}


void MainWindow::setupStatusWidgets() {
    // Status bar info widgets (git branch, status message, process).
    // Transient status messages go into m_statusMessage (not statusBar()->showMessage),
    // so the git branch label stays visible to the left of them.
    //
    // 0.6.26 — pin the bar to a consistent minimum height. User report:
    // status bar's height jumped when the transient "Add to allowlist"
    // button appeared (tall, inherits global QPushButton padding) and
    // shrank when it disappeared, leaving only label-height widgets.
    // QStatusBar's size hint is max(child size hints); without a floor,
    // it follows the tallest child. Pinning a floor that covers the
    // default button height keeps the bar visually stable as children
    // come and go. Value chosen to match global QPushButton: text height
    // (~14px at the app font) + padding 6px·2 + border 1px·2 ≈ 28–30px,
    // plus a small QStatusBar internal margin → 32px is comfortable.
    statusBar()->setMinimumHeight(32);

    // Status-bar layout rule (user feedback 2026-04-18): the git branch,
    // process name, Claude status, and transient buttons are FIXED-width —
    // their sizeHint is their natural width, QSizePolicy::Fixed prevents
    // QStatusBar's internal QBoxLayout from squeezing them. The ONLY
    // elastic widget is m_statusMessage (stretch=1, ElideMiddle); when
    // the bar runs out of space it is the notification that gets
    // truncated with "…", never the informational chips. Past
    // regressions where the branch label rendered as "…" were all
    // traced to ElidedLabel + stylesheet padding miscalculation under
    // layout pressure; plain QLabel + Fixed sizePolicy sidesteps the
    // entire class of bug.
    m_statusGitBranch = new QLabel(this);
    m_statusGitBranch->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
    m_statusGitBranch->setTextInteractionFlags(Qt::TextSelectableByMouse);
    // Accessible name for screen
    // readers. Powerline glyph in front of the branch name reads as
    // an unrecognised codepoint; the accessible name overrides that
    // with semantic text. Description updates dynamically via
    // updateStatusBar when the branch changes.
    m_statusGitBranch->setAccessibleName(tr("Git branch"));
    statusBar()->addWidget(m_statusGitBranch);

    // 0.7.49 — Repo visibility badge. Public/Private chip for the
    // active tab's GitHub repo. Was on the right (addPermanentWidget,
    // 0.7.45) but the user asked 2026-04-27 for it next to the branch
    // — repo provenance reads as "branch · visibility" naturally, and
    // the right side is busy with Claude Code chrome. Same sizePolicy
    // contract as the branch label: Fixed so it's never squeezed.
    // Hidden when the cwd isn't a GitHub-backed repo, when `gh` is
    // missing, or when authentication / network fails. Theme-coloured
    // and chip-styled in showRepoBadges(); the foreground colour
    // (green ansi[2] for public, red ansi[3] for private) is preserved
    // from 0.7.45 — only the chip frame is new.
    m_repoVisibilityLabel = new QLabel(this);
    m_repoVisibilityLabel->setObjectName(QStringLiteral("repoVisibilityLabel"));
    m_repoVisibilityLabel->setSizePolicy(QSizePolicy::Fixed,
                                         QSizePolicy::Preferred);
    m_repoVisibilityLabel->setAccessibleName(tr("GitHub repository visibility"));
    m_repoVisibilityLabel->hide();
    statusBar()->addWidget(m_repoVisibilityLabel);
    statusinfo::attach(m_repoVisibilityLabel, tr("Repository"));   // ANTS-5759

    // ANTS-6295 — open pull requests and issues, beside the badge above.
    // refreshRepoVisibility() fills it; each count opens its list on GitHub.
    m_repoOpenWorkLabel = new QLabel(this);
    m_repoOpenWorkLabel->setObjectName(QStringLiteral("repoOpenWorkLabel"));
    m_repoOpenWorkLabel->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
    m_repoOpenWorkLabel->setAccessibleName(tr("Open pull requests and issues"));
    m_repoOpenWorkLabel->setTextFormat(Qt::RichText);
    m_repoOpenWorkLabel->setOpenExternalLinks(true);
    m_repoOpenWorkLabel->hide();
    statusBar()->addWidget(m_repoOpenWorkLabel);

    // ANTS-7221 — how the branch's latest checks on GitHub went.
    m_repoChecksLabel = new QLabel(this);
    m_repoChecksLabel->setObjectName(QStringLiteral("repoChecksLabel"));
    m_repoChecksLabel->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
    m_repoChecksLabel->setAccessibleName(tr("Latest checks on GitHub"));
    m_repoChecksLabel->setTextFormat(Qt::RichText);
    m_repoChecksLabel->setOpenExternalLinks(true);
    m_repoChecksLabel->hide();
    statusBar()->addWidget(m_repoChecksLabel);

    // ANTS-5223 — red chip while broadcast input is on, so a mode that copies
    // typing into other panes is never invisible. refreshBroadcastChip()
    // styles and shows it.
    m_broadcastChip = new QLabel(tr("Broadcast"), this);
    m_broadcastChip->setObjectName(QStringLiteral("broadcastChip"));
    m_broadcastChip->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
    m_broadcastChip->setAccessibleName(tr("Broadcast input is on"));
    m_broadcastChip->setToolTip(
        tr("Typing is copied to every pane in this tab. "
           "Turn it off under Settings → Broadcast Input."));
    m_broadcastChip->hide();
    statusBar()->addWidget(m_broadcastChip);
    statusinfo::attach(m_broadcastChip, tr("Broadcast"));   // ANTS-5759

    // 0.6.26 — the "chip" styling on the branch label (rounded bg + border)
    // blends into the status bar background on low-contrast themes (Gruvbox
    // especially). A hard QFrame::VLine between the branch label and the
    // transient-status slot gives a deterministic divider that survives
    // every theme. Cheap widget, painted from the theme's border color via
    // the global QFrame stylesheet / palette.
    m_statusGitSep = new QFrame(this);
    m_statusGitSep->setFrameShape(QFrame::VLine);
    m_statusGitSep->setFrameShadow(QFrame::Plain);
    m_statusGitSep->setFixedWidth(1);
    m_statusGitSep->setContentsMargins(0, 4, 0, 4);
    m_statusGitSep->hide();  // shown whenever the branch label is shown
    statusBar()->addWidget(m_statusGitSep);

    {
        // Middle slot (stretch=1) — elide-middle keeps both the leading
        // label ("Claude permission:") and the trailing detail visible
        // when the combined string overflows available width.
        auto *lbl = new ElidedLabel(this);
        lbl->setElideMode(Qt::ElideMiddle);
        m_statusMessage = lbl;
    }
    m_statusMessage->setAccessibleName(tr("Status notification"));
    statusinfo::attach(m_statusMessage, tr("Status message"));   // ANTS-5759
    statusBar()->addWidget(m_statusMessage, 1);
    if (!m_pendingPluginStatus.isEmpty()) {   // ANTS-6849
        showStatusMessage(m_pendingPluginStatus, m_pendingPluginStatusMs);
        m_pendingPluginStatus.clear();
    }

    m_statusProcess = new QLabel(this);
    m_statusProcess->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
    m_statusProcess->setAccessibleName(tr("Foreground process"));
    statusBar()->addWidget(m_statusProcess);

    // Status update timer (every 2 seconds). updateStatusBar() walks the
    // terminal's cwd for .git/HEAD (for the branch label) and the
    // /proc/PID/comm (for the foreground-process label). refreshReviewButton()
    // spawns a non-blocking `git status --porcelain=v1 -b` — both cheap, both
    // async. Coupling both to the same tick ensures the Review Changes
    // button reflects git state changes the user made outside of Claude's
    // hooks (manual `git add`, edits from another editor, etc.) without
    // waiting for a tab-switch. Previously refreshReviewButton was tied
    // only to tab-switch + hook fileChanged, which left the button hidden
    // on boot in a dirty repo and during hookless workflows.
    m_statusTimer = new QTimer(this);
    // ANTS-1219-INV-2: 2 s cadence is the upper bound on how long a
    // resolver-result swap can go un-propagated to the task-list
    // tracker. Any change here re-shapes the chip's freshness
    // contract — adjust the spec INV alongside.
    m_statusTimer->setInterval(2000);
    connect(m_statusTimer, &QTimer::timeout, this, &MainWindow::updateStatusBar);
    connect(m_statusTimer, &QTimer::timeout, this, &MainWindow::updateTabTitles);
    connect(m_statusTimer, &QTimer::timeout, this, &MainWindow::refreshReviewButton);
    // ANTS-1160 P2 (0.7.78) — RoadMap button + GitHub repo-type
    // badge both read shellCwd(), which depends on shellPid().
    // The first onTabChanged(0) fires from newTab()'s setCurrentIndex
    // BEFORE startShell() sets the PID, so shellCwd() returns empty
    // and the widget hides on the first tick. Wire to the 2-second
    // status timer so a stale-hidden state is recovered within 2 s
    // of any cwd change. Same fix shape as refreshBgTasksButton,
    // which the same timer drives. Spec: docs/specs/
    // ANTS-1160-roadmap-dialog-redesign-format-spec.md §9. Test: tests/features/roadmap_status_bar_refresh/.
    connect(m_statusTimer, &QTimer::timeout, this, &MainWindow::refreshRoadmapButton);
    connect(m_statusTimer, &QTimer::timeout, this, &MainWindow::refreshFileMapButton);
    connect(m_statusTimer, &QTimer::timeout, this, &MainWindow::refreshRepoVisibility);
    // 0.7.49 — also drive the background-tasks button refresh on the
    // status tick. Without this the liveness-sweep (mtime check on
    // /tmp/.../<id>.output) never re-runs while the transcript is
    // silent, leaving a phantom "Background Tasks (12)" chip when
    // every task has actually finished. User report 2026-04-27.
    connect(m_statusTimer, &QTimer::timeout, m_claudeStatusBarController, &ClaudeStatusBarController::refreshBgTasksButton);
    // ANTS-5620 — unread-mail chip; re-queries only when the cwd or the
    // store's files changed, so the tick is a few stat() calls otherwise.
    connect(m_statusTimer, &QTimer::timeout, m_claudeStatusBarController,
            &ClaudeStatusBarController::refreshMailChip);
    // ANTS-1158 — task-list chip ticks alongside bg-tasks. Same 2 s
    // cadence; cheap (one parseTranscript per fire on a 16 MiB-capped
    // file) but only meaningful when the focused tab has a Claude
    // session. The refresh function self-gates on transcript
    // presence.
    // ANTS-1219-INV-2: status-timer → refreshTasksButton connect.
    // Pairs with the 2 s setInterval above to bound resolver-swap
    // propagation latency.
    connect(m_statusTimer, &QTimer::timeout,
            m_claudeStatusBarController,
            &ClaudeStatusBarController::refreshTasksButton);
    // ANTS-1226 — model recommender chip, same 2 s cadence.
    connect(m_statusTimer, &QTimer::timeout,
            m_claudeStatusBarController,
            &ClaudeStatusBarController::refreshModelChip);
    // ANTS-6848 — a click into another pane of a split tab, same tick.
    connect(m_statusTimer, &QTimer::timeout,
            m_claudeStatusBarController,
            &ClaudeStatusBarController::followFocusedPane);
    // ANTS-7206 — the cache countdown, same tick. After followFocusedPane,
    // which says whether the focused pane runs Claude.
    connect(m_statusTimer, &QTimer::timeout,
            m_claudeStatusBarController,
            &ClaudeStatusBarController::refreshCacheChip);
    connect(m_statusTimer, &QTimer::timeout,
            m_claudeStatusBarController,
            &ClaudeStatusBarController::refreshPlanChip);
    connect(m_statusTimer, &QTimer::timeout,
            m_claudeStatusBarController,
            &ClaudeStatusBarController::refreshOverrideButton);
    // ANTS-1888 — per-tab model + thinking-level chip, same tick.
    // mtime short-circuit inside the method makes the per-tick cost zero
    // when the focused tab's transcript hasn't changed.
    connect(m_statusTimer, &QTimer::timeout,
            m_claudeStatusBarController,
            &ClaudeStatusBarController::refreshModelStateChip);
    // ANTS-1951 — auto-confirm a user-typed /model "Switch model?" dialog on
    // the same tick; cheap early return when no dialog is visible.
    connect(m_statusTimer, &QTimer::timeout,
            m_claudeStatusBarController,
            &ClaudeStatusBarController::maybeAutoConfirmUserModelSwitch);
    m_statusTimer->start();

    // Populate the status bar immediately so the user sees correct state
    // on boot instead of waiting 2 s for the first timer tick. onTabChanged
    // fires during the constructor's first newTab(), before these widgets
    // exist, so those updates were no-ops (guarded against null
    // m_statusGitBranch). This is the first call after the widgets exist.
    QTimer::singleShot(0, this, [this]() {
        updateStatusBar();
        refreshReviewButton();
        // ANTS-1160 P2 — first refresh AFTER startShell() has had
        // a turn of the event loop and shellPid() is set. Without
        // this both widgets stay hidden until the user manually
        // switches tabs (v0.7.77 regression).
        refreshRoadmapButton();
        refreshRepoVisibility();
    });
}


// The Claude Code services: ClaudeIntegration and ClaudeTabTracker, the
// Claude status-bar controller and its signals, the peer-usage and
// config-move watchers, and (through setupClaudeMcpProviders) the MCP
// providers and sockets.
void MainWindow::setupClaudeServices() {
    m_claudeIntegration = new ClaudeIntegration(this);
    m_claudeIntegration->setContextWindowTokens(m_config.claudeContextWindowTokens());
    m_claudeTabTracker  = new ClaudeTabTracker(this);
    // ANTS-5144 — the MCP and hook listeners are shared by every window. They
    // prefer a visible window, and a hook event goes to the window whose tabs
    // track its session.
    m_claudeIntegration->setWindowVisibleProbe([this] { return isVisible(); });
    m_claudeIntegration->setTabShellsProbe([this] {
        QList<pid_t> shells;
        if (const QWidget *tab = m_tabWidget->currentWidget()) {
            if (const auto *t = qobject_cast<const TerminalWidget *>(tab))
                shells << t->shellPid();
            for (const TerminalWidget *t : tab->findChildren<TerminalWidget *>())
                shells << t->shellPid();
        }
        return shells;
    });
    m_claudeIntegration->setSessionOwnerProbe([this](const QString &sessionId) {
        return m_claudeTabTracker &&
               m_claudeTabTracker->shellForSessionId(sessionId) > 0;
    });

    m_claudeStatusBarController =
        new ClaudeStatusBarController(statusBar(), this);
    m_claudeStatusBarController->setCurrentTerminalProvider(
        [this]{ return currentTerminal(); });
    m_claudeStatusBarController->setFocusedTerminalProvider(
        [this]{ return focusedTerminal(); });
    m_claudeStatusBarController->setTerminalAtTabProvider(
        [this](int i){ return terminalAtTab(i); });
    m_claudeStatusBarController->setTabIndicatorEnabledProvider(
        [this]{ return m_config.claudeTabStatusIndicator(); });
    m_claudeStatusBarController->attach(
        m_claudeIntegration, m_claudeTabTracker,
        m_coloredTabBar, m_tabWidget);
    m_claudeStatusBarController->applyTheme(m_currentTheme);
    // ANTS-5645 — the tab list's Claude dots follow the tab bar's.
    connect(m_claudeTabTracker, &ClaudeTabTracker::shellStateChanged, this,
            [this] { scheduleTabListRefresh(); });
    makePermissionNotices();
    makeClaudeWaitAlerts();
    makeSessionManager();

    connect(m_claudeStatusBarController, &ClaudeStatusBarController::reviewClicked,
            this, &MainWindow::showDiffViewer);
    connect(m_claudeStatusBarController, &ClaudeStatusBarController::bgTasksClicked,
            this, &MainWindow::showBgTasksDialog);
    connect(m_claudeStatusBarController, &ClaudeStatusBarController::tasksClicked,
            this, &MainWindow::showTaskListDialog);
    connect(m_claudeStatusBarController, &ClaudeStatusBarController::modelChoiceClicked,
            this, &MainWindow::showClaudeModelChoice);
    connect(m_claudeStatusBarController, &ClaudeStatusBarController::allowlistRequested,
            this, &MainWindow::openClaudeAllowlistDialog);
    connect(m_claudeStatusBarController, &ClaudeStatusBarController::reviewButtonShouldRefresh,
            this, &MainWindow::refreshReviewButton);
    connect(m_claudeStatusBarController, &ClaudeStatusBarController::statusMessageRequested,
            this, [this](const QString &t, int ms){ showStatusMessage(t, ms); });
    connect(m_claudeStatusBarController, &ClaudeStatusBarController::statusMessageCleared,
            this, &MainWindow::clearStatusMessage);

    // ANTS-3572 — fold the session's tokens-saved total into the persisted
    // aggregate just before the engine resets. The default (Auto → Direct,
    // same thread) connection runs the slot synchronously inside emit, so the
    // fold reads the intact total before reset() clears it (INV-3).
    connect(m_claudeIntegration, &ClaudeIntegration::tokenSessionEnding,
            this, &MainWindow::foldTokenSavingsIntoConfig);

    // ANTS-5311 — ants-mcpd serves most calls and writes its counts to a
    // snapshot here; the terminal's own tokensSavedUpdated never fires for
    // them. A helper's writes and its final one are renames in this
    // directory, so watching it both refreshes the chip and folds a helper's
    // snapshot moments after it exits. Created first: a watcher on a missing
    // directory never fires.
    {
        const QString peerDir = TokenUsageEngine::peerSnapshotDir();
        // ensurePrivateDir creates it 0700; mkpath + chmod left it at the
        // umask's mode until the chmod landed (ANTS-5311 spec: "mode 0700").
        if (ensurePrivateDir(peerDir)) {
            m_peerUsageWatcher = new QFileSystemWatcher({peerDir}, this);
            // ANTS-7331 — busy helpers rename their snapshots often; fold and
            // refresh at most four times a second, not once per rename.
            m_peerFoldThrottle.setSingleShot(true);
            m_peerFoldThrottle.setInterval(250);
            connect(&m_peerFoldThrottle, &QTimer::timeout, this, [this] {
                foldDeadPeers();
                if (m_claudeStatusBarController) {
                    m_claudeStatusBarController->markPeerUsageStale();  // ANTS-7346
                    m_claudeStatusBarController->refreshTokensSavedChip();
                }
            });
            connect(m_peerUsageWatcher, &QFileSystemWatcher::directoryChanged, this, [this] {
                if (!m_peerFoldThrottle.isActive()) m_peerFoldThrottle.start();
            });
        }
        foldDeadPeers();   // snapshots left while no terminal was running
    }

    // ANTS-7887 — roadmap_migrate op:"reroot" queues the move of config.json's
    // per-path keys here, since ants-mcpd cannot edit a file this process
    // rewrites. After the peer fold, so a dead helper's snapshot under the old
    // root folds first and then moves.
    {
        const QString moveDir = ConfigMove::requestDir();
        if (ensurePrivateDir(moveDir)) {
            m_configMoveWatcher = new QFileSystemWatcher({moveDir}, this);
            connect(m_configMoveWatcher, &QFileSystemWatcher::directoryChanged,
                    this, [this] { applyConfigMoves(); });
        }
        applyConfigMoves();   // requests queued while no terminal was running
    }

    setupClaudeMcpProviders();
}

// The status bar's right-hand items: Roadmap button, version chip,
// update-available QAction and the startup update check. The left-hand
// widgets come later, in setupStatusWidgets.
void MainWindow::setupStatusBarChrome() {
    // 0.7.39 — Roadmap button. Sibling to Background Tasks; same size/
    // policy contract. Hidden until the active tab's cwd is probed and
    // a ROADMAP.md surfaces. User asked for it to follow the
    // ROADMAP.md-presence convention so terminals running outside any
    // project root pay nothing.
    m_roadmapBtn = new QPushButton(tr("Roadmap"), this);
    // ANTS-2049 — objectName hook for the e2e harness (inject-click by
    // objectName to open the Roadmap dialog; smoke case 3).
    m_roadmapBtn->setObjectName(QStringLiteral("roadmapButton"));
    m_roadmapBtn->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
    // ANTS-5753 — its text never changes, so keeping its slot when hidden
    // is all it needs for the pills to its left to stay put.
    statusbarslot::setRetain(m_roadmapBtn, true);
    m_roadmapBtn->hide();
    statusBar()->addPermanentWidget(m_roadmapBtn);
    connect(m_roadmapBtn, &QPushButton::clicked,
            this, &MainWindow::showRoadmapDialog);
    m_fileMapBtn = new QPushButton(tr("File Map"), this);
    m_fileMapBtn->setObjectName(QStringLiteral("fileMapButton"));
    m_fileMapBtn->setToolTip(tr("The project's files as a tree, with line counts and sizes"));
    m_fileMapBtn->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
    statusbarslot::setRetain(m_fileMapBtn, true);
    m_fileMapBtn->hide();
    statusBar()->addPermanentWidget(m_fileMapBtn);
    connect(m_fileMapBtn, &QPushButton::clicked, this, &MainWindow::showFileMap);

    // ANTS-1323: compact build-badge chip on the right edge of the
    // status bar — surfaces the running version + build date + build
    // time at-a-glance so the user can tell "am I on the latest?"
    // without opening Help → About. Full SHA + build type live in
    // the About dialog. Tooltip carries the long form for hover-detail.
    {
        auto *versionChip = new QLabel(this);
        versionChip->setSizePolicy(QSizePolicy::Fixed,
                                    QSizePolicy::Preferred);
        versionChip->setTextInteractionFlags(Qt::TextSelectableByMouse);
        versionChip->setText(QStringLiteral("v%1 · %2 %3")
            .arg(QString::fromLatin1(ANTS_VERSION),
                 QString::fromLatin1(ANTS_BUILD_DATE),
                 QString::fromLatin1(ANTS_BUILD_TIME)));
        versionChip->setToolTip(QStringLiteral(
            "Ants Terminal %1\nBuilt %2 %3 (%4)\ncommit %5")
            .arg(QString::fromLatin1(ANTS_VERSION),
                 QString::fromLatin1(ANTS_BUILD_DATE),
                 QString::fromLatin1(ANTS_BUILD_TIME),
                 QString::fromLatin1(ANTS_BUILD_TYPE),
                 QString::fromLatin1(ANTS_BUILD_COMMIT)));
        versionChip->setAccessibleName(tr("Ants Terminal build"));
        statusBar()->addPermanentWidget(versionChip);
        statusinfo::attach(versionChip, tr("Version"));   // ANTS-5759
    }

    // (0.7.45 repo visibility badge moved to the LEFT side next to the
    // git branch in 0.7.49 — see addWidget call earlier in the
    // constructor. Per-tab refresh via refreshRepoVisibility.)

    // 0.7.62 (ANTS-1124) — Update-available notifier as a top-level
    // menu-bar QAction. Promoted from a status-bar QLabel so the
    // one-shot "you have a new version" call-to-action reads as
    // visually loud chrome rather than competing with the steady-
    // state status widgets. Sits to the right of &Help by call
    // order; toggled via setVisible() rather than show()/hide() on
    // the underlying widget. URL is stashed on the action via
    // setData() so the triggered slot can replay it through
    // handleUpdateClicked().
    m_updateAvailableAction = new QAction(this);
    m_updateAvailableAction->setObjectName(
        QStringLiteral("updateAvailableAction"));
    m_updateAvailableAction->setVisible(false);
    connect(m_updateAvailableAction, &QAction::triggered, this, [this]() {
        const QString url =
            m_updateAvailableAction->data().toString();
        if (!url.isEmpty()) handleUpdateClicked(url);
    });
    m_menuBar->addAction(m_updateAvailableAction);

    // 0.7.47 — startup-only update check (was hourly in 0.7.45-0.7.46;
    // user feedback "An hourly check I think is a bit much. Let's do
    // the check when the terminal is opened and when the user clicked
    // on Help > Check for Updates."). The 5 s singleShot delay keeps
    // the launch path fast and avoids racing the first paint. Manual
    // re-check is wired through the Help menu — see helpMenu setup.
    // Wrapped in a lambda so the default `userInitiated=false` is
    // forwarded — the bare PMF can't be passed to singleShot's
    // 0-arg slot signature.
    // ANTS-5560 — update.check_on_startup (Settings → General) gates this
    // startup check only; Help → Check for Updates always runs.
    QTimer::singleShot(5000, this, [this]() {
        if (m_config.updateCheckOnStartup()) checkForUpdates(/*userInitiated=*/false);
    });
}


void MainWindow::openClaudeAllowlistDialog(const QString &prefillRule) {
    if (!m_claudeDialog) {
        m_claudeDialog = new ClaudeAllowlistDialog(this);
        connect(m_claudeDialog, &QDialog::finished, this, [this]() {
            if (auto *t = focusedTerminal()) t->setFocus();
        });
    }

    // Resolve .claude/settings.local.json from shell's CWD
    const QString cwd = focusedCwdOrCurrentPath();
    QString settingsPath = cwd + "/.claude/settings.local.json";

    m_claudeDialog->setSettingsPath(settingsPath);
    if (!prefillRule.isEmpty()) {
        m_claudeDialog->prefillRule(prefillRule);
        // Auto-save immediately so Claude Code picks up the rule right away.
        // Surface a specific error if the save failed (permissions, disk full,
        // settings.local.json on a read-only mount). Previously the return
        // value was ignored and the "rule added" toast always appeared even
        // when the write silently failed — user reported "Add to allowlist
        // does nothing" with the save failing against a read-only .claude
        // directory inherited from a worktree checkout.
        if (m_claudeDialog->saveSettings()) {
            showStatusMessage(
                QString("Rule added to allowlist → %1").arg(settingsPath), 5000);
        } else {
            showStatusMessage(m_claudeDialog->saveError(), 8000);
        }
    }
    m_claudeDialog->show();
    // raise() + activateWindow() are load-bearing, not cosmetic. The
    // "Add to allowlist" button that invokes this dialog
    // lives on the status bar of a frameless QMainWindow. KWin's window
    // stacking on a frameless parent, combined with the focusChanged
    // redirect lambda in the ctor that queues a terminal->setFocus()
    // when the status-bar button briefly takes focus, places the dialog
    // BEHIND the main window unless we both raise() and activateWindow().
    // raise() fixes stacking order; activateWindow() makes the dialog the
    // input-focus target so the queued terminal-refocus becomes a no-op
    // (that lambda's dialog-visible check sees it and bails). Without
    // activateWindow(), the user reports: "Add to allowlist click does
    // nothing — no dialog opens, no visible effect" — the dialog IS up,
    // just obscured by the main window.
    m_claudeDialog->raise();
    m_claudeDialog->activateWindow();
}

QString MainWindow::claudeLaunch(const QString &dir, const QString &args) {
    QString cmd = QStringLiteral("claude");
    if (ProjectSettings::claudeChromeFor(dir)) cmd += QStringLiteral(" --chrome");
    if (!args.isEmpty()) cmd += QLatin1Char(' ') + args;
    return cmd;
}

void MainWindow::openClaudeProjectsDialog() {
    if (!m_claudeProjects) {
        m_claudeProjects = new ClaudeProjectsDialog(m_claudeIntegration, &m_config, this);

        // Resume a specific session
        connect(m_claudeProjects, &ClaudeProjectsDialog::resumeSession,
                this, [this](const QString &projectPath, const QString &sessionId, bool fork) {
            auto *t = focusedTerminal();
            if (!t) return;
            // ANTS-5080 — the session id is quoted like the path.
            QString cmd = QString("cd %1 && %2")
                          .arg(shellQuote(projectPath),
                               claudeLaunch(projectPath,
                                            "--resume " + shellQuote(sessionId)));
            if (fork) cmd += " --fork-session";
            t->writeCommand(cmd);
        });

        // Continue the latest session in a project
        connect(m_claudeProjects, &ClaudeProjectsDialog::continueProject,
                this, [this](const QString &projectPath) {
            auto *t = focusedTerminal();
            if (!t) return;
            t->writeCommand(QString("cd %1 && %2")
                                .arg(shellQuote(projectPath),
                                     claudeLaunch(projectPath, "--continue")));
        });

        // Start a new session in a project
        connect(m_claudeProjects, &ClaudeProjectsDialog::newSession,
                this, [this](const QString &projectPath) {
            auto *t = focusedTerminal();
            if (!t) return;
            t->writeCommand(QString("cd %1 && %2")
                                .arg(shellQuote(projectPath), claudeLaunch(projectPath)));
        });

        connect(m_claudeProjects, &ClaudeProjectsDialog::newProject,
                this, &MainWindow::openNewProjectDialog);

        connect(m_claudeProjects, &QDialog::finished, this, [this]() {
            if (auto *t = focusedTerminal()) t->setFocus();
        });
    }
    // ANTS-1168: refresh on every open, including the first. The prior
    // construction-only branch left the first show stale until the user
    // closed and re-opened.
    m_claudeProjects->refresh();

    m_claudeProjects->show();
    m_claudeProjects->raise();
}

void MainWindow::openNewProjectDialog(const QString &parentDir) {
    auto *dlg = new NewProjectDialog(&m_config, NewProjectDialog::detect(), this);
    dlg->setAttribute(Qt::WA_DeleteOnClose);
    if (!parentDir.isEmpty()) dlg->setParentFolder(parentDir);
    connect(dlg, &NewProjectDialog::projectReady, this,
            [this](const QString &path, bool startClaude) {
                newTabForRemote(path, startClaude ? claudeLaunch(path) + QLatin1Char('\n') : QString());
            });
    dlg->show();
    dlg->raise();
    dlg->activateWindow();
}

void MainWindow::moveEvent(QMoveEvent *event) {
    QMainWindow::moveEvent(event);
    m_posTracker->updatePos(event->pos());
}

bool MainWindow::event(QEvent *event) {
    // Detect end of system drag: KWin sends NonClientAreaMouseButtonRelease,
    // or the window gets a MouseButtonRelease, or focus changes.
    if (event->type() == QEvent::NonClientAreaMouseButtonRelease ||
        event->type() == QEvent::MouseButtonRelease ||
        event->type() == QEvent::FocusIn ||
        event->type() == QEvent::WindowActivate) {
        m_titleBar->finishSystemDrag();
    }
    // ANTS-1363 — pause the 2 s status-poll timer while Ants is not the
    // active window. updateStatusBar() and the chip refreshes run on this
    // tick; an unfocused Ants in a background workspace otherwise pays per-tick CPU + scheduler wakeups for
    // UI nobody is looking at (battery cost on laptops). The 2 s freshness
    // bound (ANTS-1219-INV-2 / ANTS-1160 §9) only governs config/resolver
    // swaps, which can only originate while the window is focused, so pausing
    // here preserves the contract — the timer restarts on re-activation.
    if (m_statusTimer) {
        if (event->type() == QEvent::WindowActivate) {
            if (!m_statusTimer->isActive()) m_statusTimer->start();
            // ANTS-5144 § 2.3 — the shared listeners serve the most recently
            // activated window.
            ants::LocalSocketHub::instance().noteActivated(m_claudeIntegration);
            ants::LocalSocketHub::instance().noteActivated(m_remoteControl);
            ants::LocalSocketHub::instance().noteActivated(m_claudeSessionRequests);
        } else if (event->type() == QEvent::WindowDeactivate) {
            m_statusTimer->stop();
        }
    }
    return QMainWindow::event(event);
}

// Logs the events eventFilter sees to the Paint and Events debug categories.
static void traceFilteredEvent(QObject *watched, QEvent *event) {
    auto t = event->type();
    const char *tname = nullptr;
    DebugLog::Category cat = DebugLog::None;
    if (t == QEvent::Paint)              { tname = "Paint";          cat = DebugLog::Paint; }
    else if (t == QEvent::UpdateRequest) { tname = "UpdateRequest";  cat = DebugLog::Paint; }
    else if (t == QEvent::UpdateLater)   { tname = "UpdateLater";    cat = DebugLog::Paint; }
    else if (t == QEvent::LayoutRequest) { tname = "LayoutRequest";  cat = DebugLog::Paint; }
    else if (t == QEvent::Resize)        { tname = "Resize";         cat = DebugLog::Events; }
    else if (t == QEvent::Timer)         { tname = "Timer";          cat = DebugLog::Events; }
    else if (t == QEvent::DeferredDelete){ tname = "DeferredDelete"; cat = DebugLog::Events; }
    else if (t == QEvent::FocusIn)       { tname = "FocusIn";        cat = DebugLog::Events; }
    else if (t == QEvent::FocusOut)      { tname = "FocusOut";       cat = DebugLog::Events; }
    else if (t == QEvent::ChildPolished && DebugLog::enabled(DebugLog::Events)) {
        // ChildPolished fires AFTER the derived ctor runs, so the
        // metaObject vtable reports the true class — unlike
        // ChildAdded which fires from QObject's ctor when vtable
        // still points at QObject. This is the right hook for
        // detecting QPropertyAnimation creation.
        auto *ce = static_cast<QChildEvent *>(event);
        QObject *child = ce->child();
        if (child) {
            const char *cls = child->metaObject()->className();
            if (std::string(cls).find("Animation") != std::string::npos) {
                auto *anim = qobject_cast<QPropertyAnimation *>(child);
                QObject *tgt = anim ? anim->targetObject() : nullptr;
                const char *tgtCls = tgt ? tgt->metaObject()->className() : "null";
                QByteArray tgtName = tgt ? tgt->objectName().toUtf8() : QByteArray();
                QObject *tgtParent = tgt ? tgt->parent() : nullptr;
                const char *tgtParCls = tgtParent ? tgtParent->metaObject()->className() : "null";
                QByteArray tgtParName = tgtParent ? tgtParent->objectName().toUtf8() : QByteArray();
                const char *parCls = watched->metaObject()->className();
                QByteArray parName = watched->objectName().toUtf8();
                ANTS_LOG(DebugLog::Events,
                    "AnimCREATED cls=%s in %s:%s  target=%s:%s (tgtParent=%s:%s) prop=%s",
                    cls, parCls, parName.constData(),
                    tgtCls, tgtName.constData(),
                    tgtParCls, tgtParName.constData(),
                    anim ? anim->propertyName().constData() : "?");
            }
        }
    }
    if (tname && DebugLog::enabled(cat)) {
        QWidget *w = qobject_cast<QWidget *>(watched);
        const char *cls = watched->metaObject()->className();
        const char *spont = event->spontaneous() ? "spont" : "synth";
        QByteArray objName = watched->objectName().toUtf8();
        QObject *par = watched->parent();
        const char *parCls = par ? par->metaObject()->className() : "null";
        QByteArray parName = par ? par->objectName().toUtf8() : QByteArray();
        QByteArray extra;
        if (std::string(cls) == "QPropertyAnimation") {
            auto *anim = qobject_cast<QPropertyAnimation *>(watched);
            if (anim) {
                QObject *tgt = anim->targetObject();
                const char *tgtCls = tgt ? tgt->metaObject()->className() : "null";
                QByteArray tgtName = tgt ? tgt->objectName().toUtf8() : QByteArray();
                extra = QByteArray(" target=") + tgtCls + ":" + tgtName
                      + " prop=" + anim->propertyName();
            }
        }
        if (w) {
            ANTS_LOG(cat, "%s [%s] cls=%s name=%s parent=%s:%s rect=%dx%d%s",
                tname, spont, cls, objName.constData(),
                parCls, parName.constData(),
                w->width(), w->height(), extra.constData());
        } else {
            ANTS_LOG(cat, "%s [%s] cls=%s name=%s parent=%s:%s%s",
                tname, spont, cls, objName.constData(),
                parCls, parName.constData(), extra.constData());
        }
    }
}

// True when the event is cursor motion inside the menu-bar item whose menu is
// open, which eventFilter swallows.
//
// Dropdown-flicker kill-switch (app-level). See the construction-
// site comment above `installEventFilter(this)` for rationale.
// Extended 0.7.6 to also swallow HoverMove / HoverEnter /
// HoverLeave in the same intra-action zone. Qt's style engine
// consults WA_Hover tracking (a separate channel from
// QMouseEvent) to update :hover pseudo-state on every cursor
// position tick; without suppressing HoverMove here, each mouse
// pixel over the active menubar item re-evaluated the stylesheet
// for QMenuBar::item:hover → repainted the menubar → KWin
// re-composited the translucent window → visible flicker on the
// open dropdown that sits on top. User reported 2026-04-20 that
// the 0.7.5 NoAnimStyle fix only partially addressed it (slight
// reduction but still visible); this is the missing half.
bool MainWindow::swallowIntraMenuMotion(QObject *watched, QEvent *event) const {
    if (event->type() == QEvent::MouseMove
        || event->type() == QEvent::HoverMove
        || event->type() == QEvent::HoverEnter
        || event->type() == QEvent::HoverLeave) {
        QWidget *popup = QApplication::activePopupWidget();
        if (popup && popup->inherits("QMenu")) {
            QPoint gpos;
            if (auto *me = dynamic_cast<QMouseEvent *>(event)) {
                gpos = me->globalPosition().toPoint();
            } else if (auto *he = dynamic_cast<QHoverEvent *>(event)) {
                // QHoverEvent carries widget-local position; convert
                // via the hovered widget.
                if (auto *w = qobject_cast<QWidget *>(watched)) {
                    gpos = w->mapToGlobal(he->position().toPoint());
                } else {
                    gpos = QCursor::pos();  // fallback
                }
            } else {
                gpos = QCursor::pos();
            }
            QPoint barLocal = m_menuBar->mapFromGlobal(gpos);
            if (m_menuBar->rect().contains(barLocal)) {
                QAction *under  = m_menuBar->actionAt(barLocal);
                QAction *active = m_menuBar->activeAction();
                if (under && under == active) {
                    return true;  // intra-action motion, no-op
                }
            }
        }
    }
    return false;
}

bool MainWindow::eventFilter(QObject *watched, QEvent *event) {
    // ANTS-7331 — first, so no return below can skip a dialog's Show.
    m_shownDialogs.note(watched, event);

    // The enabled() checks are one bit-test each on this hot path.
    if (DebugLog::enabled(DebugLog::Paint) || DebugLog::enabled(DebugLog::Events))
        traceFilteredEvent(watched, event);
    if (swallowIntraMenuMotion(watched, event)) return true;

    // ANTS-1051: pseudo-modal blocking. When any QDialog is visible,
    // mouse/key/wheel events that land outside its tree get
    // suppressed — emulating the click-blocking semantics of
    // setModal(true) without tripping QTBUG-79126 on
    // KDE+KWin+Qt6.11+frameless. Pure-logic helper in
    // src/dialogfocus.h so the feature test drives it without a
    // real MainWindow. Returns true to swallow the event; the
    // helper's mutual-exclusivity on event type with
    // shouldRefocusOnDialogClose (one fires on Close, the other
    // on mouse/key) means dispatch order here is immaterial.
    // ANTS-7331 — the helper walks every top-level widget, so it runs only
    // while a dialog may be visible.
    if (m_shownDialogs.mayHaveDialog() &&
        dialogfocus::shouldSuppressEventForDialog(watched, event)) {
        return true;  // swallow — Qt convention: true = consumed.
    }

    // ANTS-1050: auto-return focus to the active terminal when any
    // dialog closes. The dialogfocus::shouldRefocusOnDialogClose
    // helper is pure logic in src/dialogfocus.h so the feature test
    // exercises it without constructing a real MainWindow. The
    // deferred dispatch (singleShot(0)) lets the dialog finish its
    // teardown before we grab focus. The null-guard on
    // focusedTerminal() defends against early-startup dialogs
    // (config-load failure) that close before any terminal exists.
    if (dialogfocus::shouldRefocusOnDialogClose(watched, event)) {
        QPointer<MainWindow> self(this);
        QTimer::singleShot(0, this, [self]() {
            if (!self) return;
            if (auto *t = self->focusedTerminal()) {
                t->setFocus(Qt::OtherFocusReason);
            }
        });
    }

    return QMainWindow::eventFilter(watched, event);
}

void MainWindow::closeEvent(QCloseEvent *event) {
    // ANTS-5120 — ask first, as closing one tab does, when a program other
    // than a shell runs in any pane of this window. The dialog is
    // non-modal, so this close is refused and Close anyway closes again.
    if (!m_closeConfirmed && m_config.confirmCloseWithProcesses()) {
        for (TerminalWidget *t : liveTerminals()) {
            const QString running =
                t->shellPid() > 0 ? firstNonShellDescendant(t->shellPid()) : QString();
            if (!running.isEmpty()) {
                event->ignore();
                showCloseWindowConfirmDialog(running);
                return;
            }
        }
    }
    m_closeConfirmed = false;
    if (QDialog *import = m_themeImportDialog.data()) import->reject();

    // ANTS-1159 — stop the periodic session-save timer first so
    // a tick landing mid-shutdown can't re-enter the save path
    // and race the explicit shutdown save below.
    if (m_sessionSaveTimer) m_sessionSaveTimer->stop();

    // ANTS-5118 — closing a window while another visible one stays open is
    // final for its tabs: close them, which ends their shells. The first
    // window only hides on close, so without this its programs ran on
    // unseen. Deferred one event-loop turn, when a New Window window's deleteLater ends its tabs, and
    // re-checked then: closes that arrive together (a Plasma logout closes
    // every window) leave the last window to save every tab first.
    if (anotherWindowStaysOpen()) {
        QTimer::singleShot(0, this, [this] {
            if (isVisible() || !anotherWindowStaysOpen()) return;
            while (m_tabWidget->count() > 0)
                performTabClose(m_tabWidget->count() - 1);
        });
    } else {
        SessionManager::markSavedTabsClosing();
    }

    QPoint realPos = m_posTracker->currentPos();
    m_config.setWindowGeometry(realPos.x(), realPos.y(), width(), height());
    // Persist tab color sequence unconditionally — independent of
    // session persistence, so the fallback restore path can apply
    // colors at next launch even when scrollback isn't saved.
    saveTabColorSequence();
    saveAllSessions(/*force=*/true);
    // ANTS-3572 — fold the final MCP session's savings before we exit; the
    // case the initialize-time fold can't cover (a new process starts empty).
    // endTokenSession folds (via tokenSessionEnding) then resets.
    if (m_claudeIntegration) m_claudeIntegration->endTokenSession();
    event->accept();
}

// ANTS-3572 — persist the just-ended session's tokens-saved total. Triggered
// synchronously by ClaudeIntegration::tokenSessionEnding (before the counter
// resets) and at app quit. One config write after the store-only setters
// (INV-7); idempotent — a 0-total (repeat) call is a no-op (INV-2).
void MainWindow::foldTokenSavingsIntoConfig() {
    if (!m_claudeIntegration) return;
    const QString month = QDate::currentDate().toString("yyyy-MM");
    bool dirty = false;
    // ANTS-3572 — global fold (unchanged): runs FIRST, only when the session
    // saved something globally (INV-4).
    const qint64 s =
        m_claudeIntegration->tokenUsageReport(/*includeZero=*/false).totalSaved;
    if (s > 0) {
        m_config.setClaudeTokensSavedMonthly(TokenUsageEngine::foldMonthlyBucket(
            m_config.claudeTokensSavedMonthly(), month, s, TokenUsageEngine::kKeepMonths));
        m_config.setClaudeTokensSavedLifetime(
            m_config.claudeTokensSavedLifetime() + s);
        if (m_config.claudeTokensSavedSince().isEmpty())
            m_config.setClaudeTokensSavedSince(
                QDate::currentDate().toString(Qt::ISODate));
        dirty = true;
    }
    // ANTS-3579 — per-project fold: snapshot the live bytes map, convert to
    // tokens, fold each root (threading the accumulator), then ONE prune pass
    // (M-2). Independent of the global aggregate; shares the single save below.
    const QHash<QString, qint64> byProj =
        m_claudeIntegration->sessionSavedBytesByProject();
    if (!byProj.isEmpty()) {
        QJsonObject bp = m_config.claudeTokensSavedByProject();
        const QString nowIso = QDateTime::currentDateTime().toString(Qt::ISODate);
        bool folded = false;
        for (auto it = byProj.constBegin(); it != byProj.constEnd(); ++it) {
            const qint64 tokens = it.value() / TokenUsageEngine::kCharsPerToken;
            if (tokens <= 0) continue;
            bp = TokenUsageEngine::foldProjectBucket(
                bp, it.key(), tokens, month, nowIso, TokenUsageEngine::kKeepMonths);
            folded = true;
        }
        if (folded) {
            bp = TokenUsageEngine::pruneProjectBuckets(bp, TokenUsageEngine::kKeepProjects);
            m_config.setClaudeTokensSavedByProject(bp);
            dirty = true;
        }
    }
    // ANTS-5311 — exited ants-mcpd helpers' snapshots, in the same single
    // write as global + per-project (their INV-9, INV-6 here).
    foldDeadPeers(dirty);
}

// ANTS-7887 — the moves of config.json's per-path keys a reroot queued,
// applied in order and saved once. The claims go only once a save holds them.
void MainWindow::applyConfigMoves() {
    const QList<ConfigMove::Request> claimed =
        ConfigMove::claim(ConfigMove::requestDir(), QCoreApplication::applicationPid());
    if (claimed.isEmpty()) return;
    bool changed = false;
    for (const ConfigMove::Request &r : claimed) {
        if (ConfigMove::applyToConfig(m_config, r.from, r.to)) changed = true;
        if (m_claudeIntegration) m_claudeIntegration->moveSessionProject(r.from, r.to);
    }
    ConfigMove::settle(claimed, !changed || m_config.save());
    if (m_claudeStatusBarController)
        m_claudeStatusBarController->refreshTokensSavedChip();
}

// The claimed snapshots go only once the save wrote (ANTS-7015).
void MainWindow::foldDeadPeers(bool configChanged) {
    const QString peerDir = TokenUsageEngine::peerSnapshotDir();
    TokenUsageEngine::PeerUsage dead;
    QList<int> locks;
    TokenUsageEngine::readPeerSnapshots(peerDir, true, &dead, &locks);
    const Config beforePeers = m_config;
    if (foldClaimedPeersIntoConfig(dead)) configChanged = true;
    const bool saved = !configChanged || m_config.save();
    settleClaimedPeers(saved, beforePeers, peerDir, dead, locks);
}

// ANTS-7015 — the claimed snapshots go only once a save holds their fold.
// Otherwise the fold's three values go back to `before` and the claims are
// returned, so a later fold counts them once.
void MainWindow::settleClaimedPeers(bool saved, const Config &before,
                                    const QString &peerDir,
                                    const TokenUsageEngine::PeerUsage &dead,
                                    const QList<int> &locks) {
    if (saved) {
        TokenUsageEngine::releaseClaimed(peerDir, dead, locks);
        // ANTS-7346 — the pill's cached peer totals still count these.
        if (m_claudeStatusBarController && dead.sessions > 0)
            m_claudeStatusBarController->markPeerUsageStale();
        return;
    }
    m_config.setClaudeTokensSavedMonthly(before.claudeTokensSavedMonthly());
    m_config.setClaudeTokensSavedLifetime(before.claudeTokensSavedLifetime());
    m_config.setClaudeTokensSavedByProject(before.claudeTokensSavedByProject());
    TokenUsageEngine::returnClaimed(peerDir, dead, locks);
}

bool MainWindow::foldClaimedPeersIntoConfig(const TokenUsageEngine::PeerUsage &dead) {
    if (dead.sessions == 0) return false;
    QJsonObject monthly = m_config.claudeTokensSavedMonthly();
    qint64 lifetime = m_config.claudeTokensSavedLifetime();
    QJsonObject byProject = m_config.claudeTokensSavedByProject();
    if (!TokenUsageEngine::foldPeerUsage(
            dead, monthly, lifetime, byProject,
            QDate::currentDate().toString(QStringLiteral("yyyy-MM")),
            QDateTime::currentDateTime().toString(Qt::ISODate)))
        return false;
    m_config.setClaudeTokensSavedMonthly(monthly);
    m_config.setClaudeTokensSavedLifetime(lifetime);
    m_config.setClaudeTokensSavedByProject(byProject);
    if (m_config.claudeTokensSavedSince().isEmpty())
        m_config.setClaudeTokensSavedSince(QDate::currentDate().toString(Qt::ISODate));
    return true;
}

// ANTS-3572 — assemble the tokens-saved summary for the token_usage MCP verb.
// Each period = stored + live session; monthly[] is the folded buckets only,
// recent-first. Reads the same single ClaudeIntegration the verb's `ci` points
// at, so verb numbers are mutually consistent (INV-1).
TokenSavingsSummary MainWindow::tokenSavingsSummary(
        const TokenUsageEngine::PeerUsage &peers) const {
    TokenSavingsSummary out;
    // ANTS-5311 — the live session is the terminal's own plus every ants-mcpd
    // snapshot not yet folded, each derived per snapshot.
    const qint64 session = (m_claudeIntegration
        ? m_claudeIntegration->tokenUsageReport(false).totalSaved : 0) + peers.savedTokens;
    const QJsonObject monthly = m_config.claudeTokensSavedMonthly();
    const QString curMonth = QDate::currentDate().toString("yyyy-MM");
    const QString curYear  = QDate::currentDate().toString("yyyy");
    out.month    = static_cast<qint64>(monthly.value(curMonth).toDouble(0)) + session;
    out.ytd      = TokenUsageEngine::sumYear(monthly, curYear) + session;
    out.lifetime = m_config.claudeTokensSavedLifetime() + session;
    // Recent-first: QJsonObject::keys() is ascending, so reverse-iterate.
    const QStringList keys = monthly.keys();
    for (auto it = keys.crbegin(); it != keys.crend(); ++it) {
        QJsonObject e;
        e["month"] = *it;
        e["saved"] = monthly.value(*it).toDouble(0);
        out.monthly.append(e);
    }
    return out;
}

// --- Status bar ---

// ANTS-4273 — extracted from the OSC 9/777 lambda when ants.notify() became a
// second caller, rather than copying it. The focus gate is deliberately NOT in
// here: the terminal path suppresses a notification while the window is
// focused, and an explicit ants.notify() call from a plugin is an intentional
// act that PLUGINS.md documents no gate for.
bool MainWindow::showDesktopNotification(const QString &title, const QString &body) {
    const QString shown = title.isEmpty() ? QStringLiteral("Ants Terminal") : title;
    auto *tray = QSystemTrayIcon::isSystemTrayAvailable()
        ? findChild<QSystemTrayIcon *>() : nullptr;
    if (tray) {
        tray->showMessage(shown, body);
        return true;
    }
    // ANTS-6636 — both strings come from the PTY or a plugin: `--` keeps a
    // leading `-` from reading as an option, and the body is escaped because
    // notification servers render markup in it.
    return QProcess::startDetached(QStringLiteral("notify-send"),
                                   {QStringLiteral("--"), shown, body.toHtmlEscaped()});
}

void MainWindow::showStatusMessage(const QString &msg, int timeoutMs) {
    // Load-bearing: applyTheme() and newTab() run in the constructor before
    // the label exists, and both can post a status message.
    if (!m_statusMessage) return;
    m_statusMessage->setFullText(msg);
    if (m_statusMessageTimer) m_statusMessageTimer->stop();
    // Negative sentinel = use configured default (user spec 2026-04-18:
    // "Should have a timeout that can be adjusted in the settings but
    // with a default of 5 seconds").
    if (timeoutMs < 0) timeoutMs = m_config.notificationTimeoutMs();
    if (timeoutMs > 0) {
        if (!m_statusMessageTimer) {
            m_statusMessageTimer = new QTimer(this);
            m_statusMessageTimer->setSingleShot(true);
            connect(m_statusMessageTimer, &QTimer::timeout, this, &MainWindow::clearStatusMessage);
        }
        m_statusMessageTimer->start(timeoutMs);
    }
}

void MainWindow::showPluginStatus(const QString &msg, int timeoutMs) {
    if (!m_statusMessage) {
        m_pendingPluginStatus   = msg;
        m_pendingPluginStatusMs = timeoutMs;
        return;
    }
    showStatusMessage(msg, timeoutMs);
}

void MainWindow::clearStatusMessage() {
    if (m_statusMessage) m_statusMessage->setFullText(QString());
    if (m_statusMessageTimer) m_statusMessageTimer->stop();
}

void MainWindow::refreshStatusBarForActiveTab() {
    // Single per-tab refresh point. Every status-bar widget falls into
    // exactly one of three lifecycle categories:
    //
    //   A. State widgets (branch chip, process, Claude status, Review
    //      Changes button). Always re-computed from the new active
    //      tab's terminal. If the info is absent for this tab, the
    //      widget hides — it never carries data from the previous tab.
    //
    //   B. Transient notifications (m_statusMessage). The transient
    //      message belongs to the tab it was fired on; switching tabs
    //      cancels it. (Users explicitly requested this on 2026-04-18.)
    //
    //   C. Event-tied widgets (Add-to-allowlist button, transient
    //      Claude error label). Visible only while the originating
    //      event is live on its tab. Tab switch destroys them — the
    //      next permission prompt will re-create a fresh instance
    //      against whichever tab is then active.
    //
    // Called from onTabChanged only; a file change or a finished probe
    // does not come through here. Cheap: just reads cached values and
    // schedules the async git probe.
    auto *t = focusedTerminal();
    // Category B: always cancel transient notifications on tab switch.
    clearStatusMessage();

    // Category C: event-tied widgets die on tab switch.
    if (m_claudeStatusBarController) m_claudeStatusBarController->clearError();
    // ANTS-1852 — tear down the permission-prompt anchors, but keep a
    // background tab's still-pending anchor alive (hidden) so its retraction
    // wiring survives to clear the dot if that prompt resolves while another
    // tab is focused. The focused tab's anchor is still destroyed and rebuilt
    // fresh by maybeShowPromptForActiveTab below. Replaces the old blanket
    // findChildren->deleteLater. `t` is the tab being switched to (null
    // mid-teardown → delete everything).
    if (m_claudeStatusBarController)
        m_claudeStatusBarController->clearPromptAnchorsForTabSwitch(
            t ? t->shellPid() : 0);
    if (m_claudeStatusBarController)
        m_claudeStatusBarController->setPromptActive(false);

    // No active terminal (last tab closed, mid-teardown) — clear every
    // Category A widget so the bar doesn't show stale data.
    if (!t) {
        updateStatusBar();  // with no terminal: clears the chip and process
        if (m_claudeIntegration)
            m_claudeIntegration->setShellPid(0);
        // ANTS-1146 — single atomic reset covers the five state
        // booleans, three widget hides, and bg-tasks transcript path
        // clear that this block used to enumerate inline.
        // ANTS-1219-INV-4: tab-change call site for resetForTabSwitch.
        // Removing this re-introduces cross-tab task bleed (old tab's
        // path stays bound after switch).
        if (m_claudeStatusBarController)
            m_claudeStatusBarController->resetForTabSwitch();
        if (m_roadmapBtn) m_roadmapBtn->hide();
        m_roadmapPath.clear();
        if (m_fileMapBtn) m_fileMapBtn->hide();
        hideRepoBadges();
        if (m_claudeStatusBarController) {  // ANTS-3579 — no tab → hide the pill
            m_claudeStatusBarController->refreshTokensSavedChip();
            m_claudeStatusBarController->refreshMailChip();   // ANTS-5620
            m_claudeStatusBarController->refreshCacheChip();  // ANTS-7206
        }
        return;
    }

    // Category A: re-probe state widgets against the new tab.
    //   - updateStatusBar() handles branch chip + process name
    //     synchronously (both are cheap file reads).
    //   - setShellPid() kicks Claude Integration to re-detect Claude
    //     under this tab's shell; it emits stateChanged signals that
    //     flow into the controller via the existing connection. State
    //     is CLEARED inside setShellPid when the PID changes, so the
    //     label never carries over from the previous tab. See
    //     ClaudeIntegration::setShellPid.
    //   - refreshReviewButton() spawns an async `git status` probe;
    //     the button is hidden immediately and revealed only when the
    //     probe confirms the new tab's cwd is a git repo.
    if (m_claudeIntegration)
        m_claudeIntegration->setShellPid(t->shellPid());
    // ANTS-5747 — setShellPid drops the meter's reading, and the tail it
    // re-reads may hold no usage. The tracker kept this tab's last reading,
    // so the meter shows it at once instead of waiting for Claude's next
    // reply.
    if (m_claudeIntegration && m_claudeTabTracker &&
        m_claudeIntegration->contextTokens() <= 0) {
        const ClaudeTabTracker::ShellState st =
            m_claudeTabTracker->shellState(t->shellPid());
        m_claudeIntegration->seedContextReading(st.contextTokens, st.contextEstimated);
    }
    // Plan / auditing flags are derived from the transcript and will
    // be refreshed by the next ClaudeIntegration stateChanged signal,
    // but clear them now so the wrong-tab's flags don't briefly show
    // until that signal arrives.
    if (m_claudeStatusBarController) {
        m_claudeStatusBarController->setPlanMode(false);
        m_claudeStatusBarController->setAuditing(false);
    }
    updateStatusBar();
    refreshReviewButton();
    if (m_claudeStatusBarController)
        m_claudeStatusBarController->refreshBgTasksButton();
    refreshRoadmapButton();
    refreshFileMapButton();
    refreshRepoVisibility();
    // ANTS-3579 (INV-7) — re-scope the tokens-saved pill to the new tab's
    // project, so a tab switch shows that project's savings with no MCP call.
    if (m_claudeStatusBarController) {
        m_claudeStatusBarController->refreshTokensSavedChip();
        // ANTS-5620 — and the unread-mail chip for the new tab's project.
        m_claudeStatusBarController->refreshMailChip();
        // ANTS-7206 — and the cache countdown for the new tab's session.
        m_claudeStatusBarController->refreshCacheChip();
    }

    // ANTS-1851 — if the tab we just switched TO owns a still-pending
    // permission prompt, re-paint its bottom-bar buttons (the
    // Category-C teardown above removed the previous tab's). Runs last so
    // it paints over the cleared message slot, not under it.
    if (m_claudeStatusBarController)
        m_claudeStatusBarController->maybeShowPromptForActiveTab(t->shellPid());
}

void MainWindow::updateStatusBar() {
    if (!m_statusGitBranch || !m_statusProcess)
        return;

    // No active terminal (the last tab closed) leaves the branch and the
    // process empty, so both widgets clear and nothing bleeds from the old tab.
    auto *t = focusedTerminal();

    // Git branch (read .git/HEAD). Cached per-cwd for 5 seconds — the poll
    // timer runs every 2s, and walking the directory tree + reading HEAD
    // synchronously can stutter the UI on network mounts or deep trees.
    QString fullCwd = t ? t->shellCwd() : QString();
    QString gitBranch;
    if (!fullCwd.isEmpty()) {
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        if (fullCwd == m_gitCacheCwd && now - m_gitCacheMs < 5000) {
            gitBranch = m_gitCacheBranch;
        } else {
            gitBranch = GitRepo::branchOf(fullCwd);   // ANTS-6187
            m_gitCacheCwd = std::move(fullCwd);
            m_gitCacheBranch = gitBranch;
            m_gitCacheMs = now;
        }
    }
    if (!gitBranch.isEmpty()) {
        m_statusGitBranch->setText(" " + gitBranch);
        // ANTS-1147 — cache-and-compare guard. Pre-1147 this path
        // re-applied the chip stylesheet on every 2-s tick even when
        // neither theme nor primary-branch flag had changed. Now we
        // compute the QSS via the helper, compare against the cached
        // string, and only call setStyleSheet when it differs. The
        // string itself encodes the (theme × primary × margin) triple
        // so a single string-compare is sufficient. m_lastBranchChipValid
        // covers the first-tick case where the cache is uninitialised.
        const Theme &chipTheme = displayTheme();
        const QString newQss = themedstylesheet::buildChipStylesheet(
            chipTheme, branchchip::chipColour(chipTheme, gitBranch),
            /*leftMarginPx=*/4);
        if (!m_lastBranchChipValid || newQss != m_lastBranchChipQss) {
            m_statusGitBranch->setStyleSheet(newQss);
            m_lastBranchChipQss = newQss;
            m_lastBranchChipValid = true;
        }
        m_statusGitBranch->show();
        if (m_statusGitSep) m_statusGitSep->show();
    } else {
        m_statusGitBranch->clear();
        m_statusGitBranch->hide();
        if (m_statusGitSep) m_statusGitSep->hide();
    }

    // Foreground process
    const QString proc = t ? t->foregroundProcess() : QString();
    if (!proc.isEmpty()) {
        m_statusProcess->setText(proc);
        m_statusProcess->show();
    } else {
        m_statusProcess->clear();
        m_statusProcess->hide();
    }

    // Auto-profile switching (check rules periodically)
    checkAutoProfileRules(t);  // returns at once with no terminal
}

// --- Tab label customization ---

void MainWindow::updateTabTitles() {
    QString format = m_config.tabTitleFormat();
    if (format == "title") return; // Default shell title behavior, handled by signal

    for (int i = 0; i < m_tabWidget->count(); ++i) {
        QWidget *w = m_tabWidget->widget(i);
        // rc_protocol set-title pin wins over the format-driven label.
        // Same guard as the titleChanged signal handler.
        if (m_tabTitlePins.contains(w)) continue;
        auto *t = activeTerminalInTab(w);
        // ANTS-5225 — a sleeping tab keeps its saved title until it wakes.
        if (!t || m_sleepingTabs.contains(t)) continue;

        QString label;
        if (format == "cwd") {
            QString cwd = t->shellCwd();
            if (!cwd.isEmpty()) {
                QFileInfo fi(cwd);
                label = fi.fileName();
            }
        } else if (format == "process") {
            label = t->foregroundProcess();
        } else if (format == "cwd-process") {
            QString cwd = t->shellCwd();
            QString proc = t->foregroundProcess();
            if (!cwd.isEmpty()) {
                QFileInfo fi(cwd);
                label = fi.fileName();
            }
            if (!proc.isEmpty()) {
                if (!label.isEmpty()) label += " - ";
                label += proc;
            }
        }

        if (label.isEmpty()) label = "Shell";
        setTabLabel(i, label);
    }
}

void MainWindow::setTabLabel(int index, const QString &full) {
    QWidget *w = m_tabWidget->widget(index);
    if (!w) return;
    const QString shown = full.length() > 30 ? full.left(27) + "..." : full;
    if (m_tabFullTitles.value(w) == full && m_tabWidget->tabText(index) == shown)
        return;  // the 2 s tick rewrites unchanged labels; skip the refresh
    m_tabFullTitles[w] = full;
    m_tabWidget->setTabText(index, shown);
    scheduleTabListRefresh();
}

// --- Broadcast input ---
// Handled in connectTerminal via sendToPty forwarding

// --- Trigger handler ---

void MainWindow::onTriggerFired(const QString &pattern, const QString &actionType,
                                 const QString &actionValue) {
    if (actionType == "notify") {
        const QString what = actionValue.isEmpty() ? QStringLiteral("Trigger matched") : actionValue;
        const QString text = QStringLiteral("Pattern '%1' matched: %2").arg(pattern, what);
        // No tray icon and no notify-send: the status bar still says it.
        if (!showDesktopNotification(QStringLiteral("Terminal Trigger"), text))
            showStatusMessage(text);
    } else if (actionType == "sound" || actionType == "bell") {
        QApplication::beep();
    } else if (actionType == "command") {
        if (!actionValue.isEmpty()) {
            QProcess::startDetached("/bin/sh", {"-c", actionValue});
        }
    } else if (actionType == "inject") {
        // Inject text into the PTY whose output matched — never the focused
        // one, which may be another tab (a Claude session) when the match
        // came from a background tab. \n / \r in the action value pass
        // through verbatim so a "yes\n" rule can auto-answer a prompt —
        // caller's responsibility to scope this with a tight regex.
        if (auto *t = qobject_cast<TerminalWidget *>(sender())) {
            t->sendToPty(actionValue.toUtf8());
        }
    }
    showStatusMessage(QString("Trigger: '%1' matched").arg(pattern), 3000);
}

// --- Diff Viewer ---

void MainWindow::refreshReviewButton() {
    QPushButton *reviewBtn = m_claudeStatusBarController
        ? m_claudeStatusBarController->reviewButton() : nullptr;
    if (!reviewBtn) return;

    auto *t = focusedTerminal();
    if (!t) {
        // No active terminal — button has nothing to review against.
        reviewBtn->hide();
        return;
    }

    const QString cwd = t->shellCwd();
    if (cwd.isEmpty()) {
        reviewBtn->hide();
        return;
    }

    // ANTS-1013 indie-review-2026-04-27: skip the spawn if a previous
    // probe is still alive. The 2 s status timer races against any
    // probe that takes longer than 2 s (cold-cache git status on a
    // big repo, NFS-mounted cwd, etc.); without this guard each tick
    // accumulated processes.
    if (m_reviewProbeInFlight) {
        // ANTS-5080 — the running probe is for another cwd, and its result
        // will not be shown here, so do not leave that tab's state on screen.
        if (m_reviewProbeCwd != cwd) reviewBtn->hide();
        return;
    }

    // Policy (user spec 2026-04-18):
    //   - Not a git repo                      → hide entirely
    //   - Git repo, clean AND in-sync upstream → visible-but-DISABLED
    //     (shows the user "this tab tracks a repo" without advertising
    //     an action there isn't anything to review). The global
    //     hover-gate CSS rule lives in themedstylesheet::buildAppStylesheet
    //     (post-ANTS-1147; pre-1147 it was inlined here in applyTheme)
    //     and prevents the disabled button from misleadingly lighting
    //     up on hover.
    //   - Git repo with dirty worktree OR unpushed commits OR no
    //     upstream-but-dirty → visible-AND-enabled, clickable.
    //
    // One-shot composite probe: `git status --porcelain=v1 -b`. Output
    // shape:
    //   ## <branch>...<remote>/<branch> [ahead N, behind M]
    //   M  changed-file
    //   ?? untracked-file
    // The branch header always appears (even on clean repos). Dirty
    // iff any non-header line is present. Ahead iff header carries
    // `ahead`. Combines two probes into one subprocess — cheaper than
    // the previous `git diff --quiet HEAD` which only caught worktree
    // delta and missed unpushed commits.
    auto *proc = new QProcess(this);
    proc->setWorkingDirectory(cwd);
    // ANTS-4999 — a plain status may take .git/index.lock to refresh the
    // index, and on a 2 s timer that makes the user's git commit fail.
    proc->setProcessEnvironment(GitWrap::readOnlyEnvironment());
    proc->setProgram("git");
    proc->setArguments({"status", "--porcelain=v1", "-b"});

    QPointer<QPushButton> btn = reviewBtn;
    QPointer<QProcess> guard = proc;
    QPointer<MainWindow> self(this);
    m_reviewProbeInFlight = true;
    m_reviewProbeCwd = cwd;
    // ANTS-5080 — apply the result only to the tab it was probed for.
    const auto probedTabIsCurrent = [self, cwd]() {
        TerminalWidget *now = self ? self->focusedTerminal() : nullptr;
        return now && now->shellCwd() == cwd;
    };
    connect(proc, &QProcess::finished, this,
            [btn, guard, self, probedTabIsCurrent](int exitCode,
                                                   QProcess::ExitStatus status) {
        const bool stillCurrent = probedTabIsCurrent();
        if (btn && stillCurrent) {
            if (status != QProcess::NormalExit || exitCode != 0) {
                btn->hide();           // not a git repo (128), git crash or error
            } else {
                const QByteArray raw = guard ? guard->readAllStandardOutput()
                                              : QByteArray();
                // ANTS-1874 — untracked files now count as reviewable.
                // The prior `?? ` carve-out (2026-05-08) is obsolete since
                // ANTS-1886 renders new files in the diff viewer; predicate
                // extracted to ants::parseReviewPorcelain for unit coverage.
                const ants::ReviewButtonState rs = ants::parseReviewPorcelain(raw);
                btn->setEnabled(rs.dirty || rs.ahead);
                btn->show();
            }
        }
        if (auto *p = self.data()) p->m_reviewProbeInFlight = false;
        if (guard) guard->deleteLater();
    });
    connect(proc, &QProcess::errorOccurred, this,
            [btn, guard, self, probedTabIsCurrent](QProcess::ProcessError) {
        if (btn && probedTabIsCurrent()) btn->hide();  // ANTS-6636
        if (auto *p = self.data()) p->m_reviewProbeInFlight = false;
        if (guard) guard->deleteLater();
    });
    HostExec::start(*proc);
    // ANTS-5080 — a git status that never exits must not hold the flag for
    // the rest of the session. kill() delivers finished, which clears it.
    QTimer::singleShot(10000, proc, [guard]() {
        if (guard && guard->state() != QProcess::NotRunning) guard->kill();
    });
}

void MainWindow::showBgTasksDialog() {
    ClaudeBgTaskTracker *tracker = m_claudeStatusBarController
        ? m_claudeStatusBarController->bgTasksTracker() : nullptr;
    if (!tracker) return;
    showStatusMessage(QStringLiteral("Background Tasks: opening…"), 1500);
    // Re-target the tracker before opening so the dialog reflects the
    // active tab's session, not whatever the tracker last saw.
    m_claudeStatusBarController->refreshBgTasksButton();
    auto *dlg = new ClaudeBgTasksDialog(tracker, m_currentTheme, this);
    dlg->show();
    dlg->raise();
    dlg->activateWindow();
}

void MainWindow::showClaudePermissions(TerminalWidget *terminal) {
    const QString transcript = m_claudeStatusBarController
        ? m_claudeStatusBarController->sessionPathOf(terminal) : QString();
    if (transcript.isEmpty()) {
        showStatusMessage(QStringLiteral("There is no Claude chat in this tab"), 4000);
        return;
    }
    auto *dlg = new ClaudePermissionsDialog(transcript, m_currentTheme, this);
    dlg->setAttribute(Qt::WA_DeleteOnClose);
    dlg->show();
    dlg->raise();
    dlg->activateWindow();
}

void MainWindow::showTaskListDialog() {
    ClaudeTaskListTracker *tracker = m_claudeStatusBarController
        ? m_claudeStatusBarController->tasksTracker() : nullptr;
    if (!tracker) return;
    showStatusMessage(QStringLiteral("Task List: opening…"), 1500);
    // Re-target the tracker before opening so the dialog reflects
    // the focused tab's session, mirroring showBgTasksDialog.
    m_claudeStatusBarController->refreshTasksButton();
    auto *dlg = new ClaudeTaskListDialog(tracker, m_currentTheme, this);
    dlg->show();
    dlg->raise();
    dlg->activateWindow();
}

void MainWindow::refreshRoadmapButton() {
    if (!m_roadmapBtn) return;
    auto *t = focusedTerminal();
    if (!t) {
        m_roadmapBtn->hide();
        m_roadmapPath.clear();
        return;
    }
    const QString cwd = t->shellCwd();
    if (cwd.isEmpty()) {
        m_roadmapBtn->hide();
        m_roadmapPath.clear();
        return;
    }
    // ANTS-5667 — the same finder roadmap_query uses, so the button shows
    // exactly where the verbs find a roadmap: a project subfolder, a
    // `roadmap` key, and an outer folder's `repo_root`. It replaces a
    // copy of the candidate list (ANTS-1459) that drifted from it. Still a
    // fixed set of stat calls per tick, never a directory listing
    // (ANTS-1137).
    const QString canonical = QFileInfo(cwd).canonicalFilePath();
    const QString found = canonical.isEmpty()
        ? QString() : RemoteControl::roadmapFileFor(canonical);
    if (found.isEmpty()) {
        m_roadmapBtn->hide();
        m_roadmapPath.clear();
        return;
    }
    m_roadmapPath = found;
    m_roadmapBtn->show();
}

void MainWindow::showRoadmapDialog() {
    if (m_roadmapPath.isEmpty()) {
        // Defensive: refresh once in case the click came in on a stale
        // path. If still empty, nothing to show.
        refreshRoadmapButton();
        if (m_roadmapPath.isEmpty()) return;
    }
    showStatusMessage(QStringLiteral("Roadmap: opening…"), 1500);
    auto *dlg = new RoadmapDialog(m_roadmapPath, m_currentTheme,
                                  this, &m_config);
    dlg->setAttribute(Qt::WA_DeleteOnClose);
    dlg->show();
    dlg->raise();
    dlg->activateWindow();
}

void MainWindow::restartForUpdate() {
    static bool hooked = false;
    if (!hooked) {
        hooked = true;
        connect(qApp, &QCoreApplication::aboutToQuit, qApp, [] {
            if (!g_relaunchOnQuit) return;
            const SelfUpdate::Relaunch r = SelfUpdate::relaunchCommand(
                QCoreApplication::applicationPid(), qEnvironmentVariable("APPIMAGE"),
                QProcessEnvironment::systemEnvironment());
            QProcess p;
            p.setProgram(r.program);
            p.setArguments(r.arguments);
            p.setProcessEnvironment(r.environment);
            p.startDetached();
        });
    }
    g_relaunchOnQuit = true;
    // The normal close path, so each window saves its session. A window may
    // still ask about running programs; its Cancel clears the flag.
    QApplication::closeAllWindows();
}

void MainWindow::openTurnUndo(const TerminalWidget *pane, const QString &folder) {
    if (folder.isEmpty()) {
        showStatusMessage(tr("Go Back: this tab has no project folder"), 4000);
        return;
    }
    const QString transcript =
        pane && m_claudeTabTracker ? m_claudeTabTracker->transcriptPath(pane->shellPid()) : QString();
    (new TurnUndoDialog(folder, transcript, m_currentTheme, this))->show();
}

void MainWindow::showDiffViewer() {
    // Thin entry-point. Dialog body lives in diffviewer.{cpp,h}
    // (carved out in 0.7.73 / ANTS-1145). MainWindow keeps the
    // contextual responsibilities: status message, focused-terminal
    // lookup, "Review Changes" button gating, and post-close
    // refresh of the button's enabled state.
    showStatusMessage(QStringLiteral("Review Changes: opening…"), 1500);

    auto *t = focusedTerminal();
    if (!t) {
        showStatusMessage("Review Changes: no active terminal", 4000);
        return;
    }
    QString cwd = t->shellCwd();
    if (cwd.isEmpty()) {
        showStatusMessage("Review Changes: could not determine working directory "
                          "(shell may not be running yet)", 4000);
        return;
    }

    // Block re-entry via the button. Re-enable when the dialog is
    // destroyed (WA_DeleteOnClose → destroyed signal fires after
    // the widget tears down). Using destroyed() rather than
    // finished()/closeEvent lets us catch all close paths —
    // window-manager X button, Escape, Alt-F4, Close button —
    // without having to wire each one individually.
    QPushButton *reviewBtn = m_claudeStatusBarController
        ? m_claudeStatusBarController->reviewButton() : nullptr;
    if (reviewBtn) reviewBtn->setEnabled(false);
    QPointer<QPushButton> reviewBtnGuard(reviewBtn);

    // ANTS-6806 — the roadmap names the dialog's "Work in progress" lines;
    // the same finder the Roadmap button uses.
    const QString canonical = QFileInfo(cwd).canonicalFilePath();
    const QString roadmapPath = canonical.isEmpty()
        ? QString() : RemoteControl::roadmapFileFor(canonical);
    QDialog *dialog = diffviewer::show(this, cwd, m_currentTheme, roadmapPath,
        [this, pane = QPointer<TerminalWidget>(t)](const QList<diffcomments::Comment> &comments) {
            return giveComments(pane, comments);
        }, [this, pane = QPointer<TerminalWidget>(t)] {
            return pane && m_claudeTabTracker ? m_claudeTabTracker->transcriptPath(pane->shellPid()) : QString();
        }, &m_config, [this, cwd, pane = QPointer<TerminalWidget>(t)] { openTurnUndo(pane, cwd); });

    connect(dialog, &QObject::destroyed, this, [this, reviewBtnGuard]() {
        if (reviewBtnGuard) {
            reviewBtnGuard->setEnabled(true);
        }
        // Re-run refreshReviewButton so the enabled state reflects
        // the current git state (may have flipped during the time
        // the dialog was open).
        refreshReviewButton();
    });
}


// --- Hot-Reload Configuration ---

// Everything a changed setting needs re-applied, whichever way it changed:
// Apply in the Settings dialog, or a hand edit of config.json. The theme is
// the caller's, because the two decide differently when to apply it.
void MainWindow::reapplyConfig() {
    m_sessionManagerAction->setShortcut(QKeySequence(m_config.keybinding("session_manager")));
    // The MCP response settings (ANTS-2085 terse default, ANTS-3550 hint
    // latch, ANTS-2094 result offload).
    mcp::setTerseDefault(m_config.claudeMcpTerseResponses());
    mcp::setHintLatchEnabled(m_config.claudeMcpHintLatch());
    mcp::setOffloadConfig(m_config.claudeMcpOffloadLargeResults(),
                          m_config.claudeMcpOffloadThresholdBytes(),
                          m_config.claudeMcpOffloadHeadBytes());
    // The Context meter's window, which a chat's own size overrules.
    if (m_claudeStatusBarController) m_claudeStatusBarController->refreshCacheChip();

    applyFontSizeToAll(m_config.fontSize());
    // ANTS-6654 — applyConfigToTerminal sets the font family and then the
    // per-style families; a second setFontFamily after it reset those.
    for (auto *t : liveTerminals()) {
        applyConfigToTerminal(t);
        t->setHighlightRules(m_config.highlightRules());
        t->setTriggerRules(m_config.triggerRules());
    }

    // Per-tab Claude glyph toggle lives in the paint-provider closure —
    // repaint so the toggle change takes effect on the next frame.
    // Also clear every tab tooltip so a stale "Claude: thinking…"
    // doesn't linger on a tab after the user turned the feature off.
    if (m_coloredTabBar) m_coloredTabBar->update();
    if (m_tabWidget && !m_config.claudeTabStatusIndicator()) {
        for (int i = 0; i < m_tabWidget->count(); ++i)
            m_tabWidget->setTabToolTip(i, QString());
    }

    // Quake mode turns on live, hotkey included (ANTS-1738).
    if (m_config.quakeMode() && !m_quakeMode) {
        setupQuakeMode();
        wireQuakeHotkey();
    }

    applyTabListPanelConfig();  // ANTS-5645
    applyClaudePanelConfig();
    applyFixedWindowSize(false);  // ANTS-6742 — only if the size changed

    // ANTS-7047 — turning automatic light/dark switching on, or changing the
    // Dark or Light theme while it is on, applies now, not at the next system
    // change. Nothing else runs it here, so a config.json edit of another
    // setting keeps an auto-profile's unsaved theme on screen.
    if (autoThemes() != m_autoThemesSeen) onSystemColorSchemeChanged();

    m_menuBar->setAccessKeys(m_config.menuAccessKeys());  // ANTS-6813

#ifdef ANTS_LUA_PLUGINS
    // Load and unload the plugins just turned on or off, then let plugins
    // react to settings changes. The payload is empty: a
    // plugin reads what it needs through ants.settings.get.
    if (m_pluginManager) {
        m_pluginManager->applyLists(m_config.enabledPlugins(), m_config.disabledPlugins());
        m_pluginManager->fireEvent(PluginEvent::WindowConfigReloaded, QString());
    }
#endif

    // ANTS-1901 — the master MCP toggle, live. Off is honoured at once:
    // the dispatcher refuses every verb and the orientation hook is
    // removed. The socket is bound only at launch (setupClaudeMcpProviders),
    // so turning the switch back on takes effect on the next start.
    if (m_claudeIntegration)
        m_claudeIntegration->setMcpEnabled(m_config.claudeMcpEnabled());
    if (!m_config.claudeMcpEnabled())
        ants::mcp_orientation::uninstall();

    syncClaudeSessionListener();
}

void MainWindow::syncClaudeSessionListener() {
    if (m_claudeSessionRequests)
        m_claudeSessionRequests->setListening(m_config.claudeReplyPagesEnabled());
}

void MainWindow::showPluginSwitchResult(bool, const QString &text) {
    if (!m_settingsDialog && !text.isEmpty()) showStatusMessage(text);
}

void MainWindow::dropSettingsDialog() {
    m_settingsDialogStale = false;
    m_settingsDialog->deleteLater();
    m_settingsDialog = nullptr;
}

void MainWindow::retireSettingsDialog() {
    if (m_settingsDialog && !m_settingsDialog->isVisible()) dropSettingsDialog();
    else m_settingsDialogStale = m_settingsDialog != nullptr;
}

void MainWindow::onConfigFileChanged(const QString &path) {
    // Re-entrancy guard. The 0.7.31 attempt at loop prevention was
    // m_configWatcher->blockSignals(true/false) bracketing this slot, but
    // that doesn't work: any save() call inside the reload path (e.g.
    // applyTheme -> setTheme -> save) writes config.json synchronously,
    // which queues a kernel inotify event. Qt only reads that event after
    // this slot returns — by which time blockSignals(false) has already
    // run, so the next fileChanged sails through and re-enters the slot
    // in an infinite loop (status bar sticks at "Config reloaded from
    // disk", the cached settings dialog is repeatedly deleteLater'd, and
    // any other showStatusMessage call gets stomped within milliseconds).
    //
    // Two-layer fix:
    //   1. Setters compare-then-write (Config::setTheme et al.) so a
    //      reload that doesn't change values writes nothing. Primary fix.
    //   2. This re-entrancy flag with deferred clear, in case a future
    //      setter forgets to be idempotent. Defense-in-depth.
    if (m_inConfigReload) return;
    m_inConfigReload = true;

    // Re-add the watch (QFileSystemWatcher drops the watch after some changes)
    if (!m_configWatcher->files().contains(path))
        m_configWatcher->addPath(path);

    // Self-write short-circuit. The Settings dialog (and other in-app
    // writers) mutate THIS same Config object and save() to disk, which
    // trips this very watcher. Hot-reload + dialog teardown is only
    // correct for a genuine EXTERNAL hand-edit. If the bytes on disk are
    // identical to what we last wrote, this event is our own echo — skip
    // the reload, the cached-dialog teardown, and the "Config reloaded"
    // toast (ANTS-1981). A real external edit differs in bytes and falls
    // through, and so does a save of ours that took one in (ANTS-8090).
    {
        QFile cf(path);
        if (cf.open(QIODevice::ReadOnly)) {
            if (m_config.isAppliedOwnWrite(cf.readAll())) {
                QTimer::singleShot(0, this, [this]() { m_inConfigReload = false; });
                return;
            }
        }
    }

    // Reload config from disk
    const QString savedTheme = m_config.theme();
    if (!m_config.reload()) {
        showStatusMessage("config.json has a mistake in it, so nothing was changed. "
                          "Fix the file and save it again.", 10000);
        // Cleared now: nothing was saved here, and an editor that empties the
        // file first sends its real change right behind this event.
        m_inConfigReload = false;
        return;
    }

    // The cached Settings dialog was constructed with `&m_config` and
    // populated its widgets from the then-current values. `m_config`'s
    // address is stable (value member), but its *contents* just got
    // replaced wholesale — the dialog's widget state is now stale, and
    // some tabs cache pre-edit values on sub-widgets that don't re-read
    // the Config pointer on every paint. Dropping the cached instance
    // forces a fresh construction on the next Preferences... open, which
    // re-reads every field from the live m_config. One the user has open stays,
    // since another window's save lands here too, and is dropped when it
    // closes: its Apply saves only what was changed in it (ANTS-8090).
    retireSettingsDialog();

    // Re-apply all settings. applyTheme is skipped when the value didn't
    // change because applyTheme rewrites the QSS, restyles every widget,
    // and (via setTheme) used to write the config back — which is what
    // started the inotify loop in the first place. The setter is now
    // idempotent, but skipping the whole applyTheme call is also cheaper
    // when the reload is just a window-geometry tick or similar.
    // ANTS-6489 — only a changed saved theme is applied, so a hand edit of
    // another setting keeps an auto-profile's unsaved theme on screen.
    const QString newTheme = m_config.theme();
    if (newTheme != savedTheme && (newTheme != m_currentTheme || m_themePreview)) applyTheme(newTheme);
    reapplyConfig();
    m_sessionManager->applyConfig(m_config);

    showStatusMessage("Config reloaded from disk", 3000);

    // Clear the re-entrancy flag on the next event-loop tick rather than
    // immediately. Any inotify event queued by a save() inside this slot
    // is read by Qt as soon as control returns to the loop; deferring the
    // clear by 0 ms (singleShot) ensures we drop *that* re-entry, not the
    // user's next genuine external edit.
    QTimer::singleShot(0, this, [this]() { m_inConfigReload = false; });
}

// --- Dark/Light Mode Auto-Switching ---

QStringList MainWindow::autoThemes() const {
    if (!m_config.autoColorScheme()) return {};
    return {m_config.darkTheme(), m_config.lightTheme()};
}

void MainWindow::onSystemColorSchemeChanged() {
    m_autoThemesSeen = autoThemes();
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
    if (!m_config.autoColorScheme()) return;

    Qt::ColorScheme scheme = QGuiApplication::styleHints()->colorScheme();
    QString themeName;
    if (scheme == Qt::ColorScheme::Light)
        themeName = m_config.lightTheme();
    else
        themeName = m_config.darkTheme();

    if (!themeName.isEmpty() && (themeName != m_currentTheme || m_themePreview)) {
        applyTheme(themeName);
        m_config.setTheme(themeName);
        retireSettingsDialog();  // its theme picker still names the old theme
        showStatusMessage("Theme auto-switched to " + themeName, 3000);
    }
#endif
    // Before Qt 6.5 the theme never changes here: the system's mode cannot be
    // read.
}

// --- Auto-Profile Switching ---

void MainWindow::checkAutoProfileRules(TerminalWidget *terminal) {
    if (!terminal) return;
    // ANTS-7258 — the profile last applied is kept on each terminal: the
    // font, opacity and badge it sets are that terminal's.
    static constexpr char kAutoProfileProperty[] = "antsAutoProfile";

    QJsonArray rules = m_config.autoProfileRules();
    if (rules.isEmpty()) return;

    QString cwd = terminal->shellCwd();
    QString title = terminal->shellTitle();
    QString process = terminal->foregroundProcess();

    QJsonObject profiles = m_config.profiles();

    // 0.6.28 — cache compiled regexes across the 2 s poll tick. The old
    // code compiled QRegularExpression(pattern) on every rule on every
    // tick; 10 rules × 1 focused-terminal × 30 ticks/min = 300 JIT
    // compiles/min for no reason, because patterns almost never change
    // between ticks. Cache is a function-local static keyed on the raw
    // pattern string — patterns retired from config stay in cache but
    // that's a few bytes apiece. The `warned` set holds patterns we've
    // already logged as invalid so the status line doesn't flood on
    // every tick with the same regex syntax error.
    static QHash<QString, QRegularExpression> s_patternCache;
    static QSet<QString> s_warnedInvalid;
    // ANTS-1138 — clear caches when auto_profile_rules has been
    // edited since last call. Otherwise retired patterns linger
    // forever in s_patternCache (small leak; ~few KB per
    // orphaned regex over a power-user session that edits rules
    // many times) and `s_warnedInvalid` never re-warns when a
    // fixed-then-rebroken pattern gets edited a third time.
    // ANTS-6636 — the generation is per window (each has its own Config), so
    // the last one seen is too; a shared one made two windows clear the
    // shared caches on every tick.
    const quint64 currentGen = m_config.autoProfileRulesGeneration();
    if (currentGen != m_autoProfileRulesGenSeen) {
        s_patternCache.clear();
        s_warnedInvalid.clear();
        m_autoProfileRulesGenSeen = currentGen;
    }

    for (const auto &rv : rules) {
        QJsonObject rule = rv.toObject();
        QString pattern = rule.value("pattern").toString();
        QString type = rule.value("type").toString("title");
        QString profileName = rule.value("profile").toString();

        if (pattern.isEmpty() || profileName.isEmpty()) continue;
        if (!profiles.contains(profileName)) continue;

        auto it = s_patternCache.find(pattern);
        if (it == s_patternCache.end()) {
            QRegularExpression compiled(pattern);
            if (!compiled.isValid()) {
                // Warn once per invalid pattern, then drop the rule
                // silently for future ticks until the pattern is edited
                // to something valid (which would create a new cache key).
                if (!s_warnedInvalid.contains(pattern)) {
                    s_warnedInvalid.insert(pattern);
                    showStatusMessage(
                        QStringLiteral("Auto-profile rule skipped — invalid regex: %1")
                            .arg(compiled.errorString()),
                        5000);
                }
                continue;
            }
            it = s_patternCache.insert(pattern, compiled);
        }
        const QRegularExpression &rx = it.value();
        bool matches = false;

        if (type == "title") matches = rx.match(title).hasMatch();
        else if (type == "cwd") matches = rx.match(cwd).hasMatch();
        else if (type == "process") matches = rx.match(process).hasMatch();

        if (!matches) continue;
        // The first matching rule wins; already applied, nothing to do.
        if (profileName == terminal->property(kAutoProfileProperty).toString()) return;
        terminal->setProperty(kAutoProfileProperty, profileName);

        // Apply the profile settings
        QJsonObject profile = profiles.value(profileName).toObject();
        if (profile.contains("theme")) {
            applyTheme(profile.value("theme").toString(), ThemeSave::Unsaved);
        }
        if (profile.contains("font_size")) {
            int size = profile.value("font_size").toInt();
            terminal->setFontSize(size);
        }
        if (profile.contains("opacity")) {
            double opacity = profile.value("opacity").toDouble();
            terminal->setBackgroundOpacity(opacity);
        }
        if (profile.contains("badge_text")) {
            terminal->setBadgeText(profile.value("badge_text").toString());
        }

        showStatusMessage("Profile auto-switched to: " + profileName, 3000);
        return;
    }
    // No rule matches: the next match applies its profile again.
    terminal->setProperty(kAutoProfileProperty, QVariant());
}

// --- Command Snippets Dialog ---

void MainWindow::showSnippetsDialog() {
    QDialog *dialog = new QDialog(this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle("Command Snippets");
    dialog->setMinimumSize(600, 400);
    dialog->resize(700, 500);
    // ANTS-5681 — dialogs.md D1–D4.
    auto chrome = DialogChrome::install(dialog, QString(), /*resizable=*/true,
                                        QStringLiteral("SnippetsDialog"));

    auto *layout = new QVBoxLayout(chrome.contentArea);

    // Search bar
    auto *searchEdit = new QLineEdit(dialog);
    searchEdit->setPlaceholderText("Search snippets...");
    layout->addWidget(searchEdit);

    // Snippets list
    auto *table = new QTableWidget(dialog);
    table->setColumnCount(3);
    table->setHorizontalHeaderLabels({"Name", "Command", "Description"});
    table->horizontalHeader()->setStretchLastSection(true);
    table->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    table->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    layout->addWidget(table);

    // Load snippets — heap-allocated so lambdas in the non-modal dialog
    // don't reference a stack variable that goes out of scope
    auto *snippets = new QJsonArray(m_config.snippets());
    connect(dialog, &QObject::destroyed, dialog, [snippets]() { delete snippets; });
    // ANTS-6636 — a filtered row is not an index into *snippets, so each
    // row's name item carries the index it shows.
    auto loadSnippets = [snippets, table](const QString &filter = "") {
        table->setRowCount(0);
        for (qsizetype i = 0; i < snippets->size(); ++i) {
            QJsonObject s = snippets->at(i).toObject();
            QString name = s.value("name").toString();
            QString cmd = s.value("command").toString();
            QString desc = s.value("description").toString();
            if (!filter.isEmpty() &&
                !name.contains(filter, Qt::CaseInsensitive) &&
                !cmd.contains(filter, Qt::CaseInsensitive) &&
                !desc.contains(filter, Qt::CaseInsensitive))
                continue;
            int row = table->rowCount();
            table->insertRow(row);
            auto *nameItem = new QTableWidgetItem(name);
            nameItem->setData(Qt::UserRole, static_cast<int>(i));
            table->setItem(row, 0, nameItem);
            table->setItem(row, 1, new QTableWidgetItem(cmd));
            table->setItem(row, 2, new QTableWidgetItem(desc));
        }
    };
    loadSnippets();
    // The selected row's index into *snippets, or -1.
    auto selectedSnippetIndex = [table]() {
        const int row = table->currentRow();
        const QTableWidgetItem *item = row >= 0 ? table->item(row, 0) : nullptr;
        return item ? item->data(Qt::UserRole).toInt() : -1;
    };

    connect(searchEdit, &QLineEdit::textChanged, dialog, [loadSnippets](const QString &text) {
        loadSnippets(text);
    });

    // Buttons
    auto *btnLayout = new QHBoxLayout();
    auto *addBtn = new QPushButton("Add", dialog);
    auto *editBtn = new QPushButton("Edit", dialog);
    auto *deleteBtn = new QPushButton("Delete", dialog);
    auto *insertBtn = new QPushButton("Insert Command", dialog);
    btnLayout->addWidget(addBtn);
    btnLayout->addWidget(editBtn);
    btnLayout->addWidget(deleteBtn);
    btnLayout->addStretch();
    btnLayout->addWidget(insertBtn);
    layout->addLayout(btnLayout);

    auto editSnippet = [this, snippets, loadSnippets, searchEdit](int editIdx = -1) {
        QDialog editDlg(this);
        editDlg.setWindowTitle(editIdx >= 0 ? "Edit Snippet" : "Add Snippet");
        // ANTS-5681 — dialogs.md D1–D4.
        auto editChrome = DialogChrome::install(
            &editDlg, QString(), /*resizable=*/true,
            QStringLiteral("SnippetEditDialog"));
        auto *form = new QFormLayout(editChrome.contentArea);

        auto *nameEdit = new QLineEdit(&editDlg);
        auto *cmdEdit = new QLineEdit(&editDlg);
        auto *descEdit = new QLineEdit(&editDlg);

        if (editIdx >= 0 && editIdx < snippets->size()) {
            QJsonObject s = (*snippets)[editIdx].toObject();
            nameEdit->setText(s.value("name").toString());
            cmdEdit->setText(s.value("command").toString());
            descEdit->setText(s.value("description").toString());
        }

        cmdEdit->setPlaceholderText("e.g. docker exec -it {{container}} bash");
        descEdit->setPlaceholderText("Brief description");

        form->addRow("Name:", nameEdit);
        form->addRow("Command:", cmdEdit);
        form->addRow("Description:", descEdit);

        auto *btns = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
        form->addRow(btns);
        connect(btns, &QDialogButtonBox::accepted, &editDlg, &QDialog::accept);
        connect(btns, &QDialogButtonBox::rejected, &editDlg, &QDialog::reject);

        if (editDlg.exec() == QDialog::Accepted) {
            QJsonObject s;
            s["name"] = nameEdit->text();
            s["command"] = cmdEdit->text();
            s["description"] = descEdit->text();

            if (editIdx >= 0)
                (*snippets)[editIdx] = s;
            else
                snippets->append(s);

            m_config.setSnippets(*snippets);
            loadSnippets(searchEdit->text());
        }
    };

    connect(addBtn, &QPushButton::clicked, dialog, [editSnippet]() { editSnippet(-1); });
    connect(editBtn, &QPushButton::clicked, dialog, [editSnippet, selectedSnippetIndex]() {
        const int idx = selectedSnippetIndex();
        if (idx >= 0) editSnippet(idx);
    });
    connect(deleteBtn, &QPushButton::clicked, dialog,
            [snippets, loadSnippets, selectedSnippetIndex, searchEdit, this]() {
        const int idx = selectedSnippetIndex();
        if (idx >= 0 && idx < snippets->size()) {
            snippets->removeAt(idx);
            m_config.setSnippets(*snippets);
            loadSnippets(searchEdit->text());
        }
    });
    connect(insertBtn, &QPushButton::clicked, dialog, [this, selectedSnippetIndex, snippets, dialog]() {
        const int idx = selectedSnippetIndex();
        if (idx < 0 || idx >= snippets->size()) return;
        QJsonObject s = (*snippets)[idx].toObject();
        QString cmd = s.value("command").toString();

        // Replace {{placeholders}} with user input
        static QRegularExpression placeholderRx("\\{\\{([^}]+)\\}\\}");
        auto it = placeholderRx.globalMatch(cmd);
        QStringList replaced;
        while (it.hasNext()) {
            auto m = it.next();
            QString placeholder = m.captured(1);
            if (replaced.contains(placeholder)) continue;
            QString value = QInputDialog::getText(this, "Parameter: " + placeholder,
                                                   placeholder + ":");
            if (value.isEmpty()) return; // user cancelled
            cmd.replace("{{" + placeholder + "}}", value);
            replaced.append(placeholder);
        }

        if (auto *t = focusedTerminal()) {
            t->writeCommand(cmd);
        }
        dialog->close();
    });

    // Double-click to insert
    connect(table, &QTableWidget::doubleClicked, dialog, [insertBtn]() {
        insertBtn->click();
    });

    dialog->show();
}

// --- Command palette rebuild + plugin entries (0.6.9) ---

void MainWindow::rebuildCommandPalette() {
    if (!m_commandPalette) return;
    // ANTS-1174: replace the proxy holder so previous proxies are
    // destroyed before fresh ones are built — prevents N-rebuild
    // accumulation under plugin reloads / config refreshes.
    delete m_paletteProxyHolder;
    m_paletteProxyHolder = new QObject(this);
    QList<QAction *> all;
    for (QAction *menuAction : m_menuBar->actions()) {
        if (menuAction->menu())
            collectActions(menuAction->menu(), m_paletteProxyHolder, all);
    }
#ifdef ANTS_LUA_PLUGINS
    // Append plugin-registered entries last so they sort below built-ins —
    // keeps muscle memory for users who already know the menu hierarchy.
    for (const auto &e : std::as_const(m_pluginPaletteEntries)) {
        if (e.qaction) all.append(e.qaction);
    }
#endif
    m_commandPalette->setActions(all);
}

#ifdef ANTS_LUA_PLUGINS
void MainWindow::onPluginPaletteRegistered(const QString &pluginName,
                                            const QString &title,
                                            const QString &action,
                                            const QString &hotkey) {
    // Defensive de-dup: a single plugin re-registering the same (title, action)
    // tuple replaces the prior entry rather than stacking a duplicate. Common
    // when init.lua runs more than once during a hot-reload race.
    for (int i = 0; i < m_pluginPaletteEntries.size(); ++i) {
        const auto &e = m_pluginPaletteEntries[i];
        if (e.plugin == pluginName && e.title == title && e.action == action) {
            e.release();
            m_pluginPaletteEntries.removeAt(i);
            break;
        }
    }

    PluginPaletteEntry entry;
    entry.plugin = pluginName;
    entry.title  = title;
    entry.action = action;
    entry.hotkey = hotkey;

    // Visible label: "<plugin>: <title>" so the palette stays scannable when
    // multiple plugins contribute entries with similar names.
    QString label = QString("%1: %2").arg(pluginName, title);
    entry.qaction = new QAction(label, this);
    if (!hotkey.isEmpty()) {
        QKeySequence ks(hotkey);
        if (!ks.isEmpty()) entry.qaction->setShortcut(ks);
    }
    connect(entry.qaction, &QAction::triggered, this, [this, pluginName, action]() {
        if (m_pluginManager) m_pluginManager->firePaletteAction(pluginName, action);
    });

    // Optional standalone QShortcut so the hotkey works even when the palette
    // isn't open. Mirrors the manifest "keybindings" mechanism — registered
    // here per-entry so plugin authors can choose the entry-vs-keybinding
    // scope (palette only vs always-active).
    if (!hotkey.isEmpty()) {
        QKeySequence ks(hotkey);
        if (!ks.isEmpty()) {
            entry.shortcut = new QShortcut(ks, this);
            connect(entry.shortcut, &QShortcut::activated, this,
                    [this, pluginName, action]() {
                if (m_pluginManager) m_pluginManager->firePaletteAction(pluginName, action);
            });
        }
    }

    m_pluginPaletteEntries.append(entry);
    rebuildCommandPalette();
}

void MainWindow::PluginPaletteEntry::release() const {
    if (qaction)  qaction->deleteLater();
    if (shortcut) shortcut->deleteLater();
}

void MainWindow::clearPluginPaletteEntriesFor(const QString &pluginName) {
    for (int i = m_pluginPaletteEntries.size() - 1; i >= 0; --i) {
        if (m_pluginPaletteEntries[i].plugin != pluginName) continue;
        m_pluginPaletteEntries[i].release();
        m_pluginPaletteEntries.removeAt(i);
    }
    rebuildCommandPalette();
}
#endif
