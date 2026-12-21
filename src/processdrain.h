#pragma once

// ProcessDrain — read a running QProcess as it writes, so QProcess never holds
// more than one read, and keep a bounded slice of it (ANTS-6497). The one
// read-cap-kill loop: GitWrap, rg and the other child runners call it.
// Stdout is always drained; stderr only when the caller gives it a cap.

#include <QByteArray>

#include <functional>

class QProcess;

namespace ProcessDrain {

// Which bytes survive once the output passes the cap.
enum class Keep { Head, Tail };

struct Result {
    QByteArray bytes;        // at most `cap` bytes (all of it when cap < 0)
    bool truncated = false;  // the output was longer than `cap`
    bool timedOut = false;   // the process was killed at the deadline
    QByteArray stderrBytes;  // first `stderrCap` bytes of stderr; empty when not drained
};

// The wait for the process to be reaped after SIGKILL.
inline constexpr int kPostKillWaitMs = 2000;
// The longest wait for output before the deadline is checked again.
inline constexpr int kReadSliceMs = 200;

// Drains `p`, already started, until it exits. A negative `cap` keeps every
// byte. A negative `timeoutMs` waits for ever; otherwise the process is
// stopped at the deadline: SIGKILL at once, or, when `termGraceMs` is not
// negative, SIGTERM then SIGKILL if it is still running `termGraceMs` later.
// A `stderrCap` of 0 or more also reads stderr, keeping its first bytes.
Result run(QProcess &p, int timeoutMs, qsizetype cap, Keep keep,
           int termGraceMs = -1, qsizetype stderrCap = -1);

// Takes one read of stdout. Returning true stops the child as the deadline
// does, without `timedOut`, and no more stdout is read.
using StdoutSink = std::function<bool(const QByteArray &chunk)>;

// The streaming run()'s stop and read settings; the defaults are the run above's.
struct StreamOptions {
    int termGraceMs = -1;                  // as in run() above
    qsizetype stderrCap = -1;              // as in run() above
    int postKillWaitMs = kPostKillWaitMs;  // the wait for the reap after SIGKILL
    int readSliceMs = kReadSliceMs;
};

// As run() above, but each read of stdout goes to `onStdout` as it arrives and
// Result::bytes stays empty. rg's line-by-line reader uses it (ANTS-7996).
Result run(QProcess &p, int timeoutMs, const StdoutSink &onStdout,
           const StreamOptions &opts);

}  // namespace ProcessDrain
