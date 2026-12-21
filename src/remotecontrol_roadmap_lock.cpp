// ANTS-7430 TU 30/30 — the roadmap lock: the in-process and cross-process
// holds roadmap_log takes shared and roadmap_migrate exclusive, so a migration
// never reads a roadmap mid-write (ANTS-5086), and the per-root writer turn
// (ANTS-5420). Moved out of remotecontrol_roadmap_migrate.cpp, which keeps the
// handler; the members are declared in remotecontrol.h.
//
// remotecontrol_internal.h is included for rcProjectRootFor, the writer key.

#include "mcprefusal.h"
#include "remotecontrol.h"
#include "remotecontrol_internal.h"
#include "roadmapstore.h"

#include <QCryptographicHash>
#include <QDeadlineTimer>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QMutex>
#include <QThread>
#include <QWaitCondition>

#include <algorithm>
#include <cerrno>

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

// ANTS-5086 — the roadmap busy guard (ANTS-2132 § 2.10).
//
// Process-wide rather than per RemoteControl: File → New Window builds a second
// RemoteControl whose MCP calls run on a second pair of workers, and a guard
// each window kept for itself would let the two race. An empty root takes no
// hold and is never refused; the writer that passed it refuses on its own.
//
// ANTS-4932 § 2.7 — and cross-process. ants-mcpd writes the same machine-global
// store, so a process-wide registry alone cannot see its holds. Each root also
// has a lock file, roadmap-holds/<sha1 of the root>.lock beside the store, and
// every hold is an advisory flock on it: shared for a writer, exclusive for a
// migration. The in-process counts below still order this process's own
// callers; the file lock orders the processes. The file is opened close-on-exec,
// so a child (git, rg, ctest) does not inherit the lock, and the kernel drops
// it when its holder dies, so a crash leaves no stale hold.
namespace {

struct RoadmapHolds {
    int  shared    = 0;
    bool exclusive = false;
    int  fd        = -1;   // this process's lock-file descriptor for the root
};

QMutex &roadmapHoldMutex() {
    static QMutex m;
    return m;
}

QWaitCondition &roadmapHoldReleased() {
    static QWaitCondition c;
    return c;
}

QHash<QString, RoadmapHolds> &roadmapHolds() {
    static QHash<QString, RoadmapHolds> h;
    return h;
}

// Called with the mutex held. Drops an entry nothing holds, so the map stays
// the size of what is live.
void dropIfFree(const QString &root) {
    const auto it = roadmapHolds().constFind(root);
    if (it != roadmapHolds().cend() && it->shared == 0 && !it->exclusive)
        roadmapHolds().erase(it);
}

// Opens the root's lock file, creating it and its 0700 directory. -1 when it
// cannot be opened: the hold then falls back to this process alone, which is
// the guard as it stood before ANTS-4932 and never refuses a write for it.
int openRoadmapLockFile(const QString &root,
                        const QString &suffix = QStringLiteral(".lock")) {
    const QString dir = QFileInfo(RoadmapStore::defaultPath()).absolutePath()
                        + QStringLiteral("/roadmap-holds");
    if (!QDir().mkpath(dir)) return -1;
    ::chmod(QFile::encodeName(dir).constData(), 0700);
    const QString path = dir + QLatin1Char('/') +
        QString::fromLatin1(QCryptographicHash::hash(
            root.toUtf8(), QCryptographicHash::Sha1).toHex()) +
        suffix;
    return ::open(QFile::encodeName(path).constData(),
                  O_RDWR | O_CREAT | O_CLOEXEC, 0600);
}

// Non-blocking flock; true when taken. EINTR retries.
bool tryFlock(int fd, int op) {
    for (;;) {
        if (::flock(fd, op | LOCK_NB) == 0) return true;
        if (errno != EINTR) return false;
    }
}

}  // namespace

bool RemoteControl::tryHoldRoadmapShared(const QString &root) {
    if (root.isEmpty()) return true;
    const QMutexLocker lock(&roadmapHoldMutex());
    RoadmapHolds &h = roadmapHolds()[root];
    if (h.exclusive) return false;
    if (h.shared == 0) {
        // The first writer in this process takes the shared file lock for all
        // of them; the last one out releases it.
        const int fd = openRoadmapLockFile(root);
        if (fd >= 0 && !tryFlock(fd, LOCK_SH)) {
            ::close(fd);   // another process is migrating this root
            dropIfFree(root);
            return false;
        }
        h.fd = fd;
    }
    ++h.shared;
    return true;
}

