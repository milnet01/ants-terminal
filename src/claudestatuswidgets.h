#pragma once

// ClaudeStatusBarController — owns every Claude-specific status-bar
// widget + the per-session render state. Extracted from
// mainwindow.cpp by ANTS-1146 (Bundle G Tier 3, sibling to
// ANTS-1145's DiffViewerDialog carve-out). See
// docs/specs/ANTS-1146-extract-claudestatusbarcontroller.md for the full design rationale, the
// 12-row external touch-site rewrite map, and the INV-9 per-test
// re-pointing table.
//
// Top-level class (no namespace) — matches the codebase convention
// used by ClaudeIntegration / ClaudeTabTracker / ClaudeAllowlistDialog
// / DiffViewerDialog so connect-PMF call sites in mainwindow.cpp
// stay unqualified.

#include <QObject>
#include <QElapsedTimer>   // ANTS-7346 — the peer usage's age
#include <QHash>
#include <QPointer>   // ANTS-1920 — pollModelSwitchConfirm parameter type
#include <QString>
#include <QStringList>   // ANTS-5753 — statusbarslot::pin candidates
#include <functional>
#include <initializer_list>
#include <memory>     // ANTS-5620 — the mail chip's store handle

#include "claudeintegration.h"
#include "coloredtabbar.h"
#include "planusage.h"
#include "tokenusageengine.h"    // ANTS-7346 — PeerUsage member-typed

class QStatusBar;
class QPushButton;
class QLabel;
class QProgressBar;
class QTabWidget;
class QTimer;
class ClaudeTabTracker;
class ColoredTabBar;
class ClaudeBgTaskTracker;
class ClaudeTaskListTracker;
class ClaudeRequestTracker;
struct ClaudeRequest;
class TerminalWidget;
class RoadmapStore;
struct Theme;

namespace claudestate { struct Resolved; }
// The same glyph as the tab dot, even when drawing dots is switched off.
ClaudeTabIndicator::Glyph claudeStateGlyph(const claudestate::Resolved &state);

// The context meter's hover text: tokens used, the window, the percentage,
// and what to do as it fills. Pure, so a test can pin it. `estimated` says
// the count includes records Claude has not yet reported on (ANTS-5682).
// `windowKnown`: the window is Claude Code's own figure, not the setting.
QString contextMeterTooltip(qint64 tokens, qint64 window, int percent,
                            bool estimated = false, bool windowKnown = false);

// ANTS-7206 — the cache countdown's face and hover text. `last` is the request
// the countdown runs from (ClaudeRequestTracker::newestCached).
QString cacheCountdownText(const ClaudeRequest &last, qint64 nowMs);
QString cacheCountdownTooltip(const ClaudeRequest &last, qint64 nowMs);

class QWidget;

// ANTS-5753 — fixed status-bar slots, so a pill changing its text or
// hiding never moves its neighbours.
namespace statusbarslot {
// Fix w's width to the widest sizeHint() among `candidates` in its current
// style and font, restore w's own text, and keep its slot when hidden.
// w is a QLabel or a QAbstractButton; any other widget is left alone.
void pin(QWidget *w, const QStringList &candidates, bool retainWhenHidden = true);
// Keep (true) or give back (false) a hidden widget's slot.
void setRetain(QWidget *w, bool retain);
// ANTS-7346 — set w's style sheet unless it already holds qss. Qt re-polishes
// w on every set, the same sheet included, and the pills restyle on each
// update.
void setStyleSheet(QWidget *w, const QString &qss);
}  // namespace statusbarslot

class ClaudeStatusBarController : public QObject {
    Q_OBJECT
public:
    explicit ClaudeStatusBarController(QStatusBar *statusBar,
                                       QObject *parent);
    // Out of line: m_mailStore holds a type only the .cpp completes.
    ~ClaudeStatusBarController() override;

    // Wiring (called once from MainWindow ctor — services are
    // owned by MainWindow, the controller observes them).
    void attach(ClaudeIntegration *integration, ClaudeTabTracker *tracker, ColoredTabBar *coloredTabBar, QTabWidget *tabWidget);

    // State pokes (MANUAL — from MainWindow's terminal-event
    // handlers; auto state from ClaudeIntegration::stateChanged /
    // planModeChanged / auditingChanged is consumed by the
    // controller's own connect blocks set up in attach()).
    void setPromptActive(bool active);
    void setPlanMode(bool active);
    void setAuditing(bool active);

