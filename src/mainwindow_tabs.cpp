// ANTS-1677 mainwindow piece 3/9 — tabs, panes and remote tab control
#include "mainwindow.h"
#include "mainwindow_internal.h"
#include "guithread.h"       // ANTS-4682 — ants::onGuiThread in inline verbs
#include "themes.h"             // ANTS-1325: include directly where Themes:: is called
#include "coloredtabbar.h"
#include "panemove.h"
#include "terminalwidget.h"
#include "dialogchrome.h"
#include "futurecallback.h"
#include "worktreedialogs.h"
#include "remotecontrol.h"
#include "resolvedroot.h"      // ANTS-1401 — terminalForCaller helper
#include "rootprovider.h"      // ANTS-4932 § 2.4
#include "claudeallowlist.h"
#include "claudedrawings.h"
#include "claudefreshstart.h"
#include "claudeintegration.h"
#include "claudestateresolver.h"
#include "claudestatuswidgets.h"
#include "claudetabtracker.h"
#include "claudewaitalerts.h"
#include "permissionnotices.h"
#include "configpaths.h"
#include "diffcomments.h"
#include "sessionmanager.h"
#include "colonyspawn.h"
#include "ptyhandler.h"        // resolveShell
#include <QJsonObject>
#include <QApplication>
#include <QCheckBox>
#include <QMenu>
#include <QPointer>
#include <QPushButton>
#include <QStatusBar>
#include <QVBoxLayout>
#include <QSplitter>
#include <QDir>
#include <QUuid>
#include <QTimer>
#include <QJsonArray>
#include <QHBoxLayout>
#include <QPainter>
#include <algorithm>
#ifdef ANTS_LUA_PLUGINS
#include "pluginmanager.h"
#include "luaengine.h"
#endif

using namespace mainwindowdetail;

TerminalWidget *MainWindow::createTerminal() {
    auto *terminal = new TerminalWidget();
    applyConfigToTerminal(terminal);

    if (!m_currentTheme.isEmpty()) {
        terminal->applyThemeColors(displayTheme());
    }

    return terminal;
}

void MainWindow::applyConfigToTerminal(TerminalWidget *terminal) {
    terminal->setFontSize(m_config.fontSize());
    terminal->setMaxScrollback(m_config.scrollbackLines());
    terminal->setMaxScrollbackMib(m_config.scrollbackMaxMib());
    terminal->setSessionLogging(m_config.sessionLogging());
    terminal->setAutoCopyOnSelect(m_config.autoCopyOnSelect());
    terminal->setConfirmDangerousPaste(m_config.confirmDangerousPaste());
    terminal->setBackgroundClipboardWrites(m_config.backgroundClipboardWrites());
    terminal->setEditorCommand(m_config.editorCommand());
    terminal->setImagePasteDir(m_config.imagePasteDir());
    terminal->setBackgroundOpacity(m_config.opacity());
    terminal->setVisualBell(m_config.visualBell());
    terminal->setPadding(m_config.terminalPadding());
    terminal->setShowCommandMarks(m_config.showCommandMarks());
    terminal->setRememberCommands(m_config.rememberCommands());
    QString family = m_config.fontFamily();
    if (!family.isEmpty()) terminal->setFontFamily(family);
    // Per-style fonts
    QString boldFamily = m_config.boldFontFamily();
    if (!boldFamily.isEmpty()) terminal->setBoldFontFamily(boldFamily);
    QString italicFamily = m_config.italicFontFamily();
    if (!italicFamily.isEmpty()) terminal->setItalicFontFamily(italicFamily);
    QString biFamily = m_config.boldItalicFontFamily();
    if (!biFamily.isEmpty()) terminal->setBoldItalicFontFamily(biFamily);
    // Background image
    QString bgImg = m_config.backgroundImage();
    if (!bgImg.isEmpty()) terminal->setBackgroundImage(bgImg);
    // Badge text
    QString badge = m_config.badgeText();
    if (!badge.isEmpty()) terminal->setBadgeText(badge);
}

QList<TerminalWidget *> MainWindow::liveTerminals() const {
    // ANTS-1182: O(N) over a small contiguous list rather than the
    // full QObject child tree. Returned snapshot is owned by the
    // caller so iteration is stable even if a terminal is destroyed
    // mid-loop. The pointers themselves remain owned by Qt's parent
    // chain.
    //
    // ANTS-1324: compact null entries (Qt auto-nulled them when the
    // wrapped TerminalWidget was destroyed) lazily here, rather than
    // eagerly via a destroyed() slot. The eager path fired UBSan
    // because the slot runs during ~QWidget() with vptr=QWidget, and
    // QPointer<TerminalWidget>::data() would static_cast that to
    // TerminalWidget*. m_allTerminals is `mutable` for this reason.
    m_allTerminals.removeIf(
        [](const QPointer<TerminalWidget> &p) { return p.isNull(); });
    QList<TerminalWidget *> live;
    live.reserve(m_allTerminals.size());
    for (const QPointer<TerminalWidget> &p : std::as_const(m_allTerminals)) {
        live.append(p.data());
    }
    return live;
}

// `terminal`'s own scrollback scan found a Claude Code permission prompt: light
// its tab, and show the "Add to allowlist" button when it is the tab in front.
// The hook path builds its own (ClaudeStatusBarController::showPermissionPrompt).
void MainWindow::showScrollScanPermissionButton(TerminalWidget *terminal,
                                                const QString &rawRule) {
    // Normalize and generalize the detected rule
    QString rule = ClaudeAllowlistDialog::normalizeRule(rawRule);
    QString gen = ClaudeAllowlistDialog::generalizeRule(rule);
    if (!gen.isEmpty()) rule = gen;

    // The terminal pointer says which tab to light, so no session_id routing
    // is needed (unlike the hook path). A background tab lights too: the
    // scanner emits once per prompt, so a dropped signal is never resent
    // (ANTS-7843). The rule goes with it, or this would wipe the one the hook
    // path kept for the tab's prompt buttons.
    pid_t scrollScanAwaitingPid =
        (terminal && m_claudeTabTracker) ? terminal->shellPid() : pid_t(0);
    if (scrollScanAwaitingPid > 0)
        m_claudeTabTracker->markShellAwaitingInput(scrollScanAwaitingPid, true, rule);

    // The button is for the tab in front only.
    if (terminal != focusedTerminal() && terminal != currentTerminal()) return;

    // Remove any existing allowlist button to prevent accumulation.
    // Must use QWidget* not QPushButton* — the hook path
    // (ClaudeStatusBarController::showPermissionPrompt) builds a QWidget
    // container named "claudeAllowBtn"; a QPushButton-typed findChildren
    // would miss it and leave both buttons stacked when a scroll-scan
    // detection fires while a hook-path container is already visible. The
    // hook path's own dedup and clearPromptAnchorsForTabSwitch use QWidget*
    // too.
    auto existing = statusBar()->findChildren<QWidget *>(QStringLiteral("claudeAllowBtn"));
    for (auto *btn : existing) btn->deleteLater();

    const QString message = QString("Claude Code permission: %1 — ").arg(rule);
    showStatusMessage(message, 0);
    auto *addBtn = new QPushButton("Add to allowlist", statusBar());
    addBtn->setObjectName("claudeAllowBtn");
    // Fixed horizontal sizePolicy — the button must never be
    // squeezed when the notification slot is full of text. Same
    // layout principle as the branch chip / Claude status label
    // introduced on 2026-04-18.
    addBtn->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
    // ANTS-5753 — at the left end, so the pills do not shift.
    statusBar()->insertPermanentWidget(0, addBtn);

    // Every way the prompt ends takes the button down the same way.
    auto retract = [this, addBtn, scrollScanAwaitingPid, message]() {
        addBtn->deleteLater();
        // A later message has taken the slot over and is not ours to clear.
        if (m_statusMessage && m_statusMessage->fullText() == message)
            clearStatusMessage();
        if (m_claudeStatusBarController)
            m_claudeStatusBarController->setPromptActive(false);
        if (m_claudeTabTracker && scrollScanAwaitingPid > 0)
            m_claudeTabTracker->markShellAwaitingInput(scrollScanAwaitingPid, false);
    };

    connect(addBtn, &QPushButton::clicked, this, [this, rule, retract]() {
        openClaudeAllowlistDialog(rule);
        retract();
    });

    // 0.6.27 — mark prompt active so the Claude status label switches
    // to "Claude: prompting". Useful when the user is scrolled up in
    // the terminal history and can't see the prompt directly.
    if (m_claudeStatusBarController)
        m_claudeStatusBarController->setPromptActive(true);

    // Primary retraction: terminal scrollback scanner notices the
    // footer is gone. Now debounced against transient TUI repaints
    // (see terminalwidget.cpp:checkForClaudePermissionPrompt).
    // ANTS-1174: Qt::SingleShotConnection auto-disconnects on
    // first emission so we no longer need a heap-allocated
    // shared_ptr<Connection> just to capture-and-call-disconnect
    // from inside the lambda.
    connect(terminal, &TerminalWidget::claudePermissionCleared, addBtn,
            retract, Qt::SingleShotConnection);

    // 0.6.33 — belt-and-suspenders retraction parity with the hook
    // path's toolFinished / sessionStopped retraction. If the terminal
    // scanner never notices the prompt clearing (unmatched footer format
    // on a future Claude Code release; prompt scrolled off the 12-line
    // lookback before the debounce settled), these give us a resolve
    // signal so the button doesn't linger. Same reasoning as the hook
    // path: errs on the side of closing the button too early rather than
    // leaving a stale "Add to allowlist" stranded on the bar after the
    // user already approved.
    if (m_claudeIntegration) {
        // ANTS-1174: same SingleShotConnection treatment.
        connect(m_claudeIntegration, &ClaudeIntegration::toolFinished,
                addBtn, [retract](const QString &, bool) { retract(); },
                Qt::SingleShotConnection);
        connect(m_claudeIntegration, &ClaudeIntegration::sessionStopped,
                addBtn, [retract](const QString &) { retract(); },
                Qt::SingleShotConnection);
    }
}

