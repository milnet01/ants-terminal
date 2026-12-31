#include "claudetabtracker.h"

#include "claudetranscriptwatch.h"
#include "configpaths.h"

#include <QDateTime>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>

#include <utility>

ClaudeTabTracker::ClaudeTabTracker(QObject *parent) : QObject(parent) {
    // 2 s matches ClaudeIntegration's poll cadence. We could run faster for
    // snappier claude-starts detection, but the transcript watcher is the
    // real event source — polling only catches the start/stop edges.
    m_pollTimer.setInterval(2000);
    connect(&m_pollTimer, &QTimer::timeout, this, &ClaudeTabTracker::pollAllShells);

    connect(&m_watcher, &QFileSystemWatcher::fileChanged,
            this, [this](const QString &path) {
        auto it = m_pathToShell.constFind(path);
        if (it == m_pathToShell.constEnd()) return;
        const pid_t shellPid = it.value();
        reparseTranscript(shellPid, false);
        m_bgFoldPending.insert(shellPid);
        // Not restarted while running, so a steady stream still folds once
        // per interval rather than never.
        if (!m_bgFoldDebounce.isActive()) m_bgFoldDebounce.start();
    });
    m_bgFoldDebounce.setSingleShot(true);
    m_bgFoldDebounce.setInterval(kBgFoldDebounceMs);
    connect(&m_bgFoldDebounce, &QTimer::timeout,
            this, &ClaudeTabTracker::foldPendingBackground);
    connect(&ClaudeTranscriptWatch::instance(), &ClaudeTranscriptWatch::coldWalkLanded,
            this, [this](const QString &path) {
        for (auto it = m_shells.cbegin(); it != m_shells.cend(); ++it)
            if (it->transcriptPath == path) m_bgFoldPending.insert(it.key());
        foldPendingBackground();
    });
}

ClaudeTabTracker::~ClaudeTabTracker() = default;

void ClaudeTabTracker::trackShell(pid_t shellPid) {
    if (shellPid <= 0) return;

    ShellEntry &entry = m_shells[shellPid];
    const ShellState before = entry.state;

    if (entry.shellPid == 0) {
        entry.shellPid = shellPid;
    }

    if (!m_pollTimer.isActive()) m_pollTimer.start();

    // Immediate probe so a tab that opens mid-Claude-session picks up state
    // without waiting for the first 2 s tick.
    std::optional<ClaudeIntegration::ProcChildren> procCache;
    const pid_t previous = entry.claudePid;
    detectClaudeChild(entry, procCache);
    const bool changed = entry.claudePid != previous;
    if (!entry.transcriptPath.isEmpty())
        reparseTranscript(shellPid);
    maybeEmit(shellPid, before);
    if (changed) emit claudePidChanged(shellPid);
}

void ClaudeTabTracker::untrackShell(pid_t shellPid) {
    auto it = m_shells.find(shellPid);
    if (it == m_shells.end()) return;

    if (!it->transcriptPath.isEmpty())
        releaseWatch(it->transcriptPath);

    m_shells.erase(it);

    if (m_shells.isEmpty()) m_pollTimer.stop();
    emit shellUntracked(shellPid);
}

void ClaudeTabTracker::markShellAwaitingInput(pid_t shellPid, bool awaiting,
                                              const QString &rule) {
    auto it = m_shells.find(shellPid);
    if (it == m_shells.end()) {
        // Shell isn't tracked yet — create a minimal entry so the flag
        // survives until trackShell lands. (Callers may flag permission-
        // prompt state the instant the hook fires, before the shell is
        // otherwise wired through.)
        if (!awaiting) return;
        ShellEntry &entry = m_shells[shellPid];
        entry.shellPid = shellPid;
        const ShellState before = entry.state;
        entry.state.awaitingInput = true;
        entry.state.awaitingRule = rule;
        maybeEmit(shellPid, before);
        return;
    }
    if (it->state.awaitingInput == awaiting) {
        // Glyph state unchanged — no signal — but refresh the retained
        // rule so a re-prompt's rebuild shows the current prompt text
        // (ANTS-1851). maybeEmit ignores awaitingRule, so this never
        // spuriously re-fires shellStateChanged.
        if (awaiting && it->state.awaitingRule != rule)
            it->state.awaitingRule = rule;
        return;
    }
    const ShellState before = it->state;
    it->state.awaitingInput = awaiting;
    it->state.awaitingRule = awaiting ? rule : QString();
    maybeEmit(shellPid, before);
}

