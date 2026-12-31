// The terminal view: draws the grid, and handles keys, mouse, selection and
// search.

#pragma once

#include "commandblockfile.h"      // ANTS-5180
#include "commandledger.h"
#include "terminalgrid.h"
#include "foldedview.h"        // ANTS-7893
#include "scrollbackexporter.h"
#include "vtstream.h"
#include "shapedruncache.h"
#include "pluginoutputcoalescer.h"
#include "modelcommandtracker.h"   // ANTS-6437
#include "terminalref.h"           // ANTS-7882

#include <QWidget>
#include <QClipboard>
#include <QFont>
#include <QFontMetrics>
#include <QTimer>
#include <QImage>
#include <QLineEdit>
#include <QRegularExpression>
#include <QTextLayout>
#include <QFile>
#include <QDeadlineTimer>
#include <QElapsedTimer>
#include <QStringDecoder>
#include <QJsonArray>
#include <QScrollBar>
#include <algorithm>
#include <functional>
#include <unordered_map>
#include <memory>
#include <optional>
#include <utility>
#include <sys/types.h>

class QLabel;
class QPainter;
class QHBoxLayout;
class QPushButton;
class QPlainTextEdit;
class QThread;
class QMenu;
class QMimeData;
class QUrl;
struct Theme;
enum class PluginEvent;  // luaengine.h — Qt-only, but kept out of this header

class TerminalWidget : public QWidget {
    Q_OBJECT

public:
    explicit TerminalWidget(QWidget *parent = nullptr);
    ~TerminalWidget() override;

    // Start the PTY-backed shell.
    //   workDir: cwd for the child (empty → $HOME fallback path).
    //   shell:   user-chosen shell override (empty → $SHELL → pw_shell →
    //            /bin/bash in that order, see ptyhandler.cpp::Pty::start).
    //            Populated by MainWindow from Config::shellCommand() so
    //            the Settings → General shell picker actually takes
    //            effect instead of being silently dropped on the floor.
    bool startShell(const QString &workDir = QString(),
                    const QString &shell = QString());
    void applyThemeColors(const Theme &theme);
    int scrollOffset() const { return m_scrollOffset; }
    const QString &shellTitle() const { return m_lastTitle; }

    // Live font size change
    void setFontSize(int size);
    int fontSize() const;

    // Session logging
    void setSessionLogging(bool enabled);
    bool sessionLogging() const { return m_loggingEnabled; }

    // Auto-copy on select
    void setAutoCopyOnSelect(bool enabled) { m_autoCopyOnSelect = enabled; }
    bool autoCopyOnSelect() const { return m_autoCopyOnSelect; }

    // Scrollback limits: lines, and MiB of cell storage (ANTS-4534)
    void setMaxScrollback(int lines);
    void setMaxScrollbackMib(int mib);

    // Editor command for opening file paths
    void setEditorCommand(const QString &cmd) { m_editorCommand = cmd; }

    // Image paste directory (auto-save + insert path)
    void setImagePasteDir(const QString &dir) { m_imagePasteDir = dir; }
    const QString &imagePasteDir() const { return m_imagePasteDir; }

    // Send raw data to the PTY (for actions like clear-line)
    void sendToPty(const QByteArray &data);
    // Already encoded for this pane. Record input without broadcasting it back.
    void receiveBroadcast(const QByteArray &data, const QKeyEvent *event);
    // True only at an untouched primary prompt from this tab's shell.
    bool atEmptyPrompt() const;

    // Whether this tab holds more than its shell's prompt or banner, so its
    // screen is worth saving: input (typed, pasted or sent by a command) went
    // to the shell, or output has scrolled off the screen since it started.
    bool screenUsed() const;

    // Terminal recording
    void startRecording(const QString &path);
    void stopRecording();
    bool isRecording() const { return m_recording; }

    // Bookmarks
    void toggleBookmark();
    void nextBookmark();
    void prevBookmark();
    const std::vector<int> &bookmarks() const { return m_bookmarks; }

    // Clears the scrollback and keeps the screen (the right-click menu's
    // Clear Scrollback).
    void clearScrollback();

    // Extract recent terminal output as plain text (for AI context)
    QString recentOutput(int lines = 50) const;
    // ANTS-5061 — the same window, with each soft-wrapped row joined to the
    // row it continues, so one output line wider than the pane reads as one
    // line. For parsers, and for all text sent to an AI: a secret split over
    // two rows matches no redaction rule (ANTS-8051). recentOutput stays
    // row-per-line.
    QString recentLogicalOutput(int lines = 50) const;

    // Type `cmd` and press Enter: the text, then CR. Callers add no line
    // ending of their own.
    void writeCommand(const QString &cmd);

    // Opacity (0.0-1.0), driven by `opacity` config key: per-pixel alpha
    // for the terminal-area fillRect only — the window chrome
    // (menubar, tabs, status bar, title bar) is painted by the parent
    // widget tree and stays fully opaque. Users at 0.9-0.95 get a
    // slightly translucent terminal area with solid chrome.
    void setBackgroundOpacity(double opacity);
    double backgroundOpacity() const { return m_backgroundOpacity; }

    // Access to grid for session save/restore
    TerminalGrid *grid() { return m_grid.get(); }

    // --- Accessibility (ANTS-1078) ---
    // Content helpers consumed by the TerminalWidgetAccessible adapter
    // (src/terminalaccessible.cpp). const, so they read m_grid /
    // cellAtGlobal / combiningAt / effectiveCursorRow()/Col() directly —
    // grid() has no const overload. Offsets are UTF-16 indices into
    // accessibleText(). See docs/specs/ANTS-1078-screen-reader-accessibility.md.
    int firstVisibleGlobalLine() const;
    QString accessibleText() const;                         // visible viewport as plain text
    int accessibleCaretOffset() const;                      // caret offset within accessibleText()
    QRect accessibleRectForOffset(int offset) const;        // widget-relative cell rect; null if none
    int accessibleOffsetAt(const QPoint &widgetPos) const;  // offset under point, or -1 if no cell

    // Force grid size recalculation (call after session restore). Returns once
    // the PTY has the size too.
    void forceRecalcSize();

    // ANTS-3456 — resize events this close together apply once, when they
    // stop. A width change re-wraps the whole scrollback.
    static constexpr int kResizeSettleMs = 150;

    // Get the shell's current working directory (via /proc/PID/cwd)
    QString shellCwd() const;

    // Get the shell's PID (for process tree inspection). -1 once the PTY
    // has reaped the child, or before a shell started.
    pid_t shellPid() const;

    // The shell PID recorded when the shell started; kept after the child
    // exits so MainWindow::releaseTerminalShell can release an exited
    // shell from the Claude trackers. -1 if no shell ever started.
    pid_t lastShellPid() const { return m_lastShellPid; }

    // Last input sent to the PTY, including broadcasts, pastes and
    // messages from Ants. -1 until the first input.
    qint64 lastUserKeystrokeMs() const { return m_lastUserKeystrokeMs; }

    // While Claude works, Enter may queue text or select a suggestion.
    void setClaudeBusy(bool busy) {
        if (busy && !m_claudeBusy) m_enterWhileBusy = false;
        // Claude sends what was queued before it goes idle.
        if (!busy && std::exchange(m_onlyQueuedText, false)) m_mayHoldDraft = false;
        m_claudeBusy = busy;
    }
    bool mayHoldDraft() const { return m_mayHoldDraft; }

    // ANTS-6437 — epoch-ms when the user last pressed Enter on a typed line
    // starting with "/mo" (ModelSwitchConfirm::feedModelCommandKey); -1 for
    // never. The user-typed "Switch model?" auto-confirm keys on it.
    qint64 lastModelCommandMs() const { return m_lastModelCommandMs; }

    // ANTS-1858 follow-up — reliably drop the AskUserQuestion "awaiting
    // input" state from outside the footer scanner. The footer-gone
    // debounce in checkForClaudePermissionPrompt only completes after
    // kMissedScansToRetract quiet-gap scans, which the trailing-edge
    // m_claudeDetectTimer rarely delivers while Claude streams output, so the dot would
    // otherwise stay red forever after the user answered. Wired to
    // ClaudeIntegration::toolFinished / sessionStopped (the same belt
    // the permission path uses). No-op unless a question is active.
    void clearClaudeQuestionPrompt();
    // ANTS-7917 — a hook says this tab's Claude has put a question to the
    // user. Lights the question state as the footer scan does; no-op when it
    // is already lit.
    void markClaudeQuestionPending();
    bool claudeQuestionActive() const { return m_claudeQuestionActive; }
    void scanClaudePromptForTest() { checkForClaudePermissionPrompt(); }

    // ANTS-8107 — what the program here says it is doing, where it says so.
    std::optional<ProgramStatus> programStatus() const { return m_grid->programStatus().foremost(); }

    // Get the foreground process name (what's running in the shell)
    QString foregroundProcess() const;

    // ANTS-5078 — starts a scrollback or block export that writes to its file
    // in slices between events. False, with captureFailed emitted, when one is
    // already running or the file cannot be opened. Html takes this terminal's
    // colours and font size, so a caller sets the format, path and, for Cast,
    // the block. The end is reported through exportFinished.
    bool startExport(ScrollbackExporter::Request request);

