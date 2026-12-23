# ANTS-1146 — Extract ClaudeStatusBarController from mainwindow.cpp

**Status:** shipped 0.7.74 (2026-05-02), with ANTS-1147. See the INV-1 amendment below.
**Kind:** refactor (no behavioural change).

- **Source:** indie-review-2026-05-01 (L6 LoC2) + brainstorm 2026-05-02
- **Lanes:** mainwindow, claudestatuswidgets (new)

## Problem

`mainwindow.cpp` is 6249 lines. Three contiguous Claude-status
sections account for ~680 of those:

- `MainWindow::applyClaudeStatusLabel` (removed in ANTS-1146; now `ClaudeStatusBarController::apply` in `claudestatuswidgets.cpp`) — 3561-3669 (~108 LoC)
- `MainWindow::updateClaudeThemeColors` — 3669-3731 (~62 LoC)
- `MainWindow::setupClaudeIntegration` — 3731-4239 (~510 LoC)

`setupClaudeIntegration` is the second-largest function in the
file (after `showDiffViewer` was carved out by ANTS-1145). It
owns four widgets, a permission-button-group factory (~120 LoC),
a tab-indicator provider, six `ClaudeIntegration` signal connect
blocks, the `ClaudeBgTaskTracker` + button, and three orphans
that are *not* Claude-state at all (the Roadmap button, the
update-available menu action, and the 5-second startup
update-check `singleShot`) — they landed in this function for
historical convenience.

Splitting the Claude-specific portion into its own translation
unit (a) shrinks `mainwindow.cpp` by ≥ 480 LoC toward the
sub-2000-LoC target, (b) gives the Claude status-bar widgets a
clear test surface (one `.cpp` to grep, not three sections of a
6249-line file), (c) sets up the theming carve-out (ANTS-1147)
to land cleanly on a smaller `mainwindow.cpp`, and (d) is the
natural sibling to ANTS-1145's `DiffViewerDialog` carve-out
under the same indie-review L6 banner.

The three orphans (Roadmap button, update-available action, 5 s
update-check timer) stay in MainWindow — they are not Claude
chrome and would mis-name a "Claude" controller. Their host
function gets renamed `setupClaudeIntegration` → `setupStatusBarChrome`.

## Fix

New translation unit `src/claudestatuswidgets.{cpp,h}` exposing
one class at the top level (no namespace — matches the codebase
convention used by `ClaudeIntegration`, `ClaudeTabTracker`,
`ClaudeAllowlistDialog`, `DiffViewerDialog`, etc.; sidesteps the
PMF-qualifier story in `mainwindow.cpp` connect calls):

```cpp
class ClaudeStatusBarController : public QObject {
    Q_OBJECT
public:
    explicit ClaudeStatusBarController(QStatusBar *statusBar,
                                       QObject *parent);

    // ── Wiring (called once from MainWindow ctor) ──
    void attach(ClaudeIntegration *integration,
                ClaudeTabTracker  *tracker,
                ColoredTabBar     *coloredTabBar,
                QTabWidget        *tabWidget);

    // ── State pokes (MANUAL — from MainWindow's terminal-event
    //    handlers; auto state from ClaudeIntegration::stateChanged /
    //    planModeChanged / auditingChanged is consumed by the
    //    controller's own connect blocks set up in attach()). ──
    void setPromptActive(bool active);
    void setPlanMode(bool active);
    void setAuditing(bool active);

    // ── Error-label surface (used by MainWindow's commandFailed
    //    handler to surface "Exit N" with output tooltip). ──
    void setError(const QString &text,
                  const QString &tooltip,
                  int autoHideMs);
    void clearError();

    // ── Tab-switch reset, called from onTabChanged. Bundles the
    //    five-line clear-and-hide block at mainwindow.cpp:4604-4612
    //    that today directly mutates m_claudeLastState,
    //    m_claudeLastDetail, m_claudePlanMode, m_claudeAuditing,
    //    hides m_claudeReviewBtn / m_claudeContextBar /
    //    m_claudeBgTasksBtn, and resets the bg-tasks transcript
    //    path. Single entry point keeps the reset atomic. ──
    void resetForTabSwitch();

    // ── Theme application (called from MainWindow's central
    //    restyle helper — this REPLACES updateClaudeThemeColors). ──
    void applyTheme(const QString &themeName);

    // ── External refresh entry-points called from MainWindow's
    //    tab/timer plumbing (status timer pulse, onTabChanged,
    //    showBgTasksDialog dismissal). Body reads focusedTerminal()
    //    + m_claudeIntegration (both already supplied) + internal
    //    tracker state. ──
    void refreshBgTasksButton();

    // ── Provider injection (Qt-idiomatic; matches the existing
    //    ClaudeIntegration::set*Provider pattern). ──
    void setCurrentTerminalProvider(std::function<TerminalWidget *()>);
    void setFocusedTerminalProvider(std::function<TerminalWidget *()>);
    void setTerminalAtTabProvider(std::function<TerminalWidget *(int)>);
    // The tab-indicator provider lambda reads the user-toggle
    // m_config.claudeTabStatusIndicator() which lives on Config —
    // injected as a callback so the controller doesn't drag in
    // the Config header.
    void setTabIndicatorEnabledProvider(std::function<bool()>);

    // ── Accessors (inline non-virtual; legacy MainWindow paths
    //    such as refreshReviewButton + showDiffViewer use these
    //    rather than re-acquiring direct member references). ──
    QPushButton *reviewButton() const;
    QPushButton *bgTasksButton() const;
    ClaudeBgTaskTracker *bgTasksTracker() const;

signals:
    void reviewClicked();
    void bgTasksClicked();
    void allowlistRequested(const QString &rule);
    void reviewButtonShouldRefresh();
    void statusMessageRequested(const QString &text, int timeoutMs);
    void statusMessageCleared();
};
```

