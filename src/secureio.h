// Keeps Ants' files and sockets readable by their owner only.

#pragma once

#include "configpaths.h"

#include <QDir>
#include <QFile>
#include <QFileDevice>
#include <QString>
#include <QStringList>

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <QFileInfo>
#include <unistd.h>

// Apply owner-only (0600) permissions to a file or local socket. The literal
// bitmask QFileDevice::ReadOwner | QFileDevice::WriteOwner was previously
// repeated at ~12 call sites across config, session, audit, claude-hook and
// remote-control persistence — one typo (ReadOther, ReadGroup) away from
// silently widening access to a file that may hold an API key. Routing every
// permission set through these named helpers makes the 0600 intent the only
// way to call it.
//
// 0.7.31: split into two headers. Perms helpers stay here; corrupt-file
// rotation + cooperative write-lock moved to configbackup.h. Both files
// are header-only and inline; downstream call sites pick the include
// they need rather than dragging the whole sweep along.
//
// ants-audit: disable-file=setPermissions_pair_no_helper
// ^ this header is the helper: the raw 0600 bitmask is the definition, not
//   a call site. The rule nudges all *other* call sites toward these helpers.

//
// ANTS-5151 — [[nodiscard]]: a file meant to be private that stays readable
// fails with no symptom, so every caller decides what a failure means. The
// policy (user decision 2026-09-14, split by risk):
//   - a file holding project content, terminal output, or a tool's or
//     Claude's answers is NOT written, or is removed, when this fails;
//   - every other file calls warnNotOwnerOnly() and carries on.
// The roadmap store and an already-renamed session blob take the warn half
// deliberately: failing there would lock every project out of its roadmap,
// or lose a tab's scrollback.
[[nodiscard]] inline bool setOwnerOnlyPerms(QFileDevice &f) {
    return f.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
}

[[nodiscard]] inline bool setOwnerOnlyPerms(const QString &path) {
    return QFile::setPermissions(path,
        QFileDevice::ReadOwner | QFileDevice::WriteOwner);
}

// ANTS-5106 — open `path` for writing (truncated), created 0600 by open(2).
// The alternative, umask(0077) around a QFile::open, changes the PROCESS-wide
// mask, so a file another thread creates in that window gets the wrong mode.
// False on failure, with errno set; `file` is left closed. `extraFlags` go
// to open(2) as well.
[[nodiscard]] inline bool openOwnerOnlyForWrite(QFile &file, const QString &path,
                                                int extraFlags = 0) {
    const int fd = ::open(path.toLocal8Bit().constData(),
                          O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | extraFlags, 0600);
    if (fd < 0) return false;
    if (!file.open(fd, QIODevice::WriteOnly, QFileDevice::AutoCloseHandle)) {
        ::close(fd);
        return false;
    }
    return true;
}

// ANTS-5151 — the warn half of the policy above. `what` names the file's
// purpose for the reader of the log ("config", "audit allowlist").
inline void warnNotOwnerOnly(const QString &path, const char *what) {
    qWarning("%s: could not make %s owner-only (0600); it may be readable "
             "by other users", what, qUtf8Printable(path));
}

// ANTS-1141 — fsync the parent directory of a just-renamed file.
// POSIX rename(2) guarantees the inode contents survive a crash,
// but the directory entry update itself is not durable until the
// parent is fsynced. ext4 with `data=ordered` + a power loss
// between rename() returning and the journal commit can lose the
// rename. Postgres / SQLite / Git all do this; we adopted the
// pattern post-indie-review L9 finding M2.
// Returns true on success; false (and a no-op) if the path's
// parent can't be opened.
inline bool fsyncParentDir(const QString &filePath) {
    const QString parent = QFileInfo(filePath).absolutePath();
    if (parent.isEmpty()) return false;
    const QByteArray bytes = parent.toLocal8Bit();
    const int dirfd = ::open(bytes.constData(), O_RDONLY | O_DIRECTORY);
    if (dirfd < 0) return false;
    const int rc = ::fsync(dirfd);
    ::close(dirfd);
    return rc == 0;
}

// The safe write every owner-only file shares: create `tmpPath` 0600, write
// `data`, flush and fsync it, rename it over `path`, re-chmod `path`, fsync
// the folder. True once `path` holds `data`. On false the temp file is gone,
// the previous `path` is unchanged, and the reason is logged and, when `why`
// is given, stored there. `what` names the file in the log.
//   - fsync before rename (0.6.28): without it a crash can leave a
//     zero-length file after the rename. A failed fsync or close takes the
//     false path (ANTS-6472).
//   - std::rename, not QFile::rename (0.7.12, 0.7.52): QFile::rename will not
//     replace an existing file, so every save after the first was lost.
//   - chmod after rename: FAT/exFAT/SMB/NFS can drop the temp file's 0600.
//     Warn only: the new file is already in place.
//   - fsyncParentDir (ANTS-1141): makes the rename itself survive a crash.
// `tempPerms` is the ANTS-5151 policy for a temp file that cannot be made
// owner-only: Refuse writes nothing, Warn logs and carries on.
enum class TempPerms { Refuse, Warn };

