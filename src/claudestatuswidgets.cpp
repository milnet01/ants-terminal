#include "claudestatuswidgets.h"

#include <QDate>
#include <QDateTime>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QObject>
#include <QPushButton>
#include <QSizePolicy>
#include <QStatusBar>
#include <QString>
#include <QStringLiteral>
#include <QTabWidget>
#include <QTime>
#include <QTimer>
#include <QWidget>
#include <algorithm>   // ANTS-5753 — std::max in statusbarslot::pin
#include <memory>

#include "claudeallowlist.h"
#include "claudebgtasks.h"
#include "claudecachereport.h"     // ANTS-7227
#include "claudecontextreport.h"   // ANTS-5174
#include "futurecallback.h"
#include "sessionload.h"
#include "claudeaddon.h"
#include "claudemodelchoice.h"     // ANTS-6838
#include "hostexec.h"
#include "claudereply.h"           // ANTS-7216
#include "clauderequests.h"        // ANTS-7206
#include "claudestateresolver.h"   // ANTS-1873
#include "config.h"
#include "configpaths.h"
#include "projectsettings.h"       // ANTS-5667 — repoRootOf
#include "tokenusageengine.h"      // ANTS-3572 — humanizeCount / sumYear
#include "modelrecommender.h"
#include "modelswitchconfirm.h"    // modelCommandRecent
#include "outlinedprogressbar.h"
#include "claudeintegration.h"
#include "claudetabtracker.h"
#include "claudetasklist.h"
#include "coloredtabbar.h"
#include "debuglog.h"
#include "terminalwidget.h"
#include "themedstylesheet.h"
#include "themes.h"
#include "roadmapsource.h"         // ANTS-5620 — storeFor(), the mail chip's store
#include "roadmapstore.h"          // ANTS-5620 — projectIdContaining / mailSummaryFor
#include "statusinfowindow.h"      // ANTS-5759 — a pill's tooltip in a window
#include "claudestatuswidgets_internal.h"   // ANTS-7427 — helpers the pieces share

using namespace claudestatuswidgetsdetail;

// ANTS-1146 — extracted from mainwindow.cpp by Bundle G Tier 3.
// See docs/specs/ANTS-1146-extract-claudestatusbarcontroller.md for the design rationale, the
// 12-row external touch-site rewrite map, and the per-test
// re-pointing contract.

namespace {

// The colours say what they say for Claude: red needs the user, blue is busy.
ClaudeTabIndicator indicatorOf(const ProgramStatus &status) {
    using Glyph = ClaudeTabIndicator::Glyph;
    using State = ProgramStatus::State;
    const Glyph glyph = status.state == State::Working ? Glyph::Thinking
                        : status.state == State::Done  ? Glyph::Bash
                        : status.state == State::Idle  ? Glyph::Idle
                                                       : Glyph::AwaitingInput;
    return {glyph, status.text()};
}

// From this percentage the context meter turns red and its tooltip says
// "Nearly full".
constexpr int kContextNearlyFullPercent = 80;

int pillWidth(const QWidget *w) {   // with the slot pin() may have given it
    return qMax(w->sizeHint().width(), w->minimumWidth());
}

QString contextMeterStyle(const Theme &th, const QString &chunkColor) {
    return QStringLiteral(
               "QProgressBar { border: 1px solid %1; border-radius: 4px; background: %2; }"
               "QProgressBar::chunk { background: %3; border-radius: 3px; }")
        .arg(th.border.name(), th.bgSecondary.name(), chunkColor);
}

// The sheet of the tokens-saved pill and the cache countdown.
QString sessionPillStyle(const Theme &th) {
    return QStringLiteral("QLabel { border: 1px solid %1; border-radius: 3px; "
                          "background: %2; color: %3; padding: 0px 4px; "
                          "font-size: 10px; }")
        .arg(th.border.name(), th.bgSecondary.name(), th.textPrimary.name());
}

// ANTS-2116 — process-local cached Config, reloaded only when config.json
// changes on disk. Each Config() ctor does open + readAll + JSON parse; the
// 2 s status-bar tick reads the config several times. Cache the parsed object
// and re-read only when the file's mtime OR size changes (Settings Apply
// rewrites config.json via QSaveFile, so either moves; size is a cheap
// tiebreaker for a same-millisecond rewrite).
// GUI-thread only: call it from the GUI thread and nowhere else.
const Config &cachedConfig() {
    static Config cfg;  // loaded once here at first-call static init…
    static qint64 cachedMtimeMs =
        QFileInfo(Config::configPath()).lastModified().toMSecsSinceEpoch();
    static qint64 cachedSize = QFileInfo(Config::configPath()).size();
    // …and the statics above are seeded to match that load, so the first call
    // returns `cfg` without a redundant reload.
    const QFileInfo fi(Config::configPath());
    const qint64 mtimeMs = fi.lastModified().toMSecsSinceEpoch();
    const qint64 size = fi.size();
    if (mtimeMs != cachedMtimeMs || size != cachedSize) {
        cfg = Config();
        cachedMtimeMs = mtimeMs;
        cachedSize = size;
    }
    return cfg;
}

// ANTS-7046 — the model chip keeps its recommendation tooltip in a property,
// so a dropped queued switch can put it back while the chip still shows it.
constexpr const char *kRecommendTipProp = "recommendTip";

}  // namespace

namespace claudestatuswidgetsdetail {

void showRecommendTip(QWidget *chip) {
    if (chip) chip->setToolTip(chip->property(kRecommendTipProp).toString());
}

// ANTS-6433 — the focused shell's Claude state; NotRunning when there is no
// tracker or no shell, so a gate reading it fails closed.
ClaudeTabTracker::ShellState shellStateOf(const ClaudeTabTracker *tracker,
                                          const TerminalWidget *term) {
    const pid_t pid = term ? term->shellPid() : 0;
    if (!tracker || pid <= 0) return {};
    return tracker->shellState(pid);
}

// ANTS-6437 — whether the user submitted `/model` in this tab within
// ModelSwitchConfirm::kUserModelCommandWindowMs; false for no tab.
bool userTypedModelRecently(const TerminalWidget *term) {
    return term && ModelSwitchConfirm::modelCommandRecent(
        term->lastModelCommandMs(), QDateTime::currentMSecsSinceEpoch());
}

}  // namespace claudestatuswidgetsdetail

namespace {

// ANTS-1915 — is this shell too busy for the model chip's `/model`? Mid-turn
// or compacting, the line sits unsubmitted in the composer; with a permission
// prompt open, its `\r` answers the prompt. The deferred chip differs on
// purpose: it waits for Idle, so it never types into a shell Claude has left.
bool busyForModelSwitch(const ClaudeTabTracker::ShellState &ss) {
    return ss.awaitingInput || ss.state == ClaudeState::Thinking
        || ss.state == ClaudeState::ToolUse
        || ss.state == ClaudeState::Compacting;
}

// ANTS-1974 — the recommender's home/baseline tier, read from config and mapped
// to a ModelRecommender::Tier. Config normalises an unrecognised string to
// "sonnet", which is the tier for every other id too.
ModelRecommender::Tier homeTierFromConfig() {
    return ModelRecommender::tierFromModelId(cachedConfig().claudeAutoModelHomeTier());
}

// ANTS-1873 — the one Display → text, tooltip and glyph table. The status
// bar, the tab dot and the tab tooltip all read it, so they cannot diverge.
struct StateFace {
    QString text;
    QString tip;   // ANTS-5773 — a state's own tooltip, if it has one
    ClaudeTabIndicator::Glyph glyph = ClaudeTabIndicator::Glyph::None;
};

// The status label's left and right padding. apply() takes both sides off
// the pinned width when it elides the state text.
constexpr int kStatusLabelPadPx = 8;

QString statusLabelStyle(const QString &color) {
    return QStringLiteral("color: %1; padding: 0 %2px; font-size: 11px;")
        .arg(color).arg(kStatusLabelPadPx);
}

// A new state text here also goes in pinSlots()' list, or the label is
// pinned too narrow and the text is cut with "…" (ANTS-5753).
StateFace stateFace(const claudestate::Resolved &r) {
    StateFace f;
    // Status text vocabulary (user spec 2026-04-18):
    //   idle / thinking / prompting / bash / reading a file / planning /
    //   auditing / compacting / etc.
    switch (claudestate::display(r)) {
        case claudestate::Display::Hidden:
            break;
        case claudestate::Display::AwaitingInput:
            f.text = QStringLiteral("Claude: prompting");
            f.glyph = ClaudeTabIndicator::Glyph::AwaitingInput;
            break;
        case claudestate::Display::Planning:
            f.text = QStringLiteral("Claude: planning");
            f.glyph = ClaudeTabIndicator::Glyph::Planning;
            break;
        case claudestate::Display::Auditing:
            f.text = QStringLiteral("Claude: auditing");
            f.glyph = ClaudeTabIndicator::Glyph::Auditing;
            break;
        case claudestate::Display::Idle:
            f.text = QStringLiteral("Claude: idle");
            f.glyph = ClaudeTabIndicator::Glyph::Idle;
            break;
        case claudestate::Display::Thinking:
            f.text = QStringLiteral("Claude: thinking");
            f.glyph = ClaudeTabIndicator::Glyph::Thinking;
            break;
        case claudestate::Display::ToolUseBash:
            f.text = QStringLiteral("Claude: bash");
            f.glyph = ClaudeTabIndicator::Glyph::Bash;
            break;
        case claudestate::Display::ToolUseGeneric: {
            // Map tool name → friendly vocabulary per user spec. Unknown
            // tools fall through to the raw name so MCP / custom tools
            // remain legible.
            const QString lower = r.tool.trimmed().toLower();
            if (lower == QLatin1String("read")) {
                f.text = QStringLiteral("Claude: reading a file");
            } else if (lower == QLatin1String("edit") ||
                       lower == QLatin1String("write") ||
                       lower == QLatin1String("notebookedit")) {
                f.text = QStringLiteral("Claude: editing");
            } else if (lower == QLatin1String("grep") ||
                       lower == QLatin1String("glob")) {
                f.text = QStringLiteral("Claude: searching");
            } else if (lower == QLatin1String("webfetch") ||
                       lower == QLatin1String("websearch")) {
                f.text = QStringLiteral("Claude: browsing");
            } else if (lower == QLatin1String("task") ||
                       lower == QLatin1String("agent")) {
                f.text = QStringLiteral("Claude: delegating");
            } else if (lower.isEmpty()) {
                f.text = QStringLiteral("Claude: thinking");
            } else {
                f.text = QStringLiteral("Claude: %1").arg(r.tool.trimmed());
            }
            f.glyph = ClaudeTabIndicator::Glyph::ToolUse;
            break;
        }
        case claudestate::Display::Compacting:
            f.text = QStringLiteral("Claude: compacting");
            f.glyph = ClaudeTabIndicator::Glyph::Compacting;
            break;
        case claudestate::Display::Background:
            f.text = claudestate::backgroundLabel(r);
            f.tip = claudestate::backgroundTooltip(r);
            f.glyph = ClaudeTabIndicator::Glyph::Background;
            break;
    }
    return f;
}

}  // namespace

ClaudeTabIndicator::Glyph claudeStateGlyph(const claudestate::Resolved &state) {
    return stateFace(state).glyph;
}

