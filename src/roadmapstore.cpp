// ANTS-3756 — roadmap store implementation.
// Spec: docs/specs/ANTS-3756-roadmap-store-schema.md
#include "roadmapstore.h"
#include "roadmapparse.h"
#include "jsoncanonical.h"
#include "secureio.h"

#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLockFile>
#include <QRegularExpression>
#include <QThread>
#include <QSqlError>
#include <QSqlQuery>
#include <QSqlRecord>
#include <QStandardPaths>
#include <QStringList>
#include <QVariant>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <utility>

namespace {

// The Kind values of roadmap-data-model.md § 7.4. Written as a CHECK, not a
// comment: § 7.4 says "Writes accept canonical values only", and a TEXT NOT
// NULL column accepts anything (INV-11).
//
// FROZEN SCHEMA TEXT: spliced into `CREATE TABLE item`, whose shipped text
// may not change (createSchema() rule 2). A new kind needs a schema bump and
// a table rebuild, and an existing store refuses it until then. Its twin is
// RoadmapParse::canonicalKinds(); the two lists must name the same values.
constexpr const char *kKindCheck =
    "'implement','fix','audit-fix','review-fix','doc','doc-fix','refactor',"
    "'test','chore','release','perf','security','feature','enhancement',"
    "'investigate','research','accessibility','optimize','package',"
    "'marketing','ux'";

// ANTS-4622 § 2.2 — the mailbox schema, in ONE place because two call sites
// need it byte-identical: createSchema()'s ddl[] and upgradeLadder()'s 2 → 3
// rung. ANTS-3781 INV-8 requires a DDL-built store and a climbed one to hold
// the same sqlite_master text, and ANTS-3815's rung had to hand-reproduce an
// ALTER because a column can only be appended. A whole new TABLE has no such
// constraint — the rung can issue the identical statement — so sharing the
// literal makes INV-8 hold by construction rather than by remembering to keep
// two copies in step.
//
// Both length caps are byte-valued. SQLite's length() counts CHARACTERS on a
// TEXT value, so `length(body) <= 4096` would admit 4096 characters — up to
// 16 KiB of UTF-8, four times § 4's budget — and a handler validating bytes
// would accept bodies this constraint then rejected.
//
// created_at's GLOB is history.changed_at's, character for character, rather
// than a second timestamp convention.
constexpr const char *kMessageTableDdl = R"(CREATE TABLE message (
  message_id      INTEGER PRIMARY KEY,
  from_project_id INTEGER NOT NULL REFERENCES project(project_id),
  to_project_id   INTEGER NOT NULL REFERENCES project(project_id),
  from_session    TEXT NOT NULL DEFAULT ''
                    CHECK (length(CAST(from_session AS BLOB)) <= 128),
  created_at      TEXT NOT NULL
                    CHECK (created_at GLOB '[0-9][0-9][0-9][0-9]-[0-9][0-9]-[0-9][0-9]T[0-9][0-9]:[0-9][0-9]:[0-9][0-9]Z'),
  body            TEXT NOT NULL
                    CHECK (length(body) > 0
                       AND length(CAST(body AS BLOB)) <= 4096),
  acked_at        TEXT
                    CHECK (acked_at IS NULL OR acked_at GLOB '[0-9][0-9][0-9][0-9]-[0-9][0-9]-[0-9][0-9]T[0-9][0-9]:[0-9][0-9]:[0-9][0-9]Z')
))";

// Two indexes, not one, for the reason the FK block below states: SQLite does
// not auto-index foreign keys. `to_project_id` leads the inbox index;
// `from_project_id` leads nothing, and deregisterProject() deleted on it until
// ANTS-5366 § 2.2 made deregistering keep mail; the index stays, as shipped
// schema.
// `relationship` is the precedent — idx_rel_src AND idx_rel_dst, both ends,
// exactly as its delete is both ends.
constexpr const char *kMessageInboxIdxDdl =
    "CREATE INDEX idx_message_inbox ON message(to_project_id, acked_at)";
constexpr const char *kMessageFromIdxDdl =
    "CREATE INDEX idx_message_from  ON message(from_project_id)";

// ANTS-6758 — the mailbox's optional side table: when a snoozed message comes
// back, and when an unread one lapses. It is NOT part of the versioned schema:
// the first write that needs it creates it, and a build that predates it never
// looks. A kSchemaVersion bump would have locked every running session out of
// the store. A later bump may adopt it by running this statement in its rung.
// The cascade is for those older builds: they prune `message` without knowing
// this table, and SQLite may give a pruned id to a new message.
constexpr const char *kMessageTimingDdl = R"(CREATE TABLE IF NOT EXISTS message_timing (
  message_id     INTEGER PRIMARY KEY REFERENCES message(message_id) ON DELETE CASCADE,
  snoozed_until  TEXT
                   CHECK (snoozed_until IS NULL OR snoozed_until GLOB '[0-9][0-9][0-9][0-9]-[0-9][0-9]-[0-9][0-9]T[0-9][0-9]:[0-9][0-9]:[0-9][0-9]Z'),
  expires_at     TEXT
                   CHECK (expires_at IS NULL OR expires_at GLOB '[0-9][0-9][0-9][0-9]-[0-9][0-9]-[0-9][0-9]T[0-9][0-9]:[0-9][0-9]:[0-9][0-9]Z')
))";

// ANTS-4513 § 4.1 — the feedback corpus. Shared by createSchema() and the
// 4 → 5 rung for kMessageTableDdl's reason. A reporter is one
// *_Ants_MCP_Feedback.md file: `content` is the document verbatim and is the
// record; every feedback_finding column is derived from it, so the rows can
// always be rebuilt and never hold anything the text does not.
constexpr const char *kFeedbackReporterDdl = R"(CREATE TABLE feedback_reporter (
  reporter_id    INTEGER PRIMARY KEY,
  export_path    TEXT NOT NULL UNIQUE,
  content        TEXT NOT NULL,
  revision       INTEGER NOT NULL DEFAULT 1 CHECK (revision >= 1),
  export_sha256  TEXT,
  created_at     TEXT NOT NULL CHECK (created_at GLOB
    '[0-9][0-9][0-9][0-9]-[0-9][0-9]-[0-9][0-9]T[0-9][0-9]:[0-9][0-9]:[0-9][0-9]Z'),
  updated_at     TEXT NOT NULL CHECK (updated_at GLOB
    '[0-9][0-9][0-9][0-9]-[0-9][0-9]-[0-9][0-9]T[0-9][0-9]:[0-9][0-9]:[0-9][0-9]Z')
))";

constexpr const char *kFeedbackFindingDdl = R"(CREATE TABLE feedback_finding (
  reporter_id    INTEGER NOT NULL REFERENCES feedback_reporter(reporter_id),
  ordinal        INTEGER NOT NULL,
  heading        TEXT NOT NULL,
  heading_line   INTEGER NOT NULL,
  entry_heading  TEXT NOT NULL DEFAULT '',
  filed_on       TEXT CHECK (filed_on IS NULL OR filed_on GLOB
                   '[0-9][0-9][0-9][0-9]-[0-9][0-9]-[0-9][0-9]'),
  triage         TEXT NOT NULL CHECK (triage IN
                   ('untriaged','awaiting','closed','mapped','untagged')),
  ids            TEXT NOT NULL DEFAULT '[]',
  PRIMARY KEY (reporter_id, ordinal)
))";

constexpr const char *kFeedbackTriageIdxDdl =
    "CREATE INDEX idx_feedback_finding_triage ON feedback_finding(triage)";

// ANTS-7888 § 2.1 — a slug a project held before a rename, so mail to it still
// arrives. The CHECK is project.export_slug's. Shared verbatim with the 5 → 6
// rung, as kMessageTableDdl is.
constexpr const char *kProjectAliasDdl = R"(CREATE TABLE project_alias (
  alias       TEXT PRIMARY KEY
              CHECK (alias GLOB '[a-z0-9]*'
                 AND alias NOT GLOB '*[^a-z0-9-]*'),
  project_id  INTEGER NOT NULL REFERENCES project(project_id)
))";
constexpr const char *kProjectAliasIdxDdl =
    "CREATE INDEX idx_alias_project ON project_alias (project_id)";

bool exec(QSqlDatabase &db, const QString &sql, QString *error) {
    QSqlQuery q(db);
    if (q.exec(sql))
        return true;
    if (error)
        *error = q.lastError().text() + QStringLiteral(" [") + sql.left(120) + QStringLiteral("]");
    return false;
}

QString lastErr(const QSqlQuery &q) { return q.lastError().text(); }

// next() answers false for a failed step as for the last row, so every row loop
// asks which it was: a short list must not read as the whole one.
bool rowsEnded(const QSqlQuery &q, QString *error) {
    if (!q.lastError().isValid())
        return true;
    if (error)
        *error = lastErr(q);
    return false;
}

// ANTS-5304 — false, with the refusal in *error, for an id the store may not
// hold (RoadmapParse::isAsciiId).
bool storableId(const QString &id, QString *error) {
    if (RoadmapParse::isAsciiId(id))
        return true;
    if (error)
        *error = RoadmapParse::nonAsciiIdError(id);
    return false;
}

// The same-project rule's one lookup: which project owns this section.
// nullopt = no such section, or the read failed; every caller refuses either
// way. A SQLite CHECK may not contain a subquery, so the rule cannot live in
// the DDL — addSection(), putItem() and updateSection() enforce it with this.
// fileItem() needs the item's project in the same read, so it joins instead.
std::optional<qint64> sectionProjectId(const QSqlDatabase &db, qint64 sectionId) {
    QSqlQuery q(db);
    q.prepare(QStringLiteral("SELECT project_id FROM section WHERE section_id = ?"));
    q.addBindValue(sectionId);
    if (!q.exec() || !q.next())
        return std::nullopt;
    return q.value(0).toLongLong();
}

// ANTS-4908 § 2.2 — the `extras` text without the Colony record, for every
// reader but colonyRows(). Text that carries no record comes back unchanged.
QString extrasWithoutColony(const QString &text) {
    if (!text.contains(QLatin1String(RoadmapStore::kColonyKey)))
        return text;
    QJsonObject o = QJsonDocument::fromJson(text.toUtf8()).object();
    o.remove(QLatin1String(RoadmapStore::kColonyKey));
    return RoadmapStore::canonicalJson(o);
}

std::optional<QJsonObject> storedExtras(QSqlDatabase &db, qint64 itemPk, QString *error) {
    QSqlQuery q(db);
    q.prepare(QStringLiteral("SELECT extras FROM item WHERE item_pk = ?"));
    q.addBindValue(itemPk);
    if (!q.exec() || !q.next()) {
        if (error)
            *error = q.lastError().isValid() ? lastErr(q)
                                             : QStringLiteral("no item %1").arg(itemPk);
        return std::nullopt;
    }
    return QJsonDocument::fromJson(q.value(0).toString().toUtf8()).object();
}

// ANTS-5499 — a read-then-write method takes the write lock BEFORE its read.
// Read first and the connection holds a snapshot; a write another connection
// commits meanwhile makes that snapshot stale, and SQLite refuses the upgrade
// at once with "database is locked", without honouring busy_timeout.
// BEGIN IMMEDIATE waits under busy_timeout instead. Opened only when no
// transaction is already open; any return before commit() rolls back.
//
// Every writer that opens its own transaction when the caller has none uses
// this. begin()/commit() are the caller's explicit transaction: they also
// set m_inTransaction and reset the written-items gate scope and the history
// total, which a self-contained write does not need.
class ImmediateTx {
public:
    ImmediateTx(QSqlDatabase &db, bool alreadyOpen) : m_db(db), m_owns(!alreadyOpen) {}
    ~ImmediateTx() {
        if (m_owns && m_open)
            exec(m_db, QStringLiteral("ROLLBACK"), nullptr);
    }
    bool begin(QString *error) {
        if (!m_owns)
            return true;
        m_open = exec(m_db, QStringLiteral("BEGIN IMMEDIATE"), error);
        return m_open;
    }
    bool commit(QString *error) {
        if (!m_owns)
            return true;
        if (!exec(m_db, QStringLiteral("COMMIT"), error))
            return false;   // the destructor rolls back
        m_open = false;
        return true;
    }

private:
    QSqlDatabase &m_db;
    bool m_owns;
    bool m_open = false;
};

// The item columns a field-at-a-time write may target.
bool isWritableItemField(const QString &field) {
    static const QStringList writable = {
        QStringLiteral("headline"), QStringLiteral("layman"), QStringLiteral("status"),
        QStringLiteral("kind"),     QStringLiteral("source"), QStringLiteral("resolution"),
        QStringLiteral("body"),     QStringLiteral("milestone"),
        QStringLiteral("priority"),
        QStringLiteral("visibility"), QStringLiteral("last_modified"),
        QStringLiteral("shipped"),  QStringLiteral("created"),
        // ANTS-3767 — the three JSON columns. They take a JSON TEXT value, not
        // prose, so they are validated and canonicalised before the UPDATE;
        // everything else in this list is stored as given.
        QStringLiteral("lanes"), QStringLiteral("evidence"), QStringLiteral("extras"),
    };
    return writable.contains(field);
}

// An item's stored provenance JSON with `key` set to `value`, canonicalised.
// Merged, not replaced (ANTS-3765 § 2.6): every other key keeps the
// provenance it had.
QString provenanceWith(const QString &storedJson, const QString &key,
                       const QString &value) {
    QJsonObject prov = QJsonDocument::fromJson(storedJson.toUtf8()).object();
    prov.insert(key, value);
    return RoadmapStore::canonicalJson(prov);
}

// The same, read from item `itemPk`. nullopt with "no such item" when the row
// is absent, and with SQLite's own text when the read fails.
std::optional<QString> mergedItemProvenance(const QSqlDatabase &db, qint64 itemPk,
                                            const QString &key, const QString &value,
                                            QString *error) {
    QSqlQuery cur(db);
    cur.prepare(QStringLiteral("SELECT provenance FROM item WHERE item_pk = ?"));
    cur.addBindValue(itemPk);
    if (!cur.exec() || !cur.next()) {
        if (error)
            *error = cur.lastError().isValid() ? lastErr(cur)
                                               : QStringLiteral("no such item %1").arg(itemPk);
        return std::nullopt;
    }
    return provenanceWith(cur.value(0).toString(), key, value);
}

// ANTS-5643 — the refusal a store too new for this build gives. It names the
// remedy because a schema bump reaches every running session at once, and
// each one otherwise has to be told by hand.
QString newerSchemaError(int seen) {
    return QStringLiteral("store schema %1 is newer than this build's %2. Restart the "
                          "MCP server to load the newer build: in Claude Code, type /mcp. "
                          "The Ants Terminal window itself needs a relaunch.")
        .arg(seen).arg(RoadmapStore::kSchemaVersion);
}

} // namespace

// ANTS-6649 row 1336 — an UPDATE matching no row SUCCEEDS in SQLite, so a
// setter that checked only exec() claimed to write a row that does not exist.
// `missing` is the refusal for that case.
bool RoadmapStore::execOneRow(QSqlQuery &q, const QString &missing, QString *error) {
    if (!q.exec()) {
        if (error)
            *error = lastErr(q);
        return false;
    }
    if (q.numRowsAffected() == 1)
        return true;
    if (error)
        *error = missing;
    return false;
}

RoadmapStore::RoadmapStore(QString dbPath, qint64 historyCapBytes, Access access)
    : m_path(dbPath.isEmpty() ? defaultPath() : std::move(dbPath)),
      m_historyCap(historyCapBytes), m_access(access) {
    // One QSqlDatabase connection name per instance: two stores in one process
    // (the tests open several) must not share a connection.
    static std::atomic<quint64> counter{0};
    m_connName = QStringLiteral("ants_roadmapstore_%1").arg(counter.fetch_add(1));
}

RoadmapStore::~RoadmapStore() {
    if (m_db.isOpen()) {
        // Refresh the planner's stale statistics on the way out. Cheap by
        // design — it ANALYZEs only what this connection actually touched —
        // and it is the difference between a query plan chosen from real row
        // counts and one chosen from none at all.
        QSqlQuery(m_db).exec(QStringLiteral("PRAGMA optimize"));
        m_db.close();
    }
    m_db = QSqlDatabase();
    QSqlDatabase::removeDatabase(m_connName);
}

QString RoadmapStore::defaultPath() {
    // GenericDataLocation, never AppDataLocation, and never a cache root.
    const QString dir =
        QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) +
        QStringLiteral("/ants-terminal");
    return dir + QStringLiteral("/roadmap.sqlite");
}

QString RoadmapStore::canonicalJson(const QJsonValue &o) {
    // § 2.3 requires the JSON columns to be held in RFC 8785 canonical form,
    // so the export can copy those bytes rather than transform them. This used
    // to be QJsonDocument(o).toJson(Compact) on the reasoning that sorted keys
    // plus compact output IS JCS for the shapes the store writes — true for
    // every shape except one: `extras` is free-form (roadmap-data-model.md
    // § 7.7) and can hold a double, and ANTS-3761 § 2.2 measured Qt against
    // the RFC's own number table at 21 of 24. A store holding non-canonical
    // bytes breaks INV-1 at the far end of the round-trip, where it is hardest
    // to attribute.
    QByteArray out;
    if (!JsonCanonical::serialise(o, &out))
        return QString();  // callers write this into a NOT NULL column; an
                           // empty string fails the insert rather than
                           // silently storing non-canonical bytes
    return QString::fromUtf8(out);
}

bool RoadmapStore::applyPragmas(QString *error) {
    // Applied on EVERY connection at open, not once at creation.
    // foreign_keys is per-connection and defaults OFF, so without it every
    // REFERENCES in the schema is decorative.
    // busy_timeout goes first so nothing that can block runs before the
    // deadline is set. It restates rather than establishes it: Qt's QSQLITE
    // plugin already calls sqlite3_busy_timeout with a 5000 ms default of its
    // own (the QSQLITE_BUSY_TIMEOUT connect option) — measured, by dropping
    // this line and reading the pragma back. It stays because a durability
    // contract should not rest on an undocumented driver default a Qt upgrade
    // can change underneath it.
    //
    // Everything here is CONNECTION-scoped and must be re-issued on every
    // open. journal_size_limit is on this list because it was measured to be,
    // not because it reads that way: setting it, reconnecting and reading it
    // back returns -1. That is worth stating because the obvious classification
    // is wrong in the same direction on a sibling project, where it was moved
    // to a once-per-boot init path and is consequently not in force on the
    // connections that actually serve requests.
    QStringList pragmas{
        QStringLiteral("PRAGMA busy_timeout = %1")
            .arg(m_access == Access::Bulk ? kBulkBusyTimeoutMs : kBusyTimeoutMs),
        QStringLiteral("PRAGMA foreign_keys = ON"),   // per-connection; OFF by default
        QStringLiteral("PRAGMA synchronous  = FULL"), // primary store, not a cache
        // Bounds the WAL rather than the store: without it one large
        // transaction leaves a WAL that never shrinks back.
        QStringLiteral("PRAGMA journal_size_limit = %1").arg(kJournalSizeLimitBytes),
    };
    if (m_access == Access::Bulk) {
        // Only the bulk profile. A larger page cache is real resident memory,
        // and ANTS-3761's INV-12 budgets the export a peak-RSS delta under
        // 4 MiB — so the interactive/export profile stays on SQLite's 2 MiB
        // default and migration, which has no such budget, gets the cache.
        pragmas << QStringLiteral("PRAGMA cache_size = -%1").arg(kBulkCacheKiB);
    }
    // Deliberately NOT set, either profile:
    //   mmap_size   — maps the store into the address space, which makes the
    //                 export's own reads RESIDENT and breaks INV-12's delta
    //                 measurement for reasons unrelated to streaming.
    //   temp_store  — MEMORY would build a sort's temp b-tree in RAM, and
    //                 `history` is bounded at 250 MiB. Spilling to disk is the
    //                 safer failure.
    // Both are standard performance pragmas elsewhere; here they trade against
    // a stated memory budget and lose.
    for (const QString &p : pragmas) {
        QSqlQuery q(m_db);
        if (!q.exec(p)) {
            if (error)
                *error = lastErr(q) + QStringLiteral(" [") + p + QStringLiteral("]");
            return false;
        }
    }
    return enableWal(m_db, error);
}

bool RoadmapStore::enableWal(QSqlDatabase &db, QString *error, int timeoutMs) {
    // The one statement busy_timeout does NOT cover. Switching to WAL takes an
    // EXCLUSIVE lock, and SQLite acquires it below the busy handler, so a
    // second instance opening the same store gets an immediate SQLITE_BUSY no
    // matter what the deadline says — verified, not reasoned: INV-15's forked
    // openers failed here on 18 of 25 runs with "database is locked" while
    // busy_timeout was already 5000.
    //
    // Only CREATION contends, and that is worth stating because the obvious
    // guard is wrong. A read-before-write ("skip the pragma if the mode is
    // already wal") was tried and removed: SQLite takes the exclusive lock
    // only when the mode actually CHANGES, so on an existing WAL store the
    // pragma is already a no-op and the guard changed no observable behaviour
    // — measured, by deleting it and re-running the contention test, which
    // stayed green. What actually stopped every open queueing behind a writer
    // was createSchema()'s user_version fast path, not anything here.
    QElapsedTimer clock;
    clock.start();
    QString last;
    for (;;) {
        QSqlQuery q(db);
        if (q.exec(QStringLiteral("PRAGMA journal_mode = WAL")) && q.next() &&
            q.value(0).toString().compare(QLatin1String("wal"), Qt::CaseInsensitive) == 0)
            return true;
        // A successful exec reporting a mode other than WAL is a failure too:
        // SQLite answers with the mode still in force, not with an error.
        last = q.lastError().text();
        if (clock.elapsed() >= timeoutMs)
            break;
        QThread::msleep(10);
    }
    if (error)
        *error = last + QStringLiteral(" [PRAGMA journal_mode = WAL, after %1 ms]")
                            .arg(timeoutMs);
    return false;
}

// ANTS-4499 — see the header for the name, which must stay outside the weekly
// prune glob.
QString RoadmapStore::defaultSnapshotPath() {
    return QFileInfo(defaultPath()).absolutePath()
           + QStringLiteral("/pre-migrate.sqlite");
}

namespace {
// ANTS-6649 row 153 — see setBeforeVacuumHookForTest(). Never set outside a test.
std::function<void(const QString &)> g_beforeVacuumHook;

// ANTS-6731 — whether `path` is a copy of a roadmap store: it opens read-only
// and carries the store's core tables. Every SQLite file shares the header, so
// the header alone would let a mistyped backup_to replace another program's
// database.
bool isRoadmapStoreFile(const QString &path) {
    static std::atomic<int> serial{0};
    const QString conn = QStringLiteral("roadmap_snapshot_check_%1").arg(++serial);
    bool ours = false;
    {
        QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), conn);
        db.setDatabaseName(path);
        db.setConnectOptions(QStringLiteral("QSQLITE_OPEN_READONLY"));
        if (db.open()) {
            QSqlQuery q(db);
            ours = q.exec(QStringLiteral(
                       "SELECT COUNT(*) FROM sqlite_master WHERE type = 'table' "
                       "AND name IN ('project', 'section', 'item', 'element')"))
                   && q.next() && q.value(0).toInt() == 4;
            q.finish();
            db.close();
        }
    }
    QSqlDatabase::removeDatabase(conn);
    return ours;
}
}  // namespace

void RoadmapStore::setBeforeVacuumHookForTest(std::function<void(const QString &)> hook) {
    g_beforeVacuumHook = std::move(hook);
}

// ANTS-4499 — see the header for why VACUUM INTO and not a file copy.
bool RoadmapStore::snapshotTo(const QString &destPath, QString *error) {
    const auto fail = [&](const QString &message) {
        if (error)
            *error = message;
        return false;
    };
    if (!m_db.isOpen())
        return fail(QStringLiteral("store is not open"));
    if (destPath.isEmpty())
        return fail(QStringLiteral("snapshot destination is empty"));

    const QString destDir = QFileInfo(destPath).absolutePath();
    if (!QDir().mkpath(destDir))
        return fail(QStringLiteral("cannot create snapshot directory %1").arg(destDir));

    // VACUUM INTO refuses a target that already exists unless it is empty, so
    // the temp name has to be cleared before it runs — including after an earlier run died between the
    // vacuum and the rename below.
    // ANTS-5466 — `backup_to` is not confined to a project, so a file already
    // at either path is removed only when it is one of ours: at the
    // destination a roadmap store copy (ANTS-6731), at the temp path a SQLite
    // database or the empty file a run killed before writing leaves. Anything
    // else is refused and left alone.
    const auto replaceable = [](const QString &path, bool emptyIsOurs) {
        QFile f(path);
        if (!f.open(QIODevice::ReadOnly)) return false;
        if (emptyIsOurs && f.size() == 0) return true;
        static const QByteArray kSqliteMagic("SQLite format 3\0", 16);
        return f.read(kSqliteMagic.size()) == kSqliteMagic;
    };
    const QString tmp = destPath + QStringLiteral(".partial");
    // Two migrations share the default destination and so `tmp`: without one
    // turn at a time, one removes and renames the file the other is filling.
    // A live holder is never taken for stale, however long its vacuum runs.
    QLockFile turn(tmp + QStringLiteral(".lock"));
    turn.setStaleLockTime(0);
    if (!turn.tryLock(5000) && turn.error() == QLockFile::LockFailedError)
        return fail(QStringLiteral("another snapshot is being written to %1").arg(destPath));
    // ANTS-6451 — the live store is a SQLite database too, so the check below
    // would let a snapshot replace it while it is open. Its -wal and -shm fail
    // that check already: neither starts with the SQLite header.
    const QString destCanon = QFileInfo(destPath).canonicalFilePath();
    if (!destCanon.isEmpty() && destCanon == QFileInfo(m_path).canonicalFilePath())
        return fail(QStringLiteral("%1 is the live store; not replacing it").arg(destPath));
    if (QFile::exists(destPath)
        && !(replaceable(destPath, false) && isRoadmapStoreFile(destPath)))
        return fail(QStringLiteral("%1 exists and is not a roadmap store snapshot; "
                                   "not replacing it").arg(destPath));
    if (QFile::exists(tmp) && !replaceable(tmp, true))
        return fail(QStringLiteral("%1 exists and is not a SQLite database; "
                                   "not replacing it").arg(tmp));
    if (QFile::exists(tmp) && !QFile::remove(tmp))
        return fail(QStringLiteral("cannot clear stale %1").arg(tmp));
    // ANTS-6649 row 153 — created empty and owner-only before the vacuum fills
    // it. Left to SQLite, it is created with the umask's mode and stays
    // readable by others until the chmod below.
    {
        QFile fresh(tmp);
        if (!fresh.open(QIODevice::WriteOnly | QIODevice::NewOnly))
            return fail(QStringLiteral("cannot create %1").arg(tmp));
        if (!setOwnerOnlyPerms(fresh)) {
            fresh.close();
            QFile::remove(tmp);
            return fail(QStringLiteral("cannot set 0600 on %1").arg(tmp));
        }
    }
    if (const auto hook = g_beforeVacuumHook)   // test only
        hook(tmp);

    QSqlQuery q(m_db);
    // Bound rather than interpolated: the destination is caller data, and a
    // quote in it would otherwise end the SQL string.
    q.prepare(QStringLiteral("VACUUM INTO ?"));
    q.addBindValue(tmp);
    if (!q.exec()) {
        const QString why = q.lastError().text();
        QFile::remove(tmp);
        return fail(QStringLiteral("VACUUM INTO %1 failed: %2").arg(tmp, why));
    }

    // Mode 0600 again, in case the file was replaced since it was created
    // above: one file here holds every project's roadmap on this machine.
    if (!QFile::setPermissions(tmp, QFileDevice::ReadOwner | QFileDevice::WriteOwner)) {
        QFile::remove(tmp);
        return fail(QStringLiteral("cannot set 0600 on %1").arg(tmp));
    }

    // ANTS-6733 L14-03 — rename(2), which replaces the previous snapshot in one
    // step. QFile::rename() will not replace a target, and removing it first
    // left a window with no snapshot at destPath.
    if (std::rename(QFile::encodeName(tmp).constData(),
                    QFile::encodeName(destPath).constData()) != 0) {
        QFile::remove(tmp);
        return fail(QStringLiteral("cannot rename %1 to %2").arg(tmp, destPath));
    }
    return true;
}

