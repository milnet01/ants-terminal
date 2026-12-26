#include "roadmapfoldin.h"

#include "gitrepo.h"         // ANTS-4907 — linkedMainCheckout
#include "projectsettings.h"
#include "roadmapclock.h"
#include "roadmapindex.h"    // ANTS-6353 — buildIndex(), versionOfTitle()
#include "roadmapmigrate.h"
#include "roadmapmigrateload.h"
#include "roadmapmigrateverb.h"  // INV-1 — every production planFrom() is there
#include "roadmapparse.h"    // ANTS-5638 — isIdPrefix(), the prefix grammar
#include "roadmaprender.h"
#include "roadmapsource.h"   // ANTS-5087 — the migrated-project dispatch
#include "roadmapstore.h"
#include "roadmapwrite.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QSaveFile>
#include <QScopeGuard>
#include <QString>
#include <QStringList>
#include <QThread>

#include <algorithm>
#include <cerrno>
#include <limits>
#include <utility>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

namespace RoadmapFoldIn {

namespace testing {
void (*beforeStaleLockRename)(const QString &lockPath) = nullptr;
bool forceStoreFloorFail = false;
}  // namespace testing

namespace {

// The roadmap's path relative to the project: the .ants/project.json `roadmap`
// override where it names a file, as roadmap_log's findRoadmapUnder() reads it,
// else ROADMAP.md. RoadmapWrite::commitAndRender() requires its caller to
// resolve the override (roadmapwrite.h), and this is the fold-in's resolution.
QString roadmapRelPath(const QString &projectPath) {
    const QString canon = QFileInfo(projectPath).canonicalFilePath();
    if (!canon.isEmpty()) {
        if (const auto rm = ProjectSettings::load(canon).roadmap) {
            if (QFileInfo(QDir(canon).filePath(*rm)).isFile())
                return QDir::cleanPath(*rm);
        }
    }
    return QStringLiteral("ROADMAP.md");
}

QString roadmapPath(const QString &projectPath) {
    return QDir(projectPath).filePath(roadmapRelPath(projectPath));
}

// ANTS-1342: returns true iff resolving counterPath_ (or, if it doesn't
// yet exist, its parent dir) stays inside projectPath's canonical
// form. Catches:
//   - .roadmap-counter is itself a symlink pointing outside the project
//   - the project root or any path component is a symlink to a
//     directory shared with another project (the 2026-05-14 ME-3
//     scenario where two projects collide on a shared counter)
bool counterStaysInProject(const QString &projectPath,
                           const QString &counterPath_) {
    const QString canonProject =
        QFileInfo(projectPath).canonicalFilePath();
    if (canonProject.isEmpty()) return false;

    QString canonCounter = QFileInfo(counterPath_).canonicalFilePath();
    if (canonCounter.isEmpty()) {
        // File doesn't exist yet — canonicalise its parent dir and
        // synthesise the canonical form it WOULD take.
        QFileInfo cfi(counterPath_);
        const QString parentCanon =
            QFileInfo(cfi.absolutePath()).canonicalFilePath();
        if (parentCanon.isEmpty()) return false;
        // FS-root edge case: if parentCanon == "/", direct
        // concatenation yields "//.roadmap-counter". Strip trailing
        // slash before the join.
        const QString joinable = parentCanon.endsWith(QChar('/'))
            ? parentCanon.left(parentCanon.size() - 1)
            : parentCanon;
        canonCounter = joinable + QChar('/') + cfi.fileName();
    }
    return canonCounter == counterPathIn(canonProject);
}

// ANTS-1342 sibling: same guard for the roadmap file. The file MUST exist
// (insertBlock is meaningless on a non-existent roadmap), so the
// "doesn't exist yet" branch above doesn't apply here.
bool roadmapStaysInProject(const QString &projectPath,
                           const QString &roadmapPath_) {
    const QString canonProject =
        QFileInfo(projectPath).canonicalFilePath();
    if (canonProject.isEmpty()) return false;
    const QString canon = QFileInfo(roadmapPath_).canonicalFilePath();
    if (canon.isEmpty()) return false;
    return canon == canonProject + QLatin1Char('/') + roadmapRelPath(projectPath);
}

// ANTS-5087 — how many times a SYSTEMICALLY failing flock is retried,
// against the 100 a contention wait gets. See lockExclusive below for
// why the two budgets differ.
constexpr int kSystemicAttempts = 3;

// The lock polls every 50 ms. kLockAttempts is the 5 s budget a headless
// caller waits; ANTS-5102 — kInteractiveLockAttempts is ~1 s, for a caller on
// the GUI thread, which then reports the roadmap busy instead of freezing.
constexpr int kLockAttempts            = 100;
constexpr int kInteractiveLockAttempts = 20;

// Acquire ::flock(LOCK_EX|LOCK_NB) on `path`, polling 50 ms × `attempts`
// (5 s at the default). Returns the open fd on success, -1 on timeout / open
// failure. Caller MUST close + flock(LOCK_UN).
//
// On flock() systemic failure (errno ∈ {ENOLCK, EBADF, EINVAL,
// ENOSYS}) — typically observed on networked filesystems or some FUSE
// drivers — we sleep + retry, since the next attempt may still succeed;
// only "filesystem cannot support flock at all" should fall through to
// the rename-based fallback. We distinguish that case via the
// static-out parameter `*flockBroken`, set true when EVERY attempt
// failed with one of the systemic codes.
//
// ANTS-5087 — but a systemic failure gets kSystemicAttempts, not the
// whole contention budget. errno there is describing the FILESYSTEM and
// not a competitor, so polling it 100 times says nothing a few attempts
// did not: ENOLCK (the kernel's lock table is full) is the one code that
// can clear on its own, and the rest are properties of the mount. The
// full 5 s was spent before the fallback could even be tried, twice per
// fold-in — allocateIds and insertBlock each take this lock (ANTS-1742)
// — and on the GUI thread, since AuditDialog and ReviewDialogBase call
// allocateIds directly. A wait mixed with ANY contention errno keeps the
// full budget: once a competitor is real, this is an ordinary lock wait.
int lockExclusive(const QString &path, bool *flockBroken = nullptr,
                  int attempts = kLockAttempts) {
    const QByteArray utf8 = path.toUtf8();
    // ANTS-6460 — O_NOFOLLOW: counterStaysInProject ran before this open, so
    // a symlink swapped in since is refused here rather than followed.
    int fd = ::open(utf8.constData(), O_RDWR | O_CREAT | O_NOFOLLOW, 0644);
    if (fd < 0) return -1;
    bool everSystemic = false;
    bool everContention = false;
    int systemicAttempts = 0;
    for (int attempt = 0; attempt < attempts; ++attempt) {
        if (::flock(fd, LOCK_EX | LOCK_NB) == 0) {
            if (flockBroken) *flockBroken = false;
            return fd;
        }
        const int err = errno;
        if (err == EWOULDBLOCK || err == EAGAIN || err == EINTR) {
            everContention = true;
        } else {
            // Every other errno is systemic — the named four
            // (ENOLCK, EBADF, EINVAL, ENOSYS) and anything unforeseen,
            // which was already treated the same way.
            everSystemic = true;
            ++systemicAttempts;
            // No sleep before giving up — the two the loop already took
            // between these attempts are the retry; a third buys nothing.
            if (!everContention && systemicAttempts >= kSystemicAttempts)
                break;
        }
        QThread::msleep(50);
    }
    ::close(fd);
    // If only systemic errors fired, fallback can try rename-locking.
    if (flockBroken) *flockBroken = everSystemic && !everContention;
    return -1;
}

void unlockAndClose(int fd) {
    if (fd < 0) return;
    ::flock(fd, LOCK_UN);
    ::close(fd);
}

// ANTS-5087 — how old a rename lock must be before it is presumed abandoned.
//
// An AGE and not the owner's pid, although a pid is the more precise test. This
// fallback exists for NFS and FUSE, where the holder may be on ANOTHER HOST: a
// local kill(pid, 0) there asks about an unrelated process and answers
// confidently wrong in both directions. An age is the only fact both hosts
// agree on.
//
// Two orders of magnitude above any legitimate hold. The lock spans
// corpusHighWater's scan of a project's roadmap, changelog and archives, or
// insertBlock's read-modify-write — seconds at worst, on a slow mount.
constexpr int kStaleLockSeconds = 120;

// A lock whose owner is gone. Before this, a process killed between acquire and
// release left `.roadmap-counter.lock` behind for good: every later fold-in on
// that project spent the full EEXIST budget and then refused, with no route
// back but deleting the file by hand. inspectCounter() reports the stale
// sibling, so the state was diagnosable and still not self-healing.
//
// RENAMED aside rather than unlinked: rename is atomic, so of two processes
// that both judge this lock stale exactly one moves it. ANTS-6482 — the age
// check and the rename are two steps, so the file moved may be a lock another
// process took in between. The aside name is this process's own, and the
// moved file's age is checked again (rename keeps its mtime); a fresh one is
// linked back, which refuses if yet another lock has appeared since.
bool isStale(const QString &path) {
    const QDateTime mtime = QFileInfo(path).lastModified();
    return mtime.isValid()
        && mtime.secsTo(QDateTime::currentDateTime()) >= kStaleLockSeconds;
}

bool stealStaleRenameLock(const QString &lockPath) {
    if (!QFileInfo::exists(lockPath) || !isStale(lockPath))
        return false;
    if (testing::beforeStaleLockRename) testing::beforeStaleLockRename(lockPath);
    const QString aside = lockPath + QStringLiteral(".stale.%1.%2")
        .arg(::getpid()).arg(QRandomGenerator::global()->generate(), 8, 16, QLatin1Char('0'));
    const QByteArray asideUtf8 = aside.toUtf8();
    if (::rename(lockPath.toUtf8().constData(), asideUtf8.constData()) != 0)
        return false;
    const bool stale = isStale(aside);
    // A failed link-back means another lock appeared since; that one stands.
    if (!stale && ::link(asideUtf8.constData(), lockPath.toUtf8().constData()) != 0) {}
    ::unlink(asideUtf8.constData());
    return stale;
}

// ANTS-1490 — O_CREAT|O_EXCL rename-based locking fallback. Used when
// flock() returns systemic errors on every retry (NFS, some FUSE
// filesystems, etc.). Creates `.roadmap-counter.lock` exclusively; the
// presence of the lock file is the lock. Same `attempts` budget as
// lockExclusive. Returns true on success; caller MUST call
// releaseRenameLock to remove the file.
bool acquireRenameLock(const QString &counterPath_,
                       int attempts = kLockAttempts) {
    const QString lockPath = counterPath_ + QStringLiteral(".lock");
    const QByteArray utf8 = lockPath.toUtf8();
    for (int attempt = 0; attempt < attempts; ++attempt) {
        const int fd = ::open(utf8.constData(),
                              O_WRONLY | O_CREAT | O_EXCL, 0644);
        if (fd >= 0) { ::close(fd); return true; }
        if (errno != EEXIST) return false;
        // ANTS-5087 — retry at once when the lock turned out to be abandoned,
        // rather than sleeping out a budget against a holder that no longer
        // exists. A live lock is left alone and waited on as before.
        if (stealStaleRenameLock(lockPath))
            continue;
        QThread::msleep(50);
    }
    return false;
}

void releaseRenameLock(const QString &counterPath_) {
    const QString lockPath = counterPath_ + QStringLiteral(".lock");
    ::unlink(lockPath.toUtf8().constData());
}

// ANTS-1742 — exclusive-lock handle over `.roadmap-counter`. Both
// allocateIds and insertBlock take this so the two halves of a fold-in
// (ID allocation + ROADMAP.md read-modify-write) serialise against
// concurrent fold-ins on a single lock. Wraps lockExclusive() with the
// ANTS-1490 rename-lock fallback. `held()` is false on acquisition
// failure; the caller must releaseCounterLock() (held or not is a no-op).
struct CounterLock {
    int fd = -1;
    bool usingRenameLock = false;
    QString path;
    bool held() const { return fd >= 0; }
};

// ANTS-5102 — `busy`, when given, is set when the lock was not taken because
// another writer held it for the whole wait: the one failure a retry fixes.
CounterLock acquireCounterLock(const QString &counterPath_, LockWait wait,
                               bool *busy) {
    const int attempts = wait == LockWait::Interactive ? kInteractiveLockAttempts
                                                       : kLockAttempts;
    if (busy) *busy = false;
    CounterLock lk;
    lk.path = counterPath_;
    bool flockBroken = false;
    lk.fd = lockExclusive(counterPath_, &flockBroken, attempts);
    if (lk.fd < 0) {
        if (!flockBroken) {             // contention timeout → not held
            if (busy) *busy = true;
            return lk;
        }
        if (!acquireRenameLock(counterPath_, attempts)) {
            // A live rename lock is another writer too; an absent one that
            // could not be created is not, and stays a plain failure.
            if (busy && QFileInfo::exists(counterPath_ + QStringLiteral(".lock")))
                *busy = true;
            return lk;
        }
        lk.usingRenameLock = true;
        lk.fd = ::open(counterPath_.toUtf8().constData(),
                       O_RDWR | O_CREAT | O_NOFOLLOW, 0644);   // ANTS-6460
        if (lk.fd < 0) {
            releaseRenameLock(counterPath_);
            return lk;
        }
    }
    return lk;
}

void releaseCounterLock(CounterLock &lk) {
    if (lk.fd < 0) return;
    if (lk.usingRenameLock) {
        ::close(lk.fd);
        releaseRenameLock(lk.path);
    } else {
        unlockAndClose(lk.fd);
    }
    lk.fd = -1;
}

} // namespace

bool testing::stealStaleRenameLock(const QString &lockPath) {
    return RoadmapFoldIn::stealStaleRenameLock(lockPath);
}

QString counterFilePath(const QString &projectPath) {
    const QString canon = QFileInfo(projectPath).canonicalFilePath();
    if (canon.isEmpty()) return {};
    return counterPathIn(canon);
}

QString counterPathIn(const QString &dir) {
    return QDir(dir).filePath(QStringLiteral(".roadmap-counter"));
}

// ANTS-3473 — dominant `[PREFIX-NNNN]` prefix in a roadmap's text (the
// most frequent bracketed counter-style token; dominance-by-count shrugs
// off strays like "[UTF-8]"). Returns `fallback` when none is found.
static QString sniffPrefixFromText(const QString &roadmap,
                                   const QString &fallback) {
    // ANTS-3492 — digit-led-but-letter-containing prefix (3D_E-0042), from
    // the parser's prefix grammar. Uncapped, unlike isIdPrefix(): this only
    // counts what the file already writes.
    static const QRegularExpression sniffRe(
        QStringLiteral("\\[(") + RoadmapParse::idPrefixPattern()
        + QStringLiteral(")-[0-9]{1,8}\\]"));
    QHash<QString, int> counts;
    int best = 0;
    QString pfx;
    auto it = sniffRe.globalMatch(roadmap);
    while (it.hasNext()) {
        const QString p = it.next().captured(1);
        const int c = ++counts[p];
        if (c > best) { best = c; pfx = p; }
    }
    return pfx.isEmpty() ? fallback : pfx;
}

QString sniffIdPrefix(const QString &projectPath, const QString &fallback) {
    const QString root = QFileInfo(projectPath).canonicalFilePath();
    if (root.isEmpty()) return fallback;
    QFile f(roadmapPath(root));
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) return fallback;
    return sniffPrefixFromText(QString::fromUtf8(f.readAll()), fallback);
}

