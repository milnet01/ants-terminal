// Feature-conformance test for spec.md — asserts that the Claude Code
// transcript parser handles events larger than 32 KB without losing state
// and that decodeProjectPath preserves hyphens in directory names when a
// filesystem probe can disambiguate them.
//
// Links against src/claudeintegration.cpp. GUI-free (QCoreApplication only).
//
// Exit 0 = all assertions hold. Non-zero = regression.

#include "claudeintegration.h"

#include <gtest/gtest.h>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QProcess>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>

#include <limits>
#include <QThread>

#include <atomic>
#include <cstdio>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

namespace {

int inv1TailGrowsPastLargeEvent() {
    QTemporaryDir tmp;
    if (!tmp.isValid()) {
        std::fprintf(stderr, "[inv1] temp dir unusable\n");
        return 1;
    }

    // Construct a transcript whose FINAL line is a user tool_result whose
    // inline content exceeds the historical 32 KB tail window. Ordering
    // matters: the fat event has to be the last line for the old firstLine-
    // skip path to actually eat it. If we put a small event after it, the
    // old code gets away with reading the small event unharmed.
    //
    // Under the old window:
    //   seek(size - 32KB) lands inside the fat event's line.
    //   readLine() consumes up to the newline after the fat event.
    //   firstLine=true → that content is skipped.
    //   atEnd → loop exits with zero events → state unchanged.
    //
    // Under the growing window:
    //   32 KB → no newline in buffer → double → eventually finds the
    //   newline preceding the fat event → trim → parse the fat event.
    //   type=user with a tool_result → newState=Thinking, detail="processing result".
    const QString blob(40 * 1024, QLatin1Char('x'));
    const QByteArray fatTrailingEvent =
        QStringLiteral("{\"type\":\"user\",\"message\":"
                       "{\"content\":[{\"type\":\"tool_result\","
                       "\"tool_use_id\":\"t1\",\"content\":\"%1\"}]}}")
            .arg(blob)
            .toUtf8();

    const QString path = tmp.path() + "/large.jsonl";
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly)) return 1;
    f.write(R"({"type":"user","message":{"content":"do a thing"}})"
            "\n");
    f.write(R"({"type":"assistant","message":{"stop_reason":"tool_use",)"
            R"("content":[{"type":"tool_use","name":"Read","input":{}}]}})"
            "\n");
    f.write(fatTrailingEvent);
    f.write("\n");
    f.close();

    ClaudeIntegration ci;
    QSignalSpy stateSpy(&ci, &ClaudeIntegration::stateChanged);
    ci.parseTranscriptForState(path);
    QCoreApplication::processEvents();

    const ClaudeState state = ci.currentState();
    const bool ok = (state == ClaudeState::Thinking) && stateSpy.count() >= 1;
    if (!ok) {
        std::fprintf(stderr,
                     "[inv1 tail-grows-past-large-event] state=%d signals=%lld  FAIL\n",
                     static_cast<int>(state),
                     static_cast<long long>(stateSpy.count()));
    }
    return ok ? 0 : 1;
}

int inv2TailGrowthBounded() {
    QTemporaryDir tmp;
    if (!tmp.isValid()) return 1;

    // Pathological: one decidable record, then more newline-free bytes than the
    // window cap (16 MiB + 1). A reader that stops at the cap sees only junk; a
    // reader with no cap walks back to the record.
    const QString path = tmp.path() + "/pathological.jsonl";
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly)) return 1;
    f.write(R"({"type":"assistant","message":{"stop_reason":"end_turn",)"
            R"("content":[{"type":"text","text":"done"}]}})" "\n");
    f.write(QByteArray(17LL * 1024 * 1024, 'x'));
    f.close();

    const ClaudeTranscriptSnapshot snap =
        ClaudeIntegration::parseTranscriptTail(path, false);
    const bool ok = !snap.stateDetermined;
    if (!ok) {
        std::fprintf(stderr, "[inv2 tail-growth-bounded] determined=%d (want 0)  FAIL\n",
                     snap.stateDetermined ? 1 : 0);
    }
    return ok ? 0 : 1;
}

int inv3LeafHyphenPreserved() {
    QTemporaryDir tmp;
    if (!tmp.isValid()) return 1;

    const QString leaf = "my-project";
    QDir root(tmp.path());
    if (!root.mkdir(leaf)) {
        std::fprintf(stderr, "[inv3] could not mkdir %s\n",
                     qUtf8Printable(leaf));
        return 1;
    }

    // Encode: tmp path is e.g. /tmp/qt_XXXXXX/my-project.
    // Claude encoding: every `/` → `-`. So for /tmp/qt_XXXXXX/my-project
    // the encoded form is `-tmp-qt_XXXXXX-my-project`.
    const QString realPath = tmp.path() + "/" + leaf;
    const QString encoded = "-" + realPath.mid(1).replace('/', '-');

    const QString decoded = ClaudeIntegration::decodeProjectPath(encoded);
    const bool ok = (decoded == realPath);
    if (!ok) {
        std::fprintf(stderr,
                     "[inv3 leaf-hyphen-preserved] encoded=%s decoded=%s want=%s  FAIL\n",
                     qUtf8Printable(encoded), qUtf8Printable(decoded),
                     qUtf8Printable(realPath));
    }
    return ok ? 0 : 1;
}

int inv4IntermediateHyphenPreserved() {
    QTemporaryDir tmp;
    if (!tmp.isValid()) return 1;

    QDir root(tmp.path());
    if (!root.mkpath("my-project/sub")) return 1;

    const QString realPath = tmp.path() + "/my-project/sub";
    const QString encoded = "-" + realPath.mid(1).replace('/', '-');

    const QString decoded = ClaudeIntegration::decodeProjectPath(encoded);
    const bool ok = (decoded == realPath);
    if (!ok) {
        std::fprintf(stderr,
                     "[inv4 intermediate-hyphen-preserved] decoded=%s want=%s  FAIL\n",
                     qUtf8Printable(decoded), qUtf8Printable(realPath));
    }
    return ok ? 0 : 1;
}

