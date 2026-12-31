// ANTS-1677 mainwindow piece 8/9 — the side panels
// ANTS-7218 to ANTS-7220 — the Claude panel. Contracts: spec.md in
// tests/features/claude_panel, claude_drawings and claude_waiting.
// ANTS-5645 — the side tab list panel: a list of every open tab by its
// full name, beside the tab widget. Contract:
// tests/features/tab_list_panel/spec.md. Reload: applyTabListPanelConfig()
// runs from both config-reload paths, so no setting needs a relaunch.

#include "mainwindow.h"
#include "mainwindow_internal.h"

#include "claudeaddon.h"
#include "claudebgtasks.h"
#include "claudeagentspage.h"
#include "claudedrawings.h"
#include "claudedrawingspage.h"
#include "claudemodeldialog.h"
#include "claudenotespage.h"
#include "claudepanel.h"
#include "claudestateresolver.h"
#include "claudestatuswidgets.h"
#include "claudetabtracker.h"
#include "claudewaitalerts.h"
#include "claudewaitingpage.h"
#include "hostexec.h"
#include "configpaths.h"
#include "desktopnotices.h"
#include "coloredtabbar.h"
#include "permissionnotices.h"
#include "sessionmemory.h"
#include "sidepanel.h"
#include "tablistpanel.h"

#include "commandpalette.h"
#include "terminalwidget.h"

#include <QAction>
#include <QFileInfo>
#include <QFileSystemWatcher>
#include <QPointer>
#include <QPushButton>
#include <QStatusBar>
#include <QSignalBlocker>
#include <QSplitter>
#include <QTimer>

#include <memory>

using namespace mainwindowdetail;

// ANTS-5659 — the one place the tab bar is shown or hidden: one tab needs
// no bar, and the side list can stand in for it. Every site that changes
// the tab count or the panel settings calls this.
void MainWindow::updateTabBarVisibility() {
    if (!m_tabWidget) return;
    const bool listReplacesBar = m_config.tabListPanel() && m_config.tabListPanelHidesTabBar();
    m_tabWidget->tabBar()->setVisible(m_tabWidget->count() > 1 && !listReplacesBar);
}

void MainWindow::applyTabListPanelConfig() {
    if (!m_tabSplitter) return;
    const bool show = m_config.tabListPanel();
    if (show && !m_tabListPanel) {
        m_tabListPanel = new TabListPanel(m_tabSplitter);
        m_tabSplitter->insertWidget(0, m_tabListPanel);
        if (m_chromeBg.isValid())
            m_tabListPanel->setThemeColors(m_chromeBg, m_chromeText);
        connect(m_tabListPanel, &TabListPanel::tabActivated, this, [this](QWidget *page) {
            const int i = m_tabWidget->indexOf(page);
            if (i >= 0) m_tabWidget->setCurrentIndex(i);
        });
        connect(m_tabListPanel, &TabListPanel::tabContextMenuRequested, this,
                [this](QWidget *page) {
                    const int i = m_tabWidget->indexOf(page);
                    if (i >= 0) showTabColorMenu(i, true);
                });
        // ANTS-5709 — the row's x closes through the tab bar's x path,
        // confirm-on-close included.
        connect(m_tabListPanel, &TabListPanel::tabCloseRequested, this, [this](QWidget *page) {
            const int i = m_tabWidget->indexOf(page);
            if (i >= 0) closeTab(i);
        });
        // Same pin as the tab bar's Rename; an empty name clears it.
        connect(m_tabListPanel, &TabListPanel::tabRenamed, this,
                [this](QWidget *page, const QString &name) {
                    const int i = m_tabWidget->indexOf(page);
                    if (i >= 0) setTabTitleForRemote(i, name.trimmed());
                });

        m_tabListRefreshTimer = new QTimer(this);
        m_tabListRefreshTimer->setSingleShot(true);
        m_tabListRefreshTimer->setInterval(50);
        connect(m_tabListRefreshTimer, &QTimer::timeout, this, &MainWindow::refreshTabList);
    }
    if (m_tabListPanel) {
        m_tabListPanel->setVisible(show);
        if (show) {
            arrangeSidePanels();
            m_tabListPanel->setFontPointSize(m_config.fontSize());
            m_tabListPanel->setSortMode(
                TabListPanel::sortModeFromKey(m_config.tabListPanelSort()));
        }
    }
    updateTabBarVisibility();

    // The View menu ticks follow the config, including an external edit.
    if (m_tabListPanelAction) {
        const QSignalBlocker block(m_tabListPanelAction);
        m_tabListPanelAction->setChecked(show);
    }
    if (m_tabListHidesBarAction) {
        const QSignalBlocker block(m_tabListHidesBarAction);
        m_tabListHidesBarAction->setChecked(m_config.tabListPanelHidesTabBar());
    }
    if (m_tabListRightAction) {
        const QSignalBlocker block(m_tabListRightAction);
        m_tabListRightAction->setChecked(m_config.tabListPanelOnRight());
    }
    if (m_tabListSortGroup) {
        const QString key =
            TabListPanel::sortModeKey(TabListPanel::sortModeFromKey(m_config.tabListPanelSort()));
        for (QAction *a : m_tabListSortGroup->actions()) {
            const QSignalBlocker block(a);
            a->setChecked(a->data().toString() == key);
        }
    }
    refreshTabList();
}