void MainWindow::connectTerminal(TerminalWidget *terminal) {
    // ANTS-1182: register with the flat all-terminals list so
    // iterate-all sites don't each walk the QObject child tree.
    // ANTS-1324: removal is lazy (see liveTerminals()) — no eager
    // destroyed() handler, because that handler would call
    // QPointer<TerminalWidget>::data() while ~QWidget() is on the
    // stack and trip UBSan -fsanitize=vptr.
    m_allTerminals.append(QPointer<TerminalWidget>(terminal));

    connect(terminal, &TerminalWidget::titleChanged, this, [this, terminal](const QString &title) {
        // Skip a tab rc_protocol set-title pinned — the user/script chose a
        // label and the shell's OSC 0/2 must not stomp it.
        QWidget *page = tabPageOf(m_tabWidget, terminal);
        if (page && !m_tabTitlePins.contains(page))
            setTabLabel(m_tabWidget->indexOf(page),
                        title.isEmpty() ? QStringLiteral("Shell") : title);
        if (terminal == focusedTerminal()) {
            onTitleChanged(title);
        }
#ifdef ANTS_LUA_PLUGINS
        // ANTS-4272 — any pane's shell title, pinned tab or not. The widget
        // emits once per VT batch and only on a change, so the rate is low.
        if (m_pluginManager)
            m_pluginManager->fireEvent(PluginEvent::TitleChanged, title);
#endif
    });

    connect(terminal, &TerminalWidget::shellExited, this, [this, terminal](int /*code*/) {
        if (findParentSplitter(terminal)) {
            // The exiting pane's own tab, found before it is unparented: a
            // shell exiting in a background tab left that tab's empty
            // splitter behind while the current tab was cleaned instead.
            removePane(terminal, tabPageOf(m_tabWidget, terminal));
        } else {
            // It's the only terminal in the tab
            int idx = m_tabWidget->indexOf(terminal);
            if (idx >= 0) closeTab(idx);
        }
    });

    // Broadcast callback. ANTS-5223 — only the other panes of the tab being
    // typed in; every tab once received it, so answers typed into one Claude
    // session reached all of them. ANTS-5224 — each pane encodes the key for
    // its own modes rather than receiving the source's bytes; an IME commit
    // (no event) is plain text and goes as it is.
    terminal->setBroadcastCallback([this](TerminalWidget *source, const QKeyEvent *event,
                                          const QByteArray &data) {
        if (!m_broadcastMode) return;
        QWidget *page = tabPageOf(m_tabWidget, source);
        if (!page) return;
        const QList<TerminalWidget *> panes = page->findChildren<TerminalWidget *>();
        for (TerminalWidget *t : panes) {
            if (t == source) continue;
            const QByteArray bytes = event ? t->encodeKey(event) : data;
            if (!bytes.isEmpty()) t->receiveBroadcast(bytes, event);
        }
    });

    // Trigger signals
    connect(terminal, &TerminalWidget::triggerFired, this, &MainWindow::onTriggerFired);

    connect(terminal, &TerminalWidget::commandForHistory, this,
            [this, terminal](CommandLedger::Entry entry) {
        entry.tab = m_tabSessionIds.value(tabPageOf(m_tabWidget, terminal));
        m_commandLedger.record(std::move(entry));
    });

#ifdef ANTS_LUA_PLUGINS
    // 0.6.9 — forward shell-integration + iTerm2 hooks out as plugin events.
    // command_finished payload: "exit_code=N&duration_ms=N" (URL-form so
    // plugins can parse with a simple split — no escaping needed). ANTS-7083
    // — "duration_ms=N" alone when the D carried no exit code. The signal is
    // emitted synchronously from the parse, so the grid still holds that D.
    connect(terminal, &TerminalWidget::commandFinished, this,
            [this, terminal](int exitCode, qint64 durationMs) {
        if (m_pluginManager) {
            const QString duration = QStringLiteral("duration_ms=%1").arg(durationMs);
            m_pluginManager->fireEvent(PluginEvent::CommandFinished,
                terminal->lastExitCodeKnown()
                    ? QStringLiteral("exit_code=%1&").arg(exitCode) + duration
                    : duration);
        }
    });
    // ANTS-4272 — output, line, prompt and keypress. The filter lets the
    // terminal skip each emit and its work when no plugin listens with the
    // permission the event needs.
    terminal->setPluginEventFilter([this](PluginEvent e) {
        return m_pluginManager && m_pluginManager->wants(e);
    });
    const auto forwardPluginEvent = [this](PluginEvent e) {
        return [this, e](const QString &data) {
            if (m_pluginManager) m_pluginManager->fireEvent(e, data);
        };
    };
    connect(terminal, &TerminalWidget::pluginOutput, this,
            forwardPluginEvent(PluginEvent::Output));
    connect(terminal, &TerminalWidget::pluginLine, this,
            forwardPluginEvent(PluginEvent::Line));
    connect(terminal, &TerminalWidget::pluginPrompt, this,
            forwardPluginEvent(PluginEvent::Prompt));
    connect(terminal, &TerminalWidget::pluginKey, this,
            forwardPluginEvent(PluginEvent::KeyPress));
    // user_var_changed payload: "NAME=value" (raw — names are already
    // identifier-shaped per the OSC 1337 SetUserVar spec).
    connect(terminal, &TerminalWidget::userVarChanged, this,
            [this](const QString &name, const QString &value) {
        if (m_pluginManager) {
            m_pluginManager->fireEvent(PluginEvent::UserVarChanged,
                                        name + QStringLiteral("=") + value);
        }
    });
    // 0.7.0 — surface OSC 133 forgery attempts in the status bar so the
    // user sees an in-terminal process trying to spoof prompt markers.
    // Throttled grid-side (5 s) so a tight forgery loop can't spam the bar.
    connect(terminal, &TerminalWidget::osc133ForgeryDetected, this,
            [this](int count) {
        showStatusMessage(
            QStringLiteral("⚠ OSC 133 forgery detected (count: %1) — an in-terminal "
                           "process tried to spoof a shell-integration marker").arg(count),
            5000);
    });
    // run_script trigger action: route the matched substring to plugins as a
    // PaletteAction event with the action id as payload. Plugins listening
    // for the matching id can dispatch their own logic.
    connect(terminal, &TerminalWidget::triggerRunScript, this,
            [this](const QString &actionId, const QString &matched) {
        if (m_pluginManager) {
            // Broadcast — any plugin can react; payload "actionId\tmatched"
            // gives the plugin both the dispatch key and the captured text.
            m_pluginManager->fireEvent(PluginEvent::PaletteAction,
                                        actionId + QStringLiteral("\t") + matched);
        }
    });
#endif

    // OSC 9;4 progress reporting — show a small colored dot as the tab icon.
    // ConEmu / Microsoft Terminal convention.
    connect(terminal, &TerminalWidget::progressChanged, this,
            [this, terminal](int state, int /*percent*/) {
        QWidget *page = tabPageOf(m_tabWidget, terminal);
        if (!page) return;
        if (state < 0 || state > 4) return;
        const int tabIdx = m_tabWidget->indexOf(page);
        // ANTS-8107 — the tab's dot says it already.
        if (const auto status = terminal->programStatus();
            status && status->percent >= 0 && !m_coloredTabBar->indicatorAt(tabIdx).program.isEmpty())
            state = 0;

        // ANTS-5079 — the icon depends only on the state, so skip repainting
        // it on every percent. Recorded on the tab page, not the pane, so a
        // pane in a split tab still redraws it after another pane cleared it.
        const QVariant drawn = page->property("antsProgressIconState");
        if (drawn.isValid() && drawn.toInt() == state) return;
        page->setProperty("antsProgressIconState", state);

        if (state == 0) {
            m_tabWidget->setTabIcon(tabIdx, QIcon());
            return;
        }
        QColor dot;
        switch (state) {
            case 1: dot = QColor(0x89, 0xB4, 0xFA); break; // Normal — blue
            case 2: dot = QColor(0xF3, 0x8B, 0xA8); break; // Error — red
            case 3: dot = QColor(0xB4, 0xBE, 0xFE); break; // Indeterminate — lavender
            default: dot = QColor(0xF9, 0xE2, 0xAF); break; // Warning — yellow
        }
        QPixmap pm(12, 12);
        pm.fill(Qt::transparent);
        QPainter pp(&pm);
        pp.setRenderHint(QPainter::Antialiasing);
        pp.setBrush(dot);
        pp.setPen(Qt::NoPen);
        pp.drawEllipse(1, 1, 10, 10);
        pp.end();
        m_tabWidget->setTabIcon(tabIdx, QIcon(pm));
    });

    connect(terminal, &TerminalWidget::programStatusChanged, this,
            &MainWindow::noteProgramStatus);

    // ANTS-7219 — m_claudeDrawings exists once the Claude panel was opened.
    connect(terminal, &TerminalWidget::pictureReceived, this,
            [this, terminal](quint32 id, const QImage &picture) {
        if (m_claudeDrawings) m_claudeDrawings->offer(terminal, id, picture);
    });

    // Desktop notifications (OSC 9/777)
    connect(terminal, &TerminalWidget::desktopNotification, this,
            [this](const QString &title, const QString &body) {
        // Only show notification if window is not focused (avoid distracting the user)
        if (!isActiveWindow())
            showDesktopNotification(title, body);
    });

    // ANTS-5151 — logging or recording refused for want of owner-only perms.
    // Shown in the window, not as a desktop notification: the user is looking
    // at it when they switch capture on.
    connect(terminal, &TerminalWidget::captureFailed, this,
            [this](const QString &message) { showStatusMessage(message, 8000); });
    connect(terminal, &TerminalWidget::clipboardWriteBlocked, this, [this] {
        showStatusMessage(QStringLiteral("A program tried to change your clipboard from a pane you "
                                         "were not in, so Ants left it as it was"), 8000);
    });

    connect(terminal, &TerminalWidget::contextMenuOpening, this,
            [this, terminal](QMenu *menu) { offerFreshClaudeStart(terminal, menu); });
    connect(terminal, &TerminalWidget::commandMenuOpening, this,
            [this, terminal](QMenu *menu, quint64 blockId) { offerOutputToClaude(terminal, blockId, menu); });
    connect(terminal, &TerminalWidget::referenceActivated, this,
            [this, terminal](const terminalref::Reference &reference) {
        openReference(terminal, reference);
    });

    // Apply highlight and trigger rules from config
    terminal->setHighlightRules(m_config.highlightRules());
    terminal->setTriggerRules(m_config.triggerRules());

    // Error detection — show failed command in status bar
    connect(terminal, &TerminalWidget::commandFailed, this, [this](int exitCode, const QString &output) {
        if (m_claudeStatusBarController)
            m_claudeStatusBarController->setError(QString("Exit %1").arg(exitCode),
                                                  output.left(500),
                                                  10000);
    });

    // Claude Code permission detection → status bar notification
    connect(terminal, &TerminalWidget::claudePermissionDetected, this,
            [this, terminal](const QString &rawRule) {
        showScrollScanPermissionButton(terminal, rawRule);
    });
    // ANTS-7843 — a background tab has no button to put its light out. A
    // question now on screen keeps the tab lit.
    connect(terminal, &TerminalWidget::claudePermissionCleared, this,
            [this, terminal]() {
        const pid_t pid = m_claudeTabTracker ? terminal->shellPid() : pid_t(0);
        if (pid > 0 && !terminal->claudeQuestionActive())
            m_claudeTabTracker->markShellAwaitingInput(pid, false);
    });

    // ANTS-1858 — AskUserQuestion / selection-prompt detection. Unlike
    // the permission path above there is no rule and no allow/deny
    // button: Claude is blocked on the user's choice, so we light the
    // owning tab's "awaiting input" dot + the "Claude: prompting" label
    // and nothing else. Routed by the emitting terminal pointer (no
    // session-id needed). A background tab lights too: the scanner emits
    // only when the question appears, so a dropped signal is never resent.
    connect(terminal, &TerminalWidget::claudeQuestionDetected, this,
            [this, terminal]() {
        const pid_t pid =
            (terminal && m_claudeTabTracker) ? terminal->shellPid() : pid_t(0);
        if (pid > 0)
            m_claudeTabTracker->markShellAwaitingInput(pid, true);
        if (m_claudeStatusBarController)
            m_claudeStatusBarController->setPromptActive(true);
    });
    connect(terminal, &TerminalWidget::claudeQuestionCleared, this,
            [this, terminal]() {
        const pid_t pid =
            (terminal && m_claudeTabTracker) ? terminal->shellPid() : pid_t(0);
        if (pid > 0)
            m_claudeTabTracker->markShellAwaitingInput(pid, false);
        if (m_claudeStatusBarController)
            m_claudeStatusBarController->setPromptActive(false);
    });

    // ANTS-1858 follow-up — reliable hook-driven clear for the question
    // dot, mirroring the permission path's toolFinished / sessionStopped
    // belt (ClaudeStatusBarController::showPermissionPrompt). The
    // footer-gone debounce in checkForClaudePermissionPrompt can't
    // complete while Claude streams output (the trailing-edge detect
    // timer rarely fires N=3 times), so the dot would stay red after
    // the user answered. An AskUserQuestion is a mid-turn tool call:
    // PostToolUse (→ toolFinished) fires the instant it is answered and
    // Stop (→ sessionStopped) at end-of-turn — neither fires while the
    // question is still on screen, so this never clears prematurely.
    // clearClaudeQuestionPrompt no-ops unless a question is active and
    // resets the sticky flag so the next question re-lights.
    // ANTS-6636 — every terminal hears these signals, so each clears only
    // when its shell owns the hook's session. An untracked session falls
    // back to the focused tab, as the detected handler above does.
    if (m_claudeIntegration) {
        const auto ownsHookSession = [this, terminal]() {
            const pid_t owner = m_claudeTabTracker
                ? m_claudeTabTracker->shellForSessionId(
                      m_claudeIntegration->lastHookSessionId())
                : pid_t(0);
            if (owner > 0) return owner == terminal->shellPid();
            return terminal == focusedTerminal() || terminal == currentTerminal();
        };
        connect(m_claudeIntegration, &ClaudeIntegration::toolFinished,
                terminal, [terminal, ownsHookSession](const QString &, bool) {
            if (ownsHookSession()) terminal->clearClaudeQuestionPrompt();
        });
        connect(m_claudeIntegration, &ClaudeIntegration::sessionStopped,
                terminal, [terminal, ownsHookSession](const QString &) {
            if (ownsHookSession()) terminal->clearClaudeQuestionPrompt();
        });
        // ANTS-7917 — the hooks say when a question opens and ends, for any
        // session and whichever tab is focused. Only the tab whose shell owns
        // the session acts; an untracked session is left to the footer scan.
        connect(m_claudeIntegration, &ClaudeIntegration::questionPending,
                terminal, [this, terminal](const QString &sessionId, bool pending) {
            if (!pending && !terminal->claudeQuestionActive()) return;
            const pid_t owner = m_claudeTabTracker
                ? m_claudeTabTracker->shellForSessionId(sessionId) : pid_t(0);
            if (owner <= 0 || owner != terminal->shellPid()) return;
            if (pending) terminal->markClaudeQuestionPending();
            else terminal->clearClaudeQuestionPrompt();
        });
    }
    terminal->setClaudeBusy(true);  // Until the first shell probe.
    // ANTS-7917 — nobody is waiting once this tab's Claude has gone, and a
    // question a hook lit has no closing hook when Claude is killed mid-way.
    if (m_claudeTabTracker) {
        connect(m_claudeTabTracker, &ClaudeTabTracker::shellStateChanged,
                terminal, [this, terminal](pid_t pid) {
            if (pid != terminal->shellPid()) return;
            const auto state = m_claudeTabTracker->shellState(pid).state;
            terminal->setClaudeBusy(state != ClaudeState::Idle && state != ClaudeState::NotRunning);
            if (terminal->claudeQuestionActive() && state == ClaudeState::NotRunning)
                terminal->clearClaudeQuestionPrompt();
        });
        // ANTS-7918 — Claude Code's own status says when it starts and stops
        // waiting on the user, whatever the hooks and the screen showed.
        connect(m_claudeTabTracker, &ClaudeTabTracker::claudeWaitingChanged,
                terminal, [this, terminal](pid_t pid, bool waiting) {
            if (pid != terminal->shellPid()) return;
            // A permission prompt already lights the tab and keeps its rule.
            if (waiting && !m_claudeTabTracker->shellState(pid).awaitingInput)
                terminal->markClaudeQuestionPending();
            else if (!waiting)
                terminal->clearClaudeQuestionPrompt();
        });
    }
}