// ANTS-4426 — `^ {0,3}[-*+] ` by hand, because this predicate runs once per
// LINE of the whole roadmap and the regex engine dominated the scan: measured
// on the 4.9 MB / 62,918-line corpus, 7.28 ms of regex against 0.35 ms here,
// out of a 22.6 ms scan. Greedy space-eating is equivalent to the regex's
// backtracking because a space is never in [-*+], so a shorter run of spaces
// can only land the bullet test on another space and fail; verified by verdict
// diff over 400 markdown files / 234,692 lines, 0 verdicts moved.
//
// Semantics are INV-6c's (tests/features/roadmap_fold_in/spec.md) and are
// unchanged here. ANTS-4747 wants them STRICTER — a nested body sub-bullet
// should not declare an id — and this is the function that tightens.
static inline bool rfIsTopLevelListItem(QStringView s) {
    qsizetype i = 0;
    while (i < 3 && i < s.size() && s[i] == u' ') ++i;
    if (i + 1 >= s.size()) return false;
    const QChar c = s[i];
    if (c != u'-' && c != u'*' && c != u'+') return false;
    return s[i + 1] == u' ';
}

qint64 maxDeclaredId(const QString &text, const QString &prefix) {
    if (prefix.isEmpty() || text.isEmpty()) return 0;

    const QRegularExpression idRe(
        QStringLiteral("\\b") + QRegularExpression::escape(prefix) +
        QStringLiteral("-([0-9]{1,8})\\b"));
    // A declaration is a TOP-LEVEL list item: `- `, `* ` or `+ ` with up to
    // three leading spaces, the same indent allowance CommonMark gives a
    // fence. Three is not arbitrary — four spaces past the enclosing content
    // column opens an indented code block, which is where a documented
    // example sits, so the cap is what separates a bullet from a sample.
    // The test itself is rfIsTopLevelListItem() above; see its comment.

    // ANTS-7265 — the reader's fence rule: a fence opened in an item's body
    // closes where that item ends, so one unclosed fence cannot hide every
    // later item and drop the floor below an id already filed.
    const QStringList lines = text.split(QChar('\n'));
    const QVector<bool> fence = RoadmapIndex::bulletScopedFenceMask(lines);

    // `- [ID]`, `- <emoji> [ID]`, `- [x] **ID**`.
    const QRegularExpression opensWithId(
        QStringLiteral("^ *[-*+] +(?:\\[[ xX]\\] +|[^\\sA-Za-z0-9]+ +)?[\\[*]+")
        + QRegularExpression::escape(prefix) + QStringLiteral("-[0-9]{1,8}\\b"));
    qsizetype itemColumn = -1;   // the open item's text column; -1 outside one

    qint64 maxN = 0;
    for (int i = 0; i < lines.size(); ++i) {
        if (fence.value(i)) continue;   // fence syntax and its content
        const QString &line = lines.at(i);
        qsizetype indent = 0;
        while (indent < line.size() && line.at(indent) == QLatin1Char(' ')) ++indent;
        if (!rfIsTopLevelListItem(line)) {
            // Text back at the margin ends the item above it.
            if (indent == 0 && !line.trimmed().isEmpty()) itemColumn = -1;
            continue;
        }
        // ANTS-4747 — a bullet inside an item's body cites ids, as its prose
        // does, unless it opens with one as an item does.
        if (itemColumn >= 0 && indent >= itemColumn) {
            if (!opensWithId.match(line).hasMatch()) continue;
        } else {
            itemColumn = indent + 2;   // where this item's own text starts
        }
        auto it = idRe.globalMatch(line);
        while (it.hasNext()) {
            bool ok = false;
            const qint64 n = it.next().captured(1).toLongLong(&ok);
            if (ok && n > maxN) maxN = n;
        }
    }
    return maxN;
}

