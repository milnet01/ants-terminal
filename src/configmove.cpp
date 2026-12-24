#include "configmove.h"

#include "config.h"
#include "secureio.h"          // ensurePrivateDir (0700)
#include "tokenusageengine.h"  // pidIsGone

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSet>
#include <QStandardPaths>
#include <QStringList>

#include <algorithm>
#include <utility>

namespace ConfigMove {
namespace {

constexpr qint64 kMaxRequestBytes = 4096;
constexpr int kNameRetries = 16;
// A .json.tmp this old was left by a writer that died before its rename.
constexpr int kStaleTmpSecs = 60;

QString format() { return QStringLiteral("ants-config-move/1"); }

// `path` is `dir` or a path under it. "/" holds every other absolute path.
bool isAtOrUnder(const QString &path, const QString &dir) {
    if (path == dir) return true;
    const QString prefix = dir.endsWith(QLatin1Char('/')) ? dir : dir + QLatin1Char('/');
    return path.startsWith(prefix);
}

// Either root at or under the other: a second apply would move keys again,
// so such a move is never queued or applied (§ 2.4).
bool nests(const QString &a, const QString &b) {
    return isAtOrUnder(a, b) || isAtOrUnder(b, a);
}

bool validPath(const QJsonValue &v) {
    if (!v.isString()) return false;
    const QString s = v.toString();
    return !s.isEmpty() && s.startsWith(QLatin1Char('/')) && !s.contains(QChar(0));
}

// § 2.4 — the request at `path`, or false when it fails a check.
bool readRequest(const QString &path, Request *out) {
    const QFileInfo fi(path);
    if (fi.isSymLink() || !fi.isFile() || fi.size() > kMaxRequestBytes) return false;
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return false;
    const QJsonObject o = QJsonDocument::fromJson(f.read(kMaxRequestBytes + 1)).object();
    if (o.size() != 3 || o.value(QStringLiteral("format")).toString() != format()
        || !validPath(o.value(QStringLiteral("from"))) || !validPath(o.value(QStringLiteral("to"))))
        return false;
    out->from = o.value(QStringLiteral("from")).toString();
    out->to   = o.value(QStringLiteral("to")).toString();
    return !nests(out->from, out->to);
}

// Token bucket merge (§ 2.3): sums lifetime and each month, keeps the earlier
// non-empty since and the later updated. Other fields come from `into`.
QJsonObject mergeBucket(QJsonObject into, const QJsonObject &from) {
    const auto num = [](const QJsonObject &o, const QString &k) {
        return static_cast<qint64>(o.value(k).toDouble(0));
    };
    const QString lifetime = QStringLiteral("lifetime");
    into[lifetime] = static_cast<double>(num(into, lifetime) + num(from, lifetime));
    QJsonObject monthly = into.value(QStringLiteral("monthly")).toObject();
    const QJsonObject add = from.value(QStringLiteral("monthly")).toObject();
    for (auto it = add.constBegin(); it != add.constEnd(); ++it)
        monthly[it.key()] = static_cast<double>(num(monthly, it.key())
                                                + static_cast<qint64>(it.value().toDouble(0)));
    into[QStringLiteral("monthly")] = monthly;
    const QString since = from.value(QStringLiteral("since")).toString();
    const QString ownSince = into.value(QStringLiteral("since")).toString();
    if (!since.isEmpty() && (ownSince.isEmpty() || since < ownSince))
        into[QStringLiteral("since")] = since;
    const QString updated = from.value(QStringLiteral("updated")).toString();
    if (updated > into.value(QStringLiteral("updated")).toString())
        into[QStringLiteral("updated")] = updated;
    return into;
}

}  // namespace

QString requestDir() {
    return QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation)
           + QStringLiteral("/ants-terminal/config-moves");
}

bool queue(const QString &dir, const QString &from, const QString &to, QString *error) {
    if (nests(from, to)) {
        *error = QStringLiteral("the old and new roots are inside one another, so the "
                                "saved state stays under the old root");
        return false;
    }
    if (!ensurePrivateDir(dir)) {
        *error = QStringLiteral("could not create %1 at mode 0700").arg(dir);
        return false;
    }
    const QByteArray body = QJsonDocument(QJsonObject{{QStringLiteral("format"), format()},
                                                      {QStringLiteral("from"), from},
                                                      {QStringLiteral("to"), to}})
                                .toJson(QJsonDocument::Compact);
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    const qint64 pid = QCoreApplication::applicationPid();
    // NewOnly on the .tmp and a rename that never overwrites: a name taken by
    // another writer moves on to the next millisecond.
    for (int i = 0; i < kNameRetries; ++i) {
        const QString stem = QDir(dir).filePath(QStringLiteral("%1-%2").arg(now + i).arg(pid));
        const QString tmp = stem + QStringLiteral(".json.tmp");
        QFile f(tmp);
        if (!f.open(QIODevice::WriteOnly | QIODevice::NewOnly)) {
            if (QFile::exists(tmp)) continue;   // taken: try the next millisecond
            *error = QStringLiteral("could not create %1: %2").arg(tmp, f.errorString());
            return false;
        }
        const bool written = f.write(body) == body.size() && f.flush();
        f.close();
        if (written && QFile::rename(tmp, stem + QStringLiteral(".json"))) return true;
        QFile::remove(tmp);
        if (!written) {
            *error = QStringLiteral("could not write %1").arg(tmp);
            return false;
        }
    }
    *error = QStringLiteral("no free request name in %1").arg(dir);
    return false;
}