int inv5MissingPathFallsBackToSeparator() {
    // No filesystem entries created: decoder cannot probe, must fall back
    // to the legacy "every dash is a slash" behavior so well-formed cases
    // (no embedded hyphens) don't regress.
    const QString encoded = "-nonexistent-top-level-missing-path-segment";
    const QString decoded = ClaudeIntegration::decodeProjectPath(encoded);
    const QString want = "/nonexistent/top/level/missing/path/segment";
    const bool ok = (decoded == want);
    if (!ok) {
        std::fprintf(stderr,
                     "[inv5 missing-path-falls-back-to-separator] decoded=%s  FAIL\n",
                     qUtf8Printable(decoded));
    }
    return ok ? 0 : 1;
}

int inv6LegacyCaseStillWorks() {
    // Anchor: the path this very checkout lives at.
    // Encoded: all slashes flipped to dashes, leading `/` replaced by `-`.
    const QString encoded = "-mnt-Storage-Scripts-Linux-Ants";
    const QString want = "/mnt/Storage/Scripts/Linux/Ants";
    if (!QDir(want).exists()) {
        std::fprintf(stderr,
                     "[inv6 legacy-case] repo path %s missing on this host — skipping\n",
                     qUtf8Printable(want));
        return 0;
    }
    const QString decoded = ClaudeIntegration::decodeProjectPath(encoded);
    const bool ok = (decoded == want);
    if (!ok) {
        std::fprintf(stderr,
                     "[inv6 legacy-case-still-works] decoded=%s  FAIL\n",
                     qUtf8Printable(decoded));
    }
    return ok ? 0 : 1;
}

// ANTS-1867 investigation: on a found!=child mismatch, dump enough /proc
// state to decide WHY findClaudeChildPid missed the child — is the child a
// direct child of this process (ppid==self), and which task/<tid>/children
// (if any) list it? Prints only on failure, so it's free on green.
void dumpChildProcDiag(const char *tag, pid_t self, pid_t child) {
    // child ppid + comm
    QFile st(QString("/proc/%1/stat").arg(child));
    QString ppid = "?", comm = "?";
    if (st.open(QIODevice::ReadOnly)) {
        const QString s = QString::fromUtf8(st.readAll());
        const int rp = s.lastIndexOf(')');
        if (rp >= 0) {
            const QStringList f = s.mid(rp + 2).split(' ');
            if (f.size() >= 2) ppid = f[1];
        }
        const int lp = s.indexOf('(');
        if (lp >= 0 && rp > lp) comm = s.mid(lp + 1, rp - lp - 1);
    } else {
        ppid = "<no /proc/child/stat>";
    }
    QFile cl(QString("/proc/%1/cmdline").arg(child));
    QByteArray cmd;
    if (cl.open(QIODevice::ReadOnly)) { cmd = cl.readAll(); cmd.replace('\0', '|'); }
    std::fprintf(stderr,
                 "[%s DIAG] self=%d child=%d child_ppid=%s child_comm=%s "
                 "child_cmdline=[%s]\n",
                 tag, static_cast<int>(self), static_cast<int>(child),
                 ppid.toUtf8().constData(), comm.toUtf8().constData(),
                 cmd.constData());
    QDir td(QString("/proc/%1/task").arg(self));
    for (const QString &tid : td.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        QFile cf(QString("/proc/%1/task/%2/children").arg(self).arg(tid));
        if (!cf.open(QIODevice::ReadOnly)) {
            std::fprintf(stderr, "[%s DIAG]   task %s children=<no-open>\n",
                         tag, tid.toUtf8().constData());
            continue;
        }
        const QString kids = QString::fromUtf8(cf.readAll()).trimmed();
        std::fprintf(stderr, "[%s DIAG]   task %s children=[%s]\n",
                     tag, tid.toUtf8().constData(), kids.toUtf8().constData());
    }
}

// The kernel sets /proc/<pid>/comm during execve (begin_new_exec) BEFORE it
// fills arg_start/arg_end for /proc/<pid>/cmdline (create_elf_tables). A child
// preempted in that window — common on a loaded CI runner — reads back an
// empty cmdline, which findClaudeChildPid's isClaudePid correctly rejects (a
// process mid-exec is not yet "running claude"; production polls every 2 s and
// self-heals on the next tick). A one-shot test must wait for the child's argv
// to land before asserting detection, else it races the kernel. Bounded poll,
// ~1.5 s cap; returns false if argv never lands (the caller's assert then
// fails loudly rather than hanging). This is why inv9 settles before probing.
//
// A non-empty cmdline is not enough: before execve starts, the forked child
// still carries the PARENT's argv (test_claude ...), and CI caught inv7
// probing in that window. So it waits for argv[0] to name the fake `claude`.
bool waitForCmdlineReady(pid_t pid) {
    if (pid <= 0) return false;
    for (int i = 0; i < 150; ++i) {
        QFile f(QString("/proc/%1/cmdline").arg(pid));
        if (f.open(QIODevice::ReadOnly)) {
            const QByteArray argv0 = f.readAll().split('\0').value(0);
            f.close();
            if (QFileInfo(QString::fromLocal8Bit(argv0)).fileName()
                == QLatin1String("claude"))
                return true;
        }
        QThread::msleep(10);
    }
    return false;
}

