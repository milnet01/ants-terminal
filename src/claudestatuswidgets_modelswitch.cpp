// ANTS-1677 claudestatuswidgets piece 2/2 — the user's model switch: sending /model, confirming Claude Code's dialog, and the queued chip click
#include "claudestatuswidgets.h"

#include <QPointer>
#include <QPushButton>
#include <QString>
#include <QStringLiteral>
#include <QTabWidget>
#include <QTimer>

#include "claudetabtracker.h"
#include "modelswitchconfirm.h"
#include "terminalwidget.h"
#include "claudestatuswidgets_internal.h"

using namespace claudestatuswidgetsdetail;

// ANTS-1912 — submit with `\r` (CR, what Enter sends on a PTY), not `\n`.
// Claude Code's composer takes `\n` as a literal newline and does not submit,
// which leaves `/model <tier>` waiting for the user.
void ClaudeStatusBarController::sendModelSwitch(TerminalWidget *term,
                                                const QString &tier) {
    term->sendToPty(
        (QStringLiteral("/model ") + tier + QStringLiteral("\r")).toUtf8());
    performModelSwitchHandshake(term);
}

// ANTS-1924 / ANTS-1920 — shared PTY handshake for both chip paths (a click
// that switches at once, and a queued one). sendModelSwitch has already typed
// `/model <tier>\r`; this confirms CC's "Switch model?" dialog.
//
// The confirm is output-driven: a blind timed CR fired whether or not the
// dialog had rendered, and when CC was slow to draw it the CR landed in the
// wrong place and left `/model <tier>` stranded in the composer (user report
// 2026-05-29). So we poll recentOutput for the dialog
// (ModelSwitchConfirm::switchConfirmVisible) and press ENTER — which confirms
// the pre-highlighted "Yes" row — only once it is actually visible, aborting
// cleanly (a single ESC, never a blind CR) if it never appears. No ESC goes
// out before the confirm: it would dismiss the very dialog we wait for.
void ClaudeStatusBarController::performModelSwitchHandshake(TerminalWidget *focused) {
    QPointer<TerminalWidget> g(focused);
    // ANTS-1951 — mark the handshake in-flight so maybeAutoConfirmUserModelSwitch
    // stands down (this path owns the confirm for the dialog it raised).
    m_modelHandshakeInFlight = true;
    // Delay the first poll one interval: `/model\r` was just injected, so the
    // dialog has not rendered yet — an immediate check would always miss.
    QPointer<ClaudeStatusBarController> self(this);
    QTimer::singleShot(kSwitchConfirmPollMs, this, [self, g]() {
        if (self) self->pollModelSwitchConfirm(g, 0);
    });
}

// ANTS-1920 — one poll tick of the output-driven confirm; see header.
void ClaudeStatusBarController::pollModelSwitchConfirm(
        const QPointer<TerminalWidget> &g, int attempt) {
    if (!g) {            // tab closed mid-poll — nothing to confirm.
        m_modelHandshakeInFlight = false;   // ANTS-1951 — release the gate.
        return;
    }

    if (ModelSwitchConfirm::switchConfirmVisible(
            g->recentOutput(kSwitchConfirmScanLines))) {
        g->sendToPty("\r");   // ENTER — confirms the pre-highlighted "Yes" row.
        m_modelHandshakeInFlight = false;   // ANTS-1951 — handshake resolved.
        // ANTS-2009 — mark THIS dialog instance confirmed so the unarmed
        // auto-confirm path (maybeAutoConfirmUserModelSwitch / the burst) does
        // not press ENTER a second time in the window between this \r and CC
        // clearing the "Switch model?" text from recentOutput. The latch
        // re-arms (set false) on the next tick once the dialog is gone.
        m_unarmedSwitchConfirmed = true;
        return;
    }

    if (attempt + 1 >= kSwitchConfirmMaxPolls) {
        // Dialog never rendered within the budget. Either `/model` switched
        // directly (no confirmation needed) or it stranded in the composer.
        // Send a single ESC to clear any stranded text — NOT a blind CR (the
        // exact failure mode ANTS-1920 fixes).
        g->sendToPty("\x1b");
        m_modelHandshakeInFlight = false;   // ANTS-1951 — budget exhausted.
        return;
    }

    QPointer<ClaudeStatusBarController> self(this);
    QTimer::singleShot(kSwitchConfirmPollMs, this, [self, g, attempt]() {
        if (self) self->pollModelSwitchConfirm(g, attempt + 1);
    });
}