void MainWindow::arrangeSidePanels() {
    QList<sidepanel::Place> places;
    if (m_tabListPanel && !m_tabListPanel->isHidden())
        places.append({m_tabListPanel, m_config.tabListPanelOnRight(), m_config.tabListPanelWidth()});
    if (m_claudePanel && !m_claudePanel->isHidden())
        places.append({m_claudePanel, true, m_config.claudePanelWidth()});
    sidepanel::arrange(m_tabSplitter, m_tabWidget, places);
}

void MainWindow::saveSidePanelWidths() {
    const auto widthOf = [this](QWidget *panel) {
        return m_tabSplitter->sizes().value(m_tabSplitter->indexOf(panel));
    };
    if (m_tabListPanel && !m_tabListPanel->isHidden())
        m_config.setTabListPanelWidth(widthOf(m_tabListPanel));
    if (m_claudePanel && !m_claudePanel->isHidden())
        m_config.setClaudePanelWidth(widthOf(m_claudePanel));
}

QList<ClaudeIdleTab> MainWindow::idleClaudeTabs() const {
    QList<ClaudeIdleTab> tabs;
    const QList<TerminalWidget *> terminals = liveTerminals();
    for (TerminalWidget *t : terminals) {
        QWidget *page = tabPageOf(m_tabWidget, t);
        const claudestate::Resolved claude = claudestate::forPid(m_claudeTabTracker, t->shellPid());
        const claudestate::Display shown = claudestate::display(claude);
        if (!page) continue;
        const QString name = m_tabFullTitles.value(page, m_tabWidget->tabText(m_tabWidget->indexOf(page)));
        if (shown == claudestate::Display::Hidden) {
            const auto status = t->programStatus();
            if (status && status->state == ProgramStatus::State::Blocked)
                tabs.append({t, name, {}, ClaudeWait{status->text(), status->sinceMs}});
            continue;
        }
        const bool prompting = shown == claudestate::Display::AwaitingInput || t->claudeQuestionActive();
        if (!prompting && claude.base != ClaudeState::Idle) continue;
        tabs.append({t, name,
                     {m_claudeTabTracker->transcriptPath(t->shellPid()), prompting,
                      m_claudeTabTracker->shellState(t->shellPid()).awaitingRule}});
    }
    return tabs;
}