namespace {

// ANTS-5087 — the store's allocation floor for this project, or 0 when there
// is nothing to ask. See the call site in allocateIds for why a file scan alone
// is not enough on a migrated project.
//
// Read-only and short-lived: it opens the machine store, asks two columns and
// closes. It takes no write transaction, so it cannot contend with the roadmap
// busy guard ANTS-5086 added around migration. `storeFor` stats defaultPath
// first, so on a machine with no store this costs one stat.
//
// The question is readProjectByRoot() — does the store hold a row for this
// root — and NOT migratedProject(), which asks something else: whether this
// project is SERVED from the store. A project migrated but served markdown
// (any dialect but ants-v1) answers no to the second and still holds every id
// its migration synthesised. That is the exact project ANTS-4493 was reported
// against, so asking the serving question here would miss the reported case.
//
// `prefix` is the one the corpus scan already resolved, so the two floors are
// keyed alike and the file is read once. Empty falls back to the store's own
// id_prefix row — a fresh clone whose file shows no ids still must not reissue.
//
// No store, or a project never migrated, is a floor of 0: the corpus scan's
// answer stands. nullopt is a migrated project whose floor could not be read,
// which would reissue held ids.
std::optional<qint64> storeAllocationFloor(const QString &projectPath,
                                           const QString &prefix) {
    const QString canon = QFileInfo(projectPath).canonicalFilePath();
    if (canon.isEmpty())
        return 0;

    RoadmapSource::ReadError why = RoadmapSource::ReadError::None;
    QString err;
    auto store = RoadmapSource::storeFor(RoadmapStore::defaultPath(), &why, &err);
    if (!store)
        return 0;   // no store on this machine — the files are the corpus

    // readProjectByRoot takes an ALREADY-canonical path and matches nothing on
    // an empty one, which is why the canonicalisation above is checked.
    const auto row = store->readProjectByRoot(canon, &err);
    if (!row) {
        if (!err.isEmpty())
            return std::nullopt;
        return 0;   // never migrated
    }

    QString pfx = prefix;
    if (pfx.isEmpty()) {
        const auto stored = store->idPrefixFor(row->projectId, &err);
        if (!stored || stored->isEmpty()) {
            if (!err.isEmpty())
                return std::nullopt;
            return 0;
        }
        pfx = *stored;
    }
    err.clear();
    const qint64 floor = store->allocationFloor(row->projectId, pfx, &err);
    if (!err.isEmpty())
        return std::nullopt;
    return floor;
}

}  // namespace

