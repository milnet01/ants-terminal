// Feature-conformance test for tests/features/claude_question_prompt_dot/spec.md
// (ANTS-1858).
//
// INV-1..4 lock scanner + GUI-lambda wiring that needs a PTY-backed grid +
// a live QStatusBar, so they are asserted by source-scrape (same approach
// as claude_prompt_lifecycle). INV-5 (tracker awaiting overlay) is
// exercised behaviourally through the real ClaudeTabTracker API.
//
// Exit 0 = all invariants hold.

#include "claudepromptdetect.h"
#include "claudetabtracker.h"
#include "terminalgrid.h"
#include "terminalwidget.h"
#include "vtparser.h"

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"

#include <QFile>
#include <QSignalSpy>
#include <QTemporaryDir>

#include <cstring>
#include <unistd.h>
#include <string>

#ifndef ANTS_SOURCE_DIR
#error "ANTS_SOURCE_DIR compile definition required"
#endif

namespace {


// Substring from the first `begin` marker to the first `end` after it.
std::string between(const std::string &src, const std::string &begin,
                    const std::string &end) {
    const auto b = src.find(begin);
    if (b == std::string::npos) return {};
    const auto e = src.find(end, b + begin.size());
    if (e == std::string::npos) return {};
    return src.substr(b, e - b);
}

bool contains(const std::string &h, const std::string &n) {
    return h.find(n) != std::string::npos;
}

// A shell-less TerminalWidget fed bytes the way the PTY path feeds them, with
// spies on the question signals. Ten rows, inside the scan's lookback.
struct ScanHarness {
    TerminalWidget w;
    VtParser parser{[this](const VtAction &a) { w.grid()->processAction(a); }};
    QSignalSpy detected{&w, &TerminalWidget::claudeQuestionDetected};
    QSignalSpy cleared{&w, &TerminalWidget::claudeQuestionCleared};
    ScanHarness() { w.grid()->resize(10, 80); }
    void feed(const char *s) { parser.feed(s, int(std::strlen(s))); }
    void scan(int times = 1) {
        for (int i = 0; i < times; ++i) w.scanClaudePromptForTest();
    }
};

// Today's footer, as Claude Code 2.1 prints it.
constexpr const char *kFooter =
    "\xe2\x86\x91/\xe2\x86\x93 to navigate \xc2\xb7 enter to select "
    "\xc2\xb7 esc to cancel\r\n";

}  // namespace

// INV-1..3 — scanner branch: footer anchor, permission exclusion, signals,
// debounce.
TEST(ClaudeQuestionPromptDot, ScannerDetectsSelectionFooter) {
    const std::string tw = ants_test::slurpFile(ANTS_SOURCE_DIR "/src/terminalwidget.cpp");
    const std::string scan = between(tw,
        "void TerminalWidget::checkForClaudePermissionPrompt()",
        "// Claude Code permission prompts have this structure");
    ASSERT_FALSE(scan.empty()) << "question branch region not found";

    EXPECT_TRUE(contains(scan, "ClaudePromptDetect::containsQuestionAnchor(text)"))
        << "INV-1: anchors on the selection footer";
    EXPECT_TRUE(contains(scan, "emit claudeQuestionDetected()"))
        << "INV-1: emits the rule-less question-detected signal";
    EXPECT_TRUE(contains(scan, "emit claudeQuestionCleared()"))
        << "INV-3: emits the cleared signal on the debounce path";
    EXPECT_TRUE(contains(scan, "questionFooter && !permFooter"))
        << "INV-2: permission prompt wins — question fires only when no "
           "permission footer is present";
    EXPECT_TRUE(contains(scan, "m_claudeQuestionMissedCount >= kMissedScansToRetract"))
        << "INV-3: the permission footer's consecutive-miss debounce before clearing";
    const std::string hdr = ants_test::slurpFile(ANTS_SOURCE_DIR "/src/terminalwidget.h");
    EXPECT_TRUE(contains(hdr, "static constexpr int kMissedScansToRetract = 3;"))
        << "INV-3: N=3, one constant for both detectors (ANTS-7397)";
}

