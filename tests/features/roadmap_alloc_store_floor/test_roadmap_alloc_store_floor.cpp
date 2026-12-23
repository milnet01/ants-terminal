// Feature-conformance test for ANTS-4493 — the markdown allocation path floors
// to the STORE's id high-water. See
// tests/features/roadmap_alloc_store_floor/spec.md.
//
// The two allocation paths each floor to two of the three places an id can
// already exist, and a migrated project that is NOT served from the store takes
// the one that cannot see the store. Its synthesised ids live nowhere else, so
// the first append after the migration reissues one.

#include "../../_support/xdg_guard.h"

#include "remotecontrol.h"
#include "roadmapfoldin.h"
#include "roadmapmigrate.h"
#include "roadmapmigrateload.h"
#include "roadmapstore.h"
#include "../../_support/roadmapstoreaccess.h"

#include <gtest/gtest.h>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSqlQuery>
#include <QString>
#include <QTemporaryDir>

#include <memory>

namespace {

// A MIXED roadmap, which is the reported shape: the majority dialect is
// github-task-list, so migratedProject() returns nullopt and roadmap_log takes
// the markdown path — while the file still carries the one ants-v1 bullet that
// gives the prefix and the file-side high-water.
const char *kMixedRoadmap =
    "# Demo Roadmap\n"
    "\n"
    "## To Do\n"
    "\n"
    "- [x] A github-task-list bullet with no id.\n"
    "- [ ] Another one with no id.\n"
    "- \xF0\x9F\x93\x8B [DEMO-0001] **The one bullet roadmap_log wrote.**\n"
    "  Kind: chore.\n"
    "  Source: seed.\n";

bool writeFile(const QString &path, const QByteArray &body) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return false;
    const bool ok = (f.write(body) == body.size());
    f.close();
    return ok;
}

// NEVER default-construct RoadmapStore: defaultPath() resolves the developer's
// REAL store under XDG_DATA_HOME. Every case here redirects that first.
std::unique_ptr<RoadmapStore> openStore(RoadmapStore::Access access) {
    auto store = std::make_unique<RoadmapStore>(
        RoadmapStore::defaultPath(), RoadmapStore::kDefaultHistoryCapBytes, access);
    QString err;
    if (!store->open(&err)) {
        ADD_FAILURE() << "store open: " << err.toStdString();
        return nullptr;
    }
    return store;
}

// Writes the fixture and returns the CANONICAL root (the store keys a project
// on it, ANTS-3756 INV-8, and /tmp is a symlink on some hosts).
QString seedProject(ants_test::XdgGuard &guard, const QTemporaryDir &tmp) {
    guard.setEnv("XDG_DATA_HOME",
                 QDir(tmp.path()).filePath(QStringLiteral("xdg")).toUtf8());
    const QString raw = QDir(tmp.path()).filePath(QStringLiteral("proj"));
    if (!writeFile(raw + QStringLiteral("/ROADMAP.md"), QByteArray(kMixedRoadmap)))
        return QString();
    // The counter LAGS the file, which is the reported state (Vestige's sat at
    // 47 while its ids reached 0611). Without the file at all the verb refuses
    // `stable_prefix_unsupported`, reading DEMO-0001 as a stable-string id.
    if (!writeFile(raw + QStringLiteral("/.roadmap-counter"), QByteArray("1\n")))
        return QString();
    return QFileInfo(raw).canonicalFilePath();
}

