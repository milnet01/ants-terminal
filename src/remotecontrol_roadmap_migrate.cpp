// ANTS-3833 TU 18/31 — ANTS-3855's `roadmap_migrate` handler.
// Contract: docs/specs/ANTS-3855-roadmap-migrate-verb.md § 2.1.1.
//
// The handler also dispatches the init skeleton writer, deregister and
// reroot. The roadmap lock it takes exclusive lives in
// remotecontrol_roadmap_lock.cpp (ANTS-7430).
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
// remotecontrol_internal.h IS included, for `findRoadmapUnder`. ANTS-3833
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

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonObject>
#include <QSaveFile>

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

    // ANTS-4907 — a worktree is a throwaway folder of a project the store keys
    // to its main checkout, so it is never registered as one of its own.
    // `deregister` stays, to remove a row an older build made here.
    if (const QString main = rcdetail::rcLinkedMainCheckout(root);
        !main.isEmpty() && op != QLatin1String("deregister"))
        return QJsonDocument(mcp::refusal(QStringLiteral("worktree_write"),
            QStringLiteral("roadmap_migrate: \"%1\" is a git worktree. The roadmap "
                           "store keys a project to its main checkout, at %2. Pass "
                           "caller_cwd as %2 instead; nothing was written.")
                .arg(root, main)));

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
    // ANTS-7429 — the request fields every op shares, read once.
    const bool dryRun = req.value(QStringLiteral("dry_run")).toBool(false);
    const QString nameArg = req.value(QStringLiteral("project_name")).toString();
    const QString slugArg = req.value(QStringLiteral("export_slug")).toString();

    // ANTS-4617 — the inverse. Branches BEFORE the migrate request is built,
    // because deregister shares only `caller_cwd` with it: no project_name, no
    // export_slug default, no clock. It also deliberately sits AFTER the
    // ANTS-4600 transient-root guard above, so a scratchpad under the temp dir
    // is refused by the same rule on both verbs rather than being registrable
    // one way and prunable the other.
    if (op == QLatin1String("deregister")) {
        RoadmapMigrateVerb::DeregisterRequest d;
        d.projectRoot = root;
        d.exportSlug  = slugArg;
        d.confirm     = req.value(QStringLiteral("confirm")).toBool(false);
        d.dryRun      = dryRun;
        d.holdRoot    = [&hold](const QString &rowRoot) { return hold.take(rowRoot); };
        return QJsonDocument(
            RoadmapMigrateVerb::deregister(RoadmapStore::defaultPath(), d));
    }

    // ANTS-3857 — the moved tree's root is caller_cwd's; the hold is the OLD
    // root's, whose rows change. The new root has no row, so nothing on the
    // store path can be writing it.
    if (op == QLatin1String("reroot")) {
        RoadmapMigrateVerb::RerootRequest q;
        q.newRoot    = root;
        q.exportSlug = slugArg;
        q.confirm    = req.value(QStringLiteral("confirm")).toBool(false);
        q.dryRun     = dryRun;
        q.holdRoot   = [&hold](const QString &rowRoot) { return hold.take(rowRoot); };
        q.configMoveDir = ConfigMove::requestDir();   // ANTS-7887
        return QJsonDocument(
            RoadmapMigrateVerb::reroot(RoadmapStore::defaultPath(), q));
    }

    // ANTS-7886 — the project at caller_cwd's root takes a new slug and/or
    // name; export_slug and project_name carry the NEW values.
    if (op == QLatin1String("rename")) {
        RoadmapMigrateVerb::RenameRequest q;
        q.root        = root;
        q.exportSlug  = slugArg;
        q.projectName = nameArg;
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
    if (op == QLatin1String("init")) {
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
                               "register it; init only creates one from nothing. "
                               "A file that is not in the project's root must first "
                               "be named as `roadmap` with project_settings.")
                    .arg(existing);
            e[QStringLiteral("path")]  = existing;
            return QJsonDocument(e);
        }

        const auto refuse = [](const char *code, const QString &error) {
            return QJsonDocument(QJsonObject{{QStringLiteral("ok"), false},
                                             {QStringLiteral("code"), QLatin1String(code)},
                                             {QStringLiteral("error"), error}});
        };
        // A registered project with its file gone: migrating the skeleton over
        // its rows would replace the section intros the store holds.
        if (QFile::exists(RoadmapStore::defaultPath())) {
            RoadmapStore store(RoadmapStore::defaultPath());
            QString storeErr;
            if (!store.open(&storeErr))
                return refuse("store_failed",
                              QStringLiteral("roadmap_migrate op:\"init\": %1").arg(storeErr));
            const auto held = store.readProjectByRoot(root, &storeErr);
            if (held)
                return refuse("roadmap_exists",
                              QStringLiteral("roadmap_migrate op:\"init\": the store already "
                                             "holds project \"%1\" at \"%2\". Write its file "
                                             "again with roadmap_log op:\"render\".")
                                  .arg(held->exportSlug, root));
            if (!storeErr.isEmpty())
                return refuse("store_failed",
                              QStringLiteral("roadmap_migrate op:\"init\": %1").arg(storeErr));
        }

        const QString name = nameArg.isEmpty() ? leaf : nameArg;
        const QString target = root + QStringLiteral("/ROADMAP.md");
        const QString skeleton = RoadmapMigrateVerb::initSkeleton(name);
        // A dangling link passes the check above, and the write would follow it
        // and create its target, wherever that is.
        if (QFileInfo(target).isSymLink())
            return refuse("bad_path",
                          QStringLiteral("roadmap_migrate op:\"init\": \"%1\" is a "
                                         "symlink; remove it first").arg(target));

        if (dryRun) {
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
    r.projectName = nameArg.isEmpty() ? leaf : nameArg;
    r.exportSlug  = slugArg.isEmpty() ? RoadmapMigrateVerb::defaultExportSlug(leaf)
                                      : slugArg;
    // ONE clock read per call, here. run() never reads a clock — that is what
    // makes it reproducible, and it is ANTS-3765 § 2.1's "the clock is a
    // PARAMETER, not a call" held one layer further out. Qt::ISODate on a UTC
    // QDateTime yields exactly the shape history.changed_at CHECKs
    // (…THH:MM:SSZ); Qt::ISODateWithMs would add milliseconds it rejects.
    r.changedAt   = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
    r.dryRun      = dryRun;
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
    // A refused init takes its skeleton back, or the retry is refused as
    // roadmap_exists. Kept where the store already holds the project.
    if (initialised && !out.value(QStringLiteral("ok")).toBool()) {
        bool held = false;
        if (QFile::exists(RoadmapStore::defaultPath())) {
            RoadmapStore store(RoadmapStore::defaultPath());
            QString err;
            held = !store.open(&err) || store.readProjectByRoot(root, &err) || !err.isEmpty();
        }
        if (!held) {
            QFile::remove(root + QStringLiteral("/ROADMAP.md"));
            initialised = false;
        }
    }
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
