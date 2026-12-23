// ANTS-1677 claudestatuswidgets piece 2/2 — the auto model switch: its tick, actuators, confirms, near-miss telemetry, surfacing, undo and outcome ledger
#include "claudestatuswidgets.h"

#include <QDateTime>
#include <limits>
#include <QFileInfo>
#include <QJsonObject>
#include <QObject>
#include <QPointer>
#include <QPushButton>
#include <QString>
#include <QStringLiteral>
#include <QStyle>
#include <QTabWidget>
#include <QTimer>
#include <algorithm>
#include <cmath>
// ANTS-1893 — ::kill(pid, 0) ESRCH dead-pid probe in onUndoSwitchClicked.
#include <sys/types.h>
#include <signal.h>
#include <cerrno>

#include "config.h"
#include "modelautoswitch.h"
#include "modelrecommender.h"
#include "modelswitchledger.h"
#include "modelnearmissledger.h"   // ANTS-1894 — near-miss telemetry sibling ledger
#include "claudeintegration.h"
#include "claudetabtracker.h"
#include "debuglog.h"
#include "terminalwidget.h"
#include "claudestatuswidgets_internal.h"

using namespace claudestatuswidgetsdetail;

// ANTS-1735 §2.3 — autonomous switcher tick. Runs on the 2 s status
// timer, alongside refreshModelChip. Default-off (INV-14): when
// claude.auto_model_switch is false it still runs the MCP gate, the
// first-run nudge and the pending-tier clear, then returns. When enabled,
// builds the Gate from the focused tab's tracker entry + scorer +
// keystroke-timing composerEmpty proxy and calls decide(). On act it would
// inject `/model <tier>\r` and append a ledger record, but the actuator is
// parked (ModelAutoSwitch::kAutoSwitchActuatorParked), so nothing is sent.
void ClaudeStatusBarController::refreshAutoModelSwitch()
{
    const Config &cfg = cachedConfig();  // ANTS-2116 — mtime-guarded reuse
    const QJsonObject autoCfg = cfg.claudeAutoModel();
    const bool enabled = cfg.claudeAutoModelSwitchEnabled();

    // With Ants MCP off the whole switcher stands down; cfg is re-read when
    // config.json changes, so the Settings toggle applies on the next tick.
    if (!cfg.claudeMcpEnabled()) return;

    auto *focused = m_focusedTerminalProvider
        ? m_focusedTerminalProvider() : nullptr;
    if (!focused || !m_tracker) return;
    const pid_t pid = focused->shellPid();
    if (pid <= 0) return;

    // The focused tab's own state, not the process-global currentState().
    const ClaudeTabTracker::ShellState s = m_tracker->shellState(pid);

    // Offer the opt-in once: the latch covers this process until MainWindow
    // saves claudeAutoModelNudgeShown.
    if (!enabled
        && !m_firstRunNudgeEmitted
        && !cfg.claudeAutoModelNudgeShown()
        && s.state != ClaudeState::NotRunning) {
        m_firstRunNudgeEmitted = true;
        emit firstRunNudgeRequested();
    }

    // A queued switch dies with the setting: with auto-switch off nothing will
    // fire it, so the pill must not keep showing the "(auto → X)" suffix.
    if (!enabled) {
        if (!m_autoSwitchPendingTier.isEmpty()) {
            m_autoSwitchPendingTier.clear();
            refreshModelStateChip();
        }
        return;
    }

    // Never type /model where it cannot land: a bare shell, an open
    // permission prompt, or a compaction (the chip click defers on it too).
    // decide()'s not-idle veto yields on a stale composer, so it cannot
    // stand in for this guard.
    if (s.state == ClaudeState::NotRunning || s.awaitingInput
        || s.state == ClaudeState::Compacting) return;

    // Score the focused transcript.
    const QString transcriptPath = focusedSessionPath(focused);
    if (transcriptPath.isEmpty()) return;
    const ModelRecommender::Result rec =
        ModelRecommender::score(transcriptPath, homeTierFromConfig());

    // A model outside the three tiers is the user's choice, not ours to move;
    // drop what was accruing. An empty id (no assistant turn yet) goes on.
    if (!rec.currentModel.isEmpty()
        && !ModelRecommender::isTierFamily(rec.currentModel)) {
        m_autoSwitchStability = ModelAutoSwitch::StabilityState{};
        if (!m_autoSwitchPendingTier.isEmpty()) {
            m_autoSwitchPendingTier.clear();
            refreshModelStateChip();
        }
        return;
    }

    // Before `current`: reconcileCurrentTier compares against this target.
    const QString floorStr = autoCfg.value("floor").toString(QStringLiteral("haiku"));
    const ModelRecommender::Tier floor =
        (floorStr == QLatin1String("sonnet"))
            ? ModelRecommender::Tier::Sonnet
            : ModelRecommender::Tier::Haiku;
    const ModelRecommender::Tier clampedTarget =
        ModelAutoSwitch::clampToFloor(rec.tier, floor);

    // A stale transcript reads as the tier last injected, only to stop the
    // same switch firing twice; see modelautoswitch.h.
    const ModelRecommender::Tier current = ModelAutoSwitch::reconcileCurrentTier(
        ModelRecommender::tierFromModelId(rec.currentModel),
        rec.currentModelFromCommand,
        rec.currentModelTsMs,
        m_autoSwitchLastTier,
        m_autoSwitchLastMs,
        clampedTarget);

    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();

    // Stability counts toward the clamped target against the reconciled
    // current; advanceStability holds its noise rules.
    m_autoSwitchStability = ModelAutoSwitch::advanceStability(
        m_autoSwitchStability, clampedTarget, current, nowMs);
    const ModelAutoSwitch::Gate gate = autoSwitchGate(
        focused, s.state, s.idleSinceMs, autoCfg, rec, current, floor, nowMs);
    const ModelAutoSwitch::Decision dec = ModelAutoSwitch::decide(gate);
    traceAutoSwitchTick(autoCfg, gate, dec, rec.reason);

    const QString projectRoot = focused->shellCwd();
    if (!dec.act) {
        noteAutoSwitchHeld(dec, gate, projectRoot, nowMs);
        return;
    }
    m_autoSwitchPendingTier.clear();   // switch is about to fire — clear intent

    // ANTS-2195 — parked-feature enforcement (see modelautoswitch.h). The
    // decision above (dec.act) and its near-miss telemetry still run, but the
    // keystroke-injection actuator stays disarmed in code until a safe switch API
    // exists — so a config-migration bug that flips claude.auto_model_switch on
    // can never re-arm it. Remove this guard only when un-parking the feature.
    if (ModelAutoSwitch::kAutoSwitchActuatorParked)
        return;

    // Act — INV-9 keeps tierArg derived solely from the enum.
    sendModelSwitch(focused, dec.tierArg);

    // ANTS-1893 — fire the firing-side surfacing (toast + chip-pulse
    // + Undo button) immediately after sendToPty, BEFORE the ledger
    // append. The helper is mute-toggle-aware (three Config bools);
    // when ALL three are off it's a single Config read + early
    // returns. Reads controller state at call time; does NOT write
    // any m_autoSwitchLastMs / m_autoSwitchStability / m_autoSwitchLastTier
    // fields — recordAutoSwitchFired below owns them.
    emitSwitchSurfacing(current, dec.recommendedTier, rec.reason,
                        focused, projectRoot, nowMs);

    recordAutoSwitchFired(focused, current, dec, rec.reason, nowMs);
}