    // Error-label surface (used by MainWindow's commandFailed
    // handler to surface "Exit N" with output tooltip).
    void setError(const QString &text, const QString &tooltip, int autoHideMs);
    void clearError();

    // Tab-switch reset, called from onTabChanged. Hides the per-tab
    // widgets, clears the task tracker's path and the model chips' caches,
    // then re-derives the display from the new tab. Single entry point
    // keeps the reset atomic.
    void resetForTabSwitch();

    // Theme application — REPLACES MainWindow::updateClaudeThemeColors.
    // Stores the theme name on the controller so the contextUpdated
    // handler can read it on every percentage tick.
    void applyTheme(const QString &themeName);

    // ANTS-5753 — fix every variable-text pill's width to its longest text.
    // applyTheme calls it, since the theme's stylesheets set the padding the
    // measure counts. It ends with holdSlots().
    void pinSlots();

    // ANTS-6848 — whether the steady Claude pills keep their slots when
    // hidden: only in a tab where Claude runs. Elsewhere the space goes to
    // the message at the left of the bar. apply() calls it.
    void holdSlots(bool claudeHere);

    // Redraws the Claude state and its slots when the focus has moved to
    // another pane's shell, which no tab switch announces. On the 2 s tick.
    void followFocusedPane();

    // External refresh entry-points called from MainWindow's
    // tab/timer plumbing (status timer pulse, onTabChanged,
    // showBgTasksDialog dismissal). Body reads the
    // focused terminal via m_focusedTerminalProvider + m_integration
    // (both already supplied) + internal tracker state.
    void refreshBgTasksButton();

    // ANTS-1158 — task-list chip refresh. Called from the same
    // status-bar tick + tab-switch sites as refreshBgTasksButton.
    // Re-targets m_tasks at the focused tab's transcript path,
    // hides m_tasksBtn when the parsed list is empty or all done,
    // otherwise shows the "<done>/<total>" label.
    void refreshTasksButton();
    void refreshModelChip();   // ANTS-1226

    // ANTS-1888 — Per-tab readout of the focused tab's current
    // Claude model, and (ANTS-6749) its thinking level in a second pill.
    // Both hide when no transcript is found for the focused tab; the thinking
    // pill alone hides when the transcript records no level. Reuses
    // ModelRecommender::modelDisplayName + effortFromLatestAssistantTurn.
    void refreshModelStateChip();
    // ANTS-3579 — render the tokens-saved pill for the FOCUSED tab's project.
    // Called from the tokensSavedUpdated nudge AND MainWindow::
    // refreshStatusBarForActiveTab() on a tab switch (INV-7).
    void refreshTokensSavedChip();
    // ANTS-7206 — how long the focused session's prompt cache stays warm.
    // Called on the status tick, on a tab switch, and when a request lands.
    void refreshCacheChip();
    // ANTS-5182 — how much of the Claude plan is used. Called on the status tick.
    void refreshPlanChip();
    // ANTS-6838 — the model and effort chosen for every project, while they
    // last. Called on the status tick and when the choice changes.
    void refreshOverrideButton();
    // What the focused tab's chat uses, as its pills say it; empty for no chat.
    QString runningChatText() const;
    // ANTS-7212 — the Compact button, for a chat big enough to be worth it.
    // refreshCacheChip() offers the focused chat.
    struct CompactOffer {
        QString session;        // its id, empty for none
        qint64  tokens = 0;     // what it holds
        int     compactions = 0;
        bool    hears = false;  // ClaudeAddon::hears
        bool    busy = false;   // Claude is at work
    };
    void offerCompact(const CompactOffer &offer, qint64 nowMs);
    // ANTS-8139 — says so where nothing hides secrets from Claude in the focused
    // chat: `missing` is ClaudeAddon::isMissing() for its process.
    // refreshCacheChip() asks.
    void warnOfMissingAddon(pid_t claudePid, const QString &session, bool missing, qint64 nowMs);
    // ANTS-7216 — what Claude's last finished reply took, changed and cost.
    void refreshReplyChip();
    // ANTS-7217 — the compaction count on the gauge, and the gauge's hover text.
    void refreshContextText();
    // ANTS-5174 — asks the focused chat what fills it, for the meter's window.
    void askWhatFillsContext();
    // ANTS-7346 — the peer snapshots moved: the next refreshTokensSavedChip
    // reads them again. MainWindow calls it when their directory changes and
    // after a fold releases snapshots. Without a call, the cached totals are
    // read again once they are kPeerUsageMaxAgeMs old.
    void markPeerUsageStale() { m_peerUsageStale = true; }
    // ANTS-5620 — the focused tab's project's unread session_message mail
    // ("✉ 3 unread"), hidden at zero. Status timer + both onTabChanged arms.
    void refreshMailChip();