// Runs the migration, then puts the store's REAL counter ahead of the file.
//
// ANTS-4500 changed what the first half does. Synthesis now issues `DEMO-S0001`
// from its own counter, so migrating no longer advances the real prefix at all
// — and a synthesised id can no longer collide with an allocated one, which is
// this fixture's whole subject. Left there, every case below would assert
// `DEMO-0002` and pass with the store floor deleted.
//
// So the store-ahead-of-file state is now made the way a store-path append
// makes it: by advancing the real counter. That is the state ANTS-4493 is
// about — "the store holds ids for this root that the file cannot see" — and it
// keeps every expected value below unchanged, and every assertion load-bearing.
bool migrate(const QString &root, qint64 *allocated) {
    auto store = openStore(RoadmapStore::Access::Bulk);
    if (!store)
        return false;
    QString err;
    const auto disc = RoadmapMigrate::findRoadmaps(root, &err);
    if (!disc) {
        ADD_FAILURE() << "findRoadmaps: " << err.toStdString();
        return false;
    }
    const auto plan = RoadmapMigrate::planFrom(*disc, QStringLiteral("Demo"),
                                               QStringLiteral("demo"));
    RoadmapMigrateLoad::Options opts;
    opts.changedAt   = QStringLiteral("2026-08-19T10:00:00Z");
    opts.projectRoot = root;
    const auto out = RoadmapMigrateLoad::load(*store, plan, opts);
    if (!out.ok) {
        ADD_FAILURE() << "migration load: " << out.error.toStdString();
        return false;
    }
    *allocated = out.idsAllocated;
    // Only where this run actually synthesised. The seed STANDS IN for what
    // synthesis used to do to the real counter, so it belongs exactly where
    // synthesis happened — INV-3's fixture carries no id-less bullet, allocates
    // nothing, and is about the counter cache rather than the floor.
    if (out.idsAllocated == 0)
        return true;
    // DEMO-0002 and DEMO-0003 are the store's, allocated through a store-path
    // append the file never recorded. The file's own maximum is DEMO-0001, so
    // an allocator that reads only the file reissues DEMO-0002.
    QString hwErr;
    const auto proj = store->readProjectByRoot(root, &hwErr);
    if (!proj) {
        ADD_FAILURE() << "readProjectByRoot: " << hwErr.toStdString();
        return false;
    }
    if (!store->raiseIdHighWater(proj->projectId, QStringLiteral("DEMO"), 3, &hwErr)) {
        ADD_FAILURE() << "raiseIdHighWater: " << hwErr.toStdString();
        return false;
    }
    return true;
}

QJsonObject appendReq(const QString &root) {
    QJsonObject o;
    o[QStringLiteral("caller_cwd")] = root;
    o[QStringLiteral("section")]    = QStringLiteral("to-do");
    o[QStringLiteral("status")]     = QStringLiteral("planned");
    o[QStringLiteral("headline")]   = QStringLiteral("The first append after migrating.");
    // Required, not decoration: the render's INV-5 gate refuses a project whose
    // open items carry no Layman line, and on the store path that refusal is
    // reached before anything is written (render_gate_unmet).
    o[QStringLiteral("layman")]     = QStringLiteral("A plain-language line.");
    o[QStringLiteral("kind")]       = QStringLiteral("chore");
    o[QStringLiteral("source")]     = QStringLiteral("ants-4493-test");
    o[QStringLiteral("id_prefix")]  = QStringLiteral("DEMO");
    return o;
}

// The same request shaped for op:"append_batch", which allocates through the
// same two paths and carries its ids in an array rather than a scalar.
QJsonObject appendBatchReq(const QString &root) {
    QJsonObject b;
    b[QStringLiteral("status")]   = QStringLiteral("planned");
    b[QStringLiteral("headline")] = QStringLiteral("The first batch append after migrating.");
    b[QStringLiteral("layman")]   = QStringLiteral("A plain-language line.");
    b[QStringLiteral("kind")]     = QStringLiteral("chore");
    b[QStringLiteral("source")]   = QStringLiteral("ants-4460-test");

    QJsonArray bullets;
    bullets.append(b);

    QJsonObject o;
    o[QStringLiteral("caller_cwd")] = root;
    o[QStringLiteral("section")]    = QStringLiteral("to-do");
    o[QStringLiteral("id_prefix")]  = QStringLiteral("DEMO");
    o[QStringLiteral("bullets")]    = bullets;
    return o;
}

}  // namespace

// ----------------------------------------------------------------- INV-1 ----

