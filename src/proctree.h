// One reading of /proc: every process with its parent and start time.
#pragma once

#include <QByteArray>
#include <QMap>
#include <QString>

#include <sys/types.h>

namespace proctree {

struct Process {
    pid_t ppid = 0;
    pid_t session = 0;
    int tty = 0;             // 0: no controlling terminal.
    bool zombie = false;     // Ended, not yet collected by its parent.
    qint64 cpuTicks = -1;    // User and system time; -1 when unreadable.
    qulonglong start = 0;    // Clock ticks after boot. With the pid, names one process.
};

// By pid, ascending. A process that ends during the walk is left out.
QMap<pid_t, Process> scan(const QString &procRoot = QStringLiteral("/proc"));

// A small /proc file, or nothing when it cannot be read or is over `limit`.
QByteArray read(const QString &path, int limit = 65536);

}  // namespace proctree