bool RoadmapStore::open(QString *error) {
    static std::atomic<quint64> openSerials{0};
    m_openSerial = ++openSerials;   // ANTS-7392 — a reopen is a new witness
    m_knownDigest.reset();          // ANTS-7960 — and a new connection's marks
    const QFileInfo fi(m_path);
    if (!QDir().mkpath(fi.absolutePath())) {
        if (error)
            *error = QStringLiteral("cannot create %1").arg(fi.absolutePath());
        return false;
    }

    // ANTS-5086 — a new store file is created owner-only before SQLite writes
    // the schema into it; the chmod after createSchema() left it at umask
    // permissions for the whole creation transaction.
    if (!QFileInfo::exists(m_path)) {
        QFile created(m_path);
        if (created.open(QIODevice::WriteOnly | QIODevice::NewOnly)) {
            if (!setOwnerOnlyPerms(created))
                warnNotOwnerOnly(m_path, "roadmap store");
            created.close();
        }
    }

    m_db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), m_connName);
    m_db.setDatabaseName(m_path);
    if (!m_db.open()) {
        // A Qt SQL build with no QSQLITE driver fails HERE, not at link time.
        if (error)
            *error = m_db.lastError().text();
        return false;
    }
    if (!applyPragmas(error))
        return false;
    if (!createSchema(error))
        return false;

    // INV-17 — the store and BOTH WAL sidecars are 0600. They carry the same
    // content, including visibility:internal items, so securing only the main
    // file would be theatre. The sidecars exist only while a connection is
    // open and a write has happened, so this runs after createSchema().
    // ANTS-5151 — warn, never refuse (user decision): refusing to open would
    // lock every project on the machine out of its roadmap. A sidecar that
    // does not exist yet is not a failure.
    if (!setOwnerOnlyPerms(m_path))
        warnNotOwnerOnly(m_path, "roadmap store");
    for (const QString &sidecar : {m_path + QStringLiteral("-wal"),
                                   m_path + QStringLiteral("-shm")}) {
        if (QFileInfo::exists(sidecar) && !setOwnerOnlyPerms(sidecar))
            warnNotOwnerOnly(sidecar, "roadmap store");
    }
    return true;
}

// ANTS-3781 § 2.1 — the production ladder. INV-4 is what makes a bump without a
// rung a red test rather than a thing to remember.
//
// A function-local static, so it is built once on first call.
const QVector<RoadmapStore::Upgrade> &RoadmapStore::upgradeLadder() {
    static const QVector<Upgrade> ladder = {
        // ANTS-3815 § 2.2 — the first rung. Written FROM the diff createSchema()'s
        // DDL took, not from the shape intended (ANTS-3781 § 2.1's obligation on
        // whoever bumps); ANTS-3815 INV-3 is what proves the two agree.
        //
        // DEFAULT '' is load-bearing, not decoration: SQLite refuses
        // `ADD COLUMN … NOT NULL` with no default on a table that HAS ROWS and
        // accepts it on an empty one (measured, 3.53.2). A defaultless rung
        // would therefore pass against every empty test store and fail against
        // every real one — the worst available shape for a migration.
        Upgrade{2, {QStringLiteral(
            "ALTER TABLE project ADD COLUMN source_format TEXT NOT NULL DEFAULT '' "
            "CHECK (source_format IN ('', 'ants-v1', 'github-task-list', 'pass-headings'))")}},
        // ANTS-4622 § 2.2 — the second rung, and a different shape from the
        // first. ANTS-3815 had to hand-write an ALTER because a column can only
        // be appended, which is why ANTS-3781 INV-8 exists to catch the two
        // texts drifting. A whole new table is issued identically on both
        // paths, so this rung names the SAME constants createSchema() does and
        // the two stores cannot disagree.
        Upgrade{3, {QString::fromUtf8(kMessageTableDdl),
                    QString::fromUtf8(kMessageInboxIdxDdl),
                    QString::fromUtf8(kMessageFromIdxDdl)}},
        // ANTS-5366 § 2.1 — back to the first rung's shape: a column, so an
        // ALTER carrying the DDL's column text. No default is needed, unlike
        // rung 2, because the column is nullable.
        Upgrade{4, {QStringLiteral(
            "ALTER TABLE project ADD COLUMN deregistered_at TEXT "
            "CHECK (deregistered_at IS NULL OR deregistered_at GLOB "
            "'[0-9][0-9][0-9][0-9]-[0-9][0-9]-[0-9][0-9]T[0-9][0-9]:[0-9][0-9]:[0-9][0-9]Z')")}},
        // ANTS-4513 § 4.1 — rung 3's shape again: whole new tables, issued
        // from the same constants createSchema() uses.
        Upgrade{5, {QString::fromUtf8(kFeedbackReporterDdl),
                    QString::fromUtf8(kFeedbackFindingDdl),
                    QString::fromUtf8(kFeedbackTriageIdxDdl)}},
        // ANTS-7888 § 2.1 — rung 3's shape: a whole new table.
        Upgrade{6, {QString::fromUtf8(kProjectAliasDdl),
                    QString::fromUtf8(kProjectAliasIdxDdl)}},
    };
    return ladder;
}

// ANTS-3781 § 2.1 / INV-1..INV-3, INV-7. Runs entirely inside the CALLER's
// transaction (see the header's precondition), so this function opens none of
// its own and the stamp below is durable only once the caller commits.
bool RoadmapStore::applyUpgrades(QSqlDatabase &db, int from, int to,
                                 const QVector<Upgrade> &ladder, QString *error) {
    // Degenerate rule 1, and it is FIRST because rule 2 overlaps it: version 0
    // is a store with no schema, which the DDL creates rather than a rung, and
    // a negative value is a corrupt pragma. createSchema() routes every
    // non-zero version here precisely so this arm can refuse legibly instead of
    // the DDL answering with `table already exists`.
    if (from < 1) {
        if (error)
            *error = QStringLiteral(
                         "cannot upgrade roadmap store schema %1 to %2: version 0 is a "
                         "store with no schema, which is the DDL's case, and a negative "
                         "version is a corrupt user_version pragma")
                         .arg(from)
                         .arg(to);
        return false;
    }
    // Degenerate rule 2 — an empty climb. A downgrade range lands here as a
    // silent no-op by design; refusing a downgrade is createSchema()'s
    // `version > kSchemaVersion` arm, two branches above this call.
    if (from >= to)
        return true;

    // PASS ONE — validate the WHOLE range and execute nothing (INV-2). A single
    // pass that looked each rung up as it reached it would run rung 2's
    // statements before discovering rung 3 was missing, leaving a half-climbed
    // store for the caller to roll back.
    for (int v = from + 1; v <= to; ++v) {
        int rungs = 0;
        for (const Upgrade &u : ladder)
            if (u.to == v)
                ++rungs;
        if (rungs != 1) {
            if (error)
                *error = QStringLiteral(
                             "cannot upgrade roadmap store schema %1 to %2: version %3 has "
                             "%4 upgrade rungs, expected exactly one")
                             .arg(from)
                             .arg(to)
                             .arg(v)
                             .arg(rungs);
            return false;
        }
    }

    // PASS TWO — ascending VERSION order, not declaration order (INV-1).
    for (int v = from + 1; v <= to; ++v) {
        for (const Upgrade &u : ladder) {
            if (u.to != v)
                continue;
            for (const QString &stmt : u.statements) {
                QString why;
                if (!exec(db, stmt, &why)) {
                    if (error)
                        *error = QStringLiteral("cannot upgrade roadmap store schema %1 to "
                                                "%2: the rung to version %3 failed: %4")
                                     .arg(from)
                                     .arg(to)
                                     .arg(v)
                                     .arg(why);
                    return false;
                }
            }
        }
    }

    // One stamp, after the last rung — never per rung, so the version moves
    // only once and only if every rung landed (INV-1).
    QString why;
    if (!exec(db, QStringLiteral("PRAGMA user_version = %1").arg(to), &why)) {
        if (error)
            *error = QStringLiteral("cannot upgrade roadmap store schema %1 to %2: "
                                    "stamping user_version failed: %3")
                         .arg(from)
                         .arg(to)
                         .arg(why);
        return false;
    }
    return true;
}

namespace {

// ANTS-7093 — the stored schema version, or nullopt when it cannot be read.
std::optional<int> readUserVersion(QSqlDatabase &db) {
    QSqlQuery q(db);
    if (q.exec(QStringLiteral("PRAGMA user_version")) && q.next())
        return q.value(0).toInt();
    return std::nullopt;
}

// ANTS-7093 — the DDL a brand-new store is built from, at kSchemaVersion.
//
// THE TEXT BELOW IS PART OF THE SCHEMA. SQLite stores a CREATE TABLE
// verbatim, comments included, and an ALTER splices in only the column
// definition it is handed. So two rules follow (INV-3 checks them):
//
//   1. A new column's rationale goes HERE, above the array — not as a `--`
//      comment beside it. Such a comment would exist in a DDL-built store
//      and not in a climbed one, and the two could never compare equal under
//      any normalisation.
//   2. No EXISTING character of a shipped CREATE TABLE may change — comments
//      included. The ONLY permitted edit is appending a new column
//      definition last, which is exactly what a rung reproduces. A climbed
//      store replays the frozen text of the version that created it, so
//      editing a word *inside* one forks the two stores permanently for no
//      schema benefit.
//
// So `section.source_path`'s frozen comment below, which says a later column is
// "an ALTER in a rung rather than an edit here", is wrong: a bump is BOTH, as
// two expressions of one change (ANTS-3781 § 2.1).
//
// ANTS-3815 § 2.1 — `project.source_format` records which roadmap dialect the
// migration read this project's LIVE roadmap (source index 0) in. '' means
// "not recorded" and is not a format: it is what a version-1 row takes when
// the rung runs, because a rung is SQL and cannot open a roadmap to classify
// it. § 2.4 makes that the "behave exactly as version 1 did" path.
//
// APPENDED LAST in the CREATE TABLE, and that is a rule rather than a layout
// preference: ALTER TABLE ADD COLUMN can only append, so the climbed store's
// column order is fixed for it and a DDL grouping this beside `root` would
// build a different table. Every future column inherits the constraint.
//
// ANTS-5366 § 2.1 — `project.deregistered_at`, appended last at version 4.
// NULL means registered. deregisterProject() sets it instead of deleting
// the row, so a departed project keeps its mailbox and its project_id is
// never handed to another (ANTS-5483: `INTEGER PRIMARY KEY` without
// AUTOINCREMENT reuses the highest deleted rowid, and AUTOINCREMENT cannot
// be added to a shipped table). Nullable with no default, so the rung's
// ALTER succeeds on a table that has rows. The GLOB is
// `message.created_at`'s, character for character.
QStringList freshSchemaDdl() {
    return {
        QStringLiteral(R"(CREATE TABLE project (
  project_id   INTEGER PRIMARY KEY,
  root         TEXT UNIQUE,
  name         TEXT NOT NULL,
  export_slug  TEXT NOT NULL UNIQUE
                 CHECK (export_slug GLOB '[a-z0-9]*'
                    AND export_slug NOT GLOB '*[^a-z0-9-]*'),
  legend       TEXT NOT NULL DEFAULT '{}',
  source_format TEXT NOT NULL DEFAULT ''
                 CHECK (source_format IN ('', 'ants-v1', 'github-task-list', 'pass-headings')),
  deregistered_at TEXT
                 CHECK (deregistered_at IS NULL OR deregistered_at GLOB '[0-9][0-9][0-9][0-9]-[0-9][0-9]-[0-9][0-9]T[0-9][0-9]:[0-9][0-9]:[0-9][0-9]Z')
))"),
        QStringLiteral(R"(CREATE TABLE id_prefix (
  project_id   INTEGER NOT NULL REFERENCES project(project_id),
  prefix       TEXT NOT NULL,
  high_water   INTEGER NOT NULL,
  PRIMARY KEY (project_id, prefix)
))"),
        QStringLiteral(R"(CREATE TABLE section (
  section_id  INTEGER PRIMARY KEY,
  project_id  INTEGER NOT NULL REFERENCES project(project_id),
  slug        TEXT NOT NULL,
  title       TEXT NOT NULL,
  level       INTEGER NOT NULL,
  intro       TEXT,
  parent_id   INTEGER REFERENCES section(section_id),
  -- ANTS-3782 § 2.1. Which source file this section was read from,
  -- project-root-relative; NULL is the live roadmap. It is the only record of
  -- that fact -- the migration plan holds a source index and is discarded at
  -- commit -- so without it ANTS-3758 re-emits a rotated archive back into
  -- ROADMAP.md. In this DDL rather than an ALTER, and at user_version 1: no
  -- store is reachable from user-facing code yet, so there is nothing to
  -- migrate and a bump would manufacture an upgrade case in order to migrate
  -- zero stores. That freedom expires at ANTS-3758's cutover. ANTS-3781 has
  -- since built what follows -- applyUpgrades() above -- so a later column is
  -- an ALTER in a rung rather than an edit here, and it no longer touches the
  -- export goldens: the export carries its own record-version constant now.
  source_path TEXT,
  -- ANTS-3796 § 2.1. Document order among THIS PROJECT's sections -- one
  -- sequence over every section, not one per parent -- and the only record of
  -- it: the migration plan knows it while it runs (sourceIndex, firstLine) and
  -- discards it at commit, exactly as it did source_path above. Without it
  -- siblings are ordered only by the section_id surrogate, which a rebuild
  -- reassigns in (depth, slug) order, so ANTS-3758's render would re-file this
  -- project's own prose sections among its version numbers on the first
  -- recovery from backup.
  --
  -- Project-wide rather than per-parent so that parents-before-children falls
  -- out of the data (a heading precedes its subheadings in the file it was read
  -- from) instead of needing UNIQUE (parent_id, position), which SQLite would
  -- not bind anyway: it treats NULLs as distinct, so the top-level siblings
  -- that actually reorder would be unconstrained.
  --
  -- Deliberately NOT UNIQUE (project_id, position), which reads like the
  -- obvious constraint. `element` gets away with UNIQUE (section_id, position)
  -- only because clearSectionElements() lets the migration delete and rewrite
  -- the whole sequence; sections cannot be cleared (element.section_id and item
  -- filing reference them), so a re-run swapping two sections would collide
  -- mid-update with no escape -- SQLite offers DEFERRABLE INITIALLY DEFERRED
  -- for foreign keys only. Distinctness is a writer's obligation within a run's
  -- plan; sectionOrderLess()'s (position, slug) key is total regardless.
  --
  -- NOT NULL with no default, so every writer states it rather than silently
  -- taking 0. At user_version 1 for the reason source_path above records, and
  -- this is the LAST change entitled to that freedom: it expires at ANTS-3758's
  -- cutover.
  position    INTEGER NOT NULL,
  UNIQUE (project_id, slug)
))"),
        QStringLiteral(R"(CREATE TABLE item (
  item_pk      INTEGER PRIMARY KEY,
  project_id   INTEGER NOT NULL REFERENCES project(project_id),
  id           TEXT NOT NULL,
  id_fold      TEXT GENERATED ALWAYS AS (lower(id)) VIRTUAL,
  id_origin    TEXT NOT NULL CHECK (id_origin IN
                 ('parsed','synthesised','quarantined')),
  status       TEXT NOT NULL CHECK (status IN
                 ('planned','in-progress','shipped','considered','dropped')),
  headline     TEXT NOT NULL,
  layman       TEXT,
  kind         TEXT NOT NULL CHECK (kind IN ()") + QString::fromLatin1(kKindCheck) + QStringLiteral(R"()),
  source       TEXT NOT NULL,
  priority     INTEGER CHECK (priority IS NULL OR priority BETWEEN 1 AND 5),
  visibility   TEXT NOT NULL DEFAULT 'public'
                 CHECK (visibility IN ('public','internal')),
  milestone    TEXT,
  resolution   TEXT,
  body         TEXT,
  created      TEXT CHECK (created       IS NULL OR created       GLOB '[0-9][0-9][0-9][0-9]-[0-9][0-9]-[0-9][0-9]'),
  last_modified TEXT CHECK (last_modified IS NULL OR last_modified GLOB '[0-9][0-9][0-9][0-9]-[0-9][0-9]-[0-9][0-9]'),
  shipped      TEXT CHECK (shipped       IS NULL OR shipped       GLOB '[0-9][0-9][0-9][0-9]-[0-9][0-9]-[0-9][0-9]'),
  lanes        TEXT NOT NULL DEFAULT '[]',
  evidence     TEXT NOT NULL DEFAULT '[]',
  extras       TEXT NOT NULL DEFAULT '{}',
  provenance   TEXT NOT NULL DEFAULT '{}',
  UNIQUE (project_id, id_fold)
))"),
        QStringLiteral(R"(CREATE TABLE element (
  element_id  INTEGER PRIMARY KEY,
  section_id  INTEGER NOT NULL REFERENCES section(section_id),
  position    INTEGER NOT NULL,
  kind        TEXT NOT NULL CHECK (kind IN ('item','narration','table')),
  item_pk     INTEGER REFERENCES item(item_pk),
  payload     TEXT,
  UNIQUE (section_id, position),
  CHECK ((kind = 'item') = (item_pk IS NOT NULL)
     AND (kind = 'item') = (payload IS NULL))
))"),
        QStringLiteral(R"(CREATE TABLE relationship (
  rel_id      INTEGER PRIMARY KEY,
  type        TEXT NOT NULL CHECK (type IN ('splits-from','blocked-by',
                'duplicate-of','supersedes','relates-to','specified-by')),
  src_pk      INTEGER NOT NULL REFERENCES item(item_pk),
  dst_pk      INTEGER REFERENCES item(item_pk),
  dst_project TEXT,
  dst_id_fold TEXT,
  dst_path    TEXT,
  CHECK ((dst_pk IS NOT NULL) + (dst_project IS NOT NULL) + (dst_path IS NOT NULL) = 1),
  CHECK ((dst_project IS NULL) = (dst_id_fold IS NULL)),
  CHECK (dst_pk IS NULL OR dst_pk <> src_pk)
))"),
        QStringLiteral(R"(CREATE TABLE history (
  history_id  INTEGER PRIMARY KEY,
  item_pk     INTEGER NOT NULL REFERENCES item(item_pk),
  changed_at  TEXT NOT NULL
                CHECK (changed_at GLOB '[0-9][0-9][0-9][0-9]-[0-9][0-9]-[0-9][0-9]T[0-9][0-9]:[0-9][0-9]:[0-9][0-9]Z'),
  seq         INTEGER NOT NULL,
  field       TEXT NOT NULL,
  old_value   TEXT,
  new_value   TEXT,
  UNIQUE (item_pk, changed_at, seq)
))"),
        // feedback_ref and citation stay empty unless an import restores rows
        // into them: no verb writes either yet. They are kept because the
        // schema and export format already carry them (roadmap-data-model.md).
        QStringLiteral(R"(CREATE TABLE feedback_ref (
  item_pk     INTEGER NOT NULL REFERENCES item(item_pk),
  file        TEXT NOT NULL,
  PRIMARY KEY (item_pk, file)
))"),
        QStringLiteral(R"(CREATE TABLE citation (
  citation_id INTEGER PRIMARY KEY,
  project_id  INTEGER NOT NULL REFERENCES project(project_id),
  item_pk     INTEGER REFERENCES item(item_pk),
  doc_path    TEXT,
  target_file TEXT NOT NULL,
  symbol      TEXT NOT NULL DEFAULT '',
  CHECK ((item_pk IS NULL) != (doc_path IS NULL))
))"),
        // Three PARTIAL unique indexes, not one over every column: SQLite
        // treats NULLs as distinct, and the CHECK guarantees all but one
        // target column is NULL — so a combined constraint would never fire.
        QStringLiteral("CREATE UNIQUE INDEX rel_item_uq  ON relationship(type, src_pk, dst_pk) WHERE dst_pk IS NOT NULL"),
        QStringLiteral("CREATE UNIQUE INDEX rel_xproj_uq ON relationship(type, src_pk, dst_project, dst_id_fold) WHERE dst_project IS NOT NULL"),
        QStringLiteral("CREATE UNIQUE INDEX rel_doc_uq   ON relationship(type, src_pk, dst_path) WHERE dst_path IS NOT NULL"),
        QStringLiteral("CREATE UNIQUE INDEX cite_item_uq ON citation(item_pk, target_file, symbol) WHERE item_pk IS NOT NULL"),
        QStringLiteral("CREATE UNIQUE INDEX cite_doc_uq  ON citation(project_id, doc_path, target_file, symbol) WHERE doc_path IS NOT NULL"),
        // INV-20, "at most one" half. Found while implementing: the spec put
        // all of INV-20 in the write path on the grounds that it compares two
        // rows, but "no item is filed twice" is a UNIQUENESS property of one
        // column and a partial index expresses it exactly. Only the "at least
        // one" half needs the write path (putItem creates the element in the
        // same transaction as the item). Note this does NOT make
        // idx_element_item redundant: this index's WHERE is on `kind`, so a
        // bare `item_pk = ?` lookup does not imply it.
        QStringLiteral("CREATE UNIQUE INDEX elem_item_uq ON element(item_pk) WHERE kind = 'item'"),
        // FK indexes. SQLite does not auto-index foreign keys. Only those
        // whose column does NOT already lead a unique index or PK.
        QStringLiteral("CREATE INDEX idx_section_parent ON section(parent_id)"),
        QStringLiteral("CREATE INDEX idx_element_item   ON element(item_pk)"),
        QStringLiteral("CREATE INDEX idx_rel_src        ON relationship(src_pk)"),
        QStringLiteral("CREATE INDEX idx_rel_dst        ON relationship(dst_pk)"),
        QStringLiteral("CREATE INDEX idx_citation_proj  ON citation(project_id)"),
        // ANTS-4622 § 2.2 — the mailbox. Shared verbatim with upgradeLadder()'s
        // 2 → 3 rung; see kMessageTableDdl.
        QString::fromUtf8(kMessageTableDdl),
        QString::fromUtf8(kMessageInboxIdxDdl),
        QString::fromUtf8(kMessageFromIdxDdl),
        // ANTS-4513 § 4.1 — shared verbatim with the 4 → 5 rung.
        QString::fromUtf8(kFeedbackReporterDdl),
        QString::fromUtf8(kFeedbackFindingDdl),
        QString::fromUtf8(kFeedbackTriageIdxDdl),
        // ANTS-7888 § 2.1 — shared verbatim with the 5 → 6 rung.
        QString::fromUtf8(kProjectAliasDdl),
        QString::fromUtf8(kProjectAliasIdxDdl),
    };
}

// ANTS-7093 — a brand-new store's tables and indexes, inside the caller's
// open transaction. The caller stamps user_version, and rolls back on false.
bool buildFreshSchema(QSqlDatabase &db, QString *error) {
    for (const QString &stmt : freshSchemaDdl()) {
        if (!exec(db, stmt, error))
            return false;
    }
    return true;
}

}  // namespace