TEST(RoadmapAllocStoreFloor, Inv1AppendDoesNotReissueASynthesisedId) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = seedProject(guard, tmp);
    ASSERT_FALSE(root.isEmpty());

    qint64 allocated = 0;
    ASSERT_TRUE(migrate(root, &allocated));
    ASSERT_EQ(allocated, 2)
        << "the fixture's two id-less bullets must be synthesised, or this case "
           "has no stored id to collide with";

    RemoteControl rc(nullptr);
    const QJsonObject resp = rc.cmdRoadmapLogAppendForTest(appendReq(root)).object();
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(resp).toJson().toStdString();

    // The file's only declared id is DEMO-0001, so the file+corpus floor alone
    // issues DEMO-0002 — which the migration has already given to one of the
    // id-less bullets, in the store and in no file.
    EXPECT_EQ(resp.value(QStringLiteral("id")).toString(),
              QStringLiteral("DEMO-0004"))
        << "the allocator reissued an id the store already holds";
}

// ----------------------------------------------------------------- INV-2 ----
//
// The floor is additive. A project with no store row must allocate exactly as
// it did before, or the fix would have moved every project's numbering.

TEST(RoadmapAllocStoreFloor, Inv2UnmigratedProjectAllocatesUnchanged) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = seedProject(guard, tmp);
    ASSERT_FALSE(root.isEmpty());

    RemoteControl rc(nullptr);
    const QJsonObject resp = rc.cmdRoadmapLogAppendForTest(appendReq(root)).object();
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(resp).toJson().toStdString();
    EXPECT_EQ(resp.value(QStringLiteral("id")).toString(),
              QStringLiteral("DEMO-0002"))
        << "with no store row the file's high-water is the only floor";
}

// ----------------------------------------------------------------- INV-3 ----
//
// ANTS-4141 part 2. The store path allocates from the store's high-water and
// never wrote .roadmap-counter, so the counter drifted one per allocation —
// measured 2026-08-19 on this project at 4402 against a store high-water of
// 4501. Anything that still READS the counter (a fresh clone, a hand append, a
// tool) then allocates into a block the store already owns.
//
// Reconciled on every store-path allocation rather than only after a
// migration: the counter is a derived cache (roadmap-format.md § 3.5.1), and a
// cache refreshed only at migration time starts drifting again with the next
// append.

namespace {

// An ants-v1 roadmap, so migratedProject() resolves and roadmap_log takes the
// STORE path — the opposite of the mixed fixture above, and the distinction the
// whole file turns on.
const char *kAntsV1Roadmap =
    "<!-- ants-roadmap-format: 1 -->\n"
    "\n"
    "# Demo Roadmap\n"
    "\n"
    "## To Do\n"
    "\n"
    "- \xF0\x9F\x93\x8B [DEMO-0001] **A seed bullet.**\n"
    "  Layman: A thing.\n"
    "  Kind: chore.\n"
    "  Source: seed.\n";

qint64 readCounter(const QString &root) {
    QFile f(QDir(root).filePath(QStringLiteral(".roadmap-counter")));
    if (!f.open(QIODevice::ReadOnly))
        return -1;
    return QString::fromUtf8(f.readAll().trimmed()).toLongLong();
}

}  // namespace

