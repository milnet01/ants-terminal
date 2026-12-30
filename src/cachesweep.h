// Removes cache files nothing has written for a while. The file names hash the
// project's folder, so a moved or deleted project leaves its files behind
// (docs/standards/mcp-caches.md, "Orphan").
#pragma once

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QStandardPaths>
#include <QString>
#include <QStringList>

namespace CacheSweep {

// Removes the files in `folder` last written more than `maxAgeSec` ago: by default
// *.json, and the temporaries a killed QSaveFile left beside them. A *.lock
// stays: a process can hold it.
inline void removeOlderThan(const QString &folder, qint64 maxAgeSec,
                            const QStringList &names = {QStringLiteral("*.json"), QStringLiteral("*.json.*")}) {
    const QDateTime now = QDateTime::currentDateTimeUtc();
    const QFileInfoList entries = QDir(folder).entryInfoList(names, QDir::Files);
    for (const QFileInfo &fi : entries)
        if (fi.suffix() != QLatin1String("lock")
            && fi.lastModified().toUTC().secsTo(now) > maxAgeSec)
            QFile::remove(fi.absoluteFilePath());
}

// ANTS-5635 — the per-project caches that are rebuilt when missing. Not
// mcp-state: session_memory keeps notes there that nothing can rebuild.
inline void sweepDerivedProjectCaches() {
    constexpr qint64 kMaxAgeSec = 30 * 24 * 60 * 60;
    const QString base = QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation)
                       + QStringLiteral("/ants-terminal/");
    for (const char *folder : {"codebase-index", "docs-index", "ci-report"})
        removeOlderThan(base + QLatin1String(folder), kMaxAgeSec);
}

}  // namespace CacheSweep
