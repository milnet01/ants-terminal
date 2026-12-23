// Claude Code background-tasks button invariants. Source-grep harness.
// See spec.md for the contract (INV-1 through INV-10).

#include <cstdio>
#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"
#include <regex>
#include <string>

// ANTS-1840 — behavioral half: sweepLiveness un-latch. Drives the real
// ClaudeBgTaskTracker (the rest of this file is source-grep).
#include "claudebgtasks.h"
// ANTS-5049 — behavioral half: dialog-outlives-tracker. Drives a real
// ClaudeBgTasksDialog against a real ClaudeBgTaskTracker, offscreen.
#include "claudebgtasksdialog.h"
#include <QApplication>
#include <QDateTime>
#include <QDir>
#include <QEvent>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPointer>
#include <QPushButton>
#include <QSignalSpy>
#include <QStringLiteral>
#include <QTemporaryDir>
#include <utime.h>

#ifndef SRC_BGTASKS_CPP_PATH
#error "SRC_BGTASKS_CPP_PATH compile definition required"
#endif
#ifndef SRC_BGTASKS_H_PATH
#error "SRC_BGTASKS_H_PATH compile definition required"
#endif
#ifndef SRC_BGDIALOG_CPP_PATH
#error "SRC_BGDIALOG_CPP_PATH compile definition required"
#endif
#ifndef SRC_BGDIALOG_H_PATH
#error "SRC_BGDIALOG_H_PATH compile definition required"
#endif
#ifndef ANTS_MAINWINDOW_SOURCES
#error "ANTS_MAINWINDOW_SOURCES compile definition required"
#endif
#ifndef SRC_CMAKELISTS_TXT_PATH
#error "SRC_CMAKELISTS_TXT_PATH compile definition required"
#endif
#ifndef ANTS_CLAUDEINTEGRATION_SOURCES
#error "ANTS_CLAUDEINTEGRATION_SOURCES compile definition required"
#endif
#ifndef SRC_CLAUDE_INTEGRATION_H_PATH
#error "SRC_CLAUDE_INTEGRATION_H_PATH compile definition required"
#endif
// ANTS-1146 — refreshBgTasksButton + the bg-tasks button construction
// + clicked-connect all moved into ClaudeStatusBarController; this
// test re-points its INV-5/6/11(c)/12(c) checks at the new TU.
#ifndef ANTS_CLAUDESTATUSWIDGETS_SOURCES
#error "ANTS_CLAUDESTATUSWIDGETS_SOURCES compile definition required"
#endif


// Extract a function body from a translation unit by signature prefix.
// Returns substring from the first matching signature to the next
// `\nvoid ` (heuristic — good enough for our top-level free / member
// functions in the project; the body never contains a top-level void).
static std::string functionBody(const std::string &src, const std::string &sig) {
    const auto start = src.find(sig);
    if (start == std::string::npos) return {};
    const auto next = src.find("\nvoid ", start + sig.size());
    return src.substr(start, next == std::string::npos ? std::string::npos
                                                       : next - start);
}

