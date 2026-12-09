// ANTS-3833 TU 18/29 — ANTS-3855's `roadmap_migrate` handler.
// Contract: docs/specs/ANTS-3855-roadmap-migrate-verb.md § 2.1.1.
//
// The file holds two things. First, the handler, which also dispatches the
// init skeleton writer, deregister and reroot. Second, the in-process and
// cross-process roadmap lock (RoadmapWriteHold and the tryHoldRoadmap*
// members): roadmap_log holds it shared and a migration exclusive, so a
// migration never reads a roadmap mid-write (ANTS-5086).
//
// The migrate path is deliberately thin: resolve the caller's root, derive
// the two defaults, read the clock ONCE, name the store. Everything that
// happens to a store is RoadmapMigrateVerb::run(), in its own translation unit
// (src/roadmapmigrateverb.cpp) so a test can link the seam without dragging
// RemoteControl and MainWindow in behind it — see roadmapmigrateverb.h for why
// that is a link-time requirement and not a preference.
//
// Joins ANTS_RC_SOURCES beside its two roadmap siblings. Nothing here is
// carved out of the pre-split remotecontrol.cpp, so it ADDS a member rather
// than moving one, and the slice order that file's scrape windows depend on is
// unchanged wherever this TU sits in the list.
//
// remotecontrol_internal.h IS included, for `findRoadmapUnder` and, since
// ANTS-5086, `rcProjectRootFor` (the busy guard's writer key). ANTS-3833
// INV-5 is a subset check, so a TU needing one of the promoted rcdetail helpers
// includes the header; this TU needed none until ANTS-4740 added op:"init",
// which must know whether a roadmap already exists before it writes one.

#include "config.h"
#include "configmove.h"     // ANTS-7887 — requestDir
#include "mcprefusal.h"
#include "remotecontrol.h"
#include "remotecontrol_internal.h"

#include "resolvedroot.h"
#include "roadmapbackuphealth.h"
#include "roadmapmigrateverb.h"
#include "roadmapstore.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDeadlineTimer>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QMutex>
#include <QSaveFile>
#include <QThread>
#include <QWaitCondition>

#include <algorithm>
#include <cerrno>

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

