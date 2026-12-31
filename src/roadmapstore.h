// ANTS-3756 — the roadmap store: engine, location, schema and connection
// pragmas. Spec: docs/specs/ANTS-3756-roadmap-store-schema.md
//
// The store is PRIMARY, not a cache. It lives under XDG_DATA_HOME (never a
// cache path) and its only rebuild path is the export (ANTS-3761), which is
// why it is created with synchronous=FULL and mode 0600.
#pragma once

#include <QDate>          // ANTS-4501 — the report's window + age readers
#include <QHash>
#include <QJsonObject>
#include <QMap>           // ANTS-4501 — ReportCounts' by-status / by-kind tallies
#include <QSet>           // ANTS-4628 — the transaction's written-item set
#include <QJsonValue>
#include <QSqlDatabase>
#include <QString>
#include <QStringList>
#include <cstdint>
#include <functional>
#include <optional>

namespace RoadmapExport { struct StoreHandle; }
namespace RoadmapParse { struct Priority; }
struct RoadmapStoreTestAccess;
class QSqlQuery;

class RoadmapStore {
public:
    // INV-14 — the history bound is store-wide and INJECTABLE. The production
    // figure is 250 MiB; a test that reached it honestly would take minutes and
    // a disk, so the bound is a constructor parameter. A cap reachable only in
    // production is a cap nothing exercises.
    static constexpr qint64 kDefaultHistoryCapBytes = 250LL * 1024 * 1024;

    // Schema version carried in PRAGMA user_version — the shape of THESE
    // TABLES. The export's `meta` record carries its own, independent number
    // (RoadmapExport::kExportSchemaVersion): it describes the JSONL record
    // shape, and ANTS-3781 § 2.3 held the two apart so a table-shape bump does
    // not invalidate every export ever written.
    //
    // 1 → 2 by ANTS-3815, which adds project.source_format and the first rung of
    // upgradeLadder() below. A store at a version ABOVE this one is refused
    // outright rather than opened read-only (ANTS-3756 § 2.3) — reachable for
    // the first time at this bump, because launch.sh can leave an older binary
    // on disk.
    //
    // 2 → 3 by ANTS-4622 § 2.2, which adds the `message` table and its two
    // indexes. Unlike ANTS-3815's rung this one adds no COLUMN, so the rung can
    // issue the very statements createSchema() issues rather than an ALTER that
    // approximates them — kMessageTableDdl and its two index constants live in
    // roadmapstore.cpp's anonymous namespace and are shared by both call sites,
    // which makes ANTS-3781 INV-8 hold by construction and not by discipline.
    //
    // 3 → 4 by ANTS-5366 § 2.1, which appends project.deregistered_at so a
    // deregistered project keeps its row: its mailbox stays reachable and
    // SQLite never reuses its project_id (ANTS-5483).
    //
    // 4 → 5 by ANTS-4513 § 4.1, which adds `feedback_reporter`,
    // `feedback_finding` and the triage index: the feedback corpus moves into
    // the store. Whole new tables, so rung 3's shared-constant shape.
    //
    // 5 → 6 by ANTS-7888 § 2.1, which adds `project_alias`: a renamed
    // project's old slugs, so mail to them still arrives.
    static constexpr int kSchemaVersion = 6;

    // ANTS-5366 § 2.3 — whether a project reader returns a DEREGISTERED row.
    // The default hides it, so a reader added later fails closed: a departed
    // project has a mailbox and no roadmap.
    enum class Visibility : std::uint8_t { Registered, IncludeDeregistered };


    // INV-16 — the write deadline, in ms, matching ConfigWriteLock's rather
    // than introducing a second timeout constant. One number covers both the
    // connection pragma and enableWal()'s own retry.
    static constexpr int kBusyTimeoutMs = 5000;

    // Switch `db` to WAL, with a bounded retry for concurrent openers.
    static bool enableWal(QSqlDatabase &db, QString *error, int timeoutMs = kBusyTimeoutMs);

    // The bulk deadline, for a writer that KNOWS it may queue behind a long
    // transaction — migration (ANTS-3757) and export. 30 s is RetroDB's
    // figure, arrived at there after "database is locked" under concurrent
    // bulk jobs. INV-16 is unchanged by it: both profiles still fail and
    // report at their deadline, neither retries silently. A single 30 s
    // deadline everywhere was rejected — an interactive roadmap edit that
    // hangs for half a minute before erroring reads as a freeze, not an error.
    static constexpr int kBulkBusyTimeoutMs = 30000;

    // Which deadline and cache profile a connection opens with.
    enum class Access : std::uint8_t { Interactive, Bulk };

    // Bounds the WAL sidecar, which otherwise keeps whatever high-water mark
    // one large transaction gave it. Connection-scoped despite reading like a
    // file setting — measured (set, reconnect, read back: -1).
    static constexpr qint64 kJournalSizeLimitBytes = 64LL * 1024 * 1024;

    // Page cache for the Bulk profile only, in KiB. Interactive stays on
    // SQLite's 2 MiB default so ANTS-3761 INV-12's 4 MiB export budget holds.
    static constexpr int kBulkCacheKiB = 16 * 1024;

    explicit RoadmapStore(QString dbPath = QString(),
                          qint64 historyCapBytes = kDefaultHistoryCapBytes,
                          Access access = Access::Interactive);
    ~RoadmapStore();

    RoadmapStore(const RoadmapStore &) = delete;
    RoadmapStore &operator=(const RoadmapStore &) = delete;

    // INV-7 — GenericDataLocation + "/ants-terminal/roadmap.sqlite", never a
    // cache root. GenericDataLocation and not AppDataLocation: there is no
    // setOrganizationName in src/, so AppDataLocation resolves to a directory
    // with a space in it that no other writer in this project uses.
    static QString defaultPath();

    // ANTS-4499 — the rolling pre-migration snapshot beside the live store.
    // Since ANTS-5247, roadmap_migrate puts it beside the store its run()
    // opened, and only after the configured and recorded folders (ANTS-3855
    // § 2.4); this names the file for the live store.
    //
    // Deliberately NOT named `roadmap-*.sqlite`. That glob is what
    // tools/roadmap-store-backup.sh prunes to its KEEP limit, so a matching
    // name would sit in the weekly rotation and quietly cost it one snapshot.
    static QString defaultSnapshotPath();

    bool open(QString *error = nullptr);
    bool isOpen() const { return m_db.isOpen(); }

    // ANTS-7392 — a cheap, exact sign that the store changed: SQLite's
    // data_version moves when ANOTHER connection commits, total_changes() when
    // this one writes. Both restart with a connection, so openSerial tells two
    // opens apart. Equal witnesses mean the same store content.
    struct ChangeWitness {
        quint64 openSerial   = 0;
        qint64  dataVersion  = 0;
        qint64  totalChanges = 0;
        bool operator==(const ChangeWitness &) const = default;
    };
    std::optional<ChangeWitness> changeWitness() const;
    // ANTS-7392 — unique per instance; never reused within a process.
    QString connectionName() const { return m_connName; }

    // ANTS-4499 — a consistent snapshot of the store, safe to take while a live
    // Ants holds a connection.
    //
    // The store runs in WAL, so a plain file copy is NOT a backup: it misses
    // everything still in the `-wal` and the result looks right, which is the
    // trap the reporting session documented. `VACUUM INTO` is SQLite's own
    // answer and runs through QSqlQuery, so this costs no build dependency on
    // sqlite3.h — the QSQLITE driver owns that, and Qt wraps the C backup API
    // nowhere.
    //
    // Writes to a temp path and renames, so a caller never observes a partial
    // snapshot at destPath. No separate integrity_check, unlike
    // tools/roadmap-store-backup.sh: that script uses `.backup`, which copies
    // pages verbatim and can therefore carry corruption across intact, where
    // VACUUM INTO rebuilds the database through the SQL layer and fails loudly
    // instead. CANNOT run inside a transaction — SQLite refuses — so a caller
    // takes the snapshot before it calls begin().
    bool snapshotTo(const QString &destPath, QString *error = nullptr);
    // ANTS-6649 row 153 — TEST ONLY. Runs just before snapshotTo()'s VACUUM
    // INTO, with the temp path it writes. An empty function clears it.
    static void setBeforeVacuumHookForTest(std::function<void(const QString &)> hook);

    // ANTS-3765 § 2.3 — explicit transaction control, so a caller can make one
    // project one transaction. putItem()'s self-committing shape made that
    // unexpressible in both directions: SQLite refuses a nested BEGIN, so a
    // wrapper's first putItem() failed and the migration wrote nothing; drop
    // the wrapper and a failure at item 400 of 600 leaves 399 committed.
    // QSqlDatabase::transaction() is deliberately not used — that driver emits
    // a DEFERRED `BEGIN` (checked with `strings` on libqsqlite.so), which takes
    // its write lock at the first write and can therefore fail SQLITE_BUSY
    // mid-load, against a design whose whole concurrency story is the lock
    // being held from the start (§ 2.5, INV-16).
    //
    // The flag is a member because SQLite exposes autocommit state through
    // sqlite3_get_autocommit(), which QSqlDatabase does not surface.
    bool begin(QString *error = nullptr);     // BEGIN IMMEDIATE; refuses to nest
    bool commit(QString *error = nullptr);    // refuses when none is open
    bool rollback(QString *error = nullptr);  // refuses when none is open

    // ANTS-4628 — the item_pks written since the last begin().
    // RoadmapWrite::commitAndRender passes this to the render as the Layman
    // gate's scope (ANTS-3758 § 2.5), so a write is judged by the items it
    // touched rather than by everything the project happens to owe.
    //
    // Recorded HERE rather than declared by each write op, and that is the
    // whole reason the mechanism is shaped this way: there are ten of those
    // ops, and one that forgot to declare what it touched would present an
    // EMPTY scope — a write that silently skips the gate altogether, which is
    // strictly worse than the whole-project gating this replaced. A writer
    // cannot forget to record when the recording is inside the writer.
    //
    // Cleared by begin() and NOT by commit()/rollback(): the one reader runs
    // between the mutation and the commit, so clearing at the end would empty
    // the set before it is read. Outside a transaction it holds whatever the
    // last writes put there, and nothing asks.
    const QSet<qint64> &itemsWrittenSinceBegin() const { return m_writtenItems; }
    bool inTransaction() const { return m_inTransaction; }

