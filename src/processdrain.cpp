#include "processdrain.h"

#include <QElapsedTimer>
#include <QProcess>

#include <algorithm>
#include <limits>

namespace ProcessDrain {

namespace {
// Appends the part of `chunk` that fits under `limit`; flags a cut.
void keepHead(QByteArray &into, const QByteArray &chunk, qsizetype limit, bool *truncated) {
    const qsizetype room = limit - into.size();
    if (chunk.size() > room && truncated) *truncated = true;
    if (room > 0) into.append(chunk.constData(), std::min(room, chunk.size()));
}
}  // namespace

Result run(QProcess &p, int timeoutMs, qsizetype cap, Keep keep,
           int termGraceMs, qsizetype stderrCap) {
    QByteArray bytes;
    bool truncated = false;
    const bool unlimited = cap < 0;
    const qsizetype headLimit = unlimited ? std::numeric_limits<qsizetype>::max() : cap;
    const auto take = [&](const QByteArray &chunk) {
        if (keep == Keep::Head) {
            keepHead(bytes, chunk, headLimit, &truncated);
            return false;
        }
        // Trimmed at twice the cap, so the copy-down stays rare.
        bytes.append(chunk);
        if (!unlimited && bytes.size() > 2 * cap) {
            bytes.remove(0, bytes.size() - cap);
            truncated = true;
        }
        return false;
    };
    Result r = run(p, timeoutMs, take,
                   StreamOptions{.termGraceMs = termGraceMs, .stderrCap = stderrCap});
    if (keep == Keep::Tail && !unlimited && bytes.size() > cap) {
        bytes.remove(0, bytes.size() - cap);
        truncated = true;
    }
    r.bytes = std::move(bytes);
    r.truncated = truncated;
    return r;
}

Result run(QProcess &p, int timeoutMs, const StdoutSink &onStdout,
           const StreamOptions &opts) {
    Result r;
    bool stopAsked = false;  // onStdout returned true: no more stdout is read
    const auto takeStdout = [&] {
        const QByteArray chunk = p.readAllStandardOutput();
        if (!chunk.isEmpty() && onStdout(chunk)) stopAsked = true;
    };
    const auto takeStderr = [&] {
        if (opts.stderrCap >= 0)
            keepHead(r.stderrBytes, p.readAllStandardError(), opts.stderrCap, nullptr);
    };
    // SIGKILL at once, or SIGTERM first when there is a grace.
    const auto stop = [&] {
        if (p.state() == QProcess::NotRunning) return;
        if (opts.termGraceMs >= 0) {
            p.terminate();
            if (p.waitForFinished(opts.termGraceMs)) return;
        }
        p.kill();
        p.waitForFinished(opts.postKillWaitMs);
    };
    QElapsedTimer clock;
    clock.start();
    while (p.state() != QProcess::NotRunning) {
        int slice = opts.readSliceMs;
        if (timeoutMs >= 0) {
            const qint64 left = timeoutMs - clock.elapsed();
            if (left <= 0) {
                r.timedOut = true;
                stop();
                break;
            }
            slice = static_cast<int>(std::min<qint64>(left, opts.readSliceMs));
        }
        p.waitForReadyRead(slice);
        takeStdout();
        takeStderr();
        if (stopAsked) {
            stop();
            break;
        }
    }
    if (!stopAsked) takeStdout();  // what arrived last
    takeStderr();
    return r;
}

}  // namespace ProcessDrain