// ANTS-6472 — TEST ONLY. When set, stands in for ::fsync on the temp file in
// writeFileAtomicOwnerOnly and in SelfUpdate::Session::finish (ANTS-6474), so
// a test can make the flush to disk fail. Clear it in the same case that
// sets it.
inline int (*g_fsyncTempForTest)(int) = nullptr;

[[nodiscard]] inline bool writeFileAtomicOwnerOnly(const QString &path,
                                                   const QString &tmpPath,
                                                   const QByteArray &data,
                                                   const char *what,
                                                   TempPerms tempPerms,
                                                   QString *why = nullptr) {
    const auto fail = [&](const QString &reason) {
        const QString msg = QStringLiteral("%1: %2 — not saved, %3 unchanged")
                                .arg(QLatin1String(what), reason, path);
        qWarning("%s", qUtf8Printable(msg));
        if (why) *why = msg;
        return false;
    };
    // ANTS-8053 — some temp files sit inside a project folder, where a link
    // planted at their fixed name would send the write to another file. Remove
    // what is there; O_EXCL then refuses anything put back, links included.
    ::unlink(tmpPath.toLocal8Bit().constData());
    QFile file;
    if (!openOwnerOnlyForWrite(file, tmpPath, O_EXCL)) {
        const int err = errno;
        return fail(QStringLiteral("could not open %1 (%2)")
                        .arg(tmpPath, QString::fromLocal8Bit(std::strerror(err))));
    }
    if (!setOwnerOnlyPerms(file)) {
        if (tempPerms == TempPerms::Refuse) {
            file.close();
            QFile::remove(tmpPath);
            return fail(QStringLiteral("could not make %1 owner-only").arg(tmpPath));
        }
        warnNotOwnerOnly(tmpPath, what);
    }
    if (file.write(data) != data.size() || !file.flush()) {
        const QString err = file.errorString();
        file.close();
        QFile::remove(tmpPath);
        return fail(QStringLiteral("write to %1 failed (%2)").arg(tmpPath, err));
    }
    // ANTS-6472 — a failed fsync or close means the bytes may not be on
    // disk; renaming would replace a good file with one that may not be.
    const int syncRc = g_fsyncTempForTest ? g_fsyncTempForTest(file.handle())
                                          : ::fsync(file.handle());
    const int syncErr = errno;
    file.unsetError();   // a Warn-policy setPermissions failure is not a close error
    file.close();
    if (syncRc != 0 || file.error() != QFileDevice::NoError) {
        QFile::remove(tmpPath);
        return fail(syncRc != 0
            ? QStringLiteral("fsync of %1 failed (%2)")
                  .arg(tmpPath, QString::fromLocal8Bit(std::strerror(syncErr)))
            : QStringLiteral("close of %1 failed (%2)").arg(tmpPath, file.errorString()));
    }
    const int rc = std::rename(tmpPath.toLocal8Bit().constData(),
                               path.toLocal8Bit().constData());
    if (rc != 0) {
        const int err = errno;
        QFile::remove(tmpPath);
        return fail(QStringLiteral("rename(%1 -> %2) failed: errno=%3 (%4), tmp removed")
                        .arg(tmpPath, path, QString::number(err),
                             QString::fromLocal8Bit(std::strerror(err))));
    }
    if (!setOwnerOnlyPerms(path))
        warnNotOwnerOnly(path, what);
    fsyncParentDir(path);
    return true;
}

// ANTS-1132 — defence-in-depth before unlinking a Unix-domain socket
// path. Refuse to remove anything that isn't a lstat()'d socket owned
// by the running user. XDG_RUNTIME_DIR is 0700 and already safe; /tmp
// fallback paths and the legacy per-pid Claude hook + MCP names (the
// sweep still reaps those; ANTS-5236 moved the binds) live in
// shared /tmp where a prior-session symlink — or a same-uid
// confusion between two apps sharing a UID-suffixed name — could
// otherwise cause us to unlink an unrelated file. lstat (not stat)
// so a symlink is reported as a symlink and gets refused.
//
// Promoted from the file-scope static in remotecontrol.cpp by
// ANTS-1132 (0.7.66) so the Claude hook + MCP server start paths
// can also gate their `removeServer()` calls behind it. Same trust
// model as remotecontrol; the comment block at remotecontrol.cpp's
// trust-model section applies here too.
inline bool safeToUnlinkLocalSocket(const QString &path) {
    const QByteArray bytes = path.toLocal8Bit();
    struct stat st;
    if (::lstat(bytes.constData(), &st) != 0) {
        // ENOENT is the common case — nothing to remove, nothing to guard.
        return true;
    }
    if (!S_ISSOCK(st.st_mode)) return false;
    if (st.st_uid != ::getuid()) return false;
    return true;
}