bool RoadmapStore::createSchema(QString *error) {
    // Fast path, and it is about CONTENTION rather than speed: on an existing
    // store there is nothing to create, so taking a write lock to discover
    // that makes every ordinary open queue behind any active writer. Measured
    // — opening while another connection held a write transaction took the
    // full 5000 ms deadline before this check existed. Reading user_version
    // needs only a shared lock, which WAL grants alongside a writer.
    //
    // This is an optimisation, not the discriminator: the authoritative read
    // is still the one inside BEGIN IMMEDIATE below, so two processes racing
    // to create a store are decided there exactly as before.
    //
    // ANTS-5086 — a NEWER store is refused here too. Only the equal case
    // returned early, so an older build met by a newer store queued for the
    // write lock before reaching the same refusal below.
    if (const auto seen = readUserVersion(m_db)) {
        if (*seen == kSchemaVersion)
            return true;
        if (*seen > kSchemaVersion) {
            if (error)
                *error = newerSchemaError(*seen);
            return false;
        }
    }

    // Creation is itself a race: two processes finding no store both run the
    // DDL. BEGIN IMMEDIATE takes the write lock up front (a deferred
    // transaction that reads then writes must upgrade, and SQLite returns
    // SQLITE_BUSY on that upgrade WITHOUT honouring busy_timeout).
    if (!exec(m_db, QStringLiteral("BEGIN IMMEDIATE"), error))
        return false;

    // The winner is decided by reading user_version INSIDE this transaction.
    // CREATE TABLE IF NOT EXISTS succeeds for both and reports nothing, so it
    // cannot be the discriminator (INV-15).
    const int version = readUserVersion(m_db).value_or(0);

    if (version > kSchemaVersion) {
        exec(m_db, QStringLiteral("ROLLBACK"), nullptr);
        if (error)
            *error = newerSchemaError(version);
        return false;
    }
    if (version == kSchemaVersion) {
        return exec(m_db, QStringLiteral("COMMIT"), error);
    }

    // ANTS-3781 § 2.2 — everything below kSchemaVersion and not 0 comes here,
    // negatives included (the two arms above already returned). The guard is
    // `!= 0` and not `> 0` deliberately: user_version is a SIGNED 32-bit
    // pragma, so a negative value is representable, and under `> 0` it would
    // fall through to the DDL and be answered with `table already exists` — the
    // illegible failure this item exists to close, one input away from the case
    // everyone thinks about. applyUpgrades()'s `from < 1` arm refuses it naming
    // the value instead.
    //
    // The version read here is the one read inside BEGIN IMMEDIATE, so two
    // binaries opening the same behind-version store serialise: the winner
    // climbs and commits, and the loser's own read returns kSchemaVersion and
    // takes the arm above. m_createdSchema is deliberately NOT set — an
    // upgraded store's tables were made by an earlier binary (INV-5).
    if (version != 0) {
        if (!applyUpgrades(m_db, version, kSchemaVersion, upgradeLadder(), error)) {
            exec(m_db, QStringLiteral("ROLLBACK"), nullptr);
            return false;
        }
        return exec(m_db, QStringLiteral("COMMIT"), error);
    }

    if (!buildFreshSchema(m_db, error)
        || !exec(m_db, QStringLiteral("PRAGMA user_version = %1").arg(kSchemaVersion),
                 error)) {
        exec(m_db, QStringLiteral("ROLLBACK"), nullptr);
        return false;
    }
    if (!exec(m_db, QStringLiteral("COMMIT"), error))
        return false;
    // INV-15 — this connection is the creator. Only reachable through the
    // version == 0 branch, so exactly one racing opener can ever set it.
    m_createdSchema = true;
    return true;
}

std::optional<qint64> RoadmapStore::registerProject(const QString &root,
                                                    const QString &name,
                                                    const QString &exportSlug,
                                                    QString *error) {
    // INV-8. canonicalFilePath() returns EMPTY for a path that does not exist,
    // and '' under UNIQUE would fuse every missing root into one project — so
    // an uncanonicalisable root is refused rather than stored.
    const QString canonical = QFileInfo(root).canonicalFilePath();
    if (canonical.isEmpty()) {
        if (error)
            *error = QStringLiteral("root does not canonicalise: %1").arg(root);
        return std::nullopt;
    }

    // ANTS-7263 — the write lock first, as every read-then-write here takes
    // it: a read left open while another connection commits makes SQLite
    // refuse the write at once ("database is locked").
    ImmediateTx tx(m_db, m_inTransaction);
    if (!tx.begin(error))
        return std::nullopt;

    // Deliberately NOT `INSERT ... RETURNING`: RETURNING landed in SQLite
    // 3.35, and this spec's floor is 3.31 (generated columns, § 2.3). Using it
    // would raise the project's floor by four releases to save one round trip.
    QSqlQuery sel(m_db);
    sel.prepare(QStringLiteral(
        "SELECT project_id, deregistered_at IS NOT NULL FROM project WHERE root = ?"));
    sel.addBindValue(canonical);
    if (sel.exec() && sel.next()) {
        const qint64 id = sel.value(0).toLongLong();
        const bool deregistered = sel.value(1).toBool();
        sel.finish();
        // ANTS-5366 § 2.4 — a deregistered root is revived in place: the same
        // project_id comes back, so its mail and its id survive the round trip.
        // An INSERT here would be refused by `root TEXT UNIQUE` anyway.
        if (deregistered) {
            QSqlQuery up(m_db);
            up.prepare(QStringLiteral(
                "UPDATE project SET deregistered_at = NULL WHERE project_id = ?"));
            up.addBindValue(id);
            if (!up.exec()) {
                if (error)
                    *error = lastErr(up);
                return std::nullopt;
            }
        }
        if (!tx.commit(error))
            return std::nullopt;
        return id;
    }
    sel.finish();

    // ANTS-7888 § 2.2 — a slug names one project, as its export_slug or as an
    // alias. One statement, so no rename can slip between the check and the
    // insert.
    QSqlQuery q(m_db);
    q.prepare(QStringLiteral(
        "INSERT INTO project (root, name, export_slug) SELECT ?, ?, ? "
        "WHERE NOT EXISTS (SELECT 1 FROM project_alias WHERE alias = ?)"));
    q.addBindValue(canonical);
    q.addBindValue(name);
    q.addBindValue(exportSlug);
    q.addBindValue(exportSlug);
    if (!q.exec()) {
        if (error)
            *error = lastErr(q);
        return std::nullopt;
    }
    if (q.numRowsAffected() != 1) {
        if (error) {
            const auto held = resolveSlugOrAlias(exportSlug);
            *error = QStringLiteral("export_slug \"%1\" is an earlier name of project \"%2\"")
                         .arg(exportSlug, held ? held->exportSlug : QStringLiteral("?"));
        }
        return std::nullopt;
    }
    const qint64 id = q.lastInsertId().toLongLong();
    if (!tx.commit(error))
        return std::nullopt;
    return id;
}

std::optional<qint64> RoadmapStore::addSection(qint64 projectId, const QString &slug,
                                               const QString &title, int level,
                                               int position,
                                               std::optional<qint64> parentId,
                                               QString *error) {
    // Same-project rule: a section's parent is in the section's project.
    if (parentId && sectionProjectId(m_db, *parentId) != projectId) {
        if (error)
            *error = QStringLiteral("parent section is not in project %1").arg(projectId);
        return std::nullopt;
    }

    QSqlQuery q(m_db);
    q.prepare(QStringLiteral(
        "INSERT INTO section (project_id, slug, title, level, position, parent_id) "
        "VALUES (?, ?, ?, ?, ?, ?)"));
    q.addBindValue(projectId);
    q.addBindValue(slug);
    q.addBindValue(title);
    q.addBindValue(level);
    q.addBindValue(position);
    parentId ? q.addBindValue(*parentId) : q.addBindValue(QVariant(QMetaType(QMetaType::LongLong)));
    if (!q.exec()) {
        if (error)
            *error = lastErr(q);
        return std::nullopt;
    }
    return q.lastInsertId().toLongLong();
}

std::optional<qint64> RoadmapStore::putItem(const ItemWrite &w, QString *error) {
    if (!storableId(w.id, error))
        return std::nullopt;
    // ANTS-3765 § 2.3 / INV-8 — atomic either way. With no transaction open it
    // opens and commits its own, because INV-20 depends on the item and its
    // element being written together and every existing caller relies on it.
    // With one open it PARTICIPATES, and INV-20 holds a fortiori: the
    // enclosing transaction is wider, not narrower.
    //
    // The failure paths below roll back only when this call owns the
    // transaction. Rolling back one it does not own is the sharpest edge in
    // the change: the caller would carry on believing it was still in a
    // transaction, every later write would autocommit and PERSIST, and the
    // migration would report a clean partial load — INV-1 inverted with
    // nothing observing it.
    ImmediateTx tx(m_db, m_inTransaction);   // rolls back only what it owns
    if (!tx.begin(error))
        return std::nullopt;

    // Same-project rule: the section an item is filed in must belong to the
    // item's own project — "Items are never global".
    // Read INSIDE the transaction: checking first and inserting afterwards is
    // a read-then-write race, and BEGIN IMMEDIATE already holds the write lock
    // here, so the check and the insert see one consistent snapshot.
    if (sectionProjectId(m_db, w.sectionId) != w.projectId) {
        if (error)
            *error = QStringLiteral("section %1 is not in project %2")
                         .arg(w.sectionId).arg(w.projectId);
        return std::nullopt;
    }

    const auto bindOpt = [](QSqlQuery &q, const QString &v) {
        v.isEmpty() ? q.addBindValue(QVariant(QMetaType(QMetaType::QString)))
                    : q.addBindValue(v);
    };

    QSqlQuery q(m_db);
    q.prepare(QStringLiteral(
        "INSERT INTO item (project_id, id, id_origin, status, headline, layman, kind, "
        " source, priority, visibility, milestone, resolution, body, created, "
        " last_modified, shipped, lanes, evidence, extras, provenance) "
        "VALUES (?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)"));
    q.addBindValue(w.projectId);
    q.addBindValue(w.id);
    q.addBindValue(w.idOrigin);
    q.addBindValue(w.status);
    q.addBindValue(w.headline);
    bindOpt(q, w.layman);
    q.addBindValue(w.kind);
    q.addBindValue(w.source);
    w.priority ? q.addBindValue(*w.priority) : q.addBindValue(QVariant(QMetaType(QMetaType::Int)));
    q.addBindValue(w.visibility);
    bindOpt(q, w.milestone);
    bindOpt(q, w.resolution);
    bindOpt(q, w.body);
    bindOpt(q, w.created);
    bindOpt(q, w.lastModified);
    bindOpt(q, w.shipped);
    // ANTS-3767 — canonical at the write path, so the export copies these
    // bytes rather than transforming them (§ 2.3). An empty list still writes
    // '[]' / '{}' explicitly rather than leaning on the DDL default: one
    // producer of these columns, not two.
    q.addBindValue(canonicalJson(QJsonArray::fromStringList(w.lanes)));
    q.addBindValue(canonicalJson(QJsonArray::fromStringList(w.evidence)));
    q.addBindValue(canonicalJson(w.extras));
    q.addBindValue(canonicalJson(w.provenance));
    if (!q.exec()) {
        if (error)
            *error = lastErr(q);
        return std::nullopt;
    }
    const qint64 itemPk = q.lastInsertId().toLongLong();
    m_writtenItems.insert(itemPk);   // ANTS-4628

    // INV-20 — exactly one kind='item' element per item, created here so an
    // item can never exist unfiled. The element IS the filing; there is no
    // item.section column to disagree with it.
    QSqlQuery e(m_db);
    e.prepare(QStringLiteral(
        "INSERT INTO element (section_id, position, kind, item_pk) VALUES (?,?, 'item', ?)"));
    e.addBindValue(w.sectionId);
    e.addBindValue(w.position);
    e.addBindValue(itemPk);
    if (!e.exec()) {
        if (error)
            *error = lastErr(e);
        return std::nullopt;
    }

    if (!tx.commit(error))
        return std::nullopt;
    return itemPk;
}

bool RoadmapStore::setItemField(qint64 itemPk, const QString &field,
                                const QString &value, QString *error) {
    // The 3-argument form IS the human edit, so `asserted` is its meaning and
    // stays hardcoded here rather than becoming a default argument — a default
    // would make every migration write that forgot the parameter silently
    // claim a human asserted it.
    return setItemField(itemPk, field, value, QStringLiteral("asserted"), error);
}

// ANTS-6877 — the one field-at-a-time UPDATE behind setItemField() and
// clearItemField(); a nullopt value writes SQL NULL.
bool RoadmapStore::writeItemColumn(qint64 itemPk, const QString &field,
                                   const std::optional<QString> &value,
                                   const QString &provenance, QString *error) {
    if (!isWritableItemField(field)) {
        if (error)
            *error = QStringLiteral("field not writable: %1").arg(field);
        return false;
    }

    // INV-10 — per FIELD, both directions: this key takes the caller's
    // provenance and every other key is carried through untouched. That
    // carry-through is also ANTS-3765 § 2.6's "provenance is merged, not
    // replaced" — a field a re-run did not write keeps the provenance it had.
    // ANTS-6649 row 1337 — the provenance read and the write are one
    // transaction, so a concurrent edit cannot land between them.
    ImmediateTx tx(m_db, m_inTransaction);
    if (!tx.begin(error))
        return false;
    const auto prov = mergedItemProvenance(m_db, itemPk, field, provenance, error);
    if (!prov)
        return false;

    // ANTS-4908 — the caller's copy of `extras` never holds the Colony record,
    // so the stored one is carried over.
    std::optional<QString> stored = value;
    if (value && field == QLatin1String("extras")) {
        const auto current = storedExtras(m_db, itemPk, error);
        if (!current)
            return false;
        QJsonObject next = QJsonDocument::fromJson(value->toUtf8()).object();
        const QLatin1String key(kColonyKey);
        next.remove(key);
        if (current->contains(key))
            next.insert(key, current->value(key));
        stored = canonicalJson(next);
    }

    QSqlQuery q(m_db);
    q.prepare(QStringLiteral("UPDATE item SET %1 = %2, provenance = ? WHERE item_pk = ?")
                  .arg(field, stored ? QStringLiteral("?") : QStringLiteral("NULL")));
    if (stored)
        q.addBindValue(*stored);
    q.addBindValue(*prov);
    q.addBindValue(itemPk);
    if (!q.exec()) {
        if (error)
            *error = lastErr(q);
        return false;
    }
    if (!tx.commit(error))
        return false;
    m_writtenItems.insert(itemPk);   // ANTS-4628
    return true;
}

bool RoadmapStore::setItemField(qint64 itemPk, const QString &field,
                                const QString &value, const QString &provenance,
                                QString *error) {
    // Shape, not merely parseability: `{"a":1}` is valid JSON and is not a lane
    // list. A parse-only guard puts an object in an array column, which nothing
    // downstream — the export included — expects to have to cope with.
    QString stored = value;
    const bool isList = field == QLatin1String("lanes") || field == QLatin1String("evidence");
    if (isList || field == QLatin1String("extras")) {
        QJsonParseError pe{};
        const QJsonDocument doc = QJsonDocument::fromJson(value.toUtf8(), &pe);
        if (pe.error != QJsonParseError::NoError) {
            if (error)
                *error = QStringLiteral("%1: not JSON: %2").arg(field, pe.errorString());
            return false;
        }
        if (isList) {
            if (!doc.isArray()) {
                if (error)
                    *error = QStringLiteral("%1 must be a JSON array of strings").arg(field);
                return false;
            }
            for (const auto &v : doc.array()) {
                if (!v.isString()) {
                    if (error)
                        *error = QStringLiteral("%1 must be a JSON array of strings").arg(field);
                    return false;
                }
            }
            stored = canonicalJson(doc.array());
        } else {
            if (!doc.isObject()) {
                if (error)
                    *error = QStringLiteral("extras must be a JSON object");
                return false;
            }
            stored = canonicalJson(doc.object());
        }
        if (stored.isEmpty()) {
            // canonicalJson() returns empty rather than storing non-canonical
            // bytes — a NOT NULL column would take '' happily, so refuse here.
            if (error)
                *error = QStringLiteral("%1: value cannot be canonicalised").arg(field);
            return false;
        }
    }

    return writeItemColumn(itemPk, field, stored, provenance, error);
}

// ANTS-4908 § 2.2
std::optional<QVector<RoadmapStore::ColonyRow>>
RoadmapStore::colonyRows(qint64 projectId, const QString &id, QString *error) const {
    QSqlQuery q(const_cast<QSqlDatabase &>(m_db));
    q.setForwardOnly(true);
    // LIKE only narrows the rows to parse; the key test below decides.
    QString sql = QStringLiteral(
        "SELECT item_pk, id, status, headline, extras FROM item "
        "WHERE project_id = ? AND extras LIKE ?");
    if (!id.isEmpty())
        sql += QStringLiteral(" AND id_fold = lower(?)");
    q.prepare(sql);
    q.addBindValue(projectId);
    q.addBindValue(QStringLiteral("%\"%1\"%").arg(QLatin1String(kColonyKey)));
    if (!id.isEmpty())
        q.addBindValue(id);
    if (!q.exec()) {
        if (error)
            *error = lastErr(q);
        return std::nullopt;
    }
    QVector<ColonyRow> rows;
    while (q.next()) {
        const QJsonObject record = QJsonDocument::fromJson(q.value(4).toString().toUtf8())
                                       .object().value(QLatin1String(kColonyKey)).toObject();
        if (!record.isEmpty())
            rows.append({q.value(0).toLongLong(), q.value(1).toString(),
                         q.value(2).toString(), q.value(3).toString(), record});
    }
    if (q.lastError().isValid()) {   // a failed step is not the end of the rows
        if (error)
            *error = lastErr(q);
        return std::nullopt;
    }
    return rows;
}

bool RoadmapStore::setColonyRecord(qint64 itemPk, const QJsonObject &record, QString *error) {
    ImmediateTx tx(m_db, m_inTransaction);
    if (!tx.begin(error))
        return false;
    auto extras = storedExtras(m_db, itemPk, error);
    if (!extras)
        return false;
    if (record.isEmpty())
        extras->remove(QLatin1String(kColonyKey));
    else
        extras->insert(QLatin1String(kColonyKey), record);
    const QString text = canonicalJson(*extras);
    if (text.isEmpty()) {   // a lone surrogate has no canonical form
        if (error)
            *error = QStringLiteral("the record holds text that is not valid Unicode");
        return false;
    }
    QSqlQuery q(m_db);
    q.prepare(QStringLiteral("UPDATE item SET extras = ? WHERE item_pk = ?"));
    q.addBindValue(text);
    q.addBindValue(itemPk);
    if (!q.exec()) {
        if (error)
            *error = lastErr(q);
        return false;
    }
    return tx.commit(error);
}

bool RoadmapStore::relateItems(const QString &type, qint64 srcPk, qint64 dstPk,
                               QString *error) {
    qint64 a = srcPk, b = dstPk;

    if (type == QLatin1String("relates-to")) {
        // Symmetric: stored once, normalised on STABLE identity — the endpoint
        // whose (export_slug, id_fold) sorts first becomes src_pk. Normalising
        // on item_pk would be wrong: rowids are reassigned by a rebuild, so a
        // pair normalised 5->9 here can normalise 2->3 there, flipping the
        // exported direction and failing INV-1.
        const auto key = [&](qint64 pk) {
            QSqlQuery q(m_db);
            q.prepare(QStringLiteral(
                "SELECT p.export_slug || '\x1f' || i.id_fold FROM item i "
                "JOIN project p ON p.project_id = i.project_id WHERE i.item_pk = ?"));
            q.addBindValue(pk);
            return (q.exec() && q.next()) ? q.value(0).toString() : QString();
        };
        const QString ka = key(a), kb = key(b);
        if (ka.isEmpty() || kb.isEmpty()) {
            if (error)
                *error = QStringLiteral("relates-to endpoint does not resolve");
            return false;
        }
        if (kb < ka)
            std::swap(a, b);

        // Already stored in either direction? Symmetric means one row.
        QSqlQuery dup(m_db);
        dup.prepare(QStringLiteral(
            "SELECT 1 FROM relationship WHERE type = 'relates-to' "
            "AND ((src_pk = ? AND dst_pk = ?) OR (src_pk = ? AND dst_pk = ?))"));
        dup.addBindValue(a); dup.addBindValue(b);
        dup.addBindValue(b); dup.addBindValue(a);
        if (!dup.exec()) {   // ANTS-6733 L14-19 — a failed check is not "none"
            if (error)
                *error = lastErr(dup);
            return false;
        }
        if (dup.next())
            return true;
    }

    QSqlQuery q(m_db);
    q.prepare(QStringLiteral(
        "INSERT INTO relationship (type, src_pk, dst_pk) VALUES (?,?,?)"));
    q.addBindValue(type);
    q.addBindValue(a);
    q.addBindValue(b);
    if (!q.exec()) {
        if (error)
            *error = lastErr(q);
        return false;
    }
    return true;
}

bool RoadmapStore::relateCrossProject(const QString &type, qint64 srcPk,
                                      const QString &dstProject,
                                      const QString &dstIdFold, QString *error) {
    // The far endpoint has no row here, so it cannot be src_pk however the pair
    // would sort (src_pk is NOT NULL REFERENCES item). The LOCAL item is always
    // src_pk, and the edge is never re-normalised if the far project later
    // arrives — a rebuild that can suddenly see one more project must not
    // silently flip a stored direction.
    if (!storableId(dstIdFold, error))
        return false;
    QSqlQuery q(m_db);
    q.prepare(QStringLiteral(
        "INSERT INTO relationship (type, src_pk, dst_project, dst_id_fold) "
        "VALUES (?,?,?,?)"));
    q.addBindValue(type);
    q.addBindValue(srcPk);
    q.addBindValue(dstProject);
    q.addBindValue(RoadmapParse::foldId(dstIdFold));
    if (!q.exec()) {
        if (error)
            *error = lastErr(q);
        return false;
    }
    return true;
}

bool RoadmapStore::relateDocument(const QString &type, qint64 srcPk,
                                  const QString &dstPath, QString *error) {
    QSqlQuery q(m_db);
    q.prepare(QStringLiteral(
        "INSERT INTO relationship (type, src_pk, dst_path) VALUES (?,?,?)"));
    q.addBindValue(type);
    q.addBindValue(srcPk);
    q.addBindValue(dstPath);
    if (!q.exec()) {
        if (error)
            *error = lastErr(q);
        return false;
    }
    return true;
}

// ANTS-4079 § 2.2. lower() in SQL rather than QString::toLower(), for findItem()'s
// reason: id_fold is SQLite's ASCII-only fold.
std::optional<RoadmapStore::LinkTarget>
RoadmapStore::resolveLinkTarget(qint64 callerProjectId, const QString &id,
                                QString *error, bool *queryFailed) const {
    if (error)
        error->clear();
    if (queryFailed)
        *queryFailed = false;
    auto &db = const_cast<QSqlDatabase &>(m_db);
    LinkTarget t;
    t.idFold = RoadmapParse::foldId(id);

    QSqlQuery q(db);
    q.prepare(QStringLiteral(
        "SELECT i.item_pk, i.project_id, p.export_slug FROM item i "
        "JOIN project p ON p.project_id = i.project_id WHERE i.id_fold = lower(?) "
        "ORDER BY (i.project_id = ?) DESC, i.project_id"));
    q.addBindValue(id);
    q.addBindValue(callerProjectId);
    if (!q.exec()) {
        if (error)
            *error = lastErr(q);
        if (queryFailed)
            *queryFailed = true;
        return std::nullopt;
    }
    if (q.next()) {
        t.itemPk     = q.value(0).toLongLong();
        t.projectId  = q.value(1).toLongLong();
        t.exportSlug = q.value(2).toString();
        if (t.projectId != callerProjectId && q.next()) {
            if (error)
                *error = QStringLiteral("%1 is held by more than one other project").arg(id);
            return std::nullopt;
        }
        return t;
    }

    const qsizetype dash = id.lastIndexOf(QLatin1Char('-'));
    if (dash <= 0)
        return std::nullopt;
    const QString prefix = id.left(dash);
    QSqlQuery p(db);
    p.prepare(QStringLiteral(
        "SELECT DISTINCT i.project_id, pr.export_slug FROM item i "
        "JOIN project pr ON pr.project_id = i.project_id "
        "WHERE substr(i.id_fold, 1, length(?) + 1) = lower(?) || '-' "
        "ORDER BY (i.project_id = ?) DESC, i.project_id"));
    p.addBindValue(prefix);
    p.addBindValue(prefix);
    p.addBindValue(callerProjectId);
    if (!p.exec()) {
        if (error)
            *error = lastErr(p);
        if (queryFailed)
            *queryFailed = true;
        return std::nullopt;
    }
    if (!p.next())
        return std::nullopt;
    t.projectId  = p.value(0).toLongLong();
    t.exportSlug = p.value(1).toString();
    if (t.projectId != callerProjectId && p.next()) {
        if (error)
            *error = QStringLiteral("the prefix of %1 is used by more than one other project")
                         .arg(id);
        return std::nullopt;
    }
    return t;
}