// ANTS-1951 — auto-confirm a user-typed /model "Switch model?" dialog, on the
// 2 s status tick. Stands down while an Ants-initiated handshake owns the
// dialog, and presses ENTER at most once per dialog instance (latch cleared
// when the dialog clears). Nothing follows the ENTER: a prompt typed after it
// would start work the user did not ask for (ANTS-1958, ANTS-1959).
// ANTS-1955 — when the dialog has not yet rendered at tick time, arms a
// kSwitchConfirmPollMs-interval burst (pollUnarmedSwitchConfirm) so the dialog
// is confirmed within ~120 ms of rendering rather than up to 2 s later.
void ClaudeStatusBarController::maybeAutoConfirmUserModelSwitch() {
    if (m_unarmedPollActive) return;   // ANTS-1955 — burst already running

    auto *focused = m_focusedTerminalProvider
        ? m_focusedTerminalProvider() : nullptr;
    if (!focused) {
        m_unarmedSwitchConfirmed = false;
        return;
    }

    const bool visible = ModelSwitchConfirm::switchConfirmVisible(
        focused->recentOutput(kSwitchConfirmScanLines));
    if (!unarmedConfirmDue(focused, visible)) {
        if (!visible) m_unarmedSwitchConfirmed = false;  // dialog gone — re-arm
        // ANTS-1955 — arm a burst so a dialog that renders shortly after this
        // tick is caught at kSwitchConfirmPollMs granularity. ANTS-4944 —
        // only after a typed /model, or it polls the tail forever.
        if (ModelSwitchConfirm::shouldArmUnarmedPoll(
                visible, m_unarmedSwitchConfirmed, m_modelHandshakeInFlight,
                userTypedModelRecently(focused))) {
            m_unarmedPollActive = true;
            QPointer<ClaudeStatusBarController> self(this);
            QTimer::singleShot(kSwitchConfirmPollMs, this, [self]() {
                if (self) self->pollUnarmedSwitchConfirm(0);
            });
        }
        return;
    }

    focused->sendToPty("\r");   // ENTER — confirms the dialog.
    m_unarmedSwitchConfirmed = true;
}

bool ClaudeStatusBarController::unarmedConfirmDue(const TerminalWidget *focused,
                                                  bool visible) const {
    const ClaudeTabTracker::ShellState ss = shellStateOf(m_tracker, focused);
    return ModelSwitchConfirm::shouldAutoConfirmUnarmedSwitch(
        visible, m_modelHandshakeInFlight, m_unarmedSwitchConfirmed,
        ss.state != ClaudeState::NotRunning, ss.awaitingInput,
        userTypedModelRecently(focused));
}

// ANTS-1955 — short-poll burst for user-typed /model confirm. Mirrors
// pollModelSwitchConfirm but does NOT set m_modelHandshakeInFlight (this path
// does not own the dialog — it only presses ENTER if it finds one that was
// user-initiated). Budget: kSwitchConfirmMaxPolls × kSwitchConfirmPollMs (~1.9s).
void ClaudeStatusBarController::pollUnarmedSwitchConfirm(int attempt) {
    auto *focused = m_focusedTerminalProvider
        ? m_focusedTerminalProvider() : nullptr;
    if (!focused) {
        m_unarmedPollActive = false;
        return;
    }

    const bool visible = ModelSwitchConfirm::switchConfirmVisible(
        focused->recentOutput(kSwitchConfirmScanLines));
    if (unarmedConfirmDue(focused, visible)) {
        focused->sendToPty("\r");   // ENTER — confirms the dialog.
        m_unarmedSwitchConfirmed = true;
        m_unarmedPollActive = false;
        return;
    }

    if (!visible) m_unarmedSwitchConfirmed = false;  // re-arm for next dialog

    if (attempt + 1 >= kSwitchConfirmMaxPolls) {
        m_unarmedPollActive = false;  // budget exhausted
        return;
    }
    // m_unarmedPollActive stays true — burst is continuing
    QPointer<ClaudeStatusBarController> self(this);
    QTimer::singleShot(kSwitchConfirmPollMs, this, [self, attempt]() {
        if (self) self->pollUnarmedSwitchConfirm(attempt + 1);
    });
}

// ANTS-1915 — fire a deferred manual chip-switch once its owning shell is Idle.
void ClaudeStatusBarController::maybeFireDeferredChipSwitch(pid_t shellPid) {
    if (m_deferredChipTier.isEmpty() || shellPid != m_deferredChipShellPid)
        return;
    {
        const ClaudeTabTracker::ShellState ss =
            m_tracker ? m_tracker->shellState(shellPid)
                      : ClaudeTabTracker::ShellState{};
        // ANTS-6627 — the Claude the switch was queued for has ended, or
        // another one replaced it; a later Claude must not receive it.
        if (ss.state == ClaudeState::NotRunning
                || ss.claudeStartMs != m_deferredChipClaudeStartMs) {
            m_deferredChipTier.clear();
            m_deferredChipShellPid = 0;
            showRecommendTip(m_modelBtn);   // ANTS-6986, ANTS-7046
            return;
        }
        // Keep waiting while non-Idle OR a permission prompt is pending
        // (awaitingInput) — firing into the prompt would answer it instead of
        // switching (indie-review loop-2 2026-06-04).
        if (ss.state != ClaudeState::Idle || ss.awaitingInput)
            return;
    }

    // Resolve the terminal that owns this shell by PID, NOT by current focus:
    // the user may have moved to another tab while the turn finished, and the
    // /model + handshake must land on the PTY they clicked the chip for.
    TerminalWidget *term = nullptr;
    if (m_tabWidget && m_terminalAtTabProvider) {
        const int n = m_tabWidget->count();
        for (int i = 0; i < n; ++i) {
            auto *t = m_terminalAtTabProvider(i);
            if (t && t->shellPid() == shellPid) { term = t; break; }
        }
    }
    if (!term) {                 // tab closed before the turn ended — drop it.
        m_deferredChipTier.clear();
        m_deferredChipShellPid = 0;
        showRecommendTip(m_modelBtn);       // ANTS-6986, ANTS-7046
        return;
    }

    const QString tier = m_deferredChipTier;
    m_deferredChipTier.clear();
    m_deferredChipShellPid = 0;

    sendModelSwitch(term, tier);
    // As a click that switches at once does (onModelChipClicked), so the used
    // recommendation does not stay on the bar.
    if (m_modelBtn) {
        m_modelBtn->hide();
        m_modelBtn->setToolTip(QString());
    }
}