    // ANTS-3765 § 2.2 — which deadline and cache profile this connection
    // opened with. A migration against an Interactive store is REFUSED rather
    // than run: a 5 s deadline against a migration-sized transaction fails
    // *sometimes*, which is the worst available behaviour.
    Access access() const { return m_access; }

    // INV-15 — did THIS open create the schema? Two processes opening a store
    // that does not exist must produce exactly one creator, and after the fact
    // the winner and the loser are otherwise indistinguishable: both end with
    // user_version = kSchemaVersion and one set of tables. Without this the CREATE TABLE IF
    // NOT EXISTS design the invariant forbids passes its own test.
    bool createdSchema() const { return m_createdSchema; }
    QString path() const { return m_path; }

    // ANTS-3781 § 2.1 — the upgrade ladder. One rung of it: the statements that
    // take a store from version `to - 1` to version `to`, in the order given.
    struct Upgrade {
        int to = 0;
        QStringList statements;
    };

    // Climbs `from` to `to`, applying exactly one rung per version step, and
    // stamps `PRAGMA user_version = to` once after the last rung.
    //
    // TWO PASSES, and the split is the contract rather than an implementation
    // detail (INV-2). Pass one validates the WHOLE range and executes nothing:
    // every version in (from, to] must have exactly one rung, and any other
    // count refuses naming that version. Pass two then runs the rungs in
    // ascending version order. A single pass that looked each rung up as it
    // reached it would run rung 2's statements before discovering rung 3 was
    // missing.
    //
    // PRECONDITION: the caller has an open transaction. This function neither
    // begins nor commits one — a half-applied upgrade to a store whose only
    // rebuild path is the export is the worst outcome available, so the
    // atomicity belongs to one owner and that owner is createSchema(). The
    // stamp is durable only when the caller commits. There is no runtime guard
    // for the precondition: QSqlDatabase does not surface
    // sqlite3_get_autocommit() (the same limitation m_inTransaction exists
    // for), so the check cannot be made without inventing a second one.
    //
    // Degenerate arguments, IN THIS ORDER, because two of the rules overlap and
    // the order is what makes the result single-valued:
    //   1. `from < 1` REFUSES, whatever `to` is. Version 0 is a store with no
    //      schema at all and creating one is the DDL's job, not a rung's; a
    //      negative version is a corrupt pragma. This arm is why createSchema()
    //      can route every non-zero version here and still fail legibly.
    //   2. otherwise `from >= to` is an empty climb — nothing validated,
    //      nothing run, nothing stamped, returns true. Note this makes a
    //      DOWNGRADE range a silent no-op rather than a refusal; refusing a
    //      downgrade is createSchema()'s `version > kSchemaVersion` arm and
    //      stays there.
    //   3. otherwise the two passes above run over `(from, to]`.
    // `to` is NOT compared to kSchemaVersion — a test climbs past it by design
    // (INV-1), and this function's job is the climb, not the policy.
    // Rungs whose TARGET VERSION (Upgrade::to) falls outside the climbed range
    // are ignored. A rung with an empty `statements` list is legal — it
    // satisfies the exactly-one-rung requirement for its version without
    // running SQL; the version still moves only at the final stamp, never per
    // rung.
    //
    // `from` is trusted rather than re-read. Not because a re-read would race —
    // inside the caller's write lock it could not — but because the version is
    // an argument for the same reason the ladder is: a function that read its
    // own starting point could only ever be tested against a store already at
    // it.
    //
    // Public, and taking its ladder as an argument, for the reason
    // kDefaultHistoryCapBytes is a constructor parameter (INV-14): at
    // kSchemaVersion 1 the production ladder WAS empty, so a ladder reachable
    // only from production was one nothing could exercise until the first bump.
    // The argument survives the bump — a test still climbs past kSchemaVersion
    // with a ladder of its own (INV-1).
    static bool applyUpgrades(QSqlDatabase &db, int from, int to,
                              const QVector<Upgrade> &ladder, QString *error = nullptr);

    // The production ladder — one rung per version step, landing on the version
    // it climbs TO. ANTS-3815 supplied the first, and every rung is written FROM
    // the DDL diff its bump made rather than from the shape intended (ANTS-3781
    // § 2.1's obligation on whoever bumps); ANTS-3815 INV-3 is what proves the
    // two agree.
    //
    // A public static and not a file-scope object in the .cpp: INV-4's
    // completeness check compiles into another translation unit, and a ladder
    // that check cannot reach leaves the missing-rung case — the one INV-2
    // refuses at runtime — with nothing checking for it at build time, which is
    // the whole point of having INV-4.
    static const QVector<Upgrade> &upgradeLadder();

    // INV-8 — a project is keyed on its CANONICAL root. A path that cannot be
    // canonicalised is REFUSED, never stored: QFileInfo::canonicalFilePath()
    // returns an empty string for a non-existent path, and '' under
    // `root TEXT UNIQUE` would fuse every such project into one.
    //
    // ANTS-5366 § 2.4 — a root whose row is deregistered is revived: its
    // deregistered_at is cleared and the same project_id returned.
    std::optional<qint64> registerProject(const QString &root, const QString &name,
                                          const QString &exportSlug,
                                          QString *error = nullptr);

    // ANTS-4622 § 2.1 — resolve an export_slug to its project. The recipient
    // half of projectIdForRoot below, and it lives here for the same reason:
    // RoadmapRender INV-11 keeps project-row reads in ONE owner, so a handler
    // that hand-rolled `SELECT project_id FROM project WHERE export_slug = ?`
    // would be a second reader of the same row. nullopt = no such project,
    // which the mailbox surfaces as `unknown_project`. A DEREGISTERED project
    // is returned on purpose (its mailbox stays reachable, ANTS-5366);
    // readProject*() is the call that hides it.
    std::optional<qint64> projectIdForSlug(const QString &exportSlug,
                                           QString *error = nullptr) const;

    // ANTS-7888 § 2.4 — resolve a mail recipient: the project whose
    // export_slug is `slug`, else the project holding `slug` as an alias (a
    // slug it had before a rename). nullopt with an empty *error = no such
    // slug; nullopt with an error = the read failed. A deregistered project is
    // returned, as projectIdForSlug() returns it. projectIdForSlug() stays
    // exact: only mail answers to an old name.
    struct SlugTarget {
        qint64  projectId = 0;
        QString exportSlug;      // the project's CURRENT slug
        bool    viaAlias = false;
    };
    std::optional<SlugTarget> resolveSlugOrAlias(const QString &slug,
                                                 QString *error = nullptr) const;

    // ANTS-4622 § 2.3 — resolve a root to its project WITHOUT registering it.
    // registerProject() is upsert-shaped, so a verb that used it merely to
    // learn the caller's id would silently register any root it was handed —
    // which is the machine-global-store hazard ANTS-4600's guard exists for.
    // nullopt = not registered, which the mailbox surfaces as `no_project`. A
    // DEREGISTERED root is returned on purpose, as projectIdForSlug() does;
    // readProject*() is the call that hides it. Canonicalises its argument, so
    // it takes the same form registerProject() stores.
    std::optional<qint64> projectIdForRoot(const QString &root,
                                           QString *error = nullptr) const;
    // ANTS-5620 — the registered project whose root is `path` or the nearest
    // directory above it, so a tab whose shell sits in a subdirectory still
    // finds its project. Read-only, like projectIdForRoot(): it never
    // registers. nullopt = under no root in the table (or a query failed); a
    // deregistered root counts, because it goes through projectIdForRoot().
    std::optional<qint64> projectIdContaining(const QString &path,
                                              QString *error = nullptr) const;

    // ANTS-3796 § 2.3 — `position` is a required parameter and not a setter,
    // unlike setSectionIntro()/setSectionSource(): those columns are nullable
    // and were added to a shipped signature, this one is NOT NULL with no
    // default, so an insert omitting it could not succeed and a setter would be
    // unreachable. Placed BEFORE the defaulted parentId deliberately — every
    // existing call site then fails to compile rather than silently rebinding
    // its parent argument onto the new parameter.
    std::optional<qint64> addSection(qint64 projectId, const QString &slug,
                                     const QString &title, int level, int position,
                                     std::optional<qint64> parentId = std::nullopt,
                                     QString *error = nullptr);

    struct ItemWrite {
        qint64 projectId = 0;
        QString id;
        QString idOrigin = QStringLiteral("parsed");
        QString status;
        QString headline;
        QString kind;
        QString source;
        QString layman, resolution, body, milestone;
        std::optional<int> priority;
        QString visibility = QStringLiteral("public");
        QString created, lastModified, shipped;
        // ANTS-3767 — the three JSON columns had a DDL column each and no way
        // to reach them, so through the public API they could only ever hold
        // their defaults. `lanes`/`evidence` are the `Lanes:`/`Evidence:` lines
        // (roadmap-data-model.md § 4.1); `extras` is § 4.3's extension tail.
        // All three are canonicalised on the way in — § 2.3's rule is about the
        // STORED bytes, so it binds every writer, not just the export.
        QStringList lanes, evidence;
        QJsonObject extras;
        QJsonObject provenance;
        // ANTS-4079 § 2.5 — READ-ONLY. The item's authored links, type -> ids:
        // its relationship rows in insertion order, then any id kept in
        // extras.unresolved_links. readItem() / readItems() fill it so every
        // render of the item writes its link lines; putItem() ignores it.
        QMap<QString, QStringList> authoredLinks;
        // INV-20 — an item is filed by its element row, and putItem() creates
        // exactly one. There is no item.section column: order and filing live
        // once, in element.
        qint64 sectionId = 0;
        int position = 0;
    };
    std::optional<qint64> putItem(const ItemWrite &w, QString *error = nullptr);

    // ANTS-8039 — the item's priority: the band in its `priority` column and
    // the reason under this key of `extras`. A band of 0 is no priority.
    static constexpr const char *kPriorityReasonKey = "priority_reason";
    static RoadmapParse::Priority priorityOf(const ItemWrite &w);
    // Puts `p` on an item not written yet.
    static void setPriorityOf(ItemWrite &w, const RoadmapParse::Priority &p);
    // Writes both halves of a stored item's priority; band 0 clears them. Two
    // field writes, so call it inside a transaction.
    bool setItemPriority(qint64 itemPk, const RoadmapParse::Priority &p,
                         const QString &provenance, QString *error = nullptr);