ClaudeStatusBarController::ClaudeStatusBarController(QStatusBar *statusBar,
                                                     QObject *parent)
    : QObject(parent), m_statusBar(statusBar) {
    // Status bar indicator for Claude Code state. Its width is pinned to
    // the state vocabulary listed in pinSlots() (ANTS-5753), and longer
    // text is elided; a new state's text goes in that list too. The
    // widget is hidden when the tab's shell has no Claude process.
    m_statusLabel = new QLabel(m_statusBar);
    m_statusLabel->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
    m_statusLabel->setStyleSheet(statusLabelStyle(QStringLiteral("gray")));
    // Accessible name for the
    // status-bar Claude session label. The visible text already carries
    // the state (e.g. "Claude: thinking…"), but screen readers benefit
    // from a stable accessibleName that doesn't change with the visible
    // text. The accessibleDescription tracks the live state via apply().
    m_statusLabel->setAccessibleName(tr("Claude Code session status"));
    m_statusLabel->hide();

    // Context window pressure indicator. Styled by applyTheme(); the
    // tooltip is rebuilt on every update with the actual numbers.
    m_contextBar = new OutlinedProgressBar(m_statusBar);
    m_contextBar->setFormat(QStringLiteral("Context %p%"));
    m_contextBar->setRange(0, 100);
    m_contextBar->setValue(0);
    m_contextBar->setFixedSize(160, 22);
    m_contextBar->setToolTip(tr("How full Claude Code's context is"));
    m_contextBar->setAccessibleName(tr("Claude Code context window usage"));
    m_contextBar->hide();
    m_contextWait = new QTimer(this);
    m_contextWait->setInterval(200);
    connect(m_contextWait, &QTimer::timeout, this, &ClaudeStatusBarController::lookForContextAnswer);

    // ANTS-3572 — MCP tokens-saved pill. Face shows the live session total
    // ("↓ 1.2M saved"); the tooltip adds this-month / this-year / all-time
    // from the persisted aggregate. Sits next to the context bar (both are
    // session telemetry). Styled dynamically (theme-aware) in its update slot
    // and applyTheme(); hidden until a saving accrues this session.
    m_tokensSavedChip = new QLabel(m_statusBar);
    m_tokensSavedChip->setObjectName(QStringLiteral("claudeTokensSavedChip"));
    m_tokensSavedChip->setAccessibleName(tr("MCP tokens saved this session"));
    m_tokensSavedChip->hide();

    // ANTS-7206 — how long Claude's prompt cache of this chat stays warm.
    // Hidden until the focused session has made a request that used it.
    m_cacheChip = new QLabel(m_statusBar);
    m_cacheChip->setObjectName(QStringLiteral("claudeCacheChip"));
    m_cacheChip->setTextFormat(Qt::PlainText);
    m_cacheChip->setAccessibleName(tr("Time left on Claude's memory of this chat"));
    m_cacheChip->hide();
    m_replyChip = new QLabel(m_statusBar);
    m_replyChip->setObjectName(QStringLiteral("claudeReplyChip"));
    m_replyChip->setTextFormat(Qt::PlainText);
    m_replyChip->setAccessibleName(tr("Claude's last reply"));
    m_replyChip->hide();
    // ANTS-5182 — how much of the Claude plan is used. The same in every tab;
    // hidden until Claude Code has reported it.
    m_planChip = new QLabel(m_statusBar);
    m_planChip->setObjectName(QStringLiteral("claudePlanChip"));
    m_planChip->setTextFormat(Qt::PlainText);
    m_planChip->setAccessibleName(tr("Claude plan used"));
    m_planChip->hide();
    m_overrideBtn = new QPushButton(m_statusBar);
    m_overrideBtn->setObjectName(QStringLiteral("claudeOverrideBtn"));
    m_overrideBtn->setAccessibleName(tr("Model and effort for every project"));
    m_overrideBtn->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
    m_overrideBtn->hide();
    m_overrideEnd = new QTimer(this);
    m_overrideEnd->setSingleShot(true);
    connect(m_overrideEnd, &QTimer::timeout, this, &ClaudeStatusBarController::refreshOverrideButton);
    m_compactBtn = new QPushButton(tr("Compact"), m_statusBar);
    m_compactBtn->setObjectName(QStringLiteral("claudeCompactBtn"));
    m_compactBtn->setAccessibleName(tr("Shrink this chat"));
    m_compactBtn->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
    m_compactBtn->hide();
    connect(m_compactBtn, &QPushButton::clicked,
            this, &ClaudeStatusBarController::askForCompact);
    // ANTS-8139 — hidden unless Claude can read this chat's keys.
    m_keysChip = new QLabel(tr("Keys not hidden"), m_statusBar);
    m_keysChip->setObjectName(QStringLiteral("claudeKeysChip"));
    m_keysChip->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
    m_keysChip->hide();
    m_requests = new ClaudeRequestTracker(this);
    connect(m_requests, &ClaudeRequestTracker::tasksChanged,
            this, &ClaudeStatusBarController::refreshCacheChip);
    m_cacheTick = new QTimer(this);
    m_cacheTick->setSingleShot(true);
    connect(m_cacheTick, &QTimer::timeout,
            this, &ClaudeStatusBarController::refreshCacheChip);

    // ANTS-5620 — unread session_message mail for the focused tab's project.
    // Hidden until mail waits.
    m_mailChip = new QLabel(m_statusBar);
    m_mailChip->setObjectName(QStringLiteral("claudeMailChip"));
    m_mailChip->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
    m_mailChip->setAccessibleName(tr("Unread messages from other Claude Code sessions"));
    m_mailChip->hide();

    // Review Changes button (shown when Claude edits files). Size/height
    // intentionally left at Qt's default, under the global QPushButton
    // stylesheet. applyTheme() applies the palette force-set for contrast
    // without adding compact-height overrides.
    m_reviewBtn = new QPushButton("Review Changes", m_statusBar);
    // Fixed horizontal sizePolicy — never squeezed for the benefit of
    // the notification slot. See "Status-bar layout rule" in MainWindow's ctor.
    m_reviewBtn->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
    m_reviewBtn->setAccessibleName(tr("Review Claude code changes"));
    m_reviewBtn->hide();
    // Click → reviewClicked signal. MainWindow connects the signal to
    // showDiffViewer; this indirection lets future consumers (command
    // palette, remote-control verb) wire to the same surface.
    connect(m_reviewBtn, &QPushButton::clicked,
            this, &ClaudeStatusBarController::reviewClicked);

    // ANTS-1053 — Background tasks button. One ClaudeBgTaskTracker is
    // created per shell PID (via trackBgShell) so background tabs keep
    // their task state live across tab switches. The button itself is a
    // single widget; refreshBgTasksButton reads from the focused tab's
    // per-PID tracker entry.
    m_bgTasksBtn = new QPushButton(tr("Background Tasks"), m_statusBar);
    m_bgTasksBtn->setAccessibleName(tr("Background tasks"));
    m_bgTasksBtn->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
    m_bgTasksBtn->hide();
    connect(m_bgTasksBtn, &QPushButton::clicked,
            this, &ClaudeStatusBarController::bgTasksClicked);

    // ANTS-1158 — task-list chip. Sibling to bg-tasks; same size
    // contract. Hidden until the focused tab's transcript reports
    // ≥ 1 plan row. Label shape "<done>/<total>", e.g. 3/5; hidden
    // once every task is done.
    m_tasks = new ClaudeTaskListTracker(this);
    // Empty initial label — the hide() below + ANTS-1246 hide predicate
    // (total <= 0 || done >= total) mean the chip is never shown before
    // the first refreshTasksButton tick. Constructing with "☰ 0/0" was
    // internally inconsistent with that hide contract.
    m_tasksBtn = new QPushButton(QString(), m_statusBar);
    m_tasksBtn->setObjectName(QStringLiteral("claudeTasksBtn"));
    m_tasksBtn->setAccessibleName(tr("Task list"));
    m_tasksBtn->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
    m_tasksBtn->hide();
    connect(m_tasksBtn, &QPushButton::clicked,
            this, &ClaudeStatusBarController::tasksClicked);
    // ANTS-1219-INV-5: tracker → controller feedback connect. A
    // parser-driven content change (file appended on disk →
    // ClaudeTranscriptWatch::changed → rescan after the ANTS-5050
    // debounce → tasksChanged) re-runs refreshTasksButton on the same
    // thread (Qt::AutoConnection, direct delivery), so the chip follows
    // the tracker as soon as the rescan runs.
    connect(m_tasks, &ClaudeTaskListTracker::tasksChanged,
            this, &ClaudeStatusBarController::refreshTasksButton);

    // ANTS-1226 — model recommender chip.
    m_modelBtn = new QPushButton(QString(), m_statusBar);
    m_modelBtn->setObjectName(QStringLiteral("claudeModelBtn"));
    m_modelBtn->setAccessibleName(tr("Model recommendation"));
    m_modelBtn->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
    m_modelBtn->hide();
    connect(m_modelBtn, &QPushButton::clicked, this,
            &ClaudeStatusBarController::onModelChipClicked);

    // ANTS-1888 — the model this chat uses, immediately after the recommender
    // chip.
    m_modelStateBtn = new QPushButton(QString(), m_statusBar);
    m_modelStateBtn->setObjectName(QStringLiteral("claudeModelStateBtn"));
    m_modelStateBtn->setAccessibleName(tr("Current Claude model"));
    m_modelStateBtn->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
    m_modelStateBtn->setFlat(true);   // it reads as a pill, like its neighbours
    m_modelStateBtn->setFocusPolicy(Qt::NoFocus);
    m_modelStateBtn->hide();

    // ANTS-6749 — the thinking level Claude Code recorded, in its own pill
    // beside the model.
    m_thinkingBtn = new QPushButton(QString(), m_statusBar);
    m_thinkingBtn->setObjectName(QStringLiteral("claudeThinkingBtn"));
    m_thinkingBtn->setAccessibleName(tr("Claude thinking level"));
    m_thinkingBtn->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
    m_thinkingBtn->setFlat(true);
    m_thinkingBtn->setFocusPolicy(Qt::NoFocus);
    m_thinkingBtn->hide();

    // ANTS-6838 — each opens the choice of what new chats use.
    for (QPushButton *b : {m_modelStateBtn, m_thinkingBtn, m_overrideBtn}) {
        connect(b, &QPushButton::clicked, this, &ClaudeStatusBarController::modelChoiceClicked);
        b->setCursor(Qt::PointingHandCursor);
    }

    // Error indicator label — surfaces the exit-code from the
    // commandFailed terminal signal, auto-hides after the timeout the
    // caller passes to setError().
    m_errorLabel = new QLabel(m_statusBar);
    m_errorLabel->setAccessibleName(tr("Last command error"));
    // Styled dynamically by applyTheme()
    m_errorLabel->hide();

    // ANTS-5762 — the bar order (user, 2026-10-19). The group is right-aligned,
    // so the occasional pills go first: they hold no slot when hidden
    // (pinSlots), and their coming and going moves none of the steady pills
    // after them. The last-reply pill fits its text, so it goes first: a change
    // of its width moves no other pill (ANTS-7216).
    m_statusBar->addPermanentWidget(m_replyChip);
    m_statusBar->addPermanentWidget(m_planChip);
    m_statusBar->addPermanentWidget(m_overrideBtn);
    m_statusBar->addPermanentWidget(m_compactBtn);
    m_statusBar->addPermanentWidget(m_keysChip);
    m_statusBar->addPermanentWidget(m_mailChip);
    m_statusBar->addPermanentWidget(m_bgTasksBtn);
    m_statusBar->addPermanentWidget(m_tasksBtn);
    m_statusBar->addPermanentWidget(m_errorLabel);
    m_statusBar->addPermanentWidget(m_statusLabel);
    m_statusBar->addPermanentWidget(m_modelBtn);
    m_statusBar->addPermanentWidget(m_modelStateBtn);
    m_statusBar->addPermanentWidget(m_thinkingBtn);
    m_statusBar->addPermanentWidget(m_contextBar);
    m_statusBar->addPermanentWidget(m_cacheChip);
    m_statusBar->addPermanentWidget(m_tokensSavedChip);
    m_statusBar->addPermanentWidget(m_reviewBtn);

    // ANTS-5759 — the pills with no click action open their tooltip in a
    // window on a click; the others keep their action.
    statusinfo::attach(m_statusLabel,     tr("Claude status"));
    statusinfo::attach(m_contextBar,      tr("Context"), [this] { askWhatFillsContext(); });
    statusinfo::attach(m_cacheChip,       tr("Chat cache"));
    statusinfo::attach(m_replyChip,       tr("Last reply"));
    statusinfo::attach(m_planChip,        tr("Claude plan"));
    statusinfo::attach(m_tokensSavedChip, tr("Tokens saved"));
    statusinfo::attach(m_mailChip,        tr("Mail"));
    statusinfo::attach(m_keysChip,        tr("Keys not hidden"));
    statusinfo::attach(m_errorLabel,      tr("Last command error"));
}

