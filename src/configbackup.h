// Moves a corrupt settings file aside, so the next save does not overwrite it.

#pragma once

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QString>

#include <cerrno>
#include <fcntl.h>
#include <sys/file.h>
#include <time.h>
#include <unistd.h>

// Persistence hygiene helpers shared by every settings or session writer.
// Split out of secureio.h once the file straddled two concerns: 0600 perms
// (kept in secureio.h) and silent-data-loss / write-coordination (this file).

// Rotate a corrupt JSON-ish file aside so the next save() doesn't
// clobber it. A parse failure that lets the next save overwrite the
// user's bytes is silent data loss; one shared helper serves every caller.
//
// Behavior:
//   - Builds `<path>.corrupt-<ms_timestamp>` and tries QFile::copy.
//   - On collision (QFile::copy refuses to overwrite) retries with
//     `-1`, `-2`, ... up to 10 suffixes. Races beyond that are
//     pathological (same-millisecond multi-launch) and fall through
//     to the failure path.
//   - On success, prunes older siblings: any `<basename>.corrupt-*`
//     files beyond the newest 5 are removed. Keeps recovery material
//     available while preventing unbounded growth when a user keeps
//     launching Ants with a broken config.
//   - Returns the chosen backup path on success, empty QString on
//     failure (disk full, perms, 10 ms collisions).
//
// Callers log success/failure using their own DebugLog category.
inline QString rotateCorruptFileAside(const QString &path) {
    const qint64 stamp = QDateTime::currentMSecsSinceEpoch();
    QString chosen;
    for (int attempt = 0; attempt < 10; ++attempt) {
        QString candidate = path + QStringLiteral(".corrupt-")
                          + QString::number(stamp);
        if (attempt > 0) {
            candidate += QStringLiteral("-") + QString::number(attempt);
        }
        if (QFile::copy(path, candidate)) {
            chosen = candidate;
            break;
        }
    }
    if (chosen.isEmpty()) return QString();

    // Prune older siblings beyond the newest 5. Siblings live in the
    // same directory and share the `<basename>.corrupt-*` prefix.
    const QFileInfo info(path);
    QDir dir = info.absoluteDir();
    const QString prefix = info.fileName() + QStringLiteral(".corrupt-");
    QFileInfoList sibs = dir.entryInfoList(
        {prefix + QStringLiteral("*")},
        QDir::Files | QDir::NoSymLinks,
        QDir::Time);  // newest first
    constexpr int kKeep = 5;
    for (int i = kKeep; i < sibs.size(); ++i) {
        QFile::remove(sibs.at(i).absoluteFilePath());
    }
    return chosen;
}

// Cooperative inter-process write lock for shared config files.
//
// Two Ants processes that both call Config::save() at the same time
// race over `<path>.tmp` + `rename()`: both truncate the same tmp
// file, partial bytes from one writer can rename over the other, and
// last-rename-wins silently destroys whichever writer lost. Same risk
// for `~/.claude/settings.json` — Ants Allowlist + Ants Install-hook
// + concurrent Claude Code writes all converge on one path.
//
// `ConfigWriteLock` takes an advisory POSIX flock(2) on a sibling
// `<path>.lock` file. Lock file persists between runs (cheap empty
// file, 0600). RAII: scope-bound, releases on destruction.
//
// Behavior:
//   - Polls flock(2) with LOCK_EX | LOCK_NB every 50 ms for up to
//     `timeoutMs` (default 5 s). GUI-thread callers pass kGuiTimeoutMs
//     (ANTS-5105/5106): the guarded write takes microseconds, so a longer
//     wait only means a hung holder, and the window freezes meanwhile.
//   - On timeout, `acquired()` returns false; caller decides whether
//     to skip the save or proceed unprotected (prefer skip). `busy()`
//     is true only then: a lock file that cannot be opened, or a flock
//     error other than EWOULDBLOCK, is a failure, not a busy lock
//     (ANTS-7143).
//   - flock is *advisory* — only cooperating processes that also call
//     this helper are serialised. That covers the in-tree call sites;
//     external editors (vim, jq, sed -i) bypass the lock by design.
class ConfigWriteLock {
public:
    static constexpr int kDefaultTimeoutMs = 5000;
    static constexpr int kGuiTimeoutMs = 250;

    explicit ConfigWriteLock(const QString &targetPath,
                             int timeoutMs = kDefaultTimeoutMs) {
        const QString lockPath = targetPath + QStringLiteral(".lock");
        m_fd = ::open(lockPath.toLocal8Bit().constData(),
                      O_RDWR | O_CREAT | O_CLOEXEC, 0600);
        if (m_fd < 0) return;
        struct timespec ts;
        ts.tv_sec = 0;
        ts.tv_nsec = 50L * 1000 * 1000;  // 50 ms
        const int attempts = timeoutMs > 50 ? timeoutMs / 50 : 1;
        for (int i = 0; i < attempts; ++i) {  // 50 ms apart
            if (::flock(m_fd, LOCK_EX | LOCK_NB) == 0) {
                m_held = true;
                return;
            }
            if (errno != EWOULDBLOCK) break;
            if (i + 1 == attempts) m_busy = true;
            // No sleep after the last attempt: it only delays the refusal
            // (50 ms of a GUI-thread caller's 250 ms budget).
            if (i + 1 < attempts) {
                nanosleep(&ts, nullptr);
                t_waitedMs += 50;
            }
        }
        ::close(m_fd);
        m_fd = -1;
    }

    ~ConfigWriteLock() {
        if (m_fd >= 0) {
            if (m_held) ::flock(m_fd, LOCK_UN);
            ::close(m_fd);
        }
    }

    ConfigWriteLock(const ConfigWriteLock &) = delete;
    ConfigWriteLock &operator=(const ConfigWriteLock &) = delete;

    bool acquired() const { return m_held; }
    bool busy() const { return m_busy; }

    // How long this thread's locks have chosen to sleep between attempts, in
    // total. Tests read it: the clock would count the machine's load too.
    static int waitedMs() { return t_waitedMs; }

private:
    static inline thread_local int t_waitedMs = 0;
    int  m_fd = -1;
    bool m_held = false;
    bool m_busy = false;
};
