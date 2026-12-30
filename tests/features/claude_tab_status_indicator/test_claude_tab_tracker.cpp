// Feature-conformance test for tests/features/claude_tab_status_indicator/spec.md.
//
// Asserts the contract for ClaudeTabTracker — the per-tab Claude state
// tracker that drives the tab-bar activity glyph:
//
//   INV-1 Multi-shell mapping. Two shells tracked simultaneously each
//         get independent per-shell snapshots; transcript mutation on
//         one fires shellStateChanged for its pid only.
//   INV-2 State mapping parity. For each documented transcript tail,
//         ClaudeTabTracker's derived state matches the authoritative
//         ClaudeIntegration::parseTranscriptTail helper — since the
//         tracker delegates to that exact helper, a drift would mean
//         an accidental re-implementation in the tracker.
//   INV-3 Untrack releases resources. After untrackShell, trackedCount
//         drops and shellState returns defaults.
//   INV-4 AwaitingInput wins. markShellAwaitingInput(pid, true) sets
//         the flag independently of the transcript-derived state, and
//         reverts cleanly without losing the underlying state.
//   INV-5 Plan-mode latching. permission-mode "plan" in the tail →
//         planMode true; latch preserved across tails with no event;
//         "default" clears the latch.
//   INV-6 Session-id → shell-PID routing. Given two tracked shells each
//         with their own transcript file, shellForSessionId("<uuid>")
//         returns the owning shell PID by matching the UUID against the
//         transcript filename basename.
//   INV-7 Bash tool surfaces as a distinct glyph hint. When the tail's
//         tool_use block carries name "Bash", tabState().tool equals
//         "Bash" so the mainwindow.cpp provider can route it to the
//         Bash glyph color (not the generic ToolUse color).
//
// No real Claude Code processes are spawned. Tests use the
// forceRefreshForTest(pid, transcriptPath) test seam to inject a
// synthetic transcript file, bypassing the proc-walking detection path
// that would otherwise require a real Claude child under the shell.
//
// Exit 0 = all assertions hold.

#include "../../_support/srcgrep.h"
#include "../../_support/xdg_guard.h"
#include "../../_support/testfiles.h"
#include "claudeintegration.h"
#include <gtest/gtest.h>
#include "claudetabtracker.h"
#include "configpaths.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>

#include <cstdio>
#include <unistd.h>