void MainWindow::makeSessionManager() {
    const auto tabs = [this] {
        QList<SessionMonitor::Tab> result;
        for (TerminalWidget *t : liveTerminals()) {
            QWidget *page = tabPageOf(m_tabWidget, t);
            const auto facts = m_claudeTabTracker->sessionFacts(t->shellPid());
            if (!page || !facts.shellPid) continue;
            auto state = m_claudeTabTracker->shellState(facts.shellPid);
            state.awaitingInput |= t->claudeQuestionActive();
            const auto title = m_tabFullTitles.value(page, m_tabWidget->tabText(m_tabWidget->indexOf(page)));
            result.append({facts, state, title, t->lastUserKeystrokeMs(), page == m_tabWidget->currentWidget(),
                           t, t->mayHoldDraft()});
        }
        return result;
    };
    m_sessionManager = new SessionManagerController(tabs, {}, this);
    connect(m_sessionManager, &SessionManagerController::enabledChanged, m_sessionManagerAction, &QAction::setEnabled);
    connect(m_sessionManager, &SessionManagerController::goToTab, this, &MainWindow::goToTerminal);
    connect(m_sessionManager, &SessionManagerController::message, this,
            [this](const QString &text) { showStatusMessage(text, 15000); });
    auto *warning = new QPushButton(tr("Low memory — Manage sessions"), this);
    warning->hide();
    statusBar()->addWidget(warning);
    connect(warning, &QPushButton::clicked, m_sessionManagerAction, &QAction::trigger);
    connect(m_sessionManager, &SessionManagerController::pressure, warning, &QWidget::setVisible);
    m_claudeStatusBarController->setParkedProvider([this](pid_t shell) {
        auto *monitor = m_sessionManager->monitor();
        return monitor && monitor->parkedRecord(shell);
    });
    connect(m_sessionManager, &SessionManagerController::recordsChanged,
            m_claudeStatusBarController, &ClaudeStatusBarController::refreshTabStates);
    connect(m_sessionManager, &SessionManagerController::recordsChanged, this, &MainWindow::scheduleTabListRefresh);
    connect(m_claudeTabTracker, &ClaudeTabTracker::shellUntracked, this, [this](pid_t shell) {
        if (auto *monitor = m_sessionManager->monitor()) monitor->forget(shell);
    });
    connect(m_claudeTabTracker, &ClaudeTabTracker::claudePidChanged, this, [this](pid_t shell) {
        if (auto *monitor = m_sessionManager->monitor()) monitor->reconcile(shell);
    });
    connect(m_claudeTabTracker, &ClaudeTabTracker::shellStateChanged, this, [this](pid_t shell) {
        if (auto *monitor = m_sessionManager->monitor()) monitor->reconcile(shell);
    });
    m_sessionManagerAction->setEnabled(false);
    m_sessionManager->applyConfig(m_config);
}

void MainWindow::makeClaudeWaitAlerts() {
    const auto tabs = [this] {
        QList<ClaudeWaitAlerts::Tab> found;
        const QList<TerminalWidget *> terminals = liveTerminals();
        for (TerminalWidget *t : terminals) {
            QWidget *page = tabPageOf(m_tabWidget, t);
            const claudestate::Resolved claude = claudestate::forPid(m_claudeTabTracker, t->shellPid());
            if (!page) continue;
            using State = ClaudeWaitAlerts::State;
            const QString name = m_tabFullTitles.value(page, m_tabWidget->tabText(m_tabWidget->indexOf(page)));
            const bool inView = isActiveWindow() && page == m_tabWidget->currentWidget();
            // The mark of a prompt can outlive the Claude that asked.
            if (claude.base == ClaudeState::NotRunning) {
                if (const auto status = t->programStatus())
                    found.append({t, page, name,
                                  status->state == ProgramStatus::State::Blocked ? State::Waiting
                                      : status->state == ProgramStatus::State::Done  ? State::Finished
                                      : status->state == ProgramStatus::State::Error ? State::Failed
                                                                                     : State::Busy,
                                  inView,
                                  status->app.isEmpty() && status->title.isEmpty()
                                      ? status->who()
                                      : tr("The program “%1”").arg(status->who())});
                continue;
            }
            found.append({t, page, name,
                          claudestate::display(claude) == claudestate::Display::AwaitingInput ? State::Waiting
                              // Claude goes on by itself when its background work ends.
                              : claude.base == ClaudeState::Idle && claude.backgroundPending == 0 ? State::Finished
                              : State::Busy,
                          inView});
        }
        return found;
    };
    m_waitAlerts = new ClaudeWaitAlerts(
        tabs, [this] { return ClaudeWaitAlerts::modeFromName(m_config.claudeWaitAlerts()); },
        [this](const QString &title, const QString &body, const void *pane) {
            for (TerminalWidget *t : liveTerminals())
                if (t == pane && m_permissionNotices->tell(t->shellPid(), title)) return;
            // As for a trigger: without notify-send the status bar says it.
            if (!showDesktopNotification(title, body)) showStatusMessage(title + QStringLiteral(" — ") + body);
        }, {}, this);
    connect(m_waitAlerts, &ClaudeWaitAlerts::waitingCountChanged, this, [this](int count) {
        m_claudesWaiting = count;
        onTitleChanged(m_windowTitleText);
    });
    connect(m_claudeTabTracker, &ClaudeTabTracker::shellStateChanged, m_waitAlerts, &ClaudeWaitAlerts::noteChange);
    // A chat grows as Claude works, and its state changes as it starts and ends
    // each piece of work. The chat tells its size just after a turn ends. What a
    // subagent repeats changes no state, only the add-on's folder.
    m_chatLook.setSingleShot(true);
    m_chatLook.setInterval(1000);
    const auto lookSoon = [this] { if (!m_chatLook.isActive()) m_chatLook.start(); };
    connect(m_claudeTabTracker, &ClaudeTabTracker::shellStateChanged, this, lookSoon);
    connect(new QFileSystemWatcher({ClaudeAddon::contextsDir()}, this), &QFileSystemWatcher::directoryChanged,
            this, lookSoon);
    connect(&m_chatLook, &QTimer::timeout, this, &MainWindow::warnAboutChats);
}