void ClaudeStatusBarController::attach(ClaudeIntegration *integration,
                                       ClaudeTabTracker *tracker,
                                       ColoredTabBar *coloredTabBar,
                                       QTabWidget *tabWidget) {
    m_integration = integration;
    m_tracker = tracker;
    m_coloredTabBar = coloredTabBar;
    m_tabWidget = tabWidget;

    // Per-tab activity tracker. Always available (its polling cost is
    // trivial: one /proc read per tracked shell every 2 s, zero when
    // no shell has Claude). The user-facing toggle
    // claude_tab_status_indicator gates the glyph rendering at the
    // provider level — flipping it off doesn't destroy the tracker, it
    // just makes the provider return Glyph::None until the toggle
    // flips back on. That way live config reloads take effect on the
    // next paint without any construct/destruct dance.
    if (m_coloredTabBar) {
        // Provider: look up the tab's active terminal, read its shell
        // PID, and translate the tracker's per-shell state into a
        // Glyph. The `awaitingInput` flag short-circuits whatever the
        // transcript parser said because a pending prompt is what the
        // user most needs to notice.
        m_coloredTabBar->setClaudeIndicatorProvider([this](int tabIndex) {
            ClaudeTabIndicator ind;
            if (!m_tracker) return ind;
            if (m_tabIndicatorEnabledProvider &&
                !m_tabIndicatorEnabledProvider()) return ind;  // toggle off
            auto *term = m_terminalAtTabProvider
                ? m_terminalAtTabProvider(tabIndex) : nullptr;
            if (!term) return ind;
            const pid_t pid = term->shellPid();
            if (pid <= 0) return ind;
            // ANTS-1873 — shared resolver. INV-5 widens the Bash check to
            // case-insensitive (the pre-fix lambda was case-sensitive
            // `s.tool == "Bash"`); unification with the status bar's
            // toLower() lookup in stateFace().
            const claudestate::Resolved r =
                claudestate::fromShell(m_tracker->shellState(pid));
            ind.glyph = stateFace(r).glyph;
            if (r.base == ClaudeState::NotRunning && m_parkedProvider && m_parkedProvider(pid))
                ind.glyph = ClaudeTabIndicator::Glyph::Idle;
            if (ind.glyph != ClaudeTabIndicator::Glyph::None) return ind;
            if (const auto status = term->programStatus()) return indicatorOf(*status);
            return ind;
        });
    }
    // Repaint the tab bar whenever any shell's state transitions.
    // Cheap — QWidget::update() coalesces to one paint per event
    // loop iteration, and paintEvent only queries the tracker once
    // per tab. Also refresh the hover tooltip for the owning tab so
    // the user can hover-to-disambiguate ("Claude: Bash" vs
    // "Claude: reading a file") without opening the tab.
    if (m_tracker) {
        connect(m_tracker, &ClaudeTabTracker::shellStateChanged,
                this, &ClaudeStatusBarController::refreshTabStates);
    }

    // ANTS-1873 — repaint the status-bar label whenever the focused
    // tab's tracker entry changes. Distinct from the tab-bar repaint
    // connect above (which updates per-tab dot + tooltips); this one
    // drives the bottom Claude: <state> label so a tracker write (e.g.
    // markShellAwaitingInput, watcher-driven reparseTranscript) shows
    // up on the bar without waiting for an integration signal.
    if (m_tracker) {
        connect(m_tracker, &ClaudeTabTracker::shellStateChanged,
                this, [this](pid_t shellPid) {
            auto *focused = m_focusedTerminalProvider
                ? m_focusedTerminalProvider() : nullptr;
            if (!focused || focused->shellPid() != shellPid) return;
            apply();
            // The chat's size moves with the state; MainWindow's status tick
            // stops while the window is in the background.
            refreshCacheChip();
        });
    }

    // ANTS-1915 — fire any deferred manual chip-switch when its owning shell
    // transitions to Idle (turn complete).
    if (m_tracker) {
        connect(m_tracker, &ClaudeTabTracker::shellStateChanged,
                this, [this](pid_t shellPid) {
            maybeFireDeferredChipSwitch(shellPid);
        });
    }

    if (!m_integration) return;

    // ANTS-1873 — integration signals are kept as apply() nudges; their
    // payloads are now ignored (the source of truth is the focused tab's
    // tracker entry, read inside apply()).
    connect(m_integration, &ClaudeIntegration::stateChanged,
            this, [this](ClaudeState, const QString &) { apply(); });

    connect(m_integration, &ClaudeIntegration::planModeChanged,
            this, [this](bool) { apply(); });

    connect(m_integration, &ClaudeIntegration::auditingChanged,
            this, [this](bool) { apply(); });

    connect(m_integration, &ClaudeIntegration::contextUpdated,
            this, [this](int percent) {
        // 0.6.26 — contextUpdated(0) is emitted by ClaudeIntegration::setShellPid
        // on every tab switch as part of the state reset (alongside
        // stateChanged(NotRunning)). Previously we called show() here
        // unconditionally, which re-exposed the bar at 0% immediately after
        // the NotRunning handler had hidden it — so a fresh tab (or a tab
        // where Claude was never started) still painted a "0%" widget in
        // the status bar. Hide when no tokens are known; a real session
        // with a small context still shows, at 0%.
        if (m_integration->contextTokens() <= 0) {
            m_contextBar->hide();
            return;
        }
        m_contextBar->setValue(percent);
        m_contextBar->show();
        // Colour: green to 60%, yellow above it, red when nearly full.
        const Theme &th = Themes::byName(m_currentThemeName);
        QString chunkColor = th.ansi[2].name();  // green
        if (percent >= kContextNearlyFullPercent)
            chunkColor = th.ansi[1].name();  // red
        else if (percent > 60) chunkColor = th.ansi[3].name();  // yellow
        statusbarslot::setStyleSheet(m_contextBar, contextMeterStyle(th, chunkColor));
        refreshContextText();
    });

    // ANTS-3572 — tokens-saved pill. Face = live session (humanized); tooltip
    // adds this-month / this-year / all-time from the persisted aggregate.
    // Hidden when the feature is off or nothing was saved this session.
    // ANTS-3579 — a dispatch is only a NUDGE; the render reads the FOCUSED
    // project (§ 2.2), not the signal arg. refreshTokensSavedChip() is the named
    // method MainWindow::refreshStatusBarForActiveTab() also calls on a tab
    // switch (INV-7), so the pill re-scopes to whichever project's tab is active.
    // ANTS-5092 — every MCP call nudges, and a refresh stats config.json,
    // canonicalises the cwd and builds the usage report. A burst of calls
    // coalesces into one refresh; 250 ms is the author's choice, not measured.
    m_tokensSavedRefresh = new QTimer(this);
    m_tokensSavedRefresh->setSingleShot(true);
    m_tokensSavedRefresh->setInterval(250);
    connect(m_tokensSavedRefresh, &QTimer::timeout,
            this, [this] { refreshTokensSavedChip(); });
    connect(m_integration, &ClaudeIntegration::tokensSavedUpdated,
            this, [this](qint64) {
        if (!m_tokensSavedRefresh->isActive()) m_tokensSavedRefresh->start();
    });

    // ANTS-5169 — a read of a .env*, *.pem or id_* file is worth a longer look.
    connect(m_integration, &ClaudeIntegration::sensitiveFileRead,
            this, [this](const QString &path) {
        emit statusMessageRequested(
            QStringLiteral("⚠ Claude read a secrets file: %1").arg(path), 10000);
    });

    connect(m_integration, &ClaudeIntegration::fileTouched,
            this, [this](const QString &path, bool edited) {
        emit statusMessageRequested(
            (edited ? QStringLiteral("Claude edited: %1") : QStringLiteral("Claude read: %1"))
                .arg(path), 3000);
        // 0.6.22 — refreshReviewButton decides visibility + enabled state:
        //   * not a git repo (or no cwd) → hidden entirely
        //   * git repo with no diff     → visible but disabled
        //   * git repo with diff        → visible and enabled
        // This replaces the old unconditional show() which could leave
        // the button visible in non-git contexts (where clicking it
        // only produced a "No changes detected" toast).
        emit reviewButtonShouldRefresh();
    });

    connect(m_integration, &ClaudeIntegration::permissionRequested,
            this, [this](const QString &tool, const QString &input) {
        // ANTS-1835 — route the prompt to its owning tab BEFORE painting the
        // bottom-bar message + buttons. The hook server is a
        // single UDS shared across every Claude in every tab, and the
        // PermissionRequest hook is deliberately ungated at the integration
        // layer (claude_status_bar_per_tab I3) — the slot must do the
        // routing. Resolve the owning shell from the hook's session_id (the
        // SAME routing the glyph used). When the session isn't tracked yet
        // (first prompt before the poll notices the new Claude child) fall
        // back to the focused tab, matching the pre-1835 contract that the
        // bottom bar owns the active tab's prompt.
        const pid_t owningPid = m_tracker
            ? m_tracker->shellForSessionId(m_integration->lastHookSessionId())
            : 0;
        pid_t focusedPid = 0;
        if (auto *term = m_currentTerminalProvider
                             ? m_currentTerminalProvider() : nullptr)
            focusedPid = term->shellPid();
        const pid_t awaitingPid = owningPid > 0 ? owningPid : focusedPid;
        const bool belongsToFocused = owningPid <= 0 || owningPid == focusedPid;

        QString rawRule = tool;
        if (!input.isEmpty()) rawRule += "(" + input + ")";
        // Normalize and generalize to a useful allowlist pattern
        QString rule = ClaudeAllowlistDialog::normalizeRule(rawRule);
        QString gen = ClaudeAllowlistDialog::generalizeRule(rule);
        if (!gen.isEmpty()) rule = std::move(gen);

        // Tab-glyph feedback: flag the owning tab's shell as awaiting input
        // so its tab-bar dot turns loud/red — ALWAYS, even for a
        // background-tab prompt. Only the bottom-bar message/buttons are
        // gated on belongsToFocused (the glyph IS the at-a-glance signal for
        // a prompt on a tab you're not looking at). The rule is retained so
        // a switch back to a backgrounded tab can rebuild its prompt UI
        // (ANTS-1851).
        if (m_tracker && awaitingPid > 0)
            m_tracker->markShellAwaitingInput(awaitingPid, true, rule);

        showPermissionPrompt(awaitingPid, belongsToFocused, rule);
    });
}

void ClaudeStatusBarController::showPermissionPrompt(pid_t awaitingPid,
                                                     bool belongsToFocused,
                                                     const QString &rule) {
    // Per-shell dedup (ANTS-1850). Remove only anchors this prompt
    // legitimately supersedes:
    //   * the SAME owning shell's prior anchor (a re-prompt), and
    //   * the scroll-scan path's bare buttons (no awaitingPid property),
    //     which must never stack beside the hook UI.
    // A DIFFERENT shell's pending hook anchor is LEFT ALONE: deleting it
    // would sever the retraction connections that clear ITS tab's glyph,
    // orphaning that dot until restart (the original ANTS-1850 symptom —
    // two prompts in different tabs, one dot stuck lit). Keeping each
    // pending prompt's anchor independent is what lets its own resolution
    // clear its own glyph.
    for (auto *w : m_statusBar->findChildren<QWidget *>(QStringLiteral("claudeAllowBtn"))) {
        const QVariant pidVar = w->property("claudeAwaitingPid");
        const qlonglong p = pidVar.toLongLong();
        const bool sameShell = (p > 0 && p == static_cast<qlonglong>(awaitingPid));
        const bool scrollScanButton = !pidVar.isValid() || p <= 0;
        if (sameShell || scrollScanButton)
            w->deleteLater();
    }

    // btnWidget is the lifecycle anchor for the retraction connections
    // that clear the glyph (wired below). It exists even for a
    // background-tab prompt — kept hidden — so the owning tab's dot is
    // cleared when the prompt resolves.
    // 0.6.29 — same objectName as the scroll-scan path's button so the
    // tab-switch cleanup in refreshStatusBarForActiveTab removes both.
    auto *btnWidget = new QWidget(m_statusBar);
    btnWidget->setObjectName(QStringLiteral("claudeAllowBtn"));
    // Tag the anchor with its owning shell so the per-shell dedup above can
    // tell a re-prompt (same pid → supersede) from a different tab's still-
    // pending prompt (keep). ANTS-1850.
    btnWidget->setProperty("claudeAwaitingPid", static_cast<qlonglong>(awaitingPid));
    // Fixed horizontal sizePolicy — must never be squeezed when the
    // notification slot is wide (user spec 2026-04-18).
    btnWidget->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);

    auto clearPromptActive = [this, awaitingPid]() {
        // ANTS-1873 — the tracker is the source of truth. Updating it
        // emits shellStateChanged → apply() automatically.
        if (m_tracker && awaitingPid > 0)
            m_tracker->markShellAwaitingInput(awaitingPid, false);
    };

    if (belongsToFocused) {
        emit statusMessageRequested(QString("Claude permission: %1").arg(rule), 0);

        // Enhanced permission action buttons
        auto *btnLayout = new QHBoxLayout(btnWidget);
        btnLayout->setContentsMargins(0, 0, 0, 0);
        btnLayout->setSpacing(4);

        const Theme &th = Themes::byName(m_currentThemeName);
        const QString buttonStyle = QStringLiteral(
            "QPushButton { background: %1; color: %2; border-radius: 3px; "
            "padding: 1px 8px; font-size: 10px; }")
            .arg(th.bgSecondary.name(), th.textPrimary.name());
        // ANTS-5906 — one Dismiss, not Allow and Deny: nothing here answers
        // Claude Code, whose own prompt stays in the terminal.
        auto *dismissBtn = new QPushButton("Dismiss", btnWidget);
        dismissBtn->setToolTip("Hide this notice. Answer Claude in the terminal.");
        dismissBtn->setStyleSheet(buttonStyle);
        auto *addBtn = new QPushButton("Add to allowlist", btnWidget);
        addBtn->setStyleSheet(buttonStyle);

        btnLayout->addWidget(dismissBtn);
        btnLayout->addWidget(addBtn);
        // ANTS-5753 — at the left end, so the pills do not shift.
        m_statusBar->insertPermanentWidget(0, btnWidget);

        // ANTS-1873 — the tracker was set true by the caller
        // (permissionRequested slot or MainWindow scroll-scan); apply()
        // is now driven by the tracker's shellStateChanged signal.
        apply();

        connect(dismissBtn, &QPushButton::clicked, btnWidget, [this, btnWidget, clearPromptActive]() {
            btnWidget->deleteLater();
            emit statusMessageCleared();
            clearPromptActive();
        });
        connect(addBtn, &QPushButton::clicked, this, [this, rule, btnWidget, clearPromptActive]() {
            emit allowlistRequested(rule);
            btnWidget->deleteLater();
            emit statusMessageCleared();
            clearPromptActive();
        });
    } else {
        // Background-tab prompt — the owning tab's glyph already flags it;
        // don't paint the message/buttons on the focused tab. btnWidget
        // stays a hidden anchor for the retraction wiring.
        btnWidget->hide();
    }

    // Retraction — clear the buttons + glyph when the prompt resolves.
    // Scope the primary signal (`claudePermissionCleared`) to the OWNING
    // terminal so a prompt resolving in tab A can't clear tab B's still-
    // pending glyph (ANTS-1850; with per-shell anchors now coexisting, the
    // pre-1850 "listen on every terminal" would mis-fire). When the owning
    // shell isn't resolvable (untracked / awaitingPid <= 0) fall back to
    // every terminal — the pre-1835 behaviour.
    // Don't tie retraction to `outputReceived`, which fires on every
    // repaint and would retract while the prompt is still visible.
    TerminalWidget *owningTerm = nullptr;
    if (m_tabWidget && awaitingPid > 0) {
        for (auto *term : m_tabWidget->findChildren<TerminalWidget *>()) {
            if (term->shellPid() == awaitingPid) { owningTerm = term; break; }
        }
    }
    auto wireCleared = [btnWidget, clearPromptActive](TerminalWidget *term) {
        auto conn = std::make_shared<QMetaObject::Connection>();
        *conn = connect(term, &TerminalWidget::claudePermissionCleared,
                        btnWidget, [btnWidget, conn, clearPromptActive]() {
            QObject::disconnect(*conn);
            btnWidget->deleteLater();
            clearPromptActive();
        });
    };
    if (owningTerm) {
        wireCleared(owningTerm);
    } else if (m_tabWidget) {
        for (auto *term : m_tabWidget->findChildren<TerminalWidget *>())
            wireCleared(term);
    }

    // 0.6.31 — belt-and-suspenders retraction. `claudePermissionCleared`
    // above only fires if the scroll-scanner saw this prompt; a hook-only
    // prompt (unmatched footer format, scrolled past the lookback window,
    // headless session) needs `toolFinished` (permission granted + tool
    // done) / `sessionStopped` (session ended) as proxies so the button
    // doesn't linger. These come from the SINGLETON integration, which
    // always reflects the FOCUSED tab — guard so a background anchor isn't
    // wrongly cleared by the focused tab's tool finishing (ANTS-1850).
    auto focusedMatches = [this, awaitingPid]() -> bool {
        if (awaitingPid <= 0) return true;   // unrouted → behave as before
        auto *term = m_currentTerminalProvider ? m_currentTerminalProvider() : nullptr;
        return term && term->shellPid() == awaitingPid;
    };
    auto finishedConn = std::make_shared<QMetaObject::Connection>();
    *finishedConn = connect(m_integration, &ClaudeIntegration::toolFinished,
                            btnWidget, [btnWidget, finishedConn, clearPromptActive, focusedMatches](const QString &, bool) {
        if (!focusedMatches()) return;       // not this tab's tool — keep waiting
        QObject::disconnect(*finishedConn);
        btnWidget->deleteLater();
        clearPromptActive();
    });
    auto stoppedConn = std::make_shared<QMetaObject::Connection>();
    *stoppedConn = connect(m_integration, &ClaudeIntegration::sessionStopped,
                           btnWidget, [btnWidget, stoppedConn, clearPromptActive, focusedMatches](const QString &) {
        if (!focusedMatches()) return;
        QObject::disconnect(*stoppedConn);
        btnWidget->deleteLater();
        clearPromptActive();
    });
}

void ClaudeStatusBarController::maybeShowPromptForActiveTab(pid_t focusedPid) {
    if (!m_tracker || focusedPid <= 0) return;
    const auto st = m_tracker->shellState(focusedPid);
    if (!st.awaitingInput || st.awaitingRule.isEmpty()) return;
    // The newly-focused tab has a still-pending permission prompt whose
    // bottom-bar buttons were torn down on the previous tab switch
    // (refreshStatusBarForActiveTab Category C). Re-paint them so the user
    // sees it and can add its rule from the bar. The prompt now belongs to the
    // focused tab, so belongsToFocused is true.
    // ANTS-1851.
    showPermissionPrompt(focusedPid, /*belongsToFocused=*/true, st.awaitingRule);
}