The controller member on MainWindow is named
`m_claudeStatusBarController` (not `m_claudeStatusBar` — the
latter would collide cognitively with `statusBar()` which
returns the `QStatusBar*`).

### State that moves into the controller

Private members migrating from `MainWindow` → `ClaudeStatusBarController`:

| Controller member | Type | Why moves |
|---|---|---|
| `m_statusLabel` | `QLabel*` | Claude-specific status chrome |
| `m_contextBar` | `QProgressBar*` | Claude-specific |
| `m_reviewBtn` | `QPushButton*` | Claude-specific |
| `m_errorLabel` | `QLabel*` | Claude-specific |
| `m_bgTrackers` | `QHash<pid_t, ClaudeBgTaskTracker*>` (one per shell PID, ANTS-1053) | Claude-specific |
| `m_bgTasksBtn` | `QPushButton*` | Claude-specific |
| `m_claudeLastState` (removed in ANTS-1873) | `ClaudeState` | Render state |
| `m_claudeLastDetail` (removed in ANTS-1873) | `QString` | Render state |
| `m_claudePromptActive` (removed in ANTS-1873) | `bool` | Render state |
| `m_claudePlanMode` (removed in ANTS-1873) | `bool` | Render state |
| `m_claudeAuditing` (removed in ANTS-1873) | `bool` | Render state |

### State that **stays** on MainWindow (services, not chrome)

| MainWindow member | Why stays |
|---|---|
| `m_claudeIntegration` | Service object; many sites outside the status bar reference it (newTab plumbing, MCP server, allowlist, transcript dialog). Owned by MainWindow; controller observes it via the `attach()` argument. |
| `m_claudeTabTracker` | Service object; tab-bar glyph + per-tab tracking lives across MainWindow methods (`closeTab`, `onTabChanged`, `newTab`). Same pattern: MainWindow owns; controller observes. |
| `m_claudeTranscript` | Lives on the View Transcript menu action only — not status-bar chrome. |

### Three orphans that **stay** on MainWindow (not Claude state)

| MainWindow member | Why stays |
|---|---|
| `m_roadmapBtn` | Generic chrome (cwd-has-ROADMAP.md gate, not Claude-related) |
| `m_updateAvailableAction` | Menu-bar update notifier (orthogonal to Claude) |
| 5 s `QTimer::singleShot(checkForUpdates)` | Startup update probe (orthogonal) |

The host function `setupClaudeIntegration` is renamed
`setupStatusBarChrome` to reflect what's left after the
Claude-specific bulk leaves. The three orphans + one
`m_claudeStatusBarController = new ClaudeStatusBarController(...)` +
provider-injection + signal-out connect block is what remains.

### Surface-design choice (justified)

Three honest options were enumerated in the brainstorm:

- **(A)** Big controller class with widgets + state + wiring
  + provider callbacks + signals out. ≈500 LoC moves; matches
  the roadmap entry's intent; mirrors how Qt-style controllers
  are typically organised in this codebase.