void MainWindow::makePermissionNotices() {
    m_permissionNotices = new PermissionNotices(std::make_unique<DesktopNotices>(), &ClaudeAddon::answerPermission, this);
    connect(m_claudeIntegration, &ClaudeIntegration::permissionOffered, this, [this](const QJsonObject &event) {
        const QString token = PermissionAsk::tokenIn(event);
        if (token.isEmpty()) return;
        if (event.value(QLatin1String("answered")).toBool()) {
            m_permissionNotices->withdraw(token);
            return;
        }
        const std::optional<PermissionAsk> ask = PermissionAsk::read(event);
        const pid_t shell = ask ? m_claudeTabTracker->shellForSessionId(ask->sessionId) : pid_t(0);
        // Not marked as waiting: answered already, or in no tab of this window.
        if (shell > 0 && m_claudeTabTracker->shellState(shell).awaitingInput) m_permissionNotices->add(shell, *ask);
        else ClaudeAddon::answerPermission(token, QStringLiteral("none"));
    });
    connect(m_claudeTabTracker, &ClaudeTabTracker::shellStateChanged, m_permissionNotices, [this](pid_t shell) {
        if (!m_claudeTabTracker->shellState(shell).awaitingInput) m_permissionNotices->endWait(shell);
    });
    connect(m_permissionNotices, &PermissionNotices::allAnswered, this,
            [this](pid_t shell) {
        for (TerminalWidget *t : liveTerminals())
            if (t->shellPid() == shell && t->claudeQuestionActive()) return;   // another question is on the screen
        m_claudeTabTracker->markShellAwaitingInput(shell, false);
    });
    connect(m_permissionNotices, &PermissionNotices::nextWaits, this, [this](pid_t shell, const QString &title) {
        if (ClaudeWaitAlerts::modeFromName(m_config.claudeWaitAlerts()) != ClaudeWaitAlerts::Mode::Off)
            m_permissionNotices->tell(shell, title);
    });
    connect(m_permissionNotices, &PermissionNotices::notShown, this, [this](const QString &title) {
        showStatusMessage(tr("%1 — Claude is waiting for your answer.").arg(title));
    });
    connect(m_permissionNotices, &PermissionNotices::tabWanted, this, [this](pid_t shell) {
        for (TerminalWidget *t : liveTerminals()) {
            if (t->shellPid() != shell) continue;
            setWindowState(windowState() & ~Qt::WindowMinimized);
            raise();
            activateWindow();
            goToTerminal(t);
        }
    });
}

void MainWindow::noteProgramStatus() {
    if (m_claudeStatusBarController) m_claudeStatusBarController->refreshTabStates();
    if (m_waitAlerts) m_waitAlerts->noteChange();
    scheduleTabListRefresh();
}