    // Highlight rules (regex patterns with colors)
    struct HighlightRule {
        QRegularExpression pattern;
        QColor fg;
        QColor bg;
    };
    void setHighlightRules(const QJsonArray &rules);

    // Trigger rules (regex -> action). 0.6.9 adds:
    //   - actions: "bell", "inject", "run_script" (Lua function/action id)
    //   - instant: fire on every PTY chunk vs. only on completed lines.
    //     Instant rules run in checkTriggers on each raw chunk (mid-line
    //     watchers, e.g. password prompts). Non-instant rules run in
    //     onGridLineCompleted, once per completed line on the finalized line
    //     text (ANTS-2119 M1) — matches iTerm2's "Instant" flag semantics.
    struct TriggerRule {
        QRegularExpression pattern;   // hardened: carries a LIMIT_MATCH prefix
        QString source;               // the pattern as the user wrote it
        // Dispatch types (emit via checkTriggers → triggerFired signal):
        //   "notify" | "sound" | "command" | "bell" | "inject" | "run_script"
        // Grid-mutation types (run via onGridLineCompleted, mutate grid cells):
        //   "highlight_line" | "highlight_text" | "make_hyperlink"  (0.6.13)
        QString actionType;
        QString actionValue;
        bool instant = false;
        // checkTriggers skips these and onGridLineCompleted applies them.
        bool mutatesGrid() const {
            return actionType == QLatin1String("highlight_line")
                || actionType == QLatin1String("highlight_text")
                || actionType == QLatin1String("make_hyperlink");
        }
    };
    void setTriggerRules(const QJsonArray &rules);
    // ANTS-4272 — asked before each plugin emit (output, line, prompt,
    // keypress); unset or false skips the emit and the work behind it.
    // Installed by MainWindow::connectTerminal under ANTS_LUA_PLUGINS.
    void setPluginEventFilter(std::function<bool(PluginEvent)> wants);

    // ANTS-5079 — program output drives commandFinished and every trigger
    // dispatch, and MainWindow turns each into a shell, a notification or a
    // plugin event. Each budget allows a burst per one-second window; the
    // rest are dropped. Separate budgets, so one flood cannot silence the other.
    struct EventBudget {
        QElapsedTimer window;
        int count = 0;
        int windowMs = 1000;
    };
    static constexpr int kEventsPerSecond = 30;
    // ANTS-4272 — plugin line and key budgets.
    static constexpr int kPluginLinesPerSecond = 200;
    static constexpr int kPluginKeysPerSecond = 100;
    static bool takeEventBudget(EventBudget &budget, int cap = kEventsPerSecond);

    // ANTS-6493 — each tab's session log stops at 1 GB (user, 2026-11-17).
    static constexpr qint64 kSessionLogCapBytes = 1'000'000'000;
    // How many of `incoming` bytes fit in a log already holding `written`
    // bytes under `cap`; 0 once it is full.
    static qint64 sessionLogRoom(qint64 written, qint64 incoming,
                                 qint64 cap = kSessionLogCapBytes) {
        return std::clamp<qint64>(cap - written, 0, incoming);
    }

    // ANTS-7330 — the first history entry that extends `input` and is not
    // `input` itself, or an empty string. `previousInput` and
    // `previousMatch` are the last answer's input and result, or empty when
    // there is none. *scanned says whether the history was scanned.
    static QString historyMatch(const QStringList &history, const QString &input,
                                const QString &previousInput, const QString &previousMatch,
                                bool *scanned = nullptr);

    // Font family
    void setFontFamily(const QString &family);
    QString fontFamily() const { return m_font.family(); }

    // Per-style font families
    void setBoldFontFamily(const QString &family);
    void setItalicFontFamily(const QString &family);
    void setBoldItalicFontFamily(const QString &family);

    // Visual bell
    void setVisualBell(bool enabled) { m_visualBellEnabled = enabled; }
    bool visualBell() const { return m_visualBellEnabled; }

    // Configurable padding
    void setPadding(int px);
    int padding() const { return m_padding; }

    // ANTS-6742 — the widget size whose grid is exactly cols × rows.
    QSize sizeForGrid(int cols, int rows) const;
    // ANTS-7300 — its inverse: the columns × rows a widget of `size` holds;
    // a part-cell counts for nothing, and a size under the margins holds none.
    QSize gridForSize(QSize size) const;

    // URL / hints quick-select mode (extended: URLs, paths, SHAs, IPs, emails)
    void enterUrlQuickSelect();
    void exitUrlQuickSelect();

    // Command output folding (OSC 133 regions)
    void toggleFoldAtCursor();

    // Rectangular (column/block) selection
    void setRectSelection(bool enabled) { m_rectSelection = enabled; }
    bool rectSelection() const { return m_rectSelection; }

    // Command-mark gutter (0.6.41): paint a narrow column of tick marks
    // just left of the scrollbar, one per OSC 133 PromptRegion, colored
    // by exit status (green/red/gray). No-op when no prompt regions
    // exist (users without shell integration see no visual change).
    void setShowCommandMarks(bool enabled) { m_showCommandMarks = enabled; update(); }
    bool showCommandMarks() const { return m_showCommandMarks; }

    // Scratchpad (multi-line command editor)
    void showScratchpad();
    void hideScratchpad();
    void sendScratchpad();

    // Badge text (watermark in terminal background)
    void setBadgeText(const QString &text);

    // Background image
    void setBackgroundImage(const QString &path);

    // Performance overlay
    void setShowPerformanceOverlay(bool show) { m_showPerfOverlay = show; update(); }
    bool showPerformanceOverlay() const { return m_showPerfOverlay; }

    // Semantic output selection (select command output block)
    void selectCommandOutput(int globalLine);

    // Rich clipboard — copy with text/html preserving terminal colors
    void copySelectionRich();

    // Broadcast callback: called with each key sent to the shell. ANTS-5224 —
    // a target encodes the key event for its own keyboard modes with
    // encodeKey(). The event is null for an IME commit, whose `data` is plain
    // UTF-8 text, the same for every pane.
    using BroadcastCallback = std::function<void(TerminalWidget *source, const QKeyEvent *event,
                                                 const QByteArray &data)>;
    void setBroadcastCallback(BroadcastCallback cb) { m_broadcastCallback = std::move(cb); }
    // The bytes this terminal's own modes (Kitty keyboard flags, bracketed
    // paste, application cursor keys) produce for a key.
    QByteArray encodeKey(const QKeyEvent *event) const;

    // Last command exit code (via OSC 133 D marker)
    int lastExitCode() const;
    bool lastExitCodeKnown() const;  // ANTS-7083 — false after a bare OSC 133 D
    // The exit code to raise "Command Failed" with, or 0 for none. While a
    // command runs the last code is the previous one's (ANTS-8055).
    int finishedCommandFailure() const;
    // Last command output text (between OSC 133 C and D markers), with
    // soft-wrapped rows joined.
    QString lastCommandOutput() const;

    // Stop collecting even a command already in progress when switched off.
    void setRememberCommands(bool enabled) {
        m_rememberCommands = enabled;
        if (!enabled) forgetPendingCommand();
    }
    void forgetPendingCommand() { m_pendingCommand = {}; }

    // Prompt navigation: shell prompts (OSC 133 shell integration) and those
    // typed to Claude Code. -1 = previous, +1 = next.
    // Public so MainWindow can expose via menu / command palette entries.
    void navigatePrompt(int direction);

    // Command-block helpers (0.7.0). Block = one PromptRegion. index is
    // into m_grid->promptRegions(); validity is the caller's problem (-1
    // for "no block at that line"). The context menu is the primary caller.
    //   promptRegionIndexAtLine: finds the region whose range contains
    //     globalLine (prompt line or its output). Returns -1 if none.
    //   commandTextAt: the command as the grid recorded it when Enter was
    //     pressed. Empty when the markers did not show what was typed.
    //   outputTextAt: extracts output lines between C and next A (or D).
    //   rerunCommandAt: writes the command text + '\r' to the PTY.
    //   toggleFoldAt: flips region.folded and triggers a repaint.
    int promptRegionIndexAtLine(int globalLine) const;
    QString commandTextAt(int index) const;
    QString outputTextAt(int index) const;
    // The block with this id (PromptRegion::id); none once it is gone.
    std::optional<CommandBlock> commandBlock(quint64 id) const;
    void rerunCommandAt(int index);
    void toggleFoldAt(int index);

    // "Last completed command" top-level actions (0.6.40). These walk
    // promptRegions() backwards for the most recent region with
    // commandEndMs > 0 (skipping the tail region if a command is still
    // running), then delegate to outputTextAt / rerunCommandAt.
    // Return value is the number of characters copied / the index of the
    // command offered for re-run (>=0; a cancelled confirmation still
    // returns it, ANTS-5830), or -1 when no completed command exists. Callers
    // use the return to decide whether to toast "copied N chars" or
    // "no completed command" in the status bar.
    //
    // Why not reuse lastCommandOutput(): that helper caps at 100 lines
    // (it feeds commandFailed triggers where huge stderr noise is bad).
    // For a user-initiated "copy last output" action, capping silently
    // would lose data — outputTextAt is unbounded.
    int copyLastCommandOutput();
    int rerunLastCommand();