    // INV-10 — provenance is per FIELD in both directions: writing `headline`
    // sets provenance.headline to `asserted` and leaves every other key alone.
    bool setItemField(qint64 itemPk, const QString &field, const QString &value,
                      QString *error = nullptr);

    // ANTS-3765 § 2.4 — the same write, with the provenance value as a
    // parameter. `asserted` is right for a human edit and wrong for every write
    // migration makes: it records `migrated` and `defaulted` (ANTS-3757
    // § 2.7–2.9), and losing that distinction collapses the migrated-versus-
    // asserted difference the model's § 3.1 write-tier gate rests on. An
    // overload, so the 3-argument form keeps its meaning and INV-10 is
    // untouched.
    bool setItemField(qint64 itemPk, const QString &field, const QString &value,
                      const QString &provenance, QString *error = nullptr);

    // ANTS-3765 § 2.6 — writes SQL NULL. putItem() binds an empty `body` as
    // NULL while setItemField() binds the QString it is given, so `''` and NULL
    // are the same call there; without this the same logical state has two
    // representations depending on which path last touched it, and ANTS-3761's
    // INV-2 column diff sees a difference where there is none.
    bool clearItemField(qint64 itemPk, const QString &field, const QString &provenance,
                        QString *error = nullptr);

    // INV-6 — `relates-to` is symmetric and stored ONCE, normalised on stable
    // identity (export_slug, id_fold) — never on a rowid, which a rebuild
    // reassigns. Normalisation applies only when both endpoints resolve.
    bool relateItems(const QString &type, qint64 srcPk, qint64 dstPk,
                     QString *error = nullptr);
    bool relateCrossProject(const QString &type, qint64 srcPk,
                            const QString &dstProject, const QString &dstIdFold,
                            QString *error = nullptr);
    // ANTS-4079 § 2.1 — the third row form, for `specified-by`: the target is a
    // document path, not an item.
    bool relateDocument(const QString &type, qint64 srcPk, const QString &dstPath,
                        QString *error = nullptr);

    // ANTS-4079 § 2.2 — where a link target lives. `itemPk` is set when the store
    // holds the item; otherwise `projectId` / `exportSlug` name the project whose
    // prefix the id carries, which may be the caller's own.
    struct LinkTarget {
        std::optional<qint64> itemPk;
        qint64 projectId = 0;
        QString exportSlug;
        QString idFold;
    };
    // nullopt with `error` clear: no project holds the id, and none holds an id
    // with its prefix (everything before the last '-'). The prefix is read from
    // the ids items hold, not from id_prefix, which migration writes only
    // when it allocates.
    // An id held by several projects resolves to the caller's own, and is an
    // error otherwise.
    // `queryFailed` tells a failed read from an id several projects hold; both
    // set `error`.
    std::optional<LinkTarget> resolveLinkTarget(qint64 callerProjectId, const QString &id,
                                                QString *error = nullptr,
                                                bool *queryFailed = nullptr) const;
    // One authored edge, by its row form. nullopt on an SQL error.
    std::optional<bool> hasRelation(const QString &type, qint64 srcPk,
                                    const LinkTarget &dst, QString *error = nullptr) const;
    // Rows deleted, or -1 on an SQL error.
    int unrelate(const QString &type, qint64 srcPk, const LinkTarget &dst,
                 QString *error = nullptr);

    // ANTS-4079 § 2.4 — every row naming the item, both directions. A reverse
    // row matches `dst_pk`, or the cross-project (dst_project, dst_id_fold) pair
    // naming it from another project. `id` is the far end's display id (its
    // prefix case restored where the store can see it); `path` is set instead
    // for a `specified-by` row; `status` is empty where the far end is unfiled.
    struct LinkRow {
        QString type;
        bool reverse = false;
        QString id, path, status;
        std::optional<qint64> farPk;
    };
    std::optional<QVector<LinkRow>> linksFor(qint64 itemPk, QString *error = nullptr) const;
    // ANTS-4079 § 2.2 — every item-to-item edge of one type, across the whole
    // store, with cross-project rows that name a filed item resolved to it.
    std::optional<QVector<QPair<qint64, qint64>>> edgesOfType(const QString &type,
                                                              QString *error = nullptr) const;
    // ANTS-3810 § 2.2 — the rows of `type` with dst_project set that
    // edgesOfType()'s cross-project branch does NOT return, on the same exact
    // keys: the far project absent, or present with no item at dst_id_fold. So
    // a row is walked or counted, never both and never neither. nullopt on an
    // SQL error.
    std::optional<int> unresolvedEdgeCount(const QString &type,
                                           QString *error = nullptr) const;
    // ANTS-5381 — a SHA-256 over every row a render reads for one project: its
    // project row, sections, items and elements, each column in table order.
    // Equal digests mean the store has not changed for that project, so a
    // drifted file whose store digest still matches its publish stamp was moved
    // by the renderer. nullopt on an SQL error. The last digest taken outside a
    // transaction is returned again while writeMark() has not moved (ANTS-7960).
    std::optional<QByteArray> contentDigest(qint64 projectId,
                                            QString *error = nullptr) const;
    // How many digests were read from the rows. For tests.
    int contentDigestReads() const { return m_digestReads; }
    // ANTS-6916 — moves whenever the store may have changed: PRAGMA
    // data_version for another connection's commit, total_changes() for a row
    // this connection wrote (data_version ignores those, and one process
    // shares one connection). Two equal readings mean nothing was written in
    // between. nullopt on an SQL error.
    using WriteMark = std::pair<qint64, qint64>;
    std::optional<WriteMark> writeMark(QString *error = nullptr) const;
    // ANTS-4079 § 2.6 — make one item's CONVERTED rows match `body`. Its
    // specified-by rows are replaced by the body's Spec: paths. A relates-to row
    // touching it is kept while either endpoint's body declares the pair and
    // deleted once neither does; a cross-project one this body owns follows
    // this body alone. A Dependencies: value no row can hold is appended to
    // `unconverted`. Runs inside the caller's transaction.
    bool syncConvertedLinks(qint64 itemPk, const QString &body, QStringList *unconverted,
                            QString *error = nullptr);

    // INV-14 — below the cap nothing is ever evicted; at the cap the history
    // write FAILS AND REPORTS while the item write it accompanies still
    // succeeds. A silently dropped revision is indistinguishable from one that
    // never happened.
    bool appendHistory(qint64 itemPk, const QString &changedAt, int seq,
                       const QString &field, const QString &oldValue,
                       const QString &newValue, QString *error = nullptr);
    // ANTS-5046 — nullopt when the measure fails. Inside a transaction opened
    // by begin() the table is summed once and appendHistory() adds to that
    // total (ANTS-3756 § 4); outside one every call sums, since another
    // connection may have written.
    std::optional<qint64> historyBytes() const;
    // ANTS-5046 — how many times the history table has been summed: the
    // observable for ANTS-3756 § 4's running-total rule.
    int historyMeasureCount() const { return m_historyMeasures; }
    qint64 historyCapBytes() const { return m_historyCap; }

    // ANTS-3822 § 2.3.1 — would writing `bytes` more history bytes cross the
    // cap? THE comparison appendHistory() makes, exposed so two writers can ask
    // it in advance instead of each re-deriving it.
    //
    // Both terms were already public and the predicate still could not be
    // reproduced safely: comparing historyBytes() against the cap alone is
    // wrong, because at the moment of a refusal the STORED bytes are still
    // below the cap in every case except an exact landing — so the naive form
    // reads a genuine cap refusal as "some other failure", which is the branch
    // that aborts the caller's whole write. The migration loader carried that
    // reasoning in a comment on a private method; ANTS-3822's consumer path
    // needs the same answer, and a second copy of a comparison this easy to get
    // backwards is the wrong way to give it one.
    //
    // `bytes` is a SUM over an operation's rows, not one row's: ANTS-3822 § 2.3
    // asks once for the whole op, because a per-row question lets a long
    // old_value be refused while a shorter later row for the same item still
    // fits — leaving a revision holding some of its fields and claiming all.
    bool historyWouldExceedCap(qint64 bytes) const {
        // ANTS-7337 — the history text is stored in the database, so the
        // database's size bounds it: while that bound fits, no sum is needed.
        if (const auto bound = storeBytes(); bound && *bound + bytes <= m_historyCap)
            return false;
        // ANTS-5046 — fails closed: an unmeasured history is not an empty one.
        const auto stored = historyBytes();
        return !stored || *stored + bytes > m_historyCap;
    }
    // ANTS-7337 — the database's size as this connection sees it, own
    // uncommitted pages included (page_count × page_size); nullopt on failure.
    std::optional<qint64> storeBytes() const;

    // --- ANTS-3765 § 2.4 — what the migration load half needs -----------------
    // Every method here is traceable to the section that needs it, and that
    // traceability is the contract: an operation a later section names with no
    // method to perform it is a defect in the list, because the only other way
    // to perform it is raw SQL at the call site — which would make the loader a
    // third producer of these rows after putItem() and ANTS-3761's rebuild.
    //
    // Only setLegend(), addElement(kind='table') and setElementPayload() on a
    // table canonicalise. Stated per method rather than as a blanket rule:
    // setSectionIntro() writes prose,
    // raiseIdHighWater() writes an integer, and narration payload is prose that
    // § 2.3 forbids canonicalising ("undefined rather than merely wasteful").

    // --- writers ---

    // section.intro — addSection() has no argument for it. Stored VERBATIM.
    bool setSectionIntro(qint64 sectionId, const QString &intro, QString *error = nullptr);

    // ANTS-3782 § 2.2 — section.source_path, which source file this section was
    // read from. nullopt writes SQL NULL and means the live roadmap.
    //
    // A separate setter rather than a wider addSection(), exactly as
    // setSectionIntro() is: ANTS-3765 § 2.6 resolves a section and then writes
    // the fields that differ, so the write has to reach an EXISTING row, which
    // an INSERT-only addSection() cannot offer.
    //
    // An ENGAGED optional holding an empty string stores '' and does NOT fold
    // to NULL — which is where this parts company with setSectionIntro()
    // directly above. '' is a meaningless intro and a WRONG source path, so
    // folding it would make "unplaceable, stored anyway" read back as "the live
    // roadmap" and collapse the one distinction the optional exists to carry.
    // RoadmapMigrateLoad::load() never produces the value (ANTS-3782 § 2.4
    // refuses it first), so this binds a second caller rather than that one.
    bool setSectionSource(qint64 sectionId, const std::optional<QString> &sourcePath,
                          QString *error = nullptr);