int inv7FindClaudeChildPidDetectsChild() {
    // ANTS-1845: after the early-out refactor of findClaudeChildPid, a
    // direct `claude`-named child of the shell must still be detected via
    // the kernel children file (the fast path). This is the live detection
    // primitive (every 2 s × tab) — a refactor bug here silently breaks
    // every Claude status indicator, so lock the behaviour.
    QTemporaryDir tmp;
    if (!tmp.isValid()) return 1;

    const QString sleepBin = QStandardPaths::findExecutable("sleep");
    if (sleepBin.isEmpty()) {
        std::fprintf(stderr, "[inv7] no 'sleep' on PATH — skipping\n");
        return 0;
    }

    // Symlink the real sleep binary under the basename "claude" so the
    // child's argv[0] basename matches isClaudeBin(). exec follows the
    // symlink; QProcess sets argv[0] to the program path we hand it.
    const QString fakeClaude = tmp.path() + "/claude";
    if (!QFile::link(sleepBin, fakeClaude)) {
        std::fprintf(stderr, "[inv7] could not symlink %s -> %s\n",
                     qUtf8Printable(fakeClaude), qUtf8Printable(sleepBin));
        return 1;
    }

    QProcess proc;
    proc.setProgram(fakeClaude);
    proc.setArguments({QStringLiteral("30")});
    proc.start();
    if (!proc.waitForStarted(3000)) {
        std::fprintf(stderr, "[inv7] fake claude failed to start\n");
        return 1;
    }
    const pid_t child = static_cast<pid_t>(proc.processId());

    // Wait out the mid-execve window so /proc/<child>/cmdline is populated
    // before we probe — see waitForCmdlineReady().
    waitForCmdlineReady(child);
    const pid_t found = ClaudeIntegration::findClaudeChildPid(::getpid());

    const bool ok = (found == child);
    if (!ok) dumpChildProcDiag("inv7", ::getpid(), child);  // before kill()

    proc.kill();
    proc.waitForFinished(3000);

    if (!ok) {
        std::fprintf(stderr,
                     "[inv7 findclaudechildpid-detects-child] child=%d found=%d  FAIL\n",
                     static_cast<int>(child), static_cast<int>(found));
    }
    return ok ? 0 : 1;
}

// A QThread that forks the fake-claude child from its own (non-leader)
// thread context, then keeps that thread alive via an event loop so the
// child stays accounted under the worker tid while the test probes for it.
// QProcess is created/destroyed in the same thread to respect its affinity.
class ClaudeLauncherThread : public QThread {
public:
    QString program;
    std::atomic<pid_t> child{0};

protected:
    void run() override {
        QProcess proc;
        proc.setProgram(program);
        proc.setArguments({QStringLiteral("30")});
        proc.start();
        if (proc.waitForStarted(3000))
            child.store(static_cast<pid_t>(proc.processId()));
        exec();  // keep this tid alive until quit() so the child stays ours
        proc.kill();
        proc.waitForFinished(3000);
    }
};

int inv8FindClaudeChildFromWorkerThread() {
    // ANTS-1867: the kernel `children` file is per-TID. A claude child
    // forked by a NON-leader thread (exactly what Qt's QProcess launcher
    // does on CI's Qt build) is absent from /proc/<pid>/task/<pid>/children.
    // findClaudeChildPid must union across every task/<tid>/children, else
    // it reports "no claude" while one is running — INV-7 passed on dev
    // machines (main-thread fork) yet the same spawn was invisible on CI.
    const QString sleepBin = QStandardPaths::findExecutable("sleep");
    if (sleepBin.isEmpty()) {
        std::fprintf(stderr, "[inv8] no 'sleep' on PATH — skipping\n");
        return 0;
    }
    QTemporaryDir tmp;
    if (!tmp.isValid()) return 1;
    const QString fakeClaude = tmp.path() + "/claude";
    if (!QFile::link(sleepBin, fakeClaude)) {
        std::fprintf(stderr, "[inv8] could not symlink %s -> %s\n",
                     qUtf8Printable(fakeClaude), qUtf8Printable(sleepBin));
        return 1;
    }

    ClaudeLauncherThread launcher;
    launcher.program = fakeClaude;
    launcher.start();
    for (int i = 0; i < 300 && launcher.child.load() == 0; ++i)
        QThread::msleep(10);
    const pid_t child = launcher.child.load();

    // Wait out the mid-execve window so /proc/<child>/cmdline is populated
    // before we probe — see waitForCmdlineReady().
    if (child > 0) waitForCmdlineReady(child);

    pid_t found = -1;
    pid_t foundFastOnly = -1;
    if (child > 0) {
        found = ClaudeIntegration::findClaudeChildPid(::getpid());
        // ANTS-5089 — the forking thread is alive, so the per-thread union
        // finds the child without the orphan scan.
        foundFastOnly = ClaudeIntegration::findClaudeChildPid(
            ::getpid(), /*scanOrphans=*/false);
    }

    launcher.quit();
    launcher.wait(5000);

    const bool ok = (child > 0 && found == child && foundFastOnly == child);
    if (!ok) {
        std::fprintf(stderr,
                     "[inv8 findclaudechildpid-worker-thread-fork] child=%d found=%d  FAIL\n",
                     static_cast<int>(child), static_cast<int>(found));
    }
    return ok ? 0 : 1;
}