QString ClaudeTabTracker::transcriptPath(pid_t shellPid) const {
    auto it = m_shells.constFind(shellPid);
    return it == m_shells.constEnd() ? QString() : it->transcriptPath;
}

ClaudeTabTracker::SessionFacts ClaudeTabTracker::sessionFacts(pid_t shellPid) const {
    const auto it = m_shells.constFind(shellPid);
    if (it == m_shells.cend()) return {};
    const QString &path = it->transcriptPath;
    return {shellPid, claudePid(shellPid), path.endsWith(".jsonl") ? QFileInfo(path).completeBaseName() : QString(),
            path, it->startTicks};
}

pid_t ClaudeTabTracker::claudePid(pid_t shellPid) const {
    auto it = m_shells.constFind(shellPid);
    return it == m_shells.constEnd() ? 0 : std::max<pid_t>(it->claudePid, 0);
}

ClaudeTabTracker::ShellState ClaudeTabTracker::shellState(pid_t shellPid) const {
    auto it = m_shells.constFind(shellPid);
    return it == m_shells.constEnd() ? ShellState{} : it->state;
}

pid_t ClaudeTabTracker::shellForSessionId(const QString &sessionId) const {
    if (sessionId.isEmpty()) return 0;
    // Claude Code stores transcripts as <session-uuid>.jsonl — compare on
    // basename minus the .jsonl suffix. Avoids parsing the JSONL body
    // (which would add overhead on every permission prompt) while still
    // being exact against the filename the process writes to.
    for (auto it = m_shells.constBegin(); it != m_shells.constEnd(); ++it) {
        if (it->transcriptPath.isEmpty()) continue;
        const int slash = it->transcriptPath.lastIndexOf('/');
        const int dot = it->transcriptPath.lastIndexOf('.');
        const int start = slash + 1;
        const int end = (dot > slash) ? dot : it->transcriptPath.size();
        const QStringView basename =
            QStringView(it->transcriptPath).mid(start, end - start);
        if (basename == sessionId) return it.key();
    }
    return 0;
}

void ClaudeTabTracker::forceRefreshForTest(pid_t shellPid,
                                           const QString &transcriptPath) {
    if (!transcriptPath.isEmpty()) {
        // Seed the entry for this pid with the injected transcript path.
        // Bypasses the proc-walk (which needs a real Claude child under
        // /proc/shellPid/children) by setting claudePid to a sentinel. The
        // sentinel does not protect the path: with no real Claude child, the
        // next poll's detectClaudeChild releases the watch and clears it.
        // Read the state before the next poll runs.
        ShellEntry &entry = m_shells[shellPid];
        if (entry.shellPid == 0) entry.shellPid = shellPid;
        if (entry.claudePid == 0) entry.claudePid = -1;  // sentinel
        if (entry.transcriptPath != transcriptPath) {
            if (!entry.transcriptPath.isEmpty()) releaseWatch(entry.transcriptPath);
            entry.transcriptPath = transcriptPath;
            m_pathToShell.insert(transcriptPath, shellPid);
        }
    }
    auto it = m_shells.find(shellPid);
    if (it == m_shells.end()) return;
    if (it->transcriptPath.isEmpty()) return;
    reparseTranscript(shellPid);
}

void ClaudeTabTracker::pollAllShells() {
    const QList<pid_t> pids = m_shells.keys();
    std::optional<ClaudeIntegration::ProcChildren> procCache;   // ANTS-7343
    for (pid_t pid : pids) {
        auto it = m_shells.find(pid);
        if (it == m_shells.end()) continue;
        const ShellState before = it->state;
        const pid_t previous = it->claudePid;
        detectClaudeChild(*it, procCache);
        // ANTS-5773 — re-run the filters so a deleted output file is
        // noticed without a transcript write. ANTS-6321 — so is a helper's
        // write, which the watcher on the main transcript cannot see.
        // ANTS-7961 — not while the cold walk is out: its landing replaces
        // the accumulator, and the fold after it reads the helpers.
        if (!it->transcriptPath.isEmpty() && acquireBgWalk(*it).cursor.primed) {
            ClaudeBgTaskAccum &acc = it->bg->acc;
            ClaudeBgTaskTracker::walkHelperTranscripts(it->transcriptPath, acc);
            setBackgroundCounts(*it, ClaudeBgTaskTracker::finalize(
                                         acc, it->state.claudeStartMs));
        }
        const pid_t claudePid = it->claudePid;
        maybeEmit(pid, before);
        if (previous != claudePid) emit claudePidChanged(pid);
        // ANTS-7918 — after maybeEmit, whose receivers may untrack the shell.
        // No Claude process means nobody is waiting, which ends a lit question.
        noteSessionWaiting(pid, claudePid > 0
            ? ClaudeIntegration::sessionWaiting(claudePid, ConfigPaths::claudeSessionsDir())
            : std::optional<bool>(false));
    }
}