// INV-1 — the footer anchor matches whatever case Claude Code prints it in.
// The 2026-12 footer is all lowercase; the scan matched only "Enter", so the
// focused tab stayed dark through every question.
TEST(ClaudeQuestionPromptDot, FooterAnchorIgnoresCase) {
    EXPECT_TRUE(ClaudePromptDetect::containsQuestionAnchor(QString::fromUtf8(
        "↑/↓ to navigate · enter to select · esc to cancel")))
        << "INV-1: today's lowercase footer is a question";
    EXPECT_TRUE(ClaudePromptDetect::containsQuestionAnchor(QString::fromUtf8(
        "Enter to select · ↑/↓ to navigate · Esc to cancel")))
        << "INV-1: the earlier capitalised footer is still a question";
    EXPECT_FALSE(ClaudePromptDetect::containsQuestionAnchor(
        QStringLiteral("press enter to continue")))
        << "INV-1: a line without the anchor is not a question";
}

// INV-1 — the scan lights the tab for today's lowercase footer on screen.
TEST(ClaudeQuestionPromptDot, Ants7917LowercaseFooterOnScreenLightsTheTab) {
    ScanHarness h;
    h.feed(kFooter);
    h.scan();
    EXPECT_EQ(h.detected.count(), 1) << "INV-1: the footer on screen lit nothing";
}

// INV-10 — a question a hook lit stays lit while the screen shows no footer
// the scan can read, and a hook ends it.
TEST(ClaudeQuestionPromptDot, Ants7917HookLitQuestionOutlastsTheScan) {
    ScanHarness h;
    h.w.markClaudeQuestionPending();
    EXPECT_EQ(h.detected.count(), 1) << "INV-10: a hook's question lit nothing";
    h.w.markClaudeQuestionPending();
    EXPECT_EQ(h.detected.count(), 1) << "INV-10: a second hook lit it twice";
    h.scan(5);
    EXPECT_EQ(h.cleared.count(), 0)
        << "INV-10: the scan cleared a question it never saw";
    h.w.clearClaudeQuestionPrompt();
    EXPECT_EQ(h.cleared.count(), 1) << "INV-10: the hook's end did not clear it";
    EXPECT_FALSE(h.w.claudeQuestionActive());
}

// INV-10 — once the scan has seen the question, its footer leaving clears it,
// as before.
TEST(ClaudeQuestionPromptDot, Ants7917SeenQuestionClearsWhenItsFooterGoes) {
    ScanHarness h;
    h.w.markClaudeQuestionPending();
    h.feed(kFooter);
    h.scan();
    h.feed("\x1b[2J");
    h.scan(3);
    EXPECT_EQ(h.cleared.count(), 1)
        << "INV-10: the footer left the screen and the question stayed lit";
}

// INV-10 — each tab takes a question's start and end only from its own
// Claude's session.
TEST(ClaudeQuestionPromptDot, Ants7917HookRoutesByItsSession) {
    const std::string mw = ants_test::slurpMainWindow();
    const std::string route = between(mw,
        "&ClaudeIntegration::questionPending", "&ClaudeTabTracker::shellStateChanged");
    ASSERT_FALSE(route.empty()) << "INV-10: questionPending is not connected";
    EXPECT_TRUE(contains(route, "shellForSessionId(sessionId)"))
        << "INV-10: routed by the hook's own session id";
    EXPECT_TRUE(contains(route, "owner <= 0 || owner != terminal->shellPid()"))
        << "INV-10: a tab acts on another tab's session, or on none";
    EXPECT_TRUE(contains(route, "markClaudeQuestionPending()"));
    EXPECT_TRUE(contains(route, "clearClaudeQuestionPrompt()"));
    const std::string gone = between(mw,
        "&ClaudeTabTracker::shellStateChanged,\n                terminal",
        "void MainWindow::firePluginTabEvent");
    EXPECT_TRUE(contains(gone, "ClaudeState::NotRunning")
                && contains(gone, "clearClaudeQuestionPrompt()"))
        << "INV-10: a question stays lit after its tab's Claude has gone";
}