TEST(ClaudeBgTasksButton, Main) {
    int failures = 0;

    const std::string bgcpp = ants_test::slurpFile(SRC_BGTASKS_CPP_PATH);
    const std::string bgh   = ants_test::slurpFile(SRC_BGTASKS_H_PATH);
    // ANTS-6228 — the binding, watch, rescan and poll live in the base both
    // trackers share.
    const std::string trcpp = ants_test::slurpFile(SRC_TRANSCRIPT_TRACKER_CPP_PATH);
    const std::string trh   = ants_test::slurpFile(SRC_TRANSCRIPT_TRACKER_H_PATH);
    const std::string dlgcpp = ants_test::slurpFile(SRC_BGDIALOG_CPP_PATH);
    const std::string dlgh   = ants_test::slurpFile(SRC_BGDIALOG_H_PATH);
    const std::string mw     = ants_test::slurpMainWindow();
    const std::string cml    = ants_test::slurpFile(SRC_CMAKELISTS_TXT_PATH);
    const std::string cicpp  = ants_test::slurpClaudeIntegration();
    const std::string cih    = ants_test::slurpFile(SRC_CLAUDE_INTEGRATION_H_PATH);
    const std::string csw    = ants_test::slurpClaudeStatusWidgets();

    auto fail = [&](const char *msg) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        ++failures;
    };

    // INV-1: parser references run_in_background.
    if (bgcpp.find("run_in_background") == std::string::npos) {
        fail("INV-1: claudebgtasks.cpp must reference the "
             "`run_in_background` JSON key — that's the signal that "
             "marks a tool_use as a background task. Without it the "
             "parser never sees any starts and the tracker is empty");
    }

    // INV-2: parser references backgroundTaskId.
    if (bgcpp.find("backgroundTaskId") == std::string::npos) {
        fail("INV-2: claudebgtasks.cpp must reference the "
             "`backgroundTaskId` field — without it the parser cannot "
             "map a launch to its output path or completion event");
    }

    // INV-3: tracker declares + emits tasksChanged, through the shared base.
    if (bgh.find("public ClaudeTranscriptTrackerOf<") == std::string::npos) {
        fail("INV-3: ClaudeBgTaskTracker must derive from "
             "ClaudeTranscriptTrackerOf, which carries tasksChanged, "
             "rescan and the transcript watch");
    }
    if (trh.find("void tasksChanged()") == std::string::npos) {
        fail("INV-3: ClaudeTranscriptTracker must declare a "
             "`void tasksChanged()` signal — the button and dialog "
             "depend on it to live-update");
    }
    if (trcpp.find("emit tasksChanged()") == std::string::npos) {
        fail("INV-3: ClaudeTranscriptTracker::rescan must "
             "`emit tasksChanged()` when the task-list shape changes");
    }

    // INV-4: tracker watches its transcript through the shared hub
    // (ANTS-1285).
    if (trcpp.find("&ClaudeTranscriptWatch::changed") == std::string::npos) {
        fail("INV-4: ClaudeTranscriptTracker must connect to "
             "ClaudeTranscriptWatch::changed — pure polling drops live "
             "tail events for in-flight transcript writes");
    }
    if (trcpp.find("ClaudeTranscriptWatch::instance().acquire(") == std::string::npos) {
        fail("INV-4: ClaudeTranscriptTracker must subscribe its transcript "
             "to ClaudeTranscriptWatch when the path is set");
    }

    // INV-5: status-bar button hidden when no tasks running.
    // ANTS-1146 — function moved to ClaudeStatusBarController.
    const std::string body = functionBody(csw,
        "void ClaudeStatusBarController::refreshBgTasksButton()");
    if (body.empty()) {
        fail("INV-5: cannot locate ClaudeStatusBarController::refreshBgTasksButton in claudestatuswidgets.cpp");
    } else {
        std::regex hideGuard(
            R"(if\s*\(\s*running\s*<=\s*0\s*\)[^}]*?->hide\s*\(\s*\))");
        if (!std::regex_search(body, hideGuard)) {
            fail("INV-5: refreshBgTasksButton must hide the button "
                 "when runningCount() <= 0 — otherwise the button stays "
                 "visible after every task finishes");
        }
    }

    // INV-6: button connected to showBgTasksDialog, which shows the
    // ClaudeBgTasksDialog.
    if (mw.find("showBgTasksDialog") == std::string::npos) {
        fail("INV-6: mainwindow.cpp must define a `showBgTasksDialog` "
             "slot wired to the bg-tasks button click");
    }
    const std::string showBody = functionBody(mw,
        "void MainWindow::showBgTasksDialog()");
    if (showBody.empty()) {
        fail("INV-6: cannot locate MainWindow::showBgTasksDialog");
    } else {
        if (showBody.find("new ClaudeBgTasksDialog") == std::string::npos) {
            fail("INV-6: showBgTasksDialog must construct a "
                 "`new ClaudeBgTasksDialog(...)` — without this the "
                 "button click is a no-op");
        }
        if (showBody.find("->show()") == std::string::npos) {
            fail("INV-6: showBgTasksDialog must call `dlg->show()`");
        }
    }
    // The signal-connect path. ANTS-1146 — the click is now relayed
    // by ClaudeStatusBarController::bgTasksClicked, which MainWindow
    // connects to its showBgTasksDialog slot (so the user-facing
    // contract survives byte-for-byte). The clicked → bgTasksClicked
    // hop lives in claudestatuswidgets.cpp's ctor; the
    // bgTasksClicked → showBgTasksDialog hop lives in mainwindow.cpp's
    // setupClaudeServices.
    std::regex btnRelayInController(
        R"(connect\s*\(\s*m_bgTasksBtn[^;]*ClaudeStatusBarController::bgTasksClicked\s*\))");
    if (!std::regex_search(csw, btnRelayInController)) {
        fail("INV-6: claudestatuswidgets.cpp must connect "
             "m_bgTasksBtn::clicked → ClaudeStatusBarController::"
             "bgTasksClicked — the relay that lets MainWindow act on "
             "the click");
    }
    std::regex btnConnect(
        R"(connect\s*\(\s*m_claudeStatusBarController[^;]*ClaudeStatusBarController::bgTasksClicked[^;]*MainWindow::showBgTasksDialog\s*\))");
    if (!std::regex_search(mw, btnConnect)) {
        fail("INV-6: mainwindow.cpp must `connect` "
             "m_claudeStatusBarController::bgTasksClicked → "
             "MainWindow::showBgTasksDialog — without this the click "
             "is a no-op");
    }

    // INV-7: dialog rebuild reuses scroll-preservation pattern.
    const std::string rebuildBody = functionBody(dlgcpp,
        "void ClaudeBgTasksDialog::rebuild()");
    if (rebuildBody.empty()) {
        fail("INV-7: cannot locate ClaudeBgTasksDialog::rebuild");
    } else {
        // ANTS-5203 — the guard compares a hash of the page.
        std::regex skipGuard(
            R"(if\s*\(\s*m_rendered\s*&&\s*m_lastHtmlHash\s*==\s*htmlHash\s*\))");
        if (!std::regex_search(rebuildBody, skipGuard)) {
            fail("INV-7: rebuild must guard with "
                 "`if (m_rendered && m_lastHtmlHash == htmlHash)` "
                 "early-return — without it "
                 "every refresh re-runs setHtml and the scroll bar "
                 "snaps back to the top");
        }
        // Capture before setHtml.
        const auto capPos = rebuildBody.find("vbar->value()");
        const auto setPos = rebuildBody.find("m_viewer->setHtml(");
        if (capPos == std::string::npos) {
            fail("INV-7: rebuild must capture vertical scroll-bar "
                 "value via `vbar->value()` BEFORE setHtml");
        } else if (setPos == std::string::npos) {
            fail("INV-7: cannot locate `m_viewer->setHtml(`");
        } else if (capPos >= setPos) {
            fail("INV-7: scroll-bar `value()` capture must come "
                 "BEFORE `m_viewer->setHtml(` — capturing after reads "
                 "the post-reset value (always 0)");
        }
        // Restore with qMin clamp.
        std::regex restoreClamp(
            R"(vbar->setValue\s*\(\s*qMin\s*\(\s*vPos\s*,\s*vbar->maximum\s*\(\s*\)\s*\)\s*\))");
        if (!std::regex_search(rebuildBody, restoreClamp)) {
            fail("INV-7: rebuild must restore vbar via "
                 "`vbar->setValue(qMin(vPos, vbar->maximum()))` — "
                 "without the clamp a longer-then-shorter content "
                 "sequence over-scrolls past the new document end");
        }
    }

    // INV-8: dialog watches output files.
    const std::string rewatchBody = functionBody(dlgcpp,
        "void ClaudeBgTasksDialog::rewatch()");
    if (rewatchBody.empty()) {
        fail("INV-8: cannot locate ClaudeBgTasksDialog::rewatch");
    } else {
        if (rewatchBody.find("outputPath") == std::string::npos) {
            fail("INV-8: rewatch must enumerate `outputPath` of each "
                 "tracked task — without this the live-tail pane shows "
                 "a stale snapshot");
        }
        if (rewatchBody.find("addPaths") == std::string::npos
                && rewatchBody.find("addPath") == std::string::npos) {
            fail("INV-8: rewatch must add task output paths to the "
                 "dialog's QFileSystemWatcher");
        }
    }

    // INV-9: dialog debounces (interval ≤ 500 ms, single-shot).
    if (dlgh.find("QTimer m_debounce") == std::string::npos
            && dlgcpp.find("m_debounce") == std::string::npos) {
        fail("INV-9: dialog must hold a QTimer named `m_debounce`");
    }
    std::regex debounceInterval(
        R"(m_debounce\.setInterval\s*\(\s*([0-9]+)\s*\))");
    std::smatch m;
    if (!std::regex_search(dlgcpp, m, debounceInterval)) {
        fail("INV-9: dialog must call `m_debounce.setInterval(...)`");
    } else {
        const int ms = std::stoi(m[1].str());
        if (ms <= 0 || ms > 500) {
            fail("INV-9: m_debounce interval must be in (0, 500] ms — "
                 "longer makes live-tail feel laggy, smaller defeats "
                 "the coalescing purpose");
        }
    }
    if (dlgcpp.find("m_debounce.setSingleShot(true)") == std::string::npos) {
        fail("INV-9: m_debounce must be single-shot — repeating fires "
             "every interval whether or not new events arrived");
    }

    // INV-10: CMakeLists adds both source files.
    if (cml.find("src/claudebgtasks.cpp") == std::string::npos) {
        fail("INV-10: CMakeLists.txt must include "
             "src/claudebgtasks.cpp in the ants-terminal target");
    }
    if (cml.find("src/claudebgtasksdialog.cpp") == std::string::npos) {
        fail("INV-10: CMakeLists.txt must include "
             "src/claudebgtasksdialog.cpp in the ants-terminal target");
    }

    // INV-11 (added 0.7.44): bg-tasks lookup is scoped to the active
    // tab's project tree, not system-wide newest. The fix changed
    // `activeSessionPath()` to accept an optional `projectCwd`
    // argument and walk up the cwd, encoding each ancestor and
    // probing `~/.claude/projects/<encoded>/` for the deepest match.
    // Without this, sessions from another open project leak into the
    // bg-tasks button — the user-reported 2026-04-27 bug.
    //
    // Source-grep three pieces:
    //   (a) header signature accepts a projectCwd argument
    //   (b) implementation references `encodeProjectPath` AND `cdUp`
    //       — the walk-up logic, no shortcut to a single string match
    //   (c) refreshBgTasksButton in MainWindow reads cwd from
    //       `focusedTerminal()->shellCwd()` and passes it to
    //       `activeSessionPath(...)`.
    {
        std::regex projectScopedSig(
            R"(activeSessionPath\s*\(\s*const\s+QString\s*&\s*projectCwd)");
        if (!std::regex_search(cih, projectScopedSig)) {
            fail("INV-11(a): ClaudeIntegration::activeSessionPath must "
                 "accept `const QString &projectCwd` — without that "
                 "scope parameter the bg-tasks surface returns the "
                 "newest .jsonl across every project Claude has ever "
                 "touched");
        }
        if (cicpp.find("encodeProjectPath") == std::string::npos) {
            fail("INV-11(b): activeSessionPath must reference "
                 "`encodeProjectPath` to translate the active tab's "
                 "cwd into Claude Code's `<dashed-cwd>` directory name");
        }
        if (cicpp.find("cdUp") == std::string::npos) {
            fail("INV-11(b): activeSessionPath must call `cdUp` to "
                 "walk up the project tree — Claude may have been "
                 "launched from a parent of the shell's current cwd");
        }
        // (c) ANTS-6227 — every focused-tab lookup goes through
        // focusedSessionPath(). It asks the tab tracker for the focused
        // shell's own transcript first; only when the tracker has none
        // does it walk the shell's cwd with activeSessionPath, which can
        // return another tab's session in the same tree (ANTS-5773).
        const std::string helper = ants_test::stripComments(
            ants_test::slurpFunctionBody(csw,
                "QString ClaudeStatusBarController::focusedSessionPath("));
        const auto own = helper.find("m_tracker->transcriptPath(");
        const auto walk = helper.find("activeSessionPath(");
        if (own == std::string::npos || walk == std::string::npos ||
                own > walk || helper.find("shellCwd()") == std::string::npos) {
            fail("INV-11(c): focusedSessionPath() must ask "
                 "m_tracker->transcriptPath() for the focused shell "
                 "first, then fall back to activeSessionPath() on its "
                 "shellCwd()");
        }
        // ANTS-6627 — and never for a tab the tracker reports NotRunning:
        // the walk would then show another tab's session.
        const auto notRunning = helper.find("ClaudeState::NotRunning");
        if (notRunning == std::string::npos || notRunning > walk) {
            fail("INV-11(c): focusedSessionPath() must return empty for a "
                 "tab the tracker reports NotRunning, before the "
                 "activeSessionPath() fallback");
        }
        if (ants_test::countOccurrences(ants_test::stripComments(csw),
                                        "activeSessionPath(") != 1) {
            fail("INV-11(c): claudestatuswidgets.cpp must call "
                 "activeSessionPath() only inside focusedSessionPath() — "
                 "a direct call skips the tab tracker's own transcript");
        }
        const std::string refreshBody = functionBody(csw,
            "void ClaudeStatusBarController::refreshBgTasksButton()");
        if (refreshBody.find("focusedSessionPath(") == std::string::npos) {
            fail("INV-11(c): refreshBgTasksButton must resolve its "
                 "transcript with focusedSessionPath() — without it the "
                 "dialog can show another tab's or project's bg-tasks");
        }
    }

    // INV-12 (added 0.7.49): liveness sweep on parseTranscript.
    // The transcript-only completion detection misses background tasks
    // that were spawned and never polled — those entries linger as
    // `finished == false` forever, producing a phantom running-count on
    // the status-bar chip (12-task report from a session with zero
    // genuinely-running tasks). The sweep cross-checks each unfinished
    // task against its on-disk output file: if the file is gone, mark
    // finished. ANTS-5773 withdrew the 60 s mtime window (a quiet shell is
    // still running); the process-start rule retires the phantoms instead.
    //
    // Three pieces:
    //   (a) parseTranscript references `QFileInfo::exists` / `fi.exists()`
    //       (the file-gone path)
    //   (b) ClaudeBgTaskTracker::rescan is exposed in `public slots:`
    //       so the status-tick path can drive periodic rescans (the
    //       liveness sweep needs to fire even when the transcript has
    //       gone silent — otherwise the chip stays stale forever).
    //   (c) MainWindow::refreshBgTasksButton calls `m_claudeBgTasks->
    //       rescan()` when the path is unchanged, AND the 2 s status
    //       timer drives refreshBgTasksButton.
    if (bgcpp.find("fi.exists()") == std::string::npos
            && bgcpp.find("QFileInfo::exists") == std::string::npos) {
        fail("INV-12(a): parseTranscript must check whether each "
             "outputPath still exists — /tmp/claude-$UID purges across "
             "reboots, and a missing file is the strongest "
             "task-finished signal");
    }
    {
        // 0.7.55 (2026-04-27 indie-review) — sweepLiveness split out
        // from rescan(). The 2 s status timer drives the cheap
        // mtime-only sweep; rescan() now runs only on transcript-
        // changed (file watcher) and same-path-bind. Both must remain
        // public slots so the watcher and the timer can connect.
        std::regex publicRescan(
            R"(public\s+slots\s*:\s*[\s\S]*?void\s+rescan\s*\(\s*\))");
        std::regex publicSweep(
            R"(public\s+slots\s*:\s*[\s\S]*?void\s+sweepLiveness\s*\(\s*\))");
        if (!std::regex_search(trh, publicRescan)) {
            fail("INV-12(b): ClaudeTranscriptTracker::rescan must be in "
                 "`public slots:` so the file watcher can connect to "
                 "transcript-changed events");
        }
        if (!std::regex_search(bgh, publicSweep)) {
            fail("INV-12(b): ClaudeBgTaskTracker::sweepLiveness must "
                 "be in `public slots:` — the 2 s status timer drives "
                 "this lightweight mtime-only sweep instead of the "
                 "full 16 MiB transcript reparse");
        }
    }
    {
        // ANTS-1146 — function moved to controller; member name went
        // from m_claudeBgTasks → m_bgTasks at the same time.
        const std::string refreshBody = functionBody(csw,
            "void ClaudeStatusBarController::refreshBgTasksButton()");
        if (refreshBody.empty()) {
            fail("INV-12(c): refreshBgTasksButton body not found in claudestatuswidgets.cpp");
        } else {
            // 0.7.55 — the 2 s tick now calls sweepLiveness() (cheap),
            // not rescan() (16 MiB reparse). The full rescan() runs on
            // setTranscriptPath path change + the watcher's
            // transcript-changed signal, so a same-path tick only
            // needs the mtime sweep.
            // ANTS-1053 — member name changed from m_bgTasks → tracker
            // (the per-PID hash lookup result); behaviour is unchanged.
            const bool callsSweep =
                refreshBody.find("->sweepLiveness()") != std::string::npos;
            const bool callsRescan =
                refreshBody.find("->rescan()") != std::string::npos;
            if (!callsSweep && !callsRescan) {
                fail("INV-12(c): refreshBgTasksButton must call either "
                     "sweepLiveness() (preferred — cheap mtime walk) "
                     "or rescan() (full transcript reparse) when the "
                     "transcript path is unchanged. setTranscriptPath "
                     "early-returns on same-path so it cannot drive "
                     "the periodic liveness sweep on its own");
            }
        }
        // ANTS-1146 — connect target changed from
        //   &MainWindow::refreshBgTasksButton
        // to
        //   &ClaudeStatusBarController::refreshBgTasksButton
        // (the status timer now drives the controller's slot directly).
        if (mw.find("&ClaudeStatusBarController::refreshBgTasksButton") == std::string::npos) {
            fail("INV-12(c): the 2 s status timer must connect to "
                 "ClaudeStatusBarController::refreshBgTasksButton — "
                 "without periodic ticks the liveness sweep never "
                 "re-runs while the transcript is silent and the chip "
                 "stays stale");
        }
    }

    // INV-14 (ANTS-1053) — per-shell tracker hash. The single m_bgTasks
    // has been replaced by a QHash<pid_t, ClaudeBgTaskTracker*> so each
    // tab tracks its own session concurrently. Verify the hash member and
    // the trackBgShell / untrackBgShell lifecycle methods exist.
    {
        const std::string cswh = ants_test::slurpFile(SRC_CLAUDESTATUSWIDGETS_H_PATH);

        std::regex bgTrackersHash(R"(QHash\s*<\s*pid_t\s*,\s*ClaudeBgTaskTracker)");
        if (!std::regex_search(cswh, bgTrackersHash)) {
            fail("INV-14: claudestatuswidgets.h must declare "
                 "QHash<pid_t, ClaudeBgTaskTracker*> m_bgTrackers "
                 "— per-tab bg-task tracking (ANTS-1053)");
        }
        if (cswh.find("void trackBgShell") == std::string::npos) {
            fail("INV-14: claudestatuswidgets.h must declare "
                 "void trackBgShell(pid_t) — per-tab lifecycle");
        }
        if (cswh.find("void untrackBgShell") == std::string::npos) {
            fail("INV-14: claudestatuswidgets.h must declare "
                 "void untrackBgShell(pid_t) — per-tab cleanup");
        }
    }

    // INV-15 (ANTS-1053) — bgTasksTracker() returns the focused shell's
    // tracker, not a shared single m_bgTasks. The dialog uses this to
    // display the right session's tasks when opened.
    {
        const std::string trackerBody = functionBody(csw,
            "ClaudeBgTaskTracker *ClaudeStatusBarController::bgTasksTracker()");
        if (trackerBody.empty()) {
            fail("INV-15: bgTasksTracker() body not found in claudestatuswidgets.cpp");
        } else {
            // Must look up by focused shell PID from the hash
            const bool hasHashLookup =
                trackerBody.find("m_bgTrackers") != std::string::npos;
            const bool hasFocusedProvider =
                trackerBody.find("m_focusedTerminalProvider") != std::string::npos ||
                trackerBody.find("shellPid") != std::string::npos;
            if (!hasHashLookup || !hasFocusedProvider) {
                fail("INV-15: bgTasksTracker() must look up the focused "
                     "tab's PID in m_bgTrackers — without this the dialog "
                     "shows tasks from the wrong tab after ANTS-1053");
            }
        }
    }

    if (failures > 0) {
        std::fprintf(stderr,
            "\n%d invariant(s) failed — see spec.md for context\n", failures);
        FAIL();
    }
    std::printf("OK: claude background-tasks button invariants present "
                "(14/14)\n");
}