// ANTS-3450 — see the doc-comment in roadmapfoldin.h. The counter is now a
// derived cache; this recomputes the true high-water mark from committed
// content so allocation never trusts a stale/absent counter blindly.
qint64 corpusHighWater(const QString &projectPath, const QString &prefix,
                       QString *usedPrefix) {
    if (usedPrefix) usedPrefix->clear();
    const QString root = QFileInfo(projectPath).canonicalFilePath();
    if (root.isEmpty()) return 0;

    auto readFile = [](const QString &path) -> QString {
        QFile f(path);
        if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) return {};
        return QString::fromUtf8(f.readAll());
    };
    const QString roadmap = readFile(roadmapPath(root));

    // Resolve the prefix: sniff the dominant bracketed counter-style id
    // (e.g. "[ANTS-3450]" → "ANTS") from the project's roadmap when the caller didn't
    // pin one. Dominance-by-count shrugs off stray tokens like "[UTF-8]".
    // ANTS-3473 — reuse the shared text-sniff (empty fallback → "" when the
    // roadmap has no counter-style id, preserving the "return 0" contract).
    QString pfx = prefix;
    if (pfx.isEmpty()) {
        pfx = sniffPrefixFromText(roadmap, QString());
        if (pfx.isEmpty()) return 0;  // no counter-style ids anywhere
    }
    // ANTS-5087 — report it, so a caller needing the SAME prefix for a second
    // floor does not re-read and re-sniff this file.
    if (usedPrefix) *usedPrefix = pfx;

    // Max numeric suffix of `pfx-NNNN` across the corpus, counting only the
    // lines that DECLARE an id (ANTS-4631 — see maxDeclaredId).
    qint64 maxN = 0;
    auto scan = [&](const QString &text) {
        maxN = std::max(maxN, maxDeclaredId(text, pfx));
    };
    scan(roadmap);
    scan(readFile(root + QStringLiteral("/CHANGELOG.md")));
    QDir archive(root + QStringLiteral("/docs/roadmap"));
    if (archive.exists()) {
        const auto entries =
            archive.entryList({QStringLiteral("*.md")}, QDir::Files);
        for (const QString &e : entries)
            scan(readFile(archive.absoluteFilePath(e)));
    }
    return maxN;
}

// ANTS-4387 — see the header. Enumerates only the § 3.9 name shape, so an
// unrelated .md in that directory cannot resolve an id.
QHash<QString, QString> archivedIds(const QString &projectPath,
                                    const QSet<QString> &wanted) {
    QHash<QString, QString> out;
    if (wanted.isEmpty()) return out;
    const QString root = QFileInfo(projectPath).canonicalFilePath();
    if (root.isEmpty()) return out;
    QDir archive(root + QStringLiteral("/docs/roadmap"));
    if (!archive.exists()) return out;

    const auto entries =
        archive.entryList({QStringLiteral("*.md")}, QDir::Files, QDir::Name);
    for (const QString &e : entries) {
        if (!RoadmapMigrate::parseArchiveName(e)) continue;
        QFile f(archive.absoluteFilePath(e));
        if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) continue;
        const QString text = QString::fromUtf8(f.readAll());
        f.close();
        const QString rel =
            QStringLiteral("docs/roadmap/") + e;
        for (const QString &id : wanted) {
            if (out.contains(id)) continue;   // first archive wins
            // Bracketed or bold — the two id spellings roadmap-format.md
            // sanctions. A bare substring would match a longer id that merely
            // starts with this one (ANTS-406 inside ANTS-4065).
            if (text.contains(QLatin1Char('[') + id + QLatin1Char(']')) ||
                text.contains(QStringLiteral("**") + id + QStringLiteral("**")) ||
                text.contains(QStringLiteral("**") + id + QStringLiteral(".**")))
                out.insert(id, rel);
        }
    }
    return out;
}

// ANTS-1618 — post-failure inspection. Callers invoke this AFTER
// allocateIds has returned an empty list so they can compose a
// state-specific error message instead of the generic "flock/IO
// failure" hint that misled cross-session reports when the real
// cause was an empty / corrupt counter file. The counter file's half;
// inspectCounter() below adds the INT_MAX check.
namespace {
CounterInspection readCounterState(const QString &projectPath) {
    CounterInspection ins;
    const QString path = counterPathIn(projectPath);
    if (!counterStaysInProject(projectPath, path)) {
        ins.state = CounterState::PathRefused;
        return ins;
    }
    QFile f(path);
    if (!f.exists()) {
        ins.state = CounterState::EmptyOrAbsent;
        return ins;
    }
    if (!f.open(QIODevice::ReadOnly)) {
        ins.state = CounterState::PermissionDenied;
        return ins;
    }
    const QByteArray raw = f.readAll();
    f.close();
    const QByteArray trimmed = raw.trimmed();
    if (trimmed.isEmpty()) {
        ins.state = CounterState::EmptyOrAbsent;
        return ins;
    }
    bool ok = false;
    const int v = trimmed.toInt(&ok);
    if (!ok) {
        ins.state = CounterState::Corrupt;
        ins.preview = QString::fromUtf8(raw.left(80));
        return ins;
    }
    ins.state = CounterState::Ok;
    ins.value = v;
    return ins;
}
}  // namespace

QString renderId(const QString &prefix, int n) {
    // ANTS-3480 — width matches roadmap_log op:append (fixed min-4 pad).
    return QStringLiteral("%1-%2").arg(prefix).arg(n, 4, 10, QLatin1Char('0'));
}