    // § 2.6's section update: addSection() is INSERT-only and a re-run can
    // change a heading's title, level or parent. Takes the whole tuple — they
    // come from one PlannedSection and a partial update has no meaning.
    bool updateSection(qint64 sectionId, const QString &title, int level,
                       int position, std::optional<qint64> parentId,
                       QString *error = nullptr);

    // ANTS-4070 § 2.1 — the one store addition both section-scoped ops need.
    // A section's slug is DERIVED on import, from its heading and from which
    // file it was read from, so an operation that changes either input must
    // rewrite it: otherwise the next re-import derives a slug the store does
    // not hold, findSection() misses, and addSection() adds a SECOND section
    // beside the first while the loader retains the original.
    //
    // Separate from updateSection() rather than a seventh element of its tuple
    // because that tuple is one PlannedSection's worth of fields and the
    // migration's re-run path passes it whole; a slug argument there would have
    // every existing caller restating a value it has no opinion about.
    //
    // `slug` is UNIQUE (project_id, slug), so a collision fails here rather
    // than being disambiguated — uniqueSlug() resolves ties in DOCUMENT order,
    // and a suffix invented at write time can differ from the one the next
    // import assigns. The callers refuse a collision before reaching this.
    bool setSectionSlug(qint64 sectionId, const QString &slug,
                        QString *error = nullptr);

    // element rows that are NOT items. Refuses kind='item' outright rather than
    // letting the DDL CHECK decide, so putItem()/fileItem() stay the only ways
    // an item is filed (INV-10, INV-20).
    bool addElement(qint64 sectionId, int position, const QString &kind,
                    const QString &payload, QString *error = nullptr);

    // ANTS-3809 § 2.2 — the read-modify-write `bundle_row` needs and the
    // declared surface could not express: addElement() is INSERT-only,
    // clearSectionElements() is the whole section, and ElementRow carries no
    // element id, so there was no way to reach ONE element's payload.
    //
    // Keyed on (section_id, position) because that pair is UNIQUE and is what
    // listElements() already hands back; exposing an element_id would be a
    // wider surface than one op needs (§ 5). Takes no `kind`: the row's own
    // kind decides whether the payload is canonicalised, exactly as
    // addElement() does for the kind it was given.
    //
    // Refuses kind='item' for addElement()'s reason rather than its check —
    // that one rejects its `kind` ARGUMENT, this one the row already there —
    // so putItem()/fileItem() stay the only ways an item is filed (INV-10,
    // INV-20). Refuses a (section_id, position) with no row: there is nothing
    // to modify, and inserting instead would make this a second addElement()
    // that skips its kind='item' guard.
    bool setElementPayload(qint64 sectionId, int position, const QString &payload,
                           QString *error = nullptr);

    // ANTS-5379 — removes one narration or table element. Refuses an item
    // filing, which leaves by deleteItem() or unfileItem(), and a position
    // that holds nothing, so a caller's stale position is reported rather
    // than read as success.
    bool deleteElement(qint64 sectionId, int position, QString *error = nullptr);

    // § 2.6's element rebuild re-files items that already exist, which putItem()
    // cannot do (UNIQUE (project_id, id_fold)) and addElement() must not.
    // Refuses an already-filed item: INV-20's "at most one" is elem_item_uq,
    // and leaning on it here turns a reportable refusal into a constraint
    // violation that aborts the caller's whole migration.
    bool fileItem(qint64 itemPk, qint64 sectionId, int position, QString *error = nullptr);

    // The inverse, for the one case § 2.6's rebuild cannot otherwise reach: an
    // item that is still in source but whose STORED section the plan no longer
    // carries — a heading deleted while its bullets moved elsewhere. Step 2
    // clears only the plan's sections, so that item's old element row survives,
    // fileItem() then refuses it as already filed, and § 2.5 turns the refusal
    // into a rolled-back project. Clearing its retained section instead would
    // destroy narration payload nothing re-inserts, so the delete has to be per
    // ITEM. Removes the kind='item' row; the item itself is untouched.
    bool unfileItem(qint64 itemPk, QString *error = nullptr);

    // ANTS-5380 — opens a gap of `by` positions at `fromPosition` by moving
    // every element of the section at or after it `by` places later, order
    // kept. (section_id, position) is UNIQUE and SQLite checks it per row, so
    // the rows move one at a time, last first. Refuses `by` below 1.
    bool shiftElements(qint64 sectionId, int fromPosition, int by,
                       QString *error = nullptr);

    // ANTS-5287 (ANTS-3765 § 2.4) — deletes an item inside the caller's
    // transaction, cascading in ANTS-4487 § 4.4's order: element, history,
    // feedback_ref, relationship, citation, then the item. Unconditional: a
    // caller that must not delete a referenced item asks itemIsReferenced()
    // first.
    bool deleteItem(qint64 itemPk, QString *error = nullptr);

    // ANTS-5287 — true when relationship names the item at either end (src_pk,
    // dst_pk, or dst_project + dst_id_fold from another project), or citation
    // or feedback_ref names it. std::nullopt on an SQL error.
    std::optional<bool> itemIsReferenced(qint64 itemPk, QString *error = nullptr);

    // § 2.6 step 2's element delete, PER SECTION and never per project: a
    // section retained because the plan no longer carries it also holds
    // narration and table rows nothing re-inserts.
    bool clearSectionElements(qint64 sectionId, QString *error = nullptr);

    // ANTS-4958 — deletes one section row and its elements. Refuses a section
    // that still files an item or is another section's parent: the caller
    // decides what is safe to lose, and neither of those is.
    bool deleteSection(qint64 sectionId, QString *error = nullptr);

    // project.legend — one JSON object per project (roadmap-data-model.md
    // § 5.1). CANONICALISED.
    bool setLegend(qint64 projectId, const QJsonObject &legend, QString *error = nullptr);

    // ANTS-3815 § 2.3 — project.source_format, the dialect the migration read
    // this project's LIVE roadmap in.
    //
    // A setter rather than a wider registerProject(), and the reason is not the
    // one ANTS-3796 § 2.3 gives for `position` being a parameter. That rule
    // turns on whether an insert OMITTING the column can succeed: `position` is
    // NOT NULL with no default, so it cannot, and a setter would be
    // unreachable. This column is NOT NULL *with* a default, so it can — and ''
    // is a value a row is entitled to keep (§ 2.4). Widening registerProject()
    // would additionally force a dialect on every existing call site, including
    // the ones in tests/features/roadmap_store_schema/ that have no roadmap.
    //
    // Refuses an unknown projectId — an UPDATE matching no row SUCCEEDS in
    // SQLite, so this checks numRowsAffected() rather than the exec result —
    // and a `format` outside the DDL's CHECK set, which SQLite refuses.
    bool setProjectSourceFormat(qint64 projectId, const QString &format,
                                QString *error = nullptr);

    // ANTS-3857 — point a project row at a moved tree's root. Takes an
    // ALREADY-canonical root, as readProjectByRoot() does. Refuses an unknown
    // projectId for setProjectSourceFormat()'s reason, and a root another row
    // holds through `root`'s UNIQUE constraint.
    bool setProjectRoot(qint64 projectId, const QString &canonicalRoot,
                        QString *error = nullptr);

    // ANTS-7886 — give a project row a new export_slug and name. Mail and
    // roadmap rows key on project_id, so they follow. Refuses an unknown
    // projectId, a slug another row holds through its UNIQUE constraint, and
    // a slug that is another project's alias. ANTS-7888 § 2.3 — the old slug
    // becomes this project's alias, in the same transaction; taking back an
    // old name drops that alias. ANTS-7889 — links from other projects that
    // name any of its earlier slugs move to the new one, in that transaction.
    bool setProjectIdentity(qint64 projectId, const QString &exportSlug,
                            const QString &name, QString *error = nullptr);

    // id_prefix high-water. Advances only UPWARD: an id this migration
    // allocated must never be reissued by a later run (§ 2.8). A value at or
    // below the stored one is a no-op, not an error.
    bool raiseIdHighWater(qint64 projectId, const QString &prefix, qint64 highWater,
                          QString *error = nullptr);

    // --- readers ---

    // § 2.6 re-run matching — resolve an id within one project, folded. The
    // error out-param is not decoration: without it `nullopt` conflates "no
    // such item" with "the query failed", and the failure path of that
    // confusion is an INSERT of an item that already exists.
    std::optional<qint64> findItem(qint64 projectId, const QString &id,
                                   QString *error = nullptr) const;

    // § 2.6's field comparison, returned in the SAME type the writer takes so
    // "compare, then write the difference" needs no second shape. ItemWrite
    // already carries sectionId/position, which is the current filing § 2.7
    // must capture BEFORE the element rebuild deletes it.
    std::optional<ItemWrite> readItem(qint64 itemPk, QString *error = nullptr) const;

    // ANTS-4908 — Colony's task record, one JSON object under this key of
    // `extras`. These two members alone see it: every other reader, the export
    // and contentDigest() leave it out, and every other writer keeps it.
    static constexpr const char *kColonyKey = "colony";
    struct ColonyRow {
        qint64 itemPk = 0;
        QString id, status, headline;
        QJsonObject record;
    };
    // Every item of the project carrying a record; at most one row given `id`.
    std::optional<QVector<ColonyRow>> colonyRows(qint64 projectId, const QString &id = {},
                                                 QString *error = nullptr) const;
    // Replaces the record; an empty one removes the key. Touches no other
    // column, writes no history and renders nothing.
    bool setColonyRecord(qint64 itemPk, const QJsonObject &record, QString *error = nullptr);

    // ANTS-3816 — every item of one project in ONE query, keyed by item_pk.
    // ANTS-3793 § 4 named this as the remedy if its p95 budget reds and said to
    // build it only then; it red, and this is the measurement that earned it:
    // a 1,839-item project cost 83.4 ms through readItem() per item against a
    // 50 ms budget, with the render-and-parse half of the same read costing
    // 8.6 ms (2026-08-04). The N+1 was 90% of the work.
    //
    // A QHash and not a QVector because both callers — the read seam's walk and
    // the render's — resolve an element's item_pk against it rather than
    // iterating.
    std::optional<QHash<qint64, ItemWrite>> readItems(qint64 projectId,
                                                      QString *error = nullptr) const;
    // ANTS-7948 — readItems() narrowed to the items filed in `sectionIds`, for
    // a section= read that needs one subtree. Empty set → empty hash, no query.
    std::optional<QHash<qint64, ItemWrite>>
    readItemsInSections(qint64 projectId, const QSet<qint64> &sectionIds,
                        QString *error = nullptr) const;