// The gate decide() reads, from the focused shell and the tuning knobs in
// autoCfg. Also starts or clears the ToolUse timer the gate reads.
ModelAutoSwitch::Gate ClaudeStatusBarController::autoSwitchGate(
    TerminalWidget *focused, ClaudeState state, qint64 idleSinceMs,
    const QJsonObject &autoCfg, const ModelRecommender::Result &rec,
    ModelRecommender::Tier current, ModelRecommender::Tier floor, qint64 nowMs)
{
    // §2.4 — keystroke-timing composerEmpty proxy.
    const bool composerEmpty =
        focused->lastUserKeystrokeMs() < idleSinceMs;
    // A composer left untouched this long stops vetoing the switch
    // (claude.auto_model_composer_stale_ms; -1 uses kComposerStaleVetoMs).
    const qint64 lastKeystrokeMs = focused->lastUserKeystrokeMs();
    const qint64 composerStaleThresholdMs =
        static_cast<qint64>(autoCfg.value("composer_stale_ms").toInt(-1));

    const qint64 dwellMs = m_autoSwitchLastMs > 0
                               ? (nowMs - m_autoSwitchLastMs)
                               : kMaxDwellSentinel();

    // The configured dwell, stretched by conservatismMultiplierFor.
    const qint64 minDwellMsBase =
        static_cast<qint64>(autoCfg.value("min_dwell_sec").toInt(90)) * 1000;
    const double conservMult = conservatismMultiplierFor(
        focused->shellCwd(), nowMs, rec.isMechanical);
    const qint64 minDwellMs = static_cast<qint64>(
        static_cast<double>(minDwellMsBase) * conservMult);

    // A manual override cools down this project only; -1 means none on record.
    const QString projectRoot = focused->shellCwd();
    const qint64 lastOverrideMs =
        m_lastOverrideMsByProject.value(projectRoot, -1);
    const qint64 msSinceOverride =
        (lastOverrideMs > 0) ? (nowMs - lastOverrideMs) : -1;

    // The gate decide() reads. -1 in a ms field means "not known".
    ModelAutoSwitch::Gate gate;
    gate.enabled              = true;
    gate.focusedState         = state;
    gate.composerEmpty        = composerEmpty;
    gate.current              = current;
    gate.recommended          = rec.tier;
    gate.floor                = floor;
    gate.ticksTargetStable    = m_autoSwitchStability.ticksStable;
    gate.msSinceLastSwitch    = dwellMs;
    // decide() waits max(kMinDwellMs, this) between switches.
    gate.configuredMinDwellMs = minDwellMs;
    gate.msSinceLastOverride  = msSinceOverride;
    // Time since the last keystroke; -1 before the first one.
    gate.composerStaleMs      = (lastKeystrokeMs > 0)
        ? (nowMs - lastKeystrokeMs)
        : -1;
    // -1 = use kComposerStaleVetoMs.
    gate.composerStaleThresholdMs = composerStaleThresholdMs;
    // Time the focused shell has sat Idle; -1 when it is not Idle or has no
    // idleSinceMs stamp. Always set when Idle, because decide() never downgrades an idle session; only the
    // end-of-session ceiling is configurable, and idle_ceiling_sec <= 0 moves
    // it out of reach.
    const int idleCeilingSec = autoCfg.value("idle_ceiling_sec").toInt(
        static_cast<int>(ModelAutoSwitch::kIdleEndOfSessionMs / 1000));
    if (state == ClaudeState::Idle && idleSinceMs > 0)
        gate.idleElapsedMs = nowMs - idleSinceMs;
    gate.idleCeilingMs = (idleCeilingSec > 0)
        ? static_cast<qint64>(idleCeilingSec) * 1000
        : std::numeric_limits<qint64>::max();
    // How long the current ToolUse has run; -1 outside ToolUse. A long one
    // lifts the not-idle veto.
    if (state == ClaudeState::ToolUse) {
        if (m_toolUseSinceMs <= 0) m_toolUseSinceMs = nowMs;
        gate.toolUseElapsedMs = nowMs - m_toolUseSinceMs;
    } else {
        m_toolUseSinceMs = 0;
    }

    return gate;
}

void ClaudeStatusBarController::traceAutoSwitchTick(
    const QJsonObject &autoCfg, const ModelAutoSwitch::Gate &gate,
    const ModelAutoSwitch::Decision &dec, const QString &scoreReason)
{
    // ANTS-1976 — toggleable per-tick switcher trace. Off by default; enabled
    // via ANTS_DEBUG=autoswitch (env, at launch) or claude.auto_model_debug
    // (config, honoured live). The config flag force-enables the AutoSwitch
    // DebugLog category — one-way for the session so the sink stays open; the
    // env/menu routes toggle it freely. ANTS_LOG is a single bit-test when the
    // category is off, so there is no cost on the default path. `gate.enabled`
    // is omitted: refreshAutoModelSwitch returns before this when the switch is
    // off, so it is always true here — blockedBy[] carries the real near-miss
    // reasons. kSwitcherEpoch
    // travels with each line so traces are comparable only within a behaviour
    // generation.
    if (autoCfg.value("debug").toBool()
        && !DebugLog::enabled(DebugLog::AutoSwitch)) {
        DebugLog::setActive(DebugLog::active() | DebugLog::AutoSwitch);
    }
    ANTS_LOG(DebugLog::AutoSwitch,
        "tick epoch=%d state=%s composerEmpty=%d composerStaleMs=%lld "
        "toolUseMs=%lld current=%s target=%s act=%d tier=%s blockedBy=[%s] "
        "reason=%s",
        ModelSwitchLedger::kSwitcherEpoch,
        qPrintable(claudeStateName(gate.focusedState)),
        static_cast<int>(gate.composerEmpty),
        static_cast<long long>(gate.composerStaleMs),
        static_cast<long long>(gate.toolUseElapsedMs),
        qPrintable(ModelRecommender::tierName(gate.current)),
        qPrintable(ModelRecommender::tierName(dec.recommendedTier)),
        static_cast<int>(dec.act),
        qPrintable(dec.tierArg),
        qPrintable(dec.blockedBy.join(QLatin1Char(','))),
        qPrintable(scoreReason));
}