// --- ANTS-1840 arm-2: sweepLiveness un-latch (behavioral) ---------------

namespace {

void setOutputMtime(const QString &path, qint64 secsAgo) {
    struct utimbuf tb;
    tb.actime = tb.modtime = QDateTime::currentSecsSinceEpoch() - secsAgo;
    ::utime(path.toLocal8Bit().constData(), &tb);
}

// Write a minimal transcript JSONL describing one run_in_background Bash
// task whose stdout streams to `outPath`. With `withCompletion`, append a
// BashOutput tool_result carrying status=completed (a transcript-
// authoritative finish, distinct from the liveness heuristic).
void writeBgTranscript(const QString &transcriptPath, const QString &outPath,
                       bool withCompletion) {
    const auto line = [](const QJsonObject &o) {
        return QString::fromUtf8(
                   QJsonDocument(o).toJson(QJsonDocument::Compact)) +
               QStringLiteral("\n");
    };

    QJsonObject toolUse{
        {"type", "tool_use"}, {"name", "Bash"}, {"id", "toolu_1"},
        {"input", QJsonObject{{"run_in_background", true},
                              {"command", "make -j2"},
                              {"description", "long build"}}}};
    QJsonObject launch{
        {"type", "assistant"}, {"timestamp", "2026-05-25T00:00:00.000Z"},
        {"message", QJsonObject{{"content", QJsonArray{toolUse}}}}};

    const QString resultText =
        QStringLiteral("Command running in background with ID: bgid1. "
                       "Output is being written to: ") + outPath;
    QJsonObject confirm{
        {"type", "user"},
        {"toolUseResult", QJsonObject{{"backgroundTaskId", "bgid1"}}},
        {"message", QJsonObject{{"content", QJsonArray{QJsonObject{
            {"type", "tool_result"}, {"tool_use_id", "toolu_1"},
            {"content", resultText}}}}}}};

    QString body = line(launch) + line(confirm);
    if (withCompletion) {
        QJsonObject complete{
            {"type", "user"},
            {"toolUseResult",
             QJsonObject{{"status", "completed"}, {"shellId", "bgid1"}}},
            {"message", QJsonObject{{"content", QJsonArray{QJsonObject{
                {"type", "tool_result"}, {"tool_use_id", "toolu_out"},
                {"content", "exit 0"}}}}}}};
        body += line(complete);
    }

    QFile f(transcriptPath);
    ASSERT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
    f.write(body.toUtf8());
}

}  // namespace

// ANTS-1840 — a task flipped finished by the liveness heuristic must
// un-latch when its output file reappears. Without the fix the
// running-count chip stays at 0 forever (poll() skips rescan while the
// transcript is unchanged, and sweepLiveness used to `continue` past any
// finished task).
TEST(ClaudeBgTasksButton, SweepLivenessUnlatchesResumedTask) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString outPath = dir.filePath(QStringLiteral("task1.output"));
    {
        QFile f(outPath);
        ASSERT_TRUE(f.open(QIODevice::WriteOnly));
        f.write("progress\n");
    }
    const QString tp = dir.filePath(QStringLiteral("session.jsonl"));
    writeBgTranscript(tp, outPath, /*withCompletion=*/false);

    ClaudeBgTaskTracker tracker;
    tracker.setTranscriptPath(tp);
    ASSERT_EQ(tracker.tasks().size(), 1);
    EXPECT_EQ(tracker.runningCount(), 1) << "fresh output → running";

    // Output file gone → liveness flips finished (ANTS-5773: silence no
    // longer does).
    ASSERT_TRUE(QFile::remove(outPath));
    tracker.sweepLiveness();
    EXPECT_EQ(tracker.runningCount(), 0)
        << "a gone output file must be flagged finished by liveness";

    // The file reappears → un-latch (the ANTS-1840 fix).
    {
        QFile f(outPath);
        ASSERT_TRUE(f.open(QIODevice::WriteOnly));
        f.write("progress\n");
    }
    tracker.sweepLiveness();
    EXPECT_EQ(tracker.runningCount(), 1)
        << "a reappeared output file must un-latch the liveness-finish";
}

// INV-3 — rescan emits tasksChanged only when the task list changes shape.
TEST(ClaudeBgTasksButton, RescanOfAnUnchangedTranscriptEmitsNothing) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString outPath = dir.filePath(QStringLiteral("task1.output"));
    {
        QFile f(outPath);
        ASSERT_TRUE(f.open(QIODevice::WriteOnly));
        f.write("progress\n");
    }
    const QString tp = dir.filePath(QStringLiteral("session.jsonl"));
    writeBgTranscript(tp, outPath, /*withCompletion=*/false);

    ClaudeBgTaskTracker tracker;
    QSignalSpy spy(&tracker, &ClaudeBgTaskTracker::tasksChanged);
    tracker.setTranscriptPath(tp);
    ASSERT_EQ(tracker.tasks().size(), 1);
    ASSERT_EQ(spy.count(), 1) << "the first read reports the new task";
    tracker.rescan();
    tracker.rescan();
    EXPECT_EQ(spy.count(), 1) << "an unchanged list must not be announced again";
}