namespace {

// INV-2 via the parser helper. Cheap way to validate every documented
// last-event variant produces the expected ClaudeState.
int checkTranscriptMapping(const char *label, const char *jsonl,
                           ClaudeState expected, bool expectPlanMode) {
    QTemporaryDir tmp;
    if (!tmp.isValid()) { std::fprintf(stderr, "[%s] tmpdir fail\n", label); return 1; }
    const QString path = tmp.path() + "/session.jsonl";
    if (!ants_test::writeFile(path, jsonl)) {
        std::fprintf(stderr, "[%s] write fail\n", label); return 1;
    }
    auto snap = ClaudeIntegration::parseTranscriptTail(path, /*latchedPlanMode=*/false);
    if (!snap.hasEvents) {
        std::fprintf(stderr, "[%s] FAIL no events parsed\n", label); return 1;
    }
    // ANTS-5779 — an undetermined state must fail too: it leaves the tab on
    // whatever it showed before, which is how a busy Claude read as idle.
    if (!snap.stateDetermined || snap.state != expected) {
        std::fprintf(stderr, "[%s] FAIL determined=%d state=%d want=%d\n",
                     label, int(snap.stateDetermined), int(snap.state),
                     int(expected));
        return 1;
    }
    // The tracker reads the same tail to the same answer.
    ClaudeTabTracker tracker;
    const pid_t kPid = 4242;
    tracker.forceRefreshForTest(kPid, path);
    const ClaudeTabTracker::ShellState tracked = tracker.shellState(kPid);
    if (tracked.state != expected || tracked.planMode != expectPlanMode) {
        std::fprintf(stderr, "[%s] FAIL tracker state=%d planMode=%d want=%d/%d\n",
                     label, int(tracked.state), tracked.planMode,
                     int(expected), expectPlanMode);
        return 1;
    }
    if (expectPlanMode && !snap.planMode) {
        std::fprintf(stderr, "[%s] FAIL planMode expected true\n", label);
        return 1;
    }
    if (!expectPlanMode && snap.planMode) {
        std::fprintf(stderr, "[%s] FAIL planMode expected false\n", label);
        return 1;
    }
    return 0;
}

// INV-1 Multi-shell independence on the real tracker — inject two
// transcripts via the test seam, verify the tracker keeps independent
// state per pid AND fires the signal with the right pid argument.
int checkMultiShellIndependence() {
    QTemporaryDir tmp;
    if (!tmp.isValid()) { std::fprintf(stderr, "[INV-1] tmpdir fail\n"); return 1; }

    const QString pathA = tmp.path() + "/a.jsonl";
    const QString pathB = tmp.path() + "/b.jsonl";

    ants_test::writeFile(pathA,
        R"({"type":"assistant","message":{"stop_reason":"tool_use","content":[{"type":"tool_use","name":"Bash","input":{"command":"ls"}}]}}
)");
    ants_test::writeFile(pathB,
        R"({"type":"assistant","message":{"stop_reason":"end_turn","content":[{"type":"text","text":"done"}]}}
)");

    ClaudeTabTracker tracker;
    QSignalSpy spy(&tracker, &ClaudeTabTracker::shellStateChanged);

    const pid_t pidA = 101;
    const pid_t pidB = 202;

    tracker.forceRefreshForTest(pidA, pathA);
    tracker.forceRefreshForTest(pidB, pathB);

    if (tracker.trackedCount() != 2) {
        std::fprintf(stderr, "[INV-1] FAIL expected 2 tracked, got %d\n", tracker.trackedCount()); return 1;
    }

    auto sA = tracker.shellState(pidA);
    auto sB = tracker.shellState(pidB);

    if (sA.state != ClaudeState::ToolUse || sA.tool != QStringLiteral("Bash")) {
        std::fprintf(stderr, "[INV-1] FAIL shell A state=%d tool=%s want ToolUse/Bash\n",
                     int(sA.state), qPrintable(sA.tool)); return 1;
    }
    if (sB.state != ClaudeState::Idle || !sB.tool.isEmpty()) {
        std::fprintf(stderr, "[INV-1] FAIL shell B state=%d tool=%s want Idle/''\n",
                     int(sB.state), qPrintable(sB.tool)); return 1;
    }

    // Both pids received a state change signal.
    if (spy.count() < 2) {
        std::fprintf(stderr, "[INV-1] FAIL expected >=2 signals, got %d\n", int(spy.count())); return 1;
    }
    bool sawA = false, sawB = false;
    for (const auto &emitted : spy) {
        const pid_t pid = emitted.at(0).value<pid_t>();
        if (pid == pidA) sawA = true;
        if (pid == pidB) sawB = true;
    }
    if (!sawA || !sawB) {
        std::fprintf(stderr, "[INV-1] FAIL missing pid in signal stream: A=%d B=%d\n", sawA, sawB); return 1;
    }

    // Independence proof: flip A's transcript to an end_turn and verify
    // B's state is unchanged.
    // A goes to a state B does not hold, so a bleed would show.
    ants_test::writeFile(pathA,
        R"({"type":"assistant","message":{"stop_reason":null,"content":[{"type":"text","text":"A busy now"}]}}
)");
    spy.clear();
    tracker.forceRefreshForTest(pidA);  // reuse stored path
    auto sA2 = tracker.shellState(pidA);
    auto sB2 = tracker.shellState(pidB);
    if (sA2.state != ClaudeState::Thinking) {
        std::fprintf(stderr, "[INV-1] FAIL A did not transition to Thinking: state=%d\n", int(sA2.state)); return 1;
    }
    if (spy.count() < 1) {
        std::fprintf(stderr, "[INV-1] FAIL A's transition emitted nothing\n"); return 1;
    }
    for (const auto &emitted : spy) {
        if (emitted.at(0).value<pid_t>() != pidA) {
            std::fprintf(stderr, "[INV-1] FAIL A's transition signalled another pid\n"); return 1;
        }
    }
    if (sB2.state != ClaudeState::Idle) {
        std::fprintf(stderr, "[INV-1] FAIL B bled with A's transition: state=%d\n", int(sB2.state)); return 1;
    }

    return 0;
}

// INV-4 AwaitingInput override + clean revert.
int checkAwaitingInputOverride() {
    ClaudeTabTracker tracker;
    const pid_t kPid = 98765;

    // Prime with a transcript so the tracker has a real underlying state
    // (ToolUse/Bash). Then flip awaitingInput true and verify the flag
    // is set WHILE the underlying state is preserved.
    QTemporaryDir tmp;
    if (!tmp.isValid()) {
        std::fprintf(stderr, "[INV-4] FAIL QTemporaryDir setup\n"); return 1;
    }
    const QString path = tmp.path() + "/s.jsonl";
    ants_test::writeFile(path,
        R"({"type":"assistant","message":{"stop_reason":"tool_use","content":[{"type":"tool_use","name":"Bash","input":{}}]}}
)");

    tracker.forceRefreshForTest(kPid, path);
    if (tracker.shellState(kPid).state != ClaudeState::ToolUse) {
        std::fprintf(stderr, "[INV-4] FAIL prime expected ToolUse, got %d\n",
                     int(tracker.shellState(kPid).state)); return 1;
    }

    QSignalSpy spy(&tracker, &ClaudeTabTracker::shellStateChanged);

    tracker.markShellAwaitingInput(kPid, true);
    auto s1 = tracker.shellState(kPid);
    if (!s1.awaitingInput) {
        std::fprintf(stderr, "[INV-4] FAIL awaitingInput not set\n"); return 1;
    }
    if (s1.state != ClaudeState::ToolUse) {
        std::fprintf(stderr, "[INV-4] FAIL underlying state clobbered by awaiting flag: %d\n",
                     int(s1.state)); return 1;
    }
    if (spy.count() != 1) {
        std::fprintf(stderr, "[INV-4] FAIL expected 1 signal on set, got %d\n", int(spy.count())); return 1;
    }

    // Idempotent: re-setting true must NOT re-fire.
    tracker.markShellAwaitingInput(kPid, true);
    if (spy.count() != 1) {
        std::fprintf(stderr, "[INV-4] FAIL idempotent set re-fired: %d\n", int(spy.count())); return 1;
    }

    // Clear — underlying state must still be ToolUse.
    tracker.markShellAwaitingInput(kPid, false);
    auto s2 = tracker.shellState(kPid);
    if (s2.awaitingInput) {
        std::fprintf(stderr, "[INV-4] FAIL awaitingInput not cleared\n"); return 1;
    }
    if (s2.state != ClaudeState::ToolUse) {
        std::fprintf(stderr, "[INV-4] FAIL underlying state lost during revert: %d\n",
                     int(s2.state)); return 1;
    }
    if (spy.count() != 2) {
        std::fprintf(stderr, "[INV-4] FAIL expected 2 signals after clear, got %d\n",
                     int(spy.count())); return 1;
    }

    // Idempotent clear.
    tracker.markShellAwaitingInput(kPid, false);
    if (spy.count() != 2) {
        std::fprintf(stderr, "[INV-4] FAIL idempotent clear re-fired: %d\n", int(spy.count())); return 1;
    }

    return 0;
}

// INV-3 Untrack releases resources.
int checkUntrackReleasesResources() {
    ClaudeTabTracker tracker;
    const pid_t kPid = 11111;

    QTemporaryDir tmp;
    if (!tmp.isValid()) {
        std::fprintf(stderr, "[INV-3] FAIL QTemporaryDir setup\n"); return 1;
    }
    const QString path = tmp.path() + "/s.jsonl";
    ants_test::writeFile(path,
        R"({"type":"assistant","message":{"stop_reason":"end_turn","content":[{"type":"text","text":"ok"}]}}
)");

    tracker.forceRefreshForTest(kPid, path);
    if (tracker.trackedCount() != 1) {
        std::fprintf(stderr, "[INV-3] FAIL expected 1 tracked, got %d\n",
                     tracker.trackedCount()); return 1;
    }

    QSignalSpy spy(&tracker, &ClaudeTabTracker::shellStateChanged);
    tracker.untrackShell(kPid);
    if (tracker.trackedCount() != 0) {
        std::fprintf(stderr, "[INV-3] FAIL expected 0 tracked after untrack, got %d\n",
                     tracker.trackedCount()); return 1;
    }

    auto s = tracker.shellState(kPid);
    if (s.state != ClaudeState::NotRunning || s.awaitingInput) {
        std::fprintf(stderr, "[INV-3] FAIL stale state after untrack: state=%d awaiting=%d\n",
                     int(s.state), s.awaitingInput); return 1;
    }

    // Post-untrack markShellAwaitingInput(kPid, false) on an absent entry
    // must not emit (documented contract).
    tracker.markShellAwaitingInput(kPid, false);
    if (spy.count() != 0) {
        std::fprintf(stderr, "[INV-3] FAIL spurious signal on no-op clear: %d\n",
                     int(spy.count())); return 1;
    }

    // The watch is released: a write to the old transcript moves nothing.
    ants_test::writeFile(path,
        R"({"type":"assistant","message":{"stop_reason":"tool_use","content":[{"type":"tool_use","name":"Bash","input":{}}]}}
)");
    QTest::qWait(600);
    if (spy.count() != 0 || tracker.trackedCount() != 0) {
        std::fprintf(stderr, "[INV-3] FAIL a write after untrack still reached the tracker\n");
        return 1;
    }

    return 0;
}

// INV-5 Plan-mode latching via real tracker — seed a transcript with
// plan mode on, then overwrite with a plan-mode-absent tail and verify
// the tracker retains the latch.
int checkPlanModeLatching() {
    QTemporaryDir tmp;
    if (!tmp.isValid()) { std::fprintf(stderr, "[INV-5] tmpdir fail\n"); return 1; }

    ClaudeTabTracker tracker;
    const pid_t pid = 55555;
    const QString path = tmp.path() + "/plan.jsonl";

    ants_test::writeFile(path,
        R"({"type":"assistant","message":{"stop_reason":"end_turn","content":[{"type":"text","text":"entering plan"}]}}
{"type":"permission-mode","permissionMode":"plan"}
)");
    tracker.forceRefreshForTest(pid, path);
    if (!tracker.shellState(pid).planMode) {
        std::fprintf(stderr, "[INV-5] FAIL plan mode not entered\n"); return 1;
    }

    // Tail without a permission-mode event — latch must persist.
    ants_test::writeFile(path,
        R"({"type":"assistant","message":{"stop_reason":"end_turn","content":[{"type":"text","text":"still in plan"}]}}
)");
    tracker.forceRefreshForTest(pid);
    if (!tracker.shellState(pid).planMode) {
        std::fprintf(stderr, "[INV-5] FAIL plan mode latch dropped on quiet tail\n"); return 1;
    }

    // Switch back to default.
    ants_test::writeFile(path,
        R"({"type":"assistant","message":{"stop_reason":"end_turn","content":[{"type":"text","text":"back"}]}}
{"type":"permission-mode","permissionMode":"default"}
)");
    tracker.forceRefreshForTest(pid);
    if (tracker.shellState(pid).planMode) {
        std::fprintf(stderr, "[INV-5] FAIL plan mode not exited\n"); return 1;
    }

    return 0;
}

// INV-6 Session-id → shell-PID routing. Two shells, each with a
// transcript file named after a distinct UUID — shellForSessionId
// maps UUID to pid by basename comparison.
int checkSessionIdRouting() {
    QTemporaryDir tmp;
    if (!tmp.isValid()) { std::fprintf(stderr, "[INV-6] tmpdir fail\n"); return 1; }

    const QString uuidA = QStringLiteral("11111111-1111-1111-1111-111111111111");
    const QString uuidB = QStringLiteral("22222222-2222-2222-2222-222222222222");
    const QString pathA = tmp.path() + "/" + uuidA + ".jsonl";
    const QString pathB = tmp.path() + "/" + uuidB + ".jsonl";
    const char *body =
        R"({"type":"assistant","message":{"stop_reason":"end_turn","content":[{"type":"text","text":"ok"}]}}
)";
    ants_test::writeFile(pathA, body);
    ants_test::writeFile(pathB, body);