TEST(RoadmapAllocStoreFloor, Inv3StorePathReconcilesTheCounterCache) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    guard.setEnv("XDG_DATA_HOME",
                 QDir(tmp.path()).filePath(QStringLiteral("xdg")).toUtf8());

    const QString rawRoot = QDir(tmp.path()).filePath(QStringLiteral("proj"));
    ASSERT_TRUE(writeFile(rawRoot + QStringLiteral("/ROADMAP.md"),
                          QByteArray(kAntsV1Roadmap)));
    // The counter LAGS, which is the state this invariant exists to end.
    ASSERT_TRUE(writeFile(rawRoot + QStringLiteral("/.roadmap-counter"),
                          QByteArray("1\n")));
    const QString root = QFileInfo(rawRoot).canonicalFilePath();

    qint64 allocated = 0;
    ASSERT_TRUE(migrate(root, &allocated));

    RemoteControl rc(nullptr);
    const QJsonObject resp = rc.cmdRoadmapLogAppendForTest(appendReq(root)).object();
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(resp).toJson().toStdString();

    // The store path is the one under test. If the project resolved to the
    // markdown path this case would pass for the wrong reason, and the tell is
    // the envelope: only the markdown path reports a line number.
    ASSERT_FALSE(resp.contains(QStringLiteral("line")))
        << "this fixture took the MARKDOWN path, so it is not testing the store "
           "path's counter write: " << QJsonDocument(resp).toJson().toStdString();

    const QString id = resp.value(QStringLiteral("id")).toString();
    ASSERT_EQ(id, QStringLiteral("DEMO-0002"));
    EXPECT_EQ(readCounter(root), 2)
        << "the store path allocated " << id.toStdString()
        << " and left the counter cache behind at " << readCounter(root);
}

// ----------------------------------------------------------------- INV-4 ----
//
// op:"append_batch" allocates through the same two paths as op:"append", and
// ANTS-4493's store floor landed in the latter alone. A migrated project that
// is not served from the store therefore still reissues a synthesised id
// through the batch op — the identical collision, one verb over.

TEST(RoadmapAllocStoreFloor, Inv4AppendBatchDoesNotReissueASynthesisedId) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = seedProject(guard, tmp);
    ASSERT_FALSE(root.isEmpty());

    qint64 allocated = 0;
    ASSERT_TRUE(migrate(root, &allocated));
    ASSERT_EQ(allocated, 2)
        << "the fixture's two id-less bullets must be synthesised, or this case "
           "has no stored id to collide with";

    RemoteControl rc(nullptr);
    const QJsonObject resp =
        rc.cmdRoadmapLogAppendBatchForTest(appendBatchReq(root)).object();
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(resp).toJson().toStdString();
    ASSERT_EQ(resp.value(QStringLiteral("applied_count")).toInt(), 1)
        << QJsonDocument(resp).toJson().toStdString();

    const QJsonArray ids = resp.value(QStringLiteral("ids")).toArray();
    ASSERT_EQ(ids.size(), 1) << QJsonDocument(resp).toJson().toStdString();
    EXPECT_EQ(ids.at(0).toString(), QStringLiteral("DEMO-0004"))
        << "append_batch reissued an id the store already holds";
}

// ----------------------------------------------------------------- INV-5 ----
//
// ANTS-3350 put the counter beside the RESOLVED roadmap, and that landed in
// op:"append" alone. From a subdirectory the batch op resolved it under
// caller_cwd instead, which both consults the wrong counter and mis-aims the
// committed-corpus floor, since that floor is computed from the counter's own
// directory.
//
// The fixture needs a .git: repoBoundedAncestors returns the caller directory
// alone when it finds no repo boundary, so without one findRoadmapUnder never
// walks up and the subdirectory case cannot arise at all.

TEST(RoadmapAllocStoreFloor, Inv5AppendBatchCounterSitsBesideTheRoadmap) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = seedProject(guard, tmp);
    ASSERT_FALSE(root.isEmpty());
    ASSERT_TRUE(QDir().mkpath(QDir(root).filePath(QStringLiteral(".git"))));
    const QString sub = QDir(root).filePath(QStringLiteral("sub"));
    ASSERT_TRUE(QDir().mkpath(sub));

    QJsonObject req = appendBatchReq(root);
    req[QStringLiteral("caller_cwd")] = QFileInfo(sub).canonicalFilePath();

    RemoteControl rc(nullptr);
    const QJsonObject resp = rc.cmdRoadmapLogAppendBatchForTest(req).object();
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(resp).toJson().toStdString();

    EXPECT_FALSE(QFile::exists(
        QDir(sub).filePath(QStringLiteral(".roadmap-counter"))))
        << "the batch op wrote a counter under caller_cwd instead of using the "
           "one beside the resolved roadmap";
    EXPECT_EQ(readCounter(root), 2)
        << "the counter beside the roadmap was not the one allocated from";
}