void ClaudeStatusBarController::clearPromptAnchorsForTabSwitch(pid_t newlyFocusedPid) {
    if (!m_statusBar) return;
    // The hook-server path uses a QWidget container named "claudeAllowBtn"
    // holding Dismiss/Add children; the scroll-scan path creates a bare
    // QPushButton with the same objectName. Finding by QWidget covers both.
    for (auto *w : m_statusBar->findChildren<QWidget *>(QStringLiteral("claudeAllowBtn"))) {
        const QVariant pidVar = w->property("claudeAwaitingPid");
        const qlonglong p = pidVar.toLongLong();
        // ANTS-1852 — keep a BACKGROUND tab's still-pending anchor alive
        // (hidden) instead of destroying it. The anchor owns the
        // claudePermissionCleared / toolFinished / sessionStopped retraction
        // connections (scoped to the owning terminal — INV-3) that clear the
        // tab's awaiting-input dot. Pre-1852 the blanket deleteLater severed
        // them on switch-away, so a prompt resolving while you viewed a
        // DIFFERENT tab left the dot stuck lit until the next switch back. A
        // surviving hidden anchor catches its own off-tab resolution and
        // clears the glyph. Still deleteLater'd: the focused tab's own anchor
        // (rebuilt fresh by maybeShowPromptForActiveTab right after the
        // Category-C teardown), scroll-scan bare buttons (no pid property),
        // and any anchor whose shell is no longer awaiting input (resolved /
        // shell gone). newlyFocusedPid <= 0 (teardown) deletes everything.
        const bool pending =
            newlyFocusedPid > 0 && pidVar.isValid() && p > 0 &&
            p != static_cast<qlonglong>(newlyFocusedPid) &&
            m_tracker &&
            m_tracker->shellState(static_cast<pid_t>(p)).awaitingInput;
        if (pending)
            w->hide();
        else
            w->deleteLater();
    }
}

// ANTS-1873 — setPromptActive / setPlanMode / setAuditing are kept as
// thin apply() triggers so existing MainWindow callers still compile.
// The value parameters are ignored: apply() re-derives state from the
// focused tab's tracker entry every call.
void ClaudeStatusBarController::setPromptActive(bool /*active*/) {
    apply();
}

void ClaudeStatusBarController::setPlanMode(bool /*active*/) {
    apply();
}

void ClaudeStatusBarController::setAuditing(bool /*active*/) {
    apply();
}

void ClaudeStatusBarController::setError(const QString &text,
                                         const QString &tooltip,
                                         int autoHideMs) {
    if (!m_errorLabel) return;
    m_errorLabel->setText(text);
    m_errorLabel->setToolTip(tooltip);
    m_errorLabel->show();
    // Cancel any prior auto-hide; without this a second setError() in
    // the first's window would inherit the prior singleShot and hide
    // the new message early.
    if (!m_errorHideTimer) {
        m_errorHideTimer = new QTimer(this);
        m_errorHideTimer->setSingleShot(true);
        connect(m_errorHideTimer, &QTimer::timeout,
                m_errorLabel, &QWidget::hide);
    }
    m_errorHideTimer->stop();
    // autoHideMs <= 0 means "sticky" — leave shown until clearError().
    if (autoHideMs > 0) m_errorHideTimer->start(autoHideMs);
}

void ClaudeStatusBarController::clearError() {
    if (m_errorHideTimer) m_errorHideTimer->stop();
    if (m_errorLabel) m_errorLabel->hide();
}

void ClaudeStatusBarController::resetForTabSwitch() {
    // ANTS-1873 — cached scalars deleted; the trailing apply() below
    // re-derives the new focused tab's display state from its tracker
    // entry. Widget hides + bg-tasks/tasks/model-chip resets remain.
    if (m_reviewBtn)   m_reviewBtn->hide();
    if (m_contextBar)  m_contextBar->hide();
    if (m_cacheChip)   m_cacheChip->hide();
    if (m_replyChip)   m_replyChip->hide();
    if (m_compactBtn)  m_compactBtn->hide();
    if (m_keysChip)    m_keysChip->hide();
    if (m_bgTasksBtn)  m_bgTasksBtn->hide();
    // ANTS-1053 — per-PID trackers retain their transcript paths across
    // tab switches; only the button visibility is reset here. The next
    // refreshBgTasksButton tick re-derives the count for the new focused tab.
    if (m_tasksBtn)    m_tasksBtn->hide();
    // ANTS-1219-INV-4: tab-switch reset clears the tracker's bound
    // path synchronously so a stale path from the prior tab cannot
    // contribute tasks under the newly-focused tab. The next
    // refreshTasksButton tick re-binds via INV-1.
    if (m_tasks)       m_tasks->setTranscriptPath(QString());
    // ANTS-1814 — the model-recommender chip was the one tracker omitted from
    // the tab-switch reset: it would keep showing the prior tab's "→ Opus"
    // recommendation (with a click that sends `/model …` to the now-focused,
    // wrong tab) until the next 2 s timer tick. Hide it and drop its mtime
    // cache so refreshModelChip re-scores against the newly-focused tab.
    if (m_modelBtn)    m_modelBtn->hide();
    m_modelChipPath.clear();
    m_modelChipMtimeMs = -1;
    // ANTS-1888 — same reset for the model-state chip so it doesn't briefly
    // show the previous tab's tier after a switch.
    if (m_modelStateBtn) m_modelStateBtn->hide();
    if (m_thinkingBtn)   m_thinkingBtn->hide();
    m_modelStatePath.clear();
    m_modelStateMtimeMs = -1;
    apply();
}

void ClaudeStatusBarController::applyTheme(const QString &themeName) {
    m_currentThemeName = themeName;
    const Theme &th = Themes::byName(m_currentThemeName);
    if (m_statusLabel)
        m_statusLabel->setStyleSheet(statusLabelStyle(th.textSecondary.name()));
    if (m_contextBar)
        m_contextBar->setStyleSheet(contextMeterStyle(th, th.ansi[2].name()));
    if (m_reviewBtn) {
        // 0.6.26 — a custom-styled Review Changes button looked wildly out
        // of place in the status bar. The global QPushButton rule
        // (themedstylesheet.cpp) is the target styling. Stop over-styling
        // the enabled state: reset the font to Qt's default, clear any
        // fixedHeight.
        //
        // Disabled state — the button stays visible on clean git repos so
        // the user still sees "Claude edited something" (see
        // MainWindow::refreshReviewButton). The visual must
        // clearly read as non-actionable without shouting. Three layered
        // cues: italic text (typographic "this is passive"), dashed border
        // (borrowed from common desktop-toolkit conventions for disabled
        // chip buttons), and disabledText on bgSecondary (muted palette).
        // Only the :disabled selector is set on the widget, so the global
        // QPushButton enabled/hover/pressed rules still apply for the
        // enabled state — no duplication, no drift.
        //
        // Palette force-set: survives the "dim on Gruvbox" contrast issue
        // on the enabled state regardless of how Qt composites the text
        // rect on a statusbar-parented widget (pre-0.6.26 this was
        // rendered dim even with the stylesheet's color property set —
        // root cause: platform style composited a reduced-alpha overlay).
        m_reviewBtn->setFont(QFont());
        m_reviewBtn->setMinimumHeight(0);
        m_reviewBtn->setMaximumHeight(QWIDGETSIZE_MAX);
        m_reviewBtn->setStyleSheet(QStringLiteral(
            "QPushButton:disabled {"
            "  color: %1;"
            "  background-color: %2;"
            "  border: 1px dashed %3;"
            "  font-style: italic;"
            "}").arg(themedstylesheet::disabledText(th).name(),
                     th.bgSecondary.name(),
                     th.border.name()));

        QPalette pal = m_reviewBtn->palette();
        pal.setColor(QPalette::Active,   QPalette::ButtonText, th.textPrimary);
        pal.setColor(QPalette::Inactive, QPalette::ButtonText, th.textPrimary);
        pal.setColor(QPalette::Disabled, QPalette::ButtonText,
                     themedstylesheet::disabledText(th));
        pal.setColor(QPalette::Active,   QPalette::WindowText, th.textPrimary);
        pal.setColor(QPalette::Inactive, QPalette::WindowText, th.textPrimary);
        pal.setColor(QPalette::Disabled, QPalette::WindowText,
                     themedstylesheet::disabledText(th));
        m_reviewBtn->setPalette(pal);
    }
    if (m_errorLabel)
        m_errorLabel->setStyleSheet(QStringLiteral("color: %1; padding: 0 4px; font-size: 11px;").arg(th.ansi[1].name()));
    // ANTS-3572 — keep the tokens-saved pill themed across live theme switches
    // (its update slot styles it on show; this covers a switch while shown).
    if (m_tokensSavedChip)
        m_tokensSavedChip->setStyleSheet(sessionPillStyle(th));
    if (m_cacheChip)
        m_cacheChip->setStyleSheet(sessionPillStyle(th));
    if (m_replyChip)
        m_replyChip->setStyleSheet(sessionPillStyle(th));
    if (m_planChip)
        m_planChip->setStyleSheet(sessionPillStyle(th));
    if (m_mailChip)   // ANTS-5620
        m_mailChip->setStyleSheet(mailChipStyle(th));
    if (m_keysChip)
        m_keysChip->setStyleSheet(mailChipStyle(th));
    pinSlots();   // ANTS-5753 — after the stylesheets the measure counts
}

void ClaudeStatusBarController::pinSlots() {
    // Candidates are each pill's longest texts; numbers use '8', the widest
    // digit in most fonts. Keep in step with the setText sites.
    QStringList states;
    for (const char *s : {"prompting", "planning", "auditing", "idle",
                          "thinking", "bash", "reading a file", "editing",
                          "searching", "browsing", "delegating", "compacting",
                          "waiting (88 bg)"})
        states << QStringLiteral("Claude: %1").arg(QLatin1String(s));

    statusbarslot::pin(m_statusLabel, states);
    statusbarslot::pin(m_cacheChip, {tr("Cache %1 min").arg(88), tr("Cache <1 min"),
                                     tr("Cache cold"), tr("Cold · %1").arg(QStringLiteral("888.8K")),
                                     tr("Compacted")});
    statusbarslot::pin(m_tokensSavedChip,
                       {QStringLiteral("↓ 888.8M saved"),
                        QStringLiteral("↓ 888.8B saved")});
    // ANTS-5762 — the occasional pills sit left of the steady ones and give
    // their slot back when hidden, so no gap is held for them.
    statusbarslot::pin(m_compactBtn, {tr("Compact"), tr("Compacting…")},
                       /*retainWhenHidden=*/false);
    statusbarslot::pin(m_mailChip, {tr("✉ %1 unread").arg(888)},
                       /*retainWhenHidden=*/false);
    statusbarslot::pin(m_keysChip, {tr("Keys not hidden")}, /*retainWhenHidden=*/false);
    statusbarslot::pin(m_reviewBtn, {QStringLiteral("Review Changes")});
    statusbarslot::pin(m_bgTasksBtn, {tr("Background Tasks (%1)").arg(88)},
                       /*retainWhenHidden=*/false);
    statusbarslot::pin(m_tasksBtn, {QStringLiteral("☰ 88/88")},
                       /*retainWhenHidden=*/false);
    statusbarslot::pin(m_modelBtn,
                       {tr("→ Haiku"), tr("→ Opus"), tr("→ Sonnet")});
    // ANTS-5762 — the model pill fits its text (user, 2026-10-19); only the
    // pills left of it shift when the model or thinking level changes.
    m_modelStateBtn->setMinimumWidth(0);
    m_modelStateBtn->setMaximumWidth(QWIDGETSIZE_MAX);
    // ANTS-6749 — the thinking pill fits its text too.
    m_thinkingBtn->setMinimumWidth(0);
    m_thinkingBtn->setMaximumWidth(QWIDGETSIZE_MAX);
    statusbarslot::pin(m_errorLabel, {QStringLiteral("Exit 888")},
                       /*retainWhenHidden=*/false);
    holdSlots(m_claudeHere);   // pin() above kept every steady slot
}

void ClaudeStatusBarController::holdSlots(bool claudeHere) {
    m_claudeHere = claudeHere;
    const Config &cfg = cachedConfig();
    for (QWidget *w : std::initializer_list<QWidget *>{
             m_statusLabel, m_contextBar, m_cacheChip, m_reviewBtn, m_modelStateBtn, m_thinkingBtn})
        statusbarslot::setRetain(w, claudeHere);
    // A pill switched off in Settings holds no slot in any tab.
    statusbarslot::setRetain(m_tokensSavedChip,
                             claudeHere && cfg.claudeTokensSavedChipEnabled());
    statusbarslot::setRetain(m_modelBtn,
                             claudeHere && cfg.claudeModelSuggestionChipEnabled());
}

QString ClaudeStatusBarController::sessionPathOf(TerminalWidget *terminal) const {
    if (!terminal) return {};
    // The tracker binds each shell to the transcript of the Claude process
    // running in it, and follows /clear to the new one (ANTS-6747).
    if (m_tracker) {
        QString own = m_tracker->transcriptPath(terminal->shellPid());
        if (!own.isEmpty()) return own;
        // ANTS-6627 — no Claude in this tab: the walk below would show
        // another tab's session, so the chips show nothing.
        if (m_tracker->shellState(terminal->shellPid()).state == ClaudeState::NotRunning)
            return {};
    }
    // Not bound yet: the newest session under the shell's project tree
    // (INV-11), which can be another tab's in the same tree (ANTS-5773).
    return m_integration ? m_integration->activeSessionPath(terminal->shellCwd())
                         : QString();
}