- **(B)** Free function returning a struct of widgets + pure
  apply / theme functions; state stays on MainWindow. ≈150
  LoC moves; simpler but doesn't hit the carve-out target and
  leaves the wiring half on MainWindow.
- **(C)** Hybrid: controller owns widgets + theme; state booleans
  + signal wiring stay on MainWindow. ≈300 LoC; compromise.

**Decision: (A).** Reasoning:

- The state booleans (`promptActive`, `planMode`, `auditing`,
  `lastState`, `lastDetail`) are mutated by exactly two
  consumers — the status-bar render path and a handful of
  terminal-event handlers in MainWindow. (B)/(C) leave them
  on MainWindow; the only call site in MainWindow that sets
  them then immediately calls `apply()` (now `controller->...`).
  Moving them onto the controller eliminates the cross-class
  state coupling without adding new state-ownership ambiguity.
- The permission-button-group factory (~120 LoC at lines
  4010-4172) is the largest connected sub-section of
  `setupClaudeIntegration`. It belongs with the rest of the
  Claude status-bar chrome — leaving it on MainWindow under
  (B)/(C) would split a tightly cohesive block across two
  TUs for no semantic gain.
- (B) reads better than (A) for one-shot dialogs (the 1145
  case); (A) reads better than (B) for long-lived controllers
  with stateful widgets (the 1146 case).

### Coupling shape: signals out + std::function providers in

The controller talks back to MainWindow via two channels:

1. **Signals** (Qt-idiomatic): `reviewClicked`,
   `bgTasksClicked`, `allowlistRequested(rule)`,
   `reviewButtonShouldRefresh`, `statusMessageRequested(text,
   ms)`, `statusMessageCleared`. MainWindow's existing slots
   (`showDiffViewer`, `showBgTasksDialog`,
   `openClaudeAllowlistDialog`, `refreshReviewButton`,
   `showStatusMessage`, `clearStatusMessage`) connect once at
   ctor time.
2. **`std::function` providers**: `setCurrentTerminalProvider`,
   `setFocusedTerminalProvider`, `setTerminalAtTabProvider`.
   Pattern matched `ClaudeIntegration::setScrollbackProvider` /
   `setCwdProvider` (both since removed).

A single abstract `Bridge` interface (option Q2/(i)) was
considered and rejected: there is one consumer, no plans for
a second; YAGNI applies.

### Setup choreography in MainWindow

```cpp
// Replaces the m_claudeIntegration = new ClaudeIntegration(this)
// + setupClaudeIntegration() pair in MainWindow ctor.
m_claudeIntegration = new ClaudeIntegration(this);
m_claudeTabTracker  = new ClaudeTabTracker(this);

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

connect(m_claudeStatusBarController, &ClaudeStatusBarController::reviewClicked,
        this, &MainWindow::showDiffViewer);
connect(m_claudeStatusBarController, &ClaudeStatusBarController::bgTasksClicked,
        this, &MainWindow::showBgTasksDialog);
connect(m_claudeStatusBarController, &ClaudeStatusBarController::allowlistRequested,
        this, &MainWindow::openClaudeAllowlistDialog);
connect(m_claudeStatusBarController, &ClaudeStatusBarController::reviewButtonShouldRefresh,
        this, &MainWindow::refreshReviewButton);
connect(m_claudeStatusBarController, &ClaudeStatusBarController::statusMessageRequested,
        this, [this](const QString &t, int ms){ showStatusMessage(t, ms); });
connect(m_claudeStatusBarController, &ClaudeStatusBarController::statusMessageCleared,
        this, &MainWindow::clearStatusMessage);

setupStatusBarChrome();   // renamed from setupClaudeIntegration —
                          // constructs the three orphans only.
```

### External touch-site rewrite map

Every call site in `mainwindow.cpp` outside `setupClaudeIntegration`
that touches a migrating member, with its post-extraction
rewrite. The implementation MUST update each site exactly as
specified — INV-4's grep would otherwise pass while behaviour
silently shifts.