    // ANTS-3816's second half — how big is this project, WITHOUT materialising
    // it. One aggregate query; the point is that asking costs no rows.
    //
    // Exists because ANTS-3793's INV-3 gates a whole-project read on ITEM COUNT
    // as an over-inclusive proxy for a record budget in bytes, and says why: at
    // the time, "resident size is knowable only after materialising, which is
    // the thing being guarded". That is the sentence this reader retires.
    //
    // TWO TRAPS, and both are the kind that ship as a silent factor-of-two.
    //
    // (1) SQLite's LENGTH(text) counts CHARACTERS, not bytes — it returns bytes
    //     only for a BLOB. The item's own sketch said `SUM(LENGTH(body))`, which
    //     would have returned characters under a name promising bytes. The query
    //     casts to BLOB so the number is genuinely UTF-8 bytes.
    //
    // (2) UTF-8 bytes are NOT resident bytes. A materialised body is a QString,
    //     i.e. UTF-16: roughly 2 x the CHARACTER count, plus per-object
    //     overhead. So on ASCII this figure is about half the resident cost, and
    //     on CJK it can exceed it. **Do not read this as a RAM figure.** It is
    //     the stored size — exact, cheap, and the right input for an on-disk or
    //     wire budget. A resident-RAM gate needs its own conversion and should
    //     say which it is using.
    //
    // Returns 0 for a project with no items (SUM over no rows is NULL in SQL and
    // is normalised here), and nullopt only on a query failure — so a caller can
    // tell "nothing stored" from "could not ask".
    std::optional<qint64> projectBodyBytes(qint64 projectId,
                                           QString *error = nullptr) const;

    // ANTS-6049 — how many items a project holds, without reading a row of
    // them: the read ceiling's gate. nullopt only on a query failure.
    std::optional<qint64> countItems(qint64 projectId, QString *error = nullptr) const;

    // ---------------------------------------------------------------- ANTS-4501
    // The report's aggregate reader. Spec: docs/specs/ANTS-4501-roadmap-report.md
    // § 2.5 — one store method rather than raw SQL in the envelope builder,
    // because every other reader on this surface is a store method and a verb
    // issuing its own SQL against these tables would be the second place that
    // knows the schema.
    //
    // `projectId` is std::nullopt for scope:"all" — every registered project
    // summed. The store is machine-global, so the cross-project view is the one
    // thing no single roadmap file can give (§ 2.4).

    // Point-in-time shape, plus the coverage counts INV-1 requires alongside
    // every bucketed figure. `byStatus` carries every status present INCLUDING
    // `dropped`, and `totals.items` is its sum; `open` is that sum less
    // `shipped` and `dropped` and is computed by the caller, never here — §2.5
    // pins it as an enumeration and this struct is what it enumerates over.
    struct ReportCounts {
        int items = 0;
        QMap<QString, int> byStatus;      // status  -> count
        QMap<QString, int> byKind;        // kind    -> count, recorded kinds only
        // ANTS-5406 — items whose kind the import defaulted (provenance
        // `kind: defaulted`): nobody chose it, so it is not in byKind.
        int kindNotRecorded = 0;
        // Coverage. The undated halves are the whole point: a bucketed figure
        // computed over dated rows alone reads as a total, and on this corpus
        // that would turn a 2% sample into a confident answer.
        int shippedDated = 0, shippedUndated = 0;
        int createdDated = 0, createdUndated = 0;
    };
    std::optional<ReportCounts> reportCounts(std::optional<qint64> projectId,
                                             QString *error = nullptr) const;

    // One half-open window [from, untilExclusive) — § 2.4. Half-open is what
    // makes an item fall in exactly one bucket at each granularity (INV-8);
    // inclusive on both ends double-counts every boundary date.
    struct WindowCounts {
        int closed = 0;   // rows whose `shipped` falls in the window
        int added  = 0;   // rows whose `created` falls in the window
        int net() const { return added - closed; }   // § 2.4: positive = grew
    };
    std::optional<WindowCounts> countInWindow(std::optional<qint64> projectId,
                                              const QDate &from,
                                              const QDate &untilExclusive,
                                              QString *error = nullptr) const;

    // ANTS-4715 — WHICH ids closed in a window, where countInWindow answers
    // HOW MANY. Same half-open [from, untilExclusive) as its sibling, for the
    // same INV-8 reason.
    //
    // A separate call rather than a field on WindowCounts: the report path runs
    // that per bucket and must not pay for a list it discards, while a release
    // audit wants the ids and does. Returned sorted by (shipped, id) so a
    // caller diffing two runs sees a stable order.
    //
    // `shipped` only. The release question is what CLOSED in the window; a
    // created-side twin can be added when something needs one, rather than
    // guessed into the signature now and shipped untested.
    std::optional<QStringList> idsShippedInWindow(std::optional<qint64> projectId,
                                                  const QDate &from,
                                                  const QDate &untilExclusive,
                                                  QString *error = nullptr) const;

    // A day-count spread. `sample` is the count the median was computed FROM,
    // never the population (INV-9) — a median over four items must not read as
    // a trend across two thousand. -1 means "no sample", which is distinct from
    // a genuine 0 days.
    struct DaySpread {
        int sample     = 0;
        int medianDays = -1;
        int oldestDays = -1;
        int over90     = 0;
    };
    // Age of every open item (planned + in-progress + considered) with a known
    // `created`, measured against `today`.
    std::optional<DaySpread> ageOfOpen(std::optional<qint64> projectId,
                                       const QDate &today,
                                       QString *error = nullptr) const;
    // `shipped - created` over items where BOTH are known. That population is
    // smaller than the shipped count, which is exactly why `sample` ships.
    std::optional<DaySpread> timeToClose(std::optional<qint64> projectId,
                                         QString *error = nullptr) const;

    // ANTS-4501 § 2.3 — the backfill's target set: every item of one project
    // with the three facts its write rules turn on. `status` decides whether a
    // `shipped` date may be written at all — § 2.3 skips that COLUMN, not the
    // id, for anything not currently shipped, because git still holds the
    // commit where a since-reopened item's marker was ✅ and a walk reasoning
    // only from git would re-close it on every run. The two NULL flags are
    // INV-2's never-overwrite guard, which is what makes the op re-runnable.
    //
    // A reader here rather than raw SQL in the verb, for § 7's reason: every
    // other reader on this surface is a store method, and a verb issuing its
    // own SQL against these tables would be the second place that knows the
    // schema. One query rather than 2143 readItem() calls for the same answer.
    struct DateTarget {
        qint64  itemPk = 0;
        QString id;
        QString status;
        bool    createdIsNull = true;
        bool    shippedIsNull = true;
    };
    std::optional<QVector<DateTarget>> itemsForDateBackfill(
        qint64 projectId, QString *error = nullptr) const;

    // One enumeration serving BOTH § 2.7's orphan detection (a set complement)
    // and § 2.6.1's id-less re-run matching (a search by natural key). Neither
    // is expressible as a point lookup however many times it is called.
    //
    // idFold and not id: matching is case-folded within a project (INV-3), so a
    // set difference over raw ids reports a stored `SH-1` as an orphan of a
    // planned `Sh-1`. idFromMigration is provenance.id == "migrated" — only
    // rows this migration gave an id to are eligible for a headline re-match.
    struct ItemRef {
        qint64  itemPk = 0;
        QString idFold, headline;
        qint64  sectionId = 0;   // 0 when unfiled (transiently, mid-rebuild)
        bool    idFromMigration = false;
        QString id;              // ANTS-7351 — as written, for a reply that echoes it
    };
    std::optional<QVector<ItemRef>> listItems(qint64 projectId,
                                              QString *error = nullptr) const;

    // ANTS-7351 — every item's body and nothing else, in item_pk order: a
    // caller that scans bodies need not materialise whole rows (readItems()).
    std::optional<QStringList> listItemBodies(qint64 projectId,
                                              QString *error = nullptr) const;

    // Section resolution on a re-run. addSection() is a bare INSERT and
    // collides on UNIQUE (project_id, slug) the second time. registerProject()
    // needs no equivalent — it is already get-or-create.
    std::optional<qint64> findSection(qint64 projectId, const QString &slug,
                                      QString *error = nullptr) const;

    // The section half of § 2.6's "written only if it differs". Found missing
    // at implementation: § 2.6 gives items readItem() for exactly this
    // comparison and gave sections nothing, so Outcome::sectionsWritten —
    // declared as counting the sections that CHANGED — was not computable
    // through the declared surface.
    struct SectionRow {
        // ANTS-3817 — the row's own primary key. Absent until 2026-08-17 because
        // the struct was shaped as readSection()'s OUTPUT and readSection()
        // takes the id, so within that one caller it was already known. Every
        // other caller arrives through listSections(), which knew the id and
        // dropped it: all four then re-resolved it with findSection() per
        // section — an extra query each, plus a "vanished between reads" error
        // path for the row disappearing between the two reads.
        qint64  sectionId = 0;
        QString slug, title, intro;
        int     level = 0;
        std::optional<qint64> parentId;
        // ANTS-3782 § 2.3 — nullopt = the live roadmap. std::optional rather
        // than an empty QString, matching parentId in this same struct: the
        // NULL / '' distinction is load-bearing, and a type that could not
        // express it would lose the distinction at the reader. Without this
        // field the column would be write-only and INV-14 could not observe it.
        std::optional<QString> sourcePath;
        // ANTS-3796 § 2.1 — document order within the project: the sequence the
        // render emits sections in, and the only record of it. Read here for
        // the same reason sourcePath is: § 2.6's "written only if it differs"
        // cannot see a section that MOVED without it, and Outcome::
        // sectionsWritten would stop counting a reorder as a change.
        int position = 0;
    };
    std::optional<SectionRow> readSection(qint64 sectionId, QString *error = nullptr) const;