// INV-4 — mainwindow handler lights dot + label, creates NO button.
TEST(ClaudeQuestionPromptDot, MainwindowWiringNoButton) {
    const std::string mw = ants_test::slurpMainWindow();

    const std::string detected = between(mw,
        "&TerminalWidget::claudeQuestionDetected",
        "&TerminalWidget::claudeQuestionCleared");
    ASSERT_FALSE(detected.empty())
        << "claudeQuestionDetected connect region not found";
    EXPECT_TRUE(contains(detected, "markShellAwaitingInput(pid, true)"))
        << "INV-4: detected handler lights the awaiting-input dot";
    EXPECT_TRUE(contains(detected, "setPromptActive(true)"))
        << "INV-4: detected handler sets the 'Claude: prompting' label";
    EXPECT_FALSE(contains(detected, "claudeAllowBtn"))
        << "INV-4: a question has no allowlist rule — no Add-to-allowlist "
           "button";
    EXPECT_FALSE(contains(detected, "Add to allowlist"))
        << "INV-4: no allowlist button in the question path";

    const std::string cleared = between(mw,
        "&TerminalWidget::claudeQuestionCleared",
        "void MainWindow::newTab()");
    ASSERT_FALSE(cleared.empty())
        << "claudeQuestionCleared connect region not found";
    EXPECT_TRUE(contains(cleared, "markShellAwaitingInput(pid, false)"))
        << "INV-4: cleared handler drops the awaiting-input dot";
}

// INV-9 — a question on a background tab lights that tab's dot. The scanner
// fires once per question, so a handler that drops an unfocused tab's signal
// leaves the dot dark even after the user switches to the tab.
TEST(ClaudeQuestionPromptDot, BackgroundTabQuestionLightsItsDot) {
    const std::string mw = ants_test::slurpMainWindow();
    const std::string detected = between(mw,
        "&TerminalWidget::claudeQuestionDetected",
        "&TerminalWidget::claudeQuestionCleared");
    ASSERT_FALSE(detected.empty())
        << "claudeQuestionDetected connect region not found";
    EXPECT_FALSE(contains(detected, "focusedTerminal()"))
        << "INV-9: the detected handler is gated on the focused terminal";
    EXPECT_FALSE(contains(detected, "currentTerminal()"))
        << "INV-9: the detected handler is gated on the current terminal";
}

// INV-6 — reliable hook-driven clear belt (toolFinished + sessionStopped),
// mirroring the permission path, since the footer debounce can't complete.
TEST(ClaudeQuestionPromptDot, HookClearBeltWired) {
    const std::string mw = ants_test::slurpMainWindow();
    const std::string belt = between(mw,
        "&TerminalWidget::claudeQuestionCleared",
        "void MainWindow::newTab()");
    ASSERT_FALSE(belt.empty()) << "question-clear region not found";

    EXPECT_TRUE(contains(belt, "ClaudeIntegration::toolFinished"))
        << "INV-6: PostToolUse (toolFinished) clears the question dot on "
           "answer";
    EXPECT_TRUE(contains(belt, "ClaudeIntegration::sessionStopped"))
        << "INV-6: Stop (sessionStopped) clears the question dot at "
           "end-of-turn";
    EXPECT_TRUE(contains(belt, "clearClaudeQuestionPrompt()"))
        << "INV-6: both belt signals route through clearClaudeQuestionPrompt";
    // ANTS-6636 — every terminal hears the belt; only the hook session's
    // owner clears, or the focused tab's PostToolUse clears another tab's dot.
    EXPECT_TRUE(contains(belt, "shellForSessionId(") &&
                contains(belt, "lastHookSessionId()"))
        << "INV-6: the belt clears every terminal's question dot, not only "
           "the one whose shell owns the hook's session";
    EXPECT_TRUE(contains(belt, "if (ownsHookSession()) terminal->clearClaudeQuestionPrompt();"))
        << "INV-6: the belt's clear is not gated on the session's owner";
}