void MainWindow::warnAboutChats() {
    QStringList here;   // shown together, so one does not hide the other
    const auto tell = [&](const QString &name, bool isInView, const QString &body) {
        if (isInView) here << body;
        else if (!showDesktopNotification(name, body)) showStatusMessage(name + QStringLiteral(" — ") + body, 15000);
    };
    QList<ClaudeFillWatch::Chat> chats;
    const QList<TerminalWidget *> terminals = liveTerminals();
    for (TerminalWidget *t : terminals) {
        QWidget *page = tabPageOf(m_tabWidget, t);
        if (!page) continue;
        const QString session = QFileInfo(m_claudeTabTracker->transcriptPath(t->shellPid())).completeBaseName();
        const QString name = m_tabFullTitles.value(page, m_tabWidget->tabText(m_tabWidget->indexOf(page)));
        const bool isInView = isActiveWindow() && page == m_tabWidget->currentWidget();
        if (const std::optional<QString> tool = ClaudeAddon::takeRepeatedTool(session))
            tell(name, isInView, tr("Claude may be going round in circles: it used %1 the same way again and again, and "
                                    "got the same answer each time. Ants told it so.").arg(*tool));

        const qint64 tokens = m_claudeTabTracker->shellState(t->shellPid()).contextTokens;
        if (tokens <= 0) continue;
        const qint64 window = ClaudeAddon::contextWindow(session, m_config.claudeContextWindowTokens());
        chats.append({session, name, ClaudeIntegration::contextPercentOf(tokens, window), isInView});
    }
    const QList<ClaudeFillWatch::Chat> full = m_fillWatch.newlyFull(chats, m_config.claudeContextWarnPercent());
    for (const ClaudeFillWatch::Chat &chat : full)
        tell(chat.name, chat.inView, tr("Claude's memory of this chat is %1% full. Shrink it with /compact, or start "
                                        "a new chat with /clear.").arg(chat.percent));
    if (!here.isEmpty()) showStatusMessage(here.join(QLatin1Char(' ')), 15000);
}

void MainWindow::goToTerminal(QObject *terminal) {
    auto *t = qobject_cast<TerminalWidget *>(terminal);
    if (QWidget *page = tabPageOf(m_tabWidget, t)) {
        m_tabWidget->setCurrentWidget(page);
        t->setFocus();
    }
}

void MainWindow::answerClaude(ClaudeWaitingPage *page, QObject *terminal, const QString &answer) {
    auto *t = qobject_cast<TerminalWidget *>(terminal);
    const pid_t claude = t ? m_claudeTabTracker->claudePid(t->shellPid()) : 0;
    // From Claude Code's own record: the tracker can be seconds behind, and
    // where Claude has ended, the shell would run the answer.
    if (!ClaudeIntegration::recordedSession(claude, ConfigPaths::claudeSessionsDir()).idle) {
        emit page->lapsed();
        return;
    }
    if (t->mayHoldDraft()) {
        goToTerminal(t);
        showStatusMessage(tr("The answer was not sent: this tab may hold text you have typed but not sent"), 8000);
        return;
    }
    t->pasteToTerminal(answer.toUtf8(), /*submitAfter=*/true,
                       [page = QPointer<ClaudeWaitingPage>(page), terminal] {
        if (page) page->noteSent(terminal);
    });
}

void MainWindow::makeClaudePanel() {
    m_claudePanel = new ClaudePanel(m_tabSplitter);
    m_claudePanel->addPage(new ClaudeAgentsPage([this]() -> ClaudeAgentsPage::Chat {
        ClaudeBgTaskTracker *tracker = m_claudeStatusBarController
            ? m_claudeStatusBarController->bgTasksTracker() : nullptr;
        if (!tracker) return {};
        // The status timer polls it too, but rests while Ants is not the
        // active window, when this panel can still be in view.
        tracker->poll();
        return {tracker->transcriptPath(), tracker->tasks()};
    }), tr("Agents"));
    m_claudeDrawings = new ClaudeDrawings([this](QObject *terminal) {
        return m_claudeStatusBarController ? m_claudeStatusBarController->sessionPathOf(
                                                 qobject_cast<TerminalWidget *>(terminal))
                                           : QString();
    }, this);
    m_claudePanel->addPage(new ClaudeDrawingsPage(m_claudeDrawings, [this] { return focusedTerminal(); }),
                           tr("Drawings"));
    auto *waiting = new ClaudeWaitingPage([this] { return idleClaudeTabs(); });
    m_claudePanel->addPage(waiting, tr("Waiting"));
    connect(waiting, &ClaudeWaitingPage::chosen, this, &MainWindow::goToTerminal);
    connect(waiting, &ClaudeWaitingPage::answered, this, [this, waiting](QObject *terminal, const QString &answer) {
        answerClaude(waiting, terminal, answer);
    });
    connect(waiting, &ClaudeWaitingPage::lapsed, this, [this] {
        showStatusMessage(tr("The answer was not sent: Claude is no longer waiting for it"), 8000);
    });
    // Ants's add-on hands the notes over, and a Flatpak has none (ClaudeUpdateWrapper).
    if (!HostExec::inFlatpak())
        m_claudePanel->addPage(new ClaudeNotesPage([this] {
            return ClaudeModelDialog::projectOf(focusedCwdOrCurrentPath());
        }), tr("Notes"));
    m_tabSplitter->addWidget(m_claudePanel);
    if (m_chromeBg.isValid()) m_claudePanel->setThemeColors(m_chromeBg, m_chromeText);
    // Queued: the status bar follows the tab change first.
    connect(m_tabWidget, &QTabWidget::currentChanged, m_claudePanel,
            [panel = m_claudePanel](int) { if (panel->isVisible()) panel->refresh(); },
            Qt::QueuedConnection);
}

