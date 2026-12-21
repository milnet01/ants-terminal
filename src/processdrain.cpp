#include "processdrain.h"

#include <QElapsedTimer>
#include <QProcess>

#include <algorithm>
#include <limits>

namespace ProcessDrain {

namespace {
constexpr int kReadSliceMs = 200;

// Appends the part of `chunk` that fits under `limit`; flags a cut.
void keepHead(QByteArray &into, const QByteArray &chunk, qsizetype limit, bool *truncated) {
    const qsizetype room = limit - into.size();
    if (chunk.size() > room && truncated) *truncated = true;
    if (room > 0) into.append(chunk.constData(), std::min(room, chunk.size()));
}
}  // namespace

Result run(QProcess &p, int timeoutMs, qsizetype cap, Keep keep,
           int termGraceMs, qsizetype stderrCap) {
    Result r;
    const bool unlimited = cap < 0;
    const qsizetype headLimit = unlimited ? std::numeric_limits<qsizetype>::max() : cap;
    const auto take = [&](const QByteArray &chunk) {
        if (chunk.isEmpty()) return;
        if (keep == Keep::Head) {
            keepHead(r.bytes, chunk, headLimit, &r.truncated);
            return;
        }
        // Trimmed at twice the cap, so the copy-down stays rare.
        r.bytes.append(chunk);
        if (!unlimited && r.bytes.size() > 2 * cap) {
            r.bytes.remove(0, r.bytes.size() - cap);
            r.truncated = true;
        }
    };
    const auto drain = [&] {
        take(p.readAllStandardOutput());
        if (stderrCap >= 0) keepHead(r.stderrBytes, p.readAllStandardError(), stderrCap, nullptr);
    };
    QElapsedTimer clock;
    clock.start();
    while (p.state() != QProcess::NotRunning) {
        int slice = kReadSliceMs;
        if (timeoutMs >= 0) {
            const qint64 left = timeoutMs - clock.elapsed();
            if (left <= 0) {
                r.timedOut = true;
                if (termGraceMs >= 0) {
                    p.terminate();
                    if (p.waitForFinished(termGraceMs)) break;
                }
                p.kill();
                p.waitForFinished(kPostKillWaitMs);
                break;
            }
            slice = static_cast<int>(std::min<qint64>(left, kReadSliceMs));
        }
        p.waitForReadyRead(slice);
        drain();
    }
    drain();  // what arrived last
    if (keep == Keep::Tail && !unlimited && r.bytes.size() > cap) {
        r.bytes.remove(0, r.bytes.size() - cap);
        r.truncated = true;
    }
    return r;
}

}  // namespace ProcessDrain