// ----------------------------------------------------------------- INV-6 ----
//
// ANTS-4882 — the store floor asks readProjectByRoot(caller_cwd). The store
// keys a project on its canonical ROOT, so from a subdirectory that lookup
// matches nothing, the floor silently does not apply, and the allocator is back
// to the collision INV-1 and INV-4 close. Reachable since ANTS-3350 let a write
// verb resolve the roadmap from a subdirectory; before that a subdirectory
// caller was refused outright and the two never met.
//
// The key is the directory findRoadmapUnder matched the roadmap UNDER, which is
// the root the store was registered with. Not the roadmap file's own directory:
// those coincide only while the roadmap sits at the root, and that helper also
// resolves docs/ROADMAP.md and .github/ROADMAP.md.
//
// Both allocating ops carry the floor identically, so both are asserted — the
// fix for ANTS-3350 and the fix for ANTS-4493 each landed in one op alone, and
// INV-4 and INV-5 exist because of it.
//
// The fixture needs a .git for the same reason INV-5's does: with no repo
// boundary the ancestor walk returns the caller's own directory and the
// subdirectory case cannot arise.

TEST(RoadmapAllocStoreFloor, Inv6AppendFloorsToTheStoreFromASubdirectory) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = seedProject(guard, tmp);
    ASSERT_FALSE(root.isEmpty());
    ASSERT_TRUE(QDir().mkpath(QDir(root).filePath(QStringLiteral(".git"))));
    const QString sub = QDir(root).filePath(QStringLiteral("sub"));
    ASSERT_TRUE(QDir().mkpath(sub));

    qint64 allocated = 0;
    ASSERT_TRUE(migrate(root, &allocated));
    ASSERT_EQ(allocated, 2)
        << "the fixture's two id-less bullets must be synthesised, or this case "
           "has no stored id to collide with";

    QJsonObject req = appendReq(root);
    req[QStringLiteral("caller_cwd")] = QFileInfo(sub).canonicalFilePath();

    RemoteControl rc(nullptr);
    const QJsonObject resp = rc.cmdRoadmapLogAppendForTest(req).object();
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(resp).toJson().toStdString();

    EXPECT_EQ(resp.value(QStringLiteral("id")).toString(),
              QStringLiteral("DEMO-0004"))
        << "the store floor was looked up by caller_cwd, matched no project "
           "row, and did not apply";
}

TEST(RoadmapAllocStoreFloor, Inv6AppendBatchFloorsToTheStoreFromASubdirectory) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = seedProject(guard, tmp);
    ASSERT_FALSE(root.isEmpty());
    ASSERT_TRUE(QDir().mkpath(QDir(root).filePath(QStringLiteral(".git"))));
    const QString sub = QDir(root).filePath(QStringLiteral("sub"));
    ASSERT_TRUE(QDir().mkpath(sub));

    qint64 allocated = 0;
    ASSERT_TRUE(migrate(root, &allocated));
    ASSERT_EQ(allocated, 2)
        << "the fixture's two id-less bullets must be synthesised, or this case "
           "has no stored id to collide with";

    QJsonObject req = appendBatchReq(root);
    req[QStringLiteral("caller_cwd")] = QFileInfo(sub).canonicalFilePath();

    RemoteControl rc(nullptr);
    const QJsonObject resp = rc.cmdRoadmapLogAppendBatchForTest(req).object();
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(resp).toJson().toStdString();

    const QJsonArray ids = resp.value(QStringLiteral("ids")).toArray();
    ASSERT_EQ(ids.size(), 1) << QJsonDocument(resp).toJson().toStdString();
    EXPECT_EQ(ids.at(0).toString(), QStringLiteral("DEMO-0004"))
        << "the store floor was looked up by caller_cwd, matched no project "
           "row, and did not apply";
}