    // ANTS-1951 — auto-confirm a "Switch model?" dialog the user raised by
    // typing /model directly (no Ants-initiated handshake is polling for it).
    // Runs on the 2 s status tick and sends ENTER, gated by
    // ModelSwitchConfirm::shouldAutoConfirmUnarmedSwitch.
    // When the dialog has not yet rendered at tick time and the user just typed
    // /model (ModelSwitchConfirm::shouldArmUnarmedPoll, ANTS-4944), arms a short
    // polling burst (pollUnarmedSwitchConfirm) so it is caught within
    // kSwitchConfirmPollMs rather than waiting a full 2-s tick cycle.
    void maybeAutoConfirmUserModelSwitch();

    // ANTS-1955 — one poll step of the burst started by
    // maybeAutoConfirmUserModelSwitch when the dialog had not rendered yet.
    // Mirrors pollModelSwitchConfirm (the chip path) but without setting
    // m_modelHandshakeInFlight (this path does not own the dialog).
    void pollUnarmedSwitchConfirm(int attempt);

    // ANTS-6890 — the shouldAutoConfirmUnarmedSwitch gate as both unarmed sites
    // ask it: feeds the focused shell's tracked state, this controller's
    // latches and the tab's /model stamp.
    bool unarmedConfirmDue(const TerminalWidget *focused, bool visible) const;

    // Provider injection — Qt-idiomatic; matches the existing
    // ClaudeIntegration::set*Provider pattern.
    void setCurrentTerminalProvider(std::function<TerminalWidget *()>);
    void setFocusedTerminalProvider(std::function<TerminalWidget *()>);
    void setTerminalAtTabProvider(std::function<TerminalWidget *(int)>);
    void setTabIndicatorEnabledProvider(std::function<bool()>);
    void setParkedProvider(std::function<bool(pid_t)> provider) { m_parkedProvider = std::move(provider); }

    // ANTS-1053 — per-shell bg-task tracker lifecycle. Call trackBgShell
    // when a terminal tab opens (same site as ClaudeTabTracker::trackShell)
    // and untrackBgShell when it closes. Each shell gets its own
    // ClaudeBgTaskTracker so background tabs retain their task state
    // across tab switches without forcing a 16 MiB transcript re-parse.
    void trackBgShell(pid_t pid);
    void untrackBgShell(pid_t pid);

    // Accessors (inline non-virtual; legacy MainWindow paths such
    // as refreshReviewButton + showDiffViewer use these rather
    // than re-acquiring direct member references).
    QPushButton *reviewButton() const;
    QPushButton *bgTasksButton() const;
    ClaudeBgTaskTracker *bgTasksTracker() const;
    QPushButton *tasksButton() const;
    ClaudeTaskListTracker *tasksTracker() const;

    // ANTS-6227 — `terminal`'s Claude transcript, or empty. The tab
    // tracker's per-shell path comes first; the cwd walk is the fallback,
    // used only while the tracker does not report the tab NotRunning. That
    // walk can find the session of another tab in the same project.
    QString sessionPathOf(TerminalWidget *terminal) const;

signals:
    void reviewClicked();
    void bgTasksClicked();
    void tasksClicked();
    void modelChoiceClicked();   // ANTS-6838
    void allowlistRequested(const QString &rule);
    void reviewButtonShouldRefresh();
    void statusMessageRequested(const QString &text, int timeoutMs);
    void statusMessageCleared();

public:
    // ANTS-1851 — re-paint a still-pending permission prompt's bottom-bar
    // message + buttons when the user switches TO the tab that
    // owns it. Called from MainWindow::refreshStatusBarForActiveTab AFTER
    // its Category-C anchor teardown. No-op unless the focused shell's
    // tracker entry has awaitingInput && a retained rule.
    void maybeShowPromptForActiveTab(pid_t focusedPid);