int inv9FindClaudeChildAfterForkingThreadExits() {
    // ANTS-1867: a child whose forking thread has exited. Whether the kernel
    // then lists it under a live thread's `children` file is the kernel's
    // choice (Linux 7.3 does, so the union finds it); either way it must be
    // found. So the /proc ppid scan behind the union is proven apart, through
    // a map only the scan reads: a childless process as the shell, and a map
    // naming the claude child as its own.
    const QString sleepBin = QStandardPaths::findExecutable("sleep");
    if (sleepBin.isEmpty()) {
        std::fprintf(stderr, "[inv9] no 'sleep' on PATH — skipping\n");
        return 0;
    }
    QTemporaryDir tmp;
    if (!tmp.isValid()) return 1;
    const QString fakeClaude = tmp.path() + "/claude";
    if (!QFile::link(sleepBin, fakeClaude)) {
        std::fprintf(stderr, "[inv9] could not symlink %s -> %s\n",
                     qUtf8Printable(fakeClaude), qUtf8Printable(sleepBin));
        return 1;
    }

    // Precompute argv byte buffers BEFORE fork — only async-signal-safe
    // calls (execl/_exit) run in the child between fork and exec.
    const QByteArray prog = fakeClaude.toLocal8Bit();
    const QByteArray arg = QByteArrayLiteral("30");
    std::atomic<pid_t> child{0};

    QThread *forker = QThread::create([&]() {
        const pid_t pid = ::fork();
        if (pid == 0) {
            ::execl(prog.constData(), prog.constData(), arg.constData(),
                    static_cast<char *>(nullptr));
            ::_exit(127);
        }
        child.store(pid);  // parent (this thread) records, then returns
    });
    forker->start();
    for (int i = 0; i < 300 && child.load() == 0; ++i) QThread::msleep(10);
    forker->wait(5000);   // thread fully exits → its task/<tid> disappears
    delete forker;
    QThread::msleep(50);  // let the kernel retire the dead tid

    const pid_t c = child.load();
    pid_t found = -1, scanned = -1, unscanned = -1;
    bool mapped = false;
    QProcess bare;
    bare.start(sleepBin, {QStringLiteral("30")});
    if (c > 0 && bare.waitForStarted(3000)) {
        waitForCmdlineReady(c);
        found = ClaudeIntegration::findClaudeChildPid(::getpid());
        mapped = ClaudeIntegration::procChildren().value(::getpid()).contains(c);
        const pid_t shell = static_cast<pid_t>(bare.processId());
        std::optional<ClaudeIntegration::ProcChildren> map =
            ClaudeIntegration::ProcChildren{{shell, {c}}};
        scanned = ClaudeIntegration::findClaudeChildPid(shell, true, &map);
        unscanned = ClaudeIntegration::findClaudeChildPid(shell, false, &map);
    }
    bare.kill();
    bare.waitForFinished(3000);

    if (c > 0) {  // reap the orphaned child
        ::kill(c, SIGKILL);
        int status = 0;
        ::waitpid(c, &status, 0);
    }

    const bool ok = (c > 0 && found == c && mapped && scanned == c && unscanned == 0);
    if (!ok) {
        std::fprintf(stderr,
                     "[inv9 findclaudechildpid-orphaned-after-thread-exit] "
                     "child=%d found=%d mapped=%d scanned=%d unscanned=%d  FAIL\n",
                     static_cast<int>(c), static_cast<int>(found), mapped,
                     static_cast<int>(scanned), static_cast<int>(unscanned));
    }
    return ok ? 0 : 1;
}

// ANTS-1885: a sidechain end_turn must not flip the main session to Idle
// while the outer Task tool_use is still in flight.
int inv10SidechainEndTurnDoesNotIdle() {
    QTemporaryDir tmp;
    if (!tmp.isValid()) return 1;

    // Transcript shape:
    //   1. user message
    //   2. assistant: Task tool_use   → main session = ToolUse
    //   3. assistant: end_turn        → sidechain sub-agent completing
    //                                   (isSidechain:true, must be ignored)
    // Without the fix, event 3 is read as the main session's last event → Idle.
    // With the fix, event 3 is skipped; event 2 wins → ToolUse.
    const QString path = tmp.path() + "/sidechain.jsonl";
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly)) return 1;
    f.write(R"({"type":"user","message":{"content":"run a task"}})" "\n");
    f.write(R"({"type":"assistant","message":{"stop_reason":"tool_use",)"
            R"("content":[{"type":"tool_use","name":"Task","input":{}}]}})" "\n");
    // Sidechain sub-agent completes with end_turn — must not poison main state
    f.write(R"({"type":"assistant","isSidechain":true,"message":{"stop_reason":"end_turn",)"
            R"("content":[{"type":"text","text":"done"}]}}})" "\n");
    f.close();

    ClaudeIntegration ci;
    ci.parseTranscriptForState(path);
    QCoreApplication::processEvents();

    const ClaudeState state = ci.currentState();
    const bool ok = (state == ClaudeState::ToolUse);
    if (!ok) {
        std::fprintf(stderr,
                     "[inv10 sidechain-end_turn-does-not-idle] state=%d (want %d=ToolUse)  FAIL\n",
                     static_cast<int>(state),
                     static_cast<int>(ClaudeState::ToolUse));
    }
    return ok ? 0 : 1;
}

// ANTS-5089: a record longer than the old 64 KiB readLine cap is read whole.
// The cap used to hand the rest of the record back as further lines, each of
// which failed to parse, so the record was dropped.
int inv11LongRecordsAreReadWhole() {
    QTemporaryDir tmp;
    if (!tmp.isValid()) return 1;
    bool ok = true;

    const QString longText(200 * 1024, QLatin1Char('a'));
    const QString transcript = tmp.path() + "/long.jsonl";
    {
        QFile f(transcript);
        if (!f.open(QIODevice::WriteOnly)) return 1;
        f.write(R"({"type":"user","message":{"content":"first"}})" "\n");
        f.write(QByteArray(R"({"type":"assistant","message":{"content":[{"type":"text","text":")")
                + longText.toUtf8() + QByteArray(R"("}]}})") + "\n");
        f.write(R"({"type":"user","message":{"content":"last"}})" "\n");
    }
    ClaudeIntegration ci;
    const int entries = ci.loadTranscript(transcript).size();
    if (entries != 3) ok = false;
    if (!(entries == 3)) {
        std::fprintf(stderr, "[inv11 long-record loadTranscript] entries=%d (want 3)  FAIL\n",
                     entries);
    }

    const QString summaryPath = tmp.path() + "/summary.jsonl";
    {
        QFile f(summaryPath);
        if (!f.open(QIODevice::WriteOnly)) return 1;
        f.write(QByteArray(R"({"type":"user","message":{"content":"hello )")
                + QByteArray(100 * 1024, 'x') + QByteArray(R"("}})") + "\n");
    }
    const QString summary = ci.sessionSummary(summaryPath);
    const bool summaryOk = summary.startsWith(QStringLiteral("hello"));
    if (!summaryOk) ok = false;
    if (!summaryOk) {
        std::fprintf(stderr, "[inv11 long-record sessionSummary] summary starts \"hello\": FAIL\n");
    }
    return ok ? 0 : 1;
}

constexpr qint64 kNoByteCap = std::numeric_limits<qint64>::max();