// ANTS-1840 — a transcript-authoritative finish (BashOutput status
// completed / KillShell) is permanent: sweepLiveness must NOT resurrect it
// even if the output file is touched afterwards.
TEST(ClaudeBgTasksButton, SweepLivenessKeepsTranscriptFinish) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString outPath = dir.filePath(QStringLiteral("task2.output"));
    {
        QFile f(outPath);
        ASSERT_TRUE(f.open(QIODevice::WriteOnly));
        f.write("done\n");
    }
    const QString tp = dir.filePath(QStringLiteral("session2.jsonl"));
    writeBgTranscript(tp, outPath, /*withCompletion=*/true);

    ClaudeBgTaskTracker tracker;
    tracker.setTranscriptPath(tp);
    ASSERT_EQ(tracker.tasks().size(), 1);
    EXPECT_EQ(tracker.runningCount(), 0)
        << "transcript completion → finished";

    setOutputMtime(outPath, 0);  // fresh file, but the finish was authoritative
    tracker.sweepLiveness();
    EXPECT_EQ(tracker.runningCount(), 0)
        << "transcript-authoritative finish must never un-latch";
}

// --- ANTS-5049 arm-3: dialog outlives its tracker (behavioral) ----------
//
// Why this exists: ClaudeStatusBarController::untrackBgShell does
// `delete tracker;` with no signal and nothing else cleared, but
// ClaudeBgTasksDialog holds that same tracker as a raw pointer
// (m_tracker). Closing the owning tab while the dialog is open leaves
// m_tracker dangling; the dialog's null checks never catch it because
// the pointer itself is never set to null. Locks the fix: hold a
// QPointer (or equivalent) and close the dialog once its tracker is
// destroyed.

// INV-16: destroying the tracker while the dialog is open must not
// leave the dialog open and using it.
TEST(ClaudeBgTasksButton, DialogClosesWhenTrackerDestroyed) {
    auto *tracker = new ClaudeBgTaskTracker();
    auto *dlg = new ClaudeBgTasksDialog(tracker, QStringLiteral("Dark"),
                                        nullptr);
    QPointer<ClaudeBgTasksDialog> dlgGuard(dlg);
    dlg->show();
    QApplication::processEvents();
    ASSERT_TRUE(dlg->isVisible())
        << "setup: dialog must be open and visible before its tracker dies";

    // Reproduce untrackBgShell's cleanup exactly: no signal, no pointer
    // anywhere cleared, the tracker is simply freed.
    delete tracker;

    // Give the event loop a chance to run whatever the fix schedules
    // (close()/deleteLater are both processed here).
    QApplication::processEvents();
    QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QApplication::processEvents();

    const ClaudeBgTasksDialog *const after = dlgGuard.data();
    const bool deleted = !after;
    const bool hidden = after && !after->isVisible();
    if (!deleted && !hidden) {
        ADD_FAILURE() << "INV-16: dialog is still open and visible after "
            "its tracker was destroyed the way untrackBgShell destroys it "
            "(`delete tracker;`) — expected the dialog to close or hide; "
            "instead ClaudeBgTasksDialog::m_tracker is left dangling. "
            "saw: deleted=false visible=true";
    } else {
        std::printf("OK: INV-16 — dialog %s once its tracker was destroyed\n",
                    deleted ? "was deleted" : "was hidden");
    }
    if (!deleted) delete dlg;  // test cleanup if the dialog survived
}

// INV-17: a Refresh click after the tracker is gone must not dereference
// it. With INV-16's fix the dialog is already gone, so Refresh is
// unreachable; a dialog still open with the button wired to a dead tracker
// is itself the failure this reports.
TEST(ClaudeBgTasksButton, RefreshAfterTrackerDestroyedDoesNotCrash) {
    auto *tracker = new ClaudeBgTaskTracker();
    auto *dlg = new ClaudeBgTasksDialog(tracker, QStringLiteral("Dark"),
                                        nullptr);
    QPointer<ClaudeBgTasksDialog> dlgGuard(dlg);
    dlg->show();
    QApplication::processEvents();

    delete tracker;
    QApplication::processEvents();
    QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QApplication::processEvents();

    if (dlgGuard.isNull()) {
        std::printf("OK: INV-17 — dialog already gone, Refresh is "
                    "unreachable, cannot dereference the dead tracker\n");
        return;
    }

    auto *refreshBtn = dlgGuard->findChild<QPushButton *>(
        QStringLiteral("bgTasksRefreshBtn"));
    if (!refreshBtn) {
        ADD_FAILURE() << "INV-17/setup: dialog is still open but its "
            "Refresh button (objectName bgTasksRefreshBtn) cannot be "
            "found — cannot exercise the refresh path";
        delete dlg;
        return;
    }

    ADD_FAILURE() << "INV-17: dialog outlived its tracker and still "
        "exposes a live Refresh button — clicking it runs "
        "ClaudeBgTasksDialog::rebuild(), which dereferences the freed "
        "ClaudeBgTaskTracker through m_tracker->tasks(). This is a "
        "use-after-free. saw: dialog still open, Refresh still wired to a "
        "dead tracker";
    // Not clicked: a use-after-free in the shared bundle process can corrupt
    // the heap under later tests.
    delete dlg;
}


// --- ANTS-5773: the records today's Claude Code writes ------------------
//
// Fixture shapes are copied from a real 2026-10-19 transcript, trimmed to
// the fields the parser reads.

namespace {

QString jsonLine(const QJsonObject &o) {
    return QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Compact)) +
           QStringLiteral("\n");
}

QJsonObject assistantToolUse(const QString &ts, const QString &name,
                             const QString &toolUseId, const QJsonObject &input) {
    return QJsonObject{
        {"type", "assistant"}, {"timestamp", ts},
        {"message", QJsonObject{{"content", QJsonArray{QJsonObject{
            {"type", "tool_use"}, {"name", name}, {"id", toolUseId},
            {"input", input}}}}}}};
}

QJsonObject userToolResult(const QString &ts, const QString &toolUseId,
                           const QJsonObject &tur, const QString &text) {
    return QJsonObject{
        {"type", "user"}, {"timestamp", ts}, {"toolUseResult", tur},
        {"message", QJsonObject{{"role", "user"}, {"content", QJsonArray{QJsonObject{
            {"type", "tool_result"}, {"tool_use_id", toolUseId},
            {"content", text}}}}}}};
}

QString notification(const QString &taskId, const QString &status) {
    QString s = QStringLiteral("<task-notification>\n<task-id>%1</task-id>\n").arg(taskId);
    if (!status.isEmpty())
        s += QStringLiteral("<status>%1</status>\n").arg(status);
    s += QStringLiteral("<summary>Background command finished</summary>\n</task-notification>");
    return s;
}

QJsonObject userNotification(const QString &ts, const QString &taskId,
                             const QString &status) {
    return QJsonObject{
        {"type", "user"}, {"timestamp", ts},
        {"message", QJsonObject{{"role", "user"},
                                {"content", notification(taskId, status)}}}};
}

QJsonObject queueNotification(const QString &ts, const QString &taskId,
                              const QString &status) {
    return QJsonObject{
        {"type", "queue-operation"}, {"operation", "enqueue"}, {"timestamp", ts},
        {"content", notification(taskId, status)}};
}

// The shell result text as Claude Code writes it: the path is followed by
// more prose, not by the end of the string.
QString shellResultText(const QString &id, const QString &outPath) {
    return QStringLiteral("Command did not complete within its 600s timeout and "
                          "was moved to the background (ID: %1). Output is being "
                          "written to: %2. You will be notified when it completes.")
        .arg(id, outPath);
}

void writeLines(const QString &path, const QList<QJsonObject> &events) {
    QString body;
    for (const QJsonObject &e : events) body += jsonLine(e);
    QFile f(path);
    ASSERT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
    f.write(body.toUtf8());
}

void touchFile(const QString &path) {
    QFile f(path);
    ASSERT_TRUE(f.open(QIODevice::WriteOnly));
    f.write("x\n");
}

// A foreground Bash moved to the background on timeout: no
// run_in_background on its tool_use, a backgroundTaskId on its result.
QList<QJsonObject> timedOutShell(const QString &outPath) {
    return {
        assistantToolUse("2026-10-19T10:31:21.000Z", "Bash", "toolu_017V",
                         QJsonObject{{"command", "cc-job wait build"},
                                     {"description", "Full build"},
                                     {"timeout", 600000}}),
        userToolResult("2026-10-19T10:41:21.109Z", "toolu_017V",
                       QJsonObject{{"backgroundTaskId", "bwmysc2h1"},
                                   {"timedOutAfterMs", 600000}},
                       shellResultText("bwmysc2h1", outPath)),
    };
}

}  // namespace

// ANTS-5773 INV-2 — an unflagged shell moved to the background is a task.
TEST(ClaudeBgTasksButton, Ants5773TimedOutShellStartsTask) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString out = dir.filePath(QStringLiteral("bwmysc2h1.output"));
    touchFile(out);
    const QString tp = dir.filePath(QStringLiteral("s.jsonl"));
    writeLines(tp, timedOutShell(out));

    const auto tasks = ClaudeBgTaskTracker::parseTranscript(tp);
    ASSERT_EQ(tasks.size(), 1);
    EXPECT_EQ(tasks[0].id, QStringLiteral("bwmysc2h1"));
    EXPECT_EQ(tasks[0].outputPath, out) << "the path ends at .output";
    EXPECT_FALSE(tasks[0].finished);
}

