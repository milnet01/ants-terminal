// PTY read back-pressure — see spec.md. ANTS-5026.
//
// Why this exists: Pty::onReadReady reads in a loop until EAGAIN and never
// checks, inside that loop, whether the read notifier was just disabled —
// so a pause requested from inside a dataReceived handler (exactly what
// VtStream does when too many parse batches are in flight) only takes
// effect after the loop drains whatever the kernel already had queued. The
// same loop shape lets a later setReadEnabled(true) after EOF re-enter the
// EOF branch a second time and reap an unrelated process via a bare
// waitpid(-1, ...). This is a behavioural test, not a source-grep: the
// claim is about what arrives on Pty's signals and what waitpid actually
// reaps, which only a real child process and a real pumped event loop can
// show (spec.md "Why behavioural").

#include "ptyhandler.h"

#include "../../_support/expect.h"

#include <gtest/gtest.h>

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QTemporaryDir>

#include <chrono>
#include <cerrno>
#include <cstring>
#include <string>
#include <sys/stat.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

ANTS_TEST_SCOPE();

namespace {

// Writes `body` to `dir`/`name`, marks it executable, and returns its
// absolute path. Empty string on failure.
QString writeExecutableScript(QTemporaryDir &dir, const QString &name,
                               const QByteArray &body) {
    QString path = dir.path() + "/" + name;
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return QString();
    f.write(body);
    f.close();
    const QByteArray pathBytes = path.toLocal8Bit();
    if (::chmod(pathBytes.constData(), 0755) != 0) return QString();
    return path;
}

// Pumps the calling thread's event loop for up to `budgetMs`, in short
// slices so a signal delivered mid-window is observed promptly.
void pumpFor(int budgetMs) {
    QElapsedTimer clock;
    clock.start();
    while (clock.elapsed() < budgetMs) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    }
}

// INV-5 — one read wake drains at most Pty::kReadBudgetBytes, plus the read
// that crossed it, before it returns to the event loop (ANTS-7328). The
// handler stands in for the parse cost (about 1 ms per 16 KiB), which gives
// the flooding child time to refill, so without the budget the loop keeps
// reading. Once 256 KiB has arrived, so the flood runs at full speed, an
// event is queued; it records how much more arrived before it ran. Past
// 4 MiB the handler pauses reads, so a loop with no budget still ends and
// the check fails instead of hanging.
void checkWakeYieldsAfterBudget() {
    QTemporaryDir dir;
    if (!dir.isValid()) {
        expect(false, "ANTS-7328-INV-5-setup", "could not create QTemporaryDir");
        return;
    }
    const QString script =
        writeExecutableScript(dir, "flood5.sh", "#!/bin/sh\nexec yes\n");
    if (script.isEmpty()) {
        expect(false, "ANTS-7328-INV-5-setup", "could not write flood5.sh");
        return;
    }

    Pty pty;
    qint64 received = 0;
    qint64 queuedAt = -1;
    qint64 receivedWhenQueuedRan = -1;
    QObject::connect(&pty, &Pty::dataReceived, [&](const QByteArray &d) {
        received += d.size();
        if (queuedAt < 0 && received > 256 * 1024) {
            queuedAt = received;
            QMetaObject::invokeMethod(
                &pty, [&] { receivedWhenQueuedRan = received - queuedAt; },
                Qt::QueuedConnection);
        }
        QElapsedTimer cost;
        cost.start();
        while (cost.nsecsElapsed() < 1000000LL * d.size() / 16384) {}
        if (received > 4 * 1024 * 1024) pty.setReadEnabled(false);
    });

    if (!pty.start(script)) {
        expect(false, "ANTS-7328-INV-5-setup", "Pty::start(flood5.sh) failed");
        return;
    }
    QElapsedTimer wait;
    wait.start();
    while (receivedWhenQueuedRan < 0 && wait.elapsed() < 10000) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    }
    pty.setReadEnabled(false);

    const qint64 bound = Pty::kReadBudgetBytes + 16384;
    expect(receivedWhenQueuedRan >= 0, "ANTS-7328-INV-5-setup",
           "the event queued during the flood never ran");
    expect(receivedWhenQueuedRan >= 0 && receivedWhenQueuedRan <= bound,
           "ANTS-7328-INV-5",
           "an event queued during a flood ran only after " +
           std::to_string(receivedWhenQueuedRan) + " more bytes; one wake may read "
           "at most " + std::to_string(bound) + " before yielding");
}