// ANTS-5089: the transcript dialog's tail loader parses only the last
// maxEntries records and still reports how many there are in total.
int inv13TailLoaderReturnsLastEntriesAndTotal() {
    QTemporaryDir tmp;
    if (!tmp.isValid()) return 1;
    const QString path = tmp.path() + "/ten.jsonl";
    {
        QFile f(path);
        if (!f.open(QIODevice::WriteOnly)) return 1;
        for (int i = 1; i <= 10; ++i)
            f.write(QByteArray(R"({"type":"user","n":)") + QByteArray::number(i) + "}\n");
    }
    ClaudeIntegration ci;
    int total = -1;
    const QJsonArray tail = ci.loadTranscriptTail(path, 4, kNoByteCap, &total);
    const bool capped = tail.size() == 4 && total == 10 &&
        tail.first().toObject().value("n").toInt() == 7 &&
        tail.last().toObject().value("n").toInt() == 10;
    int totalAll = -1;
    const QJsonArray all = ci.loadTranscriptTail(path, 50, kNoByteCap, &totalAll);
    const bool uncapped = all.size() == 10 && totalAll == 10;
    if (!(capped && uncapped)) {
        std::fprintf(stderr,
                     "[inv13 transcript-tail-loader] capped size=%d total=%d, "
                     "uncapped size=%d total=%d  FAIL\n",
                     static_cast<int>(tail.size()), total,
                     static_cast<int>(all.size()), totalAll);
    }
    return (capped && uncapped) ? 0 : 1;
}

// ANTS-5092: the tail loader also keeps no more than maxBytes of records,
// dropping the oldest, and always keeps the newest record.
int inv15TailLoaderHonoursByteCap() {
    QTemporaryDir tmp;
    if (!tmp.isValid()) return 1;
    const QString path = tmp.path() + "/ten.jsonl";
    QByteArray rec;
    {
        QFile f(path);
        if (!f.open(QIODevice::WriteOnly)) return 1;
        for (int i = 1; i <= 9; ++i) {
            // Same width for every record: n is a single digit.
            rec = QByteArray(R"({"type":"user","n":)") + QByteArray::number(i) + "}\n";
            f.write(rec);
        }
    }
    ClaudeIntegration ci;
    int total = -1;
    // Room for three records and a half: the three newest fit.
    const qint64 budget = rec.size() * 3 + rec.size() / 2;
    const QJsonArray tail = ci.loadTranscriptTail(path, 50, budget, &total);
    const bool capped = tail.size() == 3 && total == 9 &&
        tail.first().toObject().value("n").toInt() == 7 &&
        tail.last().toObject().value("n").toInt() == 9;
    int totalTiny = -1;
    const QJsonArray tiny = ci.loadTranscriptTail(path, 50, 1, &totalTiny);
    const bool newestKept = tiny.size() == 1 && totalTiny == 9 &&
        tiny.first().toObject().value("n").toInt() == 9;
    if (!(capped && newestKept)) {
        std::fprintf(stderr,
                     "[inv15 transcript-tail-byte-cap] capped size=%d total=%d, "
                     "tiny size=%d  FAIL\n",
                     static_cast<int>(tail.size()), total,
                     static_cast<int>(tiny.size()));
    }
    return (capped && newestKept) ? 0 : 1;
}

// ANTS-5089: a final record larger than the old 4 MiB tail window is still
// found. The window grows back to the record's start, up to the 16 MiB
// record cap, so the status does not freeze on a giant tool_use.
int inv14TailFindsRecordLargerThanOldWindow() {
    QTemporaryDir tmp;
    if (!tmp.isValid()) return 1;
    const QString path = tmp.path() + "/giant.jsonl";
    {
        QFile f(path);
        if (!f.open(QIODevice::WriteOnly)) return 1;
        f.write(R"({"type":"user","message":{"content":"go"}})" "\n");
        f.write(R"({"type":"assistant","message":{"stop_reason":"tool_use",)"
                R"("content":[{"type":"tool_use","name":"Write","input":{"c":")");
        f.write(QByteArray(5 * 1024 * 1024, 'x'));
        f.write(R"("}}]}})" "\n");
    }
    const ClaudeTranscriptSnapshot snap =
        ClaudeIntegration::parseTranscriptTail(path, false);
    const bool ok = snap.stateDetermined &&
                    snap.state == ClaudeState::ToolUse &&
                    snap.tool == QLatin1String("Write");
    if (!ok) {
        std::fprintf(stderr,
                     "[inv14 tail-finds-5MiB-record] determined=%d state=%d tool=%s  FAIL\n",
                     snap.stateDetermined ? 1 : 0, static_cast<int>(snap.state),
                     qPrintable(snap.tool));
    }
    return ok ? 0 : 1;
}

// ANTS-5779: bookkeeping records the parser does not know, written after the
// turn's real event, must not hide it. Here a pending AskUserQuestion is
// followed by the records Claude Code wrote in a live session (2026-10-19),
// one of them larger than the first 32 KiB window.
int inv16StateSurvivesUnknownTrailingRecords() {
    QTemporaryDir tmp;
    if (!tmp.isValid()) return 1;
    const QString path = tmp.path() + "/pending-question.jsonl";
    {
        QFile f(path);
        if (!f.open(QIODevice::WriteOnly)) return 1;
        f.write(R"({"type":"user","message":{"content":"go"}})" "\n");
        f.write(R"({"type":"assistant","message":{"stop_reason":"tool_use",)"
                R"("content":[{"type":"tool_use","name":"AskUserQuestion","input":{}}]}})" "\n");
        f.write(R"({"type":"api-request-blob","blob":")");
        f.write(QByteArray(100 * 1024, 'x'));
        f.write(R"("})" "\n");
        f.write(R"({"type":"last-prompt","lastPrompt":"go"})" "\n");
        f.write(R"({"type":"ai-title","title":"t"})" "\n");
        f.write(R"({"type":"mode","mode":"default"})" "\n");
        f.write(R"({"type":"atis-latch"})" "\n");
    }
    const ClaudeTranscriptSnapshot snap =
        ClaudeIntegration::parseTranscriptTail(path, false);
    const bool ok = snap.stateDetermined &&
                    snap.state == ClaudeState::ToolUse &&
                    snap.tool == QLatin1String("AskUserQuestion");
    if (!ok) {
        std::fprintf(stderr,
                     "[inv16 state-survives-unknown-trailers] determined=%d state=%d tool=%s  FAIL\n",
                     snap.stateDetermined ? 1 : 0, static_cast<int>(snap.state),
                     qPrintable(snap.tool));
    }
    return ok ? 0 : 1;
}

