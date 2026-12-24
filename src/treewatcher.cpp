#include "treewatcher.h"

#include <QSocketNotifier>
#include <QTimer>
#include <QFile>
#include <QFileInfo>
#include <QDir>
#include <QSet>

#include <sys/inotify.h>
#include <unistd.h>

#include <utility>

namespace {
// Directory-watch mask: content edits of children (IN_MODIFY), new/removed
// entries (IN_CREATE/IN_DELETE), renames (IN_MOVED_FROM/TO), and the watched
// dir itself vanishing (IN_DELETE_SELF/IN_MOVE_SELF). IN_MODIFY on a directory
// watch is the load-bearing one — it is what QFileSystemWatcher drops.
constexpr uint32_t kMask =
    IN_MODIFY | IN_CREATE | IN_DELETE | IN_MOVED_FROM | IN_MOVED_TO |
    IN_DELETE_SELF | IN_MOVE_SELF;
constexpr int kMaxBurstMs = 1500;   // the longest a steady burst delays changed()
}  // namespace

DirTreeWatcher::DirTreeWatcher(QObject *parent) : QObject(parent) {
    m_fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (m_fd >= 0) {
        m_notifier = new QSocketNotifier(m_fd, QSocketNotifier::Read, this);
        connect(m_notifier, &QSocketNotifier::activated,
                this, &DirTreeWatcher::onActivated);
    }
    // Coalesce a burst (a `git pull` or a multi-file save) into one changed().
    m_debounce = new QTimer(this);
    m_debounce->setSingleShot(true);
    m_debounce->setInterval(300);
    connect(m_debounce, &QTimer::timeout, this, &DirTreeWatcher::changed);
}

DirTreeWatcher::~DirTreeWatcher() {
    if (m_notifier) m_notifier->setEnabled(false);
    if (m_fd >= 0) ::close(m_fd);   // closing the fd releases every watch
}

int DirTreeWatcher::addDirs(const QStringList &dirs) {
    // ANTS-7027 — a name already held may be stale (its parent was renamed)
    // until the folder's new name is added. Add the unheld names first, then
    // retry the held ones, so the list's sort order cannot skip one.
    QStringList held;
    for (const QString &d : dirs) {
        if (m_pathToWd.contains(d)) held.append(d);
        else addOne(d);
    }
    for (const QString &d : std::as_const(held)) addOne(d);
    return m_wdToPath.size();
}

void DirTreeWatcher::addOne(const QString &dir) {
    if (m_fd < 0) return;
    if (m_pathToWd.contains(dir)) return;           // already watched
    if (m_wdToPath.size() >= m_maxWatches) return;  // safety cap — degrade
    if (!QFileInfo(dir).isDir()) return;
    const int wd = inotify_add_watch(m_fd, QFile::encodeName(dir).constData(),
                                     kMask);
    if (wd < 0) return;
    // ANTS-6650 — the kernel hands back the same descriptor for a folder it
    // already watches under another name (a parent was renamed): drop the
    // stale name, or it blocks a later folder made there.
    if (const auto old = m_wdToPath.constFind(wd); old != m_wdToPath.cend())
        m_pathToWd.remove(old.value());
    m_wdToPath.insert(wd, dir);
    m_pathToWd.insert(dir, wd);
}

void DirTreeWatcher::onActivated() {
    if (m_fd < 0) return;
    // inotify delivers a packed buffer of variable-length records; drain
    // everything currently available (the fd is non-blocking → EAGAIN ends it).
    alignas(struct inotify_event) char buf[64 * 1024];
    bool any = false;
    for (;;) {
        const ssize_t n = ::read(m_fd, buf, sizeof(buf));
        if (n <= 0) break;   // EAGAIN (drained) or error
        any = true;
        for (char *p = buf; p < buf + n; ) {
            auto *ev = reinterpret_cast<struct inotify_event *>(p);
            // A watched directory was removed / auto-invalidated: drop its wd
            // so watchCount stays honest and a re-seed can re-add it.
            if (ev->mask & (IN_IGNORED | IN_DELETE_SELF | IN_MOVE_SELF)) {
                // ANTS-6650 — a moved folder keeps its kernel watch, which
                // would go on reporting from wherever it went. Release it.
                if (ev->mask & IN_MOVE_SELF) inotify_rm_watch(m_fd, ev->wd);
                const QString gone = m_wdToPath.take(ev->wd);
                if (!gone.isEmpty()) {
                    m_pathToWd.remove(gone);
                    m_treeMayHaveGrown = true;
                    if (ev->mask & IN_MOVE_SELF) releaseInside(gone);
                }
            }
            // ANTS-5109: only these can widen the caller's directory set, so
            // only these make it re-seed. IN_Q_OVERFLOW (kernel dropped
            // events) counts, since what it dropped is unknown.
            if (((ev->mask & IN_ISDIR) && (ev->mask & (IN_CREATE | IN_MOVED_TO))) ||
                (ev->mask & IN_Q_OVERFLOW) ||
                (ev->len > 0 &&
                 m_rescanNames.contains(QString::fromUtf8(ev->name)))) {
                m_treeMayHaveGrown = true;
            }
            p += sizeof(struct inotify_event) + ev->len;
        }
    }
    if (!any) return;
    // A folder that never goes quiet still reports: past the limit the timer
    // is left to run out.
    if (!m_debounce->isActive()) m_burst.start();
    if (m_burst.elapsed() < kMaxBurstMs) m_debounce->start();
}

// ANTS-7141 — only a moved folder hears that it moved; the folders inside it
// went with it, silently. Release their watches too, or they report from
// where they went and their stale names stay held.
void DirTreeWatcher::releaseInside(const QString &dir) {
    const QString prefix = dir + QLatin1Char('/');
    QList<int> inside;
    for (auto it = m_pathToWd.cbegin(); it != m_pathToWd.cend(); ++it)
        if (it.key().startsWith(prefix)) inside.append(it.value());
    for (const int wd : std::as_const(inside)) {
        inotify_rm_watch(m_fd, wd);
        m_pathToWd.remove(m_wdToPath.take(wd));
    }
}

void DirTreeWatcher::setRescanNames(const QStringList &names) {
    m_rescanNames = QSet<QString>(names.begin(), names.end());
}

bool DirTreeWatcher::takeTreeMayHaveGrown() {
    return std::exchange(m_treeMayHaveGrown, false);
}

QStringList DirTreeWatcher::directoriesContaining(const QString &topLevel,
                                                  const QByteArray &lsFilesZeroSep) {
    QSet<QString> dirs;
    const QString root = topLevel.isEmpty()
        ? QString() : QDir::cleanPath(topLevel);
    const QList<QByteArray> rels = lsFilesZeroSep.split('\0');
    for (const QByteArray &rel : rels) {
        if (rel.isEmpty()) continue;
        const QString relPath = QString::fromUtf8(rel);
        const QString abs = root.isEmpty()
            ? relPath : root + QLatin1Char('/') + relPath;
        // ANTS-6650 — the file's directory and each ancestor up to the root:
        // a folder holding only folders must be watched too, or a folder
        // made inside it goes unseen. A folder already in has its ancestors.
        for (QString dir = QFileInfo(abs).path(); !dirs.contains(dir);) {
            dirs.insert(dir);
            if (dir == root || dir == QLatin1String(".")) break;
            const QString up = QFileInfo(dir).path();
            if (up == dir || up.size() < root.size()) break;
            dir = up;
        }
    }
    QStringList out(dirs.begin(), dirs.end());
    out.sort();
    return out;
}