// INV-7 — clearClaudeQuestionPrompt resets the sticky flag and routes
// through the shared cleared signal (no next-question desync).
TEST(ClaudeQuestionPromptDot, ClearResetsStickyFlag) {
    const std::string tw = ants_test::slurpFile(ANTS_SOURCE_DIR "/src/terminalwidget.cpp");
    const std::string body = between(tw,
        "void TerminalWidget::clearClaudeQuestionPrompt()",
        "// --- Write command to PTY ---");
    ASSERT_FALSE(body.empty())
        << "INV-7: clearClaudeQuestionPrompt definition not found";

    EXPECT_TRUE(contains(body, "if (!m_claudeQuestionActive)"))
        << "INV-7: no-ops unless a question is active";
    EXPECT_TRUE(contains(body, "m_claudeQuestionActive = false"))
        << "INV-7: resets the sticky flag so the next question re-lights";
    EXPECT_TRUE(contains(body, "m_claudeQuestionMissedCount = 0"))
        << "INV-7: resets the debounce miss counter";
    EXPECT_TRUE(contains(body, "emit claudeQuestionCleared()"))
        << "INV-7: routes through the shared cleared signal";
}

// INV-8 — the detect timer is throttled (fires during continuous output),
// not a trailing-edge debounce that a bare .start() resets every batch.
TEST(ClaudeQuestionPromptDot, DetectTimerIsThrottled) {
    const std::string tw = ants_test::slurpFile(ANTS_SOURCE_DIR "/src/terminalwidget.cpp");

    EXPECT_TRUE(contains(tw, "if (!m_claudeDetectTimer.isActive())"))
        << "INV-8: timer is started only when idle (throttle), so the "
           "scanner runs during continuous spinner output";
    // The bare trailing-edge form must be gone — it never fires while
    // Claude streams output faster than the 300ms interval.
    EXPECT_FALSE(contains(tw, "\n    m_claudeDetectTimer.start();"))
        << "INV-8: no bare unconditional .start() on the output path";
    // At any indentation: every restart sits directly under the guard.
    const std::string call = "m_claudeDetectTimer.start(";
    int starts = 0;
    for (auto at = tw.find(call); at != std::string::npos; at = tw.find(call, at + 1)) {
        ++starts;
        const auto end = tw.find_last_not_of(" \t\r\n{", at - 1);
        const std::string guard = "if (!m_claudeDetectTimer.isActive())";
        EXPECT_TRUE(end + 1 >= guard.size() &&
                    tw.compare(end + 1 - guard.size(), guard.size(), guard) == 0)
            << "INV-8: an unguarded restart of the detect timer";
    }
    EXPECT_GE(starts, 1) << "INV-8: the detect timer is never started";
}

// INV-5 — tracker awaiting overlay (no rule) drives the red glyph.
TEST(ClaudeQuestionPromptDot, AwaitingOverlayNoRule) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString path = tmp.path() + "/s.jsonl";
    QFile f(path);
    ASSERT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
    f.write(R"({"type":"assistant","message":{"stop_reason":"tool_use","content":[{"type":"tool_use","name":"AskUserQuestion","input":{}}]}}
)");
    f.close();

    ClaudeTabTracker tracker;
    const pid_t kPid = 5151;
    tracker.forceRefreshForTest(kPid, path);

    // A question carries no allowlist rule — the 2-arg overlay.
    tracker.markShellAwaitingInput(kPid, true);
    auto s1 = tracker.shellState(kPid);
    EXPECT_TRUE(s1.awaitingInput)
        << "INV-5: awaitingInput overlay set (glyph provider → red)";
    EXPECT_TRUE(s1.awaitingRule.isEmpty())
        << "INV-5: a question sets no awaitingRule";

    tracker.markShellAwaitingInput(kPid, false);
    EXPECT_FALSE(tracker.shellState(kPid).awaitingInput)
        << "INV-5: answering clears the overlay";
}