void ClaudeStatusBarController::refreshBgTasksButton() {
    if (!m_bgTasksBtn) return;
    // Resolve the focused shell's PID → look up its per-PID tracker.
    // Per-PID trackers (ANTS-1053) each follow their own transcript, so
    // background tabs stay up-to-date; we only need to update the
    // focused tab's transcript path on each tick.
    auto *focused = m_focusedTerminalProvider ? m_focusedTerminalProvider() : nullptr;
    const bool focusedTabPresent = (focused != nullptr);
    const pid_t focusedPid = focused ? focused->shellPid() : 0;

    // Lazy-create a tracker for the focused shell in case trackBgShell
    // wasn't called yet (e.g. restored tabs arriving before the signal
    // connection is wired).
    if (focusedPid > 0 && !m_bgTrackers.contains(focusedPid))
        trackBgShell(focusedPid);

    ClaudeBgTaskTracker *tracker = focusedPid > 0
        ? m_bgTrackers.value(focusedPid, nullptr) : nullptr;
    if (!tracker) {
        if (DebugLog::enabled(DebugLog::Claude))
            ANTS_LOG(DebugLog::Claude,
                     "bgtasks/refresh: focused-pid=%d no tracker — early return",
                     static_cast<int>(focusedPid));
        m_bgTasksBtn->hide();
        return;
    }

    // Scoped to the focused tab, so other projects' sessions never leak
    // into the bg-tasks surface (the user-reported 2026-04-27 bug, INV-11).
    QString cwd;
    if (focused) cwd = focused->shellCwd();
    const QString path = sessionPathOf(focused);
    const QString prevPath = tracker->transcriptPath();
    // ANTS-5773 § 2.3 — the focused tab's Claude start time retires tasks an
    // earlier process left, but only on that tab's own transcript: a path
    // from sessionPathOf's fallback can be another tab's session,
    // whose tasks it would wrongly retire.
    // Set before the path, so a re-bind's rescan already uses it.
    tracker->setProcessStartMs(
        m_tracker && !path.isEmpty() && path == m_tracker->transcriptPath(focusedPid)
            ? m_tracker->shellState(focusedPid).claudeStartMs : 0);
    tracker->setTranscriptPath(path);
    // 0.7.55 — sweep liveness only on unchanged path, not full rescan.
    // setTranscriptPath() triggers a full rescan only when the path changes.
    // The QFileSystemWatcher drives full rescan on transcript appends.
    if (!path.isEmpty() && path == prevPath) {
        tracker->poll();
        tracker->sweepLiveness();
    }

    const int running = tracker->runningCount();
    const int total = tracker->tasks().size();

    // ANTS-1052 diagnostic: log every refresh outcome so the user can
    // capture why the button hides under realistic conditions. Gated
    // on ANTS_DEBUG=claude (or runtime menu toggle). The transcript path
    // is logged by its basename only.
    if (DebugLog::enabled(DebugLog::Claude)) {
        const QString cwdShown = cwd.isEmpty()
            ? QStringLiteral("(empty)") : cwd;
        const QString pathShort = path.isEmpty()
            ? QStringLiteral("(empty)")
            : path.section('/', -1);
        const char *branch =
            (running > 0) ? "SHOW" :
            path.isEmpty() ? "HIDE/no-path" :
            (total == 0)  ? "HIDE/no-tasks-parsed" :
                            "HIDE/all-finished";
        // ANTS-1854 — log only on a state transition. The signature
        // excludes the prev-changed flag (a pure per-tick artifact)
        // and keys on the fields a reviewer cares about: tab presence,
        // resolved path, running/total counts, and the visibility
        // branch. Consecutive identical no-op polls are suppressed.
        const QString sig = QStringLiteral("%1|%2|%3|%4|%5")
            .arg(focusedTabPresent ? 1 : 0)
            .arg(pathShort)
            .arg(running)
            .arg(total)
            .arg(QLatin1String(branch));
        if (sig != m_lastBgTasksLogSig) {
            m_lastBgTasksLogSig = sig;
            ANTS_LOG(DebugLog::Claude,
                     "bgtasks/refresh: focused-tab=%s cwd=%s path=%s "
                     "prev-changed=%s running=%d total=%d → %s",
                     focusedTabPresent ? "yes" : "no",
                     cwdShown.toUtf8().constData(),
                     pathShort.toUtf8().constData(),
                     (path == prevPath) ? "no" : "yes",
                     running, total, branch);
        }
    }

    if (running <= 0) {
        // No active background work — keep the chrome quiet.
        m_bgTasksBtn->hide();
        return;
    }
    m_bgTasksBtn->setText(tr("Background Tasks (%1)").arg(running));
    m_bgTasksBtn->setToolTip(
        tr("%1 running · %2 total in this session").arg(running).arg(total));
    m_bgTasksBtn->show();
}

void ClaudeStatusBarController::refreshTasksButton() {
    if (!m_tasks || !m_tasksBtn) {
        ANTS_LOG(DebugLog::Claude,
                 "tasks/refresh: tracker=%p btn=%p — early return",
                 static_cast<void *>(m_tasks),
                 static_cast<void *>(m_tasksBtn));
        return;
    }

    QString cwd;
    auto *focused = m_focusedTerminalProvider
                        ? m_focusedTerminalProvider() : nullptr;
    if (focused) cwd = focused->shellCwd();
    const bool focusedTabPresent = (focused != nullptr);
    // ANTS-1219-INV-1: refresh wiring — resolver result becomes the
    // tracker's bound source path on every change. Empty path (no
    // live Claude / freshness floor rejected all candidates) is
    // pushed through identically and clears the tracker, satisfying
    // ANTS-1219-INV-3.
    const QString path = sessionPathOf(focused);
    const QString prevPath = m_tasks->transcriptPath();
    if (path != prevPath)
        m_tasks->setTranscriptPath(path);

    // ANTS-1219-INV-6: polling rescue — QFileSystemWatcher silently
    // drops its watch on atomic rewrite (Claude writes the JSONL via
    // tmpfile+rename), so fileChanged stops firing and the dialog
    // freezes. poll() mtime-checks m_transcriptPath and only rescans
    // on real change. Same shape as ClaudeBgTaskTracker::sweepLiveness
    // on the bg-tasks side.
    //
    // ANTS-1458 — latency instrumentation (phase 1). Sample mtime +
    // task count BEFORE poll() so the debug log can report whether
    // (a) the tick saw an mtime advance, (b) the rescan picked up
    // new tasks, and (c) how long the parse took. Cheap (no extra
    // stat — QFileInfo's lastModified is the same call poll() makes
    // internally; the value reads from kernel cache after the first
    // hit per tick).
    const int beforeTotal = m_tasks->totalCount();
    QFileInfo preFi(path);
    const qint64 preMtimeMs = (path.isEmpty() || !preFi.exists())
        ? -1 : preFi.lastModified().toMSecsSinceEpoch();
    const qint64 preRescanMs = m_tasks->lastRescanMtimeMs();
    QElapsedTimer pollTimer;
    pollTimer.start();
    m_tasks->poll();
    const qint64 pollDurUs = pollTimer.nsecsElapsed() / 1000;

    const int total      = m_tasks->totalCount();
    const int inProgress = m_tasks->inProgressCount();
    const int pending    = m_tasks->pendingCount();
    const int done       = m_tasks->completedCount();

    // Diagnostic logging mirrors refreshBgTasksButton's pattern.
    // Gated on ANTS_DEBUG=claude (or runtime toggle).
    // Lets the user capture why the chip hides under realistic
    // conditions — added 2026-05-08 because the 11-task TaskCreate
    // run that day left the chip hidden with no signal to debug.
    if (DebugLog::enabled(DebugLog::Claude)) {
        const QString cwdShown = cwd.isEmpty()
            ? QStringLiteral("(empty)") : cwd;
        const QString pathShort = path.isEmpty()
            ? QStringLiteral("(empty)")
            : path.section('/', -1);
        const char *branch = (total > 0 && done < total)
            ? "SHOW" : "HIDE/empty-or-done";
        // ANTS-1458 — mtime + delta + parse-duration columns.
        const int totalDelta = total - beforeTotal;
        const qint64 mtimeDeltaMs = (preMtimeMs < 0 || preRescanMs <= 0)
            ? -1 : (preMtimeMs - preRescanMs);
        // ANTS-1854 — suppress consecutive no-op poll lines. The
        // signature keys on the transition set (focus, path, all task
        // counts, visibility branch) and deliberately excludes
        // poll-dur-us (pure per-tick timing) and the prev-changed flag,
        // so a quiet 2 s tick that re-derives identical state emits
        // nothing.
        //
        // ANTS-1859 — the transcript mtime is excluded from the key.
        // Claude streams its output into the JSONL continuously, so the
        // mtime advanced on essentially every poll even when the task
        // list was unchanged, re-logging a near-identical line every
        // ~2 s for the whole session. mtime stays in the logged *line*
        // below (the ANTS-1458 latency column) so a genuine state change
        // still carries its mtime context — it is just no longer part of
        // the dedup key.
        const QString sig = QStringLiteral("%1|%2|%3|%4|%5|%6")
            .arg(focusedTabPresent ? 1 : 0)
            .arg(pathShort)
            .arg(total)
            .arg(inProgress)
            .arg(pending)
            .arg(QStringLiteral("%1|%2").arg(done).arg(QLatin1String(branch)));
        if (sig != m_lastTasksLogSig) {
            m_lastTasksLogSig = sig;
            ANTS_LOG(DebugLog::Claude,
                     "tasks/refresh: focused-tab=%s cwd=%s path=%s "
                     "prev-changed=%s mtime=%lld rescan-mtime=%lld "
                     "mtime-delta-ms=%lld poll-dur-us=%lld "
                     "delta=%+d total=%d "
                     "in-progress=%d pending=%d done=%d → %s",
                     focusedTabPresent ? "yes" : "no",
                     cwdShown.toUtf8().constData(),
                     pathShort.toUtf8().constData(),
                     (path == prevPath) ? "no" : "yes",
                     static_cast<long long>(preMtimeMs),
                     static_cast<long long>(preRescanMs),
                     static_cast<long long>(mtimeDeltaMs),
                     static_cast<long long>(pollDurUs),
                     totalDelta,
                     total, inProgress, pending, done, branch);
        }
    }

    // ANTS-1219-INV-3: the chip shows only while 0 <= done < total. It is
    // pure progress, so an empty or all-done list hides it. History: ANTS-1216,
    // ANTS-1246.
    if (total <= 0 || done >= total) {
        m_tasksBtn->hide();
        return;
    }
    // Text is `☰ <done>/<total>`. History: ANTS-1218, ANTS-1246.
    m_tasksBtn->setText(QStringLiteral("☰ %1/%2").arg(done).arg(total));
    m_tasksBtn->setToolTip(
        tr("Claude Code task list — %1 task%2 (%3 done, %4 running, "
           "%5 outstanding). Click to view.")
            .arg(total)
            .arg(total == 1 ? QString() : QStringLiteral("s"))
            .arg(done)
            .arg(inProgress)
            .arg(pending));
    m_tasksBtn->show();
}

void ClaudeStatusBarController::setCurrentTerminalProvider(
        std::function<TerminalWidget *()> p) {
    m_currentTerminalProvider = std::move(p);
}

void ClaudeStatusBarController::setFocusedTerminalProvider(
        std::function<TerminalWidget *()> p) {
    m_focusedTerminalProvider = std::move(p);
}

void ClaudeStatusBarController::refreshTabStates() {
    if (m_coloredTabBar) m_coloredTabBar->update();
    if (!m_tabWidget || !m_tracker || !m_terminalAtTabProvider) return;
    const bool shown = !m_tabIndicatorEnabledProvider || m_tabIndicatorEnabledProvider();
    for (int i = 0; i < m_tabWidget->count(); ++i) {
        QString tip;
        if (auto *term = shown ? m_terminalAtTabProvider(i) : nullptr) {
            const StateFace face = stateFace(claudestate::fromShell(m_tracker->shellState(term->shellPid())));
            tip = face.tip.isEmpty() ? face.text : face.tip;
            if (const auto status = term->programStatus(); status && tip.isEmpty())
                tip = Qt::convertFromPlainText(status->text());
        }
        m_tabWidget->setTabToolTip(i, tip);
    }
}

void ClaudeStatusBarController::setTerminalAtTabProvider(
        std::function<TerminalWidget *(int)> p) {
    m_terminalAtTabProvider = std::move(p);
}

void ClaudeStatusBarController::setTabIndicatorEnabledProvider(
        std::function<bool()> p) {
    m_tabIndicatorEnabledProvider = std::move(p);
}

QPushButton *ClaudeStatusBarController::reviewButton() const {
    return m_reviewBtn;
}

QPushButton *ClaudeStatusBarController::bgTasksButton() const {
    return m_bgTasksBtn;
}

ClaudeBgTaskTracker *ClaudeStatusBarController::bgTasksTracker() const {
    // Return the focused shell's tracker (the one whose count is displayed).
    auto *focused = m_focusedTerminalProvider ? m_focusedTerminalProvider() : nullptr;
    if (!focused) return nullptr;
    return m_bgTrackers.value(focused->shellPid(), nullptr);
}

void ClaudeStatusBarController::trackBgShell(pid_t pid) {
    if (pid <= 0 || m_bgTrackers.contains(pid)) return;
    auto *tracker = new ClaudeBgTaskTracker(this);
    connect(tracker, &ClaudeBgTaskTracker::tasksChanged,
            this, &ClaudeStatusBarController::refreshBgTasksButton);
    m_bgTrackers.insert(pid, tracker);
}

void ClaudeStatusBarController::untrackBgShell(pid_t pid) {
    ClaudeBgTaskTracker *tracker = m_bgTrackers.take(pid);
    delete tracker;  // QObject: disconnects signals and frees; nullptr-safe
}

QPushButton *ClaudeStatusBarController::tasksButton() const {
    return m_tasksBtn;
}

ClaudeTaskListTracker *ClaudeStatusBarController::tasksTracker() const {
    return m_tasks;
}

void ClaudeStatusBarController::followFocusedPane() {
    const TerminalWidget *t = m_focusedTerminalProvider ? m_focusedTerminalProvider() : nullptr;
    if (t && t->shellPid() != m_appliedShell) apply();
}