namespace {
// A cross-project row stores the far id folded. Restore the prefix's case from
// any id the far project holds under it, so VEST-0040 does not read back as
// vest-0040; with no such id the fold is shown as stored.
QString displayFoldedId(QSqlDatabase &db, const QString &slug, const QString &fold) {
    const qsizetype dash = fold.lastIndexOf(QLatin1Char('-'));
    if (dash <= 0)
        return fold;
    QSqlQuery q(db);
    q.prepare(QStringLiteral(
        "SELECT substr(i.id, 1, ?) FROM item i JOIN project p "
        "ON p.project_id = i.project_id WHERE p.export_slug = ? "
        "AND substr(i.id_fold, 1, ?) = ? LIMIT 1"));
    q.addBindValue(dash + 1);
    q.addBindValue(slug);
    q.addBindValue(dash + 1);
    q.addBindValue(fold.left(dash + 1));
    return (q.exec() && q.next()) ? q.value(0).toString() + fold.mid(dash + 1) : fold;
}

// ANTS-4079 § 2.5 — fill ItemWrite::authoredLinks for the items in `byPk`,
// from one query over their outgoing authored rows. `where` selects the rows'
// sources (one item, or one project), bound to `key`.
bool attachAuthoredLinks(QSqlDatabase &db, const QString &where, qint64 key,
                         QHash<qint64, RoadmapStore::ItemWrite *> &byPk, QString *error) {
    QSqlQuery q(db);
    q.setForwardOnly(true);   // ANTS-6049, see RoadmapStore::readItems()
    q.prepare(QStringLiteral(
        "SELECT r.src_pk, r.type, d.id, r.dst_project, r.dst_id_fold "
        "FROM relationship r JOIN item s ON s.item_pk = r.src_pk "
        "LEFT JOIN item d ON d.item_pk = r.dst_pk "
        "WHERE %1 AND r.type IN ('splits-from','blocked-by','duplicate-of','supersedes') "
        "AND r.dst_path IS NULL ORDER BY r.rel_id").arg(where));
    q.addBindValue(key);
    if (!q.exec()) {
        if (error)
            *error = lastErr(q);
        return false;
    }
    while (q.next()) {
        RoadmapStore::ItemWrite *w = byPk.value(q.value(0).toLongLong());
        if (!w)
            continue;
        const QString id = q.value(2).isNull()
            ? displayFoldedId(db, q.value(3).toString(), q.value(4).toString())
            : q.value(2).toString();
        w->authoredLinks[q.value(1).toString()].append(id);
    }
    if (!rowsEnded(q, error))
        return false;
    for (RoadmapStore::ItemWrite *w : std::as_const(byPk)) {
        const QJsonObject un = w->extras.value(QStringLiteral("unresolved_links")).toObject();
        for (auto t = un.constBegin(); t != un.constEnd(); ++t)
            for (const auto elems = t.value().toArray(); const auto &v : elems) {
                // A target stored as a row since is already listed.
                if (!w->authoredLinks[t.key()].contains(v.toString(), Qt::CaseInsensitive))
                    w->authoredLinks[t.key()].append(v.toString());
            }
    }
    return true;
}

// The WHERE clause naming one authored edge by its row form: dst_pk for a filed
// target, (dst_project, dst_id_fold) for one that is not.
QString edgeWhere(const RoadmapStore::LinkTarget &dst) {
    return dst.itemPk ? QStringLiteral("type = ? AND src_pk = ? AND dst_pk = ?")
                      : QStringLiteral("type = ? AND src_pk = ? AND dst_project = ? "
                                       "AND dst_id_fold = ?");
}
void bindEdge(QSqlQuery &q, const QString &type, qint64 srcPk,
              const RoadmapStore::LinkTarget &dst) {
    q.addBindValue(type);
    q.addBindValue(srcPk);
    if (dst.itemPk) {
        q.addBindValue(*dst.itemPk);
    } else {
        q.addBindValue(dst.exportSlug);
        q.addBindValue(dst.idFold);
    }
}
}  // namespace

std::optional<bool> RoadmapStore::hasRelation(const QString &type, qint64 srcPk,
                                              const LinkTarget &dst, QString *error) const {
    QSqlQuery q(const_cast<QSqlDatabase &>(m_db));
    q.prepare(QStringLiteral("SELECT 1 FROM relationship WHERE ") + edgeWhere(dst));
    bindEdge(q, type, srcPk, dst);
    if (!q.exec()) {
        if (error)
            *error = lastErr(q);
        return std::nullopt;
    }
    return q.next();
}

int RoadmapStore::unrelate(const QString &type, qint64 srcPk, const LinkTarget &dst,
                           QString *error) {
    QSqlQuery q(m_db);
    q.prepare(QStringLiteral("DELETE FROM relationship WHERE ") + edgeWhere(dst));
    bindEdge(q, type, srcPk, dst);
    if (!q.exec()) {
        if (error)
            *error = lastErr(q);
        return -1;
    }
    return q.numRowsAffected();
}

std::optional<QVector<RoadmapStore::LinkRow>>
RoadmapStore::linksFor(qint64 itemPk, QString *error) const {
    auto &db = const_cast<QSqlDatabase &>(m_db);
    QVector<LinkRow> rows;

    const auto display = [&](const QString &slug, const QString &fold) {
        return displayFoldedId(db, slug, fold);
    };

    QSqlQuery f(db);
    f.prepare(QStringLiteral(
        "SELECT r.type, d.item_pk, d.id, d.status, r.dst_project, r.dst_id_fold, r.dst_path "
        "FROM relationship r LEFT JOIN item d ON d.item_pk = r.dst_pk "
        "WHERE r.src_pk = ? ORDER BY r.type, r.rel_id"));
    f.addBindValue(itemPk);
    if (!f.exec()) {
        if (error)
            *error = lastErr(f);
        return std::nullopt;
    }
    while (f.next()) {
        LinkRow r;
        r.type = f.value(0).toString();
        if (!f.value(1).isNull()) {
            r.farPk  = f.value(1).toLongLong();
            r.id     = f.value(2).toString();
            r.status = f.value(3).toString();
        } else if (!f.value(4).isNull()) {
            r.id = display(f.value(4).toString(), f.value(5).toString());
        } else {
            r.path = f.value(6).toString();
        }
        rows.append(r);
    }
    if (!rowsEnded(f, error))
        return std::nullopt;

    QSqlQuery b(db);
    b.prepare(QStringLiteral(
        "SELECT r.type, s.item_pk, s.id, s.status FROM relationship r "
        "JOIN item s ON s.item_pk = r.src_pk WHERE r.dst_pk = ? "
        "UNION ALL "
        "SELECT r.type, s.item_pk, s.id, s.status FROM relationship r "
        "JOIN item s ON s.item_pk = r.src_pk "
        "JOIN item me ON me.item_pk = ? "
        "JOIN project p ON p.project_id = me.project_id "
        "WHERE r.dst_project = p.export_slug AND r.dst_id_fold = me.id_fold "
        "ORDER BY 1, 3"));
    b.addBindValue(itemPk);
    b.addBindValue(itemPk);
    if (!b.exec()) {
        if (error)
            *error = lastErr(b);
        return std::nullopt;
    }
    while (b.next()) {
        LinkRow r;
        r.type    = b.value(0).toString();
        r.reverse = true;
        r.farPk   = b.value(1).toLongLong();
        r.id      = b.value(2).toString();
        r.status  = b.value(3).toString();
        rows.append(r);
    }
    if (!rowsEnded(b, error))
        return std::nullopt;
    return rows;
}

bool RoadmapStore::syncConvertedLinks(qint64 itemPk, const QString &body,
                                      QStringList *unconverted, QString *error) {
    const auto self = readItem(itemPk, error);
    if (!self)
        return false;
    const RoadmapParse::ConvertedLinks want = RoadmapParse::convertedLinksIn(body);

    QSqlQuery del(m_db);
    del.prepare(QStringLiteral(
        "DELETE FROM relationship WHERE type = 'specified-by' AND src_pk = ?"));
    del.addBindValue(itemPk);
    if (!del.exec()) {
        if (error)
            *error = lastErr(del);
        return false;
    }
    for (const QString &path : want.specPaths)
        if (!relateDocument(QStringLiteral("specified-by"), itemPk, path, error))
            return false;

    // What this body declares, resolved as op:"link" resolves a target.
    QSet<qint64> wantPk;
    QSet<QPair<QString, QString>> wantCross;
    // An ambiguous id is unconverted; a lookup that failed fails the sync.
    QString lookupError;
    const auto resolve = [&](qint64 project, const QString &dep) {
        QString why;
        bool failed = false;
        auto t = resolveLinkTarget(project, dep, &why, &failed);
        if (failed)
            lookupError = why;
        return t;
    };
    for (const QString &dep : want.dependencies) {
        const auto t = resolve(self->projectId, dep);
        if (t && t->itemPk && *t->itemPk != itemPk)
            wantPk.insert(*t->itemPk);
        // Only another project's unfiled id is stored: that project may not
        // have filed it yet. This project's items are all in the store, so its
        // own unfiled id names nothing and stays unconverted (ANTS-4079 INV-2).
        else if (t && !t->itemPk && t->projectId != self->projectId)
            wantCross.insert({t->exportSlug, t->idFold});
        else if (unconverted)
            unconverted->append(dep);
    }

    // Does `other`'s own body declare this item?
    const auto declaresMe = [&](qint64 other) -> bool {
        QString why;
        const auto o = readItem(other, &why);
        if (!o) {
            if (!why.isEmpty())
                lookupError = why;
            return false;
        }
        for (const QString &dep : RoadmapParse::convertedLinksIn(o->body).dependencies) {
            const auto t = resolve(o->projectId, dep);
            if (t && t->itemPk && *t->itemPk == itemPk)
                return true;
        }
        return false;
    };
    const auto dropRow = [&](qint64 relId) {
        QSqlQuery d(m_db);
        d.prepare(QStringLiteral("DELETE FROM relationship WHERE rel_id = ?"));
        d.addBindValue(relId);
        if (!d.exec() && error)
            *error = lastErr(d);
        return d.isActive();
    };

    QSqlQuery rows(m_db);
    rows.prepare(QStringLiteral(
        "SELECT rel_id, src_pk, dst_pk, dst_project, dst_id_fold FROM relationship "
        "WHERE type = 'relates-to' AND (src_pk = ? OR dst_pk = ?)"));
    rows.addBindValue(itemPk);
    rows.addBindValue(itemPk);
    if (!rows.exec()) {
        if (error)
            *error = lastErr(rows);
        return false;
    }
    // remove() both keeps a wanted row and takes it off the want-list, so what
    // is left in wantPk / wantCross after this loop is the set still to insert.
    // A pure contains() here would insert every kept row a second time.
    QVector<qint64> stale;
    while (rows.next()) {
        const qint64 relId = rows.value(0).toLongLong();
        if (!rows.value(2).isNull()) {
            const qint64 src = rows.value(1).toLongLong(), dst = rows.value(2).toLongLong();
            const qint64 other = src == itemPk ? dst : src;
            if (wantPk.remove(other) || declaresMe(other))
                continue;
        } else if (wantCross.remove({rows.value(3).toString(), rows.value(4).toString()})) {
            continue;
        }
        stale.append(relId);
    }
    if (!rowsEnded(rows, error))
        return false;
    if (!lookupError.isEmpty()) {
        if (error)
            *error = lookupError;
        return false;
    }
    for (const qint64 relId : std::as_const(stale))
        if (!dropRow(relId))
            return false;
    for (const qint64 pk : std::as_const(wantPk))
        if (!relateItems(QStringLiteral("relates-to"), itemPk, pk, error))
            return false;
    for (const auto &x : std::as_const(wantCross))
        if (!relateCrossProject(QStringLiteral("relates-to"), itemPk, x.first, x.second, error))
            return false;
    return true;
}

std::optional<QVector<QPair<qint64, qint64>>>
RoadmapStore::edgesOfType(const QString &type, QString *error) const {
    QSqlQuery q(const_cast<QSqlDatabase &>(m_db));
    q.prepare(QStringLiteral(
        "SELECT src_pk, dst_pk FROM relationship WHERE type = ? AND dst_pk IS NOT NULL "
        "UNION ALL "
        "SELECT r.src_pk, i.item_pk FROM relationship r "
        "JOIN project p ON p.export_slug = r.dst_project "
        "JOIN item i ON i.project_id = p.project_id AND i.id_fold = r.dst_id_fold "
        "WHERE r.type = ?"));
    q.addBindValue(type);
    q.addBindValue(type);
    if (!q.exec()) {
        if (error)
            *error = lastErr(q);
        return std::nullopt;
    }
    QVector<QPair<qint64, qint64>> edges;
    while (q.next())
        edges.append({q.value(0).toLongLong(), q.value(1).toLongLong()});
    if (!rowsEnded(q, error))
        return std::nullopt;
    return edges;
}

std::optional<int> RoadmapStore::unresolvedEdgeCount(const QString &type,
                                                     QString *error) const {
    // The complement of edgesOfType()'s second branch, written as NOT EXISTS
    // over the same two joins so the two can only disagree if one is edited.
    QSqlQuery q(const_cast<QSqlDatabase &>(m_db));
    q.prepare(QStringLiteral(
        "SELECT COUNT(*) FROM relationship r "
        "WHERE r.type = ? AND r.dst_project IS NOT NULL AND NOT EXISTS ("
        "SELECT 1 FROM project p JOIN item i ON i.project_id = p.project_id "
        "WHERE p.export_slug = r.dst_project AND i.id_fold = r.dst_id_fold)"));
    q.addBindValue(type);
    if (!q.exec() || !q.next()) {
        if (error)
            *error = lastErr(q);
        return std::nullopt;
    }
    return q.value(0).toInt();
}

std::optional<RoadmapStore::WriteMark> RoadmapStore::writeMark(QString *error) const {
    QSqlQuery version(const_cast<QSqlDatabase &>(m_db));
    QSqlQuery changes(const_cast<QSqlDatabase &>(m_db));
    if (!version.exec(QStringLiteral("PRAGMA data_version")) || !version.next()) {
        if (error)
            *error = lastErr(version);
        return std::nullopt;
    }
    if (!changes.exec(QStringLiteral("SELECT total_changes()")) || !changes.next()) {
        if (error)
            *error = lastErr(changes);
        return std::nullopt;
    }
    return WriteMark{version.value(0).toLongLong(), changes.value(0).toLongLong()};
}

std::optional<QByteArray> RoadmapStore::contentDigest(qint64 projectId,
                                                      QString *error) const {
    // Read before the rows: a commit in between moves the next mark past it.
    const auto mark = writeMark();
    if (mark && m_knownDigest && m_knownDigest->projectId == projectId
        && m_knownDigest->at == *mark)
        return m_knownDigest->digest;
    ++m_digestReads;
    // SELECT * so a column added later is covered without touching this. A
    // NULL is hashed apart from an empty string, and every value is length-
    // prefixed, so no two different row sets can serialise alike.
    static const char *const kQueries[] = {
        "SELECT * FROM project WHERE project_id = ?",
        "SELECT * FROM section WHERE project_id = ? ORDER BY section_id",
        "SELECT * FROM item WHERE project_id = ? ORDER BY item_pk",
        "SELECT e.* FROM element e JOIN section s USING (section_id) WHERE s.project_id = ? ORDER BY e.element_id",
        // The render writes its link lines from these rows.
        "SELECT r.*, d.id FROM relationship r JOIN item s ON s.item_pk = r.src_pk "
        "LEFT JOIN item d ON d.item_pk = r.dst_pk WHERE s.project_id = ? ORDER BY r.rel_id",
    };
    QCryptographicHash h(QCryptographicHash::Sha256);
    for (const char *sql : kQueries) {
        QSqlQuery q(const_cast<QSqlDatabase &>(m_db));
        q.setForwardOnly(true);   // ANTS-7390 — one pass; no row cache to fill
        q.prepare(QString::fromLatin1(sql));
        q.addBindValue(projectId);
        if (!q.exec()) {
            if (error)
                *error = lastErr(q);
            return std::nullopt;
        }
        h.addData(QByteArrayLiteral("T"));
        const int n = q.record().count();
        // ANTS-4908 — a claim is not roadmap content; -1 on every other table.
        const int extrasColumn = q.record().indexOf(QStringLiteral("extras"));
        while (q.next()) {
            h.addData(QByteArrayLiteral("R"));
            for (int i = 0; i < n; ++i) {
                const QVariant v = q.value(i);
                if (v.isNull()) {
                    h.addData(QByteArrayLiteral("N"));
                    continue;
                }
                const QByteArray b =
                    (i == extrasColumn ? extrasWithoutColony(v.toString()) : v.toString()).toUtf8();
                h.addData(QByteArray::number(b.size()) + ':');
                h.addData(b);
            }
        }
        if (!rowsEnded(q, error))
            return std::nullopt;
    }
    const QByteArray digest = h.result();
    // Not inside a transaction: a rollback takes the rows back and leaves
    // writeMark() where it was.
    if (mark && !m_inTransaction)
        m_knownDigest = KnownDigest{projectId, *mark, digest};
    return digest;
}

std::optional<RoadmapStore::ChangeWitness> RoadmapStore::changeWitness() const {
    if (!m_db.isOpen())
        return std::nullopt;
    const auto mark = writeMark();
    if (!mark)
        return std::nullopt;
    ChangeWitness w;
    w.openSerial   = m_openSerial;
    w.dataVersion  = mark->first;
    w.totalChanges = mark->second;
    return w;
}

std::optional<qint64> RoadmapStore::historyBytes() const {
    // ANTS-5046 — begin()'s write lock means no other connection can change
    // `history`, so the first sum in a transaction serves the rest of it.
    if (m_inTransaction && m_historyTotal)
        return m_historyTotal;
    ++m_historyMeasures;
    // The measure is pinned to the three text columns rather than dbstat, which
    // needs SQLITE_ENABLE_DBSTAT_VTAB — a build flag, and the schema deliberately
    // depends on none.
    //
    // ANTS-4503 — CAST(... AS BLOB) because SQLite's length() on TEXT counts
    // CHARACTERS, and every name for this budget says bytes: the ctor argument,
    // historyCapBytes(), and appendHistory's own refusal message. On an ASCII
    // store the two agree; on one carrying emoji status markers and em dashes
    // the character count enforced several times the size it names. The CAST
    // form rather than octet_length() so no SQLite version floor is implied.
    QSqlQuery q(const_cast<QSqlDatabase &>(m_db));
    if (q.exec(QStringLiteral(
            "SELECT COALESCE(SUM(length(CAST(field AS BLOB)) "
            "+ length(CAST(coalesce(old_value,'') AS BLOB)) "
            "+ length(CAST(coalesce(new_value,'') AS BLOB))), 0) FROM history")) &&
        q.next()) {
        const qint64 total = q.value(0).toLongLong();
        if (m_inTransaction)
            m_historyTotal = total;
        return total;
    }
    // ANTS-5046 — never 0: a failed sum read as an empty history turned the
    // cap off.
    return std::nullopt;
}

std::optional<qint64> RoadmapStore::storeBytes() const {
    QSqlQuery q(const_cast<QSqlDatabase &>(m_db));
    if (q.exec(QStringLiteral(
            "SELECT page_count * page_size FROM pragma_page_count(), pragma_page_size()")) &&
        q.next())
        return q.value(0).toLongLong();
    return std::nullopt;
}

bool RoadmapStore::appendHistory(qint64 itemPk, const QString &changedAt, int seq,
                                 const QString &field, const QString &oldValue,
                                 const QString &newValue, QString *error) {
    // Below the bound nothing is ever evicted. AT the bound the write fails and
    // reports — never retried silently, never dropped.
    //
    // Through historyWouldExceedCap() rather than inline since ANTS-3822: that
    // accessor IS this comparison, and two other callers ask it in advance. A
    // second spelling here is how the in-advance answer and the actual refusal
    // drift apart.
    // ANTS-4503 — UTF-8 bytes, matching historyBytes(). QString::size() is
    // UTF-16 code units, which agrees with neither the stored measure nor the
    // name of the budget.
    const qint64 incoming = field.toUtf8().size() + oldValue.toUtf8().size()
                            + newValue.toUtf8().size();
    if (historyWouldExceedCap(incoming)) {
        // ANTS-5046 — the predicate fails closed, so say which refusal this is.
        if (error)
            *error = historyBytes()
                ? QStringLiteral("history cap reached (%1 bytes); revision refused")
                      .arg(m_historyCap)
                : QStringLiteral("history size could not be measured; revision refused");
        return false;
    }

    QSqlQuery q(m_db);
    q.prepare(QStringLiteral(
        "INSERT INTO history (item_pk, changed_at, seq, field, old_value, new_value) "
        "VALUES (?,?,?,?,?,?)"));
    q.addBindValue(itemPk);
    q.addBindValue(changedAt);
    q.addBindValue(seq);
    q.addBindValue(field);
    oldValue.isNull() ? q.addBindValue(QVariant(QMetaType(QMetaType::QString)))
                      : q.addBindValue(oldValue);
    newValue.isNull() ? q.addBindValue(QVariant(QMetaType(QMetaType::QString)))
                      : q.addBindValue(newValue);
    if (!q.exec()) {
        if (error)
            *error = lastErr(q);
        return false;
    }
    if (m_historyTotal)
        *m_historyTotal += incoming;   // ANTS-5046 — the running total
    return true;
}

// --- ANTS-3765 § 2.3 — explicit transaction control --------------------------

bool RoadmapStore::begin(QString *error) {
    // INV-7 — refuses to nest rather than no-oping. SQLite refuses the nested
    // BEGIN itself; a no-op here would be this project's own invention layered
    // over that refusal, and it would make a caller's commit() end a
    // transaction it did not open.
    if (m_inTransaction) {
        if (error)
            *error = QStringLiteral("a transaction is already open");
        return false;
    }
    if (!exec(m_db, QStringLiteral("BEGIN IMMEDIATE"), error))
        return false;
    m_inTransaction = true;
    m_historyTotal.reset();   // ANTS-5046 — measured afresh under this lock
    // ANTS-4628 — the gate scope is per transaction, so it starts empty here.
    // Cleared on BEGIN rather than on COMMIT/ROLLBACK because the reader runs
    // before either of those; see itemsWrittenSinceBegin().
    m_writtenItems.clear();
    return true;
}

bool RoadmapStore::commit(QString *error) {
    // Refusing when none is open rather than returning success: a silent no-op
    // is the same class of defect as a nesting begin() — the caller believes it
    // has ended a transaction and has not.
    if (!m_inTransaction) {
        if (error)
            *error = QStringLiteral("no transaction is open");
        return false;
    }
    // The flag clears only on success: a COMMIT refused as SQLITE_BUSY leaves
    // the transaction active, and clearing here would strand it open with
    // nothing believing it owns it.
    if (!exec(m_db, QStringLiteral("COMMIT"), error))
        return false;
    m_inTransaction = false;
    m_historyTotal.reset();   // ANTS-5046 — the lock that made it valid is gone
    return true;
}

bool RoadmapStore::rollback(QString *error) {
    if (!m_inTransaction) {
        if (error)
            *error = QStringLiteral("no transaction is open");
        return false;
    }
    // Unconditionally clears, unlike commit(): the guard above has already
    // established a transaction was open, so the only reachable failure is one
    // SQLite has itself already aborted the transaction for. Leaving the flag
    // set there would deny the caller any way back to a usable connection.
    const bool ok = exec(m_db, QStringLiteral("ROLLBACK"), error);
    m_inTransaction = false;
    m_historyTotal.reset();   // ANTS-5046 — the rolled-back rows are gone
    return ok;
}

// --- ANTS-3765 § 2.4 — writers -----------------------------------------------

// ANTS-3782 § 2.2. Note the deliberate DIFFERENCE from setSectionIntro()
// below: an engaged optional holding an empty string is bound as that empty
// string, NOT folded to NULL. '' is a meaningless intro and a wrong source
// path — folding it would make an unplaceable value read back as the live
// roadmap, collapsing the distinction std::optional is here to carry.
bool RoadmapStore::setSectionSource(qint64 sectionId,
                                    const std::optional<QString> &sourcePath,
                                    QString *error) {
    QSqlQuery q(m_db);
    q.prepare(QStringLiteral("UPDATE section SET source_path = ? WHERE section_id = ?"));
    if (sourcePath) {
        // A DEFAULT-CONSTRUCTED QString is null, and the SQLite driver binds a
        // null string as SQL NULL — which would fold an engaged-but-empty
        // optional back onto the live-roadmap value this method exists to keep
        // distinct, silently. Normalise it, the same way roadmapmigrateload's
        // notNull() does for every other text column.
        q.addBindValue(sourcePath->isNull() ? QString::fromUtf8("") : *sourcePath);
    } else {
        q.addBindValue(QVariant(QMetaType(QMetaType::QString)));
    }
    q.addBindValue(sectionId);
    return execOneRow(q, QStringLiteral("no section %1").arg(sectionId), error);
}

// ANTS-4070 § 2.1 — see the header for why this is not part of
// updateSection()'s tuple, and why a collision is a failure here.
bool RoadmapStore::setSectionSlug(qint64 sectionId, const QString &slug,
                                  QString *error) {
    QSqlQuery q(m_db);
    q.prepare(QStringLiteral("UPDATE section SET slug = ? WHERE section_id = ?"));
    q.addBindValue(slug);
    q.addBindValue(sectionId);
    return execOneRow(q, QStringLiteral("no section %1").arg(sectionId), error);
}

bool RoadmapStore::setSectionIntro(qint64 sectionId, const QString &intro,
                                   QString *error) {
    QSqlQuery q(m_db);
    q.prepare(QStringLiteral("UPDATE section SET intro = ? WHERE section_id = ?"));
    // Prose, stored VERBATIM — never canonicalised. An empty intro is NULL
    // rather than '', so a section that never had one and a section whose one
    // was removed are the same state (ANTS-3761's column diff sees both).
    intro.isEmpty() ? q.addBindValue(QVariant(QMetaType(QMetaType::QString)))
                    : q.addBindValue(intro);
    q.addBindValue(sectionId);
    return execOneRow(q, QStringLiteral("no section %1").arg(sectionId), error);
}

bool RoadmapStore::updateSection(qint64 sectionId, const QString &title, int level,
                                 int position, std::optional<qint64> parentId,
                                 QString *error) {
    // Same-project rule, as addSection() states it.
    if (parentId) {
        const auto own = sectionProjectId(m_db, sectionId);
        if (!own || sectionProjectId(m_db, *parentId) != own) {
            if (error)
                *error = QStringLiteral("parent section %1 is not in section %2's project")
                             .arg(*parentId).arg(sectionId);
            return false;
        }
        if (*parentId == sectionId) {
            if (error)
                *error = QStringLiteral("section %1 cannot be its own parent").arg(sectionId);
            return false;
        }
    }

    QSqlQuery q(m_db);
    q.prepare(QStringLiteral(
        "UPDATE section SET title = ?, level = ?, position = ?, parent_id = ? "
        "WHERE section_id = ?"));
    q.addBindValue(title);
    q.addBindValue(level);
    q.addBindValue(position);
    parentId ? q.addBindValue(*parentId) : q.addBindValue(QVariant(QMetaType(QMetaType::LongLong)));
    q.addBindValue(sectionId);
    return execOneRow(q, QStringLiteral("no section %1").arg(sectionId), error);
}