    // ANTS-1852 — tear down the bottom-bar permission-prompt anchors on a
    // tab switch, but KEEP a background tab's still-pending anchor alive
    // (hidden) so its owning-terminal retraction wiring survives to clear
    // the tab's awaiting-input dot if the prompt resolves while another tab
    // is focused. Replaces the blanket findChildren->deleteLater the refresh
    // used to do inline. `newlyFocusedPid` is the shell of the tab being
    // switched TO (0 during teardown → delete everything).
    void clearPromptAnchorsForTabSwitch(pid_t newlyFocusedPid);

    // Repaints the tab dots and rewrites every tab's hover text from the pane
    // that is active in it.
    void refreshTabStates();

private slots:
    // Recommender-chip click: sends the chip's tier, or queues it for
    // maybeFireDeferredChipSwitch while Claude is busy.
    void onModelChipClicked();

private:
    void apply();   // private status-label renderer (formerly
                    // MainWindow::applyClaudeStatusLabel)

    // Both model-switch paths (chip, deferred chip) switch through
    // this: it types `/model <tier>\r` into `term` and starts
    // performModelSwitchHandshake.
    void sendModelSwitch(TerminalWidget *term, const QString &tier);

    // ANTS-1924 / ANTS-1920 — shared model-switch PTY handshake. After
    // sendModelSwitch types `/model <tier>\r`, this confirms CC's "Switch model?"
    // dialog: it polls recentOutput for the dialog and presses ENTER only once
    // it is visible, aborting (no blind CR) if the prompt never renders within
    // the budget.
    void performModelSwitchHandshake(TerminalWidget *focused);

    // ANTS-1920 — one poll tick of the output-driven confirm. Re-arms itself
    // via singleShot until the dialog is seen (→ send \r) or the
    // budget (kSwitchConfirmMaxPolls) is exhausted (→ send a single ESC to
    // clear any stranded `/model`). `g` may dangle if the tab closes
    // mid-poll; guarded each tick.
    void pollModelSwitchConfirm(const QPointer<TerminalWidget> &g, int attempt);

    // ANTS-1915 — fire a deferred manual chip-switch when its owning shell
    // transitions to Idle. No-op unless a deferral is pending for `shellPid`
    // AND that shell is now Idle AND its terminal still exists. Resolves the
    // terminal by shellPid (not focus) so the switch lands on the right PTY
    // even if the user moved to another tab.
    void maybeFireDeferredChipSwitch(pid_t shellPid);

    // ANTS-1835/1850/1851 — build (or rebuild) the permission-prompt UI for
    // an owning shell: per-shell dedup, lifecycle anchor, Dismiss/Add
    // buttons (only when belongsToFocused), and retraction wiring scoped to
    // the owning terminal. Shared by the permissionRequested slot and the
    // tab-switch rebuild path so both stay byte-identical.
    void showPermissionPrompt(pid_t awaitingPid, bool belongsToFocused,
                              const QString &rule);

    QStatusBar          *m_statusBar = nullptr;
    QString              m_currentThemeName;

    // Services — supplied via attach(), owned by MainWindow.
    ClaudeIntegration   *m_integration = nullptr;
    ClaudeTabTracker    *m_tracker = nullptr;
    ColoredTabBar       *m_coloredTabBar = nullptr;
    QTabWidget          *m_tabWidget = nullptr;