QJsonDocument RemoteControl::cmdRoadmapMigrate(const QJsonObject &req) {
    // caller_cwd absent or empty is NOT this verb's refusal to make:
    // CallerCwdContract::Required has the dispatcher refuse it with
    // `caller_cwd_required` before this handler is entered (ANTS-1404). So the
    // one case here is Unresolvable — the path was given and does not exist.
    // NoMatch (it resolves, but no open tab sits there) is not a refusal:
    // migrating a project you have no terminal open in is legitimate.
    QJsonObject refusal;
    const QString cwd =
        ants::requiredCallerCwd(m_roots, req, QStringLiteral("roadmap_migrate"), &refusal);
    if (cwd.isEmpty())
        return QJsonDocument(refusal);

    // ANTS-6771 — an op this verb does not know is refused before anything
    // else. It used to fall through to the default, and run a migration.
    const QString op = req.value(QStringLiteral("op")).toString();
    if (!op.isEmpty() && op != QLatin1String("migrate") && op != QLatin1String("deregister")
        && op != QLatin1String("init") && op != QLatin1String("reroot")
        && op != QLatin1String("rename"))
        return QJsonDocument(mcp::refusal(QStringLiteral("bad_mode"),
            QStringLiteral("roadmap_migrate: unknown op \"%1\" — expected \"migrate\" "
                           "(default), \"deregister\", \"init\", \"reroot\" or "
                           "\"rename\"").arg(op)));

    // cwd is canonical, and three later steps rest on that: it is the same
    // QFileInfo::canonicalFilePath() form registerProject() stores and
    // RoadmapSource::migratedProject() later looks up by. Were the forms to
    // diverge, step 6's re-run detection would miss, every re-run would attempt
    // a new project row, and INV-7's idempotency would fail. One canonicaliser,
    // named — run() takes an already-canonical root and does not redo it.
    const QString &root = cwd;
    const QString leaf = QDir(root).dirName();

    // 0b — ANTS-4600. The store is MACHINE-GLOBAL, so a root registered from
    // here outlives the session that asked, and every machine-wide surface
    // (`roadmap_query mode:"report" scope:"all"`) counts it forever. A session
    // scratchpad under the temp dir is exactly that: it existed when it was
    // migrated — so registerProject()'s INV-8 canonicalisation guard passed —
    // and was gone minutes later, leaving 33 duplicate items behind under a
    // path nothing can render to. See docs/standards/mcp-error-codes.md § 1;
    // `bad_path` is not it, this path is fine and is the wrong KIND of place.
    //
    // The guard is HERE and not in run(): run() takes an arbitrary storePath,
    // and its own fixtures legitimately migrate temp roots into temp stores.
    // What is refused is registering one into the shared store, which is this
    // handler's decision alone — the same reason INV-4 puts `no_project` here.
    if (RoadmapMigrateVerb::isTransientRoot(cwd)) {
        QJsonObject e;
        e[QStringLiteral("ok")]    = false;
        e[QStringLiteral("code")]  = QStringLiteral("transient_root");
        e[QStringLiteral("error")] =
            QStringLiteral("roadmap_migrate: \"%1\" is under the temporary "
                           "directory \"%2\" — a session scratchpad, not a "
                           "durable project. Migrate the real project root "
                           "instead.")
                .arg(cwd, QDir::tempPath());
        return QJsonDocument(e);
    }

    // ANTS-5086 — the exclusive half of the busy guard (ANTS-2132 § 2.10). One
    // hold per call, released on every return path by this scope's end. A dry
    // run takes none: it writes nothing a concurrent writer could lose.
    struct ExclusiveHold {
        QString root;
        bool    held = false;
        bool take(const QString &r) {
            root = r;
            held = RemoteControl::tryHoldRoadmapExclusive(
                r, RemoteControl::kRoadmapMigrationHoldWaitMs);
            return held;
        }
        ~ExclusiveHold() { if (held) RemoteControl::releaseRoadmapExclusive(root); }
    } hold;
    const bool dryRun = req.value(QStringLiteral("dry_run")).toBool(false);

    // ANTS-4617 — the inverse. Branches BEFORE the migrate request is built,
    // because deregister shares only `caller_cwd` with it: no project_name, no
    // export_slug default, no clock. It also deliberately sits AFTER the
    // ANTS-4600 transient-root guard above, so a scratchpad under the temp dir
    // is refused by the same rule on both verbs rather than being registrable
    // one way and prunable the other.
    if (req.value(QStringLiteral("op")).toString() == QLatin1String("deregister")) {
        RoadmapMigrateVerb::DeregisterRequest d;
        d.projectRoot = root;
        d.exportSlug  = req.value(QStringLiteral("export_slug")).toString();
        d.confirm     = req.value(QStringLiteral("confirm")).toBool(false);
        d.dryRun      = dryRun;
        d.holdRoot    = [&hold](const QString &rowRoot) { return hold.take(rowRoot); };
        return QJsonDocument(
            RoadmapMigrateVerb::deregister(RoadmapStore::defaultPath(), d));
    }

    // ANTS-3857 — the moved tree's root is caller_cwd's; the hold is the OLD
    // root's, whose rows change. The new root has no row, so nothing on the
    // store path can be writing it.
    if (req.value(QStringLiteral("op")).toString() == QLatin1String("reroot")) {
        RoadmapMigrateVerb::RerootRequest q;
        q.newRoot    = root;
        q.exportSlug = req.value(QStringLiteral("export_slug")).toString();
        q.confirm    = req.value(QStringLiteral("confirm")).toBool(false);
        q.dryRun     = dryRun;
        q.holdRoot   = [&hold](const QString &rowRoot) { return hold.take(rowRoot); };
        q.configMoveDir = ConfigMove::requestDir();   // ANTS-7887
        return QJsonDocument(
            RoadmapMigrateVerb::reroot(RoadmapStore::defaultPath(), q));
    }

    // ANTS-7886 — the project at caller_cwd's root takes a new slug and/or
    // name; export_slug and project_name carry the NEW values.
    if (req.value(QStringLiteral("op")).toString() == QLatin1String("rename")) {
        RoadmapMigrateVerb::RenameRequest q;
        q.root        = root;
        q.exportSlug  = req.value(QStringLiteral("export_slug")).toString();
        q.projectName = req.value(QStringLiteral("project_name")).toString();
        q.dryRun      = dryRun;
        q.holdRoot    = [&hold](const QString &rowRoot) { return hold.take(rowRoot); };
        return QJsonDocument(
            RoadmapMigrateVerb::rename(RoadmapStore::defaultPath(), q));
    }

    if (!dryRun && !hold.take(root))
        return QJsonDocument(roadmapBusyRefusal(QStringLiteral("roadmap_migrate")));

    // ANTS-4740 — op:"init", the bootstrap.
    //
    // The store is the source of truth and the file is its render, yet every
    // route INTO the store required a parseable file to already exist:
    // roadmap_migrate refused no_roadmap and so did roadmap_log op:append. So a
    // greenfield project had to hand-author a conforming ants-v1 file first —
    // markdown became primary again, briefly, at exactly the moment
    // adopt-project and start-project run.
    //
    // And the hand-authored step was the error-prone one: a mis-cased trailer
    // label is silently invisible per roadmap-format.md, so a bootstrap file
    // could migrate cleanly while dropping fields. That is the worst failure
    // available at the start of a project's life.
    //
    // It writes the skeleton and then falls through to the ordinary migrate, so
    // registration, the id_prefix row and idempotency are the SAME code path a
    // migrated project takes. Nothing here duplicates run().
    bool initialised = false;
    if (req.value(QStringLiteral("op")).toString() == QLatin1String("init")) {
        const QString existing = rcdetail::findRoadmapUnder(root);
        if (!existing.isEmpty()) {
            // Not an error the caller should paper over: op:"init" creates, and
            // a project that already has a roadmap wants the plain migrate.
            QJsonObject e;
            e[QStringLiteral("ok")]    = false;
            e[QStringLiteral("code")]  = QStringLiteral("roadmap_exists");
            e[QStringLiteral("error")] =
                QStringLiteral("roadmap_migrate op:\"init\": \"%1\" already has "
                               "a roadmap. Run roadmap_migrate with no op to "
                               "register it; init only creates one from nothing.")
                    .arg(existing);
            e[QStringLiteral("path")]  = existing;
            return QJsonDocument(e);
        }

        const QString name =
            req.value(QStringLiteral("project_name")).toString().isEmpty()
                ? leaf
                : req.value(QStringLiteral("project_name")).toString();
        const QString target = root + QStringLiteral("/ROADMAP.md");
        const QString skeleton = RoadmapMigrateVerb::initSkeleton(name);

        if (req.value(QStringLiteral("dry_run")).toBool(false)) {
            QJsonObject o;
            o[QStringLiteral("ok")]      = true;
            o[QStringLiteral("dry_run")] = true;
            o[QStringLiteral("op")]      = QStringLiteral("init");
            o[QStringLiteral("would_write")] = target;
            o[QStringLiteral("section")] = QStringLiteral("backlog");
            o[QStringLiteral("skeleton")] = skeleton;
            return QJsonDocument(o);
        }

        QSaveFile w(target);
        if (!w.open(QIODevice::WriteOnly | QIODevice::Truncate) ||
            w.write(skeleton.toUtf8()) != skeleton.toUtf8().size() ||
            !w.commit()) {
            QJsonObject e;
            e[QStringLiteral("ok")]    = false;
            e[QStringLiteral("code")]  = QStringLiteral("write_failed");
            e[QStringLiteral("error")] =
                QStringLiteral("roadmap_migrate op:\"init\": could not write "
                               "\"%1\"").arg(target);
            return QJsonDocument(e);
        }
        // Falls through to the migrate below, which registers the project.
        initialised = true;
    }

    RoadmapMigrateVerb::Request r;
    r.projectRoot = root;
    const QString nameArg = req.value(QStringLiteral("project_name")).toString();
    const QString slugArg = req.value(QStringLiteral("export_slug")).toString();
    r.projectName = nameArg.isEmpty() ? leaf : nameArg;
    r.exportSlug  = slugArg.isEmpty() ? RoadmapMigrateVerb::defaultExportSlug(leaf)
                                      : slugArg;
    // ONE clock read per call, here. run() never reads a clock — that is what
    // makes it reproducible, and it is ANTS-3765 § 2.1's "the clock is a
    // PARAMETER, not a call" held one layer further out. Qt::ISODate on a UTC
    // QDateTime yields exactly the shape history.changed_at CHECKs
    // (…THH:MM:SSZ); Qt::ISODateWithMs would add milliseconds it rejects.
    r.changedAt   = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
    r.dryRun      = req.value(QStringLiteral("dry_run")).toBool(false);
    // ANTS-4559 — forwarded VERBATIM. run() owns the [1, 2000] clamp, so a test
    // driving the seam directly is bounded identically; clamping here as well
    // would be a second answer. An absent or non-numeric value leaves the
    // Request default, which is where the 200 lives.
    r.maxNotes    = req.value(QStringLiteral("max_notes")).toInt(r.maxNotes);
    // ANTS-4992 — report scope only; the migration still runs whole.
    for (const auto elems = req.value(QStringLiteral("only_ids")).toArray(); const auto &v : elems)
        if (v.isString() && !v.toString().trimmed().isEmpty())
            r.onlyIds.append(v.toString().trimmed());
    // ANTS-4499 — the pre-migration snapshot, ON unless the caller says
    // otherwise, so a session that never thought to ask still gets one. Not
    // validated against the project root, deliberately: the store is
    // machine-global and its backup belongs beside it or on another drive, so a
    // root-relative check would refuse every correct destination.
    r.backup      = req.value(QStringLiteral("backup")).toBool(true);
    r.backupTo    = req.value(QStringLiteral("backup_to")).toString();
    // ANTS-5247 — § 2.4 rungs 2 and 3, read on every call so a changed key or
    // a newer weekly snapshot needs no relaunch of ants-mcpd. ANTS-5621 —
    // the store this call migrates, so rung 3 skips a record naming another.
    const RoadmapBackupHealth::SnapshotDest dest = RoadmapBackupHealth::snapshotDest(
        Config().claudeRoadmapSnapshotDir(), RoadmapBackupHealth::stateDir(),
        RoadmapStore::defaultPath());
    r.snapshotDir       = dest.folder;
    r.snapshotDirSource = dest.source;
    // ANTS-5287 — lifts ANTS-3765 § 2.7's mass-deletion refusal.
    r.acceptDeletions   = req.value(QStringLiteral("accept_deletions")).toBool(false);

    QJsonObject out = RoadmapMigrateVerb::run(RoadmapStore::defaultPath(), r);
    // ANTS-4740 — say the file was created. Without it an init reply is
    // byte-identical to a migrate of a roadmap that happened to be there, and a
    // caller cannot tell whether it bootstrapped or adopted.
    if (initialised) {
        out[QStringLiteral("initialised")] = true;
        out[QStringLiteral("created_path")] = root + QStringLiteral("/ROADMAP.md");
        out[QStringLiteral("section")]      = QStringLiteral("backlog");
        out[QStringLiteral("next_step")]    = RoadmapMigrateVerb::initNextStep();
        // ANTS-5671 — publish now, so the file carries the generated-file
        // notice from its first commit; without it a clone does not trigger
        // roadmap-format.md § 3.5.1's store rebuild. Called directly: this
        // handler already holds the root exclusively, and the shared hold is
        // taken by cmdRoadmapLog, not by the render itself.
        if (out.value(QStringLiteral("ok")).toBool()) {
            QJsonObject rq;
            rq[QStringLiteral("caller_cwd")] = root;
            const QJsonObject rendered = cmdRoadmapLogRender(rq).object();
            out[QStringLiteral("rendered")] =
                rendered.value(QStringLiteral("ok")).toBool();
            if (rendered.value(QStringLiteral("ok")).toBool())
                out.remove(QStringLiteral("next_call_hint"));   // ANTS-5354's: done
            else
                out[QStringLiteral("render_error")] = rendered;
        }
    }
    return QJsonDocument(out);
}