void MainWindow::firePluginTabEvent(bool created, int tabIndex, bool split) {
#ifdef ANTS_LUA_PLUGINS
    // ANTS-4272 — fire-and-forget like every event but keypress (ANTS-1750
    // § 2.6). URL-form payload, as command_finished's, so a plugin can split it.
    if (!m_pluginManager) return;
    m_pluginManager->fireEvent(
        created ? PluginEvent::TabCreated : PluginEvent::TabClosed,
        QStringLiteral("index=%1&split=%2").arg(tabIndex).arg(split ? 1 : 0));
#else
    Q_UNUSED(created) Q_UNUSED(tabIndex) Q_UNUSED(split)
#endif
}

TerminalWidget *MainWindow::addShellTab(const QString &tabId) {
    auto *terminal = createTerminal();
    connectTerminal(terminal);
    m_tabWidget->addTab(terminal, "Shell");
    m_tabSessionIds[terminal] = tabId;
    return terminal;
}

TerminalWidget *MainWindow::openShellTab(const QString &cwd, bool *shellStarted,
                                         bool background) {
    // An empty cwd inherits the focused terminal's.
    QString startDir = cwd;
    if (startDir.isEmpty()) {
        if (auto *prev = focusedTerminal())
            startDir = prev->shellCwd();
        else if (auto *fallback = currentTerminal())
            startDir = fallback->shellCwd();
    }

    auto *terminal = addShellTab(QUuid::createUuid().toString(QUuid::WithoutBraces));
    const int idx = m_tabWidget->indexOf(terminal);
    if (!background) m_tabWidget->setCurrentIndex(idx);

    // The tab stays when the shell fails; the caller is told.
    const bool started = terminal->startShell(startDir, m_config.shellCommand());
    if (shellStarted) *shellStarted = started;
    if (!started) showStatusMessage("Failed to start shell!");
    if (!background) terminal->setFocus();

    // Track shell process for Claude Code integration, which follows the
    // current tab.
    if (m_claudeIntegration && !background)
        m_claudeIntegration->setShellPid(terminal->shellPid());
    trackTerminalShell(terminal);

    updateTabBarVisibility();
    firePluginTabEvent(true, idx, false);

    // ANTS-1159 — persist the new tab in the on-disk order immediately, so
    // a crash in the next 30 s window doesn't lose it. saveTabOrderOnly's
    // own guards short-circuit when sessionPersistence is off or during
    // the 5 s uptime floor.
    saveTabOrderOnly();
    return terminal;
}

