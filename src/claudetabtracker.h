// Tracks what Claude Code is doing in every tab at once.

#pragma once

#include "claudebgtasks.h"
#include "claudeintegration.h"

#include <QObject>
#include <QTimer>
#include <QFileSystemWatcher>
#include <QHash>
#include <QSet>

#include <memory>
#include <sys/types.h>

// Tracks Claude Code state for N shells concurrently.
//
// The singleton ClaudeIntegration describes *one* shell at a time (the
// active tab's) and re-targets on tab switch — so its m_state always
// reflects whichever tab is focused. That's enough for the bottom
// status bar, but a user running Claude in three tabs gets no glyph on
// the inactive two. This class fills the gap: one entry per shell,
// each with its own poll counter and transcript path (one poll timer
// and one QFileSystemWatcher serve them all), emitting
// shellStateChanged(shellPid) whenever a shell's Claude state
// transitions.
//
// Key is shell PID (not tab index) because tab indices shift under
// reorder / close while a shell PID is stable for the shell's lifetime.
// Callers map shellPid → tabIndex on demand.
//
// Pool resource profile: one QFileSystemWatcher path per active Claude
// session. Inotify cost is ~1 KB kernel memory per path; a user would
// need hundreds of tabs before this mattered.
class ClaudeTabTracker : public QObject {
    Q_OBJECT

public:
    struct ShellState {
        ClaudeState state = ClaudeState::NotRunning;
        QString tool;              // non-empty only when state == ToolUse
        bool planMode = false;
        // Overrides the transcript-derived state with AwaitingInput when
        // true. Set by markShellAwaitingInput on PermissionRequest hook,
        // cleared when the user resolves the prompt. Underlying state
        // preserved so reverting keeps context.
        bool awaitingInput = false;
        // Normalized permission-prompt rule text for the pending prompt,
        // retained alongside awaitingInput so a tab switch can re-paint the
        // bottom-bar buttons for a backgrounded tab (ANTS-1851).
        // Set when awaitingInput goes true, cleared when it goes false.
        QString awaitingRule;
        // /audit skill in flight, derived from the most recent user
        // message in the transcript tail. Spans many tool-use turns —
        // surfaced both on the per-tab dot (Auditing glyph) and on the
        // bottom status-bar label.
        bool auditing = false;
        // ANTS-1735 §2.4 — epoch-ms when this shell's state last
        // *entered* `Idle`. Re-stamped on every transition into Idle so
        // each turn boundary reopens the "composer is empty" window
        // (composerEmpty == lastUserKeystrokeMs < idleSinceMs).
        // Initial 0 with TerminalWidget::lastUserKeystrokeMs() default
        // -1 makes a fresh post-turn composer read empty.
        qint64 idleSinceMs = 0;
        // ANTS-5747 — this shell's latest context reading, from its own
        // transcript parses: tokens (-1 when none seen yet) and whether
        // they include ClaudeIntegration's estimate. A tab switch seeds
        // the status-bar meter from it, so the meter shows at once.
        qint64 contextTokens = -1;
        bool contextEstimated = false;
        // ANTS-5773 § 2.3 — pending background tasks by kind, for this
        // tab's Claude process, from its own transcript.
        int backgroundShells = 0;
        int backgroundAgents = 0;
        int backgroundMonitors = 0;
        qint64 claudeStartMs = 0;   // processStartTimeMs of the tab's Claude; 0 = unknown
    };

    explicit ClaudeTabTracker(QObject *parent = nullptr);
    ~ClaudeTabTracker() override;

    // Start tracking a shell. shellPid <= 0 is a no-op. Idempotent — a
    // second call with the same pid refreshes state without creating a
    // duplicate entry.
    void trackShell(pid_t shellPid);
    void untrackShell(pid_t shellPid);

    // Flag a shell as awaiting user input (permission prompt active).
    // Overlaid on top of whatever state the transcript parser derives.
    // `rule` is the normalized prompt text, retained while awaiting so a
    // tab switch can rebuild the prompt UI (ANTS-1851); ignored (and
    // cleared) when awaiting is false.
    void markShellAwaitingInput(pid_t shellPid, bool awaiting,
                                const QString &rule = {});

    // Read per-shell state. Default-constructed (NotRunning) for
    // untracked PIDs.
    ShellState shellState(pid_t shellPid) const;

    // Reverse-lookup: which shell PID owns the Claude session with this
    // session_id? Session id comes from the JSONL transcript filename
    // (the basename minus the .jsonl extension) — Claude Code writes
    // `~/.claude/projects/<project>/<session-uuid>.jsonl`. Returns 0 if
    // no tracked shell owns that session. Used by the PermissionRequest
    // hook handler to flag the right tab.
    pid_t shellForSessionId(const QString &sessionId) const;