QString movedKey(const QString &key, const QString &from, const QString &to) {
    if (!isAtOrUnder(key, from)) return QString();
    return to + key.mid(from.size());
}

bool apply(Maps &maps, const QString &from, const QString &to) {
    bool changed = false;
    const QStringList tokenKeys = maps.tokensByProject.keys();
    for (const QString &key : tokenKeys) {
        const QString target = movedKey(key, from, to);
        if (target.isNull()) continue;
        const QJsonObject moving = maps.tokensByProject.take(key).toObject();
        maps.tokensByProject[target] = maps.tokensByProject.contains(target)
            ? mergeBucket(maps.tokensByProject.value(target).toObject(), moving)
            : moving;
        changed = true;
    }
    const QStringList viewKeys = maps.roadmapViewState.keys();
    for (const QString &key : viewKeys) {
        const QString target = movedKey(key, from, to);
        if (target.isNull()) continue;
        // The moved entry wins: it is the moved project's own state.
        maps.roadmapViewState[target] = maps.roadmapViewState.take(key);
        changed = true;
    }
    return changed;
}

namespace {

// The claim files this process made.
QSet<QString> &madeClaims() {
    static QSet<QString> made;
    return made;
}

}  // namespace

QList<Request> claim(const QString &dir, qint64 ownPid) {
    static const QRegularExpression rx(
        QStringLiteral("^(([0-9]+)-([0-9]+))\\.(json|claimed-([0-9]+))$"));
    struct Found { qint64 ms, pid; QString stem, name; };
    QList<Found> found;
    const QDir d(dir);
    const QStringList names = d.entryList(QDir::Files | QDir::System | QDir::Hidden);
    const QDateTime now = QDateTime::currentDateTime();
    for (const QString &name : names) {
        if (name.endsWith(QLatin1String(".json.tmp"))) {
            if (QFileInfo(d.filePath(name)).lastModified().secsTo(now) > kStaleTmpSecs)
                QFile::remove(d.filePath(name));
            continue;
        }
        const auto m = rx.match(name);
        if (!m.hasMatch()) continue;
        if (m.capturedLength(5) > 0) {   // a claim: adopt only a dead claimer's
            const qint64 claimer = m.captured(5).toLongLong();
            // Under this process's pid: its own claim, or a crashed one's
            // that had the same pid.
            if (claimer == ownPid ? madeClaims().contains(d.filePath(name))
                                  : !TokenUsageEngine::pidIsGone(claimer))
                continue;
        }
        found.append({m.captured(2).toLongLong(), m.captured(3).toLongLong(),
                      m.captured(1), name});
    }
    std::sort(found.begin(), found.end(), [](const Found &a, const Found &b) {
        return std::pair(a.ms, a.pid) < std::pair(b.ms, b.pid);
    });

    QList<Request> out;
    for (const Found &f : std::as_const(found)) {
        const QString claimed = d.filePath(f.stem + QStringLiteral(".claimed-%1").arg(ownPid));
        // An adopted claim can already carry this pid's name.
        if (d.filePath(f.name) != claimed && !QFile::rename(d.filePath(f.name), claimed))
            continue;   // claimed elsewhere
        madeClaims().insert(claimed);
        Request r;
        if (!readRequest(claimed, &r)) {
            qWarning("config move: deleting invalid request %s", qUtf8Printable(f.name));
            QFile::remove(claimed);
            continue;
        }
        r.claimedPath = claimed;
        out.append(r);
    }
    return out;
}

void settle(const QList<Request> &claimed, bool saved) {
    if (!saved) return;   // kept as .claimed-<pid>, adopted once this process exits
    for (const Request &r : claimed) QFile::remove(r.claimedPath);
}

bool applyToConfig(Config &config, const QString &from, const QString &to) {
    Maps maps{config.claudeTokensSavedByProject(), config.roadmapViewStates()};
    if (!apply(maps, from, to)) return false;
    if (maps.tokensByProject != config.claudeTokensSavedByProject())
        config.setClaudeTokensSavedByProject(maps.tokensByProject);
    if (maps.roadmapViewState != config.roadmapViewStates())
        config.setRoadmapViewStates(maps.roadmapViewState);
    return true;
}

}  // namespace ConfigMove