void ClaudeStatusBarController::apply() {
    if (!m_statusLabel) return;

    // ANTS-1873 — read the focused tab's state via the shared resolver,
    // same source the tab dot consumes. The two surfaces cannot diverge
    // because they walk the same precedence ladder over the same data.
    const TerminalWidget *focused =
        m_focusedTerminalProvider ? m_focusedTerminalProvider() : nullptr;
    m_appliedShell = focused ? focused->shellPid() : 0;
    const claudestate::Resolved r = claudestate::forFocused(m_tracker, focused);
    const claudestate::Display d = claudestate::display(r);
    const bool claudeHere = d != claudestate::Display::Hidden;
    if (claudeHere != m_claudeHere) holdSlots(claudeHere);

    if (d == claudestate::Display::Hidden) {
        m_statusLabel->hide();
        if (m_contextBar) m_contextBar->hide();
        if (m_cacheChip) m_cacheChip->hide();
        if (m_replyChip) m_replyChip->hide();
        if (m_compactBtn) m_compactBtn->hide();
        if (m_keysChip) m_keysChip->hide();
        return;
    }

    const StateFace face = stateFace(r);
    const QString &text = face.text;
    QString tip = face.tip;
    const ClaudeTabIndicator::Glyph glyph = face.glyph;

    // ANTS-1847 — same contrast adaptation as the tab dot, against the
    // status bar's own background (theme.bgSecondary — the surface the
    // label paints on, identical to the tab bar's), so the text and the
    // active tab's dot resolve to the same colour on every theme.
    const QColor bg = Themes::byName(m_currentThemeName).bgSecondary;
    const QColor color = ClaudeTabIndicator::contrastColor(glyph, bg);
    // ANTS-5753 — the slot is pinned to the known vocabulary (pinSlots), so
    // a raw tool name wider than it is elided, full name in the tooltip.
    // The text room is the pinned width less the padding on both sides and
    // pin()'s one-character slack.
    QString shown = text;
    if (m_statusLabel->maximumWidth() < QWIDGETSIZE_MAX) {
        const QFontMetrics fm = m_statusLabel->fontMetrics();
        const int room = m_statusLabel->maximumWidth() - 2 * kStatusLabelPadPx
                       - fm.averageCharWidth();
        shown = fm.elidedText(text, Qt::ElideRight, room);
    }
    if (tip.isEmpty() && shown != text) tip = text;
    m_statusLabel->setToolTip(tip);
    m_statusLabel->setText(shown);
    statusbarslot::setStyleSheet(m_statusLabel, statusLabelStyle(color.name()));
    // Keep the accessible
    // description in sync with the visible state. Screen readers
    // announce accessibleName + accessibleDescription on focus, so
    // colour-only state encoding is no longer the sole signal.
    m_statusLabel->setAccessibleDescription(text);
    m_statusLabel->show();
    // ANTS-5630 — the Hidden branch above hid the meter too. It keeps its
    // last value and colour while hidden, so re-show it here rather than
    // waiting for the next contextUpdated, which needs a new reply.
    if (m_contextBar && m_integration && m_integration->contextTokens() > 0)
        m_contextBar->show();
}

ClaudeStatusBarController::~ClaudeStatusBarController() = default;

// ANTS-5620 — the mail chip's look. Larger and bolder than the tokens pill,
// with a border in the theme's yellow, because it asks the user to act.
QString ClaudeStatusBarController::mailChipStyle(const Theme &th)
{
    return QStringLiteral("QLabel { border: 1px solid %1; border-radius: 3px; "
                          "background: %2; color: %3; padding: 0px 6px; "
                          "font-size: 11px; font-weight: bold; }")
        .arg(th.ansi[3].name(), th.bgSecondary.name(), th.textPrimary.name());
}

// ANTS-5620 — unread session_message mail for the FOCUSED tab's project.
// Called from the 2 s status timer and both arms of MainWindow::onTabChanged.
// Spec: tests/features/status_bar_mail_chip/spec.md.
void ClaudeStatusBarController::refreshMailChip()
{
    if (!m_mailChip) return;

    QString cwd;
    if (m_focusedTerminalProvider) {
        if (TerminalWidget *t = m_focusedTerminalProvider()) {
            const QString shell = t->shellCwd();
            if (!shell.isEmpty()) cwd = QFileInfo(shell).canonicalFilePath();
        }
    }
    if (cwd.isEmpty()) {
        m_mailChip->hide();
        m_mailSig.clear();
        return;
    }

    // INV-5 — a send or an ack writes the store, which moves its WAL (or, after
    // a checkpoint, the main file). Nothing moved and the cwd is the same →
    // the chip already shows the right answer.
    const QString dbPath = RoadmapStore::defaultPath();
    const QFileInfo db(dbPath);
    const QFileInfo wal(dbPath + QStringLiteral("-wal"));
    const QString storeSig =
        QString::number(db.lastModified().toMSecsSinceEpoch()) + QLatin1Char('|')
        + QString::number(wal.lastModified().toMSecsSinceEpoch()) + QLatin1Char('|')
        + QString::number(wal.size());
    const QString sig = cwd + QLatin1Char('|') + storeSig;
    if (sig == m_mailSig) return;
    m_mailSig = sig;
    if (storeSig != m_mailStoreSig) {
        m_mailStoreSig = storeSig;
        m_mailProjectForCwd.clear();   // a project may have been registered
    }

    // Never creates a store: storeFor() opens only one that is already there.
    if (!m_mailStore) {
        RoadmapSource::ReadError why{};
        m_mailStore = RoadmapSource::storeFor(dbPath, &why);
        if (!m_mailStore) { m_mailChip->hide(); return; }
    }

    qint64 projectId = 0;
    const auto cached = m_mailProjectForCwd.constFind(cwd);
    if (cached != m_mailProjectForCwd.constEnd()) {
        projectId = *cached;
    } else {
        // ANTS-5667 — an outer folder declaring `repo_root` shows its clone's
        // mail. A key added later lands at the next store write, which clears
        // this cache.
        if (const auto id = m_mailStore->projectIdContaining(
                ProjectSettings::repoRootOf(cwd)))
            projectId = *id;
        m_mailProjectForCwd.insert(cwd, projectId);
    }

    int unread = 0;
    QStringList senders;
    if (projectId == 0
        || !m_mailStore->mailSummaryFor(projectId, &unread, &senders)
        || unread == 0) {
        m_mailChip->hide();
        return;
    }

    m_mailChip->setText(tr("\u2709 %1 unread").arg(unread));
    QString tip = tr("%n unread message(s) from other Claude Code sessions", "", unread);
    if (!senders.isEmpty())
        tip += QLatin1Char('\n') + tr("From: %1").arg(senders.join(QStringLiteral(", ")));
    tip += QLatin1Char('\n')
         + tr("The Claude session in this tab reads them with session_message.");
    m_mailChip->setToolTip(tip);
    m_mailChip->setAccessibleName(tr("%n unread message(s) from other sessions", "", unread));
    m_mailChip->setAccessibleDescription(tip);
    m_mailChip->setStyleSheet(mailChipStyle(Themes::byName(m_currentThemeName)));
    m_mailChip->show();
}

// ANTS-3579 — render the tokens-saved pill for the FOCUSED tab's project.
// Called from the tokensSavedUpdated nudge AND MainWindow::
// refreshStatusBarForActiveTab() (tab switch, INV-7). See docs/specs/ANTS-3579-scope-tokens-saved-status-bar.md.
namespace {

constexpr qint64 kMinuteMs = 60 * 1000;
// Kept free for messages beside a pill that shows only where there is room, in
// pixels.
constexpr int kMessageWidth = 160;
// Claude compacts once its work is done, and a big chat takes a few minutes. Idle
// for longer than this, it is not going to.
constexpr qint64 kCompactAskMs = 5 * kMinuteMs;

qint64 cacheEndsMs(const ClaudeRequest &last) {
    return last.startedMs + last.cacheLifetimeMs;
}

}  // namespace

void ClaudeStatusBarController::refreshCacheChip()
{
    TerminalWidget *focused = m_focusedTerminalProvider ? m_focusedTerminalProvider() : nullptr;
    const QString path = m_claudeHere ? sessionPathOf(focused) : QString();
    if (path != m_requests->transcriptPath()) m_requests->setTranscriptPath(path);
    m_requests->poll();

    bindContextMeter(QFileInfo(path).completeBaseName());
    refreshContextText();
    refreshReplyChip();
    const CompactOffer offer = focusedCompactOffer(path);
    offerCompact(offer, QDateTime::currentMSecsSinceEpoch());
    const pid_t claudePid = focused && m_tracker ? m_tracker->claudePid(focused->shellPid()) : 0;
    // Until Claude has written to its own chat, `path` is the folder's newest, which
    // can be another tab's.
    const QString session = QFileInfo(path).completeBaseName();
    const QString own = ClaudeIntegration::recordedSession(claudePid, ConfigPaths::claudeSessionsDir()).id;
    const bool isOwn = own.isEmpty() ? claudePid > 0 && m_tracker->transcriptPath(focused->shellPid()) == path
                                     : own == session;
    warnOfMissingAddon(claudePid, session, isOwn && addonMissing(path, claudePid),
                       QDateTime::currentMSecsSinceEpoch());

    const QList<ClaudeRequest> &requests = m_requests->requests();
    const std::optional<ClaudeRequest> last = ClaudeRequestTracker::newestCached(requests);
    m_cacheTick->stop();
    const bool compactedIdle = !requests.isEmpty() && requests.constLast().compactedIdle;
    if (!last && !compactedIdle) {
        m_cacheChip->hide();
        m_cacheChip->setToolTip(QString());   // closes an open window
        statusinfo::setDetail(m_cacheChip, QString());
        return;
    }

    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    QString tip;
    if (compactedIdle) {   // ANTS-7228
        m_cacheChip->setText(tr("Compacted"));
        tip = claudecachereport::compactedIdleNote(requests.constLast(), nowMs);
    } else {
        if (const qint64 leftMs = cacheEndsMs(*last) - nowMs; leftMs > 0)
            m_cacheTick->start(static_cast<int>(leftMs % kMinuteMs) + 1);
        m_cacheChip->setText(cacheCountdownText(*last, nowMs));
        tip = cacheCountdownTooltip(*last, nowMs);
        // ANTS-7207 — the next message of a big cold chat is a costly one.
        if (const qint64 big = cachedConfig().claudeCompactOfferTokens();
            big > 0 && offer.tokens >= big && cacheEndsMs(*last) <= nowMs) {
            m_cacheChip->setText(tr("Cold · %1").arg(TokenUsageEngine::humanizeCount(offer.tokens)));
            tip += QLatin1String("\n\n") + claudecachereport::coldAdvice(offer.tokens);
        }
        if (const QString why = claudecachereport::missNote(requests); !why.isEmpty())
            tip += QLatin1String("\n\n") + why;
        if (const QString id = requests.constLast().id;
            m_idleCompactionAskedFor != id && ClaudeRequestTracker::idleCompactionMs(requests)) {
            m_idleCompactionAskedFor = id;
            m_idleCompactionOn = claudecachereport::idleCompactionEnabled(focused->shellCwd());
        }
        const QString idle = claudecachereport::idleCompactionNote(requests, nowMs);
        if (m_idleCompactionOn && !idle.isEmpty()) tip += QLatin1String("\n\n") + idle;
    }
    const Theme &th = Themes::byName(m_currentThemeName);
    statusinfo::setDetail(m_cacheChip, claudecachereport::turnTable(
        requests, nowMs, {.good = th.ansi[2], .middling = th.ansi[3], .poor = th.ansi[1]}));
    // Set only when it changed: an open info window refits itself on every set.
    if (tip != m_cacheChip->toolTip()) {
        m_cacheChip->setToolTip(tip);
        m_cacheChip->setAccessibleDescription(tip);
    }
    m_cacheChip->show();
}

void ClaudeStatusBarController::refreshPlanChip()
{
    const QString file = PlanUsage::path();
    const QFileInfo now(file);
    if (const qint64 stamp = now.exists() ? now.lastModified().toMSecsSinceEpoch() : 0; stamp != m_planUsage.readMs) {
        // No value: Claude Code may be part-way through writing it. Look again
        // on the next tick.
        if (const std::optional<PlanUsage> read = PlanUsage::read(file)) m_planUsage = *read;
    }
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    const QString tip = m_planUsage.tooltip(nowMs);
    if (tip != m_planChip->toolTip()) {
        m_planChip->setText(m_planUsage.face(nowMs));
        m_planChip->setToolTip(tip);
        m_planChip->setAccessibleDescription(tip);
    }
    m_planChip->setVisible(!tip.isEmpty() && spareWidth({m_planChip}) >= pillWidth(m_planChip));
}

QString ClaudeStatusBarController::runningChatText() const
{
    QStringList said;
    for (const QPushButton *b : {m_modelStateBtn, m_thinkingBtn})
        if (!b->isHidden()) said << b->text();
    return said.join(QStringLiteral(", "));
}

void ClaudeStatusBarController::refreshOverrideButton()
{
    const ClaudeOverride now = cachedConfig().claudeOverride();
    const bool on = now.isOn(QDateTime::currentSecsSinceEpoch());
    m_overrideEnd->stop();
    if (on && now.untilSecs > 0) {
        // No longer than a day: a timer holds no more than 24 of them.
        const qint64 leftMs = now.untilSecs * 1000 - QDateTime::currentMSecsSinceEpoch();
        m_overrideEnd->start(int(std::clamp<qint64>(leftMs, 0, 24LL * 60 * 60 * 1000)));
    }
    if (on) {
        const QString full = tr("All: %1 %2").arg(now.choice.text(), now.endText());
        const QString tip = tr("Every Claude chat you start, in any project, uses %1 %2. A chat that is already "
                               "running keeps its own. Click to change it or turn it off.")
                                .arg(now.choice.text(), now.endText());
        // It must stay readable in a narrow window, where the tooltip has the
        // rest; the plan pill gives way to it.
        const ClaudeChoice first{.model = now.choice.model, .effort = now.choice.model.isEmpty() ? now.choice.effort : QString()};
        const QString brief = tr("All: %1").arg(first.text());
        if (m_overrideBtn->text().isEmpty()) m_overrideBtn->setText(brief);   // Qt sizes an empty button as "XXXX"
        const QFontMetrics fm = m_overrideBtn->fontMetrics();
        const int around = m_overrideBtn->sizeHint().width() - fm.horizontalAdvance(m_overrideBtn->text());
        const bool fits = spareWidth({m_overrideBtn, m_planChip}) >= around + fm.horizontalAdvance(full);
        // Without a minimum an over-full bar cuts even the brief text off. The
        // full one gets none: it would keep the window from being made narrower.
        m_overrideBtn->setMinimumWidth(around + fm.horizontalAdvance(brief));
        m_overrideBtn->setText(fits ? full : brief);
        m_overrideBtn->setToolTip(tip);
        m_overrideBtn->setAccessibleDescription(full);
    }
    m_overrideBtn->setVisible(on);
}