// decide() held the switch back.
void ClaudeStatusBarController::noteAutoSwitchHeld(
    const ModelAutoSwitch::Decision &dec, const ModelAutoSwitch::Gate &gate,
    const QString &projectRoot, qint64 nowMs)
{
    // ANTS-1894 — emit a near-miss record on signature change (INV-5/6).
    maybeEmitNearMiss(dec, gate, projectRoot, nowMs);
    // ANTS-1919 — pending-switch intent tracking. When the ONLY blocker is
    // composer_not_empty all other guards (dwell, stability, tier delta) are
    // already satisfied. Record the target tier so the status-bar can show a
    // "pending switch" annotation on the model chip and the intent is visible
    // to the user. The natural 2 s tick fires the switch as soon as the
    // composer empties — no extra polling needed.
    const bool onlyComposerBlocks =
        dec.blockedBy.size() == 1 &&
        dec.blockedBy.first() == QStringLiteral("composer_not_empty");
    if (onlyComposerBlocks) {
        // dec.tierArg is empty when act=false; use recommendedTier directly.
        m_autoSwitchPendingTier = ModelRecommender::tierName(dec.recommendedTier);
    } else {
        m_autoSwitchPendingTier.clear();
    }
}

// The switch fired: log it to the ledger and restart the dwell and stability.
void ClaudeStatusBarController::recordAutoSwitchFired(
    TerminalWidget *focused, ModelRecommender::Tier current,
    const ModelAutoSwitch::Decision &dec, const QString &scoreReason,
    qint64 nowMs)
{
    // Append ledger record (§2.5). Outcome is `pending:true` — filled
    // by a later tick once turns-on-to-tier accumulates.
    ModelSwitchLedger::Record ledgerRec;
    ledgerRec.ts        = ModelSwitchLedger::nowIso8601();
    ledgerRec.sessionId = m_integration ? m_integration->lastHookSessionId()
                                   : QString();
    ledgerRec.project   = focused->shellCwd();
    ledgerRec.fromTier  = ModelRecommender::tierName(current);
    ledgerRec.toTier    = dec.tierArg;
    ledgerRec.scoreReason = scoreReason;
    ledgerRec.trigger   = QStringLiteral("auto");
    ledgerRec.epoch     = ModelSwitchLedger::kSwitcherEpoch;   // ANTS-1941
    ledgerRec.outcome.pending = true;
    ModelSwitchLedger::appendRecord(
        ModelSwitchLedger::defaultLedgerPath(), ledgerRec);

    m_autoSwitchLastMs         = nowMs;
    // ANTS-1928 — clear the full stability accrual (ticksStable + reset-
    // hysteresis counter + tier-lock candidate) on every actual switch.
    m_autoSwitchStability      = ModelAutoSwitch::StabilityState{};
    m_autoSwitchPendingTier.clear();  // ANTS-1919 — switch fired; clear intent
    m_autoSwitchLastTier       = dec.tierArg;
}

// ANTS-1912 — submit with `\r` (CR, what Enter sends on a PTY), not `\n`.
// Claude Code's composer takes `\n` as a literal newline and does not submit,
// which leaves `/model <tier>` waiting for the user and self-vetoes the next
// auto tick on composer_not_empty (ANTS-1908).
void ClaudeStatusBarController::sendModelSwitch(TerminalWidget *term,
                                                const QString &tier) {
    term->sendToPty(
        (QStringLiteral("/model ") + tier + QStringLiteral("\r")).toUtf8());
    performModelSwitchHandshake(term);
}

void ClaudeStatusBarController::sendContinuationLater(TerminalWidget *term,
                                                      const QString &cont) {
    QPointer<TerminalWidget> g(term);
    QTimer::singleShot(kSwitchContinuationDelayMs, this, [g, cont]() {
        if (g) g->sendToPty((cont + QStringLiteral("\r")).toUtf8());
    });
}

// ANTS-1924 / ANTS-1920 — shared PTY handshake for every model-switch path
// (auto-switch, chip-click, deferred chip, undo). sendModelSwitch has already
// typed `/model <tier>\r`; this confirms CC's "Switch model?" dialog and then sends
// a continuation prompt so CC resumes its task.
//
// ANTS-1920 replaced the original blind sequence (ESC@250 + \r@400 +
// continuation@1500) with an output-driven confirm. The blind \r@400 fired
// whether or not the dialog had rendered: when CC was slow to draw it, the CR
// landed in the wrong place and left `/model <tier>` stranded in the composer
// (user report 2026-05-29 — model stayed on Sonnet). Now we poll recentOutput
// for the dialog (ModelAutoSwitch::switchConfirmVisible) and press ENTER —
// which confirms the pre-highlighted "Yes" row — only once it is actually
// visible, aborting cleanly (a single ESC, never a blind CR) if it never
// appears. The original pre-confirm ESC is dropped: every handshake path fires
// with an empty composer (the auto-switch gate queues on composer_not_empty;
// chip-click/undo defer while mid-turn), so there was no stale state to clear,
// and a pre-confirm ESC would have dismissed the very dialog we now wait for.
//
// All terminators are \r (CR, 0x0D). \n only inserts a newline in CC's input
// buffer without submitting (ANTS-1912). Continuation prompt text is read once
// here so an in-flight poll uses a stable value; empty prompt = no continuation.
void ClaudeStatusBarController::performModelSwitchHandshake(TerminalWidget *focused) {
    QPointer<TerminalWidget> g(focused);
    // ANTS-1951 — mark the handshake in-flight so maybeAutoConfirmUserModelSwitch
    // stands down (this path owns the confirm for the dialog it raised).
    m_modelHandshakeInFlight = true;
    // ANTS-1959 — billing safety: only send the "please continue" continuation
    // prompt when there is an ACTIVE turn for the switch-confirm to resume
    // (state == Thinking / ToolUse). If the shell is Idle, the turn already
    // finished — injecting "please continue" would START NEW WORK the user
    // never asked for, which on a depleted plan bills as unrequested extra
    // usage. So at idle we confirm the dialog but send NO continuation. This
    // covers every caller: an auto-switch fired mid-build resumes the build;
    // an auto-upgrade / deferred-chip / undo fired while idle starts nothing.
    const QString cont =
        inActiveTurn(m_tracker, focused ? focused->shellPid() : 0)
            ? cachedConfig().claudeAutoModelContinuationPrompt() : QString();
    // Delay the first poll one interval: `/model\r` was just injected, so the
    // dialog has not rendered yet — an immediate check would always miss.
    QPointer<ClaudeStatusBarController> self(this);
    QTimer::singleShot(kSwitchConfirmPollMs, this, [self, g, cont]() {
        if (self) self->pollModelSwitchConfirm(g, cont, 0);
    });
}