    // ANTS-3828 — the paste text a `text/uri-list` clipboard payload
    // should produce: the bare local path of every image file in it,
    // space-separated and shell-quoted only where necessary. Empty when
    // the payload carries no local image file, which is the caller's
    // signal to fall through to the ordinary text paste.
    //
    // Static and public so the feature test can exercise it directly —
    // keyPressEvent is protected and constructing a TerminalWidget pulls
    // in a live PTY.
    static QString imagePathsFromUrls(const QList<QUrl> &urls);

    // Why pasting `data` could be dangerous, one reason each; empty when it
    // looks safe.
    static QStringList pasteRiskReasons(const QByteArray &data);

    // Where a pasted picture is saved: `configured` when it is inside the home
    // folder, or would be once made, else ~/Pictures/ClaudePaste.
    static QString imagePasteFolder(const QString &configured);

    // ANTS-5580 — the text a clipboard payload with no raster pastes: the
    // image paths above when it names local image files, else its plain
    // text. Empty for a null payload. Static and public for the same
    // reason as imagePathsFromUrls.
    static QString pasteTextForMime(const QMimeData *mime);

signals:
    void titleChanged(const QString &title);
    // ANTS-4272 — plugin events; MainWindow forwards each to PluginManager.
    void pluginOutput(const QString &text);
    void pluginLine(const QString &text);
    void pluginPrompt(const QString &markerData);
    void pluginKey(const QString &name);
    void shellExited(int code);
    void imagePasted(const QImage &image);
    // ANTS-7219 — a program sent a Kitty picture, with its id for it, or 0.
    void pictureReceived(quint32 id, const QImage &picture);
    void claudePermissionDetected(const QString &rule);
    // Fires when a previously-detected Claude Code permission prompt is no
    // longer on screen (user responded, or prompt scrolled off). Used by
    // mainwindow to retract the status-bar allowlist button. This is
    // stricter than `outputReceived` — the latter fires on every repaint
    // tick while the prompt is still up, which would retract the button
    // prematurely during Claude Code's continuous TUI animation.
    void claudePermissionCleared();
    // ANTS-1858 — fires when an AskUserQuestion / pure-selection prompt
    // (footer "Enter to select · …", NOT a tool-permission gate) is on
    // screen. Distinct from claudePermissionDetected: there is no
    // allowlist rule and no allow/deny button — only the per-tab
    // "awaiting input" dot + "Claude: prompting" label. claudeQuestionCleared
    // fires (debounced) when that footer leaves the screen.
    void claudeQuestionDetected();
    void claudeQuestionCleared();
    void triggerFired(const QString &pattern, const QString &actionType, const QString &actionValue);
    void commandFailed(int exitCode, const QString &output);
    void outputReceived();  // debounced notification of PTY output
    void desktopNotification(const QString &title, const QString &body);
    // A file the user asked for could not be written: ANTS-5151, session
    // logging or a recording refused because its file could not be made
    // owner-only; ANTS-5078, an export that failed. `message` is ready to
    // show the user.
    void captureFailed(const QString &message);
    // ANTS-8108 — a clipboard write was refused: this pane has no focus.
    void clipboardWriteBlocked();
    // ANTS-7883 — the context menu is about to open: MainWindow adds the
    // actions that need to know what runs in the tab. The menu lives only for
    // the call, so connect directly.
    void contextMenuOpening(QMenu *menu);
    // ANTS-5180 — the same, at the actions of a finished command with output.
    void commandMenuOpening(QMenu *menu, quint64 blockId);
    // ANTS-7882 — the user opened a commit hash or a roadmap id. MainWindow
    // checks that it names something and shows it.
    void referenceActivated(const terminalref::Reference &reference);
    // ANTS-5078 — an export started by startExport has ended, written or not.
    void exportFinished(const QString &path, bool ok);
    void progressChanged(int state, int percent);  // OSC 9;4: state = ProgressState enum, percent = 0-100
    // ANTS-8107 — programStatus() may have changed. At most every 50 ms.
    void programStatusChanged();
    // 0.6.9 — trigger system bundle:
    //   commandFinished: emitted on OSC 133 D (after exit code parsed).
    //   commandForHistory: command snapshot while the closing grid is still current.
    //   userVarChanged:  emitted on OSC 1337;SetUserVar=NAME=base64(value).
    //   triggerRunScript: emitted by trigger system when an action_type is
    //     "run_script" — actionValue is the action id, payload is the
    //     matched substring. Routed by MainWindow into a plugin event.
    void commandFinished(int exitCode, qint64 durationMs);
    void commandForHistory(CommandLedger::Entry entry);
    void userVarChanged(const QString &name, const QString &value);
    void triggerRunScript(const QString &actionId, const QString &matched);
    // 0.7.0 — fired the first time per cooldown window the OSC 133 HMAC
    // verifier rejects a marker. `count` is the running total since
    // process start. Only fires when the verifier is active (env var set).
    void osc133ForgeryDetected(int count);

public:
    // Public in the base classes, so public here too.
    bool eventFilter(QObject *obj, QEvent *event) override;
    QVariant inputMethodQuery(Qt::InputMethodQuery query) const override;

protected:
    bool event(QEvent *event) override;
    void paintEvent(QPaintEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void focusInEvent(QFocusEvent *event) override;
    void focusOutEvent(QFocusEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void mouseDoubleClickEvent(QMouseEvent *event) override;
    void contextMenuEvent(QContextMenuEvent *event) override;
    void inputMethodEvent(QInputMethodEvent *event) override;

private slots:
    void onPtyFinished(int exitCode);
    void onProgramExited();
    // Handler for VtStream::batchReady; applies the pre-parsed action
    // stream to m_grid, consumes the raw-byte side-data (selection-clear
    // hint, logging, asciicast), then acknowledges the batch so the
    // worker can refill the queue.
    void onVtBatch(VtBatchPtr batch);
    void blinkCursor();
    void checkIdleNotification();

private:
    // onVtBatch's phases, in the order it runs them; it says why.
    struct BatchStart {
        uint64_t pushedBefore = 0;
        int sbSizeBefore = 0;
        int scrollOffsetBefore = 0;
        bool wasPinned = false;
        bool selectionCleared = false;
        int csiInBatch = 0, escInBatch = 0;  // ANTS-1118 diagnostic counts
        bool syncFrameDone = false;          // filled by applyBatchActions
    };
    BatchStart beginBatch(const VtBatchPtr &batch);
    // True when a sync-output frame was finished and the next one opened: the
    // snapshot then holds the finished frame.
    bool applyBatchActions(const VtBatchPtr &batch);
    void anchorScrollToBatch(const BatchStart &start);
    void releaseSyncOutput(const BatchStart &start);
    void logPinnedBatch(const BatchStart &start, const VtBatchPtr &batch) const;
    void recordBatchOutput(const VtBatchPtr &batch);
    void noteBatchOutput();
    // Escape / Ctrl+Enter while the scratchpad is open; true when handled.
    bool handleScratchpadKey(QKeyEvent *ke);

    // ANTS-1735 §2.4 — see lastUserKeystrokeMs() getter above.
    qint64 m_lastUserKeystrokeMs = -1;
    bool m_mayHoldDraft = false;
    bool m_trailingBackslash = false;
    bool m_claudeBusy = false;
    bool m_enterWhileBusy = false;
    bool m_onlyQueuedText = false;  // nothing typed since that Enter
    quint64 m_inputPrompt = 0;
    void noteDraftKey(const QKeyEvent *event, const QByteArray &data);
    void notePromptInput();
    // ANTS-6437 — see lastModelCommandMs(). Fed from sendKeyData.
    ModelSwitchConfirm::ModelCommandTracker m_modelCommandTracker;
    qint64 m_lastModelCommandMs = -1;
    // See lastShellPid(). Set by startShell once the shell is forked.
    pid_t m_lastShellPid = -1;

    void recalcGridSize();
    // ANTS-7203 — the PTY's size in device pixels as well as cells, so a
    // program can size images to the cells (TIOCGWINSZ ws_xpixel/ws_ypixel).
    QSize ptyPixelsFor(int rows, int cols) const;
    // Runs on the parse worker. `wait`: queued for an ordinary resize, so a busy
    // worker cannot freeze the window; blocking where the caller needs it done.
    void resizePty(int rows, int cols, Qt::ConnectionType wait);
    QSize m_ptyPixels;
    // The widget's width and height that hold no cells: padding on both
    // sides, the scroll bar, and the search bar while it shows.
    QSize gridMargins() const;
    // ANTS-7300 — the grid's top edge in pixels: below the find bar while it
    // shows, so no row is drawn under it. Every row position, drawn or hit,
    // and the sticky command header start from it.
    int gridTop() const { return m_padding + searchBarHeight(); }
    // The find bar's height while it shows, else 0.
    int searchBarHeight() const { return m_searchVisible ? m_searchBar->height() : 0; }

    // ANTS-5078 — the running export, one per widget. Each slice writes up to
    // kExportLinesPerStep lines per step until kExportSliceMs has passed.
    static constexpr int kExportLinesPerStep = 256;
    static constexpr int kExportSliceMs = 8;
    std::unique_ptr<ScrollbackExporter> m_exporter;
    QString m_exportPath;
    void runExportSlice();
    void finishExport(bool ok, const QString &error);
    void updateFontMetrics();
    // A cell by global line (scrollback first, then the screen) and column.
    struct CellPos {
        int line = -1;
        int col = -1;
        bool operator==(const CellPos &) const = default;
    };
    CellPos pixelToCell(const QPoint &pos) const;

public:
    // ANTS-1312 — last_selection MCP needs to read the current
    // selection text from outside the class. The method is a const
    // read-only accessor; promoted from private (where it sat by
    // default) so RemoteControl can delegate without a wrapper.
    QString selectedText() const;
    // ANTS-5623 — the selection's tail, built only until it holds maxChars
    // characters (maxChars < 0 = whole selection). *linesSkipped receives
    // the count of leading lines left unbuilt. joinWrapped joins each
    // soft-wrapped row to the next (ANTS-8051); copying keeps one row a line.
    QString selectedText(qsizetype maxChars, int *linesSkipped,
                         bool joinWrapped = false) const;

private:
    void copySelection();
    void clearSelection();
    bool hasSelection() const;
    // A finished mouse selection goes to the X11 primary selection, and to
    // the clipboard too when auto-copy-on-select is on.
    void publishSelection();

    // m_selStart / m_selEnd with the two ends ordered by (line, col). A
    // rectangular selection takes
    // columns [rectColMin, rectColMax] on every line.
    struct OrderedSelection {
        int startLine = 0, startCol = 0, endLine = 0, endCol = 0;
        int rectColMin = 0, rectColMax = 0;
        bool rect = false;
        bool contains(int globalLine, int col) const {
            if (globalLine < startLine || globalLine > endLine) return false;
            if (rect) return col >= rectColMin && col <= rectColMax;
            if (startLine == endLine) return col >= startCol && col <= endCol;
            if (globalLine == startLine) return col >= startCol;
            if (globalLine == endLine) return col <= endCol;
            return true;
        }
        // The first and last column selected on globalLine, a line inside
        // [startLine, endLine], for a grid `cols` wide. Both halves of a
        // copy (selectedText, copySelectionRich) take their columns here.
        std::pair<int, int> colsOn(int globalLine, int cols) const {
            if (rect) return {rectColMin, std::min(rectColMax, cols - 1)};
            return {globalLine == startLine ? startCol : 0,
                    globalLine == endLine ? endCol : cols - 1};
        }
    };
    OrderedSelection orderedSelection() const;

    // ANTS-7311 — one global line's cells and combining marks, found once
    // (history, frozen snapshot or live screen). cell() and combining() then
    // read a column as cellAtGlobal and combiningAt do, which call them.
    struct GlobalRow {
        const std::vector<Cell> *cells = nullptr;
        const std::vector<Cell> *liveCells = nullptr;  // past a short snapshot row
        int width = 0;                                 // columns from here read blank
        const std::unordered_map<int, std::vector<uint32_t>> *marks = nullptr;
        const Cell &cell(int col) const;
        const std::vector<uint32_t> *combining(int col) const;
        // UTF-16 units composeCols writes for this column.
        int composedUnits(int col) const;
    };
    GlobalRow globalRow(int globalLine) const;

    // Cell access helper (consolidates scrollback/screen lookup)
    const Cell &cellAtGlobal(int globalLine, int col) const;

    // Combining character access (returns null if none)
    const std::vector<uint32_t> *combiningAt(int globalLine, int col) const;

    // Build full cell text (base + combining chars)
    QString cellText(int globalLine, int col) const;

    // Mouse reporting
    void sendMouseEvent(QMouseEvent *event, bool press, bool release = false);
    // ANTS-1752 — shared SGR/X10 mouse-report encoder (clicks + wheel).
    void emitMouseReport(int button, int col, int row, int mods,
                         bool press, bool release);
    bool mouseReportingActive() const;
    // The pointer away from a link: the program's OSC 22 shape, else the I-beam.
    Qt::CursorShape restingCursor() const;

    // URL and file path detection (includes OSC 8 hyperlinks)
    // `visible` is the text an OSC 8 link shows, joined with links to the same
    // host that touch it; empty for a link found in plain text. It is read with
    // the span, so later output cannot change what the link's check sees.
    struct UrlSpan { int startCol = 0; int endCol = 0; QString url; bool isFilePath = false; bool isOsc8 = false; QString visible = {}; };
    std::vector<UrlSpan> detectUrls(int globalLine) const;
    // ANTS-1841 — cached front-end for detectUrls. Returns the line's
    // spans from m_urlSpanCache, computing + memoising on a miss. Event
    // handlers (hover/click/menu) must use this, not detectUrls directly:
    // mouseMoveEvent fires per pixel, so re-running the regex there was a
    // measurable hot path. The cache is what the last paint left, i.e.
    // what the user actually sees on screen — the correct source for a
    // click/hover hit-test.
    const std::vector<UrlSpan> &urlSpansForLine(int globalLine) const;
    QString lineText(int globalLine) const;
    // Where each UTF-16 unit of lineText(globalLine) sits on the grid.
    // lineText emits a non-BMP codepoint as two units and a cell's combining
    // marks after its base, so a regex offset into that text is not a cell
    // column. Every span found by matching lineText (URLs, highlight rules,
    // search, quick-select, triggers) converts its offsets through this map
    // before it is painted or hit-tested; a column turned back into a text
    // offset goes through offsetAt().
    struct LineColumns {
        QVector<int> startCol;  // per unit: its cell; [size] = grid cols
        QVector<int> lastCol;   // per unit: last cell its glyph covers (wide = cell + 1)
        // Cell of the unit at `offset` (one-past-end → grid cols).
        int columnAt(qsizetype offset) const;
        // Last cell covered by the text ending before `endOffset` (exclusive).
        int lastColumnBefore(qsizetype endOffset) const;
        // First text offset whose cell is at or after `col`.
        qsizetype offsetAt(int col) const;
    };
    LineColumns lineColumns(int globalLine) const;
    // Visits each cell of a line as lineText's per-cell path reads it:
    // visit(col, cell, codepoint, combining marks or nullptr), with a blank
    // cell read as a space. lineText and lineColumns both walk through it,
    // so unit i of the one is entry i of the other.
    template <typename Visit> void forEachLineCell(int globalLine, Visit &&visit) const;
    void openFileAtPath(const QString &path);
    // Opens a hyperlink, with an OSC 8 phishing warning (see classifyHyperlink).
    // Takes the span by value (ANTS-5028): the warning dialog runs a nested
    // event loop, and output during it can clear the span cache a caller's
    // reference points into.
    void openHyperlink(UrlSpan span);
    // Asks before a local file named by terminal output goes to its default
    // application, which may run it.
    bool confirmOpenLocalFile(const QString &path);
    // Opens a detected link as a click does: a bare file path through
    // openFileAtPath, every other span through openHyperlink. Ctrl+Click, the
    // context menu's Open Link and URL quick-select all go through here.
    void openUrlSpan(UrlSpan span);
    // ANTS-7882 — the commit hash or roadmap id at `cell`, if any.
    std::optional<terminalref::Reference> referenceAtCell(const CellPos &cell) const;

public:
    // Test-only probes (the *ForTest convention): the cell columns, inclusive,
    // of a line's URL/file-path spans and of every search match on a line.
    std::vector<std::pair<int, int>> urlSpanColumnsForTest(int globalLine) const;
    std::vector<std::pair<int, int>> searchMatchColumnsForTest(int globalLine) const;
    int currentSearchMatchForTest() const { return m_currentMatchIdx; }
    void setSearchSliceCellsForTest(int cells) { m_searchSliceCells = cells; }
    // ANTS-3464 — the output path's damage since the last call, a full repaint
    // as rect(). Issues what is pending first, as the pacer's tick would.
    QRegion takeOutputDamageForTest();
    int cellHeightForTest() const { return m_cellHeight; }
    bool smoothScrollRunningForTest() const { return m_smoothScrollTimer.isActive(); }
    // Where screen row `row`, column `col` is painted.
    QRect cellRectForTest(int row, int col) const {
        return {m_padding + col * m_cellWidth, gridTop() + row * m_cellHeight,
                m_cellWidth, m_cellHeight};
    }
    // Shortens the trigger budget's window, so a test need not wait a second.
    void setTriggerWindowMsForTest(int ms) { m_triggerDispatchBudget.windowMs = ms; }
    int kittyScaleCountForTest() const { return m_kittyScaleCount; }
    qint64 kittyScaledBytesForTest() const {
        qint64 bytes = 0;
        for (const ScaledKittyImage &s : m_scaledKittyImages) bytes += s.image.sizeInBytes();
        return bytes;
    }
    // Sees every write meant for the PTY, and makes hasPty() true without one.
    void setPtyCaptureForTest(std::function<void(const QByteArray &)> capture) {
        m_ptyCaptureForTest = std::move(capture);
    }
    // ANTS-6654 — the mouse-report encoding, pure so it is testable without a
    // PTY. `button` is xterm's base code (0-2, 35 for bare motion, 64-67 for
    // the wheel); sgr picks mode 1006 over the normal CSI M form.
    static QByteArray encodeMouseReport(int button, int col, int row, int mods,
                                        bool press, bool release, bool sgr);
    // The base code for a mouse event, or -1 for a button with none (Back,
    // Forward and other extra buttons).
    static int mouseReportButton(Qt::MouseButton button, Qt::MouseButtons held,
                                 bool press, bool release);
    // Adds `delta` wheel units to `accum` and takes out whole notches (120
    // units each); the sign gives the direction.
    static int takeWheelNotches(int &accum, int delta);
    // ANTS-2119 M2 — OSC 8 phishing classification, split out of openHyperlink so
    // the policy is unit-testable without the modal dialog. Pure: no widget state.
    enum class HyperlinkWarning : quint8 {
        None,                  // benign label + benign destination — open silently
        LabelHostMismatch,     // label looks like host A, URL points to host B
        SuspiciousDestination, // label carries no host, URL host is a punycode/IDN
                               // homograph or a bare non-loopback IP literal
    };
    // Decide whether opening `url` under the visible link text `visibleLabel`
    // warrants a confirmation prompt. Warns on the classic homograph (label host
    // ≠ url host) and, for label-less phishing ("Download" → hostile site), only
    // when the destination itself is objectively suspicious — prompting on every
    // benign descriptive label would be confirmation fatigue that trains
    // click-through.
    static HyperlinkWarning classifyHyperlink(const QString &visibleLabel,
                                              const QString &url);

private:

    // Search
    struct SearchMatch { int globalLine; int col; int length; };
    void showSearchBar();
    void hideSearchBar();
    void applySearchBarStyle();
    void applySearchInputStyle(bool invalid);
    void performSearch();
    void scrollToMatch();
    void searchNext();
    void searchPrev();
    // ANTS-5686 — `dropped` lines left the front of scrollback: every stored
    // match moves up by that many, and one whose line is gone is removed.
    void shiftSearchMatches(int dropped);
    // Moves search matches and bookmarks up by `dropped` lines that left the
    // front of the scrollback, dropping those that were on them.
    void dropFrontLines(qint64 dropped);
    // ANTS-6767 — re-matches lines `firstLine` to the end after output
    // changed them, keeping the current match and never scrolling.
    void rescanSearchFrom(int firstLine);
    // Appends to `out` the matches `re` finds on one line, in column order.
    void appendLineMatches(const QRegularExpression &re, int globalLine,
                           std::vector<SearchMatch> &out);
    // ANTS-5418 — scans one slice of the search, newest lines first, then
    // queues the next slice, so the window repaints and takes input between.
    void continueSearchScan();
    // ANTS-5418 — makes the first match at or below the view's centre current,
    // once every line from there down has been scanned.
    void pickPendingCurrentMatch();
    // ANTS-6494 — the most matches a search keeps. Past it the newest are
    // kept, nearest the screen, and the counter's total reads "N+".
    static constexpr size_t kMaxSearchMatches = 100000;
    // Drops the oldest matches past kMaxSearchMatches and marks the list capped.
    void capSearchMatches();
    void updateSearchCounter();
    bool isCellCurrentMatch(int globalLine, int col) const;

    // Bracketed paste helper — sanitizes text and wraps with mode markers.
    // If the payload is "risky" (multi-line, sudo, pipe-to-shell, control
    // chars) and the confirm-multiline-paste setting is on, this shows a
    // non-modal QDialog and defers the actual paste to its Accept callback.
    // Otherwise pastes immediately.
    // `submitAfter` sends the trailing Enter WITH the paste rather than
    // after this call returns — the risky-payload arm is async, so a
    // caller cannot sequence the Enter itself (ANTS-4456).
    // ANTS-5580 — every paste route (keyboard, context menu, middle-click)
    // goes through this: a clipboard image is saved and its path pasted, a
    // copied image file pastes its path, anything else pastes its text.
    void pasteFromClipboard(QClipboard::Mode mode);
public:
    // `onSent` runs once the paste is sent, and not when the user cancels it.
    void pasteToTerminal(const QByteArray &data, bool submitAfter = false,
                         std::function<void()> onSent = {});
    // Pastes text that Ants put together and the user asked for, without the
    // question about line breaks. Nothing, and false, where the program would
    // take a line break for Enter.
    bool pasteOwnText(const QByteArray &data);
private:
    // Unconditional paste — pasteToTerminal() funnels into this after the
    // (possibly-async) confirmation step.
    void performPaste(const QByteArray &data);
    void submitPaste();   // its Enter
    // ANTS-5029 — the non-modal confirm-before-send dialog shared by a risky
    // paste and an unsigned re-run. Shows `preview` as plain text under
    // `headlineHtml`; `onAccept` runs only on the accept button, never on
    // Cancel.
    void showSendConfirmation(const QString &objectName, const QString &title,
                              const QString &headlineHtml,
                              const QString &preview,
                              const QString &acceptLabel,
                              std::function<void()> onAccept);
    // Classify a payload as risky and, if so, return a reason list for the
    // confirmation dialog headline. Empty list = safe to paste without prompt.
    // The search bar and the scratchpad, placed for the current size.
    void placeOverlays();

    // Enable/disable multi-line paste confirmation (bound from config)
    bool m_confirmDangerousPaste = true;
public:
    void setConfirmDangerousPaste(bool enabled) { m_confirmDangerousPaste = enabled; }
    bool confirmDangerousPaste() const { return m_confirmDangerousPaste; }
    // ANTS-8108 — whether a program may write the clipboard (OSC 52) while
    // this pane has no keyboard focus (bound from config).
    void setBackgroundClipboardWrites(bool allowed) { m_backgroundClipboardWrites = allowed; }
private:
    bool m_backgroundClipboardWrites = false;
    bool m_clipboardBlockTold = false;   // clipboardWriteBlocked sent since the last focus

    // Kitty keyboard protocol encoding
    QByteArray encodeKittyKey(const QKeyEvent *event) const;
    // encodeKey's two halves, split because keyPressEvent runs its local
    // actions (autocomplete, Shift-scrolling) between them.
    QByteArray encodeEarlyKey(const QKeyEvent *event) const;
    QByteArray encodeLegacyKey(const QKeyEvent *event) const;

    // Click-to-move cursor in shell prompt
    void clickToMoveCursor(int col, int row);

    // Bracket matching
    struct BracketPair { int line1; int col1; int line2; int col2; };
    BracketPair findMatchingBracket() const;
    uint32_t getCellCodepoint(int globalLine, int col) const;

    std::unique_ptr<TerminalGrid> m_grid;

    // VtStream owns the Pty + VtParser on m_parseThread. GUI thread
    // talks to it only via queued invokeMethod / batchReady signal.
    QThread *m_parseThread = nullptr;
    VtStream *m_vtStream = nullptr;
    std::function<void(const QByteArray &)> m_ptyCaptureForTest;

    // Cross-thread PTY-write entry point — Qt::QueuedConnection invoke
    // so the PTY master FD is only touched on the worker thread. All
    // keystroke / response-callback / paste call sites route through
    // here. isInput false marks a report the terminal sends by itself (a
    // query reply, focus, the mouse), which screenUsed() does not count.
    void ptyWrite(const QByteArray &data, bool isInput = true);
    bool m_inputSent = false;
    uint64_t m_pushedAtShellStart = 0;  // the grid's scrollbackPushed() then
    // ANTS-5077 — the one ending for a key sent to the shell: clears a stale
    // selection, writes, and copies the key to the other panes in
    // broadcast mode. keyPressEvent sends keys through here only; an IME
    // commit passes a null event.
    void sendKeyData(const QByteArray &data, const QKeyEvent *event);
    // Returns a scrolled-up view to the bottom and drops the new-output
    // marker: typing, the back-to-bottom button and clearing the scrollback.
    void goToBottom();
    // ANTS-6437 — feeds m_modelCommandTracker; see lastModelCommandMs().
    void noteModelCommandKey(const QKeyEvent &event);

    // "Is a PTY available to write to?" — true once startShell() has
    // succeeded. Call sites must guard on this rather than m_vtStream
    // directly so future refactors don't silently break them.
    bool hasPty() const { return m_vtStream != nullptr || m_ptyCaptureForTest; }

    // Child-PID accessor. The Pty lives on the worker thread and DOES
    // rewrite this: Pty::onReadReady clears it when the child is reaped
    // at EOF. ANTS-4456 made the member atomic, which is what makes the
    // cross-thread read safe — the previous justification here, that the
    // PID never changes after forkpty(), was simply false. Callers still
    // get a value that can go stale between the read and the use; both
    // current callers only open /proc/<pid>, which fails harmlessly when
    // it has.
    pid_t ptyChildPid() const;

    QFont m_font;
    QFont m_fontBold;
    QFont m_fontItalic;
    QFont m_fontBoldItalic;
    // ANTS-1207 — overlay/badge font variants cached so paintEvent
    // doesn't construct a fresh QFont per frame. All four are
    // recomputed in updateFontMetrics() alongside the styled
    // variants. No-op when their respective overlays aren't visible
    // (badge text empty, no command-mark labels, no quick-select
    // active, perf overlay off).
    QFont m_badgeFont;          // 4× pt-size, bold — watermark
    QFont m_smallFont;          // pt-size - 2, min 7 — cmd marks
    QFont m_quickSelectFont;    // pt-size - 1, min 8, bold — URL nav
    QFont m_perfFont;           // 9pt — perf overlay
    // ANTS-3460 — QFontMetrics for the overlay fonts, cached beside the
    // fonts (ANTS-1207 cached the fonts but paintEvent still built a fresh
    // QFontMetrics per frame). Rebuilt in updateFontMetrics() in lockstep,
    // so the sticky-header / IME / URL-quick-select / perf overlays reuse
    // them instead of constructing per frame. Placeholder-initialised from
    // a default QFont (QFontMetrics has no default ctor); the constructor's
    // updateFontMetrics() call assigns the real values before the first paint.
    QFontMetrics m_fontMetrics{QFont()};             // base font (m_font)
    QFontMetrics m_smallFontMetrics{QFont()};        // command marks
    QFontMetrics m_quickSelectFontMetrics{QFont()};  // URL quick-select labels
    QFontMetrics m_perfFontMetrics{QFont()};         // perf overlay
    int m_cellWidth = 0;
    int m_cellHeight = 0;
    int m_fontAscent = 0;
    // Cached on font change so the per-cell underline path in paintEvent
    // doesn't rebuild QFontMetrics for every drawn cell — the 0.7.7 perf
    // pass measured this as a hot allocator on TUI apps that underline
    // every cell (Claude Code's SGR 4 pattern).
    int m_fontUnderlinePos = 1;
    int m_fontLineWidth = 1;
    int m_padding = 4;

    // Cursor blink
    QTimer m_cursorTimer;
    bool m_cursorBlinkOn = true;
    bool m_hasFocus = true;

    // Scrollback viewing
    int m_scrollOffset = 0;  // raw lines below the view
    FoldedView currentView() const;
    bool screenHasFoldedRows() const;
    void scrollByRows(int delta);
    void revealLine(int line);

    // Frozen-view snapshot (0.6.33, user spec 2026-04-18). When the
    // user scrolls up (m_scrollOffset transitions 0 → >0), the current
    // screen rows are captured into m_frozenScreenRows + the
    // combining-char side-map into m_frozenScreenCombining. While the
    // snapshot is populated, cellAtGlobal / combiningAt read screen
    // rows from the snapshot instead of the live grid — so incoming
    // PTY output cannot change what the user sees. When
    // m_scrollOffset returns to 0 (or resize / alt-screen / RIS
    // events invalidate the snapshot), the snapshot is cleared and
    // live reads resume. Shape mirrors TerminalGrid's screen-row
    // storage so the intercept is a trivial index lookup.
    std::vector<std::vector<Cell>> m_frozenScreenRows;
    std::vector<std::unordered_map<int, std::vector<uint32_t>>>
        m_frozenScreenCombining;
    std::vector<std::vector<HyperlinkSpan>> m_frozenScreenHyperlinks;
    // ANTS-1148 — cursor position snapshot. Captured alongside
    // m_frozenScreenRows by captureScreenSnapshot(); read by
    // effectiveCursorRow() / Col() accessors below from paintEvent
    // and blinkCursor when the snapshot is populated. Other cursor
    // readers (keyPress / IME / click / etc.) intentionally bypass
    // the accessors — they want the live typing position.
    int m_frozenCursorRow = 0;
    int m_frozenCursorCol = 0;
    // The grid's scrollbackPushed() at the capture, filled with it.
    uint64_t m_frozenPushed = 0;
    void captureScreenSnapshot();
    // The snapshot row that screen row `screenRow` shows; past its end when the
    // row is read live.
    std::size_t frozenRowFor(int screenRow) const;
    void clearScreenSnapshot();
    int effectiveCursorRow() const { return m_frozenScreenRows.empty() ? m_grid->cursorRow() : m_frozenCursorRow; }
    int effectiveCursorCol() const { return m_frozenScreenRows.empty() ? m_grid->cursorCol() : m_frozenCursorCol; }

    // Theme cursor color
    QColor m_cursorColor{0x89, 0xB4, 0xFA};

    // Track last title to avoid redundant signals
    QString m_lastTitle;

    // Selection (in global line coordinates)
    bool m_selecting = false;
    bool m_hasSelection = false;
    CellPos m_selStart;
    CellPos m_selEnd;
    // ANTS-5791 — the last whole-selection text, so a copy right after the
    // select (which already built it for the primary selection) does not
    // build it again. Valid only while the grid's contentRevision and the
    // selection's ends and shape are what they were when it was built.
    struct SelectionTextCache {
        bool     valid = false;
        uint64_t revision = 0;
        CellPos  start, end;
        bool     rect = false;
        QString  text;
    };
    mutable SelectionTextCache m_selTextCache;

    // Selection highlight color
    QColor m_selectionBg{0x89, 0xB4, 0xFA};
    QColor m_selectionFg{0x1E, 0x1E, 0x2E};

    // Auto-copy on select
    bool m_autoCopyOnSelect = true;

    // URL detection
    QColor m_urlColor{0x89, 0xB4, 0xFA};

    // Search bar
    QWidget *m_searchBar = nullptr;
    QLineEdit *m_searchInput = nullptr;
    QLabel *m_searchLabel = nullptr;
    QPushButton *m_searchRegexBtn = nullptr;
    QPushButton *m_searchCaseBtn = nullptr;
    QPushButton *m_searchWordBtn = nullptr;
    bool m_searchVisible = false;
    bool m_searchRegexMode = false;
    // ANTS-3456 — resizeEvent's settle window, and whether a resize arrived
    // inside it and still waits to be applied.
    QTimer m_resizeSettle;
    bool m_resizePending = false;
    // ANTS-2000 — performSearch() regex-scans every scrollback line (50k by
    // default, 1M at the cap). Wired straight to textChanged it ran once per
    // KEYSTROKE, so typing into the search box froze the window for seconds.
    // Coalesce the bursts; an explicit action (Enter, the regex toggle)
    // still searches at once.
    QTimer m_searchDebounce;
    bool m_searchCaseSensitive = false;
    bool m_searchWholeWord = false;
    bool m_searchPatternInvalid = false;
    QString m_searchText;
    // ANTS-6767 — the last valid search's pattern; empty while none is active.
    std::optional<QRegularExpression> m_searchRe;
    std::vector<SearchMatch> m_searchMatches;
    bool m_searchMatchesCapped = false;  // ANTS-6494
    // ANTS-5418 — a search scans at most this many cells per slice (about
    // 10 ms at the 180M cells/s bench_widget_search measured on 2026-11-21),
    // then yields to the event loop.
    int m_searchSliceCells = 2'000'000;
    // The next global line the search scans, counting down; -1 once done.
    int m_searchScanNext = -1;
    // True until the search has chosen its first current match.
    bool m_searchPickPending = false;
    QTimer m_searchScanTimer;
    int m_currentMatchIdx = -1;
    QColor m_searchHighlightBg{0xF9, 0xE2, 0xAF};
    QColor m_searchHighlightFg{0x1E, 0x1E, 0x2E};
    QColor m_searchCurrentBg{0xFA, 0xB3, 0x87};
    QColor m_searchCurrentFg{0x1E, 0x1E, 0x2E};

    // Bracket matching (cached)
    mutable BracketPair m_cachedBracket{-1, -1, -1, -1};
    mutable int m_cachedBracketCursorRow = -1;
    mutable int m_cachedBracketCursorCol = -1;
    mutable uint64_t m_cachedBracketPushed = ~uint64_t(0);
    QColor m_bracketHighlightBg{0x58, 0x5B, 0x70};

    // Session logging
    bool m_loggingEnabled = false;
    std::unique_ptr<QFile> m_logFile;
    // Set once a log filled up or could not be written: logging then stays off
    // until it is switched off and on, however often the settings are applied.
    bool m_logStopped = false;
    void stopLogging(const QString &message);
    qint64 m_logBytes = 0;   // ANTS-6493 — bytes in m_logFile, for the 1 GB cap
    QTimer m_logFlushTimer;  // ANTS-7330 — flushes the log a second after a write

    // Idle notification (detect when long-running command finishes)
    QTimer m_idleTimer;
    QElapsedTimer m_lastOutputTime;
    QElapsedTimer m_commandStartTime;
    bool m_hadRecentOutput = false;
    bool m_notifiedIdle = true; // start as true so we don't notify on first prompt

    // Editor command for file path clicking
    QString m_editorCommand;

    // Image paste auto-save directory
    QString m_imagePasteDir;

    // Synchronized output buffering
    bool m_syncOutputActive = false;
    QTimer m_syncTimer;  // safety timeout for stuck sync mode

    // Last mouse cell for SGR reporting
    CellPos m_lastMouseCell;

    // Terminal recording (asciicast v2)
    bool m_recording = false;
    std::unique_ptr<QFile> m_recordFile;
    QElapsedTimer m_recordTimer;
    // ANTS-5078 — carries a UTF-8 sequence split across two batches.
    QStringDecoder m_recordDecoder{QStringDecoder::Utf8};

    // Line bookmarks
    std::vector<int> m_bookmarks; // global line numbers

    // Opacity factor for the terminal-area fillRect paint (0.0-1.0).
    // Driven by the `opacity` config key through setBackgroundOpacity.
    // It affects only the terminal's own fillRect, not Qt's whole-window
    // setWindowOpacity (the window chrome stays solid).
    double m_backgroundOpacity = 1.0;

    // Claude Code permission detection
    QTimer m_claudeDetectTimer;
    QString m_lastDetectedRule;
    // Debounce counter for the "footer went off screen" retraction path.
    // Claude Code v2.1+ repaints its TUI several times per second while
    // a prompt is live; individual repaints can transiently push the
    // footer out of the 12-line lookback window, making one scan miss
    // even though the prompt is still on screen. Requiring N
    // consecutive misses before retracting the "Add to allowlist"
    // button eliminates the flicker without adding noticeable latency
    // to a real dismiss (N * 300 ms poll ≈ 900 ms — the button persists
    // ~1s past the approve/decline, well below the user's frustration
    // threshold). 0 means "footer visible last scan." The question
    // detector's m_claudeQuestionMissedCount uses the same N.
    static constexpr int kMissedScansToRetract = 3;
    int m_claudePermissionMissedCount = 0;
    // ANTS-1858 — sticky-state + debounce for the AskUserQuestion /
    // selection-prompt detector (mirrors the permission-footer debounce
    // above). Separate from m_lastDetectedRule because a question has no
    // allowlist rule.
    bool m_claudeQuestionActive = false;
    int m_claudeQuestionMissedCount = 0;
    // ANTS-7917 — lit by a hook and not yet seen on screen: only a hook or
    // clearClaudeQuestionPrompt ends it, so a footer the scan cannot read
    // never switches it off.
    bool m_claudeQuestionHookHeld = false;
    void checkForClaudePermissionPrompt();

    // Broadcast callback
    BroadcastCallback m_broadcastCallback;

    // Highlight rules
    std::vector<HighlightRule> m_highlightRules;

    // Paint-loop span caches (avoid per-frame regex matching)
    struct PaintHighlightSpan { int start = 0; int end = 0; QColor fg; QColor bg; };
    mutable std::unordered_map<int, std::vector<UrlSpan>> m_urlSpanCache;
    mutable std::unordered_map<int, std::vector<PaintHighlightSpan>> m_hlSpanCache;
    mutable bool m_spanCacheDirty = true;
    // ANTS-6492 — paintEvent clears both caches past this many lines. Far
    // above one screen, so a normal frame never hits it; scrolling through
    // history adds an entry per line viewed and nothing else removes them.
    static constexpr size_t kMaxSpanCacheLines = 8192;
    // ANTS-1134 — track the monotonic scrollback-push count so the
    // span caches can drop stale entries whose globalLine key now
    // refers to a different historical line. Without this, URL +
    // highlight spans could paint at the wrong column ranges on
    // scrolled-back lines after high-throughput output.
    mutable uint64_t m_lastScrollbackPushed = 0;
    // ANTS-3452 — scrollback size at the last cache invalidation. Lets
    // invalidateSpanCaches() tell a pure append (no ring eviction:
    // newSize == oldSize + pushDelta) from an eviction/reflow, so the
    // common append case erases only the small transitional key band
    // and preserves the immutable scrollback entries instead of a
    // wholesale clear() that re-runs detectUrls over the whole viewport
    // every streaming frame. Any discrepancy in the equality falls back
    // to the wholesale clear, so it is self-correcting.
    mutable int m_lastScrollbackSize = 0;
    // Drops stale span-cache entries, and also clears every screen row's
    // dirty flag in the grid (clearAllScreenDirty): a call anywhere but
    // paintEvent loses the dirty rows the next paint needs. Elsewhere, set
    // m_spanCacheDirty and let paintEvent call this.
    void invalidateSpanCaches() const;

    // ANTS-3451 — output-driven repaint pacing. onVtBatch used to call
    // update() once per VT batch; under streaming that is a full-screen
    // repaint per ~16 KB of output, saturating the event loop so queued
    // keystrokes stall (the user-reported typing freeze). scheduleCoalescedUpdate()
    // caps output repaints to ~60 fps: the first batch paints immediately
    // and arms the pacer; further batches within the window fold into one
    // deferred paint; pacing stops when output settles. User-interaction
    // repaints (blink, scroll, resize, selection) keep calling update()
    // directly so they stay immediate.
    QTimer m_paintPacer;
    QTimer m_programStatusPacer;   // ANTS-8107
    bool m_coalescedUpdatePending = false;
    // ANTS-3464 — the output path's repaint. harvestOutputDamage() collects
    // the rows a batch changed; issueOutputDamage() is what
    // scheduleCoalescedUpdate and the pacer call in place of update().
    // Contract: docs/specs/ANTS-3464-output-damage-rows.md.
    void harvestOutputDamage(bool scrolled, bool snapshotShown, bool selectionCleared);
    void issueOutputDamage();
    QRect rowBand(int row) const;
    QRegion m_outputDamage;
    bool m_outputDamageFull = false;
    QRegion m_outputDamageIssued;  // since the last takeOutputDamageForTest
    // What the last harvest saw, so the next can tell what changed.
    int m_damageCursorRow = -1;
    bool m_damageFolded = false;
    bool m_damageCursorVisible = true;
    CursorShape m_damageCursorShape = CursorShape::BlinkBlock;
    // ANTS-7957 — what paintInlineImages draws, per image. An unchanged list
    // needs no repaint of its own: a dirty row's band redraws the part of the
    // image over it.
    struct ImageMark {
        qint64 imageKey = 0;   // QImage::cacheKey
        int row = 0, col = 0, width = 0, height = 0;
        bool pixelSized = false;
        bool operator==(const ImageMark &) const = default;
    };
    std::vector<ImageMark> m_damageImages;
    uint64_t m_damageKittyGeneration = 0;  // ANTS-7203
    // The newest prompt region as the last harvest saw it; a change to any
    // field repaints everything (F7).
    struct PromptMark {
        size_t regionCount = 0;
        quint64 id = 0;
        int endLine = 0;
        qint64 commandEndMs = 0;
        int exitCode = 0;
        bool hasOutput = false;
        int outputStartLine = 0;
        bool operator==(const PromptMark &) const = default;
    };
    PromptMark m_damagePromptMark;
    BracketPair m_paintedBracket{-1, -1, -1, -1};  // written by paintEvent
    void scheduleCoalescedUpdate();

    // ANTS-3453 — shaped-run cache. Supersedes the ANTS-1149 single-layout
    // reuse (one m_paintLayout re-shaped per run every frame): the HarfBuzz
    // shape pass, not the impl-alloc, was the dominant per-frame cost behind
    // the multi-second typing freeze. The cache keys shaped layouts by (run
    // text, font variant) so an unchanged run is drawn straight from a cached
    // layout with no re-shape. Cleared on font change (updateFontMetrics).
    mutable ShapedRunCache m_shapedRunCache;

    // ANTS-1779 — paint-cycle run buffers hoisted to members. Pre-fix
    // code declared `std::vector<TextRun> runs` (each TextRun owning a
    // nested std::vector<char32_t>) inside the per-row paint loop, so
    // every row of every frame reallocated the run vector plus a fresh
    // codepoints vector per run. Hoisting the run list and a flat
    // codepoints arena to members (cleared per row, capacity retained)
    // reuses the allocation across rows and frames.
    struct PaintTextRun {
        int startCol = 0;
        int cpStart = 0;   // offset into m_paintCps
        int cpLen = 0;
        QColor fg;
        QColor bg;
        bool bold = false;
        bool italic = false;
        bool underline = false;
        bool strikethrough = false;
        bool isUrl = false;
    };
    mutable std::vector<PaintTextRun> m_paintRuns;
    mutable std::vector<char32_t> m_paintCps;
    // Per-run text buffer for the shaped-run cache lookup; reused across
    // runs and frames.
    QString m_paintRunText;
    // ANTS-3457 — per-row search-match column spans, precomputed once per
    // row (one std::lower_bound into m_searchMatches) instead of a per-cell
    // probe. Same reuse pattern as m_paintRuns: cleared per row, capacity
    // retained. Each pair is a half-open [startCol, endCol) match range.
    mutable std::vector<std::pair<int,int>> m_paintSearchSpans;
    // ANTS-7203 — this row's Kitty Unicode placeholder cells, as runs of
    // adjacent cells showing one image row: `count` cells from view column
    // `startCol`, which are columns `col`.. of box row `row`. Reused like
    // m_paintRuns.
    struct PlaceholderRun {
        int startCol = 0;
        int count = 0;
        uint32_t imageId = 0;
        uint32_t placementId = 0;
        int row = 0;
        int col = 0;
    };
    std::vector<PlaceholderRun> m_placeholderRuns;
    // Kitty images scaled to the size placeholder cells draw them at.
    struct ScaledKittyImage {
        uint32_t id = 0;
        qint64 cacheKey = 0;
        QSize size;
        QImage image;
        quint64 lastFrame = 0;   // ANTS-7381 — the paint that last drew it
    };
    std::vector<ScaledKittyImage> m_scaledKittyImages;
    quint64 m_paintFrame = 0;     // ANTS-7381 — counts paintEvent calls
    int m_kittyScaleCount = 0;    // scaled copies made (kittyScaleCountForTest)
    void paintPlaceholderRuns(QPainter &p, int px_y);
    const QImage &scaledKittyImage(uint32_t id, const QImage &source, QSize size);

    // ANTS-6179 — paintEvent's split. PaintFrame holds the values computed
    // once per frame; paintRow draws one view row; each paint* overlay
    // helper returns at once when its overlay is off.
    struct PaintFrame {
        explicit PaintFrame(FoldedView layout) : view(std::move(layout)) {}
        int rows = 0;
        int cols = 0;
        int scrollbackSize = 0;
        FoldedView view;
        QColor defaultBg;
        int effectiveAlpha = 255;   // terminal-area alpha from the Opacity setting
        BracketPair bracket{-1, -1, -1, -1};
        bool hasSelection = false;
        OrderedSelection selection;
    };
    const std::vector<PaintHighlightSpan> &highlightSpansForLine(int globalLine) const;
    void paintBackgroundImage(QPainter &p) const;
    void paintBadge(QPainter &p) const;
    void paintRow(QPainter &p, const PaintFrame &f, int vr);
    void paintCellDecorations(QPainter &p, const Cell &c, const QColor &fg,
                              int px_x, int px_y, bool isHoveredUrl) const;
    void drawTextRuns(QPainter &p, int px_y);
    const QFont &fontFor(bool bold, bool italic) const {
        if (bold) return italic ? m_fontBoldItalic : m_fontBold;
        return italic ? m_fontItalic : m_font;
    }
    void paintBookmarkMarkers(QPainter &p, const PaintFrame &f) const;
    void paintPromptChrome(QPainter &p, const PaintFrame &f) const;
    void paintFoldIndicator(QPainter &p, const FoldedView &view, const PromptRegion &pr,
                            int regionIndex, int py, int right) const;
    void paintInlineImages(QPainter &p, const PaintFrame &f) const;
    void paintCursor(QPainter &p, const PaintFrame &f) const;
    // The cell under the painted cursor, and that cell's width in pixels: a
    // double-width character spans two columns.
    const Cell &cursorCell() const;
    int cursorWidth() const;
    void paintSuggestionGhost(QPainter &p, const PaintFrame &f) const;
    void paintPreedit(QPainter &p, const PaintFrame &f) const;
    void paintNewOutputMarker(QPainter &p, const PaintFrame &f) const;
    void paintQuickSelect(QPainter &p, const PaintFrame &f) const;
    void paintStickyHeader(QPainter &p, const PaintFrame &f) const;
    void paintPerfOverlay(QPainter &p, const PaintFrame &f);
    void paintCommandMarkGutter(QPainter &p, const PaintFrame &f) const;
    void paintProgressStrip(QPainter &p) const;

    // Trigger rules
    std::vector<TriggerRule> m_triggerRules;
    bool m_hasInstantDispatchRule = false;  // ANTS-7330 — set by setTriggerRules
    void checkTriggers(const QByteArray &data);
    // A dispatch rule's matched hit, under the dispatch budget (ANTS-5079):
    // run_script → triggerRunScript with the matched text, else triggerFired.
    void dispatchTrigger(const TriggerRule &rule, const QRegularExpressionMatch &m);
    // 0.6.13 — grid-mutation trigger dispatch. Called by the TerminalGrid
    // line-completion callback once per newline, passing the screen row
    // that the cursor was leaving. Runs `highlight_line`, `highlight_text`,
    // and `make_hyperlink` rules against the finalized line text and applies
    // attr / hyperlink mutations directly to the grid row.
    void onGridLineCompleted(int screenRow);

    EventBudget m_commandFinishedBudget;
    bool m_rememberCommands = false;
    QString failureTail() const;
    quint64 m_historyRegionId = 0;
    CommandLedger::Entry m_pendingCommand{};
    EventBudget m_triggerDispatchBudget;

    // ANTS-4272 — plugin I/O events (docs/specs/ANTS-4272-plugin-io-events.md).
    bool pluginWants(PluginEvent e) const;
    void onGridPromptMarker(char marker, int exitCode);
    std::function<bool(PluginEvent)> m_pluginEventFilter;
    PluginOutputCoalescer m_pluginOutput;
    QTimer *m_pluginOutputTimer = nullptr;
    PluginLineJoiner m_pluginLineJoiner;
    EventBudget m_pluginLineBudget;
    EventBudget m_pluginPromptBudget;
    EventBudget m_pluginKeyBudget;

    // ANTS-1078 — coalesced screen-reader change notification. Connected
    // to the (throttled) outputReceived signal; emits one caret event
    // per call, and only when an assistive technology is active.
    // Q_INVOKABLE so the INV-9 feature test can drive it by name.
    Q_INVOKABLE void notifyAccessibilityChanged();
    // ANTS-1078 internal helpers — compose viewport text + offset mapping.
    int a11yLastNonBlankCol(int globalLine) const;
    // Not a11y-only: selectedText() (clipboard copy) builds its lines with it.
    QString composeCols(int globalLine, int beginCol, int endCol) const;
    // True when the grid soft-wrapped this row onto the next one.
    bool rowWrapped(int globalLine) const;
    QStringList a11yViewportLines(const FoldedView &view) const;

    // ANTS-1780 — IME pre-edit (composition) text. Held between
    // inputMethodEvent updates so paintEvent can render in-progress
    // CJK / dead-key composition inline at the cursor. Empty when not
    // composing; cleared on commit.
    QString m_preeditString;

    // Autocomplete / history suggestions
    QStringList m_historyEntries;
    QString m_currentSuggestion;
    // ANTS-7330 — the whole entry m_lastSuggestionInput matched. Stale while
    // that input is under two characters, so updateSuggestion ignores it then.
    QString m_suggestionMatch;
    bool m_historyRequested = false;  // loadHistory's worker has started
    // ANTS-3455 — last input line updateSuggestion() computed against.
    // The suggestion is a pure function of the trimmed input line, so
    // when the line is unchanged since the last call the O(history)
    // linear scan can be skipped (it fires on every VT batch otherwise).
    QString m_lastSuggestionInput;
    void loadHistory();
    void updateSuggestion();

    // Visual bell
    bool m_visualBellEnabled = true;
    bool m_bellFlashActive = false;
    QTimer m_bellFlashTimer;
    void triggerVisualBell();

    // Background image
    QImage m_backgroundImage;
    QString m_backgroundImagePath;

    // Performance overlay
    bool m_showPerfOverlay = false;
    QElapsedTimer m_perfFrameTimer;
    int m_perfFrameCount = 0;
    double m_perfFps = 0.0;

    // Scrollbar
    QScrollBar *m_scrollBar = nullptr;
    void updateScrollBar();
    void positionScrollBar();
    // Puts global line `line` at the top of the view, clamped to the
    // scrollback; moves the scroll bar with it and repaints.
    void scrollToGlobalLine(int line);

    // Smooth scrolling
    double m_smoothScrollTarget = 0.0;
    double m_smoothScrollCurrent = 0.0;
    // ANTS-6654 — wheel units not yet reported to a mouse-reporting app.
    QPoint m_wheelReportAccum;
    QTimer m_smoothScrollTimer;
    void smoothScrollStep();
    // Drops a glide still running, so a jump stays where it went.
    void stopSmoothScroll();
    // Resizes the grid and moves the bookmarks and the selection with it.
    void resizeGrid(int rows, int cols);

    // Selection auto-scroll (drag past edge)
    QTimer m_selectionScrollTimer;
    int m_selectionScrollDirection = 0; // 1=up (older), 0=none, -1=down (newer)
    QPoint m_lastMousePos;

    // Triple-click
    QElapsedTimer m_lastClickTime;
    CellPos m_lastClickCell;
    int m_clickCount = 0;

    // URL hover
    int m_hoverGlobalLine = -1;
    int m_hoverCol = -1;

    // Scroll-to-bottom button
    QPushButton *m_scrollToBottomBtn = nullptr;
    // ANTS-1330 — prompt-jump chips (previous/next prompt): mouse
    // companions to the Ctrl+Shift+Up/Down keyboard nav. Themed by
    // styleScrollToBottomButton, positioned/toggled by
    // updateScrollToBottomButton, and click-wired to navigatePrompt(-1)/(1).
    QPushButton *m_promptPrevBtn = nullptr;
    QPushButton *m_promptNextBtn = nullptr;
    void updateScrollToBottomButton();
    // ANTS-1331 — prompts in Claude Code. In its full-screen view the screen
    // holds no scrollback, so its own transcript view does the jumping.
    bool claudeTranscriptShown() const;
    void navigateClaudeTranscript(int direction);
    bool claudePromptAt(int globalLine) const;
    int claudePromptAbove(int line, int stop) const;
    QDeadlineTimer m_transcriptOpening{0};  // running while Ctrl+O takes effect
    // ANTS-1984 — theme the floating scroll-to-bottom chip from the active
    // palette (it hard-coded its rgba colours before, ignoring the theme).
    void styleScrollToBottomButton(const QColor &bg, const QColor &fg,
                                   const QColor &accent, const QColor &border);

    // New output marker (line number when user scrolled up and new output arrived)
    int m_newOutputMarkerLine = -1;

    // URL quick-select mode
    bool m_urlQuickSelectActive = false;
    // isLink: the label is a detected link (a UrlSpan), not a SHA, IP or email
    // match, which is copied instead.
    struct QuickSelectLabel { int globalLine = 0; int startCol = 0; int endCol = 0; QString matchText; QString label; bool isFilePath = false; bool isOsc8 = false; bool isLink = false; QString visible = {}; };
    std::vector<QuickSelectLabel> m_quickSelectLabels;
    QString m_quickSelectInput;

    // Cursor glow. It reaches kCursorGlowPx outside the cursor's cell:
    // paintCursor draws that far, harvestOutputDamage and blinkCursor repaint it.
    QColor m_cursorGlowColor;
    static constexpr int kCursorGlowPx = 4;

    // Rectangular (column/block) selection
    bool m_rectSelection = false;

    // Command-mark gutter (0.6.41). See the setter's docblock for rationale.
    bool m_showCommandMarks = true;

    // Badge text (large watermark in background)
    QString m_badgeText;

    // Scratchpad overlay
    QWidget *m_scratchpad = nullptr;
};