    // The transcript bound to this shell's Claude session; empty when none
    // or untracked (ANTS-5773 § 2.3).
    QString transcriptPath(pid_t shellPid) const;

    // The Claude Code process under this shell; 0 when none or untracked
    // (ANTS-7883).
    pid_t claudePid(pid_t shellPid) const;

    // The transcript and process identity bound together by the tracker.
    struct SessionFacts {
        pid_t shellPid = 0;
        pid_t claudePid = 0;
        QString sessionId;
        QString transcriptPath;
        qulonglong startTicks = 0;
        bool operator==(const SessionFacts &) const = default;
    };
    SessionFacts sessionFacts(pid_t shellPid) const;

    // ANTS-7918 — record Claude Code's own "waiting" status for this shell
    // (ClaudeIntegration::sessionWaiting); emits claudeWaitingChanged when it
    // changes. An unreadable status (nullopt) changes nothing. Called by the
    // poll; public so a test can drive it.
    void noteSessionWaiting(pid_t shellPid, std::optional<bool> waiting);

    // Number of currently tracked shells (for tests + introspection).
    int trackedCount() const { return m_shells.size(); }

    // Test-seam: force a transcript re-parse for a shell. In production
    // the watcher + poll path drives parses; tests inject a synthetic
    // transcript via the second argument to bypass proc-walking. If
    // transcriptPath is empty the tracker re-parses whatever path was
    // already stored (production path — e.g. after an atomic rewrite
    // where the watcher needs a nudge).
    void forceRefreshForTest(pid_t shellPid, const QString &transcriptPath = {});

signals:
    void shellUntracked(pid_t shellPid);
    void claudePidChanged(pid_t shellPid);
    // Emitted whenever a tracked shell's state changes. maybeEmit names
    // the fields that trigger it. Callers look up shellState(pid) for the
    // new value.
    void shellStateChanged(pid_t shellPid);
    // ANTS-7918 — this shell's Claude started (true) or stopped (false)
    // waiting on the user, by its own status file.
    void claudeWaitingChanged(pid_t shellPid, bool waiting);

private slots:
    void pollAllShells();

private:
    struct ShellEntry {
        pid_t shellPid = 0;
        pid_t claudePid = 0;
        qulonglong startTicks = 0;
        int   orphanScanCountdown = 0;   // ANTS-5089 — see detectClaudeChild
        ClaudeIntegration::TranscriptLookupGate lookupGate;   // ANTS-7343
        QString transcriptPath;
        ShellState state;
        // ANTS-5773, ANTS-7317 — the background-task walk of this shell's
        // transcript, shared with every tracker bound to it; see acquireBgWalk.
        std::shared_ptr<ClaudeTranscript::WalkState<ClaudeBgTaskAccum>> bg;
        bool sessionWaiting = false;   // ANTS-7918 — the last status known
    };

    // `procCache` is the poll's /proc map; see findClaudeChildPid.
    void detectClaudeChild(ShellEntry &entry,
                           std::optional<ClaudeIntegration::ProcChildren> &procCache);
    // Watch `path` as this shell's transcript and read its tail.
    void bindTranscript(ShellEntry &entry, const QString &path);
    // Read the transcript's tail into the shell's state, and with
    // withBackground fold its background tasks too.
    void reparseTranscript(pid_t shellPid, bool withBackground = true);
    // ANTS-5773 § 2.3 — fold what the transcript appended into the shell's
    // background walk and store the pending counts.
    static void foldBackground(ShellEntry &entry);
    // Take the shared walk for the shell's bound transcript into the entry.
    static ClaudeTranscript::WalkState<ClaudeBgTaskAccum> &acquireBgWalk(ShellEntry &entry);
    void foldPendingBackground();
    // ANTS-5773 — store the pending counts from a task list.
    static void setBackgroundCounts(ShellEntry &entry,
                                    const QList<ClaudeBackgroundTask> &tasks);
    static void resetBackground(ShellEntry &entry);
    void releaseWatch(const QString &path);
    void maybeEmit(pid_t shellPid, const ShellState &before);

    QHash<pid_t, ShellEntry> m_shells;
    QTimer m_pollTimer;
    QFileSystemWatcher m_watcher;
    // Reverse map: transcript path → owning shell pid, so the single
    // shared QFileSystemWatcher can route fileChanged signals to the
    // right entry without a linear scan.
    QHash<QString, pid_t> m_pathToShell;
    // ANTS-7317 — an append redraws the tab's state at once, but its
    // background fold runs kBgFoldDebounceMs after the first append: a burst
    // costs one fold, not one per append.
    QTimer m_bgFoldDebounce;
    QSet<pid_t> m_bgFoldPending;
    static constexpr int kBgFoldDebounceMs = 250;
};