// ANTS-5773 INV-4 — a monitor's status-less events end nothing; its status
// block ends it. A shell ended only by a queue-operation record ends.
TEST(ClaudeBgTasksButton, Ants5773TaskNotificationEndsTask) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString tp = dir.filePath(QStringLiteral("m.jsonl"));
    QList<QJsonObject> ev{
        assistantToolUse("2026-10-19T12:42:55.000Z", "Monitor", "toolu_01UH",
                         QJsonObject{{"description", "watch build"},
                                     {"command", "tail -f log"}}),
        userToolResult("2026-10-19T12:42:55.917Z", "toolu_01UH",
                       QJsonObject{{"taskId", "by0xmc6tr"}, {"timeoutMs", 20000},
                                   {"persistent", false}},
                       "Monitor started (task by0xmc6tr, expires in 20s)."),
        queueNotification("2026-10-19T12:43:00.000Z", "by0xmc6tr", {}),
        userNotification("2026-10-19T12:43:00.100Z", "by0xmc6tr", {}),
        userNotification("2026-10-19T12:43:05.000Z", "by0xmc6tr", {}),
    };
    writeLines(tp, ev);
    ClaudeBgTaskTracker tracker;
    tracker.setTranscriptPath(tp);
    EXPECT_EQ(tracker.runningCount(), 1) << "status-less events end nothing";

    ev << userNotification("2026-10-19T12:43:15.000Z", "by0xmc6tr", "completed");
    writeLines(tp, ev);
    EXPECT_EQ(ClaudeBgTaskTracker::parseTranscript(tp).value(0).finished, true)
        << "a status block ends the monitor";

    const QString out = dir.filePath(QStringLiteral("bwmysc2h1.output"));
    touchFile(out);
    const QString tp2 = dir.filePath(QStringLiteral("q.jsonl"));
    QList<QJsonObject> ev2 = timedOutShell(out);
    ev2 << queueNotification("2026-10-19T10:41:39.026Z", "bwmysc2h1", "completed");
    writeLines(tp2, ev2);
    const auto t2 = ClaudeBgTaskTracker::parseTranscript(tp2);
    ASSERT_EQ(t2.size(), 1);
    EXPECT_TRUE(t2[0].finished) << "a queue-operation notification ends it";
}

// ANTS-5773 INV-4 — a job that ends at once (`cc-job start` returns in
// under a second) has its notice written BEFORE the tool_result that names
// its id. Order copied from a real 2026-10-29 transcript. The notice still
// ends the task.
TEST(ClaudeBgTasksButton, Ants5773NotificationBeforeLaunchResultEndsTask) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString out = dir.filePath(QStringLiteral("b9hagbv7b.output"));
    touchFile(out);
    const QString tp = dir.filePath(QStringLiteral("early.jsonl"));
    writeLines(tp, {
        assistantToolUse("2026-10-29T15:09:06.357Z", "Bash", "toolu_01Hf",
                         QJsonObject{{"command", "cc-job start lane09 -- ctest"},
                                     {"description", "Run the suite"},
                                     {"run_in_background", true}}),
        queueNotification("2026-10-29T15:09:06.467Z", "b9hagbv7b", "completed"),
        userToolResult("2026-10-29T15:09:06.489Z", "toolu_01Hf",
                       QJsonObject{{"backgroundTaskId", "b9hagbv7b"}},
                       shellResultText("b9hagbv7b", out)),
    });

    const auto tasks = ClaudeBgTaskTracker::parseTranscript(tp);
    ASSERT_EQ(tasks.size(), 1);
    EXPECT_EQ(tasks[0].id, QStringLiteral("b9hagbv7b"));
    EXPECT_TRUE(tasks[0].finished) << "a notice before the launch result ends it";

    ClaudeBgTaskTracker tracker;
    tracker.setTranscriptPath(tp);
    EXPECT_EQ(tracker.runningCount(), 0) << "the status bar counts nothing pending";
}

// ANTS-5773 INV-5 — TaskStop ends the task named by task_id or shell_id.
TEST(ClaudeBgTasksButton, Ants5773TaskStopEndsTask) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString out = dir.filePath(QStringLiteral("bwmysc2h1.output"));
    touchFile(out);
    for (const char *key : {"task_id", "shell_id"}) {
        const QString tp = dir.filePath(QStringLiteral("t-%1.jsonl").arg(key));
        QList<QJsonObject> ev = timedOutShell(out);
        ev << assistantToolUse("2026-10-19T10:50:00.000Z", "TaskStop", "toolu_stop",
                               QJsonObject{{QLatin1String(key), "bwmysc2h1"}});
        writeLines(tp, ev);
        const auto tasks = ClaudeBgTaskTracker::parseTranscript(tp);
        ASSERT_EQ(tasks.size(), 1) << key;
        EXPECT_TRUE(tasks[0].finished) << "TaskStop " << key;
    }
}

// ANTS-5773 INV-6 — silence does not end a task, in the parse or the sweep.
TEST(ClaudeBgTasksButton, Ants5773SilentTaskStaysPending) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString out = dir.filePath(QStringLiteral("bwmysc2h1.output"));
    touchFile(out);
    setOutputMtime(out, 600);  // unwritten for 10 minutes
    // A flagged launch, which the old rules start too, so only the
    // silence rule can end it.
    const QString tp = dir.filePath(QStringLiteral("s.jsonl"));
    writeBgTranscript(tp, out, /*withCompletion=*/false);

    ClaudeBgTaskTracker tracker;
    tracker.setTranscriptPath(tp);
    EXPECT_EQ(tracker.runningCount(), 1) << "finalize must not age it out";
    tracker.sweepLiveness();
    EXPECT_EQ(tracker.runningCount(), 1) << "sweepLiveness must not age it out";
}

// ANTS-5773 INV-7 (guard) — a missing output file still ends a task.
TEST(ClaudeBgTasksButton, Ants5773MissingOutputEndsTask) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString out = dir.filePath(QStringLiteral("bwmysc2h1.output"));
    touchFile(out);
    const QString tp = dir.filePath(QStringLiteral("s.jsonl"));
    writeBgTranscript(tp, out, /*withCompletion=*/false);

    ClaudeBgTaskTracker tracker;
    tracker.setTranscriptPath(tp);
    ASSERT_EQ(tracker.runningCount(), 1);
    QFile::remove(out);
    tracker.sweepLiveness();
    EXPECT_EQ(tracker.runningCount(), 0) << "sweep: file gone ends it";
    EXPECT_TRUE(ClaudeBgTaskTracker::parseTranscript(tp).value(0).finished)
        << "finalize: file gone ends it";
}

// ANTS-5773 INV-3 — an async agent and a monitor each start a task of their
// own kind, and count in their own field.
TEST(ClaudeBgTasksButton, Ants5773AgentAndMonitorKinds) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString agentOut = dir.filePath(QStringLiteral("ae93281591ee723b6.output"));
    touchFile(agentOut);

    const QString agentTp = dir.filePath(QStringLiteral("a.jsonl"));
    writeLines(agentTp, {
        assistantToolUse("2026-10-19T12:35:00.000Z", "Agent", "toolu_011i",
                         QJsonObject{{"description", "Map idle state"},
                                     {"prompt", "Read-only investigation."},
                                     {"subagent_type", "Explore"}}),
        userToolResult("2026-10-19T12:35:06.405Z", "toolu_011i",
                       QJsonObject{{"isAsync", true}, {"status", "async_launched"},
                                   {"agentId", "ae93281591ee723b6"},
                                   {"outputFile", agentOut}},
                       "Async agent launched successfully."),
    });
    const auto agent = ClaudeBgTaskTracker::parseTranscript(agentTp);
    ASSERT_EQ(agent.size(), 1);
    EXPECT_EQ(agent[0].id, QStringLiteral("ae93281591ee723b6"));
    EXPECT_EQ(agent[0].kind, ClaudeBackgroundTask::Kind::Agent);
    EXPECT_FALSE(agent[0].finished);
    EXPECT_EQ(agent[0].startedAt,
              QDateTime::fromString("2026-10-19T12:35:00.000Z", Qt::ISODateWithMs))
        << "startedAt comes from the remembered tool_use";

    const QString monTp = dir.filePath(QStringLiteral("m.jsonl"));
    writeLines(monTp, {
        assistantToolUse("2026-10-19T12:42:55.000Z", "Monitor", "toolu_01UH",
                         QJsonObject{{"description", "watch build"}}),
        userToolResult("2026-10-19T12:42:55.917Z", "toolu_01UH",
                       QJsonObject{{"taskId", "by0xmc6tr"}, {"timeoutMs", 20000}},
                       "Monitor started (task by0xmc6tr)."),
    });
    const auto mon = ClaudeBgTaskTracker::parseTranscript(monTp);
    ASSERT_EQ(mon.size(), 1);
    EXPECT_EQ(mon[0].kind, ClaudeBackgroundTask::Kind::Monitor);

    QList<ClaudeBackgroundTask> all = agent;
    all << mon;
    const ClaudeBgRunningCounts c = ClaudeBgTaskTracker::runningCounts(all);
    EXPECT_EQ(c.shells, 0);
    EXPECT_EQ(c.agents, 1);
    EXPECT_EQ(c.monitors, 1);

    // A flagged launch takes the result's id; it is not a second task.
    const QString flaggedTp = dir.filePath(QStringLiteral("f.jsonl"));
    writeLines(flaggedTp, {
        assistantToolUse("2026-10-19T12:35:00.000Z", "Agent", "toolu_f",
                         QJsonObject{{"description", "helper"},
                                     {"run_in_background", true}}),
        userToolResult("2026-10-19T12:35:06.000Z", "toolu_f",
                       QJsonObject{{"status", "async_launched"},
                                   {"agentId", "a2edc071661148bec"},
                                   {"outputFile", agentOut}},
                       "Async agent launched successfully."),
    });
    const auto flagged = ClaudeBgTaskTracker::parseTranscript(flaggedTp);
    ASSERT_EQ(flagged.size(), 1);
    EXPECT_EQ(flagged[0].kind, ClaudeBackgroundTask::Kind::Agent);
    EXPECT_EQ(flagged[0].startedAt,
              QDateTime::fromString("2026-10-19T12:35:00.000Z", Qt::ISODateWithMs))
        << "a flagged launch starts at its tool_use, not its result";
}