// ANTS-6323: an automatic compact of an idle session writes these records, as
// Claude Code wrote them on 2026-10-30, and no reply follows until the user
// types. They must not read as a new turn; what preceded them decides.
int inv18CompactDoesNotDecideState() {
    QTemporaryDir tmp;
    if (!tmp.isValid()) return 1;
    const QByteArray compacted =
        R"({"type":"system","subtype":"compact_boundary","compactMetadata":{"trigger":"auto"}})" "\n"
        R"({"type":"user","isCompactSummary":true,"message":{"role":"user","content":)"
        R"("This session is being continued from a previous conversation."}})" "\n"
        R"({"type":"attachment","attachment":{"type":"deferred_tools_record"}})" "\n"
        R"({"type":"attachment","attachment":{"type":"skill_listing"}})" "\n";
    const QByteArray bulkyAttachment =
        R"({"type":"attachment","attachment":{"type":"nested_memory","text":")"
        + QByteArray(100 * 1024, 'x') + R"("}})" "\n";
    const QByteArray endTurn =
        R"({"type":"assistant","message":{"stop_reason":"end_turn",)"
        R"("content":[{"type":"text","text":"done"}]}})" "\n";
    const QByteArray toolUse =
        R"({"type":"assistant","message":{"stop_reason":"tool_use",)"
        R"("content":[{"type":"tool_use","name":"Bash","input":{}}]}})" "\n";
    const QByteArray prompt = R"({"type":"user","message":{"content":"go on"}})" "\n";
    const auto parse = [&tmp](const char *name, const QByteArray &records) {
        const QString path = tmp.path() + "/" + name + ".jsonl";
        QFile f(path);
        if (!f.open(QIODevice::WriteOnly)) return ClaudeTranscriptSnapshot{};
        f.write(R"({"type":"user","message":{"content":"go"}})" "\n");
        f.write(records);
        f.close();
        return ClaudeIntegration::parseTranscriptTail(path, false);
    };
    const ClaudeTranscriptSnapshot idle = parse("idle", endTurn + compacted);
    const ClaudeTranscriptSnapshot bulky = parse("bulky", endTurn + compacted + bulkyAttachment);
    const ClaudeTranscriptSnapshot busy = parse("busy", toolUse + compacted);
    const ClaudeTranscriptSnapshot next =
        parse("next", endTurn + compacted + prompt + bulkyAttachment);
    const bool ok = idle.stateDetermined && idle.state == ClaudeState::Idle
                    && bulky.stateDetermined && bulky.state == ClaudeState::Idle
                    && busy.stateDetermined && busy.state == ClaudeState::ToolUse
                    && next.stateDetermined && next.state == ClaudeState::Thinking;
    if (!ok) {
        std::fprintf(stderr,
                     "[inv18 compact-does-not-decide-state] idle=%d bulky=%d busy=%d next=%d  FAIL\n",
                     static_cast<int>(idle.state), static_cast<int>(bulky.state),
                     static_cast<int>(busy.state), static_cast<int>(next.state));
    }
    return ok ? 0 : 1;
}

// ANTS-6306: a local command (/mcp) starts no turn, so its three records —
// as Claude Code wrote them in a live session (2026-10-29) — must not read
// as a new prompt. A skill's /command does start a turn and still must.
int inv17LocalCommandDoesNotDecideState() {
    QTemporaryDir tmp;
    if (!tmp.isValid()) return 1;
    const auto parse = [&tmp](const char *name, const QByteArray &last,
                              const QByteArray &trailer) {
        const QString path = tmp.path() + "/" + name + ".jsonl";
        QFile f(path);
        if (!f.open(QIODevice::WriteOnly)) return ClaudeTranscriptSnapshot{};
        f.write(R"({"type":"user","promptId":"p1","message":{"content":"go"}})" "\n");
        f.write(last + "\n");
        f.write(trailer);
        f.close();
        return ClaudeIntegration::parseTranscriptTail(path, false);
    };
    const QByteArray localCommand =
        R"({"type":"user","promptId":"p2","isMeta":true,"message":{"content":)"
        R"("<local-command-caveat>Caveat: run directly.</local-command-caveat>"}})" "\n"
        R"({"type":"user","promptId":"p2","message":{"content":)"
        R"("<command-name>/mcp</command-name>\n<command-message>mcp</command-message>"}})" "\n"
        R"({"type":"user","promptId":"p2","message":{"content":)"
        R"("<local-command-stdout>Reconnected to ants.</local-command-stdout>"}})" "\n"
        R"({"type":"system","subtype":"away_summary"})" "\n";
    const QByteArray endTurn =
        R"({"type":"assistant","message":{"stop_reason":"end_turn",)"
        R"("content":[{"type":"text","text":"done"}]}})";
    const QByteArray toolUse =
        R"({"type":"assistant","message":{"stop_reason":"tool_use",)"
        R"("content":[{"type":"tool_use","name":"Bash","input":{}}]}})";

    const ClaudeTranscriptSnapshot idle = parse("idle", endTurn, localCommand);
    const ClaudeTranscriptSnapshot busy = parse("busy", toolUse, localCommand);
    const ClaudeTranscriptSnapshot skill = parse("skill", endTurn,
        R"({"type":"user","promptId":"p3","message":{"content":)"
        R"("<command-name>/go</command-name>\n<command-message>go</command-message>"}})" "\n");

    // The same three records with the command's output on stderr.
    QByteArray errCommand = localCommand;
    errCommand.replace("local-command-stdout", "local-command-stderr");
    const ClaudeTranscriptSnapshot idleErr = parse("idle-err", endTurn, errCommand);

    // ANTS-6917: the shape Claude Code v2.1.332 writes (2026-11-25). No
    // promptId; the output is a `system` record of subtype `local_command`
    // whose parentUuid is the command record.
    const QByteArray systemOutputCommand =
        R"({"type":"user","isMeta":true,"uuid":"c1","message":{"content":)"
        R"("<local-command-caveat>Caveat: run directly.</local-command-caveat>"}})" "\n"
        R"({"type":"user","uuid":"c2","parentUuid":"c1","message":{"content":)"
        R"("<command-name>/clear</command-name>\n<command-message>clear</command-message>"}})" "\n"
        R"({"type":"system","subtype":"local_command","uuid":"c3","parentUuid":"c2",)"
        R"("content":"<local-command-stdout></local-command-stdout>"})" "\n";
    const ClaudeTranscriptSnapshot idle2 = parse("idle2", endTurn, systemOutputCommand);
    const ClaudeTranscriptSnapshot busy2 = parse("busy2", toolUse, systemOutputCommand);
    // A /clear opens a new transcript that holds only these records: Claude
    // Code is at its prompt.
    ClaudeTranscriptSnapshot cleared;
    {
        const QString path = tmp.path() + "/cleared.jsonl";
        QFile f(path);
        if (f.open(QIODevice::WriteOnly)) {
            f.write(systemOutputCommand);
            f.close();
            cleared = ClaudeIntegration::parseTranscriptTail(path, false);
        }
    }

    const bool ok = idleErr.stateDetermined && idleErr.state == ClaudeState::Idle &&
                    idle.stateDetermined && idle.state == ClaudeState::Idle &&
                    busy.stateDetermined && busy.state == ClaudeState::ToolUse &&
                    skill.stateDetermined && skill.state == ClaudeState::Thinking &&
                    idle2.stateDetermined && idle2.state == ClaudeState::Idle &&
                    busy2.stateDetermined && busy2.state == ClaudeState::ToolUse &&
                    cleared.stateDetermined && cleared.state == ClaudeState::Idle;
    if (!ok) {
        std::fprintf(stderr,
                     "[inv17 local-command-does-not-decide-state] idle=%d (want %d) "
                     "busy=%d (want %d) skill=%d (want %d) idle2=%d busy2=%d "
                     "cleared=%d determined=%d (want %d, %d, %d, 1)  FAIL\n",
                     static_cast<int>(idle.state), static_cast<int>(ClaudeState::Idle),
                     static_cast<int>(busy.state), static_cast<int>(ClaudeState::ToolUse),
                     static_cast<int>(skill.state), static_cast<int>(ClaudeState::Thinking),
                     static_cast<int>(idle2.state), static_cast<int>(busy2.state),
                     static_cast<int>(cleared.state), cleared.stateDetermined ? 1 : 0,
                     static_cast<int>(ClaudeState::Idle), static_cast<int>(ClaudeState::ToolUse),
                     static_cast<int>(ClaudeState::Idle));
    }
    return ok ? 0 : 1;
}