// ----------------------------------------------------------------- INV-7 ----
//
// ANTS-5639 item (1). The store floor is allocationFloor(): the id_high_water
// row AND the highest id a stored item holds. Both markdown-path allocators
// read the row alone, so a stored id above the row was invisible to them.
// The fixture migrates a file holding DEMO-0005, then drops that line from the
// file: the store keeps DEMO-0005, and no append raised the row to it.

namespace {
bool migrateThenDropTheHighItem(const QString &root) {
    const QString path = root + QStringLiteral("/ROADMAP.md");
    const QByteArray withHigh = QByteArray(kMixedRoadmap)
        + "- \xF0\x9F\x93\x8B [DEMO-0005] **Stored, then dropped from the file.**\n"
          "  Kind: chore.\n"
          "  Source: seed.\n";
    if (!writeFile(path, withHigh))
        return false;
    auto store = openStore(RoadmapStore::Access::Bulk);
    if (!store)
        return false;
    QString err;
    const auto disc = RoadmapMigrate::findRoadmaps(root, &err);
    if (!disc) {
        ADD_FAILURE() << "findRoadmaps: " << err.toStdString();
        return false;
    }
    const auto plan = RoadmapMigrate::planFrom(*disc, QStringLiteral("Demo"),
                                               QStringLiteral("demo"));
    RoadmapMigrateLoad::Options opts;
    opts.changedAt   = QStringLiteral("2026-10-10T10:00:00Z");
    opts.projectRoot = root;
    const auto out = RoadmapMigrateLoad::load(*store, plan, opts);
    if (!out.ok) {
        ADD_FAILURE() << "migration load: " << out.error.toStdString();
        return false;
    }
    // Precondition: the row must sit below the stored item, or this case
    // cannot tell allocationFloor() from idHighWater().
    const auto proj = store->readProjectByRoot(root, &err);
    if (!proj) {
        ADD_FAILURE() << "readProjectByRoot: " << err.toStdString();
        return false;
    }
    const auto hw = store->idHighWater(proj->projectId, QStringLiteral("DEMO"), &err);
    if (hw && *hw >= 5) {
        ADD_FAILURE() << "id_high_water already reaches DEMO-0005";
        return false;
    }
    return writeFile(path, QByteArray(kMixedRoadmap));
}
}  // namespace

TEST(RoadmapAllocStoreFloor, Inv7AppendFloorsToTheHighestStoredId) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = seedProject(guard, tmp);
    ASSERT_FALSE(root.isEmpty());
    ASSERT_TRUE(migrateThenDropTheHighItem(root));

    RemoteControl rc(nullptr);
    const QJsonObject resp = rc.cmdRoadmapLogAppendForTest(appendReq(root)).object();
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(resp).toJson().toStdString();
    EXPECT_EQ(resp.value(QStringLiteral("id")).toString(),
              QStringLiteral("DEMO-0006"))
        << "append floored to the id_high_water row alone, below DEMO-0005";
}

TEST(RoadmapAllocStoreFloor, Inv7AppendBatchFloorsToTheHighestStoredId) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = seedProject(guard, tmp);
    ASSERT_FALSE(root.isEmpty());
    ASSERT_TRUE(migrateThenDropTheHighItem(root));

    RemoteControl rc(nullptr);
    const QJsonObject resp =
        rc.cmdRoadmapLogAppendBatchForTest(appendBatchReq(root)).object();
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(resp).toJson().toStdString();
    const QJsonArray ids = resp.value(QStringLiteral("ids")).toArray();
    ASSERT_EQ(ids.size(), 1) << QJsonDocument(resp).toJson().toStdString();
    EXPECT_EQ(ids.at(0).toString(), QStringLiteral("DEMO-0006"))
        << "append_batch floored to the id_high_water row alone, below DEMO-0005";
}

// ------------------------------------------------------------- ANTS-5087 ----
//
// The SAME class, one allocator further out. RoadmapFoldIn::allocateIds is the
// fold-in allocator — AuditDialog, ReviewDialogBase, the review and test-audit
// fold-ins all reach it — and it floored to corpusHighWater alone, which reads
// files. Those files are a rendered OUTPUT of the store on a migrated project,
// and the render is lossy in membership by design, so an id can be held in the
// store and appear in no file this scan reads. ANTS-4493 gave roadmap_log's
// markdown path the store floor; this allocator never got it.