    ClaudeTabTracker tracker;
    const pid_t pidA = 301;
    const pid_t pidB = 402;
    tracker.forceRefreshForTest(pidA, pathA);
    tracker.forceRefreshForTest(pidB, pathB);

    pid_t gotA = tracker.shellForSessionId(uuidA);
    pid_t gotB = tracker.shellForSessionId(uuidB);
    if (gotA != pidA) {
        std::fprintf(stderr, "[INV-6] FAIL session A -> pid %d, want %d\n",
                     int(gotA), int(pidA)); return 1;
    }
    if (gotB != pidB) {
        std::fprintf(stderr, "[INV-6] FAIL session B -> pid %d, want %d\n",
                     int(gotB), int(pidB)); return 1;
    }
    // Empty and unknown inputs return 0.
    if (tracker.shellForSessionId(QString()) != 0) {
        std::fprintf(stderr, "[INV-6] FAIL empty session id didn't return 0\n"); return 1;
    }
    if (tracker.shellForSessionId(QStringLiteral("deadbeef")) != 0) {
        std::fprintf(stderr, "[INV-6] FAIL unknown session id didn't return 0\n"); return 1;
    }

    return 0;
}

// INV-7 Bash tool surfaces distinctly. The provider in MainWindow
// routes based on `tool == "Bash"`; we assert the tracker stores
// exactly that string verbatim so the provider's check holds.
int checkBashToolSurfacing() {
    QTemporaryDir tmp;
    if (!tmp.isValid()) { std::fprintf(stderr, "[INV-7] tmpdir fail\n"); return 1; }

    const QString path = tmp.path() + "/bash.jsonl";
    ants_test::writeFile(path,
        R"({"type":"assistant","message":{"stop_reason":"tool_use","content":[{"type":"tool_use","name":"Bash","input":{"command":"ls -la"}}]}}
)");

    ClaudeTabTracker tracker;
    const pid_t pid = 555;
    tracker.forceRefreshForTest(pid, path);

    auto s = tracker.shellState(pid);
    if (s.state != ClaudeState::ToolUse) {
        std::fprintf(stderr, "[INV-7] FAIL state=%d want ToolUse\n", int(s.state)); return 1;
    }
    if (s.tool != QLatin1String("Bash")) {
        std::fprintf(stderr, "[INV-7] FAIL tool='%s' want 'Bash'\n",
                     qPrintable(s.tool)); return 1;
    }

    // Flip to Read — tool must update.
    ants_test::writeFile(path,
        R"({"type":"assistant","message":{"stop_reason":"tool_use","content":[{"type":"tool_use","name":"Read","input":{"file_path":"/tmp/x"}}]}}
)");
    tracker.forceRefreshForTest(pid);
    auto s2 = tracker.shellState(pid);
    if (s2.tool != QLatin1String("Read")) {
        std::fprintf(stderr, "[INV-7] FAIL tool post-flip='%s' want 'Read'\n",
                     qPrintable(s2.tool)); return 1;
    }

    return 0;
}