// ANTS-5086 — the roadmap busy guard (ANTS-2132 § 2.10).
//
// Process-wide rather than per RemoteControl: File → New Window builds a second
// RemoteControl whose MCP calls run on a second pair of workers, and a guard
// each window kept for itself would let the two race. An empty root takes no
// hold and is never refused; the writer that passed it refuses on its own.
//
// ANTS-4932 § 2.7 — and cross-process. ants-mcpd writes the same machine-global
// store, so a process-wide registry alone cannot see its holds. Each root also
// has a lock file, roadmap-holds/<sha1 of the root>.lock beside the store, and
// every hold is an advisory flock on it: shared for a writer, exclusive for a
// migration. The in-process counts below still order this process's own
// callers; the file lock orders the processes. The file is opened close-on-exec,
// so a child (git, rg, ctest) does not inherit the lock, and the kernel drops
// it when its holder dies, so a crash leaves no stale hold.
namespace {

struct RoadmapHolds {
    int  shared    = 0;
    bool exclusive = false;
    int  fd        = -1;   // this process's lock-file descriptor for the root
};

QMutex &roadmapHoldMutex() {
    static QMutex m;
    return m;
}

QWaitCondition &roadmapHoldReleased() {
    static QWaitCondition c;
    return c;
}

QHash<QString, RoadmapHolds> &roadmapHolds() {
    static QHash<QString, RoadmapHolds> h;
    return h;
}

// Called with the mutex held. Drops an entry nothing holds, so the map stays
// the size of what is live.
void dropIfFree(const QString &root) {
    const auto it = roadmapHolds().constFind(root);
    if (it != roadmapHolds().cend() && it->shared == 0 && !it->exclusive)
        roadmapHolds().erase(it);
}

// Opens the root's lock file, creating it and its 0700 directory. -1 when it
// cannot be opened: the hold then falls back to this process alone, which is
// the guard as it stood before ANTS-4932 and never refuses a write for it.
int openRoadmapLockFile(const QString &root,
                        const QString &suffix = QStringLiteral(".lock")) {
    const QString dir = QFileInfo(RoadmapStore::defaultPath()).absolutePath()
                        + QStringLiteral("/roadmap-holds");
    if (!QDir().mkpath(dir)) return -1;
    ::chmod(QFile::encodeName(dir).constData(), 0700);
    const QString path = dir + QLatin1Char('/') +
        QString::fromLatin1(QCryptographicHash::hash(
            root.toUtf8(), QCryptographicHash::Sha1).toHex()) +
        suffix;
    return ::open(QFile::encodeName(path).constData(),
                  O_RDWR | O_CREAT | O_CLOEXEC, 0600);
}

// Non-blocking flock; true when taken. EINTR retries.
bool tryFlock(int fd, int op) {
    for (;;) {
        if (::flock(fd, op | LOCK_NB) == 0) return true;
        if (errno != EINTR) return false;
    }
}

}  // namespace