void RemoteControl::releaseRoadmapShared(const QString &root) {
    if (root.isEmpty()) return;
    const QMutexLocker lock(&roadmapHoldMutex());
    const auto it = roadmapHolds().find(root);
    if (it == roadmapHolds().end() || it->shared == 0) return;
    if (--it->shared == 0 && it->fd >= 0) {
        ::close(it->fd);   // releases the shared file lock
        it->fd = -1;
    }
    dropIfFree(root);
    roadmapHoldReleased().wakeAll();
}

bool RemoteControl::tryHoldRoadmapExclusive(const QString &root, int waitMs) {
    if (root.isEmpty()) return true;
    QMutexLocker lock(&roadmapHoldMutex());
    const QDeadlineTimer deadline(std::max(0, waitMs));
    for (;;) {
        // Looked up afresh after every wait: another root's insert can rehash.
        RoadmapHolds &h = roadmapHolds()[root];
        if (h.exclusive) {
            // Another migration of this root; waiting on it would only queue a
            // second whole-project load behind the first.
            return false;
        }
        if (h.shared == 0) {
            h.exclusive = true;
            break;
        }
        if (!roadmapHoldReleased().wait(&roadmapHoldMutex(), deadline)) {
            dropIfFree(root);
            return false;
        }
    }
    lock.unlock();

    // This process's writers are drained and refused from here on. Now the
    // other processes: their writers are waited out to the same deadline, and
    // another process's migration refuses at once, as it does in-process.
    const int fd = openRoadmapLockFile(root);
    bool taken = fd < 0;   // no lock file: this process alone decides
    while (!taken) {
        if (tryFlock(fd, LOCK_EX)) { taken = true; break; }
        // EX refused. If a shared lock is also refused, the holder is a
        // migration; otherwise it is writers, who finish.
        const int probe = openRoadmapLockFile(root);
        const bool migrating = probe >= 0 && !tryFlock(probe, LOCK_SH);
        if (probe >= 0) ::close(probe);
        if (migrating || deadline.hasExpired()) break;
        QThread::msleep(25);
    }

    lock.relock();
    RoadmapHolds &h = roadmapHolds()[root];
    if (!taken) {
        if (fd >= 0) ::close(fd);
        h.exclusive = false;
        dropIfFree(root);
        roadmapHoldReleased().wakeAll();
        return false;
    }
    h.fd = fd;
    return true;
}

void RemoteControl::releaseRoadmapExclusive(const QString &root) {
    if (root.isEmpty()) return;
    const QMutexLocker lock(&roadmapHoldMutex());
    const auto it = roadmapHolds().find(root);
    if (it == roadmapHolds().end() || !it->exclusive) return;
    it->exclusive = false;
    if (it->fd >= 0) {
        ::close(it->fd);   // releases the exclusive file lock
        it->fd = -1;
    }
    dropIfFree(root);
}

QString RemoteControl::roadmapWriterRoot(const QString &callerCwd) {
    const QString canonical = QFileInfo(callerCwd).canonicalFilePath();
    return canonical.isEmpty() ? QString() : rcdetail::rcProjectRootFor(canonical);
}

QJsonObject RemoteControl::roadmapBusyRefusal(const QString &verb) {
    return mcp::roadmapBusy(
        QStringLiteral("%1: this project's roadmap is being migrated or written "
                       "by another call; retry shortly").arg(verb));
}

RemoteControl::RoadmapWriteHold::RoadmapWriteHold(const QString &callerCwd)
    : m_root(roadmapWriterRoot(callerCwd)),
      m_held(tryHoldRoadmapShared(m_root)) {}

RemoteControl::RoadmapWriteHold::~RoadmapWriteHold() {
    if (m_held) releaseRoadmapShared(m_root);
}

// ANTS-5420 — one writer per root at a time. Shared holds stack, so they do
// not order writers among themselves, and the markdown write path is a
// read-modify-write of the whole file. The turn is an exclusive flock on a
// second per-root file, taken on a descriptor of this call's own: flock
// excludes between descriptors, so it orders this process's threads and the
// other processes alike, and the kernel drops it when its holder dies.
RemoteControl::RoadmapWriterTurn::RoadmapWriterTurn(const QString &callerCwd, int waitMs) {
    const QString root = roadmapWriterRoot(callerCwd);
    if (root.isEmpty()) return;   // the writer refuses on its own
    m_fd = openRoadmapLockFile(root, QStringLiteral(".turn.lock"));
    if (m_fd < 0) return;         // no lock file: unordered, as the holds fall back
    const QDeadlineTimer deadline(std::max(0, waitMs));
    while (!tryFlock(m_fd, LOCK_EX)) {
        if (deadline.hasExpired()) {
            ::close(m_fd);
            m_fd = -1;
            m_held = false;
            return;
        }
        QThread::msleep(5);
    }
}

RemoteControl::RoadmapWriterTurn::~RoadmapWriterTurn() {
    if (m_fd >= 0) ::close(m_fd);   // releases the turn
}