    // ANTS-3796 § 2.3.1 — the enumerator sectionOrderLess() sorts through.
    // readSection() is a point lookup and findSection() resolves one slug, so
    // neither can produce the SET a sort key applies to; without this every
    // caller would SELECT section_id in raw SQL and read the rows back one at a
    // time, which is the reach-past-the-reader this surface exists to prevent.
    // Shaped after listItems() directly above, and for the same reason.
    std::optional<QVector<SectionRow>> listSections(qint64 projectId,
                                                    QString *error = nullptr) const;

    // ANTS-3818 — listSections() in DOCUMENT order, which is what a caller
    // rendering or walking the roadmap always wants.
    //
    // listSections() deliberately returns rowid order and leaves the real order
    // to sectionOrderLess() in C++, for the collation reason its comment gives.
    // That is correct and stays. The hazard is that the unsorted enumerator is
    // the obvious call and a consumer that simply iterates it gets a plausible
    // order, no error, and a wrong file — so the mistake is invisible at the
    // call site and survives review. Both order-dependent consumers do sort
    // correctly today; this exists so the next one cannot get it wrong by
    // omission rather than to repair a live fault.
    //
    // Order-INDEPENDENT callers should keep using listSections(): roadmap_log's
    // create_section renumber and rotate_minor's parent/child index both key by
    // id and would pay for a sort they do not read.
    std::optional<QVector<SectionRow>> listSectionsOrdered(qint64 projectId,
                                                           QString *error = nullptr) const;

    // ANTS-3758 § 2.1 — the ordered contents of one section. The render's
    // per-section input, and the reader roadmapexport.cpp's writeElements()
    // stops hand-rolling in SQL. Without it there was no element enumerator at
    // all: the export reached past this surface with its own LEFT JOIN, which
    // is exactly the drift listSections()' comment above exists to prevent.
    struct ElementRow {
        int     position = 0;
        QString kind;                 // 'item' | 'narration' | 'table'
        // std::optional and not QString: the DDL makes payload NULL exactly
        // when kind is 'item', and a bare QString collapses NULL with '' — the
        // same distinction SectionRow::sourcePath uses std::optional to keep.
        std::optional<QString> payload;
        qint64  itemPk = 0;           // 'item' only; 0 otherwise
        // The export emits the CASE-FOLDED ref and ItemWrite does not carry it
        // (id_fold is on ItemRef). Without this field the refit would owe a
        // readItem() per element to recover what one LEFT JOIN already returns.
        QString itemIdFold;           // 'item' only; empty otherwise
    };
    std::optional<QVector<ElementRow>> listElements(qint64 sectionId,
                                                    QString *error = nullptr) const;
    // listElements() for every section of one project, in ONE query, keyed by
    // section_id; each vector is in position order exactly as listElements()
    // returns it. A section with no elements has no key. For the whole-project
    // walks (render, store-served read), which otherwise ran one query per
    // section.
    std::optional<QHash<qint64, QVector<ElementRow>>>
    listProjectElements(qint64 projectId, QString *error = nullptr) const;

    // ANTS-3758 § 2.1 — the project row. Same gap as listElements(): the export
    // hand-rolled `SELECT project_id, name, legend FROM project` because no
    // reader existed, and § 2.8's preamble (H1 + status legend) cannot be built
    // without one.
    struct ProjectRow {
        qint64  projectId = 0;
        QString name, exportSlug;
        // The RAW stored text, not a parsed QJsonObject: the export reads it as
        // a string inside a byte-identity contract, so a reader that parsed and
        // re-serialised it would put a round-trip through the middle of INV-1.
        QString legendText;
        // ANTS-3793 § 2.2 — the canonical root INV-8 keys the project on. No
        // consumer of readProjectByRoot() reads THIS FIELD back, so it is
        // justified by the TEST. (The reader returns the whole ProjectRow and
        // always has; ANTS-3815's gate reads `sourceFormat` off exactly that
        // return, so the old parenthetical here — "that reader returns only the
        // id" — described migratedProject()'s use, not the signature, and read
        // as a claim about the signature it was false.) ANTS-3793's
        // Inv1DispatchMarker asserts that a symlinked or non-normalised path
        // resolves to the same row as its canonical form, and it cannot make
        // that assertion against a struct that does not carry the value being
        // canonicalised.
        QString root;
        // ANTS-3815 § 2.1 — which roadmap dialect this project's LIVE roadmap
        // (source index 0) was migrated from. The empty string means "not
        // recorded"; it is not a format, and no format is ever empty —
        // detectRoadmapFormat() answers "ants-v1" even for empty input, which is
        // what keeps '' an unambiguous pre-bump sentinel rather than a value the
        // drift check in migratedProject() would have to guess about.
        QString sourceFormat;
        // ANTS-5366 § 2.3 — when the project was deregistered; empty means
        // registered. Only a reader passed Visibility::IncludeDeregistered can
        // return a row where it is set.
        QString deregisteredAt;
    };
    // Two lookups because the two callers key differently, and one of them is
    // the refit: the render holds a projectId; the export does NOT — writeMeta()
    // resolves WHERE export_slug = ? and OBTAINS the id as an output. A
    // projectId-only reader could not serve it, which would leave ANTS-3758
    // INV-11's `FROM project` clause unsatisfiable.
    std::optional<ProjectRow> readProject(qint64 projectId, QString *error = nullptr,
                                          Visibility visibility = Visibility::Registered) const;
    std::optional<ProjectRow> readProjectBySlug(const QString &exportSlug,
                                                QString *error = nullptr,
                                                Visibility visibility = Visibility::Registered) const;

    // ANTS-3793 § 2.2 — the third key, and the one the read seam's dispatch
    // marker needs: "has this project been migrated?" is asked of a project
    // ROOT, which is what INV-8 keys a project on. Until now `root TEXT UNIQUE`
    // was write-only through this surface — registerProject() wrote it and no
    // reader could take it back — so the marker ANTS-3765 § 2.10 defines had
    // nothing able to read it.
    //
    // Takes an ALREADY-canonical path. Canonicalising here would hide the one
    // failure that matters from the caller: QFileInfo::canonicalFilePath()
    // returns empty for a path that does not resolve, and an empty key would
    // silently match nothing and read as "not migrated" — the silent fallback
    // ANTS-3793 INV-1 exists to forbid. RoadmapSource::migratedProject() does
    // the canonicalisation and refuses the empty result outright.
    std::optional<ProjectRow> readProjectByRoot(const QString &canonicalRoot,
                                                QString *error = nullptr,
                                                Visibility visibility = Visibility::Registered) const;

    // ANTS-3794 § 2.2 — every project row, ordered by export_slug. The export
    // of the whole store walks this; an empty result on a store that has
    // projects is what a failed query must never look like, so a query error
    // sets `error` rather than returning an empty list silently.
    QVector<ProjectRow> listProjects(QString *error = nullptr,
                                     Visibility visibility = Visibility::Registered) const;

    // ANTS-5473 — the registered export slugs nearest `wantSlug`, best first,
    // for an `unknown_project` refusal to offer. Case is folded and `_` and
    // spaces read as `-`: an exact match that way ranks first, then slugs
    // sharing a `-`-separated word. A slug sharing nothing is left out.
    // ANTS-5366 — deregistered slugs are offered too, since mail may still be
    // sent to one.
    QStringList slugCandidates(const QString &wantSlug, QString *error = nullptr) const;

    // ANTS-4617 — the inverse of registerProject(). Deletes the project's
    // element, history, feedback_ref, relationship, citation, item, section
    // and id_prefix rows; keeps its `project` row, stamped, and its `message`
    // rows (ANTS-5366, below).
    //
    // Why it exists: the store is MACHINE-GLOBAL, so a throwaway copy tested
    // against left a permanent row, and `roadmap_query mode:"report"
    // scope:"all"` summed that dead project into machine-wide figures.
    //
    // Deletes in FOREIGN-KEY order. The schema declares
    // REFERENCES and no ON DELETE CASCADE, so this is the hand cascade the
    // project preamble describes, in one transaction, with
    // `PRAGMA defer_foreign_keys` for the duration: `section.parent_id`
    // self-references, so a single DELETE over a project's sections would
    // otherwise fail the moment it removed a parent before its child. Deferring
    // moves enforcement to COMMIT rather than removing it — a mistake still
    // fails loudly and rolls back whole.
    //
    // Relationships are cleared from BOTH ends. A row in another project
    // pointing INTO this one would otherwise dangle, which is the one way this
    // delete could corrupt a project it was not aimed at.
    //
    // ANTS-5366 § 2.2 — the `project` row itself is KEPT, stamped with
    // `deregisteredAt` (a caller-supplied timestamp, appendHistory()'s
    // convention), and no `message` row is deleted. The kept row is what keeps
    // the project's mailbox reachable and stops SQLite reusing its project_id
    // (ANTS-5483); every roadmap reader hides it by default (Visibility).
    struct DeregisterCounts {
        int elements = 0, history = 0, feedbackRefs = 0, relationships = 0;
        int citations = 0, items = 0, sections = 0, idPrefixes = 0;
    };
    bool deregisterProject(qint64 projectId, const QString &deregisteredAt,
                           DeregisterCounts *counts, QString *error = nullptr);

    // ---- ANTS-4622: the cross-session mailbox -----------------------------
    //
    // Addressed to a PROJECT, never to a session: a session is its shell PID,
    // which is ephemeral, per-tab and OS-reused, so mail addressed to one is
    // undeliverable the moment that session ends (§ 2.1). `fromSession` rides
    // along as provenance and nothing routes on it.
    //
    // Timestamps are PARAMETERS, matching appendHistory()'s `changedAt`: the
    // store does not read the clock. That is what lets a test construct an
    // aged row at all — ANTS-4622 INV-8 needs one on each side of the TTL, and
    // a store that stamped internally could not be given one.
    //
    // Caps — § 2.6 and § 2.2. Byte-valued, because SQLite's length() counts
    // CHARACTERS on a TEXT value and 4096 of those is up to 16 KiB of UTF-8.
    // The message table's CHECK constraints (kMessageTableDdl) hold the same
    // two byte caps as frozen schema text, so changing one here needs a schema
    // bump and a table rebuild.
    static constexpr int kMailBodyMaxBytes    = 4096;
    static constexpr int kMailSessionMaxBytes = 128;
    // The send arguments checked against those caps, so a caller gets
    // `bad_args` with a reason rather than a raw constraint failure. Empty
    // means the arguments are fine. The send, the broadcast and the
    // session_message preview all call it.
    static QString mailArgsError(const QString &body, const QString &fromSession);
    static constexpr int kMailInboxCap        = 500;
    static constexpr int kMailAckedTtlDays    = 30;

