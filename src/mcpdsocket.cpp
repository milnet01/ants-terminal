#include "mcpdsocket.h"

#include "configpaths.h"
#include "secureio.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>

#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstring>
#include <vector>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

namespace mcpd {

namespace {

// ANTS-5236 § 2.4 — every terminal MCP socket name (mcp-<pid>) in the
// private runtime directory. The legacy /tmp name is no longer read (ANTS-5587).
QStringList terminalSocketCandidates() {
    QStringList paths;
    const QString dirPath = ConfigPaths::antsRuntimeDir();
    if (dirPath.isEmpty()) return paths;
    const QDir dir(dirPath);
    for (const QString &name : dir.entryList(QStringList{QStringLiteral("mcp-*")},
             QDir::System | QDir::Files | QDir::Hidden))
        paths << dir.filePath(name);
    return paths;
}

// The pid a socket name ends in, or -1.
long socketPid(const QString &path) {
    bool ok = false;
    const long pid = QFileInfo(path).fileName().section(QLatin1Char('-'), -1).toLong(&ok);
    return ok ? pid : -1;
}

// ANTS-6643 — whether anything listens at `path`. A reused pid makes a dead
// terminal's socket look live, so the picker asks the socket itself.
// Non-blocking: a full backlog (EAGAIN) still means a listener is there. A
// path that cannot be probed counts as listening, as it did before the probe.
// A probe that connected hands its fd to `*connectedFd` (ANTS-7347), over
// whatever it held: the picker stops at the first probe that answers.
bool listenerAt(const QString &path, int *connectedFd) {
    const QByteArray p = QFile::encodeName(path);
    sockaddr_un addr{};
    if (p.size() >= static_cast<qsizetype>(sizeof(addr.sun_path))) return true;
    const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) return true;
    addr.sun_family = AF_UNIX;
    std::memcpy(addr.sun_path, p.constData(), static_cast<size_t>(p.size()));
    if (::connect(fd, reinterpret_cast<const sockaddr *>(&addr), sizeof(addr)) == 0) {
        *connectedFd = fd;
        return true;
    }
    const bool up = errno == EAGAIN || errno == EINPROGRESS;
    ::close(fd);
    return up;
}

}  // namespace

// lstat, never stat: a symlink at this path could point at a socket this user
// owns, and stat would follow it and pass both checks. The runtime directory
// is private (ANTS-5587), so this is the second guard, not the only one.
bool socketOwnedBy(const QString &path, uid_t expectedUid) {
    struct stat st{};
    if (::lstat(QFile::encodeName(path).constData(), &st) != 0) return false;
    return S_ISSOCK(st.st_mode) && st.st_uid == expectedUid;
}

bool peerUidIs(int fd, uid_t expectedUid, QString *whyNot) {
    const auto fail = [whyNot](const QString &why) {
        if (whyNot) *whyNot = why;
        return false;
    };
    if (fd < 0) return fail(QStringLiteral("no socket fd for the peer check"));
    struct ucred cred{};
    socklen_t len = sizeof(cred);
    // The syscall's own error is reported, never a zero-filled cred.uid,
    // which would read as "root tried to connect".
    if (::getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &len) != 0)
        return fail(QStringLiteral("SO_PEERCRED failed (%1)")
                        .arg(QString::fromLocal8Bit(std::strerror(errno))));
    if (len != sizeof(cred)) return fail(QStringLiteral("SO_PEERCRED returned a short credential"));
    if (cred.uid != expectedUid)
        return fail(QStringLiteral("peer UID mismatch (peer=%1 self=%2)")
                        .arg(cred.uid).arg(expectedUid));
    return true;
}

QString pickTerminalSocket(uid_t expectedUid, QString *whyNot) {
    const PickedSocket picked = pickTerminalSocketConnected(expectedUid, whyNot);
    if (picked.connectedFd >= 0) ::close(picked.connectedFd);
    return picked.path;
}

PickedSocket pickTerminalSocketConnected(uid_t expectedUid, QString *whyNot) {
    const QByteArray override = qgetenv("ANTS_MCP_SOCKET");
    if (!override.isEmpty()) {
        QString path = QString::fromLocal8Bit(override);
        if (!QFileInfo::exists(path)) {
            if (whyNot) *whyNot = QStringLiteral("ANTS_MCP_SOCKET names %1, which does not exist").arg(path);
            return {};
        }
        if (!socketOwnedBy(path, expectedUid)) {
            if (whyNot) *whyNot = QStringLiteral("ANTS_MCP_SOCKET names %1, which is not a socket owned by uid %2 (uid check)").arg(path).arg(expectedUid);
            return {};
        }
        return {path};
    }
    struct Candidate { QString path; int live; qint64 mtime; };
    std::vector<Candidate> ranked;
    int foreign = 0;
    for (const QString &path : terminalSocketCandidates()) {
        struct stat st{};
        if (::lstat(QFile::encodeName(path).constData(), &st) != 0) continue;
        if (!S_ISSOCK(st.st_mode)) continue;
        if (st.st_uid != expectedUid) { ++foreign; continue; }
        const long pid = socketPid(path);
        const int live = (pid > 0 && ::kill(static_cast<pid_t>(pid), 0) == 0) ? 1 : 0;
        ranked.push_back({path, live, static_cast<qint64>(st.st_mtime)});
    }
    // A live pid first, then the newest. With more than one, the first that a
    // listener answers wins (ANTS-6643); with none answering, the top one.
    std::stable_sort(ranked.begin(), ranked.end(), [](const Candidate &x, const Candidate &y) {
        return x.live != y.live ? x.live > y.live : x.mtime > y.mtime;
    });
    PickedSocket best;
    if (!ranked.empty()) best.path = ranked.front().path;
    if (ranked.size() > 1) {
        const auto up = std::find_if(ranked.begin(), ranked.end(), [&best](const Candidate &c) {
            return listenerAt(c.path, &best.connectedFd);
        });
        if (up != ranked.end()) best.path = up->path;
    }
    if (best.path.isEmpty() && whyNot) {
        *whyNot = foreign > 0
            ? QStringLiteral("no terminal socket owned by uid %1; %2 owned by another uid skipped (uid check)").arg(expectedUid).arg(foreign)
            : QStringLiteral("no mcp-* socket in %1").arg(ConfigPaths::antsRuntimeDir());
    }
    return best;
}

int reapStaleTerminalSockets(pid_t self) {
    int removed = 0;
    for (const QString &path : terminalSocketCandidates()) {
        const long pid = socketPid(path);
        if (pid <= 0 || pid == self) continue;
        // kill(pid, 0) succeeds for a live pid; EPERM is someone else's
        // live process. Only ESRCH says the owner is gone.
        if (::kill(static_cast<pid_t>(pid), 0) == 0 || errno != ESRCH) continue;
        if (QFileInfo::exists(path) && safeToUnlinkLocalSocket(path) &&
            QFile(path).remove())
            ++removed;
    }
    return removed;
}

}  // namespace mcpd