// A pill adds to the window's least width. One that is not worth a window that
// cannot be made narrower shows only where the bar has room to spare.
int ClaudeStatusBarController::spareWidth(std::initializer_list<const QWidget *> without) const
{
    int others = m_statusBar->minimumSizeHint().width();
    // The bar counts the every-project pill at its brief text's width, which is
    // its minimum, whatever it shows.
    if (!m_overrideBtn->isHidden()) others += pillWidth(m_overrideBtn) - m_overrideBtn->minimumWidth();
    for (const QWidget *w : without)
        if (!w->isHidden()) others -= pillWidth(w);
    return m_statusBar->width() - others - kMessageWidth;
}

ClaudeStatusBarController::CompactOffer ClaudeStatusBarController::focusedCompactOffer(const QString &transcript) const
{
    if (transcript.isEmpty() || !m_tracker) return {};
    const TerminalWidget *focused = m_focusedTerminalProvider ? m_focusedTerminalProvider() : nullptr;
    // No request: the transcript is still being read, and the count with it.
    if (!focused || m_requests->requests().isEmpty()) return {};
    const ClaudeTabTracker::ShellState state = m_tracker->shellState(focused->shellPid());
    const qint64 big = cachedConfig().claudeCompactOfferTokens();
    const QString session = QFileInfo(transcript).completeBaseName();
    return {.session = session,
            .tokens = state.contextTokens,
            .compactions = ClaudeRequestTracker::compactions(m_requests->requests()),
            // Asked of /proc, so only where the answer matters.
            .hears = ((big > 0 && state.contextTokens >= big) || m_compactAsks.contains(session))
                && ClaudeAddon::hears(m_tracker->claudePid(focused->shellPid())),
            .busy = state.awaitingInput || state.state != ClaudeState::Idle};
}

void ClaudeStatusBarController::offerCompact(const CompactOffer &offer, qint64 nowMs)
{
    const bool cameBack = offer.session != m_compactOffer.session;   // unseen until now
    m_compactOffer = offer;
    if (const auto ask = m_compactAsks.find(offer.session); ask != m_compactAsks.end()) {
        if (offer.busy || cameBack) ask->busyMs = nowMs;
        if (offer.compactions > ask->compactions) {
            m_compactAsks.erase(ask);
        } else if (nowMs - ask->busyMs > kCompactAskMs) {
            m_compactAsks.erase(ask);
            emit statusMessageRequested(tr("Claude did not shrink this chat. Try again, or type /compact."), 10000);
        }
    }
    const bool asked = m_compactAsks.contains(offer.session);

    using claudecachereport::groupedCount;
    m_compactBtn->setEnabled(!asked);
    m_compactBtn->setText(asked ? tr("Compacting…") : tr("Compact"));
    const QString tip = asked
        ? tr("Claude shrinks this chat now, or as soon as it finishes what it is doing.")
        : tr("This chat holds %1 tokens, and every message sends them all again.\n"
             "Compact asks Claude to put a summary in its place, so each message after "
             "that costs less. Claude forgets what the summary leaves out.\n"
             "It costs least while the cache is warm.").arg(groupedCount(offer.tokens));
    m_compactBtn->setToolTip(tip);
    m_compactBtn->setAccessibleDescription(tip);

    const qint64 big = cachedConfig().claudeCompactOfferTokens();
    const bool useful = !offer.session.isEmpty() && offer.hears
        && (asked || (big > 0 && offer.tokens >= big));
    // The plan pill gives way to it. Measured first: the bar's own width lags a
    // change of what it shows.
    const int spare = spareWidth({m_compactBtn, m_planChip}) - pillWidth(m_compactBtn);
    m_compactBtn->setVisible(useful && spare >= 0);
    if (!m_compactBtn->isHidden() && spare < pillWidth(m_planChip)) m_planChip->hide();
}

bool ClaudeStatusBarController::addonMissing(const QString &transcript, pid_t claudePid) const
{
    // Under Flatpak the add-on is never installed.
    if (transcript.isEmpty() || claudePid <= 0 || m_requests->requests().isEmpty() || HostExec::inFlatpak()
        || !cachedConfig().claudeMaskSecrets())
        return false;
    return ClaudeAddon::isMissing(claudePid, ClaudeIntegration::processStartTimeMs(claudePid),
                                  m_requests->requests().constLast().startedMs);
}

void ClaudeStatusBarController::warnOfMissingAddon(pid_t claudePid, const QString &session, bool missing,
                                                   qint64 nowMs)
{
    // Longer than the add-on needs to load, or to listen again.
    constexpr qint64 kSureAfterMs = 10 * 1000;
    if (!missing) m_addonMissingSince.remove(claudePid);
    else if (!m_addonMissingSince.contains(claudePid)) m_addonMissingSince.insert(claudePid, nowMs);
    const bool sure = missing && nowMs - m_addonMissingSince.value(claudePid) >= kSureAfterMs;
    QString tip;   // empty closes an open info window
    if (sure) {
        tip = tr(
            "Claude can read the passwords and keys that turn up in this chat.\n"
            "Ants hides them with an add-on, and Claude Code runs here without it.\n\n"
            "To get it back, type /exit to Claude, then start this chat again in this tab:\n"
            "claude --resume %1\n"
            "If this comes back, run claude update. A shortcut named claude in your shell's\n"
            "start-up file can also cause it.\n\n"
            "If you do not want them hidden, turn off\n"
            "“Hide passwords and keys from Claude” in Settings → General.").arg(session);
    }
    if (tip != m_keysChip->toolTip()) {   // an open info window refits itself on every set
        m_keysChip->setToolTip(tip);
        m_keysChip->setAccessibleDescription(tip);
    }
    m_keysChip->setVisible(sure);
}

void ClaudeStatusBarController::askForCompact()
{
    // A split's other pane may have got the focus since the last tick. The
    // button then shows that chat, for a press of its own.
    if (TerminalWidget *focused = m_focusedTerminalProvider ? m_focusedTerminalProvider() : nullptr;
        focused && QFileInfo(sessionPathOf(focused)).completeBaseName() != m_compactOffer.session) {
        refreshCacheChip();
        return;
    }
    if (!ClaudeAddon::askToCompact(m_compactOffer.session)) {
        emit statusMessageRequested(tr("Could not ask Claude to shrink this chat."), 5000);
        return;
    }
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    m_compactAsks.insert(m_compactOffer.session, {m_compactOffer.compactions, nowMs});
    offerCompact(CompactOffer(m_compactOffer), nowMs);
}

bool ClaudeStatusBarController::transcriptCut() const
{
    return QFileInfo(m_requests->transcriptPath()).size() > ClaudeTranscript::kMaxWalkBytes;
}

void ClaudeStatusBarController::refreshReplyChip()
{
    const std::optional<ClaudeReply> reply = ClaudeReply::newest(m_requests->requests());
    const QString face = reply ? reply->face() : QString();
    const TerminalWidget *focused = m_focusedTerminalProvider ? m_focusedTerminalProvider() : nullptr;
    const QString tip = face.isEmpty() ? QString()
        : reply->tooltip(focused ? focused->shellCwd() : QString(),
                         QDateTime::currentMSecsSinceEpoch(), transcriptCut());
    // Set only when it changed: an open info window refits itself on every set.
    if (tip != m_replyChip->toolTip()) {
        m_replyChip->setText(face);
        m_replyChip->setToolTip(tip);
        m_replyChip->setAccessibleDescription(tip);
    }
    m_replyChip->setVisible(!face.isEmpty());
}

void ClaudeStatusBarController::refreshContextText()
{
    const int count = ClaudeRequestTracker::compactions(m_requests->requests());
    m_contextBar->setFormat(count > 0 ? QStringLiteral("Context %p% · ") + QString::number(count)
                                            + QStringLiteral("×")
                                      : QStringLiteral("Context %p%"));
    if (!m_integration || m_integration->contextTokens() <= 0) return;
    QString tip = contextMeterTooltip(m_integration->contextTokens(),
                                      m_integration->contextWindowTokens(),
                                      m_integration->contextPercent(),
                                      m_integration->contextEstimated(), m_contextWindow > 0);
    if (const QString note = claudecachereport::compactionsNote(count, transcriptCut()); !note.isEmpty())
        tip += QLatin1String("\n\n") + note;
    if (tip == m_contextBar->toolTip()) return;
    m_contextBar->setToolTip(tip);
    m_contextBar->setAccessibleDescription(tip);
}

void ClaudeStatusBarController::bindContextMeter(const QString &session)
{
    if (session != m_contextAskedOf) {   // the window's table is about another chat
        m_contextWait->stop();
        ++m_startupScan;
        m_contextBar->setProperty(statusinfo::kStartupProperty, QString());
        statusinfo::setDetail(m_contextBar, QString());
    }
    m_contextWindow = ClaudeAddon::contextWindow(session, 0);
    if (m_integration)
        m_integration->setContextWindowTokens(m_contextWindow > 0 ? m_contextWindow
                                                                  : cachedConfig().claudeContextWindowTokens());
}

void ClaudeStatusBarController::askWhatFillsContext()
{
    m_contextWait->stop();
    TerminalWidget *focused = m_focusedTerminalProvider ? m_focusedTerminalProvider() : nullptr;
    if (!focused || !m_tracker) return;
    const QString session = QFileInfo(sessionPathOf(focused)).completeBaseName();
    m_contextAskedOf = session;
    const auto scan = ++m_startupScan;
    m_contextBar->setProperty(statusinfo::kStartupProperty, QString());
    const QString cwd = focused->shellCwd();
    if (!cwd.isEmpty()) {
        onFutureFinished(runOnGlobalPool([cwd] {
            return SessionLoad::summary(SessionLoad::run(cwd));
        }), this, [this, scan](const QFuture<QString> &done) {
            if (scan == m_startupScan)
                m_contextBar->setProperty(statusinfo::kStartupProperty, done.result());
        });
    }
    if (HostExec::inFlatpak()) {   // no add-on is installed from there
        statusinfo::setDetail(m_contextBar, tr("To see what fills its memory, type /context to Claude."));
        return;
    }
    if (!ClaudeAddon::hears(m_tracker->claudePid(focused->shellPid()))) {
        statusinfo::setDetail(m_contextBar, tr("Start Claude again in this tab to see here what fills its memory. "
                                               "Until then, type /context to it."));
        return;
    }
    m_contextAsk = QString::number(QDateTime::currentMSecsSinceEpoch());
    if (!ClaudeAddon::askWhatFillsContext(session, m_contextAsk)) {
        statusinfo::setDetail(m_contextBar, tr("Could not ask Claude what fills its memory."));
        return;
    }
    statusinfo::setDetail(m_contextBar, tr("Asking Claude what fills its memory…"));
    m_contextAsked.start();
    m_contextWait->start();
}

void ClaudeStatusBarController::lookForContextAnswer()
{
    constexpr qint64 kPatienceMs = 15000;
    if (const auto report = ClaudeContextReport::read(ClaudeAddon::contextAnswerPath(m_contextAskedOf), m_contextAsk)) {
        m_contextWait->stop();
        statusinfo::setDetail(m_contextBar, report->table(QTime::currentTime()));
        refreshCacheChip();   // the answer came with the chat's size
    } else if (m_contextAsked.elapsed() > kPatienceMs) {
        m_contextWait->stop();
        statusinfo::setDetail(m_contextBar, tr("Claude did not answer. Close this window and click the meter again, "
                                               "or type /context to Claude."));
    }
}

void ClaudeStatusBarController::refreshTokensSavedChip()
{
    const Config &cfg = cachedConfig();
    // ANTS-5753 — a pill switched off in Settings gives its slot back.
    statusbarslot::setRetain(m_tokensSavedChip,
                             m_claudeHere && cfg.claudeTokensSavedChipEnabled());
    if (!cfg.claudeTokensSavedChipEnabled()) { m_tokensSavedChip->hide(); return; }

    // Focused project root — same static canonicalisation the attribution uses
    // (INV-11); reached via the provider, not a MainWindow method (M2).
    QString root;
    if (m_focusedTerminalProvider) {
        if (TerminalWidget *t = m_focusedTerminalProvider()) {
            const QString cwd = t->shellCwd();
            if (!cwd.isEmpty()) root = QFileInfo(cwd).canonicalFilePath();
        }
    }

    // ANTS-5311 — ants-mcpd serves most calls; its snapshots add to the live
    // session, each already in tokens (divided per snapshot, never after
    // summing, so a fold cannot move this figure).
    // ANTS-7346 — read again once markPeerUsageStale says they moved, or
    // once the last read is kPeerUsageMaxAgeMs old: the directory watcher
    // behind the mark can be missing, or stop after the directory is
    // recreated. This pill refreshes on every burst of the terminal's own
    // calls, so the cache spares those reads.
    if (m_peerUsageStale || !m_peerUsageAge.isValid()
        || m_peerUsageAge.hasExpired(kPeerUsageMaxAgeMs)) {
        m_peerUsage = TokenUsageEngine::readPeerSnapshots(
            TokenUsageEngine::peerSnapshotDir(), /*claimDead=*/false, nullptr, nullptr);
        m_peerUsageStale = false;
        m_peerUsageAge.start();
    }
    const TokenUsageEngine::PeerUsage &peers = m_peerUsage;

    // Live session (bytes→tokens, divided ONCE here) + persisted bucket.
    const qint64 sessionTokens = root.isEmpty()
        ? 0
        : m_integration->sessionSavedBytesForProject(root)
              / TokenUsageEngine::kCharsPerToken
          + peers.savedTokensByProject.value(root);
    const QJsonObject bucket = root.isEmpty()
        ? QJsonObject()
        : cfg.claudeTokensSavedByProject().value(root).toObject();
    const qint64 storedLife =
        static_cast<qint64>(bucket.value(QStringLiteral("lifetime")).toDouble(0));

    // Visibility: stored + session (H-1) — a project with history shows on switch.
    if (storedLife + sessionTokens <= 0) { m_tokensSavedChip->hide(); return; }

    // Face: session when > 0, else all-time (never "↓ 0 saved").
    const qint64 faceTokens = sessionTokens > 0 ? sessionTokens : storedLife;
    m_tokensSavedChip->setText(
        QStringLiteral("↓ %1 saved")
            .arg(TokenUsageEngine::humanizeCount(faceTokens)));

    // Per-project periods = stored + this project's live session.
    const QJsonObject monthly = bucket.value(QStringLiteral("monthly")).toObject();
    const QString curMonth = QDate::currentDate().toString(QStringLiteral("yyyy-MM"));
    const QString curYear  = QDate::currentDate().toString(QStringLiteral("yyyy"));
    const qint64 month =
        static_cast<qint64>(monthly.value(curMonth).toDouble(0)) + sessionTokens;
    const qint64 ytd  = TokenUsageEngine::sumYear(monthly, curYear) + sessionTokens;
    const qint64 life = storedLife + sessionTokens;

    QString allTime = tr("All-time: %1 saved (this project")
                          .arg(TokenUsageEngine::humanizeCount(life));
    const QString since = bucket.value(QStringLiteral("since")).toString();
    if (!since.isEmpty()) {
        const QDate d = QDate::fromString(since, Qt::ISODate);
        if (d.isValid())
            allTime += tr(", since %1").arg(d.toString(QStringLiteral("d MMM yyyy")));
    }
    allTime += QStringLiteral(")");

    // "All projects" line = the untouched global aggregate + global live session
    // (M-c) — NOT a sum of the per-project buckets (INV-4).
    const qint64 globalSession =
        m_integration->tokenUsageReport(false).totalSaved + peers.savedTokens;
    const qint64 globalLife = cfg.claudeTokensSavedLifetime() + globalSession;

    QString tip = tr("This session: %1\n"
                     "This month: %2\n"
                     "This year: %3\n"
                     "%4")
                      .arg(TokenUsageEngine::humanizeCount(sessionTokens),
                           TokenUsageEngine::humanizeCount(month),
                           TokenUsageEngine::humanizeCount(ytd),
                           allTime);
    tip += QLatin1Char('\n') + QString(5, QChar(0x2500))  // ───── separator
         + QLatin1Char('\n')
         + tr("All projects: %1")
               .arg(TokenUsageEngine::humanizeCount(globalLife));

    m_tokensSavedChip->setToolTip(tip);
    m_tokensSavedChip->setAccessibleName(tr("MCP tokens saved — current project"));
    m_tokensSavedChip->setAccessibleDescription(tip);
    const Theme &th = Themes::byName(m_currentThemeName);
    statusbarslot::setStyleSheet(m_tokensSavedChip, sessionPillStyle(th));
    m_tokensSavedChip->show();
}