void MainWindow::newTab() {
    openShellTab(QString());
}

void MainWindow::onSshConnect(const QString &sshCommand, bool inNewTab) {
    if (inNewTab) {
        newTab();
    }
    auto *t = focusedTerminal();
    if (t) {
        // Small delay to let shell start
        // ANTS-5079 — guarded like newTabForRemote's settle timer: the tab
        // can close inside the 200 ms.
        QPointer<TerminalWidget> guard(t);
        QTimer::singleShot(200, this, [guard, sshCommand]() {
            if (guard) guard->writeCommand(sshCommand);
        });
    }
}

void MainWindow::splitCurrentPane(Qt::Orientation orientation) {
    TerminalWidget *current = focusedTerminal();
    if (!current) return;

    // Create new terminal
    auto *newTerm = createTerminal();
    connectTerminal(newTerm);

    QWidget *parent = current->parentWidget();
    QSplitter *parentSplitter = qobject_cast<QSplitter *>(parent);

    if (parentSplitter) {
        // Already in a splitter — add new pane alongside current
        int idx = parentSplitter->indexOf(current);
        if (parentSplitter->orientation() == orientation) {
            // Same orientation — just insert next to it
            parentSplitter->insertWidget(idx + 1, newTerm);
        } else {
            // Different orientation — need to nest a new splitter
            auto *newSplitter = new QSplitter(orientation);
            parentSplitter->insertWidget(idx, newSplitter);
            panemove::insertPane(*newSplitter, 0, current);
            newSplitter->addWidget(newTerm);
        }
    } else {
        // Current terminal is the direct tab widget content
        int tabIdx = m_tabWidget->indexOf(current);
        if (tabIdx < 0) return;

        auto *splitter = new QSplitter(orientation);

        // The session id, pin and full title are keyed on the tab root; left
        // on `current` they were lost, and the label reset to "Shell".
        moveTabRootKeys(current, splitter);
        panemove::replaceTabPage(*m_tabWidget, tabIdx, splitter, [&] {
            panemove::insertPane(*splitter, 0, current);
            splitter->addWidget(newTerm);
        });
        m_tabWidget->setCurrentIndex(tabIdx);
    }

    if (!newTerm->startShell(QString(), m_config.shellCommand())) {
        showStatusMessage("Failed to start shell!");
    }
    // ANTS-5079 — a split pane's shell is tracked like a tab's, so Claude in
    // it lights the tab dot and its tasks are counted.
    trackTerminalShell(newTerm);
    newTerm->setFocus();
    firePluginTabEvent(true, m_tabWidget->currentIndex(), true);
}

void MainWindow::splitHorizontal() {
    splitCurrentPane(Qt::Vertical); // Vertical splitter = horizontal split (panes stacked)
}

void MainWindow::splitVertical() {
    splitCurrentPane(Qt::Horizontal); // Horizontal splitter = vertical split (panes side by side)
}

void MainWindow::trackTerminalShell(TerminalWidget *terminal) {
    const pid_t pid = terminal ? terminal->shellPid() : 0;
    if (pid <= 0) return;
    if (m_claudeTabTracker) {
        m_claudeTabTracker->trackShell(pid);
        const auto state = m_claudeTabTracker->shellState(pid).state;
        terminal->setClaudeBusy(state != ClaudeState::Idle && state != ClaudeState::NotRunning);
    }
    if (m_claudeStatusBarController) m_claudeStatusBarController->trackBgShell(pid);
}

void MainWindow::releaseTerminalShell(TerminalWidget *terminal) {
    if (!terminal) return;
    // shellPid() is -1 once the PTY has reaped an exited shell; fall back
    // to the PID recorded at start so the trackers still release it.
    pid_t pid = terminal->shellPid();
    if (pid <= 0) pid = terminal->lastShellPid();
    if (pid <= 0) return;
    if (m_claudeTabTracker) m_claudeTabTracker->untrackShell(pid);
    if (m_permissionNotices) m_permissionNotices->endWait(pid);
    if (m_waitAlerts) m_waitAlerts->noteChange();
    if (m_claudeStatusBarController) m_claudeStatusBarController->untrackBgShell(pid);
    // ANTS-1131 — also prune the ClaudeIntegration plan-mode cache for the
    // PID, so Linux PID reuse cannot hand a new shell a stale plan-mode flag.
    if (m_claudeIntegration) m_claudeIntegration->forgetShell(pid);
}

void MainWindow::closeFocusedPane() {
    TerminalWidget *focused = focusedTerminal();
    if (!focused) return;

    QSplitter *parent = findParentSplitter(focused);
    if (!parent) {
        // Only terminal in the tab -- close tab
        closeCurrentTab();
        return;
    }

    removePane(focused, m_tabWidget->currentWidget());

    // Focus the next available terminal
    if (auto *t = focusedTerminal()) {
        t->setFocus();
    } else if (auto *t2 = currentTerminal()) {
        t2->setFocus();
    }
}

void MainWindow::removePane(TerminalWidget *pane, QWidget *tabPage) {
    releaseTerminalShell(pane);  // ANTS-5079
    firePluginTabEvent(false, m_tabWidget->indexOf(tabPage), true);
    pane->setParent(nullptr);
    pane->deleteLater();
    cleanupEmptySplitters(tabPage);
    noteProgramStatus();
}

QSplitter *MainWindow::findParentSplitter(QWidget *w) const {
    if (!w) return nullptr;
    return qobject_cast<QSplitter *>(w->parentWidget());
}

void MainWindow::cleanupEmptySplitters(QWidget *tabRoot) {  // NOLINT(misc-no-recursion): one level per pane split the user made
    if (!tabRoot) return;

    // Recursively clean up splitters with 0 or 1 children
    auto *splitter = qobject_cast<QSplitter *>(tabRoot);
    if (!splitter) return;

    // First, recurse into children
    for (int i = splitter->count() - 1; i >= 0; --i) {
        auto *childSplitter = qobject_cast<QSplitter *>(splitter->widget(i));
        if (childSplitter) cleanupEmptySplitters(childSplitter);
    }

    if (splitter->count() == 0) {
        // Empty splitter — close the tab
        int idx = m_tabWidget->indexOf(splitter);
        if (idx >= 0) closeTab(idx);
    } else if (splitter->count() == 1) {
        // Only one child left — promote it
        QWidget *child = splitter->widget(0);
        QSplitter *parentSplitter = qobject_cast<QSplitter *>(splitter->parentWidget());

        if (parentSplitter) {
            int idx = parentSplitter->indexOf(splitter);
            panemove::insertPane(*parentSplitter, idx, child);
            splitter->setParent(nullptr);
            splitter->deleteLater();
        } else {
            // This splitter is the tab root
            int tabIdx = m_tabWidget->indexOf(splitter);
            if (tabIdx >= 0) {
                moveTabRootKeys(splitter, child);
                // ANTS-6636 — a shell exiting in a background tab must not
                // switch the user to that tab.
                QWidget *wasCurrent = m_tabWidget->currentWidget();

                panemove::replaceTabPage(*m_tabWidget, tabIdx, child, [&] {
                    child->setParent(nullptr);
                    splitter->setParent(nullptr);
                });
                m_tabWidget->setCurrentWidget(wasCurrent == splitter ? child : wasCurrent);
                splitter->deleteLater();
            }
        }
    }
}