    struct Message {
        qint64 id = 0;
        QString fromSlug;     // the sender's export_slug — what a reply addresses
        QString fromSession;  // provenance only
        QString createdAt;
        QString body;
        QString ackedAt;      // empty ⇒ unread. § 2.3: two states, one column.
        QString snoozedUntil; // ANTS-6758: empty ⇒ never snoozed
        QString expiresAt;    // ANTS-6758: empty ⇒ never lapses
    };

    // ANTS-6758 (§ 2.8) — a send's `expiresAt` is when an unacked, unsnoozed
    // copy stops counting; empty means never. Unlike the writes, the reads
    // below compare against SQLite's own clock, so what is waiting is decided
    // in one place; a test gives a row a past or a far future time instead.

    // On refusal these return false and set *code to the `mcp-error-codes.md`
    // code the verb surfaces verbatim — `unknown_project`, `inbox_full`,
    // `bad_args`, `not_found` — so the handler maps nothing and cannot drift
    // from § 2.3's table. ANTS-7888 — when `toSlug` is an alias, *aliasOf is
    // set to the project's current slug, on a refusal after the lookup too.
    bool sendMessage(qint64 fromProjectId, const QString &toSlug,
                     const QString &body, const QString &fromSession,
                     const QString &createdAt, qint64 *messageId,
                     QString *code, QString *error = nullptr,
                     QString *aliasOf = nullptr,
                     const QString &expiresAt = QString());

    // ANTS-6720 — sendMessage(), except that an UNACKED message from the same
    // sender to the same project with the identical body is answered instead
    // of a new row: *deduplicated is set and *messageId is that message's id.
    // The check and the insert share one transaction, so two concurrent
    // senders cannot both pass it. Same refusals as sendMessage().
    bool sendMessageDeduped(qint64 fromProjectId, const QString &toSlug,
                            const QString &body, const QString &fromSession,
                            const QString &createdAt, qint64 *messageId,
                            bool *deduplicated, QString *code,
                            QString *error = nullptr, QString *aliasOf = nullptr,
                            const QString &expiresAt = QString());

    // ANTS-6720 — the newest open (unacked, not lapsed) message from `fromProjectId` to
    // `toProjectId` whose body is exactly `body`: its id, 0 when there is none,
    // nullopt on a query failure. A read, for the dry-run preview.
    std::optional<qint64> unackedDuplicate(qint64 fromProjectId, qint64 toProjectId,
                                           const QString &body,
                                           QString *error = nullptr) const;

    // ANTS-5741 (ANTS-4622 § 2.7) — `to:"*"`: one ordinary message per
    // registered project, the sender skipped unless `includeSelf`. A recipient
    // at kMailInboxCap lands in the outcome list with code `inbox_full` while
    // the rest still receive. Every copy is written in one transaction, so an
    // I/O failure writes none. `dryRun` runs the same walk and cap checks and
    // writes nothing; each outcome's messageId is then 0. On refusal of the
    // whole call (`bad_args`, `io_error`) returns false and sets *code.
    struct BroadcastOutcome {
        QString toSlug;
        qint64 messageId = 0;  // 0 on a refusal or a dry run
        QString code;          // empty ⇒ sent (or would be); else `inbox_full`
        QString aliasOf;       // ANTS-7888 — toSlug's current slug, when an alias
    };
    bool broadcastMessage(qint64 fromProjectId, const QString &body,
                          const QString &fromSession, const QString &createdAt,
                          bool includeSelf, bool dryRun,
                          QVector<BroadcastOutcome> *outcomes, QString *code,
                          QString *error = nullptr,
                          const QString &expiresAt = QString());

    // ANTS-5700 — `to` as a list: one ordinary message per named project, in
    // the order given, a repeated slug sent once. An unregistered slug lands
    // in the outcome list with code `unknown_project`, a full inbox with
    // `inbox_full`, and the rest still receive. One transaction; `dryRun`
    // writes nothing. Whole-call refusals as broadcastMessage.
    bool sendToMany(qint64 fromProjectId, const QStringList &toSlugs,
                    const QString &body, const QString &fromSession,
                    const QString &createdAt, bool dryRun,
                    QVector<BroadcastOutcome> *outcomes, QString *code,
                    QString *error = nullptr,
                    const QString &expiresAt = QString());

    // `limit <= 0` returns every row. Ordered newest first. Without
    // `includeAcked`, and in *unackedOut, only WAITING mail: not acked, not
    // lapsed, not snoozed. `includeAcked` returns every row there is.
    bool inboxFor(qint64 projectId, bool includeAcked, int limit, int offset,
                  QVector<Message> *out, int *unackedOut,
                  QString *error = nullptr) const;

    // The verb's page ceiling (ANTS-5098: one call never reads the whole
    // mailbox). ANTS-5591 — 0 or less asks for "as many as allowed", so it
    // maps to the ceiling, not to 1.
    static constexpr int kMailInboxPageMax = 200;
    static int inboxPageLimit(int requested);

    // ANTS-5255 — the mail a project has sent, with each message's `acked_at`.
    struct SentMessage {
        qint64 id = 0;
        QString toSlug;
        QString createdAt;
        QString preview;      // the body's first kMailPreviewChars characters
        QString ackedAt;      // empty ⇒ not acked
        QString snoozedUntil; // the reader put it off until then
        QString expiresAt;
    };
    static constexpr int kMailPreviewChars = 120;

    // `toProjectId` 0 reads mail to every recipient. `limit <= 0` returns every
    // row. Ordered newest first. `*unackedOut` is the true total of open mail (unacked, not lapsed) for
    // the same recipient filter, whatever the page.
    bool outboxFor(qint64 projectId, qint64 toProjectId, int limit, int offset,
                   QVector<SentMessage> *out, int *unackedOut,
                   QString *error = nullptr) const;

    // ANTS-5601 — one message from this project's inbox, acked or not.
    // Another project's message is `not_found`, as in ackMessage.
    bool messageFor(qint64 projectId, qint64 messageId, Message *out,
                    QString *code, QString *error = nullptr) const;

    // Idempotent: a second ack succeeds, leaves `acked_at` alone and reports
    // *alreadyAcked. A message addressed to another project is `not_found`
    // rather than a distinct code, so a probe cannot use the refusal to learn
    // that an id exists (§ 2.3).
    bool ackMessage(qint64 projectId, qint64 messageId, const QString &ackedAt,
                    bool *alreadyAcked, QString *code, QString *error = nullptr);

    // ANTS-6758 (§ 2.8) — hides one message from the waiting mail until
    // `until`, and stops it lapsing. A second snooze moves the time; a time
    // already past brings the message back. An acked message is left alone and
    // reported in *alreadyAcked. Refusals as ackMessage.
    bool snoozeMessage(qint64 projectId, qint64 messageId, const QString &until,
                       bool *alreadyAcked, QString *code, QString *error = nullptr);
    // How many messages are snoozed now; nullopt on a query failure.
    std::optional<int> snoozedCount(qint64 projectId, QString *error = nullptr) const;

    // § 2.4 — what session_orient's `mail_pending` block needs, and ONLY that:
    // the unacked count and the distinct senders. Two aggregate queries, no row
    // bodies — an orientation call runs on every session start, and loading up
    // to kMailInboxCap message bodies to report a number is the wrong shape for
    // it. Reports the INBOX and never the outbox: mail this project has SENT
    // and nobody has acked contributes nothing, because a permanently non-zero
    // to-do that only somebody else can clear is ANTS-3631's measured failure.
    bool mailSummaryFor(qint64 projectId, int *unackedOut,
                        QStringList *senders, QString *error = nullptr) const;

    // § 2.6 — deletes acked mail in THIS project's inbox whose `acked_at` is
    // strictly before `cutoff`. Unacked mail is spared at any age: an old
    // unread message means nobody has picked that project up, which is exactly
    // when it still matters. ANTS-6758 — mail that lapsed before `cutoff` goes
    // too. Returns the row count, or -1 on error.
    int pruneAckedMail(qint64 projectId, const QString &cutoff,
                       QString *error = nullptr);

    // --- ANTS-4513 § 4.1 — the feedback corpus ------------------------------
    // Raw rows only: deriving the findings from `content` is FeedbackStore's
    // job (src/feedbackstore.h), which runs FeedbackFile::parse — a library
    // this one does not link. The three writers refuse unless begin() is open,
    // because § 4.4's read-then-write must sit inside one BEGIN IMMEDIATE.
    struct FeedbackReporter {
        qint64  reporterId = 0;
        QString exportPath;
        QString content;
        int     revision = 0;
        QString exportSha256;   // "" = NULL: no export written yet
    };
    struct FeedbackFindingRow {
        int         ordinal = 0;
        QString     heading;
        int         headingLine = 0;
        QString     entryHeading;
        QString     filedOn;    // "" = NULL
        QString     triage;
        QStringList ids;
    };
    // nullopt with *error empty = no row; with *error set = the read failed.
    std::optional<FeedbackReporter> feedbackReporter(const QString &exportPath,
                                                     QString *error = nullptr) const;
    std::optional<qint64> insertFeedbackReporter(
        const QString &exportPath, const QString &content, const QString &exportSha256,
        const QString &now, const QVector<FeedbackFindingRow> &rows,
        QString *error = nullptr);
    // Replaces content, bumps revision, and rebuilds every finding row.
    bool updateFeedbackContent(qint64 reporterId, const QString &content,
                               const QString &now,
                               const QVector<FeedbackFindingRow> &rows,
                               QString *error = nullptr);
    bool setFeedbackExportSha(qint64 reporterId, const QString &sha256,
                              QString *error = nullptr);
    std::optional<QVector<FeedbackFindingRow>> feedbackFindings(
        qint64 reporterId, QString *error = nullptr) const;

    // § 2.8 step 1's first branch: the prefix this project already allocates
    // under, which idHighWater() cannot answer because it takes the prefix as
    // an argument. Also found missing at implementation. nullopt = no row.
    std::optional<QString> idPrefixFor(qint64 projectId, QString *error = nullptr) const;

    // § 2.8's starting point. Absent row ⇒ nullopt, which is not an error.
    std::optional<qint64> idHighWater(qint64 projectId, const QString &prefix,
                                      QString *error = nullptr) const;