QString renderFoldInBullet(const QString &idPrefix, int id,
                           const FoldInBullet &bullet) {
    QString out = QStringLiteral("- 📋 [") + renderId(idPrefix, id)
                + QStringLiteral("] ") + bullet.headline + QChar('\n');
    for (const QString &line : bullet.body)
        out += QStringLiteral("  ") + line + QChar('\n');
    out += QStringLiteral("  Kind: ") + bullet.kind + QStringLiteral(".\n");
    out += QStringLiteral("  Source: ") + bullet.source + QStringLiteral(".\n");
    // ANTS-7414 — a lane comes from a finding's path; a line break in it
    // would start a line of its own.
    if (!bullet.lanes.isEmpty())
        out += QStringLiteral("  Lanes: ")
               + QString(bullet.lanes).replace(QChar('\n'), QChar(' ')).replace(QChar('\r'), QChar(' '))
               + QStringLiteral(".\n");
    return out;
}

QString escapeMdInline(const QString &s) {
    QString out;
    out.reserve(s.size() + 8);
    for (const QChar c : s) {
        if (c == '\n' || c == '\r') {
            out += QChar(' ');
            continue;
        }
        if (c == '\\' || c == '`' || c == '*' || c == '_' || c == '[' ||
            c == ']')
            out += QChar('\\');
        out += c;
    }
    return out;
}

QString mdCodeSpanText(QString s) {
    s.replace(QChar('`'), QChar('\''));
    s.replace(QChar('\n'), QChar(' '));
    s.replace(QChar('\r'), QChar(' '));
    return s;
}

QString laneFromPath(const QString &path) {
    if (path.startsWith(QStringLiteral("src/"))) {
        const int slash = path.indexOf('/', 4);
        if (slash > 4) return path.mid(4, slash - 4);
        QString rest = path.mid(4);
        const int dot = rest.lastIndexOf('.');
        if (dot > 0) rest.truncate(dot);
        return rest;
    }
    if (path.startsWith(QStringLiteral("tests/"))) return QStringLiteral("tests");
    if (path.startsWith(QStringLiteral("docs/"))) return QStringLiteral("docs");
    if (path.startsWith(QStringLiteral("packaging/")))
        return QStringLiteral("packaging");
    return QStringLiteral("misc");
}

bool isValidIdPrefix(const QString &prefix) {
    // ANTS-3498 / ANTS-3492 — canonical id_prefix shape, reused by roadmap_log
    // op:append + the three fold-in verbs. ANTS-5638 moved the pattern into the
    // reader's library, where the render can reach it too.
    return RoadmapParse::isIdPrefix(prefix);
}

namespace {

// The lowest id the next allocation may follow. allocateIds and peekIds both
// floor to it, so a dry_run preview reports the first id the real call hands
// out (mcp_dry_run_parity).
//
// ANTS-3450 — the committed high-water mark. The counter is an untracked
// cache; a stale-low (or fresh-clone absent → 0) value must never let the
// batch path reissue a live id. corpusHighWater scans ROADMAP + CHANGELOG +
// docs/roadmap/*.md, so it also respects ids that have already migrated out
// of ROADMAP.md, and sniffs the project prefix itself.
//
// ANTS-5087 — and on a MIGRATED project, to the store as well. Those files
// are a rendered OUTPUT of the store and the render is lossy in membership
// by design (roadmap-data-model.md § 7.5 excludes `internal`),
// so an id can be held in the store and appear in no file this scan reads.
// The allocator's own counter also remembers an id whose item was later
// deleted, which no file records at all. Either way the text scan reports a
// high-water below the store's and the next fold-in reissues a live id.
//
// The store floor is 0 on every other path, each an ordinary state rather than
// a failure: no store on this machine, a project that was never migrated,
// or one with no id_prefix row yet. A project whose ids the store does not
// know is exactly the project whose files ARE the corpus.
std::optional<qint64> allocationFloor(const QString &projectPath) {
    QString corpusPrefix;
    const qint64 corpus = corpusHighWater(projectPath, QString(), &corpusPrefix);
    const auto stored = storeAllocationFloor(projectPath, corpusPrefix);
    if (!stored)
        return std::nullopt;
    return qMax(corpus, *stored);
}

// ANTS-6648 — the store's floor is 64-bit. One the int ids cannot hold is
// refused, not truncated into negative or reissued ids.
bool idsPastIntMax(qint64 lowest, int n) {
    return lowest > std::numeric_limits<int>::max() - n;
}

}  // namespace

CounterInspection inspectCounter(const QString &projectPath, int n) {
    CounterInspection ins = readCounterState(projectPath);
    const bool readable = ins.state == CounterState::Ok
        || ins.state == CounterState::EmptyOrAbsent;
    if (n > 0 && readable) {
        const auto floor = allocationFloor(projectPath);
        if (!floor)
            ins.state = CounterState::StoreUnreadable;
        else if (idsPastIntMax(qMax<qint64>(ins.value, *floor), n))
            ins.state = CounterState::IdsExhausted;
    }
    return ins;
}

QList<int> allocateIds(const QString &projectPath, int n, LockWait wait,
                       bool *busy) {
    if (busy) *busy = false;
    if (n <= 0) return {};
    const QString path = counterPathIn(projectPath);

    // ANTS-1342: refuse if the counter path escapes the project root
    // via symlink. Catches the shared-counter-via-symlink case before
    // any flock / read / write happens.
    if (!counterStaysInProject(projectPath, path)) return {};

    // ANTS-1490 fallback to rename-based locking is folded into
    // acquireCounterLock (shared with insertBlock — ANTS-1742).
    CounterLock lock = acquireCounterLock(path, wait, busy);
    if (!lock.held()) return {};
    auto cleanup = [&](){ releaseCounterLock(lock); };

    // Read current value.
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        cleanup();
        return {};
    }
    const QByteArray raw = f.readAll();
    f.close();

    // ANTS-1618 — empty/whitespace counter is a valid INITIAL state
    // (the file was just created — `flock` + `open(O_CREAT)` above
    // doesn't write any content). Treat as current=0 rather than
    // failing the toInt() parse. Cross-session reports observed
    // 0-byte `.roadmap-counter` files returning misleading "stale
    // .lock sibling" hints when no .lock existed.
    int current = 0;
    const QByteArray trimmed = raw.trimmed();
    if (!trimmed.isEmpty()) {
        bool ok = false;
        current = trimmed.toInt(&ok);
        if (!ok) {
            cleanup();
            return {};
        }
    }

    const auto floor = allocationFloor(projectPath);
    const qint64 lowest = qMax<qint64>(current, floor.value_or(0));
    if (!floor || idsPastIntMax(lowest, n)) {
        cleanup();
        return {};
    }
    current = static_cast<int>(lowest);

    QList<int> ids;
    ids.reserve(n);
    for (int i = 1; i <= n; ++i) ids.append(current + i);

    // Write the new counter atomically.
    QSaveFile save(path);
    if (!save.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        cleanup();
        return {};
    }
    const QByteArray newVal = QByteArray::number(current + n) + '\n';
    if (save.write(newVal) != newVal.size() || !save.commit()) {
        cleanup();
        return {};
    }

    cleanup();
    return ids;
}