// ANTS-5089 — both periodic Claude-detection callers throttle the /proc orphan
// scan: they pass scanOrphans to findClaudeChildPid, keep it on while a Claude
// child is tracked (so an orphaned child never reads as exited), and otherwise
// count down kOrphanScanEveryPolls. Source-grep: the cadence needs real
// processes over several poll ticks to observe.
int checkOrphanScanCadence() {
    QFile trackerFile(QString::fromUtf8(ANTS_SOURCE_DIR "/src/claudetabtracker.cpp"));
    if (!trackerFile.open(QIODevice::ReadOnly)) {
        std::fprintf(stderr, "[ANTS-5089] FAIL cannot open the tracker or integration source\n");
        return 1;
    }
    const QByteArray tracker = trackerFile.readAll();
    const QByteArray ci = QByteArray::fromStdString(ants_test::slurpClaudeIntegration());
    const bool trackerOk =
        tracker.contains("ClaudeIntegration::findClaudeChildPid(entry.shellPid, scanOrphans") &&
        tracker.contains("entry.claudePid != 0 || entry.orphanScanCountdown <= 0") &&
        tracker.contains("ClaudeIntegration::kOrphanScanEveryPolls - 1");
    // The function's own skip is pinned here too: whether an orphaned child
    // is visible without the scan depends on the kernel reparenting it to a
    // live thread, so no behavioural fixture observes it portably.
    const bool pollOk =
        ci.contains("if (!scanOrphans) return 0;") &&
        ci.contains("findClaudeChildPid(m_shellPid, scanOrphans)") &&
        ci.contains("m_claudePid != 0 || m_orphanScanCountdown <= 0") &&
        ci.contains("kOrphanScanEveryPolls - 1");
    if (!trackerOk || !pollOk) {
        std::fprintf(stderr, "[ANTS-5089] FAIL orphan-scan cadence: tracker=%s poll=%s\n",
                     trackerOk ? "ok" : "missing", pollOk ? "ok" : "missing");
        return 1;
    }
    return 0;
}

