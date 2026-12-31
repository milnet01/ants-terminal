// Finds what is worth a closer look in a change: removed tests, code changed
// without tests, large deletions and files a specification names.

#pragma once

#include <QByteArray>
#include <QHash>
#include <QStringList>

namespace diffrisks {

struct File {
    QString path;
    QString oldPath;
    QChar status;
    int added = 0;
    int removed = 0;
    int testsLost = 0;
    bool complete = false;  // a following header proves the patch was kept whole
};

// Join short status (including untracked files) with the displayed HEAD patch.
QList<File> changedFiles(const QString &status, const QByteArray &patch);

// One row per path, in review order. An empty path applies to the whole change.
struct Mark {
    QString path;
    QString text;
    bool operator==(const Mark &) const = default;
};

QList<Mark> marks(const QList<File> &files, const QStringList &testRoots,
                  const QStringList &sourceRoots, const QHash<QString, QStringList> &guards,
                  bool cut);

}  // namespace diffrisks