| Pre-fix line(s) | Pre-fix shape | Post-fix call |
|---|---|---|
| `2118-2122` (claudePermissionDetected: error path) | `m_claudeErrorLabel->setText(...); ->setToolTip(...); ->show(); QTimer::singleShot(10000, m_claudeErrorLabel, &QWidget::hide);` | `m_claudeStatusBarController->setError(QString("Exit %1").arg(exitCode), output.left(500), 10000);` |
| `2169-2170` (claudePermissionCleared scroll-scan path) | `m_claudePromptActive = false; applyClaudeStatusLabel();` | `m_claudeStatusBarController->setPromptActive(false);` (the controller calls its own `apply` internally) |
| `2185-2186` (claudePermissionDetected: prompt-active set) | `m_claudePromptActive = true; applyClaudeStatusLabel();` | `m_claudeStatusBarController->setPromptActive(true);` |
| `3143` (central restyle helper) | `updateClaudeThemeColors();` | `m_claudeStatusBarController->applyTheme(m_currentTheme);` |
| `4580` (onTabChanged: error label hide) | `m_claudeErrorLabel->hide();` | `m_claudeStatusBarController->clearError();` |
| `4588-4589` (onTabChanged: prompt clear) | `m_claudePromptActive = false; applyClaudeStatusLabel();` | `m_claudeStatusBarController->setPromptActive(false);` |
| `4604-4612` (onTabChanged: full reset block — sets `m_claudeLastState`, `m_claudeLastDetail`, `m_claudePlanMode`, `m_claudeAuditing`, hides three widgets, resets bg-tasks transcript path) | five-line direct mutation of all five members + three `->hide()` calls + `m_claudeBgTasks->setTranscriptPath("")` | `m_claudeStatusBarController->resetForTabSwitch();` (single call; bundle is atomic in the controller) |
| `4637-4639` (onTabChanged: plan/audit clear) | `m_claudePlanMode = false; m_claudeAuditing = false; applyClaudeStatusLabel();` | `m_claudeStatusBarController->setPlanMode(false); m_claudeStatusBarController->setAuditing(false);` |
| `4642` (onTabChanged: bg-tasks refresh) | `refreshBgTasksButton();` | `m_claudeStatusBarController->refreshBgTasksButton();` |
| `5774-5775` (showDiffViewer: button-disable + QPointer guard) | `m_claudeReviewBtn->setEnabled(false);` + `QPointer<QPushButton> btnGuard(m_claudeReviewBtn);` | `m_claudeStatusBarController->reviewButton()->setEnabled(false);` + `QPointer<QPushButton> btnGuard(m_claudeStatusBarController->reviewButton());` |
| `681` (status-timer connect) | `connect(m_statusTimer, &QTimer::timeout, this, &MainWindow::refreshBgTasksButton);` | `connect(m_statusTimer, &QTimer::timeout, m_claudeStatusBarController, &ClaudeStatusBarController::refreshBgTasksButton);` |
| `5323` (showBgTasksDialog post-dismissal refresh) | `refreshBgTasksButton();` | `m_claudeStatusBarController->refreshBgTasksButton();` |

Plus: `refreshReviewButton`'s body (lines 5149-5215+) — every
direct `m_claudeReviewBtn` reference (5150, 5156, 5162, plus any
later in the body — implementation must grep the function and
swap each one) becomes
`m_claudeStatusBarController->reviewButton()`.

### Behavioural parity (explicit)

Every connect block, the permission-button factory's
`claudeAllowBtn` `objectName` (so `onTabChanged`'s cleanup
walk keeps finding both flavours), the SGR colour translation
in `apply` (preserved by INV-7), the tab-indicator provider
lambda's nine glyph branches, the context-bar 60/80 % colour
threshold logic, the tooltip texts, the accessible names,
the dedup `findChildren` walk, the proxy-signal retraction
(`toolFinished` / `sessionStopped`), the prompt-active
auto-relabel, the per-tab tab-glyph orange flag — all move
byte-for-byte. The only mechanical changes:

- `applyClaudeStatusLabel()` becomes `apply()` (private method)
- `updateClaudeThemeColors()` becomes `applyTheme(QString)` (public)
- `MainWindow::refreshBgTasksButton` moves wholesale to
  `ClaudeStatusBarController::refreshBgTasksButton` (its body
  uses controller-side tracker + button state plus the
  already-supplied `focusedTerminal` provider and
  `m_claudeIntegration` pointer — no MainWindow-only deps).
  Three MainWindow external call sites swap from
  `refreshBgTasksButton()` to `m_claudeStatusBarController->refreshBgTasksButton()`:
  - `mainwindow.cpp:681` — `connect(m_statusTimer, ..., m_claudeStatusBarController, &ClaudeStatusBarController::refreshBgTasksButton)`
  - `mainwindow.cpp:4642` — call inside `onTabChanged`
  - `mainwindow.cpp:5323` — call inside `showBgTasksDialog` after dialog dismissal