// ANTS-1226 — Passive model-tier recommender chip.
// Reads the last 20 assistant turns from the active session's
// transcript, scores complexity, and shows a chip when the
// recommendation differs from the current model in use.
void ClaudeStatusBarController::refreshModelChip()
{
    if (!m_modelBtn) return;

    const Config &cfg = cachedConfig();  // ANTS-2116 — mtime-guarded reuse
    // ANTS-5753 — the slot is kept only while the chip can appear.
    statusbarslot::setRetain(
        m_modelBtn, m_claudeHere && cfg.claudeModelSuggestionChipEnabled());
    // ANTS-5754 — the user's own off switch for the chip. Clearing the
    // cached path makes the next tick re-score once it is switched back on,
    // rather than waiting for the transcript to change.
    if (!cfg.claudeModelSuggestionChipEnabled()) {
        m_modelBtn->hide();
        m_modelChipPath.clear();
        return;
    }

    const QString transcriptPath = sessionPathOf(
        m_focusedTerminalProvider ? m_focusedTerminalProvider() : nullptr);

    if (transcriptPath.isEmpty()) {
        m_modelBtn->hide();
        m_modelChipPath.clear();
        return;
    }

    // ANTS-1787 — mtime short-circuit. score() tail-reads ≤512 KB and
    // scores the last 20 turns on every 2 s tick; the sibling task /
    // bg-task trackers already gate on mtime via poll(). Skip the work
    // when the transcript hasn't changed since the last score — the chip
    // already reflects that parse.
    const qint64 mtimeMs =
        QFileInfo(transcriptPath).lastModified().toMSecsSinceEpoch();
    if (transcriptPath == m_modelChipPath && mtimeMs == m_modelChipMtimeMs) {
        return;
    }
    m_modelChipPath    = transcriptPath;
    m_modelChipMtimeMs = mtimeMs;

    const ModelRecommender::Result rec =
        ModelRecommender::score(transcriptPath, homeTierFromConfig());

    // INV-4: hide chip when recommendation matches current model tier.
    // ANTS-6750 — and when the model is outside the three tiers, where its
    // tier would be a guess and the suggestion a move off the user's choice.
    const ModelRecommender::Tier currentTier =
        ModelRecommender::tierFromModelId(rec.currentModel);
    if (rec.tier == currentTier
        || (!rec.currentModel.isEmpty()
            && !ModelRecommender::isTierFamily(rec.currentModel))) {
        m_modelBtn->hide();
        return;
    }

    const QString tierLabel = [&]() -> QString {
        switch (rec.tier) {
        case ModelRecommender::Tier::Haiku: return tr("→ Haiku");
        case ModelRecommender::Tier::Opus:  return tr("→ Opus");
        default:                            return tr("→ Sonnet");
        }
    }();
    // Stable, locale-independent /model argument for the click handler.
    const QString tierArg = ModelRecommender::tierName(rec.tier);

    m_modelBtn->setText(tierLabel);
    m_modelBtn->setProperty("modelTier", tierArg);
    m_modelBtn->setProperty(kRecommendTipProp,
        tr("Suggested model: %1\nReason: %2\n"
           "Click to send /model %3 to the focused terminal.\n"
           "The new model re-reads the whole conversation, so a switch costs "
           "tokens; best done right after /clear.")
            .arg(ModelRecommender::tierName(rec.tier))
            .arg(rec.reason.isEmpty()
                 ? tr("default heuristic") : rec.reason)
            .arg(ModelRecommender::tierName(rec.tier)));
    showRecommendTip(m_modelBtn);
    m_modelBtn->show();
}

// ANTS-1226 — the recommender chip's click: send the recommended tier, or
// queue it while Claude is busy.
void ClaudeStatusBarController::onModelChipClicked()
{
    if (!m_modelBtn) return;
    // Read the tier from a stored property, NOT by reverse-parsing the
    // visible (translatable / RTL-reorderable) label — that round-trip
    // could write a garbage /model argument to the user's shell.
    // indie-review-2026-05-21.
    const QString tier = m_modelBtn->property("modelTier").toString();
    if (tier.isEmpty()) return;
    auto *focused = m_focusedTerminalProvider
        ? m_focusedTerminalProvider() : nullptr;
    if (!focused) return;
    // ANTS-1915 — while the shell is busy, defer the switch instead:
    // record the tier + owning shell PID and fire it when the shell next
    // goes Idle (maybeFireDeferredChipSwitch on shellStateChanged). This
    // gives the user a "switch without interrupting" path through Ants's
    // own UI — the typed-`/model`-in-composer case stays blocked on
    // Claude Code exposing composer state (tracked on the roadmap).
    const ClaudeTabTracker::ShellState focusedState = shellStateOf(m_tracker, focused);
    if (busyForModelSwitch(focusedState)) {
        m_deferredChipTier     = tier;
        m_deferredChipShellPid = focused->shellPid();
        m_deferredChipClaudeStartMs = focusedState.claudeStartMs;
        m_modelBtn->setToolTip(
            tr("Switch to %1 queued — applies when Claude finishes this turn")
                .arg(tier));
        focused->setFocus();
        return;
    }
    sendModelSwitch(focused, tier);
    // ANTS-1840 — the user just acted on the recommendation, so hide the
    // chip immediately rather than letting it linger until the next
    // assistant turn re-scores the transcript. We deliberately leave the
    // mtime cache (m_modelChipPath / m_modelChipMtimeMs) untouched: the
    // short-circuit in refreshModelChip then keeps the chip hidden until
    // the transcript actually changes, at which point the new turn's
    // message.model is re-scored and the chip re-shows only if still
    // warranted (INV-4).
    m_modelBtn->hide();
    // ANTS-1849 — clicking the button stole keyboard focus from the
    // terminal; return it so the user can keep typing without a manual
    // click back into the terminal.
    focused->setFocus();
}

// ANTS-1888 — Readout: current model tier + last-used thinking
// level for the focused tab. Always shows when a Claude session is active
// in the focused tab. Hides only the thinking half when the level is
// undetectable — never renders the word "Unknown".
void ClaudeStatusBarController::refreshModelStateChip()
{
    if (!m_modelStateBtn) return;

    const QString transcriptPath = sessionPathOf(
        m_focusedTerminalProvider ? m_focusedTerminalProvider() : nullptr);

    if (transcriptPath.isEmpty()) {
        m_modelStateBtn->hide();
        m_thinkingBtn->hide();
        m_modelStatePath.clear();
        return;
    }

    // mtime short-circuit — score() and effortFromLatestAssistantTurn
    // both tail-read up to 512 KB on every tick; skip when nothing has
    // changed since the last paint.
    const qint64 mtimeMs =
        QFileInfo(transcriptPath).lastModified().toMSecsSinceEpoch();
    if (transcriptPath == m_modelStatePath && mtimeMs == m_modelStateMtimeMs)
        return;
    m_modelStatePath    = transcriptPath;
    m_modelStateMtimeMs = mtimeMs;

    // Reuse the scorer's transcript parse to get the current model id —
    // it's the same ≤512 KB tail-read refreshModelChip already pays for.
    const ModelRecommender::Result rec =
        ModelRecommender::score(transcriptPath, homeTierFromConfig());
    if (rec.currentModel.isEmpty()) {
        // No assistant turn yet — the session is brand new. Hide rather
        // than guess at "Sonnet" (score()'s default fallback).
        m_modelStateBtn->hide();
        m_thinkingBtn->hide();
        return;
    }
    // ANTS-6748 — the model's own name and version. An id that names no
    // family hides the chip, as an absent one does.
    const QString currentTitle =
        ModelRecommender::modelDisplayName(rec.currentModel);
    if (currentTitle.isEmpty()) {
        m_modelStateBtn->hide();
        m_thinkingBtn->hide();
        return;
    }

    // ANTS-6749 — the thinking level is what Claude Code recorded for the
    // latest turn, in its own pill; hidden when the transcript records none.
    const QString effort =
        ModelRecommender::effortFromLatestAssistantTurn(transcriptPath);
    m_thinkingBtn->setVisible(!effort.isEmpty());
    if (!effort.isEmpty()) {
        m_thinkingBtn->setText(tr("Thinking: %1").arg(effort));
        m_thinkingBtn->setToolTip(
            tr("Claude Code's thinking level for the focused tab's latest "
               "turn: %1.\nRead from the session transcript. Click to choose what "
               "new chats use.").arg(effort));
    }

    m_modelStateBtn->setText(currentTitle);
    m_modelStateBtn->setToolTip(
        tr("Focused tab is using %1 (from the transcript's most recent "
           "assistant turn).\nClick to choose what new chats use.").arg(currentTitle));
    m_modelStateBtn->show();
}

namespace statusbarslot {

// Measured through sizeHint(), not font metrics alone, so stylesheet
// padding, borders and button margins are counted. The slack of one
// average character covers a style that changes the font by state (the
// Review button's italic :disabled look).
void pin(QWidget *w, const QStringList &candidates, bool retainWhenHidden) {
    if (!w) return;
    auto *label  = qobject_cast<QLabel *>(w);
    auto *button = qobject_cast<QAbstractButton *>(w);
    if (!label && !button) return;
    const auto textOf = [&]() { return label ? label->text() : button->text(); };
    const auto setTextOf = [&](const QString &t) {
        if (label) label->setText(t); else button->setText(t);
    };

    w->ensurePolished();
    w->setMinimumWidth(0);
    w->setMaximumWidth(QWIDGETSIZE_MAX);
    const QString own = textOf();
    int widest = 0;
    for (const QString &c : candidates) {
        setTextOf(c);
        widest = std::max(widest, w->sizeHint().width());
    }
    setTextOf(own);
    if (widest > 0)
        w->setFixedWidth(widest + w->fontMetrics().averageCharWidth());
    setRetain(w, retainWhenHidden);
}

void setRetain(QWidget *w, bool retain) {
    if (!w) return;
    QSizePolicy sp = w->sizePolicy();
    if (sp.retainSizeWhenHidden() == retain) return;
    sp.setRetainSizeWhenHidden(retain);
    w->setSizePolicy(sp);
}

void setStyleSheet(QWidget *w, const QString &qss) {
    if (w && w->styleSheet() != qss) w->setStyleSheet(qss);
}

}  // namespace statusbarslot

QString cacheCountdownText(const ClaudeRequest &last, qint64 nowMs) {
    const qint64 leftMs = cacheEndsMs(last) - nowMs;
    if (leftMs <= 0) return QObject::tr("Cache cold");
    const qint64 minutes = leftMs / kMinuteMs;
    return minutes == 0 ? QObject::tr("Cache <1 min")
                        : QObject::tr("Cache %1 min").arg(minutes);
}

QString cacheCountdownTooltip(const ClaudeRequest &last, qint64 nowMs) {
    using claudecachereport::groupedCount;
    const QString state = cacheEndsMs(last) > nowMs
        ? QObject::tr("Claude's memory of this chat stays warm until %1.\n"
                      "A message sent before then costs less: Claude reads the "
                      "chat back from its cache.")
        : QObject::tr("Claude's memory of this chat went cold at %1.\n"
                      "The next message rereads the whole chat at full price.");
    return state.arg(claudecachereport::clockText(cacheEndsMs(last), nowMs))
        + QObject::tr("\n\nThe last request that used the cache got %1% of its input from it.\n"
                      "Read from the cache: %2 tokens\n"
                      "Written to the cache: %3 tokens\n"
                      "Not cached: %4 tokens")
              .arg(last.hitPercent())
              .arg(groupedCount(last.cacheReadTokens), groupedCount(last.cacheWrittenTokens),
                   groupedCount(last.newTokens));
}

QString contextMeterTooltip(qint64 tokens, qint64 window, int percent,
                            bool estimated, bool windowKnown) {
    using claudecachereport::groupedCount;
    QString tip = QObject::tr(
        "Claude Code's context is %1% full.\n"
        "%2 of %3 tokens used.")
        .arg(percent)
        .arg(groupedCount(tokens), groupedCount(window));
    if (!windowKnown)
        tip += QObject::tr("\nChange the size in Settings → General if your model differs.");
    if (estimated)
        tip += QObject::tr("\nEstimated: includes tool output since Claude's "
                           "last reply. The next reply gives the exact count.");
    if (percent >= kContextNearlyFullPercent)
        tip +=QObject::tr("\nNearly full: run /compact or start a new session.");
    return tip;
}
