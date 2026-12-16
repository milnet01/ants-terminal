#include "debuglog.h"

#include "configbackup.h"  // ConfigWriteLock
#include "secretredact.h"
#include "secureio.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QStandardPaths>
#include <QTextStream>

#include <chrono>

#include <sys/stat.h>
#include <sys/types.h>

namespace {
// ANTS-1170: cap on-disk debug log size. When open() finds an existing
// log larger than this, or a write leaves the open log larger than this
// (ANTS-5110), it's renamed to debug.log.1 (replacing any prior .1) before
// a new log is opened. One generation is enough
// for typical "I just hit the bug, let me grab the log" workflows
// without growing unboundedly across forgotten ANTS_DEBUG=all sessions.
constexpr qint64 kMaxLogBytes = qint64(10) * 1024 * 1024;

// The path the open log was opened at. ANTS-5110 — another instance's
// rotation renames that file to debug.log.1 under us; write() sees the path
// no longer names our fd and reopens, so we never append to (and later
// delete) a generation that has been rotated away.
QByteArray g_openPath;

// ANTS-6632 — set when a write's rotation, with the lock held, left the log
// still over the cap.
// File logging then stays off until clear(), so a write does not reopen the
// file every time.
bool g_rotationFailed = false;

// ANTS-7018 — set when the last open left the rotation to another instance
// because debug.log.lock stayed held past the wait. That is not a failed
// rotation: logging stays on, and a write tries again only after
// kRotationRetry, so a hung holder costs one lock wait per interval.
bool g_rotationLockBusy = false;
constexpr auto kRotationRetry = std::chrono::seconds(10);
std::chrono::steady_clock::time_point g_rotationRetryAt;

bool fdStillAtPath(int fd, const QByteArray &path) {
    struct stat atFd{};
    struct stat atPath{};
    if (fd < 0 || ::fstat(fd, &atFd) != 0) return false;
    if (::stat(path.constData(), &atPath) != 0) return false;
    return atFd.st_dev == atPath.st_dev && atFd.st_ino == atPath.st_ino;
}
} // namespace

std::mutex DebugLog::s_mutex;
QFile DebugLog::s_file;
std::atomic<quint32> DebugLog::s_active{0};
bool DebugLog::s_alsoStderr = false;

static const struct {
    DebugLog::Category cat;
    const char *name;
} kCategoryTable[] = {
    {DebugLog::Paint,    "paint"},
    {DebugLog::Events,   "events"},
    {DebugLog::Input,    "input"},
    {DebugLog::Pty,      "pty"},
    {DebugLog::Vt,       "vt"},
    {DebugLog::Render,   "render"},
    {DebugLog::Plugins,  "plugins"},
    {DebugLog::Network,  "network"},
    {DebugLog::Config,   "config"},
    {DebugLog::Audit,    "audit"},
    {DebugLog::Claude,   "claude"},
    {DebugLog::Signals,  "signals"},
    {DebugLog::Shell,    "shell"},
    {DebugLog::Session,  "session"},
    {DebugLog::Perf,        "perf"},
    {DebugLog::Scrollback,  "scrollback"},
    {DebugLog::AutoSwitch,  "autoswitch"},
};

quint32 DebugLog::parseCategories(const QString &spec) {
    quint32 mask = 0;
    if (spec.isEmpty()) return mask;
    // Accept numeric (legacy: ANTS_DEBUG=1 means paint) and named.
    bool numOk = false;
    int numeric = spec.toInt(&numOk);
    if (numOk) {
        if (numeric == 1) return Paint;
        if (numeric >= 2) return Paint | Events;
        return 0;
    }
    const QStringList tokens = spec.split(',', Qt::SkipEmptyParts);
    for (const QString &tRaw : tokens) {
        QString t = tRaw.trimmed().toLower();
        if (t == "all") return All;
        if (t == "none" || t == "off") return 0;
        Category c = categoryFor(t);
        if (c != None) mask |= c;
    }
    return mask;
}

quint32 DebugLog::active() { return s_active.load(std::memory_order_relaxed); }