// The `table` payload rule, shared by addElement() and setElementPayload().
// ANTS-3809 § 2.2 requires the second to canonicalise "exactly as addElement()
// does"; one function is what makes that literally true rather than two copies
// that agree today. Returns false with *error set; `stored` is the bytes to
// bind. Non-table kinds are VERBATIM — § 2.3 calls canonicalising prose as JSON
// undefined rather than merely wasteful, so a narration payload that happens to
// look like JSON round-trips unchanged.
namespace {
// ANTS-7416 — the kind of the element at (section, position), the read both
// setElementPayload() and deleteElement() gate on. nullopt, with *error set,
// when the query fails or no row is there. The query is ended before the
// caller writes (ANTS-6649 row 155), so an autocommit call does not hold a
// read snapshot that SQLite refuses to upgrade (ANTS-5499).
std::optional<QString> elementKindAt(const QSqlDatabase &db, qint64 sectionId,
                                     int position, QString *error) {
    QSqlQuery sel(db);
    sel.prepare(QStringLiteral(
        "SELECT kind FROM element WHERE section_id = ? AND position = ?"));
    sel.addBindValue(sectionId);
    sel.addBindValue(position);
    if (!sel.exec()) {
        if (error)
            *error = lastErr(sel);
        return std::nullopt;
    }
    if (!sel.next()) {
        if (error)
            *error = QStringLiteral("no element at section %1 position %2")
                         .arg(sectionId).arg(position);
        return std::nullopt;
    }
    const QString kind = sel.value(0).toString();
    sel.finish();
    return kind;
}

bool canonicalElementPayload(const QString &kind, const QString &payload,
                             QString *stored, QString *error) {
    if (kind != QLatin1String("table")) {
        *stored = payload;
        return true;
    }
    QJsonParseError pe{};
    const QJsonDocument doc = QJsonDocument::fromJson(payload.toUtf8(), &pe);
    if (pe.error != QJsonParseError::NoError) {
        if (error)
            *error = QStringLiteral("table payload is not JSON: %1").arg(pe.errorString());
        return false;
    }
    *stored = RoadmapStore::canonicalJson(doc.isArray() ? QJsonValue(doc.array())
                                                        : QJsonValue(doc.object()));
    if (stored->isEmpty()) {
        if (error)
            *error = QStringLiteral("table payload cannot be canonicalised");
        return false;
    }
    return true;
}
}  // namespace

bool RoadmapStore::addElement(qint64 sectionId, int position, const QString &kind,
                              const QString &payload, QString *error) {
    // INV-10 — refused HERE, not by the DDL CHECK. This method has no item_pk
    // parameter, so it could not produce a well-formed filing even if it tried,
    // and letting the CHECK decide would report a constraint violation for
    // what is really a misuse of the API.
    if (kind == QLatin1String("item")) {
        if (error)
            *error = QStringLiteral("addElement() cannot file an item; use putItem() "
                                    "or fileItem()");
        return false;
    }

    QString stored;
    if (!canonicalElementPayload(kind, payload, &stored, error))
        return false;

    QSqlQuery q(m_db);
    q.prepare(QStringLiteral(
        "INSERT INTO element (section_id, position, kind, payload) VALUES (?,?,?,?)"));
    q.addBindValue(sectionId);
    q.addBindValue(position);
    q.addBindValue(kind);
    q.addBindValue(stored);
    if (!q.exec()) {
        if (error)
            *error = lastErr(q);
        return false;
    }
    return true;
}

// ANTS-3809 § 2.2. See roadmapstore.h for the contract; the row's own kind
// drives both the refusal and the canonicalisation, so it is read first and
// nothing is written until both have passed.
bool RoadmapStore::setElementPayload(qint64 sectionId, int position,
                                     const QString &payload, QString *error) {
    const auto found = elementKindAt(m_db, sectionId, position, error);
    if (!found)
        return false;
    const QString kind = *found;
    if (kind == QLatin1String("item")) {
        if (error)
            *error = QStringLiteral("setElementPayload() cannot rewrite an item "
                                    "filing; use putItem() or fileItem()");
        return false;
    }

    QString stored;
    if (!canonicalElementPayload(kind, payload, &stored, error))
        return false;

    QSqlQuery q(m_db);
    q.prepare(QStringLiteral(
        "UPDATE element SET payload = ? WHERE section_id = ? AND position = ?"));
    q.addBindValue(stored);
    q.addBindValue(sectionId);
    q.addBindValue(position);
    // ANTS-6965 — the SELECT above ran in no transaction, so another
    // connection may have deleted the row and this UPDATE matched nothing.
    return execOneRow(q, QStringLiteral("no element at section %1 position %2")
                             .arg(sectionId).arg(position), error);
}

bool RoadmapStore::deleteElement(qint64 sectionId, int position, QString *error) {
    const auto kind = elementKindAt(m_db, sectionId, position, error);
    if (!kind)
        return false;
    if (*kind == QLatin1String("item")) {
        if (error)
            *error = QStringLiteral("deleteElement() cannot remove an item filing; "
                                    "use deleteItem() or unfileItem()");
        return false;
    }

    QSqlQuery q(m_db);
    q.prepare(QStringLiteral(
        "DELETE FROM element WHERE section_id = ? AND position = ?"));
    q.addBindValue(sectionId);
    q.addBindValue(position);
    // The kind was read in no transaction, so another connection may have
    // deleted the row since; a DELETE that removed nothing is that miss.
    return execOneRow(q, QStringLiteral("no element at section %1 position %2")
                             .arg(sectionId).arg(position), error);
}

bool RoadmapStore::fileItem(qint64 itemPk, qint64 sectionId, int position,
                            QString *error) {
    // INV-10 — the already-filed check is here rather than left to
    // elem_item_uq, which does catch it but as a constraint violation that
    // aborts the caller's whole migration instead of a reported refusal.
    QSqlQuery cur(m_db);
    cur.prepare(QStringLiteral(
        "SELECT 1 FROM element WHERE kind = 'item' AND item_pk = ?"));
    cur.addBindValue(itemPk);
    if (!cur.exec()) {
        if (error)
            *error = lastErr(cur);
        return false;
    }
    if (cur.next()) {
        if (error)
            *error = QStringLiteral("item %1 is already filed").arg(itemPk);
        return false;
    }

    // ANTS-3760 — same-project rule, as putItem() states it: "Items are never
    // global". No schema constraint covers it, so this check is the rule.
    QSqlQuery same(m_db);
    // ANTS-6649 row 1340 — one subquery per side, so a missing row is named
    // rather than read as a project mismatch.
    same.prepare(QStringLiteral(
        "SELECT (SELECT project_id FROM section WHERE section_id = ?), "
        "(SELECT project_id FROM item WHERE item_pk = ?)"));
    same.addBindValue(sectionId);
    same.addBindValue(itemPk);
    if (!same.exec() || !same.next()) {
        if (error)
            *error = lastErr(same);
        return false;
    }
    QString refusal;
    if (same.value(0).isNull())
        refusal = QStringLiteral("no section %1").arg(sectionId);
    else if (same.value(1).isNull())
        refusal = QStringLiteral("no item %1").arg(itemPk);
    else if (same.value(0).toLongLong() != same.value(1).toLongLong())
        refusal = QStringLiteral("section %1 is not in project %2")
                      .arg(sectionId).arg(same.value(1).toLongLong());
    if (!refusal.isEmpty()) {
        if (error)
            *error = std::move(refusal);
        return false;
    }
    // ANTS-6649 row 155 — ended before the write, so an autocommit call
    // does not hold a read snapshot that SQLite refuses to upgrade (ANTS-5499).
    cur.finish();
    same.finish();

    QSqlQuery q(m_db);
    q.prepare(QStringLiteral(
        "INSERT INTO element (section_id, position, kind, item_pk) VALUES (?,?, 'item', ?)"));
    q.addBindValue(sectionId);
    q.addBindValue(position);
    q.addBindValue(itemPk);
    if (!q.exec()) {
        if (error)
            *error = lastErr(q);
        return false;
    }
    return true;
}

namespace {

// The tables that name an item through `REFERENCES item(item_pk)` in
// createSchema(), children first. There is no ON DELETE CASCADE, so this order
// IS the contract: deleteItem() and deregisterProject() delete these before
// the item, and itemIsReferenced() checks the ones that make an item
// referenced. A new such table goes here, and in itemIsReferenced()'s own SQL
// if it makes an item referenced.
//
// `byItem` scopes the rows to one item (`?` = its item_pk). `byProject`
// scopes them to one project: `{items}` and `{sections}` stand for that
// project's item and section subqueries. element goes per section, and
// citation also carries project-level rows of its own.
struct ItemChild {
    const char *table;
    const char *byItem;
    const char *byProject;
    int RoadmapStore::DeregisterCounts::*count;
};
constexpr ItemChild kItemChildren[] = {
    {"element", "item_pk = ?", "section_id IN ({sections})",
     &RoadmapStore::DeregisterCounts::elements},
    {"history", "item_pk = ?", "item_pk IN ({items})",
     &RoadmapStore::DeregisterCounts::history},
    {"feedback_ref", "item_pk = ?", "item_pk IN ({items})",
     &RoadmapStore::DeregisterCounts::feedbackRefs},
    // Both ends — see the header.
    {"relationship", "src_pk = ? OR dst_pk = ?",
     "src_pk IN ({items}) OR dst_pk IN ({items})",
     &RoadmapStore::DeregisterCounts::relationships},
    {"citation", "item_pk = ?", "project_id = ? OR item_pk IN ({items})",
     &RoadmapStore::DeregisterCounts::citations},
};

QString deleteFrom(const char *table, const QString &where) {
    return QStringLiteral("DELETE FROM ") + QLatin1String(table)
         + QStringLiteral(" WHERE ") + where;
}

}  // namespace

bool RoadmapStore::deregisterProject(qint64 projectId, const QString &deregisteredAt,
                                     DeregisterCounts *counts, QString *error) {
    // The child scopes, resolved through the project rather than by joining at
    // delete time: an item row is gone by the time `history` would need it.
    static const QString kItems =
        QStringLiteral("SELECT item_pk FROM item WHERE project_id = ?");
    static const QString kSections =
        QStringLiteral("SELECT section_id FROM section WHERE project_id = ?");

    DeregisterCounts local;
    if (!counts) counts = &local;
    *counts = DeregisterCounts{};

    // FK order, children first. ANTS-5366 § 2.2 — the `project` row is not in
    // this list: it is kept and stamped below, and `message` rows hang off it
    // at both ends, so they stay too. The relationship and citation steps each
    // carry two `?`; the loop below binds the id once per placeholder.
    QVector<QPair<QString, int *>> steps;
    for (const ItemChild &c : kItemChildren) {
        const QString where = QString::fromLatin1(c.byProject)
                                  .replace(QStringLiteral("{items}"), kItems)
                                  .replace(QStringLiteral("{sections}"), kSections);
        steps.append(qMakePair(deleteFrom(c.table, where), &(counts->*c.count)));
    }
    steps += QVector<QPair<QString, int *>>{
        {QStringLiteral("DELETE FROM item WHERE project_id = ?"), &counts->items},
        {QStringLiteral("DELETE FROM section WHERE project_id = ?"), &counts->sections},
        {QStringLiteral("DELETE FROM id_prefix WHERE project_id = ?"), &counts->idPrefixes},
    };

    // ImmediateTx, not begin(): this writes no item, so begin()'s reset of
    // the written-items gate scope has nothing to do here.
    ImmediateTx tx(m_db, m_inTransaction);
    if (!tx.begin(error))
        return false;
    // ANTS-5046 — the history DELETE below bypasses appendHistory().
    m_historyTotal.reset();
    // SQLite clears the deferral at COMMIT or ROLLBACK; restore() also clears
    // it at once, so a caller's own open transaction does not keep it for its
    // later writes (ANTS-7263).
    if (!exec(m_db, QStringLiteral("PRAGMA defer_foreign_keys = ON"), error))
        return false;
    const auto restore = [&] {
        exec(m_db, QStringLiteral("PRAGMA defer_foreign_keys = OFF"), nullptr);
    };

    for (const auto &step : steps) {
        QSqlQuery q(m_db);
        q.prepare(step.first);
        for (int i = 0, n = step.first.count(QLatin1Char('?')); i < n; ++i)
            q.addBindValue(projectId);
        if (!q.exec()) {
            if (error) *error = lastErr(q);
            restore();
            return false;
        }
        if (step.second) *step.second = q.numRowsAffected();
    }

    QSqlQuery stamp(m_db);
    stamp.prepare(QStringLiteral(
        "UPDATE project SET deregistered_at = ? WHERE project_id = ?"));
    stamp.addBindValue(deregisteredAt);
    stamp.addBindValue(projectId);
    if (!stamp.exec()) {
        if (error) *error = lastErr(stamp);
        restore();
        return false;
    }

    if (!tx.commit(error)) {
        restore();
        return false;
    }
    restore();
    return true;
}

// ---- ANTS-4622: the cross-session mailbox ---------------------------------

std::optional<qint64> RoadmapStore::projectIdForSlug(const QString &exportSlug,
                                                     QString *error) const {
    QSqlQuery q(m_db);
    q.prepare(QStringLiteral(
        "SELECT project_id FROM project WHERE export_slug = ?"));
    q.addBindValue(exportSlug);
    if (!q.exec()) {
        if (error) *error = lastErr(q);
        return std::nullopt;
    }
    if (!q.next())
        return std::nullopt;
    return q.value(0).toLongLong();
}

std::optional<RoadmapStore::SlugTarget>
RoadmapStore::resolveSlugOrAlias(const QString &slug, QString *error) const {
    QSqlQuery q(m_db);
    q.prepare(QStringLiteral(
        "SELECT project_id, export_slug FROM project WHERE export_slug = ?"));
    q.addBindValue(slug);
    if (!q.exec()) {
        if (error) *error = lastErr(q);
        return std::nullopt;
    }
    if (q.next())
        return SlugTarget{q.value(0).toLongLong(), q.value(1).toString(), false};
    QSqlQuery a(m_db);
    a.prepare(QStringLiteral(
        "SELECT p.project_id, p.export_slug FROM project_alias a "
        "JOIN project p ON p.project_id = a.project_id WHERE a.alias = ?"));
    a.addBindValue(slug);
    if (!a.exec()) {
        if (error) *error = lastErr(a);
        return std::nullopt;
    }
    if (!a.next())
        return std::nullopt;
    return SlugTarget{a.value(0).toLongLong(), a.value(1).toString(), true};
}

std::optional<qint64> RoadmapStore::projectIdForRoot(const QString &root,
                                                     QString *error) const {
    // The same canonicalisation registerProject() applies before it stores the
    // row; without it a caller_cwd that differs only by a symlink or a trailing
    // slash would miss a project that is registered.
    const QString canonical = QFileInfo(root).canonicalFilePath();
    if (canonical.isEmpty()) {
        if (error)
            *error = QStringLiteral("root does not canonicalise: %1").arg(root);
        return std::nullopt;
    }
    QSqlQuery q(m_db);
    q.prepare(QStringLiteral("SELECT project_id FROM project WHERE root = ?"));
    q.addBindValue(canonical);
    if (!q.exec()) {
        if (error)
            *error = lastErr(q);
        return std::nullopt;
    }
    if (!q.next())
        return std::nullopt;
    return q.value(0).toLongLong();
}

std::optional<qint64> RoadmapStore::projectIdContaining(const QString &path,
                                                        QString *error) const {
    // Walk up from the canonical path, asking projectIdForRoot() at each level,
    // so the match is exactly the one a registered root would give.
    QString dir = QFileInfo(path).canonicalFilePath();
    while (!dir.isEmpty()) {
        QString err;
        if (const auto id = projectIdForRoot(dir, &err))
            return id;
        if (!err.isEmpty()) {
            if (error)
                *error = std::move(err);
            return std::nullopt;
        }
        const QString up = QFileInfo(dir).path();
        if (up == dir)
            break;
        dir = up;
    }
    return std::nullopt;
}

QString RoadmapStore::mailArgsError(const QString &body, const QString &fromSession) {
    const int bodyBytes = body.toUtf8().size();
    if (bodyBytes == 0)
        return QStringLiteral("message body is empty");
    if (bodyBytes > kMailBodyMaxBytes)
        return QStringLiteral("message body is %1 bytes; the cap is %2")
            .arg(bodyBytes).arg(kMailBodyMaxBytes);
    const int sessionBytes = fromSession.toUtf8().size();
    if (sessionBytes > kMailSessionMaxBytes)
        return QStringLiteral("from_session is %1 bytes; the cap is %2")
            .arg(sessionBytes).arg(kMailSessionMaxBytes);
    return QString();
}

namespace {

// ANTS-6758 (§ 2.8) — the predicates every mailbox read shares, over a
// `message m` joined by timingJoin(). OPEN is mail nobody has dealt with:
// unacked and not lapsed. A snooze stops a message lapsing, because its reader
// asked to see it again. WAITING is open mail that is not snoozed now.
#define ANTS_MAIL_NOW "strftime('%Y-%m-%dT%H:%M:%SZ','now')"
const QString kMailOpen = QStringLiteral(
    "m.acked_at IS NULL AND (t.expires_at IS NULL OR t.snoozed_until IS NOT NULL "
    "OR t.expires_at > " ANTS_MAIL_NOW ")");
const QString kMailSnoozed = QStringLiteral("t.snoozed_until > " ANTS_MAIL_NOW);
const QString kMailWaiting =
    kMailOpen + QStringLiteral(" AND (t.snoozed_until IS NULL OR NOT ")
    + kMailSnoozed + QLatin1Char(')');
#undef ANTS_MAIL_NOW

// message_timing, or an empty stand-in while no write has created it.
QString timingSource(const QSqlDatabase &db) {
    QSqlQuery q(db);
    const bool present =
        q.exec(QStringLiteral("SELECT 1 FROM sqlite_master WHERE type = 'table' "
                              "AND name = 'message_timing'"))
        && q.next();
    return present ? QStringLiteral("message_timing")
                   : QStringLiteral("(SELECT NULL AS message_id, NULL AS snoozed_until, "
                                    "NULL AS expires_at WHERE 0)");
}

QString timingJoin(const QSqlDatabase &db) {
    return QStringLiteral(" LEFT JOIN ") + timingSource(db)
           + QStringLiteral(" t ON t.message_id = m.message_id ");
}

// The mail in one project's inbox that `predicate` selects.
std::optional<int> countInbox(const QSqlDatabase &db, qint64 toProjectId,
                              const QString &predicate, QString *error) {
    QSqlQuery c(db);
    c.prepare(QStringLiteral("SELECT count(*) FROM message m") + timingJoin(db)
              + QStringLiteral("WHERE m.to_project_id = ? AND ") + predicate);
    c.addBindValue(toProjectId);
    if (!c.exec() || !c.next()) {
        if (error) *error = lastErr(c);
        return std::nullopt;
    }
    return c.value(0).toInt();
}

// What a send writes, the same for every recipient.
struct Letter {
    QString fromSession;
    QString createdAt;
    QString body;
    QString expiresAt;   // empty: never lapses
};

std::optional<qint64> insertMessage(QSqlDatabase &db, qint64 fromProjectId,
                                    qint64 toProjectId, const Letter &letter,
                                    QString *error) {
    QSqlQuery ins(db);
    ins.prepare(QStringLiteral(
        "INSERT INTO message (from_project_id, to_project_id, from_session, "
        "created_at, body) VALUES (?,?,?,?,?)"));
    ins.addBindValue(fromProjectId);
    ins.addBindValue(toProjectId);
    // A null QString binds as SQL NULL, not as '', so the column's
    // `NOT NULL DEFAULT ''` would refuse the commonest call there is — a send
    // carrying no session provenance. Normalised here rather than pushed onto
    // every caller, since `from_session` is optional by design (§ 2.1).
    ins.addBindValue(letter.fromSession.isNull() ? QString::fromLatin1("")
                                                 : letter.fromSession);
    ins.addBindValue(letter.createdAt);
    ins.addBindValue(letter.body);
    if (!ins.exec()) {
        if (error) *error = lastErr(ins);
        return std::nullopt;
    }
    const qint64 id = ins.lastInsertId().toLongLong();
    if (letter.expiresAt.isEmpty())
        return id;

    if (!exec(db, QString::fromLatin1(kMessageTimingDdl), error))
        return std::nullopt;
    QSqlQuery t(db);
    t.prepare(QStringLiteral(
        "INSERT INTO message_timing (message_id, expires_at) VALUES (?,?)"));
    t.addBindValue(id);
    t.addBindValue(letter.expiresAt);
    if (!t.exec()) {
        if (error) *error = lastErr(t);
        return std::nullopt;
    }
    return id;
}

// ANTS-7398 — the recipient step every send path shares. False only on an I/O
// error, in *error; a slug nobody registered leaves *toProjectId at 0.
// ANTS-7888 — an alias resolves too, and *aliasOf gets the current slug.
bool resolveRecipient(const RoadmapStore &store, const QString &slug,
                      qint64 *toProjectId, QString *aliasOf, QString *error) {
    *toProjectId = 0;
    QString lookupErr;
    const auto target = store.resolveSlugOrAlias(slug, &lookupErr);
    if (target) {
        *toProjectId = target->projectId;
        if (target->viaAlias && aliasOf)
            *aliasOf = target->exportSlug;
        return true;
    }
    if (lookupErr.isEmpty())
        return true;
    if (error) *error = std::move(lookupErr);
    return false;
}

// ANTS-7398 — refuse a full inbox (o->code "inbox_full"), else insert one copy
// unless dryRun (o->messageId stays 0 on a dry run). False only on an I/O
// error. A full inbox refuses rather than dropping the oldest: a silently
// dropped message is indistinguishable from one that was never sent.
bool deliverMessage(QSqlDatabase &db, qint64 fromProjectId, qint64 toProjectId,
                    const Letter &letter, bool dryRun,
                    RoadmapStore::BroadcastOutcome *o, QString *error) {
    // § 2.6 — the cap counts OPEN mail, so an ack frees a slot and a snooze
    // does not.
    const auto open = countInbox(db, toProjectId, kMailOpen, error);
    if (!open)
        return false;
    if (*open >= RoadmapStore::kMailInboxCap) {
        o->code = QStringLiteral("inbox_full");
        return true;
    }
    if (dryRun)
        return true;
    const auto id = insertMessage(db, fromProjectId, toProjectId, letter, error);
    if (!id)
        return false;
    o->messageId = *id;
    return true;
}

}  // namespace

bool RoadmapStore::sendMessage(qint64 fromProjectId, const QString &toSlug,
                               const QString &body, const QString &fromSession,
                               const QString &createdAt, qint64 *messageId,
                               QString *code, QString *error, QString *aliasOf,
                               const QString &expiresAt) {
    return sendMessageImpl(fromProjectId, toSlug, body, fromSession, createdAt,
                           expiresAt, false, messageId, nullptr, code, error, aliasOf);
}

bool RoadmapStore::sendMessageDeduped(qint64 fromProjectId, const QString &toSlug,
                                      const QString &body, const QString &fromSession,
                                      const QString &createdAt, qint64 *messageId,
                                      bool *deduplicated, QString *code,
                                      QString *error, QString *aliasOf,
                                      const QString &expiresAt) {
    return sendMessageImpl(fromProjectId, toSlug, body, fromSession, createdAt,
                           expiresAt, true, messageId, deduplicated, code, error,
                           aliasOf);
}

std::optional<qint64> RoadmapStore::unackedDuplicate(qint64 fromProjectId,
                                                     qint64 toProjectId,
                                                     const QString &body,
                                                     QString *error) const {
    QSqlQuery q(m_db);
    q.prepare(QStringLiteral(
        "SELECT m.message_id FROM message m")
        + timingJoin(m_db) + QStringLiteral("WHERE m.from_project_id = ? "
        "AND m.to_project_id = ? AND ") + kMailOpen + QStringLiteral(" AND m.body = ? "
        "ORDER BY m.message_id DESC LIMIT 1"));
    q.addBindValue(fromProjectId);
    q.addBindValue(toProjectId);
    q.addBindValue(body);
    if (!q.exec()) {
        if (error) *error = lastErr(q);
        return std::nullopt;
    }
    return q.next() ? q.value(0).toLongLong() : qint64(0);
}

bool RoadmapStore::sendMessageImpl(qint64 fromProjectId, const QString &toSlug,
                                   const QString &body, const QString &fromSession,
                                   const QString &createdAt,
                                   const QString &expiresAt, bool dedupe,
                                   qint64 *messageId, bool *deduplicated,
                                   QString *code, QString *error, QString *aliasOf) {
    if (deduplicated) *deduplicated = false;
    if (aliasOf) aliasOf->clear();
    const auto fail = [&](const char *c, const QString &msg) {
        if (code)  *code  = QString::fromLatin1(c);
        if (error) *error = msg;
        return false;
    };

    if (const QString bad = mailArgsError(body, fromSession); !bad.isEmpty())
        return fail("bad_args", bad);

    ImmediateTx tx(m_db, m_inTransaction);   // ANTS-5499
    if (!tx.begin(error)) {
        if (code) *code = QStringLiteral("io_error");
        return false;
    }

    qint64 toProjectId = 0;
    if (!resolveRecipient(*this, toSlug, &toProjectId, aliasOf, error)) {
        if (code) *code = QStringLiteral("io_error");
        return false;
    }
    if (toProjectId == 0)
        return fail("unknown_project",
                    QStringLiteral("no project is registered under export_slug "
                                   "\"%1\", so mail to it could never be "
                                   "delivered").arg(toSlug));

    // ANTS-6720 — inside the transaction, so a concurrent sender of the same
    // body sees this one's row or waits for it. Before the cap check: a
    // duplicate adds nothing to a full inbox, so it is answered, not refused.
    if (dedupe) {
        const auto dup = unackedDuplicate(fromProjectId, toProjectId, body, error);
        if (!dup) {
            if (code) *code = QStringLiteral("io_error");
            return false;
        }
        if (*dup != 0) {
            if (!tx.commit(error)) {
                if (code) *code = QStringLiteral("io_error");
                return false;
            }
            if (messageId) *messageId = *dup;
            if (deduplicated) *deduplicated = true;
            if (code) code->clear();
            return true;
        }
    }

    BroadcastOutcome o;
    if (!deliverMessage(m_db, fromProjectId, toProjectId,
                        {fromSession, createdAt, body, expiresAt}, false, &o, error)) {
        if (code) *code = QStringLiteral("io_error");
        return false;
    }
    if (!o.code.isEmpty())
        return fail("inbox_full",
                    QStringLiteral("\"%1\" already holds %2 unacked messages, "
                                   "which is the cap").arg(toSlug).arg(kMailInboxCap));
    if (!tx.commit(error)) {
        if (code) *code = QStringLiteral("io_error");
        return false;
    }
    if (messageId) *messageId = o.messageId;
    if (code) code->clear();
    return true;
}