// INV-1 — a pause requested from inside the first dataReceived handler must
// stop delivery before a second chunk arrives.
//
// Determinism: reads are disabled BEFORE the flooding child ("exec yes")
// gets to write anything, so nothing drains while the child fills the
// kernel PTY buffer and blocks on write() during the bounded wait below.
// Re-enabling reads then hands onReadReady a backlog far larger than one
// read() call returns — a Linux PTY master read returns at most a few KB
// per call while tens of KB sit queued — so the unfixed loop, which never
// re-checks the notifier once it starts draining, emits several chunks
// before the caller's pause request has any effect.
void checkPauseHonouredAtOnce() {
    QTemporaryDir dir;
    if (!dir.isValid()) {
        expect(false, "ANTS-5026-INV-1-setup", "could not create QTemporaryDir");
        return;
    }
    const QString script =
        writeExecutableScript(dir, "flood.sh", "#!/bin/sh\nexec yes\n");
    if (script.isEmpty()) {
        expect(false, "ANTS-5026-INV-1-setup", "could not write flood.sh");
        return;
    }

    Pty pty;
    int chunkCount = 0;
    bool pauseRequested = false;
    QObject::connect(&pty, &Pty::dataReceived,
                      [&](const QByteArray &) {
                          ++chunkCount;
                          if (!pauseRequested) {
                              pauseRequested = true;
                              pty.setReadEnabled(false);
                          }
                      });

    if (!pty.start(script)) {
        expect(false, "ANTS-5026-INV-1-setup",
               "Pty::start(flood.sh) failed — cannot exercise the read loop");
        return;
    }

    // Disable reads immediately, before the event loop has had any chance
    // to deliver the notifier once. No processEvents() call happens between
    // start() and this line.
    pty.setReadEnabled(false);

    // Let the flooding child fill the kernel PTY buffer and block on
    // write(). Bounded, not polling on a condition — there is nothing to
    // observe yet since reads are disabled.
    std::this_thread::sleep_for(std::chrono::milliseconds(600));

    chunkCount = 0;
    pauseRequested = false;
    pty.setReadEnabled(true);
    // Wait on the first chunk, not a fixed window: under a loaded push hook
    // the child started later than 600 ms and nothing arrived (push-5531,
    // 2026-09-28). Then pump a fixed window to catch any further chunk.
    QElapsedTimer firstChunk;
    firstChunk.start();
    while (!pauseRequested && firstChunk.elapsed() < 5000) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    }
    pumpFor(600);

    expect(pauseRequested, "ANTS-5026-INV-1-setup",
           "no dataReceived arrived after re-enabling reads on a flooding "
           "child — cannot exercise the pause request");
    expect(chunkCount == 1, "ANTS-5026-INV-1",
           "expected exactly 1 dataReceived chunk after the handler paused "
           "on the first one (kernel buffer pre-filled by a blocked `exec "
           "yes`); got " + std::to_string(chunkCount) +
           " — the read loop kept draining after setReadEnabled(false) was "
           "called from inside the handler");
}

