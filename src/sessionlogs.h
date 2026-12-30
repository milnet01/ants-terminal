// Session Logging's folder, and the sweep that deletes old logs (ANTS-5636).
#pragma once

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QStandardPaths>
#include <QString>

#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

namespace SessionLogs {

inline QString folder() {
    return QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation)
         + QStringLiteral("/ants-terminal/logs");
}

// Marks an open log as in use until it is closed, so no sweep deletes it, in
// this window or another running copy of Ants.
inline void hold(const QFile &log) {
    ::flock(log.handle(), LOCK_SH | LOCK_NB);
}

// Deletes the logs last written more than `days` days ago, except one still in
// use, and says how many went. 0 days keeps them all.
inline int removeOlderThan(int days, const QString &logFolder = folder()) {
    if (days <= 0) return 0;
    const QDateTime oldest = QDateTime::currentDateTimeUtc().addDays(-days);
    int removed = 0;
    const QFileInfoList logs = QDir(logFolder).entryInfoList(
        {QStringLiteral("session_*.log")},
        QDir::Files | QDir::Hidden | QDir::NoSymLinks | QDir::CaseSensitive);
    for (const QFileInfo &log : logs) {
        if (log.lastModified().toUTC() >= oldest) continue;
        const int fd = ::open(QFile::encodeName(log.absoluteFilePath()).constData(),
                              O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
        if (fd < 0) continue;
        if (::flock(fd, LOCK_EX | LOCK_NB) == 0 && QFile::remove(log.absoluteFilePath())) ++removed;
        ::close(fd);
    }
    return removed;
}

}  // namespace SessionLogs