// ANTS-5700 — see the header. broadcastMessage's shape, over named slugs.
bool RoadmapStore::sendToMany(qint64 fromProjectId, const QStringList &toSlugs,
                              const QString &body, const QString &fromSession,
                              const QString &createdAt, bool dryRun,
                              QVector<BroadcastOutcome> *outcomes, QString *code,
                              QString *error, const QString &expiresAt) {
    const auto ioFail = [&] {
        if (code) *code = QStringLiteral("io_error");
        return false;
    };
    if (const QString bad = mailArgsError(body, fromSession); !bad.isEmpty()) {
        if (code)  *code  = QStringLiteral("bad_args");
        if (error) *error = bad;
        return false;
    }

    // A dry run takes no write lock (INV-10).
    std::optional<ImmediateTx> tx;
    if (!dryRun) {
        tx.emplace(m_db, m_inTransaction);
        if (!tx->begin(error))
            return ioFail();
    }

    QVector<BroadcastOutcome> out;
    QSet<QString> seen;
    for (const QString &slug : toSlugs) {
        if (seen.contains(slug))
            continue;
        seen.insert(slug);
        BroadcastOutcome o;
        o.toSlug = slug;
        qint64 toId = 0;
        if (!resolveRecipient(*this, slug, &toId, &o.aliasOf, error))
            return ioFail();
        if (toId == 0)
            o.code = QStringLiteral("unknown_project");
        else if (!deliverMessage(m_db, fromProjectId, toId,
                                 {fromSession, createdAt, body, expiresAt}, dryRun,
                                 &o, error))
            return ioFail();
        out.append(o);
    }
    if (tx && !tx->commit(error))
        return ioFail();
    if (outcomes) *outcomes = std::move(out);
    if (code) code->clear();
    return true;
}

bool RoadmapStore::broadcastMessage(qint64 fromProjectId, const QString &body,
                                    const QString &fromSession,
                                    const QString &createdAt, bool includeSelf,
                                    bool dryRun, QVector<BroadcastOutcome> *outcomes,
                                    QString *code, QString *error,
                                    const QString &expiresAt) {
    const auto ioFail = [&] {
        if (code) *code = QStringLiteral("io_error");
        return false;
    };
    if (const QString bad = mailArgsError(body, fromSession); !bad.isEmpty()) {
        if (code)  *code  = QStringLiteral("bad_args");
        if (error) *error = bad;
        return false;
    }

    // A dry run takes no write lock: it only reads, and INV-10 forbids a
    // preview from holding the store other sessions share.
    std::optional<ImmediateTx> tx;
    if (!dryRun) {
        tx.emplace(m_db, m_inTransaction);   // ANTS-5499
        if (!tx->begin(error))
            return ioFail();
    }

    QString listErr;
    const QVector<ProjectRow> projects = listProjects(&listErr);
    if (!listErr.isEmpty()) {
        if (error) *error = std::move(listErr);
        return ioFail();
    }

    QVector<BroadcastOutcome> out;
    for (const ProjectRow &p : projects) {
        if (p.projectId == fromProjectId && !includeSelf)
            continue;
        BroadcastOutcome o;
        o.toSlug = p.exportSlug;
        if (!deliverMessage(m_db, fromProjectId, p.projectId,
                            {fromSession, createdAt, body, expiresAt}, dryRun, &o,
                            error))
            return ioFail();
        out.append(o);
    }
    if (tx && !tx->commit(error))
        return ioFail();
    if (outcomes) *outcomes = std::move(out);
    if (code) code->clear();
    return true;
}

int RoadmapStore::inboxPageLimit(int requested) {
    return (requested <= 0 || requested > kMailInboxPageMax) ? kMailInboxPageMax
                                                             : requested;
}

namespace {

// The sender's export_slug rather than its id: § 2.3 makes it the field a
// reply addresses `to`, so an inbox read that returned only the numeric id
// would leave the reply path unusable. Shared by inboxFor and messageFor so
// the two reads cannot disagree on a column.
QString messageSelect(const QSqlDatabase &db) {
    return QStringLiteral(
               "SELECT m.message_id, p.export_slug, m.from_session, m.created_at, "
               "m.body, m.acked_at, t.snoozed_until, t.expires_at FROM message m "
               "JOIN project p ON p.project_id = m.from_project_id")
           + timingJoin(db) + QStringLiteral("WHERE m.to_project_id = ?");
}

RoadmapStore::Message messageFromRow(const QSqlQuery &q) {
    RoadmapStore::Message m;
    m.id          = q.value(0).toLongLong();
    m.fromSlug    = q.value(1).toString();
    m.fromSession = q.value(2).toString();
    m.createdAt   = q.value(3).toString();
    m.body        = q.value(4).toString();
    m.ackedAt     = q.value(5).toString();
    m.snoozedUntil = q.value(6).toString();
    m.expiresAt    = q.value(7).toString();
    return m;
}

}  // namespace

bool RoadmapStore::messageFor(qint64 projectId, qint64 messageId, Message *out,
                              QString *code, QString *error) const {
    QSqlQuery q(m_db);
    q.prepare(messageSelect(m_db) + QStringLiteral(" AND m.message_id = ?"));
    q.addBindValue(projectId);
    q.addBindValue(messageId);
    if (!q.exec()) {
        if (error) *error = lastErr(q);
        if (code)  *code  = QStringLiteral("io_error");
        return false;
    }
    // Same scoping and code as ackMessage: another project's message is
    // indistinguishable from an absent id (§ 2.3).
    if (!q.next()) {
        if (code)  *code  = QStringLiteral("not_found");
        if (error) *error = QStringLiteral("no message %1 in this project's inbox")
                                .arg(messageId);
        return false;
    }
    if (out) *out = messageFromRow(q);
    if (code) code->clear();
    return true;
}

bool RoadmapStore::inboxFor(qint64 projectId, bool includeAcked, int limit,
                            int offset, QVector<Message> *out, int *unackedOut,
                            QString *error) const {
    if (out) out->clear();

    if (unackedOut) {
        const auto unacked = countInbox(m_db, projectId, kMailWaiting, error);
        if (!unacked)
            return false;
        *unackedOut = *unacked;
    }
    if (!out)
        return true;

    QString sql = messageSelect(m_db);
    if (!includeAcked)
        sql += QStringLiteral(" AND ") + kMailWaiting;
    sql += QStringLiteral(" ORDER BY m.message_id DESC");
    if (limit > 0)
        sql += QStringLiteral(" LIMIT %1 OFFSET %2").arg(limit).arg(qMax(0, offset));

    QSqlQuery q(m_db);
    q.prepare(sql);
    q.addBindValue(projectId);
    if (!q.exec()) {
        if (error) *error = lastErr(q);
        return false;
    }
    while (q.next())
        out->append(messageFromRow(q));
    if (!rowsEnded(q, error))
        return false;
    return true;
}

bool RoadmapStore::outboxFor(qint64 projectId, qint64 toProjectId, int limit,
                             int offset, QVector<SentMessage> *out,
                             int *unackedOut, QString *error) const {
    if (out) out->clear();
    const QString recipient =
        toProjectId > 0 ? QStringLiteral(" AND m.to_project_id = ?") : QString();
    const auto bindScope = [&](QSqlQuery &q) {
        q.addBindValue(projectId);
        if (toProjectId > 0)
            q.addBindValue(toProjectId);
    };

    if (unackedOut) {
        QSqlQuery q(m_db);
        q.prepare(QStringLiteral("SELECT COUNT(*) FROM message m") + timingJoin(m_db)
                  + QStringLiteral("WHERE m.from_project_id = ? AND ") + kMailOpen
                  + recipient);
        bindScope(q);
        if (!q.exec() || !q.next()) {
            if (error) *error = lastErr(q);
            return false;
        }
        *unackedOut = q.value(0).toInt();
    }
    if (!out)
        return true;

    // substr() on a TEXT value counts characters, so it never splits one.
    QString sql = QStringLiteral(
        "SELECT m.message_id, p.export_slug, m.created_at, substr(m.body, 1, %1), "
        "m.acked_at, t.snoozed_until, t.expires_at FROM message m "
        "JOIN project p ON p.project_id = m.to_project_id").arg(kMailPreviewChars)
        + timingJoin(m_db) + QStringLiteral("WHERE m.from_project_id = ?")
        + recipient + QStringLiteral(" ORDER BY m.message_id DESC");
    if (limit > 0)
        sql += QStringLiteral(" LIMIT %1 OFFSET %2").arg(limit).arg(qMax(0, offset));

    QSqlQuery q(m_db);
    q.prepare(sql);
    bindScope(q);
    if (!q.exec()) {
        if (error) *error = lastErr(q);
        return false;
    }
    while (q.next()) {
        SentMessage m;
        m.id        = q.value(0).toLongLong();
        m.toSlug    = q.value(1).toString();
        m.createdAt = q.value(2).toString();
        m.preview   = q.value(3).toString();
        m.ackedAt   = q.value(4).toString();
        m.snoozedUntil = q.value(5).toString();
        m.expiresAt    = q.value(6).toString();
        out->append(m);
    }
    if (!rowsEnded(q, error))
        return false;
    return true;
}

namespace {

// Whether message `messageId` in this project's inbox is acked; nullopt with
// *code when it cannot be read. Scoped to the caller's own inbox in the SELECT
// rather than checked afterwards: a message addressed to another project
// answers `not_found`, the same code an absent id gets, so a probe cannot use
// the refusal to learn that an id exists (§ 2.3).
std::optional<bool> isAcked(const QSqlDatabase &db, qint64 projectId,
                            qint64 messageId, QString *code, QString *error) {
    QSqlQuery q(db);
    q.prepare(QStringLiteral(
        "SELECT acked_at FROM message WHERE message_id = ? AND to_project_id = ?"));
    q.addBindValue(messageId);
    q.addBindValue(projectId);
    if (!q.exec()) {
        if (error) *error = lastErr(q);
        if (code)  *code  = QStringLiteral("io_error");
        return std::nullopt;
    }
    if (!q.next()) {
        if (code)  *code  = QStringLiteral("not_found");
        if (error) *error = QStringLiteral("no message %1 in this project's inbox")
                                .arg(messageId);
        return std::nullopt;
    }
    return !q.value(0).isNull();
}

}  // namespace

bool RoadmapStore::snoozeMessage(qint64 projectId, qint64 messageId,
                                 const QString &until, bool *alreadyAcked,
                                 QString *code, QString *error) {
    if (alreadyAcked) *alreadyAcked = false;
    const auto ioFail = [code] {
        if (code) *code = QStringLiteral("io_error");
        return false;
    };

    ImmediateTx tx(m_db, m_inTransaction);
    if (!tx.begin(error))
        return ioFail();
    const auto acked = isAcked(m_db, projectId, messageId, code, error);
    if (!acked)
        return false;
    if (*acked) {
        if (alreadyAcked) *alreadyAcked = true;
        if (code) code->clear();
        return true;
    }

    if (!exec(m_db, QString::fromLatin1(kMessageTimingDdl), error))
        return ioFail();
    QSqlQuery q(m_db);
    q.prepare(QStringLiteral(
        "INSERT INTO message_timing (message_id, snoozed_until) VALUES (?,?) "
        "ON CONFLICT(message_id) DO UPDATE SET snoozed_until = excluded.snoozed_until"));
    q.addBindValue(messageId);
    q.addBindValue(until);
    if (!q.exec()) {
        if (error) *error = lastErr(q);
        return ioFail();
    }
    if (!tx.commit(error))
        return ioFail();
    if (code) code->clear();
    return true;
}

std::optional<int> RoadmapStore::snoozedCount(qint64 projectId, QString *error) const {
    return countInbox(m_db, projectId, kMailOpen + QStringLiteral(" AND ") + kMailSnoozed,
                      error);
}

bool RoadmapStore::ackMessage(qint64 projectId, qint64 messageId,
                              const QString &ackedAt, bool *alreadyAcked,
                              QString *code, QString *error) {
    if (alreadyAcked) *alreadyAcked = false;

    ImmediateTx tx(m_db, m_inTransaction);   // ANTS-5499
    if (!tx.begin(error)) {
        if (code) *code = QStringLiteral("io_error");
        return false;
    }

    const auto acked = isAcked(m_db, projectId, messageId, code, error);
    if (!acked)
        return false;
    if (*acked) {
        // Idempotent: the FIRST ack is the fact, so the stamp is left alone.
        // Nothing was written, so the destructor's rollback ends the read.
        if (alreadyAcked) *alreadyAcked = true;
        if (code) code->clear();
        return true;
    }

    QSqlQuery u(m_db);
    u.prepare(QStringLiteral(
        "UPDATE message SET acked_at = ? WHERE message_id = ?"));
    u.addBindValue(ackedAt);
    u.addBindValue(messageId);
    if (!u.exec()) {
        if (error) *error = lastErr(u);
        if (code)  *code  = QStringLiteral("io_error");
        return false;
    }
    if (!tx.commit(error)) {
        if (code) *code = QStringLiteral("io_error");
        return false;
    }
    if (code) code->clear();
    return true;
}

bool RoadmapStore::mailSummaryFor(qint64 projectId, int *unackedOut,
                                  QStringList *senders, QString *error) const {
    if (unackedOut) *unackedOut = 0;
    if (senders) senders->clear();

    const auto unacked = countInbox(m_db, projectId, kMailWaiting, error);
    if (!unacked)
        return false;
    if (unackedOut) *unackedOut = *unacked;
    if (!senders)
        return true;

    QSqlQuery s(m_db);
    s.prepare(QStringLiteral(
        "SELECT DISTINCT p.export_slug FROM message m "
        "JOIN project p ON p.project_id = m.from_project_id")
        + timingJoin(m_db) + QStringLiteral("WHERE m.to_project_id = ? AND ")
        + kMailWaiting + QStringLiteral(" ORDER BY p.export_slug"));
    s.addBindValue(projectId);
    if (!s.exec()) {
        if (error) *error = lastErr(s);
        return false;
    }
    while (s.next())
        senders->append(s.value(0).toString());
    if (!rowsEnded(s, error))
        return false;
    return true;
}

int RoadmapStore::pruneAckedMail(qint64 projectId, const QString &cutoff,
                                 QString *error) {
    // `acked_at IS NOT NULL` is what spares unacked mail at ANY age: an age
    // filter alone would delete a message nobody has read, which is exactly
    // when it still matters. The one unacked row that goes is one its sender
    // gave an end date, that long past and never snoozed (§ 2.8). Scoped to the
    // calling project's own INBOX — scoped to from_project_id it would prune
    // rows in other projects' inboxes and never its own (§ 2.6).
    QSqlQuery q(m_db);
    q.prepare(QStringLiteral(
        "DELETE FROM message WHERE to_project_id = ? "
        "AND ((acked_at IS NOT NULL AND acked_at < ?) "
        "OR (acked_at IS NULL AND message_id IN (SELECT message_id FROM ")
        + timingSource(m_db)
        + QStringLiteral(" WHERE snoozed_until IS NULL AND expires_at < ?)))"));
    q.addBindValue(projectId);
    q.addBindValue(cutoff);
    q.addBindValue(cutoff);
    if (!q.exec()) {
        if (error) *error = lastErr(q);
        return -1;
    }
    return q.numRowsAffected();
}

bool RoadmapStore::unfileItem(qint64 itemPk, QString *error) {
    QSqlQuery q(m_db);
    q.prepare(QStringLiteral(
        "DELETE FROM element WHERE kind = 'item' AND item_pk = ?"));
    q.addBindValue(itemPk);
    if (!q.exec()) {
        if (error)
            *error = lastErr(q);
        return false;
    }
    return true;
}

bool RoadmapStore::shiftElements(qint64 sectionId, int fromPosition, int by,
                                 QString *error) {
    if (by < 1) {
        if (error)
            *error = QStringLiteral("shiftElements() needs by >= 1, got %1").arg(by);
        return false;
    }
    QSqlQuery sel(m_db);
    sel.prepare(QStringLiteral(
        "SELECT element_id FROM element WHERE section_id = ? AND position >= ? "
        "ORDER BY position DESC"));
    sel.addBindValue(sectionId);
    sel.addBindValue(fromPosition);
    if (!sel.exec()) {
        if (error)
            *error = lastErr(sel);
        return false;
    }
    QVector<qint64> ids;
    while (sel.next())
        ids << sel.value(0).toLongLong();
    if (!rowsEnded(sel, error))
        return false;

    QSqlQuery q(m_db);
    q.prepare(QStringLiteral(
        "UPDATE element SET position = position + ? WHERE element_id = ?"));
    for (const qint64 id : std::as_const(ids)) {
        q.addBindValue(by);
        q.addBindValue(id);
        if (!q.exec()) {
            if (error)
                *error = lastErr(q);
            return false;
        }
    }
    return true;
}

// ANTS-5287 (ANTS-3765 § 2.4) — the cascade, in kItemChildren's foreign-key
// order: a child left behind makes the item's DELETE fail the constraint and
// the caller's transaction roll back.
bool RoadmapStore::deleteItem(qint64 itemPk, QString *error) {
    QStringList steps;
    for (const ItemChild &c : kItemChildren)
        steps.append(deleteFrom(c.table, QString::fromLatin1(c.byItem)));
    steps.append(QStringLiteral("DELETE FROM item WHERE item_pk = ?"));
    for (const QString &text : std::as_const(steps)) {
        QSqlQuery q(m_db);
        q.prepare(text);
        for (qsizetype i = 0, n = text.count(QLatin1Char('?')); i < n; ++i)
            q.addBindValue(itemPk);
        if (!q.exec()) {
            if (error)
                *error = lastErr(q);
            return false;
        }
    }
    m_historyTotal.reset();   // ANTS-6649 row 154 — its history rows are gone
    return true;
}

// ANTS-5287 — a relationship names an item by pk from its own project, or by
// (dst_project = the item's project's export_slug, dst_id_fold) from another.
// Of kItemChildren, relationship, citation and feedback_ref make an item
// referenced; element and history are its own rows, so they do not.
std::optional<bool> RoadmapStore::itemIsReferenced(qint64 itemPk, QString *error) {
    const QString sql = QStringLiteral(
        "SELECT EXISTS(SELECT 1 FROM relationship WHERE src_pk = ? OR dst_pk = ?)"
        " OR EXISTS(SELECT 1 FROM relationship r JOIN item i ON i.item_pk = ?"
        "           JOIN project p ON p.project_id = i.project_id"
        "           WHERE r.dst_project = p.export_slug AND r.dst_id_fold = i.id_fold)"
        " OR EXISTS(SELECT 1 FROM citation WHERE item_pk = ?)"
        " OR EXISTS(SELECT 1 FROM feedback_ref WHERE item_pk = ?)");
    QSqlQuery q(m_db);
    q.prepare(sql);
    for (qsizetype i = 0, n = sql.count(QLatin1Char('?')); i < n; ++i)
        q.addBindValue(itemPk);
    if (!q.exec() || !q.next()) {
        if (error)
            *error = lastErr(q);
        return std::nullopt;
    }
    return q.value(0).toBool();
}

bool RoadmapStore::clearSectionElements(qint64 sectionId, QString *error) {
    // Per SECTION, never per project: the signature is the contract. A
    // project-wide delete would take out the narration and table rows of
    // sections the plan no longer carries, which nothing re-inserts.
    QSqlQuery q(m_db);
    q.prepare(QStringLiteral("DELETE FROM element WHERE section_id = ?"));
    q.addBindValue(sectionId);
    if (!q.exec()) {
        if (error)
            *error = lastErr(q);
        return false;
    }
    return true;
}

bool RoadmapStore::deleteSection(qint64 sectionId, QString *error) {
    QSqlQuery q(m_db);
    q.prepare(QStringLiteral(
        "SELECT (SELECT count(*) FROM element WHERE section_id = ? AND kind = 'item'),"
        "       (SELECT count(*) FROM section WHERE parent_id = ?)"));
    q.addBindValue(sectionId);
    q.addBindValue(sectionId);
    if (!q.exec() || !q.next()) {
        if (error)
            *error = lastErr(q);
        return false;
    }
    if (q.value(0).toLongLong() > 0 || q.value(1).toLongLong() > 0) {
        if (error)
            *error = QStringLiteral("section %1 still files an item or parents a "
                                    "section").arg(sectionId);
        return false;
    }
    // ANTS-6649 row 155 — ended before the write, so an autocommit call
    // does not hold a read snapshot that SQLite refuses to upgrade (ANTS-5499).
    q.finish();
    if (!clearSectionElements(sectionId, error))
        return false;
    QSqlQuery d(m_db);
    d.prepare(QStringLiteral("DELETE FROM section WHERE section_id = ?"));
    d.addBindValue(sectionId);
    if (!d.exec()) {
        if (error)
            *error = lastErr(d);
        return false;
    }
    return true;
}

bool RoadmapStore::setLegend(qint64 projectId, const QJsonObject &legend,
                             QString *error) {
    const QString stored = canonicalJson(legend);
    if (stored.isEmpty()) {
        if (error)
            *error = QStringLiteral("legend cannot be canonicalised");
        return false;
    }
    QSqlQuery q(m_db);
    q.prepare(QStringLiteral("UPDATE project SET legend = ? WHERE project_id = ?"));
    q.addBindValue(stored);
    q.addBindValue(projectId);
    return execOneRow(q, QStringLiteral("no project %1").arg(projectId), error);
}

// ANTS-3815 § 2.4 / INV-7. Two refusals: execOneRow()'s missing row (the
// ANTS-3767 failure mode one column along), and the DDL's CHECK, which SQLite
// raises for a format outside § 2.1's set.
bool RoadmapStore::setProjectSourceFormat(qint64 projectId, const QString &format,
                                          QString *error) {
    QSqlQuery q(m_db);
    q.prepare(QStringLiteral("UPDATE project SET source_format = ? WHERE project_id = ?"));
    q.addBindValue(format);
    q.addBindValue(projectId);
    return execOneRow(
        q, QStringLiteral("no project row %1 to record a source format on").arg(projectId),
        error);
}

bool RoadmapStore::setProjectRoot(qint64 projectId, const QString &canonicalRoot,
                                  QString *error) {
    QSqlQuery q(m_db);
    q.prepare(QStringLiteral("UPDATE project SET root = ? WHERE project_id = ?"));
    q.addBindValue(canonicalRoot);
    q.addBindValue(projectId);
    return execOneRow(q, QStringLiteral("no project row %1 to re-root").arg(projectId),
                      error);
}

bool RoadmapStore::setProjectIdentity(qint64 projectId, const QString &exportSlug,
                                      const QString &name, QString *error) {
    // ANTS-7888 § 2.3 — the slug never changes without its alias.
    ImmediateTx tx(m_db, m_inTransaction);
    if (!tx.begin(error))
        return false;
    QSqlQuery cur(m_db);
    cur.prepare(QStringLiteral("SELECT export_slug FROM project WHERE project_id = ?"));
    cur.addBindValue(projectId);
    if (!cur.exec()) {
        if (error) *error = lastErr(cur);
        return false;
    }
    if (!cur.next()) {
        if (error) *error = QStringLiteral("no project row %1 to rename").arg(projectId);
        return false;
    }
    const QString oldSlug = cur.value(0).toString();

    // § 2.2 — another project's alias is still that project's name.
    QSqlQuery held(m_db);
    held.prepare(QStringLiteral(
        "SELECT 1 FROM project_alias WHERE alias = ? AND project_id <> ?"));
    held.addBindValue(exportSlug);
    held.addBindValue(projectId);
    if (!held.exec()) {
        if (error) *error = lastErr(held);
        return false;
    }
    if (held.next()) {
        if (error)
            *error = QStringLiteral("export_slug \"%1\" is an earlier name of another "
                                    "project").arg(exportSlug);
        return false;
    }

    // Step 1 — taking back an old name drops its alias.
    QSqlQuery drop(m_db);
    drop.prepare(QStringLiteral(
        "DELETE FROM project_alias WHERE alias = ? AND project_id = ?"));
    drop.addBindValue(exportSlug);
    drop.addBindValue(projectId);
    if (!drop.exec()) {
        if (error) *error = lastErr(drop);
        return false;
    }
    // Step 2.
    QSqlQuery q(m_db);
    q.prepare(QStringLiteral(
        "UPDATE project SET export_slug = ?, name = ? WHERE project_id = ?"));
    q.addBindValue(exportSlug);
    q.addBindValue(name);
    q.addBindValue(projectId);
    if (!execOneRow(q, QStringLiteral("no project row %1 to rename").arg(projectId),
                    error))
        return false;
    // Step 3 — the old slug becomes an alias. Keyed on project_id, so a chain
    // of renames needs no walking.
    if (oldSlug != exportSlug) {
        QSqlQuery ins(m_db);
        ins.prepare(QStringLiteral(
            "INSERT INTO project_alias (alias, project_id) VALUES (?, ?)"));
        ins.addBindValue(oldSlug);
        ins.addBindValue(projectId);
        if (!ins.exec()) {
            if (error) *error = lastErr(ins);
            return false;
        }
    }
    // Step 4 — ANTS-7889: other projects' links name their target by slug
    // text, so move every link naming one of this project's earlier names to
    // the new one. A link the move would duplicate already exists under the
    // new name, so its old-name copy is dropped rather than left unresolved.
    QSqlQuery move(m_db);
    move.prepare(QStringLiteral(
        "UPDATE OR IGNORE relationship SET dst_project = ? WHERE dst_project IN "
        "(SELECT alias FROM project_alias WHERE project_id = ?)"));
    move.addBindValue(exportSlug);
    move.addBindValue(projectId);
    if (!move.exec()) {
        if (error) *error = lastErr(move);
        return false;
    }
    QSqlQuery dupes(m_db);
    dupes.prepare(QStringLiteral(
        "DELETE FROM relationship WHERE dst_project IN "
        "(SELECT alias FROM project_alias WHERE project_id = ?)"));
    dupes.addBindValue(projectId);
    if (!dupes.exec()) {
        if (error) *error = lastErr(dupes);
        return false;
    }
    return tx.commit(error);
}

