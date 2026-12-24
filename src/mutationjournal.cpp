// ANTS-5096 — see mutationjournal.h.
#include "mutationjournal.h"

#include "processgroup.h"
#include "secureio.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStandardPaths>


namespace {

QByteArray sha256Hex(const QByteArray &bytes) {
    return QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex();
}

QString journalPath(const QString &dir, const QString &path) {
    return QDir(dir).filePath(QString::fromLatin1(sha256Hex(path.toUtf8())) +
                              QStringLiteral(".json"));
}

// ANTS-6975 — a crash between write()'s open and its rename leaves
// journalPath() + ".tmp". Only that exact name, as a plain file directly in
// `dir`, is ours to delete. A live write holds its temp for milliseconds, so
// one a minute old is a crash's; deleting a slow live one only makes that
// write() fail, and its mutant is then never written.
void removeStaleTemps(const QString &dir) {
    static const QRegularExpression ours(QRegularExpression::anchoredPattern(
        QStringLiteral("[0-9a-f]{64}\\.json\\.tmp")));
    const QDateTime cutoff = QDateTime::currentDateTime().addSecs(-60);
    const QFileInfoList temps = QDir(dir).entryInfoList(
        {QStringLiteral("*.json.tmp")}, QDir::Files | QDir::NoSymLinks);
    for (const QFileInfo &fi : temps) {
        if (ours.match(fi.fileName()).hasMatch() && fi.lastModified() < cutoff)
            QFile::remove(fi.filePath());
    }
}

// The lock on the journal at `jp`. Never stale by age, since a batch runs for
// many minutes; a dead holder's lock is still taken over.
std::shared_ptr<QLockFile> lockJournal(const QString &jp, bool *held) {
    auto lock = std::make_shared<QLockFile>(jp + QLatin1String(".lock"));
    lock->setStaleLockTime(0);
    const bool locked = lock->tryLock(0);
    if (held) *held = !locked && lock->error() == QLockFile::LockFailedError;
    return locked ? lock : nullptr;
}

}  // namespace

std::shared_ptr<QLockFile> MutationJournal::claim(const QString &dir, const QString &path,
                                                  bool *held) {
    QDir().mkpath(dir);
    return lockJournal(journalPath(dir, path), held);
}

bool MutationJournal::exists(const QString &dir, const QString &path) {
    return QFileInfo::exists(journalPath(dir, path));
}

void MutationJournal::dropBytecode(const QString &path) {
    const QFileInfo fi(path);
    if (fi.suffix() != QLatin1String("py")) return;
    const QDir cache(fi.dir().filePath(QStringLiteral("__pycache__")));
    const QString prefix = fi.completeBaseName() + QLatin1Char('.');
    for (const QString &name : cache.entryList({QStringLiteral("*.pyc")}, QDir::Files)) {
        if (name.startsWith(prefix)) QFile::remove(cache.filePath(name));
    }
}

QString MutationJournal::defaultDir() {
    return QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) +
           QStringLiteral("/ants-terminal/mutation-journal");
}

bool MutationJournal::write(const QString &dir, const QString &path,
                            const QByteArray &original, const QByteArray &mutant) {
    if (!QDir().mkpath(dir)) return false;
    QJsonObject o;
    o[QStringLiteral("path")]          = path;
    o[QStringLiteral("original")]      = QString::fromLatin1(original.toBase64());
    o[QStringLiteral("mutant_sha256")] = QString::fromLatin1(sha256Hex(mutant));
    o[QStringLiteral("pid")]           = QCoreApplication::applicationPid();
    const QByteArray body = QJsonDocument(o).toJson(QJsonDocument::Compact);
    // It holds a copy of a source file, so only the owner reads it. The temp
    // name ends in .tmp, so recover()'s *.json glob never reads a torn one.
    const QString jp = journalPath(dir, path);
    return writeFileAtomicOwnerOnly(jp, jp + QLatin1String(".tmp"), body,
                                    "mutation journal", TempPerms::Refuse);
}

void MutationJournal::clear(const QString &dir, const QString &path) {
    QFile::remove(journalPath(dir, path));
}

QList<MutationJournal::Recovered> MutationJournal::recover(const QString &dir) {
    QList<Recovered> out;
    removeStaleTemps(dir);
    const QStringList names =
        QDir(dir).entryList({QStringLiteral("*.json")}, QDir::Files);
    for (const QString &name : names) {
        const QString jp = QDir(dir).filePath(name);
        const auto lock = lockJournal(jp, nullptr);
        if (!lock) continue;
        QFile jf(jp);
        if (!jf.open(QIODevice::ReadOnly)) continue;
        const QJsonObject o = QJsonDocument::fromJson(jf.readAll()).object();
        jf.close();
        const qint64 pid = o.value(QStringLiteral("pid")).toInteger();
        if (pid != QCoreApplication::applicationPid() && ProcessGroup::pidAlive(pid)) continue;

        const QString path = o.value(QStringLiteral("path")).toString();
        const QByteArray original = QByteArray::fromBase64(
            o.value(QStringLiteral("original")).toString().toLatin1());
        const QByteArray mutantSha =
            o.value(QStringLiteral("mutant_sha256")).toString().toLatin1();
        if (path.isEmpty()) {   // unreadable journal: nothing it can restore
            QFile::remove(jp);
            continue;
        }

        Recovered r{path, QString()};
        QFile cur(path);
        if (!cur.open(QIODevice::ReadOnly)) {
            // Only a file that is really gone is missing; one that exists but
            // will not open (EACCES, EMFILE, EIO) keeps its journal.
            r.outcome = QFileInfo::exists(path) ? QStringLiteral("restore_failed")
                                                : QStringLiteral("left_missing");
        } else {
            const QByteArray now = cur.readAll();
            cur.close();
            if (now == original) {
                dropBytecode(path);
                QFile::remove(jp);   // already back: the restore ran
                continue;
            }
            if (sha256Hex(now) != mutantSha) {
                r.outcome = QStringLiteral("left_edited");
            } else {
                QSaveFile w(path);
                const bool ok = w.open(QIODevice::WriteOnly) &&
                                w.write(original) == original.size() && w.commit();
                if (ok) dropBytecode(path);
                r.outcome = ok ? QStringLiteral("restored")
                               : QStringLiteral("restore_failed");
            }
        }
        if (r.outcome != QLatin1String("restore_failed")) QFile::remove(jp);
        out.append(r);
    }
    return out;
}
