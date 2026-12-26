// A screen clear clears the selection however the bytes arrive — see
// spec.md. ANTS-5075. Behavioural: starts a VtStream on a script shell.

#include "vtstream.h"

#include "../../_support/expect.h"

#include <gtest/gtest.h>

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QTemporaryDir>
#include <QScopeGuard>

#include <fcntl.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

ANTS_TEST_SCOPE();

namespace {

struct ScriptRun {
    bool started = false;
    bool finished = false;
    int batches = 0;
    bool hint = false;
};

// Only a child that never exits meets this; a normal run ends on `finished`.
constexpr qint64 kHangGuardMs = 30000;

// The script runs in its own directory, beside a fifo named `gate`. A line is
// written there once a batch has delivered `ESC [ 2`, so a script that reads the
// gate goes on only after its first half was read.
ScriptRun runScript(const QByteArray &body) {
    ScriptRun r;
    QTemporaryDir dir;
    if (!dir.isValid()) return r;
    const QByteArray gate = QFile::encodeName(dir.path() + "/gate");
    if (::mkfifo(gate.constData(), 0600) != 0) return r;
    // Read-write, so neither this open nor the script's waits for the other end.
    const int gateFd = ::open(gate.constData(), O_RDWR | O_CLOEXEC);
    if (gateFd < 0) return r;
    auto closeGate = qScopeGuard([&]() { ::close(gateFd); });
    const QString script = dir.path() + "/child.sh";
    {
        QFile f(script);
        if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return r;
        f.write(body);
    }
    ::chmod(script.toLocal8Bit().constData(), 0755);

    VtStream stream;
    QObject::connect(&stream, &VtStream::batchReady,
                     [&](const VtBatchPtr &batch) {
                         ++r.batches;
                         if (batch->clearSelectionHint) r.hint = true;
                         if (batch->rawBytes.contains("\033[2"))
                             [[maybe_unused]] const ssize_t n = ::write(gateFd, "\n", 1);
                         stream.drainAck();
                     });
    QObject::connect(&stream, &VtStream::finished,
                     [&](int) { r.finished = true; });
    r.started = stream.start(script, dir.path(), 24, 80);
    if (!r.started) return r;

    QElapsedTimer clock;
    clock.start();
    while (!r.finished && clock.elapsed() < kHangGuardMs)
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    return r;
}

}  // namespace

TEST(VtstreamClearHint, Inv1GateMakesTwoHalvesArriveSeparate) {
    expect_reset();
    // INV-1 — the gate makes the two halves arrive as separate reads.
    const ScriptRun split = runScript("#!/bin/sh\n"
                                "printf '\\033[2'\n"
                                "read -r _ < gate\n"
                                "printf 'J'\n"
                                "sleep 0.05\n"
                                "exit 0\n");
    expect(split.started && split.finished, "ANTS-5075-clear-setup",
           "the split-clear child did not start and finish");
    expect(split.batches >= 2, "ANTS-5075-clear-setup",
           "expected the two halves in separate batches; got " +
               std::to_string(split.batches));
    expect(split.hint, "ANTS-5075-clear-INV-1",
           "ESC[2 then J in a later read set no clearSelectionHint");
    EXPECT_EQ(0, expect_finish());
}

TEST(VtstreamClearHint, Inv2PlainOutputSetsNoHint) {
    expect_reset();
    // INV-2
    const ScriptRun plain = runScript("#!/bin/sh\nprintf 'hello\\n'\nexit 0\n");
    expect(plain.started && plain.finished, "ANTS-5075-clear-setup",
           "the plain-output child did not start and finish");
    // Without a batch, "no hint" would pass having looked at nothing.
    expect(plain.batches >= 1, "ANTS-5075-clear-setup",
           "the plain-output child delivered no batch");
    expect(!plain.hint, "ANTS-5075-clear-INV-2",
           "plain output set clearSelectionHint");
    EXPECT_EQ(0, expect_finish());
}

TEST(VtstreamClearHint, Inv3GridErasesCSI2JDoes) {
    expect_reset();
    // INV-3 (ANTS-5784) — the grid erases on CSI ? 2 J as it does on ED 2, so
    // the selection goes with it.
    const ScriptRun decsed = runScript("#!/bin/sh\nprintf '\\033[?2J'\nsleep 0.05\nexit 0\n");
    expect(decsed.started && decsed.finished, "ANTS-5075-clear-setup",
           "the DECSED child did not start and finish");
    expect(decsed.hint, "ANTS-5075-clear-INV-3",
           "CSI ? 2 J set no clearSelectionHint");
    EXPECT_EQ(0, expect_finish());
}