void MainWindow::moveTabRootKeys(QWidget *from, QWidget *to) {
    const QString sessionId = m_tabSessionIds.take(from);
    if (!sessionId.isEmpty()) m_tabSessionIds.insert(to, sessionId);
    if (m_tabTitlePins.contains(from))
        m_tabTitlePins.insert(to, m_tabTitlePins.take(from));
    if (m_tabFullTitles.contains(from))
        m_tabFullTitles.insert(to, m_tabFullTitles.take(from));
}

TerminalWidget *MainWindow::focusedTerminal() const {
    // ANTS-1911 — scope focus tracking to the CURRENTLY-SELECTED tab's
    // subtree. Pre-1911 the function walked QApplication::focusWidget()
    // first and only fell back to currentTerminal() when the walk
    // returned nullptr — but `QApplication::focusWidget()` is the
    // *global* focus across all windows, so a sibling tab whose
    // terminal still held keyboard focus (Qt does not always move
    // focus on a mouse-driven tab switch) could be returned even when
    // the user's *visually-current* tab is different. The status bar's
    // Claude chip + state label, the model chips, and a handful of
    // other callers ride this resolver — and a wrong-tab read leaks
    // the other tab's Claude state into the focused tab's chrome
    // (user report 2026-05-28 screenshots, ROADMAP ANTS-1911).
    //
    // The fix: get the current tab's root widget, then only accept a
    // QApplication::focusWidget() that lives inside that subtree.
    // Within-tab split-pane focus still resolves to the focused pane;
    // an unrelated tab's focus is rejected so the chrome stays
    // anchored to what the user sees.
    QWidget *currentTabRoot = m_tabWidget
        ? m_tabWidget->currentWidget() : nullptr;
    if (!currentTabRoot) return nullptr;
    QWidget *focused = QApplication::focusWidget();
    if (focused) {
        // ancestorOf accepts the widget itself as well.
        for (QWidget *w = focused; w; w = w->parentWidget()) {
            if (w == currentTabRoot) {
                // Focus is inside the current tab — walk up from
                // `focused` to find the enclosing TerminalWidget (so
                // a child line-edit or inner subwidget resolves to
                // its terminal).
                for (QWidget *p = focused; p; p = p->parentWidget()) {
                    if (auto *t = qobject_cast<TerminalWidget *>(p)) {
                        return t;
                    }
                }
                break;  // current-tab subtree but no terminal up the chain
            }
        }
    }
    // Fallback (no in-tab focus, or focus is in a foreign tab/window):
    // resolve to the visually-current tab's terminal so the chrome
    // tracks the user's view, not Qt's stale focus.
    return activeTerminalInTab(currentTabRoot);
}

QString MainWindow::focusedCwdOrCurrentPath() const {
    QString cwd;
    if (auto *t = focusedTerminal()) cwd = t->shellCwd();
    return cwd.isEmpty() ? QDir::currentPath() : cwd;
}

// ANTS-5223 — the page of `tabs` holding `w`: `w` itself or the ancestor the
// tab widget lists. Null when `w` is in no tab.
QWidget *mainwindowdetail::tabPageOf(const QTabWidget *tabs, QWidget *w) {
    if (!tabs) return nullptr;
    for (; w; w = w->parentWidget()) {
        if (tabs->indexOf(w) >= 0) return w;
    }
    return nullptr;
}

// For a given tab root (a TerminalWidget or a QSplitter of panes), return the
// "active" terminal — the pane that holds the focus, or held it last while the
// focus is in another tab or window; else the first one in the subtree.
TerminalWidget *mainwindowdetail::activeTerminalInTab(QWidget *root) {
    if (!root) return nullptr;
    if (auto *t = qobject_cast<TerminalWidget *>(root)) return t;
    for (QWidget *w = root->focusWidget(); w && w != root; w = w->parentWidget())
        if (auto *t = qobject_cast<TerminalWidget *>(w)) return t;
    return root->findChild<TerminalWidget *>();
}

void MainWindow::closeTab(int index) {
    if (m_tabWidget->count() <= 1) {
        close();
        return;
    }

    QWidget *w = m_tabWidget->widget(index);
    if (!w) return;

    // Confirm-on-close (ANTS-1102): if the tab's shell has any non-shell
    // descendant running (vim, top, claude, tail -f, ...), ask before
    // tearing down. The dialog is async (Wayland-correct non-modal
    // pattern); confirmation calls performTabClose(idx) on Close-anyway.
    // ANTS-6636 — every pane of a split tab, as closeEvent checks every
    // pane of the window.
    if (m_config.confirmCloseWithProcesses()) {
        QList<TerminalWidget *> panes = w->findChildren<TerminalWidget *>(QString());
        if (auto *single = qobject_cast<TerminalWidget *>(w)) panes.prepend(single);
        for (TerminalWidget *term : panes) {
            const QString descendant = term->shellPid() > 0
                ? firstNonShellDescendant(term->shellPid()) : QString();
            if (!descendant.isEmpty()) {
                showCloseTabConfirmDialog(w, descendant);
                return;
            }
        }
    }

    performTabClose(index);
}

void MainWindow::performTabClose(int index) {
    QWidget *w = m_tabWidget->widget(index);
    if (!w) return;

    // Save info for undo-close-tab — prefer the focused pane for split layouts
    TerminalWidget *term = activeTerminalInTab(w);
    if (term) {
        ClosedTabInfo info;
        info.cwd = shellFolderOf(term);
        info.title = m_tabWidget->tabText(index);
        m_closedTabs.prepend(info);
        if (m_closedTabs.size() > 10) m_closedTabs.removeLast();
    }

    // Drop any persisted tab-colour entry before we forget the UUID —
    // otherwise the config would accumulate orphan entries for closed
    // tabs that no future tab will ever re-use (UUIDs are unique).
    {
        const QString tabId = m_tabSessionIds.value(w);
        if (!tabId.isEmpty()) {
            QJsonObject groups = m_config.tabGroups();
            if (groups.contains(tabId)) {
                groups.remove(tabId);
                m_config.setTabGroups(groups);
            }
        }
        // ANTS-5654 — and its session file, so no later restore can bring
        // the closed tab back.
        if (!tabId.isEmpty()) SessionManager::removeSession(tabId);
    }

    // Release every pane's Claude tracker entries BEFORE removeTab — once
    // the widget is detached we can't recover the shell PIDs. ANTS-5079: a
    // split tab holds several terminals, and only the active one used to be
    // released, leaving the rest in all three trackers.
    QList<TerminalWidget *> panes = w->findChildren<TerminalWidget *>(QString());
    if (auto *single = qobject_cast<TerminalWidget *>(w)) panes.prepend(single);
    QSet<QString> closedFolders;
    for (auto *pane : panes) {
        // Window teardown runs while hidden. A shell exit also closes its tab.
        if (isVisible() && !qobject_cast<TerminalWidget *>(sender()))
            closedFolders.insert(shellFolderOf(pane));
        releaseTerminalShell(pane);
    }

    m_tabSessionIds.remove(w);
    m_tabTitlePins.remove(w);  // free pin alongside session id
    m_sleepingTabs.remove(term);
    m_tabFullTitles.remove(w);
    m_tabWidget->removeTab(index);
    w->deleteLater();
    firePluginTabEvent(false, index, false);

    updateTabBarVisibility();

    if (auto *t = currentTerminal()) {
        t->setFocus();
    }

    // ANTS-1159 — persist the post-close order so a crash within
    // the next 30 s timer window doesn't resurrect the closed tab.
    saveTabOrderOnly();
    for (const auto &folder : closedFolders)
        if (!folder.isEmpty()) finishWorktreeSession(folder, true);
}

void MainWindow::startWorktreeSession() {
    auto *pane = focusedTerminal();
    const QString folder = pane ? shellFolderOf(pane) : QString();
    onFutureFinished(runOnGlobalPool([folder] { return WorktreeSession::prepare(folder); }),
                     this, [this](const QFuture<WorktreeSession::Start> &done) {
        if (!isVisible()) return;
        const auto plan = done.result();
        if (!plan.error.isEmpty()) {
            showStatusMessage(plan.error, 5000);
            return;
        }
        auto *dialog = new WorktreeSessionDialog(plan, this);
        connect(dialog, &WorktreeSessionDialog::sessionReady, this,
                [this](const QString &path, const QString &title) {
            const int index = newTabForRemote(path, claudeLaunch(path) + "\n");
            setTabTitleForRemote(index, title);
        });
        dialog->show();
    });
}

