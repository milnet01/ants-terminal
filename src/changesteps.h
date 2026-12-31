// Groups the files in Review Changes by the prompt that last changed them.
#pragma once

#include "sessiondigest.h"

namespace changesteps {

struct File {
    QString path;       // as reported by Git
    QString canonical;  // absolute, empty if missing
    qint64 modifiedMs = 0;
};

// The file at `path` under a root without links in it. A link stands for itself.
// Its time is when it was last written, moved or given other permissions.
File onDisk(const QString &canonicalRoot, const QString &path);

struct Entry {
    QString path;
    SessionDigest::Call::Kind kind = SessionDigest::Call::Edit;
    int earlier = 0;
    bool operator==(const Entry &) const = default;
};

struct Group {
    QString prompt;  // empty for unclaimed files
    qint64 startedMs = 0;
    QList<Entry> files;
    bool operator==(const Group &) const = default;
};

// Steps arrive oldest first. Return nonempty groups newest first, then leftovers.
QList<Group> group(const QString &canonicalRoot, const QList<SessionDigest::Step> &steps,
                   const QList<File> &files);

}  // namespace changesteps