bool RoadmapStore::reassignItemId(qint64 itemPk, const QString &newId, QString *error) {
    if (newId.isEmpty()) {
        if (error)
            *error = QStringLiteral("reassignItemId: empty id");
        return false;
    }
    if (!storableId(newId, error))
        return false;
    QSqlQuery q(m_db);
    q.prepare(QStringLiteral("UPDATE item SET id = ? WHERE item_pk = ?"));
    q.addBindValue(newId);
    q.addBindValue(itemPk);
    if (!execOneRow(q, QStringLiteral("no item %1").arg(itemPk), error))
        return false;
    m_writtenItems.insert(itemPk);   // ANTS-4628
    return true;
}

std::optional<bool> RoadmapStore::markIdParsed(qint64 itemPk, QString *error) {
    QSqlQuery cur(m_db);
    cur.prepare(QStringLiteral(
        "SELECT provenance FROM item WHERE item_pk = ? AND id_origin = 'synthesised'"));
    cur.addBindValue(itemPk);
    if (!cur.exec()) {
        if (error)
            *error = lastErr(cur);
        return std::nullopt;
    }
    if (!cur.next())
        return false;   // not synthesised, or no such row: nothing to mark
    const QString provenance = cur.value(0).toString();
    // ANTS-6649 row 155 — ended before the write, so an autocommit call
    // does not hold a read snapshot that SQLite refuses to upgrade (ANTS-5499).
    cur.finish();

    QSqlQuery q(m_db);
    q.prepare(QStringLiteral("UPDATE item SET id_origin = 'parsed', provenance = ? "
                             "WHERE item_pk = ? AND id_origin = 'synthesised'"));
    q.addBindValue(provenanceWith(provenance, QStringLiteral("id"),
                                  QStringLiteral("asserted")));
    q.addBindValue(itemPk);
    if (!q.exec()) {
        if (error)
            *error = lastErr(q);
        return std::nullopt;
    }
    if (q.numRowsAffected() != 1)
        return false;
    m_writtenItems.insert(itemPk);   // ANTS-4628
    return true;
}

bool RoadmapStore::raiseIdHighWater(qint64 projectId, const QString &prefix,
                                    qint64 highWater, QString *error) {
    // Upward only, expressed in the UPSERT rather than in a read-then-write:
    // two migrations racing on one store must not be able to lower a counter
    // between the read and the write, and MAX() in the conflict clause makes a
    // value at or below the stored one a no-op rather than an error.
    QSqlQuery q(m_db);
    q.prepare(QStringLiteral(
        "INSERT INTO id_prefix (project_id, prefix, high_water) VALUES (?,?,?) "
        "ON CONFLICT (project_id, prefix) DO UPDATE SET "
        "high_water = MAX(high_water, excluded.high_water)"));
    q.addBindValue(projectId);
    q.addBindValue(prefix);
    q.addBindValue(highWater);
    if (!q.exec()) {
        if (error)
            *error = lastErr(q);
        return false;
    }
    return true;
}

bool RoadmapStore::clearItemField(qint64 itemPk, const QString &field,
                                  const QString &provenance, QString *error) {
    // A NOT NULL column — status, headline, or one of the three JSON ones —
    // refuses this, and that refusal is the engine's rather than a second
    // allowlist here: there is exactly one statement of which columns may hold
    // NULL, and it is the DDL.
    return writeItemColumn(itemPk, field, std::nullopt, provenance, error);
}

RoadmapParse::Priority RoadmapStore::priorityOf(const ItemWrite &w) {
    if (!w.priority)
        return {};
    return {*w.priority, w.extras.value(QLatin1String(kPriorityReasonKey)).toString()};
}

void RoadmapStore::setPriorityOf(ItemWrite &w, const RoadmapParse::Priority &p) {
    const QLatin1String key(kPriorityReasonKey);
    w.priority = p.band > 0 ? std::optional<int>(p.band) : std::nullopt;
    w.extras.remove(key);
    if (p.band > 0 && !p.reason.isEmpty())
        w.extras.insert(key, p.reason);
}

bool RoadmapStore::setItemPriority(qint64 itemPk, const RoadmapParse::Priority &p,
                                   const QString &provenance, QString *error) {
    auto item = readItem(itemPk, error);
    if (!item) {
        if (error && error->isEmpty())
            *error = QStringLiteral("no such item %1").arg(itemPk);
        return false;
    }
    const QJsonObject before = item->extras;
    setPriorityOf(*item, p);
    const QString column = QStringLiteral("priority");
    const bool wrote = p.band > 0
        ? setItemField(itemPk, column, QString::number(p.band), provenance, error)
        : clearItemField(itemPk, column, provenance, error);
    if (!wrote || item->extras == before)
        return wrote;
    return setItemField(itemPk, QStringLiteral("extras"), canonicalJson(item->extras),
                        provenance, error);
}

// --- ANTS-3765 § 2.4 — readers -----------------------------------------------

std::optional<qint64> RoadmapStore::findItem(qint64 projectId, const QString &id,
                                             QString *error) const {
    // lower() and not QString::toLower(): id_fold is a GENERATED column over
    // SQLite's own ASCII-only lower(), and folding the probe in Qt — which is
    // Unicode-aware — would miss a row the column holds.
    QSqlQuery q(const_cast<QSqlDatabase &>(m_db));
    q.prepare(QStringLiteral(
        "SELECT item_pk FROM item WHERE project_id = ? AND id_fold = lower(?)"));
    q.addBindValue(projectId);
    q.addBindValue(id);
    if (!q.exec()) {
        if (error)
            *error = lastErr(q);
        return std::nullopt;
    }
    if (!q.next())
        return std::nullopt;   // no such item — NOT an error; `error` stays clear
    return q.value(0).toLongLong();
}

namespace {
// The item SELECT list, and the row assembly that reads it back. Shared by the
// point lookup and the batched reader below so the two cannot drift into
// returning different ItemWrites for the same row — which would be invisible
// until something compared them.
//
// LEFT JOIN: an item is unfiled only transiently, inside § 2.6's element
// rebuild, but this reader is what captures a filing BEFORE that delete and an
// INNER JOIN would return nothing for an item read after it.
constexpr const char *kItemColumns =
    "SELECT i.project_id, i.id, i.id_origin, i.status, i.headline, i.layman, "
    "       i.kind, i.source, i.priority, i.visibility, i.milestone, "
    "       i.resolution, i.body, i.created, i.last_modified, i.shipped, "
    "       i.lanes, i.evidence, i.extras, i.provenance, "
    "       e.section_id, e.position, i.item_pk "
    "FROM item i LEFT JOIN element e "
    "  ON e.item_pk = i.item_pk AND e.kind = 'item' ";

RoadmapStore::ItemWrite itemFromRow(const QSqlQuery &q) {
    // ANTS-6049 — most rows hold an empty list or object in these columns;
    // skipping the JSON parse for those is a measurable share of a
    // whole-project read.
    const auto isEmptyJson = [](const QString &json) {
        return json.size() <= 2;   // "", "[]" or "{}"
    };
    const auto strList = [&](const QString &json) {
        QStringList out;
        if (isEmptyJson(json))
            return out;
        for (const auto &v : QJsonDocument::fromJson(json.toUtf8()).array())
            out << v.toString();
        return out;
    };
    const auto object = [&](const QString &json) {
        return isEmptyJson(json) ? QJsonObject()
                                 : QJsonDocument::fromJson(json.toUtf8()).object();
    };

    RoadmapStore::ItemWrite w;
    w.projectId = q.value(0).toLongLong();
    w.id = q.value(1).toString();
    w.idOrigin = q.value(2).toString();
    w.status = q.value(3).toString();
    w.headline = q.value(4).toString();
    w.layman = q.value(5).toString();
    w.kind = q.value(6).toString();
    w.source = q.value(7).toString();
    if (!q.value(8).isNull())
        w.priority = q.value(8).toInt();
    w.visibility = q.value(9).toString();
    w.milestone = q.value(10).toString();
    w.resolution = q.value(11).toString();
    w.body = q.value(12).toString();
    w.created = q.value(13).toString();
    w.lastModified = q.value(14).toString();
    w.shipped = q.value(15).toString();
    w.lanes = strList(q.value(16).toString());
    w.evidence = strList(q.value(17).toString());
    w.extras = object(extrasWithoutColony(q.value(18).toString()));   // ANTS-4908
    w.provenance = object(q.value(19).toString());
    w.sectionId = q.value(20).toLongLong();   // 0 when unfiled
    w.position = q.value(21).toInt();
    return w;
}
} // namespace

qint64 RoadmapStore::allocationFloor(qint64 projectId, const QString &prefix,
                                     QString *error) const {
    qint64 floor = 0;
    QString hwError, mxError;
    if (const auto hw = idHighWater(projectId, prefix, &hwError))
        floor = std::max(floor, *hw);
    if (const auto mx = maxAllocatedId(projectId, prefix, &mxError))
        floor = std::max(floor, *mx);
    if (error && !(hwError + mxError).isEmpty())
        *error = hwError.isEmpty() ? mxError : hwError;
    return floor;
}

std::optional<QMap<QString, qint64>>
RoadmapStore::idHighWaterMark(qint64 projectId, QString *error) const {
    const auto failed = [error](const QString &why) {
        if (error)
            *error = why;
        return std::nullopt;
    };
    // Every prefix the store knows, from two places. A row key, read up to a
    // counter's `#S`...
    QSet<QString> prefixes;
    QSqlQuery q(const_cast<QSqlDatabase &>(m_db));
    q.prepare(QStringLiteral("SELECT prefix FROM id_prefix WHERE project_id = ?"));
    q.addBindValue(projectId);
    if (!q.exec())
        return failed(lastErr(q));
    while (q.next()) {
        const QString key = q.value(0).toString();
        prefixes.insert(key.endsWith(QLatin1String("#S")) ? key.chopped(2) : key);
    }
    if (!rowsEnded(q, error))
        return std::nullopt;
    // ...and an item's id: the text before a final `-` and digits, or `-S` and
    // digits. A prefix with stored ids and no row still gets a pair.
    static const QRegularExpression kIdTail(QStringLiteral("^(.+)-S?[0-9]+$"));
    QSqlQuery ids(const_cast<QSqlDatabase &>(m_db));
    ids.prepare(QStringLiteral("SELECT id FROM item WHERE project_id = ?"));
    ids.addBindValue(projectId);
    if (!ids.exec())
        return failed(lastErr(ids));
    while (ids.next()) {
        const auto m = kIdTail.match(ids.value(0).toString());
        if (m.hasMatch())
            prefixes.insert(m.captured(1));
    }
    if (!rowsEnded(ids, error))
        return std::nullopt;

    QMap<QString, qint64> pairs;
    QString err;
    for (const QString &p : std::as_const(prefixes)) {
        if (!RoadmapParse::isIdPrefix(p))
            continue;   // § 3.5.1: a prefix the grammar refuses gets no pair
        const qint64 floor = allocationFloor(projectId, p, &err);
        if (!err.isEmpty())
            return failed(err);
        pairs.insert(p, floor);
        const auto row = idHighWater(projectId, p + QStringLiteral("#S"), &err);
        if (!err.isEmpty())
            return failed(err);
        const auto synth = maxSynthesisedId(projectId, p, &err);
        if (!err.isEmpty())
            return failed(err);
        if (row || synth)
            pairs.insert(p + QStringLiteral("#S"), std::max(row.value_or(0), synth.value_or(0)));
    }
    return pairs;
}

std::optional<RoadmapStore::ItemWrite> RoadmapStore::readItem(qint64 itemPk,
                                                              QString *error) const {
    QSqlQuery q(const_cast<QSqlDatabase &>(m_db));
    q.prepare(QLatin1String(kItemColumns) + QStringLiteral("WHERE i.item_pk = ?"));
    q.addBindValue(itemPk);
    if (!q.exec()) {
        if (error)
            *error = lastErr(q);
        return std::nullopt;
    }
    if (!q.next())
        return std::nullopt;
    ItemWrite w = itemFromRow(q);
    QHash<qint64, ItemWrite *> byPk{{itemPk, &w}};   // ANTS-4079 § 2.5
    if (!attachAuthoredLinks(const_cast<QSqlDatabase &>(m_db),
                             QStringLiteral("r.src_pk = ?"), itemPk, byPk, error))
        return std::nullopt;
    return w;
}

std::optional<QHash<qint64, RoadmapStore::ItemWrite>>
RoadmapStore::readItems(qint64 projectId, QString *error) const {
    return readItemsWhere(projectId, QString(), error);
}

std::optional<QHash<qint64, RoadmapStore::ItemWrite>>
RoadmapStore::readItemsInSections(qint64 projectId, const QSet<qint64> &sectionIds,
                                  QString *error) const {
    if (sectionIds.isEmpty())
        return QHash<qint64, ItemWrite>{};
    // Section ids are store-issued integers, so they are spliced, not bound:
    // a subtree can outnumber SQLite's bind-parameter limit.
    QStringList ids;
    ids.reserve(sectionIds.size());
    for (const qint64 id : sectionIds)
        ids << QString::number(id);
    return readItemsWhere(projectId,
                          QStringLiteral(" AND e.section_id IN (%1)").arg(ids.join(u',')),
                          error);
}

std::optional<QHash<qint64, RoadmapStore::ItemWrite>>
RoadmapStore::readItemsWhere(qint64 projectId, const QString &andClause,
                             QString *error) const {
    QSqlQuery q(const_cast<QSqlDatabase &>(m_db));
    // ANTS-6049 — every read below walks its rows once, so none keeps Qt's
    // per-row cache: it copied every column of every row a second time.
    q.setForwardOnly(true);
    q.prepare(QLatin1String(kItemColumns) + QStringLiteral("WHERE i.project_id = ?") + andClause);
    q.addBindValue(projectId);
    if (!q.exec()) {
        if (error)
            *error = lastErr(q);
        return std::nullopt;
    }
    QHash<qint64, ItemWrite> out;
    while (q.next())
        out.insert(q.value(22).toLongLong(), itemFromRow(q));
    if (!rowsEnded(q, error))
        return std::nullopt;
    QHash<qint64, ItemWrite *> byPk;   // ANTS-4079 § 2.5
    for (auto it = out.begin(); it != out.end(); ++it)
        byPk.insert(it.key(), &it.value());
    if (!attachAuthoredLinks(const_cast<QSqlDatabase &>(m_db),
                             QStringLiteral("s.project_id = ?"), projectId, byPk, error))
        return std::nullopt;
    return out;
}

std::optional<qint64>
RoadmapStore::countItems(qint64 projectId, QString *error) const {
    QSqlQuery q(const_cast<QSqlDatabase &>(m_db));
    q.prepare(QStringLiteral("SELECT COUNT(*) FROM item WHERE project_id = ?"));
    q.addBindValue(projectId);
    if (!q.exec() || !q.next()) {
        if (error)
            *error = lastErr(q);
        return std::nullopt;
    }
    return q.value(0).toLongLong();
}

std::optional<qint64>
RoadmapStore::projectBodyBytes(qint64 projectId, QString *error) const {
    QSqlQuery q(const_cast<QSqlDatabase &>(m_db));
    // CAST(... AS BLOB) is load-bearing: SQLite's LENGTH() over TEXT counts
    // CHARACTERS and counts BYTES only for a BLOB. See the header for why that
    // distinction, and the separate UTF-16 resident-size one, are called out
    // rather than left to the reader.
    //
    // COALESCE because SUM() over zero rows is NULL, not 0 — an empty project
    // would otherwise return whatever toLongLong() makes of a null QVariant,
    // which is 0 by luck rather than by contract, and indistinguishable from
    // the failure this function reports as nullopt.
    q.prepare(QStringLiteral(
        "SELECT COALESCE(SUM(LENGTH(CAST(body AS BLOB))), 0) "
        "FROM item WHERE project_id = ?"));
    q.addBindValue(projectId);
    if (!q.exec() || !q.next()) {
        if (error)
            *error = lastErr(q);
        return std::nullopt;
    }
    return q.value(0).toLongLong();
}

// ---------------------------------------------------------------- ANTS-4501 --
// The report's aggregate reader. See roadmapstore.h for why this lives on the
// store rather than as raw SQL in the envelope builder.
namespace {

// scope:"all" is std::nullopt, which is one project_id predicate rather than
// two query strings. Written as a fragment + a bind rather than string
// interpolation of the id: the id is trusted here, but a reader should not have
// to establish that, and the two forms cost the same.
QString projectScopeClause(const std::optional<qint64> &projectId) {
    return projectId ? QStringLiteral(" AND project_id = ?") : QString();
}

void bindProjectScope(QSqlQuery &q, const std::optional<qint64> &projectId) {
    if (projectId) q.addBindValue(*projectId);
}

// The open set, spelled as an enumeration and never as `status != 'shipped'`
// (ANTS-4501 § 2.5). The schema's CHECK admits a fifth value, `dropped`, and a
// dropped item is not outstanding work — the two forms disagree about it, and
// no corpus with zero dropped rows can tell them apart. ANTS-6907 — the open
// rows of RoadmapParse::kStatuses; their words are constants, never input.
const QString &openStatusIn() {
    static const QString clause = [] {
        QStringList words;
        for (const auto &st : RoadmapParse::kStatuses)
            if (st.open) words << QStringLiteral("'%1'").arg(QLatin1String(st.word));
        return QStringLiteral(" AND status IN (%1)").arg(words.join(u','));
    }();
    return clause;
}

}  // namespace

std::optional<RoadmapStore::ReportCounts>
RoadmapStore::reportCounts(std::optional<qint64> projectId, QString *error) const {
    ReportCounts out;
    QSqlQuery q(const_cast<QSqlDatabase &>(m_db));

    // Pass 1 — status tally. `1=1` so the scope fragment can start with AND on
    // every branch; the alternative is assembling the WHERE keyword
    // conditionally, which is where this shape usually goes wrong.
    q.prepare(QStringLiteral("SELECT status, COUNT(*) FROM item WHERE 1=1%1 "
                             "GROUP BY status").arg(projectScopeClause(projectId)));
    bindProjectScope(q, projectId);
    if (!q.exec()) { if (error) *error = lastErr(q); return std::nullopt; }
    while (q.next()) {
        const int n = q.value(1).toInt();
        out.byStatus.insert(q.value(0).toString(), n);
        out.items += n;                 // totals.items is the sum of by_status
    }
    if (!rowsEnded(q, error))
        return std::nullopt;

    // Pass 2 — kind tally. ANTS-5406: a kind the import DEFAULTED is not one
    // anybody chose (a `#### Pass` roadmap has no Kind slot, so every item of
    // one defaults), and counting it under `implement` reports a choice. It is
    // counted apart instead. Provenance is parsed here, not with json_extract(),
    // for the no-build-flags reason the item-ref read below gives.
    q.prepare(QStringLiteral("SELECT kind, provenance, COUNT(*) FROM item WHERE 1=1%1 "
                             "GROUP BY kind, provenance").arg(projectScopeClause(projectId)));
    bindProjectScope(q, projectId);
    if (!q.exec()) { if (error) *error = lastErr(q); return std::nullopt; }
    while (q.next()) {
        const int n = q.value(2).toInt();
        const bool defaulted =
            QJsonDocument::fromJson(q.value(1).toString().toUtf8())
                .object().value(QStringLiteral("kind")).toString()
            == QLatin1String("defaulted");
        if (defaulted)
            out.kindNotRecorded += n;
        else
            out.byKind[q.value(0).toString()] += n;
    }
    if (!rowsEnded(q, error))
        return std::nullopt;

    // Pass 3 — coverage. INV-1: every bucketed figure ships beside the count of
    // rows that could NOT be bucketed, so a caller can never read a figure
    // computed over dated rows as a total. `shipped_*` counts only rows whose
    // status is actually shipped — an undated PLANNED row is not a missing
    // closure and must not inflate the gap.
    q.prepare(QStringLiteral(
        "SELECT "
        " SUM(CASE WHEN status='shipped' AND shipped IS NOT NULL THEN 1 ELSE 0 END), "
        " SUM(CASE WHEN status='shipped' AND shipped IS     NULL THEN 1 ELSE 0 END), "
        " SUM(CASE WHEN created IS NOT NULL THEN 1 ELSE 0 END), "
        " SUM(CASE WHEN created IS     NULL THEN 1 ELSE 0 END) "
        "FROM item WHERE 1=1%1").arg(projectScopeClause(projectId)));
    bindProjectScope(q, projectId);
    if (!q.exec() || !q.next()) { if (error) *error = lastErr(q); return std::nullopt; }
    out.shippedDated   = q.value(0).toInt();
    out.shippedUndated = q.value(1).toInt();
    out.createdDated   = q.value(2).toInt();
    out.createdUndated = q.value(3).toInt();
    return out;
}

std::optional<RoadmapStore::WindowCounts>
RoadmapStore::countInWindow(std::optional<qint64> projectId, const QDate &from,
                            const QDate &untilExclusive, QString *error) const {
    // Half-open [from, untilExclusive) — INV-8. The columns are YYYY-MM-DD TEXT
    // and that format sorts lexicographically as it does chronologically, so a
    // string comparison IS a date comparison here; no julianday() needed, and
    // the CHECK constraint is what guarantees the format.
    const QString lo = from.toString(QStringLiteral("yyyy-MM-dd"));
    const QString hi = untilExclusive.toString(QStringLiteral("yyyy-MM-dd"));

    WindowCounts out;
    QSqlQuery q(const_cast<QSqlDatabase &>(m_db));
    q.prepare(QStringLiteral(
        "SELECT "
        " SUM(CASE WHEN shipped IS NOT NULL AND shipped >= ? AND shipped < ? "
        "          THEN 1 ELSE 0 END), "
        " SUM(CASE WHEN created IS NOT NULL AND created >= ? AND created < ? "
        "          THEN 1 ELSE 0 END) "
        "FROM item WHERE 1=1%1").arg(projectScopeClause(projectId)));
    q.addBindValue(lo); q.addBindValue(hi);
    q.addBindValue(lo); q.addBindValue(hi);
    bindProjectScope(q, projectId);
    if (!q.exec() || !q.next()) { if (error) *error = lastErr(q); return std::nullopt; }
    out.closed = q.value(0).toInt();
    out.added  = q.value(1).toInt();
    return out;
}

std::optional<QStringList>
RoadmapStore::idsShippedInWindow(std::optional<qint64> projectId, const QDate &from,
                                 const QDate &untilExclusive, QString *error) const {
    // Same half-open window and the same lexicographic-is-chronological
    // argument countInWindow relies on: the column is YYYY-MM-DD TEXT under a
    // CHECK constraint, so a string comparison IS a date comparison.
    const QString lo = from.toString(QStringLiteral("yyyy-MM-dd"));
    const QString hi = untilExclusive.toString(QStringLiteral("yyyy-MM-dd"));

    QStringList out;
    QSqlQuery q(const_cast<QSqlDatabase &>(m_db));
    q.prepare(QStringLiteral(
        "SELECT id FROM item "
        "WHERE shipped IS NOT NULL AND shipped >= ? AND shipped < ?%1 "
        "ORDER BY shipped, id").arg(projectScopeClause(projectId)));
    q.addBindValue(lo); q.addBindValue(hi);
    bindProjectScope(q, projectId);
    if (!q.exec()) { if (error) *error = lastErr(q); return std::nullopt; }
    while (q.next()) out.append(q.value(0).toString());
    if (!rowsEnded(q, error))
        return std::nullopt;
    return out;
}

namespace {

// Median without loading the population. Two queries: count, then the middle
// row by LIMIT/OFFSET. O(1) memory rather than O(n) — ANTS-4501 § 4 makes that
// the rule for the backfill and the same discipline is free here.
//
// `dayExpr` is a SQL expression yielding a day count; `whereExtra` narrows the
// population. Both are internal literals, never caller text.
std::optional<RoadmapStore::DaySpread>
itemDaySpread(const QSqlDatabase &db, const std::optional<qint64> &projectId,
              const QString &dayExpr, const QVariantList &dayExprBinds,
              const QString &whereExtra, bool wantOldestAndOver90, QString *error) {
    RoadmapStore::DaySpread out;
    QSqlQuery q(const_cast<QSqlDatabase &>(db));
    const QString base  = QStringLiteral("FROM item WHERE 1=1%1%2")
                              .arg(whereExtra, projectScopeClause(projectId));

    // `dayExprBinds` belong to dayExpr, which appears in the SELECT list — so
    // they are bound ONLY by the queries that carry it, and `nDayExpr` says how
    // many times. Binding them on the COUNT query, which has no placeholder,
    // is a parameter-count mismatch that makes every call return nullopt: the
    // defect this helper shipped with, and it failed uniformly rather than on
    // an edge case, which is what made it cheap to find.
    auto bindFor = [&](int nDayExpr) {
        for (int i = 0; i < nDayExpr; ++i)
            for (const QVariant &v : dayExprBinds) q.addBindValue(v);
        if (projectId) q.addBindValue(*projectId);
    };

    q.prepare(QStringLiteral("SELECT COUNT(*) %1").arg(base));
    bindFor(0);
    if (!q.exec() || !q.next()) { if (error) *error = lastErr(q); return std::nullopt; }
    out.sample = q.value(0).toInt();
    if (out.sample == 0)
        return out;              // -1 medians stand: no sample, not zero days

    // Lower median on an even sample. Stated rather than left to the reader:
    // interpolating between two integers would report a half-day nobody can
    // point at a row for.
    const int offset = (out.sample - 1) / 2;
    q.prepare(QStringLiteral("SELECT %1 AS d %2 ORDER BY d LIMIT 1 OFFSET %3")
                  .arg(dayExpr, base, QString::number(offset)));
    bindFor(1);
    if (!q.exec() || !q.next()) { if (error) *error = lastErr(q); return std::nullopt; }
    out.medianDays = q.value(0).toInt();

    if (wantOldestAndOver90) {
        // dayExpr twice — MAX() and the >90 CASE — so its binds go in twice.
        q.prepare(QStringLiteral(
            "SELECT MAX(%1), SUM(CASE WHEN %2 > 90 THEN 1 ELSE 0 END) %3")
                      .arg(dayExpr, dayExpr, base));
        bindFor(2);
        if (!q.exec() || !q.next()) { if (error) *error = lastErr(q); return std::nullopt; }
        out.oldestDays = q.value(0).toInt();
        out.over90     = q.value(1).toInt();
    }
    return out;
}

}  // namespace