// INV-8 Per-shell transcript path is project-cwd-scoped. Two cwds → two
// distinct project subdirs under ~/.claude/projects/ → sessionPathForCwd
// must return each subdir's own .jsonl, not collapse them onto whichever
// is system-wide newest. Source-grep + a round-trip on a synthetic
// projects directory.
int checkProjectCwdScopedTranscript() {
    // Source-grep half — confirm the tracker reads /proc/<pid>/cwd and
    // delegates to ClaudeIntegration::sessionPathForCwd, rather than
    // the pre-0.7.48 system-wide newest walk.
    {
        QFile f(QString::fromUtf8(ANTS_SOURCE_DIR "/src/claudetabtracker.cpp"));
        if (!f.open(QIODevice::ReadOnly)) {
            std::fprintf(stderr, "[INV-8] FAIL cannot open claudetabtracker.cpp\n");
            return 1;
        }
        const QByteArray src = f.readAll();
        if (!src.contains("ClaudeIntegration::sessionPathForCwd")) {
            std::fprintf(stderr, "[INV-8] FAIL tracker does not call sessionPathForCwd\n");
            return 1;
        }
        if (!src.contains("/proc/%1/cwd")) {
            std::fprintf(stderr, "[INV-8] FAIL tracker does not read /proc/<pid>/cwd\n");
            return 1;
        }
    }

    // Round-trip half — fake a ~/.claude/projects/ tree under a temp
    // HOME, drop two subdirs (encoded forms of two cwds), put a
    // .jsonl in each, and prove sessionPathForCwd routes each cwd to
    // its own subdir's file.
    QTemporaryDir tmp;
    if (!tmp.isValid()) { std::fprintf(stderr, "[INV-8] tmpdir fail\n"); return 1; }

    // ConfigPaths::claudeProjectsDir() reads $HOME — override it.
    ants_test::XdgGuard envGuard;
    envGuard.setEnv("HOME", tmp.path().toUtf8());
    envGuard.unsetEnv("CLAUDE_CONFIG_DIR");   // ANTS-7269 — it outranks HOME

    const QString projectsDir = tmp.path() + "/.claude/projects";
    QDir().mkpath(projectsDir);

    const QString cwdA = tmp.path() + "/work/projA";
    const QString cwdB = tmp.path() + "/work/projB";
    QDir().mkpath(cwdA);
    QDir().mkpath(cwdB);

    const QString encA = ClaudeIntegration::encodeProjectPath(cwdA);
    const QString encB = ClaudeIntegration::encodeProjectPath(cwdB);
    QDir().mkpath(projectsDir + "/" + encA);
    QDir().mkpath(projectsDir + "/" + encB);

    const QString jsonlA = projectsDir + "/" + encA + "/sessA.jsonl";
    const QString jsonlB = projectsDir + "/" + encB + "/sessB.jsonl";
    ants_test::writeFile(jsonlA, "{}\n");
    ants_test::writeFile(jsonlB, "{}\n");

    const QString gotA = ClaudeIntegration::sessionPathForCwd(cwdA);
    const QString gotB = ClaudeIntegration::sessionPathForCwd(cwdB);

    if (QFileInfo(gotA).canonicalFilePath() != QFileInfo(jsonlA).canonicalFilePath()) {
        std::fprintf(stderr, "[INV-8] FAIL cwdA → '%s' want '%s'\n",
                     qPrintable(gotA), qPrintable(jsonlA));
        return 1;
    }
    if (QFileInfo(gotB).canonicalFilePath() != QFileInfo(jsonlB).canonicalFilePath()) {
        std::fprintf(stderr, "[INV-8] FAIL cwdB → '%s' want '%s'\n",
                     qPrintable(gotB), qPrintable(jsonlB));
        return 1;
    }

    // Empty cwd → empty (ensures no accidental fallback to global newest
    // through this entry point).
    if (!ClaudeIntegration::sessionPathForCwd(QString()).isEmpty()) {
        std::fprintf(stderr, "[INV-8] FAIL empty cwd should resolve to empty\n");
        return 1;
    }

    return 0;
}

// Start a `claude`-named child (a symlink to sleep) and wait, without running
// the event loop, until its argv[0] is the fake claude. Before execve the
// child still carries this binary's argv, which also contains "claude".
// Returns its pid, or 0.
pid_t startFakeClaude(QProcess &proc, const QString &fakeClaude, const QString &cwd) {
    proc.setProgram(fakeClaude);
    proc.setArguments({QStringLiteral("30")});
    proc.setWorkingDirectory(cwd);
    proc.start();
    if (!proc.waitForStarted(3000)) return 0;
    const pid_t child = static_cast<pid_t>(proc.processId());
    for (int i = 0; i < 300; ++i) {
        QFile f(QStringLiteral("/proc/%1/cmdline").arg(child));
        if (f.open(QIODevice::ReadOnly)
                && QFileInfo(QString::fromLocal8Bit(f.readAll().split('\0').value(0)))
                           .fileName() == QFileInfo(fakeClaude).fileName())
            return child;
        QThread::msleep(10);
    }
    return 0;
}