void ClaudeTabTracker::noteSessionWaiting(pid_t shellPid, std::optional<bool> waiting) {
    auto it = m_shells.find(shellPid);
    if (it == m_shells.end() || !waiting || *waiting == it->sessionWaiting) return;
    it->sessionWaiting = *waiting;
    emit claudeWaitingChanged(shellPid, *waiting);
}

void ClaudeTabTracker::detectClaudeChild(
        ShellEntry &entry, std::optional<ClaudeIntegration::ProcChildren> &procCache) {
    if (entry.shellPid <= 0) return;

    // /proc-walking + Claude-binary matching consolidated in
    // ClaudeIntegration::findClaudeChildPid as of 0.7.57 (ANTS-1048).
    // Same semantics this site used to inline, plus the /proc fallback
    // for when /proc/<pid>/task/<pid>/children isn't available.
    // ANTS-5089 — the orphan /proc scan reads every process's stat file. It
    // runs every poll while a Claude child is tracked, and once every
    // kOrphanScanEveryPolls polls otherwise; ClaudeIntegration::
    // pollClaudeProcess uses the same cadence and says why.
    const bool scanOrphans =
        entry.claudePid != 0 || entry.orphanScanCountdown <= 0;
    entry.orphanScanCountdown = scanOrphans
        ? ClaudeIntegration::kOrphanScanEveryPolls - 1
        : entry.orphanScanCountdown - 1;
    const pid_t found =
        ClaudeIntegration::findClaudeChildPid(entry.shellPid, scanOrphans, &procCache);

    if (found == 0) {
        if (entry.claudePid != 0) {
            if (!entry.transcriptPath.isEmpty()) {
                releaseWatch(entry.transcriptPath);
                entry.transcriptPath.clear();
            }
            // A process that ended waits for nothing. The -1 sentinel names no
            // process, and with none seen yet a hook may be ahead of this poll.
            if (entry.claudePid > 0) {
                entry.state.awaitingInput = false;
                entry.state.awaitingRule.clear();
            }
            entry.claudePid = 0;
            entry.startTicks = 0;
        }
        entry.state.state = ClaudeState::NotRunning;
        entry.state.tool.clear();
        resetBackground(entry);  // ANTS-5773 — the tasks belonged to that process
        // ANTS-5747 — the reading belonged to the session that ended.
        entry.state.contextTokens = -1;
        entry.state.contextEstimated = false;
        // Plan-mode latch doesn't survive Claude exiting — next session
        // starts fresh.
        entry.state.planMode = false;
        return;
    }

    if (entry.claudePid != found) {
        if (entry.claudePid == 0) {
            entry.state.state = ClaudeState::Idle;
        } else if (entry.claudePid > 0 && !entry.transcriptPath.isEmpty()) {
            // ANTS-6627 — Claude restarted between two polls. The bound
            // transcript and what was read from it belong to the old
            // process; drop them so the new one is resolved below. The
            // test seam's -1 sentinel names no process, so it keeps its path.
            releaseWatch(entry.transcriptPath);
            entry.transcriptPath.clear();
            entry.state.state = ClaudeState::Idle;
            entry.state.tool.clear();
            entry.state.contextTokens = -1;
            entry.state.contextEstimated = false;
            entry.state.planMode = false;
        }
        entry.claudePid = found;
        entry.lookupGate = {};   // ANTS-7343 — a new PID is looked up at once
        // ANTS-5773 § 2.3 — a new Claude PID starts a new count, and its
        // start time retires tasks an earlier process left behind.
        resetBackground(entry);
        entry.state.claudeStartMs = ClaudeIntegration::processStartTimeMs(found, &entry.startTicks);
        if (entry.state.state == ClaudeState::Idle)
            entry.state.idleSinceMs = QDateTime::currentMSecsSinceEpoch();
    }

    // ANTS-5156 — resolve on first detection AND on every poll while no
    // transcript is bound. Claude Code creates its .jsonl only when the
    // first message is sent, so the lookup when the process first appears
    // routinely finds nothing. The attempt used to be made once, inside the
    // first-detection branch, and the tab then read Idle for the whole
    // session. ANTS-4457 fixed the same one-shot in pollClaudeProcess.
    if (!entry.transcriptPath.isEmpty()) {
        // ANTS-6747 — /clear starts a new session, and a new transcript,
        // under the same PID. Without this the tab reads the old file,
        // whose last record ended a turn, and shows Idle from then on.
        const QString live = ClaudeIntegration::liveSessionTranscript(
            entry.transcriptPath, found, ConfigPaths::claudeSessionsDir());
        if (live.isEmpty()) return;
        releaseWatch(entry.transcriptPath);
        // The walk and the context reading belonged to the old file.
        entry.bg.reset();
        entry.state.contextTokens = -1;
        entry.state.contextEstimated = false;
        bindTranscript(entry, live);
        return;
    }

    // Resolve THIS shell's transcript via project-cwd encoding —
    // not the system-wide newest. Pre-0.7.48 used the latter,
    // which broke fan-out for users running Claude in multiple
    // tabs: every shell got assigned the same transcript path,
    // and the inverse `m_pathToShell` map was last-write-wins,
    // so only one tab's dot ever updated.
    //
    // Source the cwd from claude itself (`/proc/<claudePid>/cwd`)
    // — that's the directory Claude Code encodes into its project
    // dir on launch, and it's stable for the session. Fall back to
    // the shell's cwd if claude's symlink isn't readable (rare;
    // /proc/PID/cwd readable to same-uid by default). There is no
    // unscoped fallback to the global newest transcript: it gave the
    // tab another session's state, and a bound path ends the retry.
    QString cwd = QFile::symLinkTarget(
        QString("/proc/%1/cwd").arg(found));
    if (cwd.isEmpty())
        cwd = QFile::symLinkTarget(
            QString("/proc/%1/cwd").arg(entry.shellPid));
    if (cwd.isEmpty()) return;

    // ANTS-1163: thread the per-tab claude PID's start time
    // (process-anchored identity) and the current epoch
    // (24h liveness floor) so we don't bind a tab to a
    // stale transcript from a prior `claude` invocation.
    // ANTS-7343 — a retry waits until it can find something new.
    if (!entry.lookupGate.shouldLookUp(cwd, found)) return;
    const qint64 procStartMs = ClaudeIntegration::processStartTimeMs(found);
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    const QString tx =
        ClaudeIntegration::sessionPathForCwd(cwd, procStartMs, nowMs);
    if (tx.isEmpty()) return;
    bindTranscript(entry, tx);
}