// ANTS-6293 — a skill that runs as a background agent is counted until its end
// notice; one that ran in the foreground is not.
TEST(ClaudeBgTasksButton, Ants6293BackgroundSkillCountsAsAgent) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString tp = dir.filePath(QStringLiteral("s.jsonl"));
    const auto launch = [](const char *id, const char *agent, bool background) {
        return userToolResult("2026-10-29T06:05:01.000Z", id,
                              QJsonObject{{"success", true}, {"commandName", "code-review"},
                                          {"status", "forked"}, {"background", background},
                                          {"agentId", agent}, {"result", "Started."}},
                              "Started.");
    };
    const auto use = [](const char *id) {
        return assistantToolUse("2026-10-29T06:05:00.000Z", "Skill", id,
                                QJsonObject{{"skill", "code-review"}, {"args", "1"}});
    };
    QList<QJsonObject> lines{use("toolu_bg"), launch("toolu_bg", "askillbg", true),
                             use("toolu_fg"), launch("toolu_fg", "askillfg", false)};
    writeLines(tp, lines);
    const auto running = ClaudeBgTaskTracker::parseTranscript(tp);
    ASSERT_EQ(running.size(), 1) << "only the background skill is a task";
    EXPECT_EQ(running[0].id, QStringLiteral("askillbg"));
    EXPECT_EQ(running[0].kind, ClaudeBackgroundTask::Kind::Agent);
    EXPECT_EQ(running[0].description, QStringLiteral("code-review"));
    EXPECT_FALSE(running[0].finished);

    lines.append(queueNotification("2026-10-29T06:09:00.000Z", "askillbg", "completed"));
    writeLines(tp, lines);
    const auto ended = ClaudeBgTaskTracker::parseTranscript(tp);
    ASSERT_EQ(ended.size(), 1);
    EXPECT_TRUE(ended[0].finished);
}

// ANTS-6230 — a completion naming its shell by shellId ends the task even
// when it is read before the launch result, as a notice does (ANTS-6307).
TEST(ClaudeBgTasksButton, Ants6230ShellIdCompletionBeforeLaunchResultEndsTask) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString out = dir.filePath(QStringLiteral("b9hagbv7b.output"));
    touchFile(out);
    const QString tp = dir.filePath(QStringLiteral("early.jsonl"));
    writeLines(tp, {
        assistantToolUse("2026-10-29T15:09:06.357Z", "Bash", "toolu_01Hf",
                         QJsonObject{{"command", "make"},
                                     {"run_in_background", true}}),
        userToolResult("2026-10-29T15:09:06.400Z", "toolu_out",
                       QJsonObject{{"status", "completed"}, {"shellId", "b9hagbv7b"}},
                       "exit 0"),
        userToolResult("2026-10-29T15:09:06.489Z", "toolu_01Hf",
                       QJsonObject{{"backgroundTaskId", "b9hagbv7b"}},
                       shellResultText("b9hagbv7b", out)),
    });
    const auto tasks = ClaudeBgTaskTracker::parseTranscript(tp);
    ASSERT_EQ(tasks.size(), 1);
    EXPECT_TRUE(tasks[0].finished) << "the earlier completion ends it";
}

// ANTS-5773 INV-8 — a task started before the Claude process did is not
// pending; a 0 start time skips the rule.
TEST(ClaudeBgTasksButton, Ants5773ProcessStartRetiresOldTasks) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString oldOut = dir.filePath(QStringLiteral("old.output"));
    const QString newOut = dir.filePath(QStringLiteral("new.output"));
    touchFile(oldOut);
    touchFile(newOut);
    const auto shell = [](const QString &ts, const QString &tu, const QString &id,
                          const QString &out) {
        return QList<QJsonObject>{
            assistantToolUse(ts, "Bash", tu, QJsonObject{{"command", "sleep 1000"}}),
            userToolResult(ts, tu, QJsonObject{{"backgroundTaskId", id}},
                           shellResultText(id, out))};
    };
    const QString tp = dir.filePath(QStringLiteral("s.jsonl"));
    writeLines(tp, shell("2026-10-19T09:00:00.000Z", "toolu_old", "bold", oldOut)
                   + shell("2026-10-19T11:00:00.000Z", "toolu_new", "bnew", newOut));
    const qint64 start =
        QDateTime::fromString("2026-10-19T10:00:00.000Z", Qt::ISODateWithMs)
            .toMSecsSinceEpoch();

    ClaudeTranscript::Cursor cursor;
    ClaudeBgTaskAccum acc;
    const auto tasks = ClaudeBgTaskTracker::parseIncremental(tp, cursor, acc, start);
    ASSERT_EQ(tasks.size(), 2);
    EXPECT_TRUE(tasks[0].finished) << "an hour before the start: not pending";
    EXPECT_FALSE(tasks[1].finished) << "after the start: pending";

    const auto skipped = ClaudeBgTaskTracker::finalize(acc, 0);
    EXPECT_FALSE(skipped[0].finished) << "0 = unknown, the rule is skipped";
    EXPECT_FALSE(skipped[1].finished);

    ClaudeBgTaskTracker tracker;
    tracker.setTranscriptPath(tp);
    EXPECT_EQ(tracker.runningCount(), 2);
    tracker.setProcessStartMs(start);
    EXPECT_EQ(tracker.runningCount(), 1) << "the setter re-applies the rule";
}

// ANTS-6321 — a helper's own transcript, <session>/subagents/agent-<id>.jsonl.
// Fixture shapes are copied from a real 2026-10-30 session. Every line of a
// helper's file carries isSidechain.

namespace {

QJsonObject helperLine(QJsonObject o) {
    o.insert("isSidechain", true);
    o.insert("agentId", "ahelper");
    return o;
}

QList<QJsonObject> helperShell(const QString &ts, const QString &id, const QString &out) {
    const QString tu = QStringLiteral("toolu_") + id;
    return {
        helperLine(assistantToolUse(ts, "Bash", tu, QJsonObject{{"command", "cc-job wait gate"},
                                                                {"run_in_background", true}})),
        helperLine(userToolResult(ts, tu, QJsonObject{{"backgroundTaskId", id}},
                                  shellResultText(id, out))),
    };
}

// The main transcript of a session whose helper has already completed.
QList<QJsonObject> helperCompleted(const QString &outputFile) {
    return {
        assistantToolUse("2026-10-30T18:00:00.000Z", "Agent", "toolu_agent",
                         QJsonObject{{"description", "Fix findings"}}),
        userToolResult("2026-10-30T18:00:01.000Z", "toolu_agent",
                       QJsonObject{{"status", "async_launched"}, {"agentId", "ahelper"},
                                   {"outputFile", outputFile}},
                       QStringLiteral("Async agent launched successfully.")),
        queueNotification("2026-10-30T18:09:06.000Z", "ahelper", "completed"),
    };
}

QString helperFile(const QTemporaryDir &dir, const QString &session, const QString &agent) {
    const QString folder = dir.filePath(session + QStringLiteral("/subagents"));
    QDir().mkpath(folder);
    return folder + QStringLiteral("/agent-") + agent + QStringLiteral(".jsonl");
}

void appendLines(const QString &path, const QList<QJsonObject> &events) {
    QFile f(path);
    ASSERT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Append));
    for (const QJsonObject &e : events) f.write(jsonLine(e).toUtf8());
}

}  // namespace

// ANTS-5773 INV-13 — the shell outlives the helper that started it, and the
// main transcript names neither its start nor, yet, its end.
TEST(ClaudeBgTasksButton, Ants6321HelperShellCounts) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString out = dir.filePath(QStringLiteral("bmm9vec7y.output"));
    touchFile(out);
    const QString tp = dir.filePath(QStringLiteral("s.jsonl"));
    writeLines(tp, helperCompleted(dir.filePath(QStringLiteral("ahelper.output"))));
    writeLines(helperFile(dir, "s", "ahelper"),
               helperShell("2026-10-30T18:09:02.000Z", "bmm9vec7y", out));

    const auto tasks = ClaudeBgTaskTracker::parseTranscript(tp);
    const ClaudeBgRunningCounts counts = ClaudeBgTaskTracker::runningCounts(tasks);
    EXPECT_EQ(counts.shells, 1) << "the helper's unfinished shell is running";
    EXPECT_EQ(counts.agents, 0) << "the helper itself has completed";
}

// INV-13 — only this session's helpers, and only the helper's own file: a
// sidechain line in the main transcript is still skipped.
TEST(ClaudeBgTasksButton, Ants6321OnlyOwnSessionsHelpersCount) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString out = dir.filePath(QStringLiteral("x.output"));
    touchFile(out);
    const QString tp = dir.filePath(QStringLiteral("s.jsonl"));
    writeLines(tp, helperShell("2026-10-30T18:09:02.000Z", "binline", out));
    writeLines(helperFile(dir, "other", "ahelper"),
               helperShell("2026-10-30T18:09:02.000Z", "bother", out));

    EXPECT_EQ(ClaudeBgTaskTracker::runningCounts(ClaudeBgTaskTracker::parseTranscript(tp)).shells, 0);
}

// INV-13 — either transcript's notice ends the shell, in either order. The
// real session recorded it in both.
TEST(ClaudeBgTasksButton, Ants6321HelperShellEnds) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString out = dir.filePath(QStringLiteral("b.output"));
    touchFile(out);
    const QString ahelper = dir.filePath(QStringLiteral("ahelper.output"));
    const auto shell = helperShell("2026-10-30T18:09:02.000Z", "b", out);

    const QString endInHelper = dir.filePath(QStringLiteral("a.jsonl"));
    writeLines(endInHelper, helperCompleted(ahelper));
    writeLines(helperFile(dir, "a", "ahelper"), shell);
    // Without a notice the helper's shell counts, so a 0 below is the notice.
    ASSERT_EQ(ClaudeBgTaskTracker::runningCounts(
                  ClaudeBgTaskTracker::parseTranscript(endInHelper)).shells, 1);
    writeLines(helperFile(dir, "a", "ahelper"),
               shell + QList<QJsonObject>{helperLine(
                   userNotification("2026-10-30T18:31:02.000Z", "b", "failed"))});
    EXPECT_EQ(ClaudeBgTaskTracker::runningCounts(
                  ClaudeBgTaskTracker::parseTranscript(endInHelper)).shells, 0);

    const QString endInMain = dir.filePath(QStringLiteral("m.jsonl"));
    writeLines(endInMain, helperCompleted(ahelper));
    writeLines(helperFile(dir, "m", "ahelper"), shell);
    ASSERT_EQ(ClaudeBgTaskTracker::runningCounts(
                  ClaudeBgTaskTracker::parseTranscript(endInMain)).shells, 1);
    writeLines(endInMain, helperCompleted(ahelper)
        + QList<QJsonObject>{queueNotification("2026-10-30T18:31:01.000Z", "b", "failed")});
    writeLines(helperFile(dir, "m", "ahelper"), shell);
    EXPECT_EQ(ClaudeBgTaskTracker::runningCounts(
                  ClaudeBgTaskTracker::parseTranscript(endInMain)).shells, 0)
        << "the main transcript is walked first, so its notice comes before the start";
}