// ANTS-1920 — one poll tick of the output-driven confirm; see header.
void ClaudeStatusBarController::pollModelSwitchConfirm(
        const QPointer<TerminalWidget> &g, const QString &cont, int attempt) {
    if (!g) {            // tab closed mid-poll — nothing to confirm.
        m_modelHandshakeInFlight = false;   // ANTS-1951 — release the gate.
        return;
    }

    if (ModelAutoSwitch::switchConfirmVisible(
            g->recentOutput(kSwitchConfirmScanLines))) {
        g->sendToPty("\r");   // ENTER — confirms the pre-highlighted "Yes" row.
        m_modelHandshakeInFlight = false;   // ANTS-1951 — handshake resolved.
        // ANTS-2009 — mark THIS dialog instance confirmed so the unarmed
        // auto-confirm path (maybeAutoConfirmUserModelSwitch / the burst) does
        // not press ENTER a second time in the window between this \r and CC
        // clearing the "Switch model?" text from recentOutput. The latch
        // re-arms (set false) on the next tick once the dialog is gone.
        m_unarmedSwitchConfirmed = true;
        if (!cont.isEmpty()) sendContinuationLater(g, cont);
        return;
    }

    if (attempt + 1 >= kSwitchConfirmMaxPolls) {
        // Dialog never rendered within the budget. Either `/model` switched
        // directly (no confirmation needed) or it stranded in the composer.
        // Send a single ESC to clear any stranded text — NOT a blind CR (the
        // exact failure mode ANTS-1920 fixes) — and skip the continuation.
        g->sendToPty("\x1b");
        m_modelHandshakeInFlight = false;   // ANTS-1951 — budget exhausted.
        return;
    }

    QPointer<ClaudeStatusBarController> self(this);
    QTimer::singleShot(kSwitchConfirmPollMs, this, [self, g, cont, attempt]() {
        if (self) self->pollModelSwitchConfirm(g, cont, attempt + 1);
    });
}

// ANTS-1951 — auto-confirm a user-typed /model "Switch model?" dialog. Runs on
// the 2 s status tick independently of the auto-switch master toggle (a user
// who types /model wants the confirm regardless). Stands down while an
// Ants-initiated handshake owns the dialog, and presses ENTER at most once per
// dialog instance (latch cleared when the dialog clears).
// ANTS-1969 — confirm + continuation routed through sendUnarmedConfirm: it
// injects the continuation prompt only when auto mode is on AND a turn is
// active (so a mid-work /model resumes the task, while a one-off /model at idle
// or with auto mode off stays silent — ANTS-1958/1959).
// ANTS-1955 — when the dialog has not yet rendered at tick time, arms a
// kSwitchConfirmPollMs-interval burst (pollUnarmedSwitchConfirm) so the dialog
// is confirmed within ~120 ms of rendering rather than up to 2 s later.
void ClaudeStatusBarController::maybeAutoConfirmUserModelSwitch() {
    if (m_unarmedPollActive) return;   // ANTS-1955 — burst already running

    // ANTS-4457 — cachedConfig(), not a fresh Config. This runs on the 2 s
    // tick and can arm a kSwitchConfirmMaxPolls burst that reads the same
    // setting the same way: one tick plus one full burst was seventeen
    // open-read-parse cycles every two seconds — more than the five to seven
    // per tick ANTS-2116 removed, on the same timer, in the same file.
    const bool enabled = cachedConfig().claudeAutoModelConfirmUserSwitch();
    auto *focused = m_focusedTerminalProvider
        ? m_focusedTerminalProvider() : nullptr;
    if (!enabled || !focused) {
        m_unarmedSwitchConfirmed = false;
        return;
    }

    const bool visible = ModelAutoSwitch::switchConfirmVisible(
        focused->recentOutput(kSwitchConfirmScanLines));
    if (!unarmedConfirmDue(focused, enabled, visible)) {
        if (!visible) {
            m_unarmedSwitchConfirmed = false;  // dialog gone — re-arm
            // ANTS-1975 — also clear the direct-switch latch once the banner
            // is no longer in the recent output window.
            if (m_unarmedDirectSwitchContinuationSent) {
                const QString recent = focused->recentOutput(kSwitchConfirmScanLines);
                if (!ModelAutoSwitch::directModelSwitchVisible(recent))
                    m_unarmedDirectSwitchContinuationSent = false;
            }
        }
        // ANTS-1955 — arm a burst so a dialog that renders shortly after this
        // tick is caught at kSwitchConfirmPollMs granularity. ANTS-4944 —
        // only after a typed /model, or it polls the tail forever.
        if (ModelAutoSwitch::shouldArmUnarmedPoll(
                visible, m_unarmedSwitchConfirmed, m_modelHandshakeInFlight,
                userTypedModelRecently(focused))) {  // enabled: early return above
            m_unarmedPollActive = true;
            QPointer<ClaudeStatusBarController> self(this);
            QTimer::singleShot(kSwitchConfirmPollMs, this, [self]() {
                if (self) self->pollUnarmedSwitchConfirm(0);
            });
        }
        return;
    }

    sendUnarmedConfirm(focused);
    m_unarmedSwitchConfirmed = true;
}