void MainWindow::applyClaudePanelConfig() {
    if (!m_tabSplitter) return;
    const bool show = m_config.claudePanel();
    if (show && !m_claudePanel) makeClaudePanel();
    if (m_claudePanel) {
        m_claudeDrawings->setCollecting(show);
        m_claudePanel->setVisible(show);
        if (show) {
            m_claudePanel->setFontPointSize(m_config.fontSize());
            arrangeSidePanels();
        }
    }
    if (m_claudePanelAction) {
        const QSignalBlocker block(m_claudePanelAction);
        m_claudePanelAction->setChecked(show);
    }
}

TabListEntry MainWindow::tabListEntry(int index) const {
    QWidget *page = m_tabWidget->widget(index);
    const ClaudeTabIndicator dot = m_coloredTabBar->indicatorAt(index);
    return {page, m_tabFullTitles.value(page, m_tabWidget->tabText(index)), m_coloredTabBar->tabColor(index),
            dot.glyph, dot.program};
}

void MainWindow::showTabSwitcher() {
    if (!m_commandPalette || !m_tabWidget) return;
    delete m_tabSwitcherActions;
    m_tabSwitcherActions = new QObject(this);

    QFont f = font();
    f.setPointSize(m_config.fontSize());
    const int h = QFontMetrics(f).height();
    const QColor bg = m_chromeBg.isValid() ? m_chromeBg : palette().color(QPalette::Window);

    QList<QAction *> actions;
    for (int i = 0; i < m_tabWidget->count(); ++i) {
        QWidget *w = m_tabWidget->widget(i);
        const TabListEntry e = tabListEntry(i);
        auto *a = new QAction(e.title, m_tabSwitcherActions);
        a->setIcon(TabListPanel::tabIcon(e, h, bg, devicePixelRatioF()));
        const QString state = TabListPanel::stateLabel(e);
        if (!state.isEmpty()) a->setToolTip(e.title + QStringLiteral(", ") + state);
        const QPointer<QWidget> page(w);
        connect(a, &QAction::triggered, this, [this, page] {
            const int idx = page ? m_tabWidget->indexOf(page) : -1;
            if (idx >= 0) m_tabWidget->setCurrentIndex(idx);
        });
        actions << a;
    }
    m_commandPalette->showTabs(actions, m_config.fontSize());
}

void MainWindow::scheduleTabListRefresh() {
    if (m_tabListPanel && !m_tabListPanel->isHidden() && m_tabListRefreshTimer && !m_tabListRefreshTimer->isActive())
        m_tabListRefreshTimer->start();
}

void MainWindow::refreshTabList() {
    if (!m_tabListPanel || m_tabListPanel->isHidden() || !m_tabWidget) return;
    QVector<TabListEntry> entries;
    entries.reserve(m_tabWidget->count());
    for (int i = 0; i < m_tabWidget->count(); ++i) entries.push_back(tabListEntry(i));
    m_tabListPanel->setEntries(entries, m_tabWidget->currentWidget());
}