// INV-10 (ANTS-5156) — a transcript created AFTER Claude is detected still
// binds. Claude Code creates its .jsonl only when the first message is sent,
// so the lookup at detection time finds nothing. The tracker must retry on
// each poll, and must not settle on another project's transcript meanwhile.
// Spawns a real `claude`-named child (a symlink to sleep): the defect lives
// in the detection path that forceRefreshForTest bypasses.
int checkTranscriptBindsAfterClaudeStarts() {
    const QString sleepBin = QStandardPaths::findExecutable(QStringLiteral("sleep"));
    if (sleepBin.isEmpty()) {
        std::fprintf(stderr, "[INV-10] no 'sleep' on PATH — skipping\n");
        return 0;
    }
    QTemporaryDir tmp;
    if (!tmp.isValid()) { std::fprintf(stderr, "[INV-10] tmpdir fail\n"); return 1; }

    // ConfigPaths::claudeProjectsDir() reads $HOME — override it.
    ants_test::XdgGuard envGuard;
    envGuard.setEnv("HOME", tmp.path().toUtf8());
    envGuard.unsetEnv("CLAUDE_CONFIG_DIR");   // ANTS-7269 — it outranks HOME

    const QString projectsDir = tmp.path() + "/.claude/projects";
    const QString cwd = tmp.path() + "/work/proj";
    const QString otherCwd = tmp.path() + "/work/other";
    QDir().mkpath(cwd);
    QDir().mkpath(otherCwd);
    QDir().mkpath(tmp.path() + "/bin");

    // Another project's transcript: the newest on disk, and idle. The
    // unscoped fallback bound a tab to exactly this and never let go.
    const QString otherDir = projectsDir + "/" +
        ClaudeIntegration::encodeProjectPath(QFileInfo(otherCwd).canonicalFilePath());
    QDir().mkpath(otherDir);
    ants_test::writeFile(otherDir + "/other.jsonl",
        R"({"type":"assistant","message":{"stop_reason":"end_turn","content":[{"type":"text","text":"other"}]}}
)");

    const QString fakeClaude = tmp.path() + "/bin/claude";
    if (!QFile::link(sleepBin, fakeClaude)) {
        std::fprintf(stderr, "[INV-10] FAIL could not symlink %s -> %s\n",
                     qUtf8Printable(fakeClaude), qUtf8Printable(sleepBin));
        return 1;
    }
    QProcess proc;
    auto stopProc = qScopeGuard([&]() {
        proc.kill();
        proc.waitForFinished(3000);
    });
    const pid_t child = startFakeClaude(proc, fakeClaude, cwd);
    if (child == 0) {
        std::fprintf(stderr, "[INV-10] FAIL fake claude did not start\n");
        return 1;
    }

    ClaudeTabTracker tracker;
    const pid_t shell = ::getpid();
    tracker.trackShell(shell);
    if (tracker.shellState(shell).state != ClaudeState::Idle) {
        std::fprintf(stderr, "[INV-10] FAIL before any transcript: state=%d want Idle\n",
                     int(tracker.shellState(shell).state));
        return 1;
    }

    // The session's own transcript appears later, carrying a tool call.
    const QString projDir = projectsDir + "/" +
        ClaudeIntegration::encodeProjectPath(QFileInfo(cwd).canonicalFilePath());
    QDir().mkpath(projDir);
    const QByteArray ts =
        QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs).toUtf8();
    ants_test::writeFile(projDir + "/session.jsonl",
        "{\"type\":\"assistant\",\"timestamp\":\"" + ts + "\",\"message\":"
        "{\"stop_reason\":\"tool_use\",\"content\":[{\"type\":\"tool_use\","
        "\"name\":\"Bash\",\"input\":{}}]}}\n");

    const bool bound = QTest::qWaitFor([&]() {
        return tracker.shellState(shell).state == ClaudeState::ToolUse;
    }, 8000);
    if (!bound) {
        std::fprintf(stderr, "[INV-10] FAIL a transcript created after detection "
                             "never bound: state=%d want ToolUse\n",
                     int(tracker.shellState(shell).state));
        return 1;
    }

    // INV-11 (ANTS-6747) — /clear starts a new session id, and a new
    // transcript, under the same Claude PID. Claude Code records the live
    // id in ~/.claude/sessions/<pid>.json; the tracker must follow it.
    // First settle the bound transcript on Idle, as a finished turn does.
    const QString oldPath = projDir + "/session.jsonl";
    {
        QFile f(oldPath);
        if (!f.open(QIODevice::Append)) {
            std::fprintf(stderr, "[INV-11] FAIL cannot append to the bound transcript\n");
            return 1;
        }
        f.write(R"({"type":"assistant","message":{"stop_reason":"end_turn","content":[{"type":"text","text":"done"}]}}
)");
    }
    if (!QTest::qWaitFor([&]() {
            return tracker.shellState(shell).state == ClaudeState::Idle;
        }, 8000)) {
        std::fprintf(stderr, "[INV-11] FAIL bound transcript never read Idle\n");
        return 1;
    }
    const QString newId = QStringLiteral("0a1b2c3d-1111-2222-3333-444455556666");
    const QString newPath = projDir + "/" + newId + ".jsonl";
    ants_test::writeFile(newPath,
        "{\"type\":\"assistant\",\"timestamp\":\"" + ts + "\",\"message\":"
        "{\"stop_reason\":\"tool_use\",\"content\":[{\"type\":\"tool_use\","
        "\"name\":\"Bash\",\"input\":{}}]}}\n");
    const QString sessionsDir = tmp.path() + "/.claude/sessions";
    QDir().mkpath(sessionsDir);
    ants_test::writeFile(sessionsDir + QStringLiteral("/%1.json").arg(child),
               "{\"pid\":" + QByteArray::number(child) + ",\"sessionId\":\"" +
                   newId.toUtf8() + "\",\"status\":\"busy\"}");
    const bool rebound = QTest::qWaitFor([&]() {
        return tracker.transcriptPath(shell) == newPath &&
               tracker.shellState(shell).state == ClaudeState::ToolUse;
    }, 8000);
    if (!rebound) {
        std::fprintf(stderr, "[INV-11] FAIL the tracker did not follow the new "
                             "session: path=%s state=%d want ToolUse\n",
                     qUtf8Printable(tracker.transcriptPath(shell)),
                     int(tracker.shellState(shell).state));
        return 1;
    }
    // The old path is released: a write to it must not move the tab's state.
    if (tracker.shellForSessionId(QStringLiteral("session")) != 0) {
        std::fprintf(stderr, "[INV-11] FAIL the old transcript still routes to the shell\n");
        return 1;
    }
    // A sessions file naming an id that is not a plain session id, or one
    // with no transcript on disk, leaves the binding alone.
    for (const char *bad : {"../../other/other", "ffffffff-0000-0000-0000-000000000000"}) {
        ants_test::writeFile(sessionsDir + QStringLiteral("/%1.json").arg(child),
                   QByteArray("{\"sessionId\":\"") + bad + "\"}");
        // The poll itself, without waiting for its timer.
        if (!QMetaObject::invokeMethod(&tracker, "pollAllShells", Qt::DirectConnection)) {
            std::fprintf(stderr, "[INV-11] FAIL pollAllShells is not invokable\n");
            return 1;
        }
        if (tracker.transcriptPath(shell) != newPath) {
            std::fprintf(stderr, "[INV-11] FAIL sessionId '%s' moved the binding to %s\n",
                         bad, qUtf8Printable(tracker.transcriptPath(shell)));
            return 1;
        }
    }
    return 0;
}