// INV-13 — ANTS-5773's process-start rule covers a helper's task too.
TEST(ClaudeBgTasksButton, Ants6321ProcessStartRetiresHelperShell) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString out = dir.filePath(QStringLiteral("b.output"));
    touchFile(out);
    const QString tp = dir.filePath(QStringLiteral("s.jsonl"));
    writeLines(tp, {});
    writeLines(helperFile(dir, "s", "ahelper"),
               helperShell("2026-10-30T18:09:02.000Z", "b", out));
    const qint64 start = QDateTime::fromString("2026-10-30T19:00:00.000Z", Qt::ISODateWithMs)
                             .toMSecsSinceEpoch();

    ClaudeTranscript::Cursor cursor;
    ClaudeBgTaskAccum acc;
    const auto tasks = ClaudeBgTaskTracker::parseIncremental(tp, cursor, acc, start);
    ASSERT_EQ(tasks.size(), 1);
    EXPECT_TRUE(tasks[0].finished);
}

// INV-14 — poll() notices a helper's write while the main transcript is
// silent: a new helper file, an append to it, and no double count.
TEST(ClaudeBgTasksButton, Ants6321PollReadsHelperWithoutMainWrite) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString out = dir.filePath(QStringLiteral("b.output"));
    touchFile(out);
    const QString tp = dir.filePath(QStringLiteral("s.jsonl"));
    writeLines(tp, helperCompleted(dir.filePath(QStringLiteral("ahelper.output"))));

    ClaudeBgTaskTracker tracker;
    tracker.setTranscriptPath(tp);
    EXPECT_EQ(tracker.runningCount(), 0);

    const QString helper = helperFile(dir, "s", "ahelper");
    writeLines(helper, helperShell("2026-10-30T18:09:02.000Z", "b", out));
    tracker.poll();
    EXPECT_EQ(tracker.runningCount(), 1) << "a new helper file is read";
    tracker.poll();
    EXPECT_EQ(tracker.runningCount(), 1) << "a second poll does not double count";

    appendLines(helper, {helperLine(userNotification("2026-10-30T18:31:02.000Z", "b", "failed"))});
    tracker.poll();
    EXPECT_EQ(tracker.runningCount(), 0) << "an append to a known helper file is read";
}

// ANTS-6322 — Claude Code writes status "completed" when a helper merely
// pauses on its own background work, and the helper then carries on. Summaries
// copied from real 2026-10-30 and 2026-10-31 sessions.

namespace {

QJsonObject agentNotice(const QString &ts, const QString &id, const QString &status,
                        const QString &summary) {
    return QJsonObject{
        {"type", "queue-operation"}, {"operation", "enqueue"}, {"timestamp", ts},
        {"content", QStringLiteral("<task-notification>\n<task-id>%1</task-id>\n"
                                   "<status>%2</status>\n<summary>Agent \"orchestrator\" %3"
                                   "</summary>\n</task-notification>").arg(id, status, summary)}};
}

const QString kPausedSummary = QStringLiteral("is waiting on its own background work");

QList<QJsonObject> agentLaunched(const QString &outputFile) {
    return {
        assistantToolUse("2026-10-31T06:08:24.000Z", "Agent", "toolu_agent",
                         QJsonObject{{"description", "Review"}}),
        userToolResult("2026-10-31T06:08:24.288Z", "toolu_agent",
                       QJsonObject{{"status", "async_launched"}, {"agentId", "ahelper"},
                                   {"outputFile", outputFile}},
                       QStringLiteral("Async agent launched successfully.")),
    };
}

}  // namespace

// ANTS-5773 INV-15 — a pause is not an end; "finished" is.
TEST(ClaudeBgTasksButton, Ants6322PausedAgentStaysPending) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString out = dir.filePath(QStringLiteral("ahelper.output"));
    touchFile(out);
    const QString tp = dir.filePath(QStringLiteral("s.jsonl"));
    writeLines(tp, agentLaunched(out)
        + QList<QJsonObject>{agentNotice("2026-10-31T06:12:40.000Z", "ahelper", "completed",
                                         kPausedSummary)});
    EXPECT_EQ(ClaudeBgTaskTracker::runningCounts(ClaudeBgTaskTracker::parseTranscript(tp)).agents, 1)
        << "the helper paused; it has not ended";

    appendLines(tp, {agentNotice("2026-10-31T06:30:00.000Z", "ahelper", "completed",
                                 QStringLiteral("finished"))});
    EXPECT_EQ(ClaudeBgTaskTracker::runningCounts(ClaudeBgTaskTracker::parseTranscript(tp)).agents, 0);
}

// ANTS-5773 INV-15 — a helper whose last notice was a pause ends when its meta
// file says finished, read by the poll with no transcript write.
TEST(ClaudeBgTasksButton, Ants6322MetaFileEndsPausedAgent) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString out = dir.filePath(QStringLiteral("ahelper.output"));
    touchFile(out);
    const QString tp = dir.filePath(QStringLiteral("s.jsonl"));
    writeLines(tp, agentLaunched(out)
        + QList<QJsonObject>{agentNotice("2026-10-31T06:12:40.000Z", "ahelper", "completed",
                                         kPausedSummary)});
    const QString meta = helperFile(dir, "s", "ahelper").replace(".jsonl", ".meta.json");
    const auto writeMeta = [&meta](const QByteArray &body) {
        QFile f(meta);
        ASSERT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write(body);
    };
    writeMeta(R"({"agentType":"general-purpose"})");

    ClaudeBgTaskTracker tracker;
    tracker.setTranscriptPath(tp);
    EXPECT_EQ(tracker.runningCount(), 1) << "no finished field: still running";

    writeMeta(R"({"agentType":"general-purpose","finished":true})");
    tracker.poll();
    EXPECT_EQ(tracker.runningCount(), 0);
}

// ANTS-5773 INV-15 (ANTS-6326) — Claude Code sets finished:true at a pause as
// well, clears it on resuming and sets it again at the end (measured on a live
// helper, 2026-10-31). So the flag ends nothing while other work runs, and a
// flag that clears puts the helper back.
TEST(ClaudeBgTasksButton, Ants6326PauseFlagDoesNotLatchAgentFinished) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString agentOut = dir.filePath(QStringLiteral("ahelper.output"));
    const QString shellOut = dir.filePath(QStringLiteral("b.output"));
    touchFile(agentOut);
    touchFile(shellOut);
    const QString tp = dir.filePath(QStringLiteral("s.jsonl"));
    writeLines(tp, agentLaunched(agentOut)
        + QList<QJsonObject>{agentNotice("2026-10-31T06:12:40.000Z", "ahelper", "completed",
                                         kPausedSummary)});
    const QString helper = helperFile(dir, "s", "ahelper");
    writeLines(helper, helperShell("2026-10-31T06:12:00.000Z", "b", shellOut));
    const QString meta = QString(helper).replace(".jsonl", ".meta.json");
    const auto writeMeta = [&meta](const QByteArray &body) {
        QFile f(meta);
        ASSERT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write(body);
    };
    const QByteArray stopped = R"({"agentType":"general-purpose","finished":true})";
    const QByteArray running = R"({"agentType":"general-purpose"})";
    writeMeta(stopped);

    ClaudeBgTaskTracker tracker;
    tracker.setTranscriptPath(tp);
    EXPECT_EQ(ClaudeBgTaskTracker::runningCounts(tracker.tasks()).agents, 1)
        << "paused on its own shell: the flag does not end it";
    EXPECT_EQ(ClaudeBgTaskTracker::runningCounts(tracker.tasks()).shells, 1);

    appendLines(helper, {helperLine(userNotification("2026-10-31T06:20:00.000Z", "b", "completed"))});
    writeMeta(running);
    tracker.poll();
    EXPECT_EQ(ClaudeBgTaskTracker::runningCounts(tracker.tasks()).agents, 1)
        << "its shell ended and it resumed: the earlier flag must not have stuck";

    writeMeta(stopped);
    tracker.poll();
    EXPECT_EQ(tracker.runningCount(), 0) << "the flag with nothing else running is the end";
}

namespace {

// SendMessage reviving a helper, as a real 2026-11-18 session wrote it.
QList<QJsonObject> agentResumed(const QString &ts, const QString &id) {
    return {
        assistantToolUse(ts, "SendMessage", "toolu_resume",
                         QJsonObject{{"to", id}, {"message", "Switch to the tag"}}),
        userToolResult(ts, "toolu_resume",
                       QJsonObject{{"success", true}, {"resumedAgentId", id},
                                   {"revivedAgentId", id}},
                       QStringLiteral("{\"success\":true,\"message\":\"Resuming agent\"}")),
    };
}

}  // namespace