TEST(RoadmapAllocStoreFloor, Ants5087FoldInAllocatorFloorsToTheStore) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = seedProject(guard, tmp);
    ASSERT_FALSE(root.isEmpty());

    qint64 allocated = 0;
    ASSERT_TRUE(migrate(root, &allocated));
    ASSERT_EQ(allocated, 2)
        << "the fixture's two id-less bullets must be synthesised, or this case "
           "has no stored id to collide with";

    const QList<int> ids = RoadmapFoldIn::allocateIds(root, 1);
    ASSERT_EQ(ids.size(), 1) << "allocation failed outright";
    // Same arithmetic as INV-1: the file declares DEMO-0001 only, the migration
    // gave DEMO-0002 and DEMO-0003 to the two id-less bullets, and those two
    // live in the store and in no file.
    EXPECT_EQ(ids.first(), 4)
        << "the fold-in allocator reissued an id the store already holds";
}

// The floor is additive here too. A project with no store row must allocate
// exactly as it did before, or every un-migrated project's numbering moves.
TEST(RoadmapAllocStoreFloor, Ants5087FoldInUnmigratedAllocatesUnchanged) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = seedProject(guard, tmp);
    ASSERT_FALSE(root.isEmpty());

    const QList<int> ids = RoadmapFoldIn::allocateIds(root, 2);
    ASSERT_EQ(ids.size(), 2);
    EXPECT_EQ(ids.first(), 2)
        << "with no store row the file's high-water is the only floor";
    EXPECT_EQ(ids.last(), 3);
}