// INV-12 (ANTS-6627) — Claude exits and a new Claude starts in the same shell
// between two polls. The old process's transcript must be dropped, not kept
// for the new session. The event loop never runs between the two processes,
// so no poll can see the gap and clear the path the other way.
int checkRestartDropsOldTranscript() {
    const QString sleepBin = QStandardPaths::findExecutable(QStringLiteral("sleep"));
    if (sleepBin.isEmpty()) {
        std::fprintf(stderr, "[INV-12] no 'sleep' on PATH — skipping\n");
        return 0;
    }
    QTemporaryDir tmp;
    if (!tmp.isValid()) { std::fprintf(stderr, "[INV-12] tmpdir fail\n"); return 1; }
    // An empty ~/.claude, so the new process resolves no transcript.
    ants_test::XdgGuard envGuard;
    envGuard.setEnv("HOME", tmp.path().toUtf8());
    envGuard.unsetEnv("CLAUDE_CONFIG_DIR");   // ANTS-7269 — it outranks HOME
    const QString cwd = tmp.path() + "/work/proj";
    QDir().mkpath(cwd);
    QDir().mkpath(tmp.path() + "/bin");
    const QString fakeClaude = tmp.path() + "/bin/claude";
    if (!QFile::link(sleepBin, fakeClaude)) {
        std::fprintf(stderr, "[INV-12] FAIL could not symlink the fake claude\n");
        return 1;
    }

    QProcess first;
    auto stopFirst = qScopeGuard([&]() { first.kill(); first.waitForFinished(3000); });
    if (startFakeClaude(first, fakeClaude, cwd) == 0) {
        std::fprintf(stderr, "[INV-12] FAIL first fake claude did not start\n");
        return 1;
    }
    ClaudeTabTracker tracker;
    const pid_t shell = ::getpid();
    tracker.trackShell(shell);
    // The old session's transcript, mid tool call.
    const QString oldPath = tmp.path() + "/oldsession.jsonl";
    ants_test::writeFile(oldPath,
        R"({"type":"assistant","message":{"stop_reason":"tool_use","content":[{"type":"tool_use","name":"Bash","input":{}}]}}
)");
    tracker.forceRefreshForTest(shell, oldPath);
    if (tracker.shellState(shell).state != ClaudeState::ToolUse) {
        std::fprintf(stderr, "[INV-12] FAIL setup: state=%d want ToolUse\n",
                     int(tracker.shellState(shell).state));
        return 1;
    }

    first.kill();
    first.waitForFinished(3000);
    QProcess second;
    auto stopSecond = qScopeGuard([&]() { second.kill(); second.waitForFinished(3000); });
    if (startFakeClaude(second, fakeClaude, cwd) == 0) {
        std::fprintf(stderr, "[INV-12] FAIL second fake claude did not start\n");
        return 1;
    }
    tracker.trackShell(shell);   // the next poll's detection

    const ClaudeTabTracker::ShellState s = tracker.shellState(shell);
    if (!tracker.transcriptPath(shell).isEmpty() || s.state != ClaudeState::Idle
            || tracker.shellForSessionId(QStringLiteral("oldsession")) != 0) {
        std::fprintf(stderr, "[INV-12] FAIL the new Claude kept the old transcript: "
                             "path=%s state=%d want empty, Idle\n",
                     qUtf8Printable(tracker.transcriptPath(shell)), int(s.state));
        return 1;
    }
    return 0;
}

} // namespace

TEST(ClaudeTabStatusIndicator, Main) {
    int failures = 0;

    // INV-2 State mapping parity.
    struct Scenario {
        const char *label;
        const char *jsonl;
        ClaudeState expected;
        bool expectPlanMode;
    } kScenarios[] = {
        { "assistant-tool-use",
          R"({"type":"assistant","message":{"stop_reason":"tool_use","content":[{"type":"tool_use","name":"Bash","input":{}}]}}
{"type":"system","subtype":"turn_duration","ms":100}
)",
          ClaudeState::ToolUse, false },
        { "assistant-end-turn",
          R"({"type":"assistant","message":{"stop_reason":"end_turn","content":[{"type":"text","text":"ok"}]}}
{"type":"last-prompt","text":"hi"}
)",
          ClaudeState::Idle, false },
        { "assistant-streaming-null",
          R"({"type":"assistant","message":{"stop_reason":null,"content":[{"type":"text","text":"..."}]}}
)",
          ClaudeState::Thinking, false },
        { "user-tool-result",
          R"({"type":"user","message":{"content":[{"type":"tool_result","tool_use_id":"x","content":"ok"}]}}
)",
          ClaudeState::Thinking, false },
        { "plan-mode-entered",
          R"({"type":"assistant","message":{"stop_reason":"end_turn","content":[{"type":"text","text":"ok"}]}}
{"type":"permission-mode","permissionMode":"plan"}
)",
          ClaudeState::Idle, /*planMode=*/true },
    };
    for (const auto &s : kScenarios) {
        failures += checkTranscriptMapping(s.label, s.jsonl, s.expected, s.expectPlanMode);
    }

    failures += checkMultiShellIndependence();
    failures += checkAwaitingInputOverride();
    failures += checkUntrackReleasesResources();
    failures += checkPlanModeLatching();
    failures += checkSessionIdRouting();
    failures += checkBashToolSurfacing();
    failures += checkOrphanScanCadence();

    if (failures) {
        std::fprintf(stderr, "\n%d check(s) failed\n", failures);
        FAIL();
    }
}

// The checks that start processes and wait on timers, apart from Main so a
// flake in them does not report the whole tracker contract red.
TEST(ClaudeTabStatusIndicator, ProcessBackedBinding) {
    int failures = 0;
    failures += checkProjectCwdScopedTranscript();
    failures += checkTranscriptBindsAfterClaudeStarts();
    failures += checkRestartDropsOldTranscript();
    ASSERT_EQ(failures, 0);
}

