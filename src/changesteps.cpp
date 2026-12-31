#include "changesteps.h"

#include <QFile>
#include <QHash>
#include <QMap>

#include <algorithm>
#include <sys/stat.h>

namespace changesteps {

File onDisk(const QString &canonicalRoot, const QString &path) {
    File file{path, {}, 0};
    const QString absolute = canonicalRoot + QLatin1Char('/') + path;
    struct stat st;
    if (::lstat(QFile::encodeName(absolute).constData(), &st) != 0) return file;
    file.canonical = absolute;
    // `mv` keeps the time a file was written, not the time its status changed.
    for (const struct timespec &t : {st.st_mtim, st.st_ctim})
        file.modifiedMs = std::max(file.modifiedMs, 1000 * qint64(t.tv_sec) + t.tv_nsec / 1000000);
    return file;
}

QList<Group> group(const QString &canonicalRoot, const QList<SessionDigest::Step> &steps,
                   const QList<File> &files) {
    using SessionDigest::Call;
    struct Claim {
        qsizetype newest = -1, oldest = -1;
        Call::Kind kind = Call::Edit;
        int earlier = 0;
    };
    QHash<QString, Claim> claims;
    QMultiMap<qint64, QString> times;
    const auto prefix = canonicalRoot.endsWith('/') ? canonicalRoot : canonicalRoot + '/';
    for (const auto &file : files) {
        if (canonicalRoot.isEmpty() || !file.canonical.startsWith(prefix)) continue;
        claims.insert(file.canonical, Claim{});
        if (file.modifiedMs > 0) times.insert(file.modifiedMs, file.canonical);
    }

    // Only the last modification has a time on disk. Older steps need explicit edits.
    constexpr qint64 slackMs = 1000;
    for (auto i = steps.size(); i-- > 0;) {
        const auto claim = [&](const QString &path, Call::Kind kind) {
            auto it = claims.find(path);
            if (it == claims.end()) return;
            if (it->newest == i && kind == Call::Edit) it->kind = kind;
            if (it->oldest == i) return;
            if (it->newest == -1) {
                it->newest = i;
                it->kind = kind;
            } else if (kind == Call::Edit) {
                ++it->earlier;
            } else return;
            it->oldest = i;
        };
        const auto &calls = steps.at(i).calls;
        for (auto it = calls.crbegin(); it != calls.crend(); ++it) {
            if (it->kind == Call::Edit) {
                if (!it->failed) claim(it->path, Call::Edit);
            } else if (it->startedMs > 0 && it->endedMs >= it->startedMs) {
                auto time = times.lowerBound(it->startedMs - slackMs);
                while (time != times.end() && time.key() <= it->endedMs + slackMs) {
                    claim(time.value(), it->kind);
                    time = times.erase(time);
                }
            }
        }
    }

    QList<Group> groups(steps.size() + 1);
    for (const auto &file : files) {
        const auto claim = claims.value(file.canonical);
        auto &group = groups[steps.size() - 1 - claim.newest];
        if (claim.newest >= 0 && group.files.isEmpty()) {
            const auto &step = steps.at(claim.newest);
            group.prompt = step.prompt;
            group.startedMs = step.startedMs;
        }
        group.files.append({file.path, claim.kind, claim.earlier});
    }
    groups.removeIf([](const auto &group) { return group.files.isEmpty(); });
    return groups;
}

}  // namespace changesteps
