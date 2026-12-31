// Keeps the tests' temporary folders out of /tmp. The sandbox of an AI helper
// working anywhere on the machine puts an empty .git folder there, so each test
// that looks for its project's root from a folder below /tmp found /tmp itself. A TMPDIR the caller set is kept.

#pragma once

#include <QStorageInfo>

namespace ants_test {

inline void avoidSharedTmp() {
    constexpr qint64 enough = 1LL << 30;   // a container's /dev/shm is often 64 MB
    const QStorageInfo memory(QStringLiteral("/dev/shm"));
    if (!qEnvironmentVariableIsSet("TMPDIR") && memory.isReady() && !memory.isReadOnly()
        && memory.bytesAvailable() > enough)
        qputenv("TMPDIR", "/dev/shm");
}

}  // namespace ants_test