// INV-2 — finished must fire at most once, even if reads are re-enabled
// after EOF has already been processed.
void checkNoDoubleFinishedAfterEof() {
    QTemporaryDir dir;
    if (!dir.isValid()) {
        expect(false, "ANTS-5026-INV-2-setup", "could not create QTemporaryDir");
        return;
    }
    const QString script =
        writeExecutableScript(dir, "quick_exit.sh", "#!/bin/sh\nexit 0\n");
    if (script.isEmpty()) {
        expect(false, "ANTS-5026-INV-2-setup", "could not write quick_exit.sh");
        return;
    }

    Pty pty;
    int finishedCount = 0;
    QObject::connect(&pty, &Pty::finished,
                      [&](int) { ++finishedCount; });

    if (!pty.start(script)) {
        expect(false, "ANTS-5026-INV-2-setup",
               "Pty::start(quick_exit.sh) failed — cannot exercise EOF");
        return;
    }

    {
        QElapsedTimer clock;
        clock.start();
        while (finishedCount == 0 && clock.elapsed() < 3000) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        }
    }
    if (finishedCount != 1) {
        expect(false, "ANTS-5026-INV-2-setup",
               "expected exactly 1 finished() before ever touching "
               "setReadEnabled — got " + std::to_string(finishedCount) +
               "; broken test setup, not the defect this test targets");
        return;
    }

    // The notifier is level-triggered and the master fd stays open after
    // EOF (only the destructor closes it) — re-enabling reads here is
    // exactly what VtStream::drainAck does unconditionally on every ack,
    // including one that lands after EOF.
    pty.setReadEnabled(true);
    pumpFor(500);

    expect(finishedCount == 1, "ANTS-5026-INV-2",
           "expected finished() to fire exactly once even after "
           "re-enabling reads post-EOF; got " + std::to_string(finishedCount) +
           " — the read loop re-entered the EOF branch a second time and "
           "emitted finished() again for the same child");
}

// INV-3 — a reap triggered by the read loop after EOF must never call
// waitpid with "any child" semantics, or it can steal an unrelated zombie.
void checkNoZombieStealAfterEof() {
    QTemporaryDir dir;
    if (!dir.isValid()) {
        expect(false, "ANTS-5026-INV-3-setup", "could not create QTemporaryDir");
        return;
    }
    const QString script =
        writeExecutableScript(dir, "quick_exit2.sh", "#!/bin/sh\nexit 0\n");
    if (script.isEmpty()) {
        expect(false, "ANTS-5026-INV-3-setup", "could not write quick_exit2.sh");
        return;
    }

    Pty pty;
    int finishedCount = 0;
    QObject::connect(&pty, &Pty::finished,
                      [&](int) { ++finishedCount; });

    if (!pty.start(script)) {
        expect(false, "ANTS-5026-INV-3-setup",
               "Pty::start(quick_exit2.sh) failed — cannot exercise EOF");
        return;
    }

    {
        QElapsedTimer clock;
        clock.start();
        while (finishedCount == 0 && clock.elapsed() < 3000) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        }
    }
    if (finishedCount != 1) {
        expect(false, "ANTS-5026-INV-3-setup",
               "expected exactly 1 finished() before forking the unrelated "
               "child — got " + std::to_string(finishedCount) +
               "; broken test setup, not the defect this test targets");
        return;
    }

    // A child that belongs to THIS test process, not to the Pty at all.
    // It calls nothing but _exit(0) — no Qt, no allocation, no stdio —
    // so it is safe to run in the forked copy of a threaded process.
    const pid_t unrelatedPid = ::fork();
    if (unrelatedPid == 0) {
        ::_exit(0);
    }
    if (unrelatedPid < 0) {
        expect(false, "ANTS-5026-INV-3-setup",
               std::string("fork() failed: ") + std::strerror(errno));
        return;
    }

    // Re-enable reads on the already-finished Pty, twice. If the read loop
    // re-enters its EOF branch (INV-2's defect), it calls waitpid with the
    // Pty's own childPid. The first EOF pass leaves that pid set when its
    // WNOHANG waitpid ran before the child finished exiting, so one extra
    // pass may only reap the Pty's own child. By the second extra pass the
    // pid is -1, i.e. "any child", whichever way the first pass went.
    for (int pass = 0; pass < 2; ++pass) {
        pty.setReadEnabled(true);
        pumpFor(300);
    }

    int status = 0;
    errno = 0;
    pid_t reapedByTest = -1;
    {
        QElapsedTimer clock;
        clock.start();
        do {
            reapedByTest = ::waitpid(unrelatedPid, &status, WNOHANG);
        } while (reapedByTest == 0 && clock.elapsed() < 500);
    }
    const int reapErrno = errno;

    expect(reapedByTest == unrelatedPid, "ANTS-5026-INV-3",
           "expected this test's own waitpid(" + std::to_string(unrelatedPid) +
           ", WNOHANG) to reap the unrelated child it forked; got return " +
           std::to_string(reapedByTest) + " (errno=" + std::to_string(reapErrno) +
           " " + std::strerror(reapErrno) + ") — the Pty's read loop already "
           "reaped it via a waitpid(-1, ...) triggered by re-enabling reads "
           "after EOF");

    // Leak no zombie regardless of which side reaped it: if our own
    // waitpid above did not consume it, try once more (harmless if it is
    // already gone — WNOHANG then returns -1/ECHILD).
    if (reapedByTest != unrelatedPid) {
        ::waitpid(unrelatedPid, nullptr, WNOHANG);
    }
}