QList<int> peekIds(const QString &projectPath, int n) {
    // ANTS-2227 — would-be allocation without the counter bump. inspectCounter
    // does the path-guard + read + parse; we mirror allocateIds' id math but
    // never write. Empty on any non-Ok state (lets callers reuse their
    // allocateIds "counter_failed" path).
    if (n <= 0) return {};
    const CounterInspection insp = inspectCounter(projectPath);
    // Ok → parsed value; EmptyOrAbsent → value stays 0, exactly as allocateIds
    // treats a fresh/empty counter (current=0 → ids 1…n). Any other state
    // (Corrupt / PermissionDenied / PathRefused) → empty, mirroring allocateIds'
    // refusal so the caller's counter_failed path fires identically.
    if (insp.state != CounterState::Ok &&
        insp.state != CounterState::EmptyOrAbsent) return {};
    const auto floor = allocationFloor(projectPath);
    const qint64 lowest = qMax<qint64>(insp.value, floor.value_or(0));
    if (!floor || idsPastIntMax(lowest, n)) return {};   // as allocateIds
    const int base = static_cast<int>(lowest);
    QList<int> ids;
    ids.reserve(n);
    for (int i = 1; i <= n; ++i) ids.append(base + i);
    return ids;
}

namespace {

// roadmap-format.md § 3.5.4 step 3: open, and not waiting on an item that
// is still open. A Blocked-by naming an id this file does not hold counts
// as open: nothing shows it closed.
bool isWorkable(const RoadmapParse::BulletRecord &b,
                const QHash<QString, QString> &statusById) {
    static const QString planned = QString::fromUtf8(RoadmapParse::kEmojiPlanned);
    static const QString inProgress = QString::fromUtf8(RoadmapParse::kEmojiInProgress);
    static const QString done = QString::fromUtf8(RoadmapParse::kEmojiDone);
    static const QString dropped = QString::fromUtf8(RoadmapParse::kEmojiDropped);
    if (b.status != planned && b.status != inProgress) return false;
    const auto links = RoadmapParse::extractLinkLines(b.body, true);
    for (const auto elems = links.byType.value(QStringLiteral("blocked-by"));
         const QString &id : elems) {
        const QString s = statusById.value(id);
        if (s != done && s != dropped) return false;
    }
    return true;
}

// The integer ranks § 3.5.4 step 2 compares. A version block ranks as
// (major, minor, patch), a patch stream `x` above every numbered patch; a
// `P<NN>` block as (phase, sub). Each is empty for any other heading.
QVector<int> versionRank(const QString &title) {
    const QString v = RoadmapIndex::versionOfTitle(title);
    if (v.isEmpty()) return {};
    const QStringList parts = v.split(QLatin1Char('.'));
    QVector<int> rank;
    for (int i = 0; i < 3; ++i) {
        const QString p = parts.value(i, QStringLiteral("0"));
        rank << (p == QLatin1String("x") ? std::numeric_limits<int>::max() : p.toInt());
    }
    return rank;
}

QVector<int> phaseRank(const QString &title) {
    static const QRegularExpression re(QStringLiteral(R"(^P(\d+)(?:\.(\d+))?\b)"));
    const auto m = re.match(title);
    if (!m.hasMatch()) return {};
    return {m.captured(1).toInt(), m.captured(2).toInt()};
}

}  // namespace

// ANTS-6353 — roadmap-format.md § 3.5.4 step 2: the lowest version block
// holding a workable item whose heading does not read shipped, else the
// lowest `P<NN>` block. This roadmap closes blocks as `— released <date>`
// or `— archived`, where § 3.7 says `shipped`; all three read as finished.
// Where no block of a shape holds work, the lowest unfinished one of that
// shape is still chosen: a fresh release block has no items yet, and a
// fold-in (§ 3.8) must land somewhere.
QString findActiveReleaseHeading(const QString &projectPath) {
    QFile f(roadmapPath(projectPath));
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) return {};
    const QString body = QString::fromUtf8(f.readAll());
    f.close();

    const QString root = QFileInfo(projectPath).canonicalFilePath();
    const auto bullets = RoadmapParse::parseBullets(
        body, ProjectSettings::idFormatFor(root.isEmpty() ? projectPath : root));
    QHash<QString, QString> statusById;
    for (const auto &b : bullets)
        if (!b.id.isEmpty()) statusById.insert(b.id, b.status);

    static const QRegularExpression reFinished(
        QStringLiteral(R"(\b(shipped|released|archived)\b)"),
        QRegularExpression::CaseInsensitiveOption);
    // Tiers, in preference order: version with work, version without,
    // phase with work, phase without. The lowest rank wins within a tier.
    const QStringList lines = body.split(QChar('\n'));
    QString best[4];
    QVector<int> bestRank[4];
    for (const auto &s : RoadmapIndex::buildIndex(body)) {
        if (s.level != 2 || reFinished.match(s.headingText).hasMatch()) continue;
        QVector<int> rank = versionRank(s.headingText);
        const bool isPhase = rank.isEmpty();
        if (isPhase) rank = phaseRank(s.headingText);
        if (rank.isEmpty()) continue;
        const bool hasWork = std::any_of(bullets.cbegin(), bullets.cend(),
            [&](const RoadmapParse::BulletRecord &b) {
                const int line = b.firstLine - 1;
                return line >= s.lineStart && line < s.lineEnd
                    && isWorkable(b, statusById);
            });
        const int tier = (isPhase ? 2 : 0) + (hasWork ? 0 : 1);
        if (best[tier].isEmpty() || rank < bestRank[tier]) {
            best[tier] = lines.value(s.lineStart);
            bestRank[tier] = rank;
        }
    }
    for (const QString &heading : best)
        if (!heading.isEmpty()) return heading;
    return {};
}

namespace {

// ANTS-5229 INV-3 — the render refuses an open item with no Layman line, and a
// block comes from a tool, so nobody wrote one.
const char *const kFoldInLayman =
    "An automated review flagged this for a closer look";  // the render adds the stop

// A `## Title` or `### Title` line as the store holds it.
struct HeadingLine {
    int level = 0;
    QString title;
};

HeadingLine parseHeadingLine(const QString &line) {
    int level = 0;
    while (level < line.size() && line.at(level) == QLatin1Char('#')) ++level;
    return {level, line.mid(level).trimmed()};
}

// One fold-in's writes, inside commitAndRender()'s transaction.
class StoreFoldIn {
public:
    StoreFoldIn(RoadmapStore &store, qint64 projectId, QString projectRoot,
                const RoadmapStore::SectionRow &anchor,
                const RoadmapMigrate::MigrationPlan &plan)
        : m_store(store), m_projectId(projectId), m_root(std::move(projectRoot)),
          m_anchor(anchor), m_plan(plan) {}