void MainWindow::finishWorktreeSession(const QString &folder, bool afterClose) {
    onFutureFinished(runOnGlobalPool([folder] { return WorktreeSession::inspect(folder); }),
                     this, [this, afterClose](const QFuture<WorktreeSession::State> &done) {
        if (!isVisible()) return;
        const auto state = done.result();
        if (!state.error.isEmpty()) {
            if (!afterClose) showStatusMessage(state.error, 5000);
            return;
        }
        const auto shells = [this] { return colonySpawnFactsForRemote().shellCwds; };
        if (afterClose && WorktreeSession::inUse(state, shells())) return;
        for (auto *window : QApplication::topLevelWidgets()) {
            auto *open = qobject_cast<WorktreeFinishDialog *>(window);
            if (open && open->folder() == state.root) {
                open->raise();
                open->activateWindow();
                return;
            }
        }
        auto *dialog = new WorktreeFinishDialog(state, shells, this);
        connect(dialog, &WorktreeFinishDialog::folderRemoved, this,
                [this](const QString &note) { showStatusMessage(note, 7000); });
        dialog->show();
    });
}

namespace {

// The dialog both close paths ask with (ANTS-1102 tab, ANTS-5120 window).
// Non-modal on purpose: a heap QDialog with WA_DeleteOnClose and show(),
// never exec() (QTBUG-79126, 0.7.50). dialogs.md D1–D4 chrome (ANTS-5123).
// `what` is "Tab" or "Window": it names the widgets and the remembered size.
// The caller wires "Close anyway"; Cancel, the default, just closes it.
struct CloseConfirmDialog {
    QDialog *dlg;
    QCheckBox *dontAsk;
    QPushButton *cancelBtn;
    QPushButton *closeBtn;
};

CloseConfirmDialog buildCloseConfirmDialog(QWidget *parent, const QString &what,
                                           const QString &title, const QString &body,
                                           const QString &accessibleName,
                                           const QString &dontAskText) {
    auto *dlg = new QDialog(parent);
    dlg->setAttribute(Qt::WA_DeleteOnClose);
    dlg->setWindowTitle(title);
    dlg->setObjectName(QStringLiteral("confirmClose%1Dialog").arg(what));
    auto chrome = DialogChrome::install(dlg, QString(), /*resizable=*/true,
                                        QStringLiteral("Close%1ConfirmDialog").arg(what));
    auto *layout = new QVBoxLayout(chrome.contentArea);

    auto *label = new QLabel(body, dlg);
    label->setObjectName(QStringLiteral("confirmClose%1Body").arg(what));
    label->setTextFormat(Qt::RichText);
    label->setWordWrap(true);
    label->setAccessibleName(accessibleName);
    label->setAccessibleDescription(body);

    auto *dontAsk = new QCheckBox(dontAskText, dlg);
    dontAsk->setObjectName(QStringLiteral("confirmClose%1DontAsk").arg(what));

    auto *btnRow = new QHBoxLayout;
    btnRow->addStretch();
    auto *cancelBtn = new QPushButton(
        QCoreApplication::translate("MainWindow", "Cancel"), dlg);
    cancelBtn->setObjectName(QStringLiteral("confirmClose%1CancelBtn").arg(what));
    cancelBtn->setDefault(true);
    cancelBtn->setAutoDefault(true);
    auto *closeBtn = new QPushButton(
        QCoreApplication::translate("MainWindow", "Close anyway"), dlg);
    closeBtn->setObjectName(QStringLiteral("confirmClose%1ProceedBtn").arg(what));
    btnRow->addWidget(cancelBtn);
    btnRow->addWidget(closeBtn);

    layout->addWidget(label);
    layout->addWidget(dontAsk);
    layout->addLayout(btnRow);
    QObject::connect(cancelBtn, &QPushButton::clicked, dlg, &QDialog::close);

    dlg->show();
    dlg->raise();
    dlg->activateWindow();
    return {dlg, dontAsk, cancelBtn, closeBtn};
}

}  // namespace

void MainWindow::showCloseTabConfirmDialog(QWidget *tabWidget,
                                           const QString &processName) {
    const CloseConfirmDialog d = buildCloseConfirmDialog(
        this, QStringLiteral("Tab"), tr("Close tab?"),
        tr("This tab is running <b>%1</b>.<br>Close anyway? Long-running "
           "processes will be terminated.")
            .arg(processName.toHtmlEscaped()),
        tr("Confirm tab close"),
        tr("Don't ask again (close tabs silently in future)"));

    // Track the actual widget; the index can shift if other tabs close
    // while this dialog is open.
    QPointer<QWidget> widgetRef(tabWidget);
    connect(d.closeBtn, &QPushButton::clicked, this,
        [this, dlg = d.dlg, dontAsk = d.dontAsk, widgetRef]() {
            if (dontAsk->isChecked())
                m_config.setConfirmCloseWithProcesses(false);
            dlg->close();
            if (!widgetRef) return;
            const int idx = m_tabWidget->indexOf(widgetRef);
            if (idx >= 0) performTabClose(idx);
        });
}

// ANTS-5120 — the window-close counterpart of showCloseTabConfirmDialog,
// with the same "don't ask again" setting.
void MainWindow::showCloseWindowConfirmDialog(const QString &processName) {
    const CloseConfirmDialog d = buildCloseConfirmDialog(
        this, QStringLiteral("Window"), tr("Close window?"),
        tr("This window is running <b>%1</b>.<br>Close anyway? Every program "
           "in its tabs will be terminated.")
            .arg(processName.toHtmlEscaped()),
        tr("Confirm window close"),
        tr("Don't ask again (close silently in future)"));

    // ANTS-5560 — a cancelled close also cancels a pending Restart now.
    // ANTS-6636 — every way out but Close anyway (Cancel, Escape, the title
    // bar's close) rejects the dialog; Close anyway sets the flag first.
    connect(d.dlg, &QDialog::rejected, this, [this] {
        if (!m_closeConfirmed) g_relaunchOnQuit = false;
    });
    connect(d.closeBtn, &QPushButton::clicked, this,
        [this, dlg = d.dlg, dontAsk = d.dontAsk]() {
            if (dontAsk->isChecked())
                m_config.setConfirmCloseWithProcesses(false);
            m_closeConfirmed = true;
            dlg->close();
            close();
        });
}

void MainWindow::closeCurrentTab() {
    closeTab(m_tabWidget->currentIndex());
}

void MainWindow::onTabChanged(int index) {
    // All per-tab status-bar state — branch chip, process name,
    // notification slot, Claude state, Review Changes button, Add-to-
    // allowlist button — funnels through a single refresh point so
    // nothing bleeds from the previous tab. See
    // refreshStatusBarForActiveTab() for the lifecycle contract.
    // ANTS-5225, ANTS-7934 — a sleeping tab's history is decoded on a worker
    // so the switch does not freeze the window; wakeRestoredTab starts its
    // shell and refreshes the title and status bar when it lands.
    beginTabWake(terminalAtTab(index));
    auto *t = focusedTerminal();
    if (t) {
        t->setFocus();
        onTitleChanged(t->shellTitle());
    }
    refreshStatusBarForActiveTab();

#ifdef ANTS_LUA_PLUGINS
    // 0.6.9 — fire `pane_focused` so plugins can swap context (per-pane
    // status, badge, ssh-connection-aware behavior). Today this fires on
    // tab switches; once split-pane focus tracking lands the same event
    // covers within-tab pane changes without further plugin churn.
    if (m_pluginManager) {
        QString tabTitle = (index >= 0 && index < m_tabWidget->count())
                           ? m_tabWidget->tabText(index) : QString();
        m_pluginManager->fireEvent(PluginEvent::PaneFocused, tabTitle);
    }
#endif
}

TerminalWidget *MainWindow::currentTerminal() const {
    // Prefer the focused pane so split layouts dispatch commands correctly;
    // falls back to the first pane in the tab subtree.
    return activeTerminalInTab(m_tabWidget->currentWidget());
}

TerminalWidget *MainWindow::terminalAtTab(int index) const {
    if (index < 0 || index >= m_tabWidget->count()) return nullptr;
    return activeTerminalInTab(m_tabWidget->widget(index));
}