// ANTS-5773 INV-16 (ANTS-6832) — a helper revived by SendMessage after its
// end notice runs again. Claude Code later repeats the old notice in a
// "remove" queue record; only an "enqueue" record's notice ends a task.
TEST(ClaudeBgTasksButton, Ants6832ResumedAgentRunsAgain) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString out = dir.filePath(QStringLiteral("ahelper.output"));
    touchFile(out);
    const QString tp = dir.filePath(QStringLiteral("s.jsonl"));
    const QJsonObject ended = agentNotice("2026-11-18T14:00:38.000Z", "ahelper", "completed",
                                          QStringLiteral("finished"));
    writeLines(tp, agentLaunched(out) + QList<QJsonObject>{ended});
    EXPECT_EQ(ClaudeBgTaskTracker::runningCounts(ClaudeBgTaskTracker::parseTranscript(tp)).agents, 0);

    appendLines(tp, agentResumed("2026-11-18T14:23:27.715Z", "ahelper"));
    EXPECT_EQ(ClaudeBgTaskTracker::runningCounts(ClaudeBgTaskTracker::parseTranscript(tp)).agents, 1)
        << "revived by SendMessage: running again";
    const qint64 newerProcess = QDateTime::fromString("2026-11-18T14:20:00.000Z", Qt::ISODateWithMs)
                                    .toMSecsSinceEpoch();
    ClaudeTranscript::Cursor cursor;
    ClaudeBgTaskAccum acc;
    EXPECT_EQ(ClaudeBgTaskTracker::runningCounts(
                  ClaudeBgTaskTracker::parseIncremental(tp, cursor, acc, newerProcess)).agents, 1)
        << "resumed under a newer Claude process: the resume is its start";

    QJsonObject repeated = ended;
    repeated["operation"] = "remove";
    repeated["timestamp"] = "2026-11-18T14:24:00.000Z";
    appendLines(tp, {repeated});
    EXPECT_EQ(ClaudeBgTaskTracker::runningCounts(ClaudeBgTaskTracker::parseTranscript(tp)).agents, 1)
        << "a remove record repeating the old notice ends nothing";

    appendLines(tp, {agentNotice("2026-11-18T14:40:00.000Z", "ahelper", "completed",
                                 QStringLiteral("finished"))});
    EXPECT_EQ(ClaudeBgTaskTracker::runningCounts(ClaudeBgTaskTracker::parseTranscript(tp)).agents, 0)
        << "its next end notice ends it";
}

// ANTS-5773 INV-16 (ANTS-6832) — a revived helper that was never tracked (it
// ran in the foreground) starts an agent task.
TEST(ClaudeBgTasksButton, Ants6832ResumedUntrackedAgentRuns) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString tp = dir.filePath(QStringLiteral("s.jsonl"));
    writeLines(tp, QList<QJsonObject>{agentNotice("2026-11-18T14:00:38.000Z", "afore",
                                                  "completed", QStringLiteral("finished"))}
                   + agentResumed("2026-11-18T14:23:27.715Z", "afore"));
    EXPECT_EQ(ClaudeBgTaskTracker::runningCounts(ClaudeBgTaskTracker::parseTranscript(tp)).agents, 1);
}


// ANTS-6404 — a Monitor that expires gets a notice with no <status>, only an
// "[Monitor expired after …]" event; it must end the monitor. An ordinary
// event notice still ends nothing (ANTS-5773 INV-4).
TEST(ClaudeBgTasksButton, Ants6404ExpiredMonitorEnds) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    auto notice = [](const QString &ts, const QString &event) {
        return QJsonObject{
            {"type", "user"}, {"timestamp", ts},
            {"message", QJsonObject{{"role", "user"}, {"content", QStringLiteral(
                "<task-notification>\n<task-id>bh5643sks</task-id>\n"
                "<summary>Monitor event: \"push gate\"</summary>\n<event>%1</event>\n"
                "</task-notification>").arg(event)}}}};
    };
    QList<QJsonObject> lines{
        assistantToolUse("2026-11-05T09:52:36.000Z", "Monitor", "toolu_01VT",
                         QJsonObject{{"description", "push gate"}}),
        userToolResult("2026-11-05T09:52:37.000Z", "toolu_01VT",
                       QJsonObject{{"taskId", "bh5643sks"}, {"timeoutMs", 1800000}},
                       "Monitor started (task bh5643sks, expires in 30m)."),
        notice("2026-11-05T10:00:00.000Z", "[build] job 3 of 5 passed"),
    };
    const QString tp = dir.filePath(QStringLiteral("m.jsonl"));
    writeLines(tp, lines);
    auto running = ClaudeBgTaskTracker::parseTranscript(tp);
    ASSERT_EQ(running.size(), 1);
    EXPECT_FALSE(running[0].finished) << "an ordinary event notice ends nothing";

    lines << notice("2026-11-05T10:22:37.000Z",
                    "[Monitor expired after 30m with 9 events delivered. "
                    "Re-arm it if you still need the watch.]");
    writeLines(tp, lines);
    const auto expired = ClaudeBgTaskTracker::parseTranscript(tp);
    ASSERT_EQ(expired.size(), 1);
    EXPECT_TRUE(expired[0].finished) << "the expiry notice ends the monitor";
    EXPECT_EQ(ClaudeBgTaskTracker::runningCounts(expired).monitors, 0);
}

// ANTS-6627 — a helper's last line still being written is not a move, so a
// poll does not rescan for it; the finished line is.
TEST(ClaudeBgTasksButton, Ants6627PartialHelperLineIsNotAMove) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString out = dir.filePath(QStringLiteral("b.output"));
    touchFile(out);
    const QString tp = dir.filePath(QStringLiteral("s.jsonl"));
    writeLines(tp, {});
    const QString helper = helperFile(dir, "s", "ahelper");
    writeLines(helper, helperShell("2026-10-30T18:09:02.000Z", "b", out));
    const QByteArray end = jsonLine(helperLine(
        userNotification("2026-10-30T18:31:02.000Z", "b", "failed"))).toUtf8();
    const auto appendRaw = [&](const QByteArray &bytes) {
        QFile f(helper);
        ASSERT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Append));
        f.write(bytes);
    };
    appendRaw(end.left(end.size() / 2));

    ClaudeTranscript::Cursor cursor;
    ClaudeBgTaskAccum acc;
    ClaudeBgTaskTracker::parseIncremental(tp, cursor, acc);
    EXPECT_FALSE(ClaudeBgTaskTracker::walkHelperTranscripts(tp, acc))
        << "an unfinished last line is not a move";

    appendRaw(end.mid(end.size() / 2));
    EXPECT_TRUE(ClaudeBgTaskTracker::walkHelperTranscripts(tp, acc))
        << "the finished line is read";
    EXPECT_EQ(ClaudeBgTaskTracker::runningCounts(ClaudeBgTaskTracker::finalize(acc)).shells, 0);
}

// ANTS-6986 — a helper file replaced by a shorter one is re-read from the
// top. The launch it repeats keeps its one row, so the shell counts once.
TEST(ClaudeBgTasksButton, Ants6986ReplacedHelperCountsOnce) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString longOut = dir.filePath(QStringLiteral("b-long-output-name.output"));
    const QString shortOut = dir.filePath(QStringLiteral("b.output"));
    touchFile(longOut);
    touchFile(shortOut);
    const QString tp = dir.filePath(QStringLiteral("s.jsonl"));
    writeLines(tp, {});
    const QString helper = helperFile(dir, "s", "ahelper");
    writeLines(helper, helperShell("2026-10-30T18:09:02.000Z", "b", longOut));

    ClaudeTranscript::Cursor cursor;
    ClaudeBgTaskAccum acc;
    ClaudeBgTaskTracker::parseIncremental(tp, cursor, acc);
    ASSERT_EQ(ClaudeBgTaskTracker::runningCounts(ClaudeBgTaskTracker::finalize(acc)).shells, 1);

    // The same launch, written shorter: the cursor cannot resume.
    writeLines(helper, helperShell("2026-10-30T18:09:02.000Z", "b", shortOut));
    ASSERT_LT(QFileInfo(helper).size(), acc.helperCursors.value(helper).offset);
    EXPECT_TRUE(ClaudeBgTaskTracker::walkHelperTranscripts(tp, acc));
    EXPECT_EQ(ClaudeBgTaskTracker::runningCounts(ClaudeBgTaskTracker::finalize(acc)).shells, 1)
        << "a re-read helper's launch must not count twice";
}

// ANTS-6627 — a foreground helper's result with a completion status ends no
// task, though its text names a running one; a BashOutput-style result does.
TEST(ClaudeBgTasksButton, Ants6627ForegroundAgentResultEndsNothing) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString out = dir.filePath(QStringLiteral("bwmysc2h1.output"));
    touchFile(out);
    const QString tp = dir.filePath(QStringLiteral("s.jsonl"));
    QList<QJsonObject> ev = timedOutShell(out);
    ev << assistantToolUse("2026-10-19T10:45:00.000Z", "Agent", "toolu_fg",
                           QJsonObject{{"description", "Review"}})
       << userToolResult("2026-10-19T10:50:00.000Z", "toolu_fg",
                         QJsonObject{{"status", "completed"}},
                         QStringLiteral("Reviewed. The build bwmysc2h1 is still running."));
    writeLines(tp, ev);
    auto tasks = ClaudeBgTaskTracker::parseTranscript(tp);
    ASSERT_EQ(tasks.size(), 1);
    EXPECT_FALSE(tasks[0].finished) << "a helper's result is not the shell's end";

    ev << userToolResult("2026-10-19T10:55:00.000Z", "toolu_out",
                         QJsonObject{{"status", "completed"}},
                         QStringLiteral("bwmysc2h1 exited with code 0"));
    writeLines(tp, ev);
    tasks = ClaudeBgTaskTracker::parseTranscript(tp);
    ASSERT_EQ(tasks.size(), 1);
    EXPECT_TRUE(tasks[0].finished) << "a completion result naming the id still ends it";
}

// ANTS-7317 — trackers on one transcript share its walk, so a helper one of
// them read reaches the other, whose own helper walk then finds nothing new.
TEST(ClaudeBgTasksButton, Ants7317HelperReadBySiblingReachesTracker) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString out = dir.filePath(QStringLiteral("b.output"));
    touchFile(out);
    const QString tp = dir.filePath(QStringLiteral("s.jsonl"));
    writeLines(tp, helperCompleted(dir.filePath(QStringLiteral("ahelper.output"))));

    ClaudeBgTaskTracker a, b;
    a.setTranscriptPath(tp);
    b.setTranscriptPath(tp);
    ASSERT_EQ(b.runningCount(), 0);

    writeLines(helperFile(dir, "s", "ahelper"),
               helperShell("2026-10-30T18:09:02.000Z", "b", out));
    a.poll();
    ASSERT_EQ(a.runningCount(), 1);
    b.poll();
    EXPECT_EQ(b.runningCount(), 1) << "a helper the sibling read never reached this tracker";
}