// INV-4 (ANTS-6658) — a child that closes the terminal shortly before it
// exits still reports its exit code. The master reads EOF while the child
// is not yet reapable; the reap must poll again, not give up at once.
void checkExitCodeKeptWhenReapLags() {
    QTemporaryDir dir;
    if (!dir.isValid()) {
        expect(false, "ANTS-6658-INV-4-setup", "could not create QTemporaryDir");
        return;
    }
    // Every terminal fd is closed, so the master reads EOF, then the child
    // lives on for 150 ms before exiting 7.
    const QString script = writeExecutableScript(
        dir, "late_exit.sh",
        "#!/bin/sh\nexec </dev/null >/dev/null 2>&1\nsleep 0.15\nexit 7\n");
    if (script.isEmpty()) {
        expect(false, "ANTS-6658-INV-4-setup", "could not write late_exit.sh");
        return;
    }

    Pty pty;
    int finishedCount = 0;
    int exitCode = -2;
    QObject::connect(&pty, &Pty::finished, [&](int code) {
        ++finishedCount;
        exitCode = code;
    });
    if (!pty.start(script)) {
        expect(false, "ANTS-6658-INV-4-setup", "Pty::start(late_exit.sh) failed");
        return;
    }
    QElapsedTimer clock;
    clock.start();
    while (finishedCount == 0 && clock.elapsed() < 3000)
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);

    expect(finishedCount == 1, "ANTS-6658-INV-4",
           "expected exactly 1 finished(); got " + std::to_string(finishedCount));
    expect(exitCode == 7, "ANTS-6658-INV-4",
           "expected finished(7) from a child that exits 150 ms after closing "
           "the terminal; got finished(" + std::to_string(exitCode) +
           ") — the EOF reap gave up before the child was reapable");
    expect(pty.childPid() == -1, "ANTS-6658-INV-4",
           "the child was not reaped at EOF, so its zombie stays until the tab closes");
}

// INV-4 — the poll is bounded: a child that outlives it is reported as not
// reaped, once, and keeps its pid for the destructor.
void checkReapGivesUpAfterItsWindow() {
    QTemporaryDir dir;
    if (!dir.isValid()) {
        expect(false, "ANTS-6658-INV-4-setup", "could not create QTemporaryDir");
        return;
    }
    const QString script = writeExecutableScript(
        dir, "very_late_exit.sh",
        "#!/bin/sh\nexec </dev/null >/dev/null 2>&1\nsleep 2\nexit 7\n");
    if (script.isEmpty()) {
        expect(false, "ANTS-6658-INV-4-setup", "could not write very_late_exit.sh");
        return;
    }

    Pty pty;
    int finishedCount = 0;
    int exitCode = -2;
    QObject::connect(&pty, &Pty::finished, [&](int code) {
        ++finishedCount;
        exitCode = code;
    });
    if (!pty.start(script)) {
        expect(false, "ANTS-6658-INV-4-setup", "Pty::start(very_late_exit.sh) failed");
        return;
    }
    QElapsedTimer clock;
    clock.start();
    while (finishedCount == 0 && clock.elapsed() < 3000)
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);

    expect(finishedCount == 1 && exitCode == -1, "ANTS-6658-INV-4",
           "want one finished(-1) once the reap window has passed; got " +
               std::to_string(finishedCount) + " with code " +
               std::to_string(exitCode));
    expect(pty.childPid() > 0, "ANTS-6658-INV-4",
           "the pid of a child not yet reaped was dropped");
}