// ANTS-6648 — the store floor is 64-bit and the fold-in ids are int. A floor
// the ids cannot hold is refused; it was truncated, so the next id came out
// negative.
TEST(RoadmapAllocStoreFloor, Ants6648FoldInRefusesAFloorPastIntMax) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = seedProject(guard, tmp);
    ASSERT_FALSE(root.isEmpty());

    qint64 allocated = 0;
    ASSERT_TRUE(migrate(root, &allocated));
    {
        auto store = openStore(RoadmapStore::Access::Bulk);
        ASSERT_TRUE(store);
        QString err;
        const auto proj = store->readProjectByRoot(root, &err);
        ASSERT_TRUE(proj) << err.toStdString();
        ASSERT_TRUE(store->raiseIdHighWater(proj->projectId, QStringLiteral("DEMO"),
                                            qint64{3'000'000'000}, &err))
            << err.toStdString();
    }

    EXPECT_TRUE(RoadmapFoldIn::allocateIds(root, 1).isEmpty())
        << "a floor past INT_MAX was truncated into an id";
    EXPECT_TRUE(RoadmapFoldIn::peekIds(root, 1).isEmpty())
        << "the dry-run preview must refuse as the allocation does";
}

// ANTS-5868 — a floor that cannot be read refuses, on the store append and the
// fold-in preview, rather than allocating from what was left of it.
TEST(RoadmapAllocStoreFloor, Ants5868UnreadableFloorRefuses) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = seedProject(guard, tmp);
    ASSERT_FALSE(root.isEmpty());
    // All ants-v1, so the append is served from the store.
    QByteArray md = "<!-- ants-roadmap-format: 1 -->\n# Demo Roadmap\n\n";
    for (int i = 0; i < 20; ++i)
        md += "Intro prose that pads this fixture past the size gate.\n";
    md += "\n## To Do\n\n"
          "- \xF0\x9F\x93\x8B [DEMO-0001] **One.**\n"
          "  Layman: A thing.\n  Kind: chore.\n  Source: seed.\n";
    ASSERT_TRUE(writeFile(root + QStringLiteral("/ROADMAP.md"), md));

    qint64 allocated = 0;
    ASSERT_TRUE(migrate(root, &allocated));
    {
        auto store = openStore(RoadmapStore::Access::Bulk);
        ASSERT_TRUE(store);
        QSqlQuery q(RoadmapStoreTestAccess::db(*store));
        ASSERT_TRUE(q.exec(QStringLiteral(
            "ALTER TABLE id_prefix RENAME COLUMN high_water TO high_water_gone")));
    }

    EXPECT_TRUE(RoadmapFoldIn::allocateIds(root, 1).isEmpty());
    EXPECT_TRUE(RoadmapFoldIn::peekIds(root, 1).isEmpty());
    EXPECT_EQ(RoadmapFoldIn::inspectCounter(root, 1).state,
              RoadmapFoldIn::CounterState::StoreUnreadable)
        << "the callers word their failure from this state";

    RemoteControl rc(nullptr);
    QJsonObject req = appendReq(root);
    req[QStringLiteral("dry_run")] = true;
    QJsonObject resp = rc.cmdRoadmapLogAppendForTest(req).object();
    EXPECT_EQ(resp.value(QStringLiteral("code")).toString(), QStringLiteral("store_failed"))
        << QJsonDocument(resp).toJson().toStdString();

    req = appendBatchReq(root);
    req[QStringLiteral("dry_run")] = true;
    resp = rc.cmdRoadmapLogAppendBatchForTest(req).object();
    EXPECT_EQ(resp.value(QStringLiteral("code")).toString(), QStringLiteral("store_failed"))
        << QJsonDocument(resp).toJson().toStdString();
}

// ANTS-5868 — the markdown path asks the store for a floor too, and refuses
// when a registered project's cannot be read.
TEST(RoadmapAllocStoreFloor, Ants5868MarkdownPathRefusesAnUnreadableFloor) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = seedProject(guard, tmp);
    ASSERT_FALSE(root.isEmpty());
    qint64 allocated = 0;
    ASSERT_TRUE(migrate(root, &allocated));
    {
        auto store = openStore(RoadmapStore::Access::Bulk);
        ASSERT_TRUE(store);
        QSqlQuery q(RoadmapStoreTestAccess::db(*store));
        ASSERT_TRUE(q.exec(QStringLiteral(
            "ALTER TABLE id_prefix RENAME COLUMN high_water TO high_water_gone")));
    }

    RemoteControl rc(nullptr);
    QJsonObject req = appendReq(root);
    req[QStringLiteral("dry_run")] = true;
    QJsonObject resp = rc.cmdRoadmapLogAppendForTest(req).object();
    EXPECT_EQ(resp.value(QStringLiteral("code")).toString(), QStringLiteral("store_failed"))
        << QJsonDocument(resp).toJson().toStdString();

    req = appendBatchReq(root);
    req[QStringLiteral("dry_run")] = true;
    resp = rc.cmdRoadmapLogAppendBatchForTest(req).object();
    EXPECT_EQ(resp.value(QStringLiteral("code")).toString(), QStringLiteral("store_failed"))
        << QJsonDocument(resp).toJson().toStdString();
}

// ANTS-5868 — a project row that cannot be read is not "never migrated".
TEST(RoadmapAllocStoreFloor, Ants5868UnreadableProjectRowRefusesTheFoldIn) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = seedProject(guard, tmp);
    ASSERT_FALSE(root.isEmpty());
    qint64 allocated = 0;
    ASSERT_TRUE(migrate(root, &allocated));
    {
        auto store = openStore(RoadmapStore::Access::Bulk);
        ASSERT_TRUE(store);
        QSqlQuery q(RoadmapStoreTestAccess::db(*store));
        ASSERT_TRUE(q.exec(QStringLiteral(
            "ALTER TABLE project RENAME COLUMN export_slug TO export_slug_gone")));
    }

    EXPECT_TRUE(RoadmapFoldIn::peekIds(root, 1).isEmpty());
    EXPECT_TRUE(RoadmapFoldIn::allocateIds(root, 1).isEmpty());
}