// ANTS-6368: a record over the 16 MiB cap is skipped as one unit, and the
// records on either side of it, a last one with no newline included, are read.
int inv19OverCapRecordIsSkippedWhole() {
    QTemporaryDir tmp;
    if (!tmp.isValid()) return 1;
    const QString path = tmp.path() + "/overcap.jsonl";
    {
        QFile f(path);
        if (!f.open(QIODevice::WriteOnly)) return 1;
        f.write(R"({"type":"user","n":1})" "\n");
        f.write(QByteArray(R"({"type":"user","big":")")
                + QByteArray(17LL * 1024 * 1024, 'x') + QByteArray(R"("})") + "\n");
        f.write(R"({"type":"user","n":2})" "\n");
        f.write(R"({"type":"user","n":3})");
    }
    ClaudeIntegration ci;
    const QJsonArray all = ci.loadTranscript(path);
    int total = -1;
    const QJsonArray tail = ci.loadTranscriptTail(path, 50, kNoByteCap, &total);
    const bool ok = all.size() == 3 && all.at(2).toObject().value("n").toInt() == 3 &&
                    tail.size() == 3 && total == 3;
    if (!ok) {
        std::fprintf(stderr,
                     "[inv19 over-cap-record-skipped-whole] loadTranscript=%d tail=%d "
                     "total=%d (want 3, 3, 3)  FAIL\n",
                     static_cast<int>(all.size()), static_cast<int>(tail.size()), total);
    }
    return ok ? 0 : 1;
}

}  // namespace

TEST(ClaudeTranscriptRobustness, Main) {
    int failures = 0;
    failures += inv1TailGrowsPastLargeEvent();
    failures += inv2TailGrowthBounded();
    failures += inv3LeafHyphenPreserved();
    failures += inv4IntermediateHyphenPreserved();
    failures += inv5MissingPathFallsBackToSeparator();
    failures += inv6LegacyCaseStillWorks();
    failures += inv7FindClaudeChildPidDetectsChild();
    failures += inv8FindClaudeChildFromWorkerThread();
    failures += inv9FindClaudeChildAfterForkingThreadExits();
    failures += inv10SidechainEndTurnDoesNotIdle();
    failures += inv11LongRecordsAreReadWhole();
    failures += inv13TailLoaderReturnsLastEntriesAndTotal();
    failures += inv14TailFindsRecordLargerThanOldWindow();
    failures += inv15TailLoaderHonoursByteCap();
    failures += inv16StateSurvivesUnknownTrailingRecords();
    failures += inv17LocalCommandDoesNotDecideState();
    failures += inv18CompactDoesNotDecideState();
    failures += inv19OverCapRecordIsSkippedWhole();
    if (failures) FAIL();
}

// INV-23 (ANTS-4457) — every character Claude Code folds to a hyphen is found
// again on disk, and so is a name with more than one of them.
TEST(ClaudeTranscriptRobustness, Inv23FoldedNamesDecodeToTheDirectoryOnDisk) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    for (const char *relative : {"my_project", "site.example.com/src", "PC Games/one two three",
                                 ".hidden/work", "my-very-long-name"}) {
        const QString real = tmp.path() + '/' + QLatin1String(relative);
        ASSERT_TRUE(QDir().mkpath(real));
        EXPECT_EQ(ClaudeIntegration::decodeProjectPath(
                      ClaudeIntegration::encodeProjectPath(real)).toStdString(),
                  real.toStdString());
    }
    // Both `a/b` and `a-b` exist: the separator still wins.
    ASSERT_TRUE(QDir().mkpath(tmp.path() + "/a/b"));
    ASSERT_TRUE(QDir().mkpath(tmp.path() + "/a-b"));
    EXPECT_EQ(ClaudeIntegration::decodeProjectPath(
                  ClaudeIntegration::encodeProjectPath(tmp.path() + "/a-b")).toStdString(),
              (tmp.path() + "/a/b").toStdString());
}