    bool write(QString *err) {
        // The plan's root section is what precedes the block's first heading:
        // it belongs to the heading the caller named.
        m_targets.insert(QString(), m_anchor.sectionId);
        int insertAt = m_anchor.position + 1;
        for (const auto &s : m_plan.sections) {
            if (s.level == 0) {
                if (!s.intro.trimmed().isEmpty()
                    && !m_store.addElement(m_anchor.sectionId, baseOf(m_anchor.sectionId),
                                           QStringLiteral("narration"), s.intro, err))
                    return false;
                continue;
            }
            if (!placeSection(s, &insertAt, err)) return false;
        }
        return writeElements(err) && writeItems(err);
    }

private:
    // INV-4 — a section of this title in the anchor's own run is the one an
    // earlier fold-in made. The block's position is its own sequence, so each
    // target section's base is fixed once, before this block's first row.
    bool placeSection(const RoadmapMigrate::PlannedSection &s, int *insertAt, QString *err) {
        const auto ordered = m_store.listSectionsOrdered(m_projectId, err);
        if (!ordered) return false;
        bool afterAnchor = false;
        for (const auto &row : *ordered) {
            if (row.sectionId == m_anchor.sectionId) { afterAnchor = true; continue; }
            if (!afterAnchor) continue;
            if (row.level < s.level) break;
            if (row.level == s.level && row.title == s.title)
                return mergeIntro(row, s, err);
        }

        // The render reads (position, slug) order, so the rows after this one
        // move down rather than share its position (create_section's rule).
        for (const auto &row : *ordered) {
            if (row.position >= *insertAt
                && !m_store.updateSection(row.sectionId, row.title, row.level,
                                          row.position + 1, row.parentId, err))
                return false;
        }
        QString slug = s.slug;
        for (int n = 2;; ++n) {
            const auto taken = m_store.findSection(m_projectId, slug, err);
            if (!taken && err && !err->isEmpty()) return false;
            if (!taken) break;
            slug = QStringLiteral("%1-%2").arg(s.slug).arg(n);
        }
        const auto id = m_store.addSection(m_projectId, slug, s.title, s.level, (*insertAt)++,
                                           std::nullopt, err);
        if (!id) return false;
        m_targets.insert(s.slug, *id);
        return s.intro.trimmed().isEmpty() || m_store.setSectionIntro(*id, s.intro, err);
    }

    bool mergeIntro(const RoadmapStore::SectionRow &row,
                    const RoadmapMigrate::PlannedSection &s, QString *err) {
        m_targets.insert(s.slug, row.sectionId);
        if (s.intro.trimmed().isEmpty()) return true;
        return m_store.setSectionIntro(
            row.sectionId,
            row.intro.isEmpty() ? s.intro : row.intro + QStringLiteral("\n\n") + s.intro, err);
    }

    // The section's first free position before this block's first row. Items
    // and prose share one sequence per section, and the plan's positions are the
    // block's own, so a row lands at base + 1 + its plan position; the base
    // itself is for the prose ahead of the block's first heading.
    int baseOf(qint64 sectionId) {
        const auto it = m_base.constFind(sectionId);
        if (it != m_base.constEnd()) return it.value();
        const auto elements = m_store.listElements(sectionId);
        const int base = elements && !elements->isEmpty() ? elements->last().position + 1 : 0;
        m_base.insert(sectionId, base);
        return base;
    }

    int positionFor(const QString &planSlug, int planPosition) {
        return baseOf(m_targets.value(planSlug)) + 1 + planPosition;
    }

    bool writeElements(QString *err) {
        for (const auto &e : m_plan.elements) {
            const qint64 sid = m_targets.value(e.sectionSlug);
            if (!m_store.addElement(sid, positionFor(e.sectionSlug, e.position),
                                    e.kind, e.payload, err))
                return false;
        }
        return true;
    }

    // A block's ids came from allocateIds(), so they are allocated ids; one with
    // none gets the next. A held id refuses: putItem() would overwrite the row.
    bool writeItems(QString *err) {
        // No prefix row is ordinary: migration writes one only when it allocates.
        // A FAILED read is not, and refuses rather than sniffing the file.
        QString prefixErr;
        const auto stored = m_store.idPrefixFor(m_projectId, &prefixErr);
        if (!stored && !prefixErr.isEmpty()) {
            if (err) *err = std::move(prefixErr);
            return false;
        }
        QString prefix = stored.value_or(QString());
        if (prefix.isEmpty()) prefix = sniffIdPrefix(m_root);
        const QString idLead = prefix + QLatin1Char('-');
        // ANTS-7025 — a floor that could not be read answers 0, so it refuses
        // rather than reissue held ids.
        QString floorErr;
        qint64 highest = m_store.allocationFloor(m_projectId, prefix, &floorErr);
        if (testing::forceStoreFloorFail)
            floorErr = QStringLiteral("forced allocation-floor failure (test)");
        if (!floorErr.isEmpty()) {
            if (err) *err = std::move(floorErr);
            return false;
        }
        for (const auto &it : m_plan.items) {
            if (it.id.startsWith(idLead))
                highest = std::max(highest, it.id.mid(idLead.size()).toLongLong());
        }
        const QString today = RoadmapClock::today().toString(QStringLiteral("yyyy-MM-dd"));
        for (const auto &it : m_plan.items) {
            // renderId()'s pad, kept 64-bit: the store's floor can pass INT_MAX.
            const QString id = it.id.isEmpty()
                ? RoadmapStore::formatCounterId(prefix, ++highest, 4) : it.id;
            if (m_store.findItem(m_projectId, id)) {
                if (err) *err = QStringLiteral("the store already holds %1").arg(id);
                return false;
            }
            RoadmapStore::ItemWrite w = RoadmapMigrateLoad::itemWriteFrom(
                it, m_projectId, id, m_targets.value(it.sectionSlug));
            w.idOrigin = QStringLiteral("synthesised");
            w.position = positionFor(it.sectionSlug, it.position);
            w.created = today;
            w.lastModified = today;
            w.provenance.insert(QStringLiteral("id"), QStringLiteral("store-generated"));
            w.provenance.insert(QStringLiteral("created"), QStringLiteral("store-generated"));
            w.provenance.insert(QStringLiteral("last_modified"), QStringLiteral("store-generated"));
            if (w.status == QLatin1String("shipped")) {
                w.shipped = today;
                w.provenance.insert(QStringLiteral("shipped"), QStringLiteral("store-generated"));
            }
            if (w.layman.isEmpty()) {
                w.layman = QString::fromLatin1(kFoldInLayman);
                w.provenance.insert(QStringLiteral("layman"), QStringLiteral("defaulted"));
            }
            if (!m_store.putItem(w, err)) return false;
        }
        return m_store.raiseIdHighWater(m_projectId, prefix, highest, err);
    }

