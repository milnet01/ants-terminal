// Finds the specifications and decision records that name a project's files.

#pragma once

#include <QDateTime>
#include <QFile>
#include <QHash>
#include <QStringList>

#include <functional>

namespace SpecScan {

inline constexpr qint64 kMaxSpecFileBytes = 4LL * 1024 * 1024;
bool readSpecFile(QFile &file, QString &body);
QString decisionsDir();
QString id(const QString &fileName);

struct Counts {
    int specsScanned = 0;
    int phasesScanned = 0;
    int decisionsScanned = 0;
    int total() const { return specsScanned + phasesScanned + decisionsScanned; }
};

// The matches for one set of paths. No document bodies are kept.
struct Cache {
    struct Entry {
        QDateTime modified;
        qint64 size;
        QStringList hits;
    };
    QStringList terms;
    QHash<QString, Entry> files;
};

using Match = std::function<void(const QString &folder, const QString &fileName,
                                 const QString &body, const QStringList &hits)>;

// The first pass of invariant_check. With a cache, only hits are needed and
// the body can be empty. Pass a separate cache to each concurrent scan.
Counts scan(const QString &root, const QString &specsDir, const QStringList &terms,
            const Match &onMatch, Cache *cache = nullptr);

void forEachSpecFile(const QString &absDir, const QString &glob, bool skipDecisionsIndex,
                     const std::function<void(const QString &, const QString &)> &onFile);

}  // namespace SpecScan