// INV-20 (ANTS-6626) — when the state search widens past the first window,
// the /compact and plan-mode walks read the wider window too.
TEST(ClaudeTranscriptRobustness, Inv20WidenedWindowFeedsCompactAndPlanMode) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString path = tmp.path() + "/compact-under-bookkeeping.jsonl";
    QFile f(path);
    ASSERT_TRUE(f.open(QIODevice::WriteOnly));
    f.write(R"({"type":"user","message":{"content":"go"}})" "\n");
    f.write(R"({"type":"permission-mode","permissionMode":"plan"})" "\n");
    f.write(R"({"type":"user","message":{"content":"<command-name>/compact</command-name>"}})" "\n");
    // About 300 KB of records that decide no state, each small enough that
    // the first 32 KiB window holds several: the state search widens, the
    // first window does not grow.
    const QByteArray pad(1500, 'p');
    for (int i = 0; i < 200; ++i)
        f.write(R"({"type":"attachment","attachment":{"type":"note","text":")" + pad +
                R"("}})" "\n");
    f.close();

    const ClaudeTranscriptSnapshot snap = ClaudeIntegration::parseTranscriptTail(path, false);
    ASSERT_TRUE(snap.stateDetermined) << "precondition: the widened search finds the /compact";
    EXPECT_EQ(snap.state, ClaudeState::Compacting)
        << "the /compact walk read only the first window";
    EXPECT_TRUE(snap.planMode) << "the plan-mode walk read only the first window";

    // The /audit walk reads the same widened window.
    QFile a(tmp.path() + "/audit-under-bookkeeping.jsonl");
    ASSERT_TRUE(a.open(QIODevice::WriteOnly));
    a.write(R"({"type":"user","message":{"content":"<command-name>/audit</command-name>"}})" "\n");
    for (int i = 0; i < 200; ++i)
        a.write(R"({"type":"attachment","attachment":{"type":"note","text":")" + pad +
                R"("}})" "\n");
    a.close();
    EXPECT_TRUE(ClaudeIntegration::parseTranscriptTail(a.fileName(), false).auditing)
        << "the /audit walk read only the first window";
}

// INV-21 (ANTS-5648) — a turn running a long foreground Bash call reads busy
// throughout. Claude Code writes bookkeeping records after the prompt and
// again while the command runs; these are the types seen between a Bash
// tool_use and its result in live transcripts on 2026-12-04.
TEST(ClaudeTranscriptRobustness, Inv21LongBashCallStaysBusyPastBookkeeping) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString path = tmp.path() + "/long-bash.jsonl";
    const auto append = [&path](const QByteArray &records) {
        QFile f(path);
        if (f.open(QIODevice::Append)) f.write(records);
    };
    append(R"({"type":"user","message":{"content":"build it"}})" "\n"
           R"({"type":"assistant","message":{"stop_reason":"end_turn",)"
           R"("content":[{"type":"text","text":"done"}]}})" "\n");
    ASSERT_EQ(ClaudeIntegration::parseTranscriptTail(path, false).state,
              ClaudeState::Idle);

    append(R"({"type":"user","message":{"content":"now run the tests"}})" "\n"
           R"({"type":"last-prompt","lastPrompt":"now run the tests"})" "\n"
           R"({"type":"ai-title","title":"t"})" "\n"
           R"({"type":"mode","mode":"default"})" "\n"
           R"({"type":"session-owner"})" "\n"
           R"({"type":"atis-latch"})" "\n");
    const ClaudeTranscriptSnapshot prompted =
        ClaudeIntegration::parseTranscriptTail(path, false);
    EXPECT_TRUE(prompted.stateDetermined);
    EXPECT_EQ(prompted.state, ClaudeState::Thinking);

    append(R"({"type":"assistant","message":{"stop_reason":"tool_use",)"
           R"("content":[{"type":"tool_use","name":"Bash","input":{"command":"cc-job wait t"}}]}})" "\n"
           R"({"type":"data-flow-records","records":[]})" "\n"
           R"({"type":"tools-used"})" "\n"
           R"({"type":"queue-operation","operation":"enqueue"})" "\n"
           R"({"type":"file-history-snapshot"})" "\n"
           R"({"type":"permission-mode","permissionMode":"default"})" "\n"
           R"({"type":"attachment","attachment":{"type":"queued_command"}})" "\n"
           R"({"type":"last-prompt","lastPrompt":"now run the tests"})" "\n"
           R"({"type":"ai-title","title":"t"})" "\n"
           R"({"type":"mode","mode":"default"})" "\n"
           R"({"type":"session-owner"})" "\n"
           R"({"type":"atis-latch"})" "\n");
    const ClaudeTranscriptSnapshot running =
        ClaudeIntegration::parseTranscriptTail(path, false);
    EXPECT_TRUE(running.stateDetermined);
    EXPECT_EQ(running.state, ClaudeState::ToolUse);
    EXPECT_EQ(running.tool, QStringLiteral("Bash"));
}

// INV-22 (ANTS-7842) — a data-flow-records record names a call only once it has
// ended, so one naming a question is not a question on screen.
TEST(ClaudeTranscriptRobustness, Inv22DataFlowRecordIsNotAnOpenQuestion) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString path = tmp.path() + "/data-flow-question.jsonl";
    QFile f(path);
    ASSERT_TRUE(f.open(QIODevice::WriteOnly));
    f.write(R"({"type":"user","message":{"content":[{"type":"tool_result",)"
            R"j("tool_use_id":"toolu_r","content":"(dispatched #1)"}]}})j" "\n"
            R"({"type":"data-flow-records","records":[{"tool_name":"AskUserQuestion",)"
            R"("tool_use_id":"toolu_r","inner_call_index":0}]})" "\n");
    f.close();
    EXPECT_EQ(ClaudeIntegration::parseTranscriptTail(path, false).state,
              ClaudeState::Thinking)
        << "INV-22: an answered question read as an open one";
}