// INV-11 — Claude Code's status file: "waiting" is true, "busy" and "idle"
// are false, and anything else (no file, no field, another value, a reused
// PID) gives nothing. This test process stands in for Claude: its own PID and
// its real start time from /proc.
TEST(ClaudeQuestionPromptDot, Ants7918SessionStatusFileReadsWaiting) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const pid_t pid = ::getpid();
    const auto started = ClaudeIntegration::processStartTicks(pid);
    ASSERT_TRUE(started.has_value());
    const QString procStart = QString::number(*started);
    auto writeFile = [&](const QByteArray &body) {
        QFile f(QStringLiteral("%1/%2.json").arg(dir.path()).arg(int(pid)));
        ASSERT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write(body);
    };
    auto session = [&](const QString &status, const QString &start) {
        return QStringLiteral(R"({"pid":%1,"procStart":"%2","status":"%3"})")
            .arg(int(pid)).arg(start, status).toUtf8();
    };
    auto read = [&] { return ClaudeIntegration::sessionWaiting(pid, dir.path()); };

    EXPECT_FALSE(read().has_value()) << "INV-11: no file read as a status";
    writeFile(session(QStringLiteral("waiting"), procStart));
    EXPECT_EQ(read(), std::optional<bool>(true)) << "INV-11: waiting";
    writeFile(session(QStringLiteral("busy"), procStart));
    EXPECT_EQ(read(), std::optional<bool>(false)) << "INV-11: busy";
    writeFile(session(QStringLiteral("idle"), procStart));
    EXPECT_EQ(read(), std::optional<bool>(false)) << "INV-11: idle";
    writeFile(session(QStringLiteral("thinking"), procStart));
    EXPECT_FALSE(read().has_value()) << "INV-11: an unknown value is read as one";
    writeFile(QStringLiteral(R"({"procStart":"%1"})").arg(procStart).toUtf8());
    EXPECT_FALSE(read().has_value()) << "INV-11: no status field is read as one";
    writeFile(session(QStringLiteral("waiting"), QString::number(*started + 1)));
    EXPECT_FALSE(read().has_value())
        << "INV-11: a file left by an earlier process with this PID is believed";
}

// INV-11 — the tracker emits claudeWaitingChanged only when the value
// changes, and an unknown status changes nothing.
TEST(ClaudeQuestionPromptDot, Ants7918TrackerEmitsOnlyWaitingEdges) {
    ClaudeTabTracker tracker;
    const pid_t kPid = 5152;
    tracker.trackShell(kPid);
    QSignalSpy spy(&tracker, &ClaudeTabTracker::claudeWaitingChanged);
    tracker.noteSessionWaiting(kPid, std::nullopt);
    tracker.noteSessionWaiting(kPid, false);
    EXPECT_EQ(spy.count(), 0) << "INV-11: no change, yet a signal";
    tracker.noteSessionWaiting(kPid, true);
    tracker.noteSessionWaiting(kPid, true);
    tracker.noteSessionWaiting(kPid, std::nullopt);
    ASSERT_EQ(spy.count(), 1) << "INV-11: one start of waiting, one signal";
    EXPECT_EQ(spy.at(0).at(0).value<pid_t>(), kPid);
    EXPECT_TRUE(spy.at(0).at(1).toBool());
    tracker.noteSessionWaiting(kPid, false);
    ASSERT_EQ(spy.count(), 2) << "INV-11: the end of waiting sent nothing";
    EXPECT_FALSE(spy.at(1).at(1).toBool());
    tracker.noteSessionWaiting(4242, true);
    EXPECT_EQ(spy.count(), 2) << "INV-11: an untracked shell sent a signal";
}

// INV-11 — each tab acts on its own shell's status, and a permission prompt
// already lighting the tab is left alone.
TEST(ClaudeQuestionPromptDot, Ants7918StatusRoutesToItsOwnTab) {
    const std::string mw = ants_test::slurpMainWindow();
    const std::string route = between(mw,
        "&ClaudeTabTracker::claudeWaitingChanged", "});");
    ASSERT_FALSE(route.empty()) << "INV-11: claudeWaitingChanged is not connected";
    EXPECT_TRUE(contains(route, "pid != terminal->shellPid()"))
        << "INV-11: a tab acts on another tab's status";
    EXPECT_TRUE(contains(route, "shellState(pid).awaitingInput"))
        << "INV-11: a permission prompt's rule is overwritten";
    EXPECT_TRUE(contains(route,
        "if (waiting && !m_claudeTabTracker->shellState(pid).awaitingInput)\n"
        "                terminal->markClaudeQuestionPending();"))
        << "INV-11: the start of waiting does not light the question";
    EXPECT_TRUE(contains(route,
        "else if (!waiting)\n                terminal->clearClaudeQuestionPrompt();"))
        << "INV-11: the end of waiting does not clear the question";
}