std::optional<RoadmapStore::DaySpread>
RoadmapStore::ageOfOpen(std::optional<qint64> projectId, const QDate &today,
                        QString *error) const {
    // julianday() over the two YYYY-MM-DD strings, floored to whole days. The
    // date column is date-only, so there is no time-of-day component to round.
    const QString dayExpr =
        QStringLiteral("CAST(julianday(?) - julianday(created) AS INTEGER)");
    return itemDaySpread(m_db, projectId, dayExpr,
                       {today.toString(QStringLiteral("yyyy-MM-dd"))},
                       QStringLiteral(" AND created IS NOT NULL%1")
                           .arg(openStatusIn()),
                       /*wantOldestAndOver90=*/true, error);
}

std::optional<RoadmapStore::DaySpread>
RoadmapStore::timeToClose(std::optional<qint64> projectId, QString *error) const {
    // BOTH dates known. That population is smaller than the shipped count, and
    // `sample` reporting it rather than the population is INV-9.
    return itemDaySpread(m_db, projectId,
                       QStringLiteral("CAST(julianday(shipped) - julianday(created) "
                                      "AS INTEGER)"),
                       {},
                       QStringLiteral(" AND shipped IS NOT NULL AND created IS NOT NULL"),
                       /*wantOldestAndOver90=*/false, error);
}

// ANTS-4501 § 2.3 — see the header for why `status` and the two NULL flags are
// the columns, and why this is a reader rather than SQL in the verb.
std::optional<QVector<RoadmapStore::DateTarget>>
RoadmapStore::itemsForDateBackfill(qint64 projectId, QString *error) const {
    QSqlQuery q(const_cast<QSqlDatabase &>(m_db));
    q.prepare(QStringLiteral(
        "SELECT item_pk, id, status, created IS NULL, shipped IS NULL "
        "FROM item WHERE project_id = ? ORDER BY item_pk"));
    q.addBindValue(projectId);
    if (!q.exec()) {
        if (error) *error = lastErr(q);
        return std::nullopt;
    }
    QVector<DateTarget> out;
    while (q.next()) {
        DateTarget t;
        t.itemPk        = q.value(0).toLongLong();
        t.id            = q.value(1).toString();
        t.status        = q.value(2).toString();
        t.createdIsNull = q.value(3).toBool();
        t.shippedIsNull = q.value(4).toBool();
        out.push_back(t);
    }
    if (!rowsEnded(q, error))
        return std::nullopt;
    return out;
}

std::optional<QVector<RoadmapStore::ItemRef>>
RoadmapStore::listItems(qint64 projectId, QString *error) const {
    QSqlQuery q(const_cast<QSqlDatabase &>(m_db));
    q.setForwardOnly(true);   // ANTS-6049, see readItems()
    q.prepare(QStringLiteral(
        "SELECT i.item_pk, i.id_fold, i.headline, e.section_id, i.provenance, i.id "
        "FROM item i LEFT JOIN element e "
        "  ON e.item_pk = i.item_pk AND e.kind = 'item' "
        "WHERE i.project_id = ? ORDER BY i.item_pk"));
    q.addBindValue(projectId);
    if (!q.exec()) {
        if (error)
            *error = lastErr(q);
        return std::nullopt;
    }

    QVector<ItemRef> out;
    while (q.next()) {
        ItemRef r;
        r.itemPk = q.value(0).toLongLong();
        r.idFold = q.value(1).toString();
        r.headline = q.value(2).toString();
        r.sectionId = q.value(3).toLongLong();
        // Parsed here rather than with json_extract(): the JSON1 extension is a
        // compile-time option and this schema deliberately depends on no build
        // flags (§ 2.3's dbstat note is the same rule).
        r.idFromMigration =
            QJsonDocument::fromJson(q.value(4).toString().toUtf8())
                .object()
                .value(QStringLiteral("id")).toString() == QLatin1String("migrated");
        r.id = q.value(5).toString();
        out.push_back(r);
    }
    if (!rowsEnded(q, error))
        return std::nullopt;
    return out;
}

std::optional<QStringList> RoadmapStore::listItemBodies(qint64 projectId,
                                                         QString *error) const {
    QSqlQuery q(const_cast<QSqlDatabase &>(m_db));
    q.setForwardOnly(true);
    q.prepare(QStringLiteral(
        "SELECT body FROM item WHERE project_id = ? AND body IS NOT NULL "
        "ORDER BY item_pk"));
    q.addBindValue(projectId);
    if (!q.exec()) {
        if (error)
            *error = lastErr(q);
        return std::nullopt;
    }
    QStringList out;
    while (q.next())
        out.append(q.value(0).toString());
    if (!rowsEnded(q, error))
        return std::nullopt;
    return out;
}

std::optional<qint64> RoadmapStore::findSection(qint64 projectId, const QString &slug,
                                                QString *error) const {
    QSqlQuery q(const_cast<QSqlDatabase &>(m_db));
    q.prepare(QStringLiteral(
        "SELECT section_id FROM section WHERE project_id = ? AND slug = ?"));
    q.addBindValue(projectId);
    q.addBindValue(slug);
    if (!q.exec()) {
        if (error)
            *error = lastErr(q);
        return std::nullopt;
    }
    if (!q.next())
        return std::nullopt;
    return q.value(0).toLongLong();
}

// The column list both section readers select, and the hydration both apply.
// One shape rather than two byte-identical copies: ANTS-3817 added section_id
// to SectionRow, and with the copies in place a field populated in readSection()
// and forgotten in listSections() reads back as 0 — a valid-looking id that
// points at nothing. Mirrors itemFromRow() above.
static const char kSectionColumns[] =
    "SELECT slug, title, level, intro, parent_id, source_path, position, section_id "
    "FROM section ";

namespace {
RoadmapStore::SectionRow sectionFromRow(const QSqlQuery &q) {
    RoadmapStore::SectionRow s;
    s.slug = q.value(0).toString();
    s.title = q.value(1).toString();
    s.level = q.value(2).toInt();
    s.intro = q.value(3).toString();
    if (!q.value(4).isNull())
        s.parentId = q.value(4).toLongLong();
    // ANTS-3782 INV-26 — SQL NULL reads back as nullopt, anything else as the
    // stored string. Tested against a direct SELECT rather than through the
    // writer: a writer compared with its own idea of the value cannot
    // distinguish a stored value from a default.
    if (!q.value(5).isNull())
        s.sourcePath = q.value(5).toString();
    s.position = q.value(6).toInt();
    s.sectionId = q.value(7).toLongLong();
    return s;
}
}  // namespace

std::optional<RoadmapStore::SectionRow> RoadmapStore::readSection(qint64 sectionId,
                                                                  QString *error) const {
    QSqlQuery q(const_cast<QSqlDatabase &>(m_db));
    q.prepare(QLatin1String(kSectionColumns) + QStringLiteral("WHERE section_id = ?"));
    q.addBindValue(sectionId);
    if (!q.exec()) {
        if (error)
            *error = lastErr(q);
        return std::nullopt;
    }
    if (!q.next())
        return std::nullopt;
    return sectionFromRow(q);
}

std::optional<QVector<RoadmapStore::SectionRow>>
RoadmapStore::listSections(qint64 projectId, QString *error) const {
    QSqlQuery q(const_cast<QSqlDatabase &>(m_db));
    q.setForwardOnly(true);   // ANTS-6049, see readItems()
    // ORDER BY section_id, not by position: the ordering this enumeration feeds
    // is sectionOrderLess()'s, applied in C++ for the collation reason its
    // comment gives. A rowid order here is only for determinism between two
    // reads of the same store. listSectionsOrdered() below is the sorted one.
    q.prepare(QLatin1String(kSectionColumns)
              + QStringLiteral("WHERE project_id = ? ORDER BY section_id"));
    q.addBindValue(projectId);
    if (!q.exec()) {
        if (error)
            *error = lastErr(q);
        return std::nullopt;
    }

    QVector<SectionRow> out;
    while (q.next())
        out.push_back(sectionFromRow(q));
    if (!rowsEnded(q, error))
        return std::nullopt;
    return out;
}

// ANTS-3818. A wrapper and not a second query: the sort key is (position, slug)
// and slug ordering must be QString::compare()'s UTF-16 code-unit order, which
// an ORDER BY cannot express — SQLite's BINARY collation is UTF-8 byte order and
// the two disagree on the supplementary-plane characters an emoji heading slug
// reaches.
std::optional<QVector<RoadmapStore::SectionRow>>
RoadmapStore::listSectionsOrdered(qint64 projectId, QString *error) const {
    auto rows = listSections(projectId, error);
    if (!rows)
        return std::nullopt;
    std::sort(rows->begin(), rows->end(), sectionOrderLess);
    return rows;
}

namespace {
// One element row, its five columns starting at `base`. Shared by
// listElements() and listProjectElements() so the two cannot drift.
RoadmapStore::ElementRow elementFromRow(const QSqlQuery &q, int base) {
    RoadmapStore::ElementRow e;
    e.position = q.value(base + 0).toInt();
    e.kind = q.value(base + 1).toString();
    // NULL stays nullopt. The DDL makes payload NULL exactly for kind
    // 'item', and collapsing it to "" here would lose the distinction the
    // export's own emit path depends on.
    if (!q.value(base + 2).isNull())
        e.payload = q.value(base + 2).toString();
    if (!q.value(base + 3).isNull())
        e.itemPk = q.value(base + 3).toLongLong();
    e.itemIdFold = q.value(base + 4).toString();
    return e;
}
}  // namespace

// ANTS-3758 § 2.1. ORDER BY position and not by rowid: unlike listSections(),
// whose order is re-applied in C++ by sectionOrderLess(), element order IS
// position order — UNIQUE (section_id, position) already makes it total, so the
// SQL sort is the contract rather than a determinism aid.
std::optional<QVector<RoadmapStore::ElementRow>>
RoadmapStore::listElements(qint64 sectionId, QString *error) const {
    QSqlQuery q(const_cast<QSqlDatabase &>(m_db));
    q.setForwardOnly(true);
    q.prepare(QStringLiteral(
        "SELECT e.position, e.kind, e.payload, e.item_pk, i.id_fold FROM element e "
        "LEFT JOIN item i ON i.item_pk = e.item_pk "
        "WHERE e.section_id = ? ORDER BY e.position"));
    q.addBindValue(sectionId);
    if (!q.exec()) {
        if (error)
            *error = lastErr(q);
        return std::nullopt;
    }

    QVector<ElementRow> out;
    while (q.next())
        out.push_back(elementFromRow(q, 0));
    if (!rowsEnded(q, error))
        return std::nullopt;
    return out;
}

std::optional<QHash<qint64, QVector<RoadmapStore::ElementRow>>>
RoadmapStore::listProjectElements(qint64 projectId, QString *error) const {
    QSqlQuery q(const_cast<QSqlDatabase &>(m_db));
    q.setForwardOnly(true);
    // Same columns as listElements(), offset by the leading section_id, and the
    // same per-section position order: UNIQUE (section_id, position) makes it
    // total within each key.
    q.prepare(QStringLiteral(
        "SELECT e.section_id, e.position, e.kind, e.payload, e.item_pk, i.id_fold "
        "FROM element e JOIN section s ON s.section_id = e.section_id "
        "LEFT JOIN item i ON i.item_pk = e.item_pk "
        "WHERE s.project_id = ? ORDER BY e.section_id, e.position"));
    q.addBindValue(projectId);
    if (!q.exec()) {
        if (error)
            *error = lastErr(q);
        return std::nullopt;
    }

    QHash<qint64, QVector<ElementRow>> out;
    while (q.next())
        out[q.value(0).toLongLong()].push_back(elementFromRow(q, 1));
    if (!rowsEnded(q, error))
        return std::nullopt;
    return out;
}

namespace {
// The project readers differ only in their WHERE clause, so the row assembly
// lives once. A second copy would be the drift these readers exist to remove,
// one level down. Column order is kProjectColumns'.
const QString kProjectColumns = QStringLiteral(
    "project_id, name, export_slug, legend, root, source_format, deregistered_at");

// ANTS-5366 § 2.3 — the clause every project reader ANDs on, so a deregistered
// row is hidden unless the caller asked for it.
QString visibilityClause(RoadmapStore::Visibility v) {
    return v == RoadmapStore::Visibility::IncludeDeregistered
               ? QString()
               : QStringLiteral(" AND deregistered_at IS NULL");
}

RoadmapStore::ProjectRow projectRowFrom(const QSqlQuery &q) {
    RoadmapStore::ProjectRow p;
    p.projectId = q.value(0).toLongLong();
    p.name = q.value(1).toString();
    p.exportSlug = q.value(2).toString();
    p.legendText = q.value(3).toString();
    p.root = q.value(4).toString();
    p.sourceFormat = q.value(5).toString();
    p.deregisteredAt = q.value(6).toString();
    return p;
}

std::optional<RoadmapStore::ProjectRow> readProjectWhere(const QSqlDatabase &db,
                                                         const QString &column,
                                                         const QVariant &key,
                                                         RoadmapStore::Visibility v,
                                                         QString *error) {
    QSqlQuery q(const_cast<QSqlDatabase &>(db));
    q.prepare(QStringLiteral("SELECT %1 FROM project WHERE %2 = ?%3")
                  .arg(kProjectColumns, column, visibilityClause(v)));
    q.addBindValue(key);
    if (!q.exec()) {
        if (error)
            *error = lastErr(q);
        return std::nullopt;
    }
    if (!q.next())
        return std::nullopt;   // absent row is not an error, per idPrefixFor()
    return projectRowFrom(q);
}
} // namespace

std::optional<RoadmapStore::ProjectRow>
RoadmapStore::readProject(qint64 projectId, QString *error, Visibility visibility) const {
    return readProjectWhere(m_db, QStringLiteral("project_id"), projectId, visibility, error);
}

std::optional<RoadmapStore::ProjectRow>
RoadmapStore::readProjectBySlug(const QString &exportSlug, QString *error,
                                Visibility visibility) const {
    return readProjectWhere(m_db, QStringLiteral("export_slug"), exportSlug, visibility,
                            error);
}

std::optional<RoadmapStore::ProjectRow>
RoadmapStore::readProjectByRoot(const QString &canonicalRoot, QString *error,
                                Visibility visibility) const {
    return readProjectWhere(m_db, QStringLiteral("root"), canonicalRoot, visibility, error);
}

QStringList RoadmapStore::slugCandidates(const QString &wantSlug, QString *error) const {
    constexpr int kMaxCandidates = 5;
    const auto norm = [](QString s) {
        s = s.trimmed().toLower();
        s.replace(QLatin1Char('_'), QLatin1Char('-'));
        s.replace(QLatin1Char(' '), QLatin1Char('-'));
        return s;
    };
    const QString want = norm(wantSlug);
    const QStringList wantWords = want.split(QLatin1Char('-'), Qt::SkipEmptyParts);

    struct Scored { int score; QString slug; };
    QVector<Scored> scored;
    for (const ProjectRow &p : listProjects(error, Visibility::IncludeDeregistered)) {
        if (p.exportSlug.isEmpty()) continue;
        const QString have = norm(p.exportSlug);
        int score = (have == want) ? 1000 : 0;
        for (const QString &w : have.split(QLatin1Char('-'), Qt::SkipEmptyParts))
            if (wantWords.contains(w)) ++score;
        if (score > 0) scored.push_back({score, p.exportSlug});
    }
    std::stable_sort(scored.begin(), scored.end(),
                     [](const Scored &a, const Scored &b) { return a.score > b.score; });
    QStringList out;
    for (const Scored &sc : scored) {
        if (out.size() >= kMaxCandidates) break;
        out << sc.slug;
    }
    return out;
}

QVector<RoadmapStore::ProjectRow> RoadmapStore::listProjects(QString *error,
                                                             Visibility visibility) const {
    QVector<ProjectRow> out;
    QSqlQuery q(const_cast<QSqlDatabase &>(m_db));
    if (!q.exec(QStringLiteral("SELECT %1 FROM project WHERE 1%2 ORDER BY export_slug")
                    .arg(kProjectColumns, visibilityClause(visibility)))) {
        if (error)
            *error = lastErr(q);
        return out;
    }
    while (q.next())
        out.push_back(projectRowFrom(q));
    if (!rowsEnded(q, error))
        return {};
    return out;
}

bool sectionOrderLess(const RoadmapStore::SectionRow &a,
                      const RoadmapStore::SectionRow &b) {
    if (a.position != b.position)
        return a.position < b.position;
    return a.slug.compare(b.slug) < 0;
}

std::optional<QString> RoadmapStore::idPrefixFor(qint64 projectId,
                                                 QString *error) const {
    // Deterministic when a project somehow carries several: the busiest counter
    // wins, ties by prefix. A project has one prefix in practice, and an
    // arbitrary pick here would make the id a re-run allocates depend on row
    // order.
    // ANTS-4500 § 4.2 — a counter key is not a prefix. The synthesis namespace
    // keeps its counter at `<prefix>#S`, and `ORDER BY high_water DESC` would
    // return it outright on any project that has synthesised more ids than it
    // has allocated — three corpus projects are synthesised in full. The test
    // is STRUCTURAL: `#` cannot appear in a declared prefix
    // ([A-Za-z][A-Za-z0-9_-]{0,63}, src/main.cpp), so this cannot mistake a
    // legal prefix for a counter key the way a trailing `-S` test would.
    QSqlQuery q(const_cast<QSqlDatabase &>(m_db));
    q.prepare(QStringLiteral(
        "SELECT prefix FROM id_prefix WHERE project_id = ? "
        "AND instr(prefix, '#') = 0 "
        "ORDER BY high_water DESC, prefix ASC LIMIT 1"));
    q.addBindValue(projectId);
    if (!q.exec()) {
        if (error)
            *error = lastErr(q);
        return std::nullopt;
    }
    if (!q.next())
        return std::nullopt;
    return q.value(0).toString();
}

std::optional<qint64> RoadmapStore::idHighWater(qint64 projectId, const QString &prefix,
                                                QString *error) const {
    QSqlQuery q(const_cast<QSqlDatabase &>(m_db));
    q.prepare(QStringLiteral(
        "SELECT high_water FROM id_prefix WHERE project_id = ? AND prefix = ?"));
    q.addBindValue(projectId);
    q.addBindValue(prefix);
    if (!q.exec()) {
        if (error)
            *error = lastErr(q);
        return std::nullopt;
    }
    if (!q.next())
        return std::nullopt;
    return q.value(0).toLongLong();
}

namespace {

// ANTS-7416 — the one filter for "this project's ids that are `stem` plus an
// all-digit suffix", where `stem` is "PFX-" or "PFX-S". GLOB narrows to the
// stem in SQL, and the all-digit test (ANTS-6649 row 1339) keeps out a
// synthesised `-S` id and a hyphen-extended sibling prefix (`ANTS-X-0001`
// or `ANTS-99-0001` for prefix ANTS). It takes two binds: put it last in the
// WHERE and call bindNumericIdFilter() last.
constexpr char kNumericIdFilter[] =
    "id GLOB ? AND substr(id, ?) NOT GLOB '*[^0-9]*'";

void bindNumericIdFilter(QSqlQuery &q, const QString &stem) {
    q.addBindValue(stem + QStringLiteral("[0-9]*"));
    q.addBindValue(stem.size() + 1);   // 1-based, past the stem
}

// The largest all-digit suffix after `stem`, or nullopt when there is none.
std::optional<qint64> maxNumericSuffix(const QSqlDatabase &db, qint64 projectId,
                                       const QString &stem, QString *error) {
    QSqlQuery q(db);
    q.prepare(QStringLiteral("SELECT MAX(CAST(substr(id, ?) AS INTEGER)) FROM item "
                             "WHERE project_id = ? AND ")
              + QLatin1String(kNumericIdFilter));
    q.addBindValue(stem.size() + 1);
    q.addBindValue(projectId);
    bindNumericIdFilter(q, stem);
    if (!q.exec()) {
        if (error)
            *error = lastErr(q);
        return std::nullopt;
    }
    if (!q.next() || q.value(0).isNull())
        return std::nullopt;
    return q.value(0).toLongLong();
}

}  // namespace

std::optional<qint64> RoadmapStore::maxAllocatedId(qint64 projectId,
                                                   const QString &prefix,
                                                   QString *error) const {
    if (prefix.isEmpty())
        return std::nullopt;
    return maxNumericSuffix(m_db, projectId, prefix + QLatin1Char('-'), error);
}

namespace {
constexpr int kPaddedIdWidth = 4;
int widthByVote(qint64 padded, qint64 unpadded) {
    return padded >= unpadded ? kPaddedIdWidth : 0;
}
}  // namespace

int RoadmapStore::counterIdWidthOf(const QStringList &digitSuffixes) {
    qint64 padded = 0, unpadded = 0;
    for (const QString &s : digitSuffixes) {
        if (s.size() >= 2 && s.startsWith(QLatin1Char('0'))) ++padded;
        else if (!s.startsWith(QLatin1Char('0')) && s.size() < kPaddedIdWidth) ++unpadded;
    }
    return widthByVote(padded, unpadded);
}

int RoadmapStore::counterIdWidth(qint64 projectId, const QString &prefix) const {
    constexpr int kPadded = kPaddedIdWidth;
    if (prefix.isEmpty())
        return kPadded;
    QSqlQuery q(const_cast<QSqlDatabase &>(m_db));
    // maxAllocatedId()'s filter: this prefix's all-digit suffixes only.
    // ANTS-6780 — the majority decides, so one stray padded id (RetroDB's
    // dropped PASS-59-0298) cannot pad every later id. A suffix starting
    // with 0 votes padded; one shorter than kPadded digits votes unpadded;
    // a longer one fits either. A tie, none included, pads.
    const QString stem = prefix + QLatin1Char('-');
    q.prepare(QStringLiteral(
        "SELECT COALESCE(SUM(s GLOB '0?*'), 0), "
        "COALESCE(SUM(s NOT GLOB '0*' AND length(s) < ?), 0) "
        "FROM (SELECT substr(id, ?) AS s FROM item WHERE project_id = ? AND ")
        + QLatin1String(kNumericIdFilter) + QLatin1Char(')'));
    q.addBindValue(kPadded);
    q.addBindValue(stem.size() + 1);
    q.addBindValue(projectId);
    bindNumericIdFilter(q, stem);
    if (!q.exec() || !q.next())
        return kPadded;
    return widthByVote(q.value(0).toLongLong(), q.value(1).toLongLong());
}

QString RoadmapStore::formatCounterId(const QString &prefix, qint64 n, int width) {
    return QStringLiteral("%1-%2").arg(prefix).arg(n, width, 10, QLatin1Char('0'));
}

std::optional<qint64> RoadmapStore::maxSynthesisedId(qint64 projectId,
                                                     const QString &prefix,
                                                     QString *error) const {
    if (prefix.isEmpty())
        return std::nullopt;
    // maxAllocatedId() with `-S` spliced into the stem: a project whose
    // prefix is `ANTS` must not collect a sibling prefix's `ANTS-S-0001`.
    return maxNumericSuffix(m_db, projectId, prefix + QStringLiteral("-S"), error);
}

std::optional<QVector<RoadmapStore::PlacementEvent>>
RoadmapStore::placementHistory(qint64 projectId, QString *error) const {
    QSqlQuery q(const_cast<QSqlDatabase &>(m_db));
    q.prepare(QStringLiteral(
        "SELECT h.item_pk, h.field FROM history h "
        "JOIN item i ON i.item_pk = h.item_pk "
        "WHERE i.project_id = ? AND h.field IN ('section', 'placed_by') "
        "ORDER BY h.item_pk, h.changed_at, h.seq"));
    q.addBindValue(projectId);
    if (!q.exec()) {
        if (error) *error = lastErr(q);
        return std::nullopt;
    }
    QVector<PlacementEvent> out;
    while (q.next())
        out.push_back({q.value(0).toLongLong(), q.value(1).toString()});
    if (!rowsEnded(q, error))
        return std::nullopt;
    return out;
}

std::optional<int> RoadmapStore::maxHistorySeq(qint64 itemPk, const QString &changedAt,
                                               QString *error) const {
    QSqlQuery q(const_cast<QSqlDatabase &>(m_db));
    q.prepare(QStringLiteral(
        "SELECT MAX(seq) FROM history WHERE item_pk = ? AND changed_at = ?"));
    q.addBindValue(itemPk);
    q.addBindValue(changedAt);
    if (!q.exec()) {
        if (error)
            *error = lastErr(q);
        return std::nullopt;
    }
    // MAX() over no rows is one row holding NULL, not zero rows — so the
    // absence is q.value(0).isNull(), and reading it as 0 would make the first
    // row of a stamp seq 1 and leave 0 permanently unused.
    if (!q.next() || q.value(0).isNull())
        return std::nullopt;
    return q.value(0).toInt();
}