    // Widgets — owned by the controller (parented to m_statusBar
    // via addPermanentWidget).
    QLabel              *m_statusLabel = nullptr;
    QProgressBar        *m_contextBar = nullptr;
    QTimer              *m_contextWait = nullptr;      // looks for the answer
    QString              m_contextAsk;                 // the question it waits on
    QElapsedTimer        m_contextAsked;
    QString              m_contextAskedOf;             // the chat it asked
    quint64              m_startupScan = 0;            // ignore answers from earlier clicks or chats
    void lookForContextAnswer();
    void bindContextMeter(const QString &session);
    qint64 m_contextWindow = 0;                        // the shown chat's own, 0 unknown
    QLabel              *m_tokensSavedChip = nullptr;  // ANTS-3572
    QLabel              *m_cacheChip = nullptr;        // ANTS-7206
    QLabel              *m_planChip = nullptr;
    PlanUsage            m_planUsage;                  // as last read
    QPushButton         *m_overrideBtn = nullptr;      // ANTS-6838
    // Fires as that choice ends: MainWindow stops its status timer while the
    // window is inactive.
    QTimer              *m_overrideEnd = nullptr;
    QPushButton         *m_compactBtn = nullptr;       // ANTS-7212
    CompactOffer         m_compactOffer;               // the last one made
    struct CompactAsk { int compactions = 0; qint64 busyMs = 0; };   // as last seen
    QHash<QString, CompactAsk> m_compactAsks;          // by session, until it is done
    void askForCompact();
    CompactOffer focusedCompactOffer(const QString &transcript) const;
    QLabel              *m_keysChip = nullptr;         // ANTS-8139
    QHash<pid_t, qint64> m_addonMissingSince;          // by Claude process
    bool addonMissing(const QString &transcript, pid_t claudePid) const;
    // The bar's free pixels, room for messages kept, with `without` taken out.
    int spareWidth(std::initializer_list<const QWidget *> without) const;
    QLabel              *m_replyChip = nullptr;        // ANTS-7216
    ClaudeRequestTracker *m_requests = nullptr;        // what it counts from
    bool transcriptCut() const;   // it may have read only the transcript's tail
    // Fires as the minute on the pill changes. MainWindow stops its status
    // timer while the window is inactive, and the cache cools regardless.
    QTimer              *m_cacheTick = nullptr;
    // ANTS-7228 — whether Claude Code's settings allow idle compaction, read
    // once per request: the files change rarely and the pill refreshes often.
    QString              m_idleCompactionAskedFor;     // that request's id
    bool                 m_idleCompactionOn = false;
    // ANTS-5620 — the unread-mail chip and its own store connection, opened
    // and used on the GUI thread only (ANTS-5141's cross-thread hazard).
    // m_mailSig is the last cwd + store-file signature queried, so the 2 s
    // tick re-queries only when either changed; m_mailProjectForCwd caches the
    // cwd → project lookup and is cleared whenever the store files change.
    QLabel              *m_mailChip = nullptr;
    static QString mailChipStyle(const Theme &th);
    std::unique_ptr<RoadmapStore> m_mailStore;
    QString              m_mailSig;
    QString              m_mailStoreSig;
    QHash<QString, qint64> m_mailProjectForCwd;
    // ANTS-5092 — coalesces the per-MCP-call nudge into one refresh.
    QTimer              *m_tokensSavedRefresh = nullptr;
    // ANTS-7346 — the peer snapshots as last read, whether they moved, and
    // how long ago they were read. 5 s is the author's choice, not measured.
    TokenUsageEngine::PeerUsage m_peerUsage;
    bool                 m_peerUsageStale = true;
    QElapsedTimer        m_peerUsageAge;
    static constexpr qint64 kPeerUsageMaxAgeMs = 5000;
    QPushButton         *m_reviewBtn = nullptr;
    QLabel              *m_errorLabel = nullptr;
    // Owned auto-hide timer for m_errorLabel. Without an owned timer,
    // a second setError() during the first's window would leave the
    // first QTimer::singleShot in flight, hiding the second message
    // ~early. Cancellable on re-entry.
    QTimer              *m_errorHideTimer = nullptr;
    // ANTS-1053 — one tracker per shell PID; replaces the single m_bgTasks.
    // Each entry follows its own transcript (through the shared
    // ClaudeTranscriptWatch), so background tabs stay up-to-date
    // without re-parsing on tab switch.
    QHash<pid_t, ClaudeBgTaskTracker *> m_bgTrackers;
    QPushButton         *m_bgTasksBtn = nullptr;

    // ANTS-1158 — Claude Code task-list chip (TodoWrite snapshot
    // OR TaskCreate / TaskUpdate replay of the focused tab's
    // session JSONL). Sibling to m_bgTrackers; one tracker per
    // controller, retargeted on tab switch.
    ClaudeTaskListTracker *m_tasks = nullptr;
    QPushButton           *m_tasksBtn = nullptr;
    QPushButton           *m_modelBtn = nullptr;  // ANTS-1226
    // ANTS-1787 — mtime short-circuit for refreshModelChip: skip the
    // ≤512 KB tail-read + scoring on every 2 s tick when the transcript
    // hasn't changed since the last score.
    QString                m_modelChipPath;
    qint64                 m_modelChipMtimeMs = -1;