    RoadmapStore &m_store;
    const qint64 m_projectId;
    const QString m_root;
    const RoadmapStore::SectionRow m_anchor;
    const RoadmapMigrate::MigrationPlan &m_plan;
    QHash<QString, qint64> m_targets;   // plan section slug -> store section
    QHash<qint64, int> m_base;
};

// ANTS-5229 — a store-served project's file is a rendered output, so its block
// goes in as rows, with roadmap_log's write sequence. Nullopt: the store does
// not serve this project, so the caller splices the file.
std::optional<bool> insertThroughStore(const QString &projectPath, const QString &livePath,
                                       const QString &fileText, const QString &heading,
                                       const QString &block) {
    const auto refuse = [](const QString &reason) {
        qWarning("roadmap fold-in refused: %s", qPrintable(reason));
        return false;
    };
    const QString root = QFileInfo(projectPath).canonicalFilePath();
    RoadmapSource::ReadError why = RoadmapSource::ReadError::None;
    QString err;
    auto store = RoadmapSource::storeFor(RoadmapStore::defaultPath(), &why, &err);
    // Unreadable is a refusal: splicing a served project's file is the defect.
    if (!store) {
        if (why == RoadmapSource::ReadError::None) return std::nullopt;
        return refuse(err);
    }
    auto text = RoadmapSource::RoadmapText::fromMemory(fileText);
    const auto projectId = RoadmapSource::migratedProject(*store, root, text, &err, &why);
    if (!projectId) {
        if (why != RoadmapSource::ReadError::None) return refuse(err);
        // ANTS-4907 — in a git worktree the store serves the main checkout, and
        // its next render would drop a block spliced here.
        const QString main = GitRepo::linkedMainCheckout(root);
        if (!main.isEmpty() && store->readProjectByRoot(main))
            return refuse(QStringLiteral("\"%1\" is a git worktree; add it from %2")
                              .arg(root, main));
        return std::nullopt;
    }

    const HeadingLine wanted = parseHeadingLine(heading);
    const auto sections = store->listSectionsOrdered(*projectId, &err);
    if (!sections) return refuse(err);
    const auto anchor = std::find_if(sections->cbegin(), sections->cend(), [&](const auto &s) {
        return s.level == wanted.level && s.title == wanted.title;
    });
    if (anchor == sections->cend())
        return refuse(QStringLiteral("no section \"%1\"").arg(heading));

    const RoadmapMigrate::MigrationPlan plan = RoadmapMigrateVerb::planFoldInText(
        livePath, block, ProjectSettings::idFormatFor(root));
    // Every producer writes `###` (or no heading). A `##` would adopt the
    // subsections after it, so it refuses rather than re-parent them.
    for (const auto &s : plan.sections)
        if (s.level != 0 && s.level != 3)
            return refuse(QStringLiteral("the block's heading \"%1\" is not ###").arg(s.title));

    StoreFoldIn foldIn(*store, *projectId, root, *anchor, plan);
    RoadmapRender::Outcome outcome;
    const bool ok = RoadmapWrite::commitAndRender(
                        *store, *projectId, root, livePath, /*dryRun=*/false,
                        [&foldIn](QString *e) { return foldIn.write(e); }, &outcome, &err)
        == RoadmapWrite::Result::Ok;
    return ok || refuse(err);
}

}  // namespace

bool insertBlock(const QString &projectPath,
                 const QString &releaseBlockHeading,
                 const QString &block, LockWait wait, bool *busy) {
    if (busy) *busy = false;
    if (releaseBlockHeading.isEmpty() || block.isEmpty()) return false;

    const QString path = roadmapPath(projectPath);
    // ANTS-1342: refuse if ROADMAP.md escapes the project root via
    // symlink. Same threat shape as the counter case above.
    if (!roadmapStaysInProject(projectPath, path)) return false;

    // ANTS-1742 — serialise this read-modify-write against concurrent
    // fold-ins on the same `.roadmap-counter` lock allocateIds takes.
    // Without it two inserts both read the pre-insert ROADMAP, and the
    // second commit clobbers the first — silently dropping a block and
    // orphaning its already-allocated IDs.
    const QString cpath = counterPathIn(projectPath);
    if (!counterStaysInProject(projectPath, cpath)) return false;
    CounterLock lock = acquireCounterLock(cpath, wait, busy);
    if (!lock.held()) return false;
    const auto unlock = qScopeGuard([&]{ releaseCounterLock(lock); });

    QFileInfo srcInfo(path);
    QFile::Permissions origPerms = srcInfo.permissions();

    QFile f(path);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) return false;
    const QString body = QString::fromUtf8(f.readAll());
    f.close();

    // Normalise the caller's heading: rstrip any trailing newline.
    QString needle = releaseBlockHeading;
    while (needle.endsWith(QChar('\n'))) needle.chop(1);
    while (needle.endsWith(QChar('\r'))) needle.chop(1);

    if (const auto served = insertThroughStore(projectPath, path, body, needle, block))
        return *served;

    // Search line-by-line for an exact match.
    const QStringList lines = body.split(QChar('\n'));
    int matchIdx = -1;
    for (int i = 0; i < lines.size(); ++i) {
        if (lines.at(i) == needle) {
            matchIdx = i;
            break;
        }
    }
    if (matchIdx < 0) return false;

    // Build the rewritten body: lines[0..matchIdx], then the block,
    // then lines[matchIdx+1..end]. Block ends with a newline so the
    // following line stays a separate paragraph.
    QString out;
    out.reserve(body.size() + block.size() + 4);
    for (int i = 0; i <= matchIdx; ++i) {
        out += lines.at(i);
        out += QChar('\n');
    }
    // Ensure the block has a trailing newline.
    QString blockOut = block;
    if (!blockOut.endsWith(QChar('\n'))) blockOut += QChar('\n');
    out += QChar('\n');     // blank line between heading and block
    out += blockOut;
    if (!blockOut.endsWith(QStringLiteral("\n\n"))) out += QChar('\n');
    for (int i = matchIdx + 1; i < lines.size(); ++i) {
        out += lines.at(i);
        if (i + 1 < lines.size()) out += QChar('\n');
    }

    QSaveFile save(path);
    if (!save.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    const QByteArray utf8 = out.toUtf8();
    if (save.write(utf8) != utf8.size() || !save.commit()) return false;

    // Restore original perms (QSaveFile may have written 0600).
    QFile::setPermissions(path, origPerms);
    return true;
}

} // namespace RoadmapFoldIn