// ANTS-4932 § 2.4 — the terminal's root provider. Every read is of tab
// state, so each one marshals to the GUI thread: the verbs that call it run
// on the dispatch worker. A refused marshal (shutdown) answers "nothing".
namespace {
class MainWindowRootProvider final : public ants::RootProvider {
public:
    explicit MainWindowRootProvider(const MainWindow *w) : m_w(w) {}
    QString fallbackRoot() const override {
        const MainWindow *w = m_w;
        const auto cwd = ants::onGuiThread([w]() -> QString {
            auto *t = w->focusedTerminal();
            return t ? t->shellCwd() : QString();
        });
        return cwd ? *cwd : QString();
    }
    QString fallbackRoadmapPath() const override {
        const MainWindow *w = m_w;
        const auto p = ants::onGuiThread(
            [w]() { return w->roadmapPathForRemote(); });
        return p ? *p : QString();
    }
    std::optional<int> fallbackTab() const override {
        const MainWindow *w = m_w;
        const auto i = ants::onGuiThread(
            [w]() { return w->currentTabIndexForRemote(); });
        if (i && *i >= 0) return i;
        return std::nullopt;
    }
    ants::ResolvedRoot::Source fallbackSource() const override {
        return ants::ResolvedRoot::Source::EmptyFallback;
    }
    std::optional<int> tabForCwd(const QString &canonical) const override {
        // ANTS-2132 — snapshot every tab's cwd in ONE marshal, then
        // canonicalise here: QFileInfo is thread-safe, the widget reads are
        // not. Index order is kept, so INV-5's lowest-index tie-break holds.
        const MainWindow *w = m_w;
        const auto snap = ants::onGuiThread([w]() {
            QList<QPair<int, QString>> v;
            for (int i = 0; i < w->tabCount(); ++i) {
                if (auto *t = w->terminalAtTab(i))
                    v.append(QPair<int, QString>(i, t->shellCwd()));
            }
            return v;
        });
        if (!snap) return std::nullopt;
        for (const auto &entry : *snap) {
            if (entry.second.isEmpty()) continue;
            const QString c = QFileInfo(entry.second).canonicalFilePath();
            if (!c.isEmpty() && c == canonical) return entry.first;
        }
        return std::nullopt;
    }
private:
    const MainWindow *m_w;
};
}  // namespace

std::unique_ptr<ants::RootProvider> MainWindow::makeRootProvider(
        const MainWindow *w) {
    return std::make_unique<MainWindowRootProvider>(w);
}

// ANTS-1392 — caller_cwd-anchored terminal lookup. Walks every tab
// (including split-pane subtrees via activeTerminalInTab) for a
// terminal whose canonical shellCwd matches the canonical callerCwd.
// First match wins.
//
// ANTS-1396 — contract split, by caller_cwd:
//   1. caller_cwd is empty  → fall back to focusedTerminal()
//      (preserves the pre-ANTS-1392 contract for tools invoked
//      without the arg). ServerCwd, which only a host with no tabs
//      reports, is grouped here with EmptyFallback.
//   2. caller_cwd given, matches a tab → return that tab.
//   3. caller_cwd given, NO matching tab (NoMatch), or a path that does
//      not exist (Unresolvable) → return nullptr (do NOT
//      fall back to focused). A caller that names a specific cwd
//      is asking for *that* project's data; silently substituting
//      whatever happens to be focused leaks cross-project data
//      (the originating report was `get_git_status` returning the
//      Ants Terminal repo while the caller's cwd was a different
//      project with no Ants tab open).
//
// Callers null-check the return.
TerminalWidget *MainWindow::terminalForCaller(const QString &callerCwd) const {
    // ANTS-1401 — single source of truth. The decision tree
    // ANTS-1396 introduced now lives in `ants::resolveCallerCwdRoot`
    // (declared in resolvedroot.h, defined alongside the
    // `resolveRootCanonical` overloads in remotecontrol.cpp). This
    // function maps the tagged variant back to a TerminalWidget *.
    const ants::ResolvedRoot rr =
        ants::resolveCallerCwdRoot(m_rootProvider.get(), callerCwd);
    switch (rr.source) {
        case ants::ResolvedRoot::Source::EmptyFallback:
        case ants::ResolvedRoot::Source::ServerCwd:
            // Case 1 — legacy back-compat. Accessor may return nullptr
            // if no tab is focused; preserve that shape unchanged.
            return focusedTerminal();
        case ants::ResolvedRoot::Source::ExplicitMatch:
            // Case 2: caller_cwd canonicalises and matches an open tab.
            return rr.tabIndex ? terminalAtTab(*rr.tabIndex) : nullptr;
        case ants::ResolvedRoot::Source::NoMatch:
        case ants::ResolvedRoot::Source::Unresolvable:
            // Case 3: explicit caller_cwd, no match → nullptr.
            //         Unresolvable path also degrades to nullptr.
            return nullptr;
    }
    return nullptr;  // -Wreturn-type
}

int MainWindow::tabCount() const {
    return m_tabWidget->count();
}

int MainWindow::currentTabIndexForRemote() const {
    return m_tabWidget->currentIndex();
}

bool MainWindow::setTabTitleForRemote(int index, const QString &title) {
    if (index < 0 || index >= m_tabWidget->count()) return false;
    // ANTS-5225 — a sleeping tab writes no session file, so its new pin
    // would be lost at the next restart.
    wakeRestoredTab(terminalAtTab(index));
    QWidget *w = m_tabWidget->widget(index);
    if (title.isEmpty()) {
        // Clear the pin and refresh immediately. Two cases:
        //   - tabTitleFormat != "title" → updateTabTitles() does the
        //     work for us based on cwd / process.
        //   - tabTitleFormat == "title" → updateTabTitles bails;
        //     we have to restore the most recent shell-provided title
        //     manually, otherwise the pinned label sits there until
        //     the *next* OSC 0/2 fires (which may be never on a
        //     quiet prompt). Pull it from the active terminal's
        //     `shellTitle()` cache (the same value the titleChanged
        //     signal would have set).
        m_tabTitlePins.remove(w);
        updateTabTitles();
        if (m_config.tabTitleFormat() == "title") {
            if (auto *term = activeTerminalInTab(w)) {
                QString shellTitle = term->shellTitle();
                if (shellTitle.isEmpty()) shellTitle = "Shell";
                setTabLabel(index, shellTitle);
            }
        }
    } else {
        // Pin the label. The titleChanged handler and updateTabTitles
        // both check the pin map before calling setTabText, so the
        // value sticks across both the per-shell signal and the 2 s
        // refresh tick. setTabLabel shortens long labels so the tab
        // strip does not balloon.
        m_tabTitlePins[w] = title;
        setTabLabel(index, title);
    }
    return true;
}

bool MainWindow::selectTabForRemote(int index) {
    if (index < 0 || index >= m_tabWidget->count()) return false;
    m_tabWidget->setCurrentIndex(index);
    // Refocus the new tab's terminal so follow-up send-text calls
    // without an explicit tab field land on this pane. Without the
    // explicit setFocus the keyboard focus can stay on whatever
    // widget (menubar, search bar, dialog button) owned it at
    // switch-time.
    if (auto *term = activeTerminalInTab(m_tabWidget->widget(index))) {
        term->setFocus();
    }
    return true;
}

int MainWindow::newTabForRemote(const QString &cwd, const QString &command,
                                bool *shellStarted, bool background) {
    bool started = false;
    TerminalWidget *terminal = openShellTab(cwd, &started, background);
    if (shellStarted) *shellStarted = started;
    const int idx = m_tabWidget->indexOf(terminal);

    // No command is queued into a tab whose shell failed.
    if (started && !command.isEmpty()) {
        // 200 ms settle before writing — same timing the SSH-manager
        // wiring uses (onSshConnect) because the shell child needs a
        // moment to finish its init before it can accept input reliably.
        // Use sendToPty (raw bytes) rather than writeCommand: the
        // caller owns the trailing newline, matching send-text
        // semantics. `launch` is the rc command that auto-appends
        // newlines for the convenience case; `new-tab` stays
        // byte-faithful so a script can write partial lines or
        // include control sequences.
        QPointer<TerminalWidget> guard(terminal);
        QByteArray cmdBytes = command.toUtf8();
        if (background) m_untypedTabs.insert(terminal, cwd);
        QTimer::singleShot(200, this, [this, terminal, guard, cmdBytes]() {
            m_untypedTabs.remove(terminal);   // as a key only
            if (guard) guard->sendToPty(cmdBytes);
        });
    }
    return idx;
}

QString MainWindow::shellFolderOf(TerminalWidget *pane) const {
    if (const auto it = m_untypedTabs.constFind(pane); it != m_untypedTabs.cend())
        return *it;
    if (const auto it = m_sleepingTabs.constFind(pane); it != m_sleepingTabs.cend())
        return it->cwd;
    return pane->shellCwd();
}

ColonySpawn::Facts MainWindow::colonySpawnFactsForRemote() const {
    ColonySpawn::Facts facts;
    for (const QWidget *top : QApplication::topLevelWidgets()) {
        const auto *window = qobject_cast<const MainWindow *>(top);
        if (!window) continue;
        for (TerminalWidget *pane : window->findChildren<TerminalWidget *>())
            if (const QString folder = window->shellFolderOf(pane); !folder.isEmpty())
                facts.shellCwds << folder;
    }
    facts.shell = Pty::resolveShell(m_config.shellCommand());
    facts.maxWorkers = m_config.colonyMaxWorkers();
    return facts;
}