void ClaudeTabTracker::bindTranscript(ShellEntry &entry, const QString &path) {
    entry.transcriptPath = path;
    m_watcher.addPath(entry.transcriptPath);
    m_pathToShell.insert(entry.transcriptPath, entry.shellPid);
    // Seed state from the tail now, or the tab reads Idle until the next
    // write to the file.
    reparseTranscript(entry.shellPid);
}

void ClaudeTabTracker::reparseTranscript(pid_t shellPid, bool withBackground) {
    auto it = m_shells.find(shellPid);
    if (it == m_shells.end()) return;
    if (it->transcriptPath.isEmpty()) return;

    // Re-add the watch — QFileSystemWatcher drops it after atomic saves.
    if (!m_watcher.files().contains(it->transcriptPath)) {
        m_watcher.addPath(it->transcriptPath);
        m_pathToShell.insert(it->transcriptPath, shellPid);
    }

    const ShellState before = it->state;

    if (withBackground) foldBackground(*it);

    const ClaudeTranscriptSnapshot snap =
        ClaudeIntegration::parseTranscriptTail(it->transcriptPath, it->state.planMode);
    if (!snap.hasEvents) {
        maybeEmit(shellPid, before);
        return;
    }

    if (snap.stateDetermined) {
        it->state.state = snap.state;
        it->state.tool = snap.tool;
    }
    it->state.planMode = snap.planMode;
    it->state.auditing = snap.auditing;
    // ANTS-5747 — keep the newest reading; a tail with no usage keeps the
    // last one, as ClaudeIntegration::parseTranscriptForState does.
    if (snap.contextTokens > 0) {
        it->state.contextTokens = snap.contextTokens;
        it->state.contextEstimated = snap.contextEstimated;
    }

    // ANTS-1735 §2.4 — stamp idleSinceMs on every transition INTO Idle
    // (not just the first one) so each turn boundary reopens the empty-
    // composer window. Off the transition path the field is untouched.
    if (before.state != ClaudeState::Idle &&
        it->state.state == ClaudeState::Idle) {
        it->state.idleSinceMs = QDateTime::currentMSecsSinceEpoch();
    }

    maybeEmit(shellPid, before);
}