    // ANTS-1888 — Model readout (the thinking level has its own
    // pill, m_thinkingBtn, added directly after it). Sibling of
    // m_modelBtn; placed immediately after it in addPermanentWidget order.
    QPushButton           *m_modelStateBtn = nullptr;
    QPushButton           *m_thinkingBtn = nullptr;   // ANTS-6749
    QString                m_modelStatePath;
    qint64                 m_modelStateMtimeMs = -1;
    bool                   m_claudeHere = false;   // ANTS-6848 — see holdSlots()
    pid_t                  m_appliedShell = 0;     // the shell apply() last showed

    // ANTS-1915 — deferred manual chip-switch. When the user clicks the model
    // chip while Claude is mid-generation, sending `/model` immediately would
    // sit unsubmitted until the user presses Escape (interrupting the turn).
    // Instead we record the requested tier + owning shell PID here and fire the
    // switch when that shell next transitions to Idle (turn complete). Empty
    // tier = nothing deferred. Cleared on fire, or dropped if the tab closes
    // or the Claude it was queued for ends (ANTS-6627: its start time).
    QString m_deferredChipTier;
    pid_t   m_deferredChipShellPid = 0;
    qint64  m_deferredChipClaudeStartMs = 0;

    // ANTS-1951 — auto-confirm coordination. m_modelHandshakeInFlight is true
    // while performModelSwitchHandshake/pollModelSwitchConfirm is polling for an
    // Ants-initiated dialog, so the user-typed-/model path stands down (no
    // double ENTER). m_unarmedSwitchConfirmed latches a single ENTER per dialog
    // instance; cleared once switchConfirmVisible goes false again.
    // ANTS-1955 — m_unarmedPollActive is true while pollUnarmedSwitchConfirm
    // is running its burst; prevents the 2-s tick from stacking a second burst.
    bool   m_modelHandshakeInFlight = false;
    bool   m_unarmedSwitchConfirmed = false;
    bool   m_unarmedPollActive      = false;

    // ANTS-1920 — output-driven model-switch confirm tuning. Poll the
    // terminal tail every kSwitchConfirmPollMs for the "Switch model?"
    // dialog, up to kSwitchConfirmMaxPolls times (~2 s budget — comfortably
    // past a slow render). Scan only the last kSwitchConfirmScanLines
    // grid rows: the dialog is a live bottom-anchored TUI element, so a stale
    // confirm from an earlier switch has scrolled out of this window.
    static constexpr int   kSwitchConfirmPollMs        = 120;     // 120 ms
    static constexpr int   kSwitchConfirmMaxPolls      = 16;      // ~1.9 s
    static constexpr int   kSwitchConfirmScanLines     = 12;

public:
    // ANTS-1854 — last emitted diagnostic-line signatures for the two
    // 2 s poll refreshers. The Claude debug lane wrote a bgtasks +
    // tasks line on EVERY tick (≈25 k no-op lines / 5.7 MB across a
    // few sessions), burying the rare `mcp dispatch` lines a reviewer
    // actually needs. Gate each poll line on a state-transition: log
    // only when the signature differs from the last one emitted. Empty
    // sentinel forces the first line through.
    QString                m_lastBgTasksLogSig;
    QString                m_lastTasksLogSig;

    // ANTS-1873 — the five cached scalars (m_lastState, m_lastDetail,
    // m_promptActive, m_planMode, m_auditing) used to mirror the focused
    // tab's state via integration signals + manual MainWindow pokes;
    // they drifted from the tab dot's per-tab tracker entry in both
    // directions. apply() now reads the focused tab's tracker entry
    // directly via claudestate::forFocused, so the cache is deleted and
    // the bar can no longer disagree with the dot by construction.

    // Provider callbacks — set by MainWindow before attach().
    std::function<TerminalWidget *()>      m_currentTerminalProvider;
    std::function<TerminalWidget *()>      m_focusedTerminalProvider;
    std::function<TerminalWidget *(int)>   m_terminalAtTabProvider;
    std::function<bool()>                  m_tabIndicatorEnabledProvider;
    std::function<bool(pid_t)>             m_parkedProvider;
};