QJsonArray MainWindow::tabListForRemote() const {
    // One JSON object per tab. `active: true` on exactly the tab that
    // `currentTerminal()` is inside, so a remote-control client can
    // tell which pane receives input by default. `cwd` reads the
    // focused terminal's shell cwd (via OSC 7 or /proc fallback); may
    // be empty when the shell hasn't sent OSC 7 yet and /proc is
    // unavailable (e.g. stale PID after fork).
    QJsonArray tabs;
    const int n = m_tabWidget->count();
    const int current = m_tabWidget->currentIndex();
    for (int i = 0; i < n; ++i) {
        QJsonObject t;
        t["index"] = i;
        t["title"] = m_tabWidget->tabText(i);
        t["active"] = (i == current);
        QString cwd;
        if (auto *term = activeTerminalInTab(m_tabWidget->widget(i))) {
            cwd = term->shellCwd();
        }
        t["cwd"] = cwd;
        tabs.append(t);
    }
    return tabs;
}

QJsonArray MainWindow::tabsAsJson() const {
    // Richer per-tab snapshot for the `tab-list` IPC verb (ANTS-1117).
    // Adds `shell_pid`, `claude_running`, and `color` on top of the
    // narrower `tabListForRemote` shape — keeps the existing `ls`
    // verb's contract unchanged for backward compat.
    QJsonArray tabs;
    const int n = m_tabWidget->count();
    for (int i = 0; i < n; ++i) {
        QJsonObject t;
        t["index"] = i;
        t["title"] = m_tabWidget->tabText(i);
        QString cwd;
        pid_t shellPid = 0;
        if (auto *term = activeTerminalInTab(m_tabWidget->widget(i))) {
            cwd = term->shellCwd();
            shellPid = term->shellPid();
        }
        t["cwd"] = cwd;
        t["shell_pid"] = qint64(shellPid);
        bool claudeRunning = false;
        if (m_claudeTabTracker && shellPid > 0) {
            // ANTS-1865 — the Claude state each tab shows, so a caller can
            // check it without looking at the tab strip. claude_state and
            // awaiting_input go through the resolver that colours the tab
            // (ANTS-7840); plan_mode and auditing are its other overlays.
            const auto ss = m_claudeTabTracker->shellState(shellPid);
            const claudestate::Resolved resolved = claudestate::fromShell(ss);
            claudeRunning = (ss.state != ClaudeState::NotRunning);
            t["claude_state"] = claudestate::stateName(resolved);
            t["awaiting_input"] =
                claudestate::display(resolved) == claudestate::Display::AwaitingInput;
            // Lean envelope: emit the boolean/string overlays only when set.
            if (ss.planMode) t["plan_mode"] = true;
            if (ss.auditing) t["auditing"] = true;
            if (ss.state == ClaudeState::ToolUse && !ss.tool.isEmpty())
                t["tool"] = ss.tool;
        }
        t["claude_running"] = claudeRunning;
        QString color;
        if (m_coloredTabBar) {
            const QColor c = m_coloredTabBar->tabColor(i);
            if (c.isValid()) color = c.name();
        }
        t["color"] = color;
        tabs.append(t);
    }
    return tabs;
}

const QString &MainWindow::roadmapPathForRemote() const {
    return m_roadmapPath;
}

void MainWindow::offerOutputToClaude(TerminalWidget *from, quint64 blockId, QMenu *menu) {
    QList<TerminalWidget *> chats = liveTerminals();
    chats.removeIf([this](TerminalWidget *t) {
        return !tabPageOf(m_tabWidget, t) || !m_claudeTabTracker || m_claudeTabTracker->claudePid(t->shellPid()) <= 0;
    });
    const QString label = tr("Give Output to Claude");
    const bool isOnlyOne = chats.size() == 1;
    QMenu *choices = chats.size() > 1 ? menu->addMenu(label) : menu;
    QHash<QString, int> panes;   // how many entries have a name so far: a split tab can hold two chats
    for (TerminalWidget *to : std::as_const(chats)) {
        QWidget *page = tabPageOf(m_tabWidget, to);
        QString name = m_tabFullTitles.value(page, m_tabWidget->tabText(m_tabWidget->indexOf(page)));
        if (const int nth = ++panes[name]; nth > 1) name += QStringLiteral(" (%1)").arg(nth);
        QAction *give = choices->addAction(isOnlyOne ? label : name.replace('&', QLatin1String("&&")));
        connect(give, &QAction::triggered, this,
                [this, blockId, from = QPointer<TerminalWidget>(from), to = QPointer<TerminalWidget>(to)] {
            if (from && to) giveOutputToClaude(from, blockId, to);
        });
    }
}

MainWindow::ChatState MainWindow::chatStateOf(TerminalWidget *pane) const {
    if (!pane) return ChatState::None;
    const claudestate::Display shown = claudestate::display(claudestate::forPid(m_claudeTabTracker, pane->shellPid()));
    if (shown == claudestate::Display::Hidden) return ChatState::None;
    // What is pasted now would go to the question.
    if (shown == claudestate::Display::AwaitingInput || pane->claudeQuestionActive()) return ChatState::Asking;
    return ChatState::Ready;
}

QString MainWindow::giveComments(TerminalWidget *to, const QList<diffcomments::Comment> &comments) {
    switch (chatStateOf(to)) {
    case ChatState::None: return tr("No Claude is running in the tab this window was opened from");
    case ChatState::Asking: return tr("Answer Claude's question first, then try again");
    case ChatState::Ready: break;
    }
    const auto clean = [hideSecrets = m_config.claudeMcpRedactSecrets()](const QString &text) {
        // A control character, or a carriage return, would reach Claude as a key press.
        QByteArray typed = RemoteControl::filterControlChars(text.toUtf8());
        typed.replace('\r', QByteArray());
        return RemoteControl::redactForClaude(QString::fromUtf8(typed), hideSecrets).text;
    };
    if (!to->pasteOwnText(diffcomments::message(comments, clean).toUtf8())) return tr("Claude is not ready for text yet. Try again in a moment");
    goToTerminal(to);
    return {};
}

void MainWindow::giveOutputToClaude(TerminalWidget *from, quint64 blockId, TerminalWidget *to) {
    const ChatState chat = chatStateOf(to);
    if (chat == ChatState::None) {
        showStatusMessage(tr("Nothing was given: Claude has ended in that tab"), 8000);
        return;
    }
    goToTerminal(to);
    if (chat == ChatState::Asking) {
        showStatusMessage(tr("Nothing was given: answer Claude's question first, then try again"), 8000);
        return;
    }
    std::optional<CommandBlock> block = from->commandBlock(blockId);
    if (!block) {
        showStatusMessage(tr("Nothing was given: the command is no longer in the tab's history"), 8000);
        return;
    }
    const bool hideSecrets = m_config.claudeMcpRedactSecrets();
    block->command = RemoteControl::redactForClaude(block->command, hideSecrets).text;
    block->output = RemoteControl::redactForClaude(block->output, hideSecrets).text;
    const QString path = CommandBlockFile::save(*block);
    if (path.isEmpty()) {
        showStatusMessage(tr("Nothing was given: the output could not be saved to a file"), 8000);
        return;
    }
    to->pasteToTerminal(CommandBlockFile::mention(*block, path).toUtf8());
}

void MainWindow::offerFreshClaudeStart(TerminalWidget *terminal, QMenu *menu) {
    const pid_t shell = terminal->shellPid();
    const pid_t claude = m_claudeTabTracker ? m_claudeTabTracker->claudePid(shell) : 0;
    if (claude <= 0) return;
    int linesSkipped = 0;
    const QString prompt = ClaudeFreshStart::promptFrom(
        terminal->selectedText(ClaudeFreshStart::kMaxPromptChars, &linesSkipped, true));
    if (prompt.isEmpty() || linesSkipped > 0) return;

    const ClaudeTabTracker::ShellState state = m_claudeTabTracker->shellState(shell);
    QString label = QStringLiteral("Start Fresh Claude Session With Selection");
    // /clear typed after a draft would be sent as part of it.
    const bool busy = state.state != ClaudeState::Idle || state.awaitingInput;
    const bool draft = terminal->mayHoldDraft();
    if (busy) label += QStringLiteral(" (Claude is busy)");
    else if (draft) label += QStringLiteral(" (you have typed something it would be sent with)");
    QAction *action = menu->addAction(label);
    action->setEnabled(!busy && !draft);

    const QPointer<TerminalWidget> tab(terminal);
    connect(action, &QAction::triggered, this, [this, tab, claude, prompt]() {
        if (!tab) return;
        ClaudeFreshStart::run(tab, {
            .type = [tab](const QByteArray &keys) { if (tab) tab->sendToPty(keys); },
            .submit = [tab](const QString &text) {
                if (tab) tab->pasteToTerminal(text.toUtf8(), /*submitAfter=*/true);
            },
            .session = [claude]() -> ClaudeFreshStart::Session {
                const auto now = ClaudeIntegration::recordedSession(
                    claude, ConfigPaths::claudeSessionsDir());
                return {now.id, now.idle};
            },
            .failed = [this](const QString &why) { showStatusMessage(why, 8000); },
        }, prompt);
    });
}