bool RemoteControl::tryHoldRoadmapShared(const QString &root) {
    if (root.isEmpty()) return true;
    const QMutexLocker lock(&roadmapHoldMutex());
    RoadmapHolds &h = roadmapHolds()[root];
    if (h.exclusive) return false;
    if (h.shared == 0) {
        // The first writer in this process takes the shared file lock for all
        // of them; the last one out releases it.
        const int fd = openRoadmapLockFile(root);
        if (fd >= 0 && !tryFlock(fd, LOCK_SH)) {
            ::close(fd);   // another process is migrating this root
            dropIfFree(root);
            return false;
        }
        h.fd = fd;
    }
    ++h.shared;
    return true;
}

void RemoteControl::releaseRoadmapShared(const QString &root) {
    if (root.isEmpty()) return;
    const QMutexLocker lock(&roadmapHoldMutex());
    const auto it = roadmapHolds().find(root);
    if (it == roadmapHolds().end() || it->shared == 0) return;
    if (--it->shared == 0 && it->fd >= 0) {
        ::close(it->fd);   // releases the shared file lock
        it->fd = -1;
    }
    dropIfFree(root);
    roadmapHoldReleased().wakeAll();
}

bool RemoteControl::tryHoldRoadmapExclusive(const QString &root, int waitMs) {
    if (root.isEmpty()) return true;
    QMutexLocker lock(&roadmapHoldMutex());
    const QDeadlineTimer deadline(std::max(0, waitMs));
    for (;;) {
        // Looked up afresh after every wait: another root's insert can rehash.
        RoadmapHolds &h = roadmapHolds()[root];
        if (h.exclusive) {
            // Another migration of this root; waiting on it would only queue a
            // second whole-project load behind the first.
            return false;
        }
        if (h.shared == 0) {
            h.exclusive = true;
            break;
        }
        if (!roadmapHoldReleased().wait(&roadmapHoldMutex(), deadline)) {
            dropIfFree(root);
            return false;
        }
    }
    lock.unlock();

    // This process's writers are drained and refused from here on. Now the
    // other processes: their writers are waited out to the same deadline, and
    // another process's migration refuses at once, as it does in-process.
    const int fd = openRoadmapLockFile(root);
    bool taken = fd < 0;   // no lock file: this process alone decides
    while (!taken) {
        if (tryFlock(fd, LOCK_EX)) { taken = true; break; }
        // EX refused. If a shared lock is also refused, the holder is a
        // migration; otherwise it is writers, who finish.
        const int probe = openRoadmapLockFile(root);
        const bool migrating = probe >= 0 && !tryFlock(probe, LOCK_SH);
        if (probe >= 0) ::close(probe);
        if (migrating || deadline.hasExpired()) break;
        QThread::msleep(25);
    }

    lock.relock();
    RoadmapHolds &h = roadmapHolds()[root];
    if (!taken) {
        if (fd >= 0) ::close(fd);
        h.exclusive = false;
        dropIfFree(root);
        roadmapHoldReleased().wakeAll();
        return false;
    }
    h.fd = fd;
    return true;
}