bool ClaudeStatusBarController::unarmedConfirmDue(const TerminalWidget *focused,
                                                  bool enabled, bool visible) const {
    const ClaudeTabTracker::ShellState ss = shellStateOf(m_tracker, focused);
    return ModelAutoSwitch::shouldAutoConfirmUnarmedSwitch(
        visible, enabled, m_modelHandshakeInFlight, m_unarmedSwitchConfirmed,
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

    // ANTS-4457 — see maybeAutoConfirmUserModelSwitch; this is the body
    // that runs kSwitchConfirmMaxPolls times per burst.
    const bool enabled = cachedConfig().claudeAutoModelConfirmUserSwitch();
    const bool visible = ModelAutoSwitch::switchConfirmVisible(
        focused->recentOutput(kSwitchConfirmScanLines));
    if (unarmedConfirmDue(focused, enabled, visible)) {
        sendUnarmedConfirm(focused);
        m_unarmedSwitchConfirmed = true;
        m_unarmedPollActive = false;
        return;
    }

    if (!visible) m_unarmedSwitchConfirmed = false;  // re-arm for next dialog

    if (attempt + 1 < kSwitchConfirmMaxPolls) {
        QPointer<ClaudeStatusBarController> self(this);
        QTimer::singleShot(kSwitchConfirmPollMs, this, [self, attempt]() {
            if (self) self->pollUnarmedSwitchConfirm(attempt + 1);
        });
        // m_unarmedPollActive stays true — burst is continuing
    } else {
        // ANTS-1975 — budget exhausted and no dialog ever appeared. Check
        // whether CC switched directly (explicit `/model <tier>` — no dialog,
        // just a banner). When the banner is visible and auto mode is on, send
        // the continuation so the session resumes. Latch m_unarmedDirectSwitchContinuationSent
        // so a single burst fires at most one continuation; cleared on the 2-s
        // tick when the banner is no longer in recent output.
        if (!m_unarmedDirectSwitchContinuationSent) {
            const QString recent = focused->recentOutput(kSwitchConfirmScanLines);
            if (ModelAutoSwitch::directModelSwitchVisible(recent)) {
                const bool autoModeOn =
                    cachedConfig().claudeAutoModelSwitchEnabled();   // ANTS-4457
                // ANTS-2186 — gate the continuation on an active turn, identically
                // to sendUnarmedConfirm: a `/model` typed at idle (pre-picking a
                // model for later) must NOT inject a continuation and start an
                // unrequested billable turn (the ANTS-1959 invariant).
                if (ModelAutoSwitch::shouldContinueAfterDirectSwitch(
                        autoModeOn, inActiveTurn(m_tracker, focused->shellPid()))) {
                    const QString cont =                       // ANTS-4457
                        cachedConfig().claudeAutoModelContinuationPrompt();
                    if (!cont.isEmpty()) {
                        sendContinuationLater(focused, cont);
                        m_unarmedDirectSwitchContinuationSent = true;
                    }
                }
            }
        }
        m_unarmedPollActive = false;  // budget exhausted
    }
}

// ANTS-1969 — confirm a user-typed /model dialog, then resume work. ENTER
// confirms the pre-highlighted "Yes" row; the continuation prompt fires only
// when shouldContinueAfterUnarmedConfirm holds: auto mode ON (the user opted
// into "Ants drives the model") AND an active turn to resume. At idle the turn
// already finished, so injecting "please continue" would START unrequested
// billable work (ANTS-1959); when auto mode is OFF the user typed /model as a
// one-off and has their own next message ready (ANTS-1958). The active-turn
// read is inActiveTurn, shared with performModelSwitchHandshake.
void ClaudeStatusBarController::sendUnarmedConfirm(TerminalWidget *term) {
    if (!term) return;
    term->sendToPty("\r");   // ENTER — confirms the dialog.

    const Config &cfg = cachedConfig();
    const bool autoModeOn = cfg.claudeAutoModelSwitchEnabled();
    if (!ModelAutoSwitch::shouldContinueAfterUnarmedConfirm(
            autoModeOn, inActiveTurn(m_tracker, term->shellPid())))
        return;

    const QString cont = cfg.claudeAutoModelContinuationPrompt();
    if (!cont.isEmpty()) sendContinuationLater(term, cont);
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
    // ANTS-1890 / ANTS-1915 — seed the per-project override cool-down so the
    // autonomous switcher does not immediately undo this user-initiated switch
    // (mirrors the undo path).
    m_lastOverrideMsByProject[term->shellCwd()] =
        QDateTime::currentMSecsSinceEpoch();
    dropOldestKeys(m_lastOverrideMsByProject, kMaxProjectKeys);
    // As a click that switches at once does (onModelChipClicked), so the used
    // recommendation does not stay on the bar.
    if (m_modelBtn) {
        m_modelBtn->hide();
        m_modelBtn->setToolTip(QString());
    }
}

// Sentinel for "never switched yet" — large enough to clear any
// reasonable min-dwell on the first eligible tick.
qint64 ClaudeStatusBarController::kMaxDwellSentinel() {
    return 1LL << 50;
}

namespace claudestatuswidgetsdetail {

// ANTS-1894 — ClaudeState → lowercase snake_case JSON string. NEW helper
// (no equivalent in claudestateresolver — that switch maps to Display::*
// glyph enums, a different domain). One case per ClaudeState.
QString claudeStateName(ClaudeState s) {
    switch (s) {
        case ClaudeState::NotRunning: return QStringLiteral("not_running");
        case ClaudeState::Idle:       return QStringLiteral("idle");
        case ClaudeState::Thinking:   return QStringLiteral("thinking");
        case ClaudeState::ToolUse:    return QStringLiteral("tool_use");
        case ClaudeState::Compacting: return QStringLiteral("compacting");
    }
    return QStringLiteral("idle");   // unreachable; satisfies non-void return
}

// ANTS-1893 — Tier-to-capitalised-label for user-facing surfaces.
// Distinct from ModelRecommender::tierName() which returns the
// lowercase JSON / /model-command form. The Result.tier and on-disk
// ledger use the lowercase form; UI strings use this one.
QString tierTitle(ModelRecommender::Tier tier) {
    switch (tier) {
        case ModelRecommender::Tier::Haiku:  return QStringLiteral("Haiku");
        case ModelRecommender::Tier::Opus:   return QStringLiteral("Opus");
        default:                              return QStringLiteral("Sonnet");
    }
}

}  // namespace claudestatuswidgetsdetail

namespace {

// ANTS-1893 — Maps the recommender's `reason` field to a short
// user-facing label. The reason field comes in three shapes per
// `modelrecommender.cpp`: "default"
// (no-transcript fallback), "commit_intent" (hard override),
// or a space-joined token list from the scoring path. First match
// wins; the precedence is defensive against future reason-string
// reshapings (today commit_intent never appears alongside the
// scoring-path tokens — the override returns early). All labels
// are wrapped in tr() here (Qt i18n discipline); callers do not re-wrap.
QString shortenReason(const QString &reason) {
    if (reason.contains(QStringLiteral("commit_intent")))
        return QObject::tr("commit intent");
    if (reason.contains(QStringLiteral("mechanical")))
        return QObject::tr("mechanical");
    if (reason.contains(QStringLiteral("plan_keyword")))
        return QObject::tr("design / plan");
    if (reason.contains(QStringLiteral("many_writes")))
        return QObject::tr("many writes");
    if (reason.contains(QStringLiteral("long_prompts")))
        return QObject::tr("long prompts");
    if (reason.contains(QStringLiteral("tool_diversity")))
        return QObject::tr("varied tools");
    return QObject::tr("recommender");
}

}  // namespace

// ANTS-1940 — conservatism multiplier. The firing ledger (30-day window) is
// re-read at most once per TTL per project root; the multiplier is derived
// from the cached inputs on every tick, so isMechanical always counts.
double ClaudeStatusBarController::conservatismMultiplierFor(
        const QString &projectRoot,
        qint64         nowMs,
        bool           isMechanical)
{
    const auto stamp = m_conservatismStampMsByProject.constFind(projectRoot);
    if (stamp == m_conservatismStampMsByProject.constEnd()
        || nowMs - *stamp >= kConservatismTtlMs) {
        m_conservatismInputsByProject[projectRoot] = readConservatismInputs(projectRoot);
        m_conservatismStampMsByProject[projectRoot] = nowMs;
        for (const QString &k : dropOldestKeys(m_conservatismStampMsByProject, kMaxProjectKeys))
            m_conservatismInputsByProject.remove(k);
    }
    const ConservatismInputs in = m_conservatismInputsByProject.value(projectRoot);
    return ModelAutoSwitch::conservatismDwellMultiplier(
        in.measured, in.regret, in.floor, isMechanical);
}

ClaudeStatusBarController::ConservatismInputs
ClaudeStatusBarController::readConservatismInputs(const QString &projectRoot)
{
    ModelSwitchLedger::StatsConfig sc;
    sc.scope     = QStringLiteral("project");
    sc.windowDays = ModelSwitchLedger::kDefaultStatsWindowDays;   // ANTS-1942 — shared default
    sc.minEpoch  = ModelSwitchLedger::kSwitcherEpoch;   // ANTS-1941 — current-epoch only
    const QJsonObject env = ModelSwitchLedger::statsForScope(
        ModelSwitchLedger::defaultLedgerPath(), projectRoot, sc);

    ConservatismInputs in;
    in.measured = env.value(QStringLiteral("measured_downgrades")).toInt(0);
    in.floor    = env.value(QStringLiteral("headline_floor")).toInt(10);
    in.regret   = static_cast<int>(std::lround(
        env.value(QStringLiteral("regret_rate")).toDouble(0.0)));
    return in;
}

// ANTS-1894 — sole producer of near-miss records. Emits on signature change
// (INV-5) gated by a 5 s per-project floor (INV-6). dec.blockedBy must be
// non-empty (caller-enforced: this is called only on the !dec.act branch).
void ClaudeStatusBarController::maybeEmitNearMiss(
        const ModelAutoSwitch::Decision &dec,
        const ModelAutoSwitch::Gate     &gate,
        const QString                   &projectRoot,
        qint64                           nowMs,
        const QString                   &ledgerPathOverride)
{
    if (dec.blockedBy.isEmpty()) return;   // defensive — act must be false
    if (projectRoot.isEmpty())   return;   // can't key the throttle
    // ANTS-1946 INV-14 — target_equals_current means clamped recommendation
    // already equals current tier: no switch was ever possible. This is the
    // healthy idle default, not a blocked switch. Suppress without updating
    // throttle state so a later real near-miss can still fire unimpeded.
    if (dec.blockedBy.contains(QStringLiteral("target_equals_current"))) return;

    // Sort tokens for a stable, order-independent signature comparison.
    // The emitted record preserves the original (evaluation-order) sequence.
    QStringList sig = dec.blockedBy;
    std::sort(sig.begin(), sig.end());

    const QStringList lastSig = m_nearMissLastSigByProject.value(projectRoot);
    if (sig == lastSig) return;                          // INV-5 — same shape

    // INV-6 — 5 s floor measured against the last emit for THIS project.
    // When no prior emit exists (key absent), the first transition always
    // lands — there's nothing to throttle against.
    if (m_nearMissLastEmitMsByProject.contains(projectRoot)) {
        const qint64 lastMs = m_nearMissLastEmitMsByProject.value(projectRoot);
        if (nowMs - lastMs < kNearMissEmitFloorMs) return;
    }

    ModelNearMissLedger::Record r;
    r.ts                  = ModelSwitchLedger::nowIso8601();
    // m_integration is a ClaudeIntegration* member declared in this header.
    r.sessionId           = m_integration ? m_integration->lastHookSessionId() : QString();
    r.project             = projectRoot;
    r.currentTier         = ModelRecommender::tierName(dec.currentTier);
    r.recommendedTier     = ModelRecommender::tierName(dec.recommendedTier);
    r.blockedBy           = dec.blockedBy;       // original (evaluation) order
    r.composerEmpty       = gate.composerEmpty;
    r.focusedState        = claudeStateName(gate.focusedState);
    r.ticksTargetStable   = gate.ticksTargetStable;
    r.dwellMs             = gate.msSinceLastSwitch;
    r.msSinceLastOverride = gate.msSinceLastOverride;
    r.epoch               = ModelSwitchLedger::kSwitcherEpoch;  // ANTS-1954

    const QString ledgerPath = ledgerPathOverride.isEmpty()
        ? ModelNearMissLedger::defaultLedgerPath()
        : ledgerPathOverride;
    ModelNearMissLedger::appendRecord(ledgerPath, r);

    m_nearMissLastSigByProject[projectRoot]    = std::move(sig);
    m_nearMissLastEmitMsByProject[projectRoot] = nowMs;
    for (const QString &k : dropOldestKeys(m_nearMissLastEmitMsByProject, kMaxProjectKeys))
        m_nearMissLastSigByProject.remove(k);
}

// ANTS-1893 — fire the firing-side surfacing (toast + chip-pulse +
// Undo button) immediately after a live auto-switch fires. Reads
// controller state at call time but does NOT write
// refreshAutoModelSwitch-owned fields (m_autoSwitchLastMs etc.) —
// the firing-side caller still owns those after the helper returns.
void ClaudeStatusBarController::emitSwitchSurfacing(
        ModelRecommender::Tier fromTier,
        ModelRecommender::Tier toTier,
        const QString &scoreReason,
        TerminalWidget *focused,
        const QString &projectRoot,
        qint64 /*nowMs*/)
{
    if (!focused) return;
    const Config &cfg = cachedConfig();

    // (1) Toast — reuse the existing statusMessageRequested signal
    // that MainWindow routes into m_statusMessage. 6 s timeout is short enough
    // to clear before the next user turn but long enough to catch
    // with peripheral vision.
    if (cfg.claudeAutoModelToastEnabled()) {
        const QString body = tr("Ants switched: %1 → %2 (%3)")
            .arg(tierTitle(fromTier))
            .arg(tierTitle(toTier))
            .arg(shortenReason(scoreReason));
        emit statusMessageRequested(body, kSwitchToastTimeoutMs);
    }

    // (2) Chip-pulse — set the dynamic `pulse` property on
    // m_modelStateBtn and force a style repolish so QSS picks up
    // the [pulse="true"] attribute selector (Qt requirement). The
    // single-shot timer clears the property + repolishes after
    // kModelChipPulseMs (600 ms). A second pulse inside the window
    // restarts the timer; the property stays true throughout.
    if (cfg.claudeAutoModelChipPulseEnabled() && m_modelStateBtn) {
        m_modelStateBtn->setProperty("pulse", true);
        if (m_modelStateBtn->style()) {
            m_modelStateBtn->style()->unpolish(m_modelStateBtn);
            m_modelStateBtn->style()->polish(m_modelStateBtn);
        }
        if (!m_modelStatePulseTimer) {
            m_modelStatePulseTimer = new QTimer(this);
            m_modelStatePulseTimer->setSingleShot(true);
            connect(m_modelStatePulseTimer, &QTimer::timeout, this, [this]() {
                if (!m_modelStateBtn) return;
                m_modelStateBtn->setProperty("pulse", false);
                if (m_modelStateBtn->style()) {
                    m_modelStateBtn->style()->unpolish(m_modelStateBtn);
                    m_modelStateBtn->style()->polish(m_modelStateBtn);
                }
            });
        }
        m_modelStatePulseTimer->start(kModelChipPulseMs);
    }

    // (3) Undo button — show for kUndoVisibleMs (10 s). Pending
    // fields capture the project + shellPid at switch time so the
    // click handler can refuse the undo if the user switched tabs.
    // A second switch fired inside the window overwrites the pending
    // fields + restarts the timer (most-recent-undo only; see INV-9).
    if (cfg.claudeAutoModelUndoEnabled() && m_undoSwitchBtn) {
        m_undoSwitchBtn->setText(
            tr("Undo: back to %1").arg(tierTitle(fromTier)));
        m_undoSwitchPendingFromTier     = ModelRecommender::tierName(fromTier);
        m_undoSwitchPendingFromTierEnum = fromTier;
        m_undoSwitchPendingProject      = projectRoot;
        m_undoSwitchPendingShellPid     = focused->shellPid();
        m_undoSwitchBtn->show();
        if (!m_undoSwitchHideTimer) {
            m_undoSwitchHideTimer = new QTimer(this);
            m_undoSwitchHideTimer->setSingleShot(true);
            connect(m_undoSwitchHideTimer, &QTimer::timeout, this, [this]() {
                if (m_undoSwitchBtn) m_undoSwitchBtn->hide();
                m_undoSwitchPendingFromTier.clear();
                m_undoSwitchPendingProject.clear();
                m_undoSwitchPendingShellPid = 0;
                m_undoSwitchPendingFromTierEnum =
                    ModelRecommender::Tier::Sonnet;
            });
        }
        m_undoSwitchHideTimer->start(kUndoVisibleMs);
    }
}

void ClaudeStatusBarController::applySurfacingSettings()
{
    if (cachedConfig().claudeAutoModelUndoEnabled() || !m_undoSwitchBtn) return;
    m_undoSwitchBtn->hide();
    m_undoSwitchPendingFromTier.clear();
    m_undoSwitchPendingProject.clear();
    m_undoSwitchPendingShellPid     = 0;
    m_undoSwitchPendingFromTierEnum = ModelRecommender::Tier::Sonnet;
    if (m_undoSwitchHideTimer) m_undoSwitchHideTimer->stop();
}

// ANTS-1893 — Undo click handler. Refuses on cwd or shellPid
// mismatch (per-tab guard); a dead shellPid gets a distinct
// "session ended" toast so the user knows the lossy click was due
// to their shell exiting, not a tab switch.
void ClaudeStatusBarController::onUndoSwitchClicked()
{
    if (m_undoSwitchPendingFromTier.isEmpty() ||
        m_undoSwitchPendingProject.isEmpty() ||
        m_undoSwitchPendingShellPid <= 0) return;

    auto *focused = m_focusedTerminalProvider
        ? m_focusedTerminalProvider() : nullptr;
    if (!focused) return;

    // Project mismatch first — distinct toast.
    if (focused->shellCwd() != m_undoSwitchPendingProject) {
        emit statusMessageRequested(
            tr("Undo unavailable — switch was on a different project"),
            3000);
        return;
    }
    // PID mismatch: distinguish dead PID (session ended) from
    // alive-but-different (another tab in the same project).
    if (focused->shellPid() != m_undoSwitchPendingShellPid) {
        if (::kill(m_undoSwitchPendingShellPid, 0) == -1 &&
                errno == ESRCH) {
            emit statusMessageRequested(
                tr("Undo unavailable — the original session has ended"),
                3000);
        } else {
            emit statusMessageRequested(
                tr("Undo unavailable — switch was on a different session"),
                3000);
        }
        return;
    }

    // indie-review loop-2 2026-06-04 — don't inject /model while the agent is
    // mid-turn or a PermissionRequest is pending: the CR would answer the
    // prompt / land mid-generation instead of switching. Block with a toast
    // (undo is a 10 s affordance — the user can retry once the prompt clears).
    if (busyForModelSwitch(shellStateOf(m_tracker, focused))) {
        emit statusMessageRequested(
            tr("Undo unavailable — finish the current prompt first"), 3000);
        return;
    }

    // Capture before clearing — the "Switched back to <X>" toast
    // below reads the prior tier; clearing first would leak a
    // default-Sonnet read into the toast.
    const QString priorTierName    = m_undoSwitchPendingFromTier;
    const QString priorProject     = m_undoSwitchPendingProject;
    const ModelRecommender::Tier priorTier = m_undoSwitchPendingFromTierEnum;

    sendModelSwitch(focused, priorTierName);

    // Seed the in-memory cool-down so the gate's 10-min lock-out
    // (ANTS-1890 / kOverrideCooldownMs) trips on the next tick.
    m_lastOverrideMsByProject[priorProject] =
        QDateTime::currentMSecsSinceEpoch();
    dropOldestKeys(m_lastOverrideMsByProject, kMaxProjectKeys);

    m_undoSwitchBtn->hide();
    m_undoSwitchPendingFromTier.clear();
    m_undoSwitchPendingProject.clear();
    m_undoSwitchPendingShellPid     = 0;
    m_undoSwitchPendingFromTierEnum = ModelRecommender::Tier::Sonnet;
    if (m_undoSwitchHideTimer) m_undoSwitchHideTimer->stop();

    emit statusMessageRequested(
        tr("Switched back to %1").arg(tierTitle(priorTier)),
        3000);

    focused->setFocus();   // ANTS-1849 — keep typing focus in the terminal
}

// ANTS-1735 §2.5 — outcome fill-in tick. Runs on the 2 s status timer,
// internally throttled to once per kPendingFillIntervalMs (30 s). Reads
// the ledger, fills any pending records whose post-switch transcript has
// settled, and writes back only when something changed. Cheap when the
// ledger is empty or has no pending records.
void ClaudeStatusBarController::fillPendingLedgerOutcomes()
{
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    if (m_lastPendingFillMs > 0 &&
        nowMs - m_lastPendingFillMs < kPendingFillIntervalMs) {
        return;
    }
    m_lastPendingFillMs = nowMs;
    // ANTS-1891 — forward `nowMs` so the path overload (and the pure
    // `computeOutcome` it calls per pending record) can evaluate the
    // new quiet-window settlement clause.
    fillPendingLedgerOutcomes(ModelSwitchLedger::defaultLedgerPath(), nowMs);
}

// ANTS-1890 — Test seam. Behavioural overload reachable from
// behavioural tests; bypasses the 30 s throttle (tests run sub-second).
// The production caller above pays the throttle and then delegates here.
// ANTS-1891 — `nowMs` is the clock seam for `computeOutcome`'s
// quiet-window settlement (defaults to 0 = pre-1891 behaviour).
void ClaudeStatusBarController::fillPendingLedgerOutcomes(
    const QString &ledgerPath, qint64 nowMs)
{
    QList<ModelSwitchLedger::Record> recs =
        ModelSwitchLedger::readRecords(ledgerPath);
    if (recs.isEmpty()) return;

    // Quick exit when nothing is pending — saves the per-record transcript
    // lookups in the common steady-state case.
    bool hasPending = false;
    for (const ModelSwitchLedger::Record &r : recs) {
        if (r.outcome.pending) { hasPending = true; break; }
    }
    if (!hasPending) return;

    QList<ModelSwitchLedger::Record> changed;
    // ANTS-7373 — each transcript's turns are read once per pass, however
    // many pending records point at it.
    QHash<QString, QList<ModelSwitchLedger::TranscriptTurn>> turnsByPath;
    for (int i = 0; i < recs.size(); ++i) {
        ModelSwitchLedger::Record &r = recs[i];
        if (!r.outcome.pending) continue;

        QString transcriptPath =
            ClaudeIntegration::sessionPathForCwd(r.project);
        if (transcriptPath.isEmpty()) continue;

        // ANTS-2009 — anchor to the record's OWN session. sessionPathForCwd
        // returns the project's newest transcript by mtime; if a newer Claude
        // session has since started in the same project, its turns belong to a
        // different session and must not be attributed to this switch (it would
        // corrupt the trust signal — e.g. a clean downgrade scored as a regret
        // off an unrelated session's turns). CC names each transcript
        // <sessionId>.jsonl (see ClaudeIntegration::isFocusedTabSession), so
        // when the record carries a session id that differs from the newest
        // transcript's stem, re-point to that session's own file. If it no
        // longer exists on disk, leave the record pending rather than guess.
        if (!r.sessionId.isEmpty()) {
            const QFileInfo fi(transcriptPath);
            if (fi.completeBaseName() != r.sessionId) {
                const QString own = fi.absolutePath() + QLatin1Char('/')
                    + r.sessionId + QStringLiteral(".jsonl");
                if (!QFileInfo::exists(own)) continue;
                transcriptPath = own;
            }
        }

        auto cached = turnsByPath.constFind(transcriptPath);
        if (cached == turnsByPath.constEnd())
            cached = turnsByPath.insert(transcriptPath,
                ModelSwitchLedger::readTranscriptTurns(transcriptPath));
        const QList<ModelSwitchLedger::TranscriptTurn> &turns = cached.value();
        const qint64 switchMs = ModelSwitchLedger::parseIso8601Ms(r.ts);

        // Subsequent auto-switches for the same project — used by
        // detectUserOverride (author correlation) and to settle the dwell
        // when the controller has already moved on.
        QList<ModelSwitchLedger::AutoSwitch> nextAutos;
        for (int j = i + 1; j < recs.size(); ++j) {
            if (recs[j].project != r.project) continue;
            ModelSwitchLedger::AutoSwitch a;
            a.toTier = recs[j].toTier;
            a.tsMs   = ModelSwitchLedger::parseIso8601Ms(recs[j].ts);
            if (a.tsMs > 0) nextAutos.append(a);
        }

        // INV-12 under-route — pass the live recommender snapshot once at
        // least one post-switch assistant turn has happened. Earlier than
        // that, the scorer has nothing new to bite on.
        QStringList recTiers;
        int postSwitchAsstCount = 0;
        for (const ModelSwitchLedger::TranscriptTurn &t : turns) {
            if (t.isAssistant && t.tsMs > switchMs) ++postSwitchAsstCount;
        }
        if (postSwitchAsstCount >= 1) {
            const ModelRecommender::Result rr =
                ModelRecommender::score(transcriptPath, homeTierFromConfig());
            recTiers << ModelRecommender::tierName(rr.tier);
        }

        const ModelSwitchLedger::OutcomeFillResult fill =
            ModelSwitchLedger::computeOutcome(
                r.fromTier, r.toTier, switchMs,
                turns, nextAutos, recTiers, r.outcome,
                nowMs);   // ANTS-1891 — clock seam for quiet-window
        if (fill.changed) {
            r.outcome = fill.outcome;
            changed.append(r);
        }
        // ANTS-1890 INV-7 — once a record settles with userOverrideWithin5,
        // remember its timestamp per project so the gate cool-down can read
        // it without re-scanning the ledger every 2 s tick. We use the
        // computed outcome here (not r.outcome) — fill.outcome is the
        // post-compute value; r.outcome may be the unchanged input.
        if (fill.outcome.userOverrideWithin5 && !fill.outcome.pending) {
            const qint64 tsMs = ModelSwitchLedger::parseIso8601Ms(r.ts);
            qint64 &slot = m_lastOverrideMsByProject[r.project];
            if (tsMs > slot) slot = tsMs;
        }
    }

    dropOldestKeys(m_lastOverrideMsByProject, kMaxProjectKeys);   // ANTS-6521

    // ANTS-6485 — only the changed records: writeRecords keeps every other
    // line as the file holds it now, so another instance's write since our
    // read survives.
    if (!changed.isEmpty())
        ModelSwitchLedger::writeRecords(ledgerPath, changed);
}

// ANTS-1890 INV-7 — bootstrap seed. Scans the ledger once at controller
// construction and populates m_lastOverrideMsByProject from any settled
// `userOverrideWithin5` records already on disk. Without this, an
// override 30 s before app restart would be "forgotten" (the very turn
// that should fire cool-down passes) because fillPendingLedgerOutcomes
// only walks PENDING records, and a 30-s-old override is usually
// already settled.
void ClaudeStatusBarController::seedOverrideCacheFromLedger(
    const QString &ledgerPath)
{
    const QList<ModelSwitchLedger::Record> recs =
        ModelSwitchLedger::readRecords(ledgerPath);
    for (const ModelSwitchLedger::Record &r : recs) {
        if (!r.outcome.userOverrideWithin5 || r.outcome.pending) continue;
        const qint64 tsMs = ModelSwitchLedger::parseIso8601Ms(r.ts);
        qint64 &slot = m_lastOverrideMsByProject[r.project];
        if (tsMs > slot) slot = tsMs;
    }
    dropOldestKeys(m_lastOverrideMsByProject, kMaxProjectKeys);   // ANTS-6521
}

qint64 ClaudeStatusBarController::lastOverrideMsForProject(
    const QString &project) const
{
    return m_lastOverrideMsByProject.value(project, -1);
}

qsizetype ClaudeStatusBarController::largestProjectMapSizeForTest() const
{
    return std::max({m_lastOverrideMsByProject.size(),
                     m_nearMissLastSigByProject.size(),
                     m_nearMissLastEmitMsByProject.size(),
                     m_conservatismInputsByProject.size(),
                     m_conservatismStampMsByProject.size()});
}