    // ANTS-4631 — the highest numeric suffix among the ids this project's
    // items ACTUALLY hold, for `prefix`. nullopt = no matching item, which is
    // not an error.
    //
    // idHighWater() above is the allocator's counter and is the better answer
    // where it exists — but a migration whose bullets all carry parsed ids
    // allocates nothing and so writes no id_prefix row (one that allocates
    // does, via Loader::allocateId()'s raiseIdHighWater()). Such a project
    // reports nullopt there while holding thousands of ids. This column is the
    // one place that cannot be wrong: an id is here because an item has it.
    //
    // It is what the corpus text scan was standing in for. A scan of prose
    // cannot distinguish an allocated id from a documented example, and on
    // this project one absurd sample id burned ~5,370 numbers; the store has
    // never had to guess.
    std::optional<qint64> maxAllocatedId(qint64 projectId, const QString &prefix,
                                         QString *error = nullptr) const;

    // ANTS-6738 — the zero-pad width for the next counter id under `prefix`:
    // 4 where the prefix's all-digit ids starting with 0 (DEMO-0007) are at
    // least as many as its unpadded ids under four digits (PASS-59-297),
    // else 0 (ANTS-6780). No such id, or a failed query, answers 4, the
    // width the allocators always used.
    int counterIdWidth(qint64 projectId, const QString &prefix) const;
    // The same vote over ids already in hand (ANTS-7272, the markdown path):
    // `digitSuffixes` are the all-digit parts after `<prefix>-`.
    static int counterIdWidthOf(const QStringList &digitSuffixes);
    // `<prefix>-<n>`, zero-padded to `width` digits.
    static QString formatCounterId(const QString &prefix, qint64 n, int width);

    // ANTS-4500 § 4.2 — maxAllocatedId()'s sibling for the SYNTHESIS namespace:
    // the highest suffix among this project's stored `<prefix>-S<digits>` ids.
    //
    // maxAllocatedId() cannot express it and must not: it globs
    // `<prefix>-[0-9]*`, so no `-S` id matches it at all. That exclusion is
    // what keeps a synthesised id out of the REAL prefix's floor, and it is
    // the same fact that leaves the synthesis namespace with no reader.
    //
    // A member rather than a migration-local helper, for the reason
    // allocationFloor() is one: the loader is not the only thing that will need
    // the floor.
    std::optional<qint64> maxSynthesisedId(qint64 projectId, const QString &prefix,
                                           QString *error = nullptr) const;

    // The floor an allocation must not issue at or below: BOTH columns above,
    // because neither alone is complete. idHighWater() is the allocator's own
    // counter and remembers an id whose item was later deleted, but migration
    // writes that row only when it allocates; maxAllocatedId() reads the ids straight off the
    // items. nullopt from either is the ordinary state of a project that has
    // not reached that half yet, so this returns 0 rather than refusing.
    //
    // ANTS-5087 — a member, and not a helper beside its first caller, because
    // it has two: the roadmap_log allocator and RoadmapFoldIn::allocateIds,
    // which reaches it from a library that cannot see RemoteControl's
    // internals. Two copies of a two-column rule is how the composed-trailer
    // predicates drifted.
    qint64 allocationFloor(qint64 projectId, const QString &prefix,
                           QString *error = nullptr) const;

    // ANTS-5638 — roadmap-format.md § 3.5.1's header mark: one pair per prefix
    // this project's store knows, from its id_prefix rows AND the ids its items
    // hold (`internal` included). `P` is allocationFloor(P); `P#S`, where a
    // `P#S` row or a `P-S` id exists, is the greater of that row and
    // maxSynthesisedId(P). A prefix the grammar refuses gets no pair. nullopt
    // is a failed query, never "no pairs".
    std::optional<QMap<QString, qint64>> idHighWaterMark(qint64 projectId,
                                                         QString *error = nullptr) const;

    // ANTS-4500 § 4.5 — replace one item's `id`. NOT a setItemField() column,
    // deliberately: `id` is the row's identity, every other write path keys on
    // it, and putting it in the writable set would let any caller rewrite one.
    //
    // The one caller is migration's re-match fallback, where a bullet that was
    // synthesised an id now carries a hand-written one in the source. The
    // source's id wins — keeping the stored `-S` id would make the next render
    // overwrite the author's own edit in ROADMAP.md.
    //
    // `id_fold` is GENERATED ALWAYS AS (lower(id)), so it follows this write
    // and is not set here. A new id already held by a sibling row trips
    // UNIQUE (project_id, id_fold) and is returned as an error, not swallowed.
    bool reassignItemId(qint64 itemPk, const QString &newId, QString *error = nullptr);

    // ANTS-4343 (ANTS-3765 § 2.6) — the one id_origin transition. A row whose
    // id the store synthesised, now declared by the source, becomes `parsed`
    // and its provenance.id `asserted`. Guarded on the STORED origin only (in
    // the UPDATE's WHERE), so it cannot rewrite any other origin; the plan
    // origin is the caller's check. Returns whether a row changed; nullopt on
    // an SQL error.
    std::optional<bool> markIdParsed(qint64 itemPk, QString *error = nullptr);

    // § 2.9's seq continuation: appendHistory() takes `seq` from its caller, so
    // the caller needs the current maximum for this (item, stamp). Absent rows
    // ⇒ nullopt, not an error — and the first row of a stamp is seq 0.
    std::optional<int> maxHistorySeq(qint64 itemPk, const QString &changedAt,
                                     QString *error = nullptr) const;

    // ANTS-5315 step 4 — the project's `section` and `placed_by` history rows,
    // in (item_pk, changed_at, seq) order. place_by_release reads its own
    // marker back from them: who last moved an item, this op or someone else.
    struct PlacementEvent {
        qint64  itemPk = 0;
        QString field;        // "section" | "placed_by"
    };
    std::optional<QVector<PlacementEvent>> placementHistory(
        qint64 projectId, QString *error = nullptr) const;

    // Canonical JSON for the store's own column writes: delegates to
    // JsonCanonical::serialise, the RFC 8785 writer ANTS-3761 owns and INV-19
    // tests against the RFC's vectors, so any value — doubles included —
    // serialises canonically.
    // Takes a QJsonValue, not a QJsonObject: `lanes` and `evidence` are JSON
    // ARRAYS and are held canonical by the same rule (ANTS-3767).
    static QString canonicalJson(const QJsonValue &o);

private:
    // readItems() and readItemsInSections(): one item query, with an optional
    // " AND …" over kItemColumns' aliases appended to its WHERE.
    std::optional<QHash<qint64, ItemWrite>>
    readItemsWhere(qint64 projectId, const QString &andClause, QString *error) const;

    // ANTS-6720 — the one send path; sendMessage() is it with dedupe off.
    bool sendMessageImpl(qint64 fromProjectId, const QString &toSlug,
                         const QString &body, const QString &fromSession,
                         const QString &createdAt, const QString &expiresAt,
                         bool dedupe, qint64 *messageId,
                         bool *deduplicated, QString *code, QString *error,
                         QString *aliasOf);

    // ANTS-3819 — the raw handle writes around every invariant the typed
    // surface enforces (element density, filing index, provenance, canonical
    // JSON), so it is private. Two callers are trusted with it: the export /
    // import pair, which is the store's own rebuild path and needs a deferred
    // read transaction and bulk INSERTs the typed surface does not offer; and
    // tests that assert the schema itself, which is the job raw SQL is for.
    friend struct RoadmapExport::StoreHandle;
    friend struct RoadmapStoreTestAccess;
    QSqlDatabase &db() { return m_db; }

    bool applyPragmas(QString *error);
    bool createSchema(QString *error);

    // Runs a single-row UPDATE: false, with `missing` in *error, when it
    // matched no row (SQLite reports that as success).
    static bool execOneRow(QSqlQuery &q, const QString &missing, QString *error);

    // ANTS-6877 — setItemField()'s and clearItemField()'s shared write: the
    // writable-field check, the provenance merge and the UPDATE, in one
    // transaction. nullopt writes SQL NULL.
    bool writeItemColumn(qint64 itemPk, const QString &field,
                         const std::optional<QString> &value,
                         const QString &provenance, QString *error);

    QString m_path;
    QString m_connName;
    quint64 m_openSerial = 0;   // ANTS-7392 — changeWitness()
    QSqlDatabase m_db;
    qint64 m_historyCap;
    Access m_access;
    bool m_createdSchema = false;
    // ANTS-3765 § 2.3 — whose transaction is open. putItem() reads this to
    // decide whether it owns the transaction it is writing in.
    bool m_inTransaction = false;
    // ANTS-4628 — see itemsWrittenSinceBegin().
    QSet<qint64> m_writtenItems;
    // ANTS-5046 — see historyMeasureCount() and historyBytes(). The total is
    // held only while begin()'s write lock is, and dropped by begin(),
    // commit(), rollback() and any delete that bypasses appendHistory().
    mutable int m_historyMeasures = 0;
    mutable std::optional<qint64> m_historyTotal;
    // ANTS-7960 — see contentDigest().
    struct KnownDigest { qint64 projectId; WriteMark at; QByteArray digest; };
    mutable std::optional<KnownDigest> m_knownDigest;
    mutable int m_digestReads = 0;
};

// ANTS-3796 § 2.2 — the section sort key, (position, slug). A free function
// beside SectionRow rather than a member: it compares two rows and touches no
// store state. It has a named home because a sort key with no owner is one
// every caller re-implements — ANTS-3758's render is the production caller, and
// this spec's tests are the first.
//
// The tie-break is not decoration. § 2.1 leaves position distinctness to a
// writer's obligation rather than a UNIQUE constraint (a re-run that swaps two
// sections would collide mid-update, and SQLite defers only foreign keys), so a
// duplicate position must yield a WRONG BUT STABLE order rather than an
// unstable one. `slug` is already UNIQUE (project_id, slug), so it is a true
// tie-break and not a second ambiguity.
//
// QString::compare() is UTF-16 code-unit order, matching how roadmapexport.cpp
// sorts slugs (its cmpCodeUnit()); SQLite's BINARY collation is UTF-8 byte
// order and the two disagree on supplementary-plane characters, which emoji in
// a heading slug reach. That is why this is a C++ comparator and not ORDER BY.
bool sectionOrderLess(const RoadmapStore::SectionRow &a,
                      const RoadmapStore::SectionRow &b);