// INV-4 — a Claude that is gone waits for nothing, however it ended.
TEST(ClaudeTabStatusIndicator, Inv4AnEndedClaudeWaitsForNothing) {
    const QString sleepBin = QStandardPaths::findExecutable(QStringLiteral("sleep"));
    if (sleepBin.isEmpty()) GTEST_SKIP() << "no 'sleep' on PATH";
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ants_test::XdgGuard envGuard;
    envGuard.setEnv("HOME", tmp.path().toUtf8());
    envGuard.unsetEnv("CLAUDE_CONFIG_DIR");   // ANTS-7269 — it outranks HOME
    const QString fakeClaude = tmp.filePath(QStringLiteral("claude"));
    ASSERT_TRUE(QFile::link(sleepBin, fakeClaude));
    QProcess proc;
    const auto stopProc = qScopeGuard([&]() {
        proc.kill();
        proc.waitForFinished(3000);
    });
    ASSERT_NE(startFakeClaude(proc, fakeClaude, tmp.path()), 0);

    ClaudeTabTracker tracker;
    const pid_t shell = ::getpid();
    tracker.trackShell(shell);
    tracker.markShellAwaitingInput(shell, true, QStringLiteral("Bash(ls)"));
    const auto poll = [&tracker]() {
        return QMetaObject::invokeMethod(&tracker, "pollAllShells", Qt::DirectConnection);
    };
    ASSERT_TRUE(poll());
    EXPECT_TRUE(tracker.shellState(shell).awaitingInput) << "Claude still runs and still waits";

    proc.kill();   // no hook and no redraw says the prompt went away
    ASSERT_TRUE(proc.waitForFinished(3000));
    ASSERT_TRUE(poll());
    EXPECT_FALSE(tracker.shellState(shell).awaitingInput);
    EXPECT_TRUE(tracker.shellState(shell).awaitingRule.isEmpty());
}

// Spec MUSTs 4 and 5 — the wiring lives in the status bar and MainWindow.
TEST(ClaudeTabStatusIndicator, ConfigGateAndTabSwitchKeepEntries) {
    const std::string csw = ants_test::slurpClaudeStatusWidgets();
    EXPECT_NE(csw.find("!m_tabIndicatorEnabledProvider()) return ind;"), std::string::npos)
        << "the config toggle no longer gates the tab dot";
    const std::string mw = ants_test::slurpMainWindow();
    EXPECT_NE(mw.find("return m_config.claudeTabStatusIndicator();"), std::string::npos)
        << "the gate is not fed from claude_tab_status_indicator";
    const std::string refresh = ants_test::slurpFunctionBody(
        mw, "void MainWindow::refreshStatusBarForActiveTab()");
    ASSERT_FALSE(refresh.empty());
    EXPECT_EQ(refresh.find("untrackShell("), std::string::npos)
        << "a tab switch must keep every tab's entry";
}


// INV-13 (ANTS-7269) — with $CLAUDE_CONFIG_DIR set, Claude Code writes its
// transcripts under it, so the tab-status lookup must look there, as
// session_cost and the load hint do.
TEST(ClaudeTabStatusIndicator, Ants7269ConfigDirLocatesTranscripts) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ants_test::XdgGuard envGuard;
    envGuard.setEnv("HOME", (tmp.path() + "/home").toUtf8());
    envGuard.setEnv("CLAUDE_CONFIG_DIR", (tmp.path() + "/cfg").toUtf8());

    const QString cwd = tmp.path() + "/work/proj";
    QDir().mkpath(cwd);
    const QString dir = tmp.path() + "/cfg/projects/"
                      + ClaudeIntegration::encodeProjectPath(cwd);
    QDir().mkpath(dir);
    const QString jsonl = dir + "/sess.jsonl";
    ants_test::writeFile(jsonl, "{}\n");

    const QString got = ClaudeIntegration::sessionPathForCwd(cwd);
    EXPECT_EQ(QFileInfo(got).canonicalFilePath().toStdString(),
              QFileInfo(jsonl).canonicalFilePath().toStdString())
        << "the transcript under $CLAUDE_CONFIG_DIR/projects was not found";

    // The session records and the settings file sit beside it.
    EXPECT_EQ(ConfigPaths::claudeSessionsDir(), tmp.path() + "/cfg/sessions");
    EXPECT_EQ(ConfigPaths::claudeSettingsJson(), tmp.path() + "/cfg/settings.json");
    envGuard.unsetEnv("CLAUDE_CONFIG_DIR");
    EXPECT_EQ(ConfigPaths::claudeSettingsJson(), tmp.path() + "/home/.claude/settings.json");
}

// INV-14 (ANTS-7269) — a tab switch releases every watched transcript, as
// the not-found and PID-change paths do, not only the bound one. A switch to a
// live shell polls at once and the poll releases them, so the case that shows
// it is a switch to no shell (PID 0), where no poll runs.
TEST(ClaudeTabStatusIndicator, Ants7269TabSwitchUnwatchesEveryTranscript) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString a = tmp.path() + "/a.jsonl";
    const QString b = tmp.path() + "/b.jsonl";
    ants_test::writeFile(a, "{}\n");
    ants_test::writeFile(b, "{}\n");

    ClaudeIntegration ci;
    ci.setShellPid(1111111);
    ci.setTranscriptPathForTest(a);
    ci.watchTranscriptForTest(a);
    ci.watchTranscriptForTest(b);
    ASSERT_EQ(ci.watchedTranscriptsForTest().size(), 2);

    ci.setShellPid(0);
    EXPECT_TRUE(ci.watchedTranscriptsForTest().isEmpty())
        << "still watched after the tab switch: "
        << ci.watchedTranscriptsForTest().join(", ").toStdString();
}