// INV-6 (ANTS-8070) — the shell ends the tab though a program it started in
// the background still holds the terminal. The trap keeps that program alive
// through the hangup the kernel sends when the shell exits.
void checkShellExitEndsTheTab(const QByteArray &background) {
    const std::string label = "ANTS-8070-INV-6 (" + background.toStdString() + ")";
    QTemporaryDir dir;
    const QString script = writeExecutableScript(
        dir, "leaves_a_job.sh",
        "#!/bin/sh\ntrap '' HUP\n" + background + " &\necho last-words\nexit 7\n");
    if (!dir.isValid() || script.isEmpty()) {
        expect(false, label.c_str(), "setup: could not write the script");
        return;
    }
    Pty pty;
    int finishedCount = 0;
    int exitCode = -2;
    bool saidIt = false;
    QByteArray head;
    QObject::connect(&pty, &Pty::dataReceived, [&](const QByteArray &d) {
        if (saidIt) return;
        head += d;
        saidIt = head.contains("last-words");
    });
    QObject::connect(&pty, &Pty::finished, [&](int code) {
        ++finishedCount;
        exitCode = code;
    });
    if (!pty.start(script)) {
        expect(false, label.c_str(), "setup: Pty::start failed");
        return;
    }
    QElapsedTimer clock;
    clock.start();
    while (finishedCount == 0 && clock.elapsed() < 5000)
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    pumpFor(100);
    expect(finishedCount == 1 && exitCode == 7, label.c_str(),
           "want one finished(7) from the shell; got " + std::to_string(finishedCount) +
               " with code " + std::to_string(exitCode));
    expect(saidIt, label.c_str(), "the shell's last output was lost");
}

}  // namespace

TEST(PtyReadBackpressure, ReapGivesUpAfterWindow) {
    expect_reset();
    checkReapGivesUpAfterItsWindow();
    EXPECT_EQ(0, expect_finish());
}

TEST(PtyReadBackpressure, PauseHonouredOnce) {
    expect_reset();
    checkPauseHonouredAtOnce();
    EXPECT_EQ(0, expect_finish());
}

TEST(PtyReadBackpressure, DoubleFinishedAfterEof) {
    expect_reset();
    checkNoDoubleFinishedAfterEof();
    EXPECT_EQ(0, expect_finish());
}

TEST(PtyReadBackpressure, ZombieStealAfterEof) {
    expect_reset();
    checkNoZombieStealAfterEof();
    EXPECT_EQ(0, expect_finish());
}

TEST(PtyReadBackpressure, ExitCodeKeptWhenReapLags) {
    expect_reset();
    checkExitCodeKeptWhenReapLags();
    EXPECT_EQ(0, expect_finish());
}

TEST(PtyReadBackpressure, WakeYieldsAfterBudget) {
    expect_reset();
    checkWakeYieldsAfterBudget();
    EXPECT_EQ(0, expect_finish());
}

TEST(PtyReadBackpressure, ShellExitEndsTab) {
    expect_reset();
    checkShellExitEndsTheTab("sleep 8");
    EXPECT_EQ(0, expect_finish());
}

TEST(PtyReadBackpressure, ShellExitEndsTab2) {
    expect_reset();
    checkShellExitEndsTheTab("yes");
    EXPECT_EQ(0, expect_finish());
}