void DebugLog::openLogFileLocked() {
    if (s_active == 0 || s_file.isOpen() || g_rotationFailed) return;
    const QString path = logFilePath();
    QDir().mkpath(QFileInfo(path).absolutePath());
    // ANTS-1170: rotate when the existing log exceeds the cap, so a
    // forgotten ANTS_DEBUG=all session can't write secrets
    // indefinitely. Single-generation rotation: debug.log → .log.1
    // (replacing any prior .1).
    // Under debug.log.lock, and checked again once held: two instances
    // crossing the cap together would otherwise both rotate, the second
    // deleting the generation the first had just rotated out. One that
    // cannot take the lock leaves the rotation to its holder.
    g_rotationLockBusy = false;
    if (QFileInfo(path).size() > kMaxLogBytes) {
        const ConfigWriteLock lock(path, ConfigWriteLock::kGuiTimeoutMs);
        g_rotationLockBusy = lock.busy();
        if (lock.acquired() && QFileInfo(path).size() > kMaxLogBytes) {
            const QString rotated = path + QStringLiteral(".1");
            QFile::remove(rotated);
            QFile::rename(path, rotated);
        }
    }
    s_file.setFileName(path);
    // ANTS-1142 — created 0600, so there is no window between create and
    // the setOwnerOnlyPerms calls below. ANTS-5110 — by open(2)'s mode
    // argument rather than umask(0077): the umask is process-wide, so files
    // other threads created while it was set took the wrong mode.
    // Append — don't truncate; user can clear() on demand.
    g_openPath = path.toLocal8Bit();
    const int fd = ::open(g_openPath.constData(),
                          O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
    if (fd < 0 || !s_file.open(fd, QIODevice::WriteOnly | QIODevice::Append
                                       | QIODevice::Text,
                               QFileDevice::AutoCloseHandle)) {
        if (fd >= 0) ::close(fd);
        fprintf(stderr, "DebugLog: could not open %s\n", qPrintable(path));
    }
    // Owner-only. The log can contain PTY output (keystrokes),
    // network responses (API bodies), and HMAC material from
    // OSC 133 forgery detection. Apply both via the open fd
    // and via path — the fd-level call covers the just-opened
    // descriptor; the path-level call covers the on-disk inode
    // in case append reused a pre-existing file that a prior
    // (pre-fix) run left at the process umask.
    // ANTS-5151 — a log that cannot be made private is not written. stderr
    // is the only place to say so: this is the log.
    if (s_file.isOpen()
        && (!setOwnerOnlyPerms(s_file) || !setOwnerOnlyPerms(path))) {
        fprintf(stderr, "DebugLog: could not make %s owner-only — debug "
                        "logging is off\n", qPrintable(path));
        s_file.close();
    }
    if (s_file.isOpen()) {
        const QString header = QStringLiteral(
            "\n=== debug log opened at %1 (pid %2, categories=0x%3) ===\n")
            .arg(QDateTime::currentDateTime().toString(Qt::ISODateWithMs))
            .arg(QCoreApplication::applicationPid())
            .arg(s_active.load(), 0, 16);
        s_file.write(header.toUtf8());
        s_file.flush();
    }
}

void DebugLog::setActive(quint32 mask) {
    std::lock_guard<std::mutex> lk(s_mutex);
    s_active = mask;
    // Mirror to stderr only when the env var kicked us on at startup
    // (so `2> file.log` still captures output). Runtime toggles from
    // the menu only write to the file — we don't want to spam stderr
    // on a user-initiated debug session.
    s_alsoStderr = qEnvironmentVariableIsSet("ANTS_DEBUG") && mask != 0;
    openLogFileLocked();
}

QString DebugLog::logFilePath() {
    const QString dir = QStandardPaths::writableLocation(
        QStandardPaths::GenericDataLocation) + "/ants-terminal";
    return dir + "/debug.log";
}

void DebugLog::clear() {
    std::lock_guard<std::mutex> lk(s_mutex);
    if (s_file.isOpen()) s_file.close();
    QFile::remove(logFilePath());
    QFile::remove(logFilePath() + QStringLiteral(".1"));
    g_rotationFailed = false;
    g_rotationRetryAt = {};
    // ANTS-1190 — reopen if categories remain active. Without this,
    // the menu's "Clear Log File" action permanently silences future
    // ANTS_LOG calls until the user toggles a category off-and-on
    // (which is the only other path that runs setActive). User repro
    // 2026-05-08: enabled VT/Claude/Perf, clicked Clear, ran Flask,
    // saw an empty log file (actually no file at all). Now we keep
    // the sink open so the next write lands on disk.
    openLogFileLocked();
}

void DebugLog::write(Category c, const QString &message) {
    // The enabled() check happens in the macro — by the time we're
    // here, we know the category is active or it's an ANTS_LOG_ALWAYS.
    // Still, guard against stray calls with no active bits.
    if (c != None && (active() & c) == 0) return;

    // ANTS-7378 — the line is built and scrubbed before the lock, which
    // then covers only the file work.
    const QByteArray line = QStringLiteral("[%1] %2  %3\n")
        .arg(QDateTime::currentDateTime().toString("yyyy-MM-ddTHH:mm:ss.zzz"))
        .arg(QString::asprintf("%-8s", nameFor(c)))
        .arg(escapeForLog(SecretRedact::scrub(message).text))
        .toUtf8();
    std::lock_guard<std::mutex> lk(s_mutex);

    if (s_file.isOpen() && !fdStillAtPath(s_file.handle(), g_openPath)) {
        s_file.close();
        openLogFileLocked();
    }
    if (s_file.isOpen()) {
        s_file.write(line);
        s_file.flush();
        // ANTS-5110 — the cap was checked only when the file opened, so a
        // long session with a category on grew debug.log without limit.
        // Reopening rotates the oversized file to debug.log.1.
        if (s_file.size() > kMaxLogBytes
            && std::chrono::steady_clock::now() >= g_rotationRetryAt) {
            s_file.close();
            openLogFileLocked();
            if (s_file.isOpen() && s_file.size() > kMaxLogBytes) {
                if (g_rotationLockBusy) {
                    g_rotationRetryAt =
                        std::chrono::steady_clock::now() + kRotationRetry;
                } else {
                    s_file.close();
                    g_rotationFailed = true;
                    fprintf(stderr, "DebugLog: could not rotate %s — debug "
                                    "logging to the file is off until the "
                                    "log is cleared\n",
                            qPrintable(logFilePath()));
                }
            }
        }
    }
    // ANTS-5110 — with no category on there is no log file, and an
    // ANTS_LOG_ALWAYS line went nowhere; stderr is the sink left.
    if (s_alsoStderr || (c == None && !s_file.isOpen())) {
        fwrite(line.constData(), 1, line.size(), stderr);
    }
}

QStringList DebugLog::categoryNames() {
    QStringList out;
    for (const auto &e : kCategoryTable) out << QString::fromLatin1(e.name);
    return out;
}

DebugLog::Category DebugLog::categoryFor(const QString &name) {
    for (const auto &e : kCategoryTable) {
        if (QString::fromLatin1(e.name) == name) return e.cat;
    }
    return None;
}

const char *DebugLog::nameFor(Category c) {
    if (c == None) return "info";
    for (const auto &e : kCategoryTable) {
        if (e.cat == c) return e.name;
    }
    return "?";
}

QString DebugLog::escapeForLog(const QString &s) {
    QString out;
    out.reserve(s.size());
    for (const QChar ch : s) {
        const char16_t u = ch.unicode();
        if (u == u'\\') {
            out += QStringLiteral("\\\\");
        } else if (u < 0x20 || (u >= 0x7F && u <= 0x9F)) {
            out += QStringLiteral("\\x%1").arg(int(u), 2, 16, QLatin1Char('0'));
        } else if (u == 0x2028 || u == 0x2029) {
            out += QStringLiteral("\\u%1").arg(int(u), 4, 16, QLatin1Char('0'));
        } else {
            out += ch;
        }
    }
    return out;
}