- `MainWindow::refreshReviewButton` **stays on MainWindow** —
  its body reads MainWindow-only state (`m_reviewProbeInFlight`
  + the git-probe `QProcess` machinery) that has no controller
  counterpart. The two pre-existing `m_claudeReviewBtn`
  references inside it (and the one in `onTabChanged`) swap
  to `m_claudeStatusBarController->reviewButton()->...`.
- `m_claude<X>` direct member references become `this->m_<X>`
  (within the controller) or `m_claudeStatusBarController-><method>`
  (from MainWindow's terminal-event handlers, ~8 sites)
- MainWindow's `showDiffViewer`, `openClaudeAllowlistDialog`,
  `currentTerminal`, `focusedTerminal`, `terminalAtTab`,
  `showStatusMessage`, `clearStatusMessage` calls inside the
  carved-out body become signal emits / provider calls per the
  table above.

Two semantics named explicitly so a future reader doesn't
"fix" them:

- **Controller holds the current theme name as a private
  member** (`QString m_currentThemeName`) updated by
  `applyTheme(QString)`. The `contextUpdated` connect-block
  reads it to choose the green/yellow/red chunk colour on
  every percentage tick (today the lambda reads
  `m_currentTheme` directly from MainWindow). MainWindow
  drives the freshness contract: every restyle path that
  changes `m_currentTheme` must call
  `m_claudeStatusBarController->applyTheme(m_currentTheme)` immediately
  after — the existing centralised restyle helper already
  fans out to all chrome on theme change, so this is one
  added line.
- **Provider lambdas hold a captured `[this]`** referring to
  MainWindow. When MainWindow is destroyed, the controller is
  destroyed first (QObject parent ordering: it's parented to
  `this` = MainWindow). No dangling-this risk.

### Include hygiene

- `mainwindow.cpp`: includes that lose their referent
  (`<QProgressBar>`, `<QLabel>` if no other use, the
  `claudebgtasks.h` direct include, several detail Claude
  signal-related forwards) get removed. Verified by successful
  compile + grep.
- `mainwindow.h`: forward declarations for `ClaudeStatusBarController`
  added; member declarations for the migrated widgets +
  state booleans removed. New member: `ClaudeStatusBarController *m_claudeStatusBarController = nullptr;`
- `claudestatuswidgets.h`: forward-declares `QStatusBar`,
  `QPushButton`, `QLabel`, `QProgressBar`, `QTabWidget`,
  `ClaudeIntegration`, `ClaudeTabTracker`, `ColoredTabBar`,
  `ClaudeBgTaskTracker`, `TerminalWidget`. Full include for
  `<QObject>`, `<QString>`, `<functional>`. Includes
  `claudeintegration.h` (for `ClaudeState` enum which is
  member-typed).
- `claudestatuswidgets.cpp`: full includes for everything the
  body uses (`<QStatusBar>`, `<QLabel>`, `<QProgressBar>`,
  `<QPushButton>`, `<QHBoxLayout>`, `<QVBoxLayout>`,
  `<QWidget>`, `<QTimer>`, `<QPointer>`, `<QFile>`,
  `<QDir>`, `<QStandardPaths>`, `<QApplication>`,
  `claudeallowlist.h`, `claudebgtasks.h`,
  `claudeintegration.h`, `claudetabtracker.h`,
  `coloredtabbar.h`, `terminalwidget.h`, `themes.h`).

## Acceptance (INVs)

Tests live in `tests/features/claude_statusbar_extraction/` (removed in ANTS-1381).
Source-grep only — the controller's behaviour stays exercised
by the existing `claude_state_dot_palette` and
`claude_bg_tasks_button` tests after they're re-pointed per
the per-test table in INV-9.

CMake wiring: `LABELS "features;fast"`, source-grep only (no
Qt6::Core link, no controller-source link, just compile-time
`SRC_*_PATH` defines for `mainwindow.cpp`, `mainwindow.h`,
`claudestatuswidgets.cpp`, `claudestatuswidgets.h`, and
`CMakeLists.txt`).

- **INV-1** `src/claudestatuswidgets.h` exists and declares
  `class ClaudeStatusBarController : public QObject` **at file
  scope (no namespace)** — matching §Fix above and the codebase
  convention (`ClaudeIntegration`, `ClaudeTabTracker`, … all live
  at file scope too). The earlier draft of this invariant called
  for a `namespace claudestatus { … }` wrapper; cold-eyes review
  flipped to file-scope to remove a stray namespace
  inconsistency. Asserted by substring grep on the class
  declaration, with a NEGATIVE grep for `namespace claudestatus`
  in the same header to lock the choice.
- **INV-2a** `src/claudestatuswidgets.h` declares the public
  surface byte-for-byte (each substring grep'd):
  - `void attach(ClaudeIntegration *integration, ClaudeTabTracker *tracker, ColoredTabBar *coloredTabBar, QTabWidget *tabWidget);`
  - `void setPromptActive(bool active);`
  - `void setPlanMode(bool active);`
  - `void setAuditing(bool active);`
  - `void setError(const QString &text, const QString &tooltip, int autoHideMs);`
  - `void clearError();`
  - `void resetForTabSwitch();`
  - `void applyTheme(const QString &themeName);`
  - `void refreshBgTasksButton();`
  - `void setCurrentTerminalProvider(std::function<TerminalWidget *()>);`
  - `void setFocusedTerminalProvider(std::function<TerminalWidget *()>);`
  - `void setTerminalAtTabProvider(std::function<TerminalWidget *(int)>);`
  - `void setTabIndicatorEnabledProvider(std::function<bool()>);`
  - `QPushButton *reviewButton() const;`
  - `QPushButton *bgTasksButton() const;`
  - `ClaudeBgTaskTracker *bgTasksTracker() const;`
- **INV-2b** `src/claudestatuswidgets.h` declares the six
  signals byte-for-byte:
  - `void reviewClicked();`
  - `void bgTasksClicked();`
  - `void allowlistRequested(const QString &rule);`
  - `void reviewButtonShouldRefresh();`
  - `void statusMessageRequested(const QString &text, int timeoutMs);`
  - `void statusMessageCleared();`
- **INV-3** `src/claudestatuswidgets.cpp` contains the
  user-visible labels byte-identical to the original — locks
  against drive-by reformatting. (Scope: visible labels and
  tooltips only — multi-line stylesheet templates move
  byte-identically by virtue of the verbatim block move and
  aren't grepped here.)
  - Status-label texts: `"Claude: prompting"`, `"Claude: planning"`, `"Claude: auditing"`, `"Claude: idle"`, `"Claude: thinking"`, `"Claude: bash"`, `"Claude: reading a file"`, `"Claude: editing"`, `"Claude: searching"`, `"Claude: browsing"`, `"Claude: delegating"`, `"Claude: compacting"`
  - Tooltip texts: `"Claude Code context window usage"`, `"Context %1% — consider using /compact"`
  - Accessible names: `"Claude Code session status"`, `"Review Claude code changes"`
  - Button labels (status-bar permanent widgets): `"Review Changes"`, `"Background Tasks"`
  - Bg-tasks dynamic labels: `"Background Tasks (%1)"`, `"%1 running · %2 total in this session"`
  - Permission-group button labels: `"Dismiss"`, `"Add to allowlist"` (`"Dismiss"` replaced `"Allow"` and `"Deny"`: ANTS-5906)
  - Permission-group object name: `"claudeAllowBtn"` (asserted twice — the dedup `findChildren` path AND the new btnWidget construction)
  - Tab-indicator tooltip texts: `"Claude: awaiting input"`, `"Claude: thinking…"`, `"Claude: compacting…"`, `"Claude: tool use"`, `"Claude: %1"` (the `Claude: %1` template is also used by the status-label fallback for unrecognised tool names — same string, both call sites covered by one assertion)
  - Note: `"Exit %1"` lives in the `TerminalWidget::commandFailed` handler in `mainwindow_tabs.cpp` (the caller passes the formatted text into `setError`), not in `claudestatuswidgets.cpp` — INV-3 does not assert it.
- **INV-4** `mainwindow.cpp` no longer contains direct
  references to any migrated member. Substring grep for each
  of: `m_claudeStatusLabel`, `m_claudeContextBar`,
  `m_claudeErrorLabel`, `m_claudeReviewBtn`, `m_claudeBgTasks`,
  `m_claudeBgTasksBtn`, `m_claudePromptActive`,
  `m_claudePlanMode`, `m_claudeAuditing`, `m_claudeLastState`,
  `m_claudeLastDetail`. Each must return zero matches in
  `mainwindow.cpp`. The two pre-existing call sites that
  poked `m_claudeReviewBtn` directly —
  `MainWindow::refreshReviewButton` (`mainwindow.cpp:5149`,
  the git-state-driven visibility/enabled gate) and the
  `onTabChanged` hide-on-tab-switch line at line ~4609 —
  swap to `m_claudeStatusBarController->reviewButton()->...`.
  `refreshReviewButton` itself **stays on MainWindow** because
  its body reads MainWindow-side state (`focusedTerminal`,
  `currentTerminal`, `m_reviewProbeInFlight`, the git probe
  machinery) — moving it to the controller would balloon the
  controller's coupling. The accessor was added to the
  controller's public API specifically so legacy MainWindow
  call sites can keep their logic without re-acquiring a
  direct member reference.
- **INV-5** `mainwindow.cpp` exposes the controller via
  member `m_claudeStatusBarController`. The function previously
  named `setupClaudeIntegration` no longer exists;
  `setupStatusBarChrome` does (substring grep
  `void MainWindow::setupStatusBarChrome()`).
- **INV-6** `mainwindow.cpp::setupStatusBarChrome`'s body
  contains *exactly* the three orphan constructs and their
  wires — substring greps within the function body for
  `m_roadmapBtn = new QPushButton`, `m_updateAvailableAction = new QAction`,
  `QTimer::singleShot(5000`, `connect(m_updateAvailableAction`,
  and `connect(m_roadmapBtn`. Plus the function body length
  is ≤ 60 LoC (counted between the opening `{` and closing `}`,
  exclusive of blank/comment-only lines). The cap prevents any
  Claude-related setup from creeping back in.
- **INV-7** `mainwindow.cpp` contains exactly **six** total
  `connect(m_claudeStatusBarController,` substrings — one per
  signal in the §1 list. (Stricter than "≥ 1 per signal" — a
  duplicate connect inside an `#ifdef` or a future copy-paste
  would slip past a per-signal-existence check.) Each of the
  six PMFs `&ClaudeStatusBarController::reviewClicked`,
  `&ClaudeStatusBarController::bgTasksClicked`,
  `&ClaudeStatusBarController::allowlistRequested`,
  `&ClaudeStatusBarController::reviewButtonShouldRefresh`,
  `&ClaudeStatusBarController::statusMessageRequested`,
  `&ClaudeStatusBarController::statusMessageCleared` appears
  exactly once in `mainwindow.cpp`.
- **INV-8** Two-sided LoC anchor (defends against drive-by
  cleanup elsewhere passing a one-sided floor):
  - `src/claudestatuswidgets.cpp` LoC count ≥ 480.
  - `src/mainwindow.cpp` LoC count *strictly decreases* by
    ≥ 480 vs. the parent commit. **Verified externally via
    `git diff --stat`; this in-process test asserts only the
    floor on the new TU.**
  - `src/mainwindow.cpp` no longer contains the substring
    `void MainWindow::updateClaudeThemeColors()` (its body
    moved into `applyTheme`) — direct deletion check.
  - `src/mainwindow.cpp` contains exactly two
    `m_claudeStatusBarController->applyTheme(` substrings — one in
    `setupStatusBarChrome` (initial apply at construction time), one
    in the central restyle helper at the previous line 3143. (Spec
    initially said "exactly one"; setup-time apply caught at first
    ctest run.)
- **INV-8b** `src/mainwindow.cpp` does not contain a function
  definition `void MainWindow::applyClaudeStatusLabel()` — its
  body moved into the controller's private `apply()`.
- **INV-9** Per-test re-pointing table (next section) —
  every existing feature test that grepped the migrated
  symbols is re-pointed at `claudestatuswidgets.cpp` /
  `.h`, with documented surface edits where the new TU's
  symbol shape differs.

### INV-9 — Per-test re-pointing table

Two pre-existing feature tests grep the migrated symbols.
The table makes each one's required edit explicit:

| Test | Pre-extraction reads | Required change | Notes |
|------|---------------------|-----------------|-------|
| `claude_bg_tasks_button` | `mainwindow.cpp` for `MainWindow::refreshBgTasksButton`, `MainWindow::showBgTasksDialog`, and the `connect(m_claudeBgTasksBtn, &QPushButton::clicked, this, &MainWindow::showBgTasksDialog)` regex | Add a new CMake define `SRC_CLAUDESTATUSWIDGETS_CPP_PATH` pointing at the new TU. INV-6's first half (showBgTasksDialog body) **stays rooted in mainwindow.cpp** — `showBgTasksDialog` stays as a MainWindow slot; the controller emits `bgTasksClicked` and MainWindow handles it. INV-6's connect-regex changes from `connect\s*\(\s*m_claudeBgTasksBtn[^;]*showBgTasksDialog\s*\)` to `connect\s*\(\s*m_claudeStatusBarController[^;]*ClaudeStatusBarController::bgTasksClicked[^;]*MainWindow::showBgTasksDialog\s*\)` and is asserted in `mainwindow.cpp`. INV-5 (`refreshBgTasksButton`) **re-points to `claudestatuswidgets.cpp`** — the function moves to the controller (it has no MainWindow-only deps). The bg-tasks button construction + the internal `tasksChanged → refreshBgTasksButton` connect both move to `claudestatuswidgets.cpp`; INV-5's body grep for `m_claudeBgTasksBtn->setVisible(` and the regex over `refreshBgTasksButton`'s body must both be re-rooted at the new file via the new SRC_* define. | Four localised edits to spec.md + test_*.cpp; one new define in `CMakeLists.txt`. |
| `claude_state_dot_palette` | `mainwindow.cpp::applyClaudeStatusLabel` (removed in ANTS-1146; now `ClaudeStatusBarController::apply` in `claudestatuswidgets.cpp`) body for `ClaudeTabIndicator::color(` invocations (INV-6); also asserts a count of `ClaudeTabIndicator::Glyph::Auditing` substrings in `mainwindow.cpp` (INV-8) | (a) Add CMake define `SRC_CLAUDESTATUSWIDGETS_CPP_PATH` pointing at the new TU. (b) INV-6 re-points: search `ClaudeStatusBarController::apply` (private method body in `claudestatuswidgets.cpp`) for the `ClaudeTabIndicator::color(` invocation. (c) INV-8 (`Glyph::Auditing` count) **must split across both source files** post-extraction — the status-bar applier moves to `claudestatuswidgets.cpp` (one occurrence there) but the tab-bar provider lambda's `Glyph::Auditing` reference also moves there (second occurrence). The mainwindow.cpp count drops to zero. Update INV-8 to: total `Glyph::Auditing` occurrences across `mainwindow.cpp` + `claudestatuswidgets.cpp` ≥ 2 AND `mainwindow.cpp` count == 0. | Three grep edits in test_*.cpp + one CMake define + one INV-8 logic update. |

INV-9 is satisfied when `ctest -R "claude_bg_tasks|claude_state_dot"`
reports 2/2 pass post-extraction.

## How to verify pre-fix code fails

```bash
git checkout <impl-sha>~1 -- \
    src/mainwindow.cpp \
    src/mainwindow.h \
    src/claudestatuswidgets.cpp \
    src/claudestatuswidgets.h \
    CMakeLists.txt
cmake --build build --target test_claude_statusbar_extraction
ctest --test-dir build -R claude_statusbar_extraction
```

The wider checkout list is essential: omitting
`claudestatuswidgets.{cpp,h}` would leave the new TU in place
post-revert, so INV-1/INV-2/INV-3 (which assert *existence and
content of the new file*) would falsely pass against the
restored `mainwindow.cpp`. Reverting `CMakeLists.txt` is needed
because the new test wires its `SRC_*_PATH` defines through it.

Pre-fix expectations:

- INV-1 fails (`claudestatuswidgets.h` doesn't exist).
- INV-2a/2b fail (no public surface to grep).
- INV-3 fails (no migrated strings in the non-existent TU).
- INV-4 fails (every migrated member still in `mainwindow.cpp`).
- INV-5 fails (no `m_claudeStatusBarController` member; no
  `setupStatusBarChrome` function; `setupClaudeIntegration`
  still defined).
- INV-6 fails (no `setupStatusBarChrome` to inspect).
- INV-7 fails (no `connect(m_claudeStatusBarController,` lines —
  zero, not six).
- INV-8 / INV-8b fail (`mainwindow.cpp` LoC unchanged;
  `updateClaudeThemeColors`/`applyClaudeStatusLabel` still
  defined; `applyTheme` not called).
- INV-9 (re-pointed existing tests): fails because the SRC_*
  paths still target `claudestatuswidgets.cpp`/`.h` which don't
  exist on the reverted tree.