void ClaudeTabTracker::foldBackground(ShellEntry &entry) {
    // ANTS-5773 § 2.3 — this shell's background tasks, from its own
    // transcript, resumed where the last read stopped.
    ClaudeTranscript::WalkState<ClaudeBgTaskAccum> &walk = acquireBgWalk(entry);
    ClaudeTranscript::resetIfStale(entry.transcriptPath, walk.cursor, walk.acc);
    // ANTS-7961 — still walking on a worker; coldWalkLanded folds it then.
    // Until then no counts, not the last transcript's.
    if (!ClaudeTranscriptTracker::primeColdWalk(entry.transcriptPath)) {
        setBackgroundCounts(entry, {});
        return;
    }
    setBackgroundCounts(entry, ClaudeBgTaskTracker::parseIncremental(
        entry.transcriptPath, walk.cursor, walk.acc, entry.state.claudeStartMs));
}

// Taken by path on every use, so the entry never holds another file's walk
// after its transcript changes.
ClaudeTranscript::WalkState<ClaudeBgTaskAccum> &ClaudeTabTracker::acquireBgWalk(ShellEntry &entry) {
    entry.bg = ClaudeTranscript::walkCache<ClaudeBgTaskAccum>().acquire(entry.transcriptPath);
    return *entry.bg;
}

void ClaudeTabTracker::foldPendingBackground() {
    const QSet<pid_t> pids = std::exchange(m_bgFoldPending, {});
    for (pid_t pid : pids) {
        auto it = m_shells.find(pid);
        if (it == m_shells.end() || it->transcriptPath.isEmpty()) continue;
        const ShellState before = it->state;
        foldBackground(*it);
        maybeEmit(pid, before);
    }
}

void ClaudeTabTracker::setBackgroundCounts(ShellEntry &entry,
                                           const QList<ClaudeBackgroundTask> &tasks) {
    const ClaudeBgRunningCounts c = ClaudeBgTaskTracker::runningCounts(tasks);
    entry.state.backgroundShells = c.shells;
    entry.state.backgroundAgents = c.agents;
    entry.state.backgroundMonitors = c.monitors;
    entry.state.scheduledWork = !entry.bg->cursor.primed || ClaudeBgTaskTracker::scheduledWork(
        entry.bg->acc, entry.state.claudeStartMs, QDateTime::currentMSecsSinceEpoch());
}

void ClaudeTabTracker::resetBackground(ShellEntry &entry) {
    entry.bg.reset();
    entry.state.backgroundShells = 0;
    entry.state.backgroundAgents = 0;
    entry.state.backgroundMonitors = 0;
    entry.state.scheduledWork = false;
    entry.state.claudeStartMs = 0;
}

void ClaudeTabTracker::releaseWatch(const QString &path) {
    if (m_watcher.files().contains(path))
        m_watcher.removePath(path);
    m_pathToShell.remove(path);
}

void ClaudeTabTracker::maybeEmit(pid_t shellPid, const ShellState &before) {
    auto it = m_shells.constFind(shellPid);
    if (it == m_shells.constEnd()) return;
    const ShellState &after = it->state;
    // Only these fields raise the signal: state, tool, planMode,
    // awaitingInput, auditing and the three background counts. The rest
    // (contextTokens, contextEstimated, idleSinceMs, awaitingRule,
    // claudeStartMs) are skipped on purpose: they change without a
    // visible glyph change, and a signal for each would redraw every tick.
    if (before.state == after.state &&
        before.tool == after.tool &&
        before.planMode == after.planMode &&
        before.awaitingInput == after.awaitingInput &&
        before.auditing == after.auditing &&
        before.backgroundShells == after.backgroundShells &&
        before.backgroundAgents == after.backgroundAgents &&
        before.backgroundMonitors == after.backgroundMonitors) {
        return;
    }
    emit shellStateChanged(shellPid);
}