void RemoteControl::releaseRoadmapExclusive(const QString &root) {
    if (root.isEmpty()) return;
    const QMutexLocker lock(&roadmapHoldMutex());
    const auto it = roadmapHolds().find(root);
    if (it == roadmapHolds().end() || !it->exclusive) return;
    it->exclusive = false;
    if (it->fd >= 0) {
        ::close(it->fd);   // releases the exclusive file lock
        it->fd = -1;
    }
    dropIfFree(root);
}

QString RemoteControl::roadmapWriterRoot(const QString &callerCwd) {
    const QString canonical = QFileInfo(callerCwd).canonicalFilePath();
    return canonical.isEmpty() ? QString() : rcdetail::rcProjectRootFor(canonical);
}

QJsonObject RemoteControl::roadmapBusyRefusal(const QString &verb) {
    return mcp::roadmapBusy(
        QStringLiteral("%1: this project's roadmap is being migrated or written "
                       "by another call; retry shortly").arg(verb));
}

RemoteControl::RoadmapWriteHold::RoadmapWriteHold(const QString &callerCwd)
    : m_root(roadmapWriterRoot(callerCwd)),
      m_held(tryHoldRoadmapShared(m_root)) {}

RemoteControl::RoadmapWriteHold::~RoadmapWriteHold() {
    if (m_held) releaseRoadmapShared(m_root);
}

// ANTS-5420 — one writer per root at a time. Shared holds stack, so they do
// not order writers among themselves, and the markdown write path is a
// read-modify-write of the whole file. The turn is an exclusive flock on a
// second per-root file, taken on a descriptor of this call's own: flock
// excludes between descriptors, so it orders this process's threads and the
// other processes alike, and the kernel drops it when its holder dies.
RemoteControl::RoadmapWriterTurn::RoadmapWriterTurn(const QString &callerCwd, int waitMs) {
    const QString root = roadmapWriterRoot(callerCwd);
    if (root.isEmpty()) return;   // the writer refuses on its own
    m_fd = openRoadmapLockFile(root, QStringLiteral(".turn.lock"));
    if (m_fd < 0) return;         // no lock file: unordered, as the holds fall back
    const QDeadlineTimer deadline(std::max(0, waitMs));
    while (!tryFlock(m_fd, LOCK_EX)) {
        if (deadline.hasExpired()) {
            ::close(m_fd);
            m_fd = -1;
            m_held = false;
            return;
        }
        QThread::msleep(5);
    }
}

RemoteControl::RoadmapWriterTurn::~RoadmapWriterTurn() {
    if (m_fd >= 0) ::close(m_fd);   // releases the turn
}