// ANTS-1365 — bring up the rc-socket /tmp fallback's containing
// directory at mode 0700, owned by the running user. Defense against
// the same-UID DoS where a rogue process pre-creates the socket path
// as a regular file or symlink, blocking `listen()` and silently
// degrading rc/MCP for the session.
//
// Idempotent: a pre-existing directory at `dir` is accepted iff it is
// (a) a real directory (not a symlink — lstat reports the symlink
//     itself, S_ISDIR is false on a symlink),
// (b) owned by the running UID,
// (c) mode 0700 exactly.
// Otherwise, if `dir` doesn't exist (ENOENT), create it 0700 atomically
// via ::mkdir(0700) and re-stat to confirm. Any other error (permission
// failure, intermediate path race, mode mismatch after create) returns
// false. The caller treats false as "rc-socket directory unavailable"
// and disables rc/MCP for this process — same shape as the existing
// listen-failure path. Sibling to `safeToUnlinkLocalSocket` above; the
// two layers compose for defense-in-depth.
inline bool ensureSocketDir(const QString &dir) {
    const QByteArray dirBytes = QFile::encodeName(dir);

    struct stat st{};
    if (::lstat(dirBytes.constData(), &st) == 0) {
        if (!S_ISDIR(st.st_mode)) return false;
        if (st.st_uid != ::getuid()) return false;
        if ((st.st_mode & 0777) != 0700) return false;
        return true;
    }
    if (errno != ENOENT) return false;

    if (::mkdir(dirBytes.constData(), 0700) != 0) return false;
    if (::lstat(dirBytes.constData(), &st) != 0) return false;
    if (!S_ISDIR(st.st_mode)) return false;
    if (st.st_uid != ::getuid()) return false;
    if ((st.st_mode & 0777) != 0700) return false;
    return true;
}

// ANTS-5236 § 2.1 — antsRuntimeDir() + "/" + name, once ensureSocketDir has
// accepted or created that directory; "" when it does not, or there is no
// runtime directory. The caller then binds nothing: there is no /tmp fallback.
inline QString privateSocketPath(const QString &name) {
    const QString dir = ConfigPaths::antsRuntimeDir();
    if (dir.isEmpty() || !ensureSocketDir(dir)) return {};
    return dir + QLatin1Char('/') + name;
}

// ANTS-1821 — create `dir` (and any missing parents) at mode 0700 with no
// create-then-chmod window. The pre-fix idiom (`QDir::mkpath` then a
// post-hoc `QFile::setPermissions(0700)`) created the directory under the
// process umask (typically 0755), leaving a TOCTOU window in which the
// directory's name + mtimes + child listing were enumerable by other local
// users before the chmod landed — and the chmod's return was usually
// swallowed. Sensitive dirs (session blobs, MCP state) hold scrollback /
// per-project state.
//
// Each *missing* component is born private via `::mkdir(0700)`, so it is
// never group/world-accessible even briefly. Pre-existing ancestors are left
// untouched (we must not narrow e.g. ~/.local/share, which other apps share).
// The leaf is force-tightened to 0700 even when it already existed, because
// an older build / permissive umask / another tool may have left it 0755
// (mirrors the ANTS-1801 unconditional-tighten intent). A pre-existing
// ancestor may be a symlink to a directory (a home or ~/.local moved to
// another disk), so it is checked with stat, which follows it. The leaf and
// every component created here are checked with lstat: a symlink there is a
// hard failure (no follow), as is a file anywhere in the path.
//
// Returns true iff `dir` exists as a real directory at mode 0700 on return.
// Callers should surface false (it means the private dir could not be
// secured) rather than swallow it.
inline bool ensurePrivateDir(const QString &dir) {
    const QString clean = QDir::cleanPath(dir);
    if (clean.isEmpty()) return false;

    const bool absolute = clean.startsWith(QLatin1Char('/'));
    const QStringList parts = clean.split(QLatin1Char('/'), Qt::SkipEmptyParts);
    if (parts.isEmpty()) return false;

    QString cur;  // built up component-by-component below; the leading '/'
                  // for absolute paths is prepended in the first iteration
    for (qsizetype i = 0; i < parts.size(); ++i) {
        const QString &part = parts.at(i);
        cur = cur.isEmpty()
                  ? (absolute ? QLatin1Char('/') + part : part)
                  : cur + QLatin1Char('/') + part;
        const QByteArray b = QFile::encodeName(cur);
        struct stat st{};
        const bool isLeaf = i == parts.size() - 1;
        const int rc = isLeaf ? ::lstat(b.constData(), &st)
                              : ::stat(b.constData(), &st);
        if (rc == 0) {
            if (!S_ISDIR(st.st_mode)) return false;  // file (or symlink leaf) blocks us
            continue;                                 // pre-existing dir: leave
        }
        if (errno != ENOENT) return false;
        // Lost a create race? EEXIST is benign — re-confirm it's a dir below.
        if (::mkdir(b.constData(), 0700) != 0 && errno != EEXIST) return false;
        if (::lstat(b.constData(), &st) != 0) return false;
        if (!S_ISDIR(st.st_mode)) return false;
    }

    // Force the leaf to 0700 — it holds our private data (ANTS-1801).
    const QByteArray leaf = QFile::encodeName(clean);
    return ::chmod(leaf.constData(), 0700) == 0;
}
