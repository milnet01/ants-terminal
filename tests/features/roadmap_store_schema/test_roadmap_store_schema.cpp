// Feature-conformance test for ANTS-3756 INV-6/7/8/10/11/14/17/20 — the
// roadmap store's schema, location and write path.
// Contract: tests/features/roadmap_store_schema/spec.md

#include <gtest/gtest.h>

#include "roadmapstore.h"
#include "../../_support/roadmapstoreaccess.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QStandardPaths>
#include <QTemporaryDir>

#include <sys/stat.h>
#include <unistd.h>

// ANTS-3819 — the raw handle is private: ordinary code cannot reach it, only
// the export and RoadmapStoreTestAccess can.
template <typename T>
concept HasPublicDb = requires(T &s) { s.db(); };
static_assert(!HasPublicDb<RoadmapStore>,
              "RoadmapStore::db() must not be publicly accessible");

namespace {

struct Fixture {
    QTemporaryDir dir;
    RoadmapStore store;

    explicit Fixture(qint64 historyCap = RoadmapStore::kDefaultHistoryCapBytes)
        : store(dir.path() + QStringLiteral("/roadmap.sqlite"), historyCap) {}

    qint64 project(const QString &slug) {
        const QString root = dir.path() + QStringLiteral("/") + slug;
        QDir().mkpath(root);
        QString err;
        auto pk = store.registerProject(root, slug, slug, &err);
        EXPECT_TRUE(pk.has_value()) << err.toStdString();
        return pk.value_or(-1);
    }

    qint64 section(qint64 projectId) {
        QString err;
        auto s = store.addSection(projectId, QStringLiteral(""), QStringLiteral(""), 0, 0,
                                  std::nullopt, &err);
        EXPECT_TRUE(s.has_value()) << err.toStdString();
        return s.value_or(-1);
    }

    qint64 item(qint64 projectId, qint64 sectionId, const QString &id, int position,
                const QJsonObject &provenance = {}) {
        RoadmapStore::ItemWrite w;
        w.projectId = projectId;
        w.sectionId = sectionId;
        w.position = position;
        w.id = id;
        w.status = QStringLiteral("planned");
        w.headline = QStringLiteral("h");
        w.kind = QStringLiteral("implement");
        w.source = QStringLiteral("test");
        w.provenance = provenance;
        QString err;
        auto pk = store.putItem(w, &err);
        EXPECT_TRUE(pk.has_value()) << err.toStdString();
        return pk.value_or(-1);
    }
};

// The real Unix mode, not Qt's permission enum. QFileDevice reports 0600 as
// ReadOwner|WriteOwner|ReadUser|WriteUser (0x6600) because the Owner and User
// flags are the same bits on Unix — easy to half-match and get a passing test
// that means something else. The invariant says "mode 0600"; stat(2) says it.
int fileMode(const QString &path) {
    struct stat st {};
    if (::stat(path.toUtf8().constData(), &st) != 0)
        return -1;
    return static_cast<int>(st.st_mode & 07777);
}

}  // namespace

// INV-7 — resolved under GenericDataLocation, and NEITHER cache root is a
// prefix. Asserted on the runtime path, not by grepping for a constant.
TEST(RoadmapStoreSchema, Inv7PathIsDataLocationNeverCache) {
    const QString p = RoadmapStore::defaultPath();
    const QString expected =
        QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) +
        QStringLiteral("/ants-terminal/roadmap.sqlite");
    EXPECT_EQ(p.toStdString(), expected.toStdString());

    // Direction matters: ~/.cache/ants-terminal/roadmap.sqlite is NOT a prefix
    // of the cache root, so the reversed comparison passes for exactly the
    // placement this invariant forbids.
    const QString cache = QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
    const QString genericCache =
        QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation) +
        QStringLiteral("/ants-terminal");
    EXPECT_FALSE(p.startsWith(cache)) << "store must not live under " << cache.toStdString();
    EXPECT_FALSE(p.startsWith(genericCache))
        << "store must not live under " << genericCache.toStdString();
}

// INV-8 — canonical root keying, all three legs.
TEST(RoadmapStoreSchema, Inv8ProjectKeyedOnCanonicalRoot) {
    Fixture f;
    QString err;
    ASSERT_TRUE(f.store.open(&err)) << err.toStdString();

    const QString real = f.dir.path() + QStringLiteral("/real");
    ASSERT_TRUE(QDir().mkpath(real));
    const QString link = f.dir.path() + QStringLiteral("/link");
    ASSERT_EQ(::symlink(real.toUtf8().constData(), link.toUtf8().constData()), 0);

    // (a) the symlink and the real path are ONE project.
    auto viaReal = f.store.registerProject(real, QStringLiteral("R"), QStringLiteral("r"), &err);
    ASSERT_TRUE(viaReal.has_value()) << err.toStdString();
    auto viaLink = f.store.registerProject(link, QStringLiteral("R"), QStringLiteral("r"), &err);
    ASSERT_TRUE(viaLink.has_value()) << err.toStdString();
    EXPECT_EQ(*viaReal, *viaLink) << "a symlinked root must not shadow the real one";

    // (b) two genuinely distinct roots are TWO projects.
    const QString other = f.dir.path() + QStringLiteral("/other");
    ASSERT_TRUE(QDir().mkpath(other));
    auto second = f.store.registerProject(other, QStringLiteral("O"), QStringLiteral("o"), &err);
    ASSERT_TRUE(second.has_value()) << err.toStdString();
    EXPECT_NE(*viaReal, *second);

    // (c) a root that cannot be canonicalised is REFUSED, and writes no row.
    // canonicalFilePath() returns "" for a non-existent path; stored unchecked,
    // '' under UNIQUE fuses every missing root into one project.
    QSqlQuery before(RoadmapStoreTestAccess::db(f.store));
    ASSERT_TRUE(before.exec(QStringLiteral("SELECT COUNT(*) FROM project")));
    ASSERT_TRUE(before.next());
    const int rowsBefore = before.value(0).toInt();

    err.clear();
    EXPECT_FALSE(f.store
                     .registerProject(f.dir.path() + QStringLiteral("/ghost-a"),
                                      QStringLiteral("A"), QStringLiteral("ga"), &err)
                     .has_value());
    EXPECT_FALSE(f.store
                     .registerProject(f.dir.path() + QStringLiteral("/ghost-b"),
                                      QStringLiteral("B"), QStringLiteral("gb"), &err)
                     .has_value());

    QSqlQuery after(RoadmapStoreTestAccess::db(f.store));
    ASSERT_TRUE(after.exec(QStringLiteral("SELECT COUNT(*) FROM project")));
    ASSERT_TRUE(after.next());
    EXPECT_EQ(after.value(0).toInt(), rowsBefore)
        << "a refused root must not write a row";
}

// INV-11 — every closed enum in its OWN column is refused at the storage layer.
TEST(RoadmapStoreSchema, Inv11ClosedEnumsRejectedByTheEngine) {
    Fixture f;
    QString err;
    ASSERT_TRUE(f.store.open(&err)) << err.toStdString();
    const qint64 p = f.project(QStringLiteral("alpha"));
    const qint64 s = f.section(p);
    const qint64 a = f.item(p, s, QStringLiteral("A-1"), 0);
    const qint64 b = f.item(p, s, QStringLiteral("A-2"), 1);

    const auto refuses = [&](const QString &sql) {
        QSqlQuery q(RoadmapStoreTestAccess::db(f.store));
        q.prepare(sql);
        q.addBindValue(p);
        // Refused by the CHECK, not by some other fault in the statement.
        return !q.exec()
               && q.lastError().text().contains(QStringLiteral("CHECK constraint"));
    };
    const QString base = QStringLiteral(
        "INSERT INTO item (project_id, id, id_origin, status, headline, kind, "
        "source%1) VALUES (?, 'E-1', %2)");

    EXPECT_TRUE(refuses(base.arg(QString(), QStringLiteral(
        "'parsed', 'nonsense', 'h', 'implement', 't'")))) << "status enum";
    EXPECT_TRUE(refuses(base.arg(QString(), QStringLiteral(
        "'parsed', 'planned', 'h', 'nonsense', 't'")))) << "kind enum";
    EXPECT_TRUE(refuses(base.arg(QString(), QStringLiteral(
        "'nonsense', 'planned', 'h', 'implement', 't'")))) << "id_origin enum";
    EXPECT_TRUE(refuses(base.arg(QStringLiteral(", visibility"), QStringLiteral(
        "'parsed', 'planned', 'h', 'implement', 't', 'nonsense'")))) << "visibility enum";
    EXPECT_TRUE(refuses(base.arg(QStringLiteral(", priority"), QStringLiteral(
        "'parsed', 'planned', 'h', 'implement', 't', 9")))) << "priority range";

    QSqlQuery e(RoadmapStoreTestAccess::db(f.store));
    e.prepare(QStringLiteral(
        "INSERT INTO element (section_id, position, kind, payload) VALUES (?, 99, 'nonsense', 'x')"));
    e.addBindValue(s);
    EXPECT_FALSE(e.exec()) << "element.kind enum";
    EXPECT_TRUE(e.lastError().text().contains(QStringLiteral("CHECK constraint")))
        << e.lastError().text().toStdString();

    QSqlQuery r(RoadmapStoreTestAccess::db(f.store));
    r.prepare(QStringLiteral(
        "INSERT INTO relationship (type, src_pk, dst_pk) VALUES ('nonsense', ?, ?)"));
    r.addBindValue(a);
    r.addBindValue(b);
    EXPECT_FALSE(r.exec()) << "relationship.type enum";
    EXPECT_TRUE(r.lastError().text().contains(QStringLiteral("CHECK constraint")))
        << r.lastError().text().toStdString();
}

// INV-6 — relates-to stored once, normalised on STABLE identity.
TEST(RoadmapStoreSchema, Inv6RelatesToNormalisedOnStableIdentity) {
    Fixture f;
    QString err;
    ASSERT_TRUE(f.store.open(&err)) << err.toStdString();
    const qint64 p = f.project(QStringLiteral("alpha"));
    const qint64 s = f.section(p);
    // zzz sorts AFTER aaa on (export_slug, id_fold). Write the HIGHER one
    // first: writing the lower first would pass against a writer that merely
    // rejects the second edge without normalising anything.
    const qint64 high = f.item(p, s, QStringLiteral("zzz-1"), 0);
    const qint64 low = f.item(p, s, QStringLiteral("aaa-1"), 1);

    ASSERT_TRUE(f.store.relateItems(QStringLiteral("relates-to"), high, low, &err))
        << err.toStdString();
    // The reverse edge is the same logical relationship — still one row.
    ASSERT_TRUE(f.store.relateItems(QStringLiteral("relates-to"), low, high, &err))
        << err.toStdString();

    QSqlQuery q(RoadmapStoreTestAccess::db(f.store));
    ASSERT_TRUE(q.exec(QStringLiteral(
        "SELECT COUNT(*), MIN(src_pk) FROM relationship WHERE type = 'relates-to'")));
    ASSERT_TRUE(q.next());
    EXPECT_EQ(q.value(0).toInt(), 1) << "a symmetric edge is stored once";
    EXPECT_EQ(q.value(1).toLongLong(), low)
        << "src must be the LOWER-sorting endpoint by (export_slug, id_fold)";
}

// INV-6, second leg — an unresolved cross-project endpoint keeps the LOCAL
// item as src_pk whichever way the pair would sort. src_pk is NOT NULL, so the
// unconditional rule is unsatisfiable here.
TEST(RoadmapStoreSchema, Inv6CrossProjectKeepsLocalAsSrc) {
    Fixture f;
    QString err;
    ASSERT_TRUE(f.store.open(&err)) << err.toStdString();
    const qint64 p = f.project(QStringLiteral("zzz"));
    const qint64 s = f.section(p);
    const qint64 localItem = f.item(p, s, QStringLiteral("zzz-1"), 0);

    // "aaa" sorts before "zzz", so an unconditional rule would want the far
    // side as src — which cannot be expressed.
    ASSERT_TRUE(f.store.relateCrossProject(QStringLiteral("relates-to"), localItem,
                                           QStringLiteral("aaa"),
                                           QStringLiteral("AAA-1"), &err))
        << err.toStdString();

    QSqlQuery q(RoadmapStoreTestAccess::db(f.store));
    ASSERT_TRUE(q.exec(QStringLiteral(
        "SELECT src_pk, dst_project, dst_id_fold, dst_pk FROM relationship")));
    ASSERT_TRUE(q.next());
    EXPECT_EQ(q.value(0).toLongLong(), localItem);
    EXPECT_EQ(q.value(1).toString().toStdString(), std::string("aaa"));
    EXPECT_EQ(q.value(2).toString().toStdString(), std::string("aaa-1"))
        << "the far id is stored FOLDED";
    EXPECT_TRUE(q.value(3).isNull()) << "an unresolved edge has no dst_pk";
}

// INV-10 — provenance is per FIELD, in BOTH directions.
TEST(RoadmapStoreSchema, Inv10ProvenanceIsPerField) {
    Fixture f;
    QString err;
    ASSERT_TRUE(f.store.open(&err)) << err.toStdString();
    const qint64 p = f.project(QStringLiteral("alpha"));
    const qint64 s = f.section(p);

    QJsonObject prov;
    prov.insert(QStringLiteral("kind"), QStringLiteral("defaulted"));
    const qint64 pk = f.item(p, s, QStringLiteral("A-1"), 0, prov);

    ASSERT_TRUE(f.store.setItemField(pk, QStringLiteral("headline"),
                                     QStringLiteral("edited"), &err))
        << err.toStdString();

    QSqlQuery q(RoadmapStoreTestAccess::db(f.store));
    q.prepare(QStringLiteral("SELECT headline, provenance FROM item WHERE item_pk = ?"));
    q.addBindValue(pk);
    ASSERT_TRUE(q.exec());
    ASSERT_TRUE(q.next());
    EXPECT_EQ(q.value(0).toString().toStdString(), std::string("edited"));

    const QJsonObject got =
        QJsonDocument::fromJson(q.value(1).toString().toUtf8()).object();
    EXPECT_EQ(got.value(QStringLiteral("headline")).toString().toStdString(),
              std::string("asserted"))
        << "the edited field must become asserted";
    EXPECT_EQ(got.value(QStringLiteral("kind")).toString().toStdString(),
              std::string("defaulted"))
        << "every OTHER field's provenance must be left untouched — a one-sided "
           "assertion certifies a writer that never updates provenance at all";
}

// INV-21 leg (a) — putItem() REACHES lanes/evidence/extras, and stores them
// canonical. Read back through raw SQL, not through a getter: the defect this
// locks is that the columns held their DDL defaults while every API call
// reported success, so a reader that round-trips the writer's own idea of the
// value cannot see it.
TEST(RoadmapStoreSchema, Inv21JsonColumnsAreWritable) {
    Fixture f;
    QString err;
    ASSERT_TRUE(f.store.open(&err)) << err.toStdString();
    const qint64 p = f.project(QStringLiteral("alpha"));
    const qint64 s = f.section(p);

    QJsonObject extras;
    extras.insert(QStringLiteral("source_status"), QStringLiteral("🚧"));
    // 0.000001 is the ECMAScript fixed-versus-exponential boundary: JCS writes
    // it as 0.000001, QJsonDocument::toJson(Compact) as 1e-06. It is here so
    // that "canonicalised" is asserted rather than merely "written" — a writer
    // using Qt's compact form passes every other assertion in this test.
    extras.insert(QStringLiteral("tiny"), 0.000001);

    RoadmapStore::ItemWrite w;
    w.projectId = p;
    w.sectionId = s;
    w.position = 0;
    w.id = QStringLiteral("A-1");
    w.status = QStringLiteral("planned");
    w.headline = QStringLiteral("h");
    w.kind = QStringLiteral("implement");
    w.source = QStringLiteral("test");
    w.lanes = {QStringLiteral("vt"), QStringLiteral("chrome")};
    w.evidence = {QStringLiteral("docs/a.png")};
    w.extras = extras;
    const auto pk = f.store.putItem(w, &err);
    ASSERT_TRUE(pk.has_value()) << err.toStdString();

    QSqlQuery q(RoadmapStoreTestAccess::db(f.store));
    q.prepare(QStringLiteral("SELECT lanes, evidence, extras FROM item WHERE item_pk = ?"));
    q.addBindValue(*pk);
    ASSERT_TRUE(q.exec());
    ASSERT_TRUE(q.next());

    // JCS does not reorder an array — source order is the stored order.
    EXPECT_EQ(q.value(0).toString().toStdString(), std::string(R"(["vt","chrome"])"));
    EXPECT_EQ(q.value(1).toString().toStdString(), std::string(R"(["docs/a.png"])"));
    EXPECT_EQ(q.value(2).toString().toStdString(),
              std::string(R"({"source_status":"🚧","tiny":0.000001})"))
        << "extras must be stored in RFC 8785 form (ANTS-3756 section 2.3), which "
           "is what lets the export copy these bytes rather than transform them";
}

// INV-21 leg (b) — setItemField() reaches the same three columns, canonicalises
// what it is given, and refuses a value of the wrong SHAPE. Provenance stays
// per field (INV-10) across a JSON-column write, which is the half a writer
// that special-cases these columns is most likely to drop.
TEST(RoadmapStoreSchema, Inv21JsonColumnsAreEditable) {
    Fixture f;
    QString err;
    ASSERT_TRUE(f.store.open(&err)) << err.toStdString();
    const qint64 p = f.project(QStringLiteral("alpha"));
    const qint64 s = f.section(p);

    QJsonObject prov;
    prov.insert(QStringLiteral("kind"), QStringLiteral("defaulted"));
    const qint64 pk = f.item(p, s, QStringLiteral("A-1"), 0, prov);

    ASSERT_TRUE(f.store.setItemField(pk, QStringLiteral("lanes"),
                                     QStringLiteral(R"(["core"])"), &err))
        << err.toStdString();
    ASSERT_TRUE(f.store.setItemField(pk, QStringLiteral("evidence"),
                                     QStringLiteral(R"(["b.log"])"), &err))
        << err.toStdString();
    // Deliberately NON-canonical input: keys out of order. The store holds
    // canonical bytes whatever the caller passed.
    ASSERT_TRUE(f.store.setItemField(pk, QStringLiteral("extras"),
                                     QStringLiteral(R"({"b":1,"a":2})"), &err))
        << err.toStdString();

    QSqlQuery q(RoadmapStoreTestAccess::db(f.store));
    q.prepare(QStringLiteral(
        "SELECT lanes, evidence, extras, provenance FROM item WHERE item_pk = ?"));
    q.addBindValue(pk);
    ASSERT_TRUE(q.exec());
    ASSERT_TRUE(q.next());
    EXPECT_EQ(q.value(0).toString().toStdString(), std::string(R"(["core"])"));
    EXPECT_EQ(q.value(1).toString().toStdString(), std::string(R"(["b.log"])"));
    EXPECT_EQ(q.value(2).toString().toStdString(), std::string(R"({"a":2,"b":1})"))
        << "a JSON column is canonicalised on the way in, not stored verbatim";

    const QJsonObject got =
        QJsonDocument::fromJson(q.value(3).toString().toUtf8()).object();
    EXPECT_EQ(got.value(QStringLiteral("lanes")).toString().toStdString(),
              std::string("asserted"));
    EXPECT_EQ(got.value(QStringLiteral("kind")).toString().toStdString(),
              std::string("defaulted"))
        << "INV-10 still holds across a JSON-column write";

    // Shape, not just parseability: each of these parses as JSON and is still
    // wrong for the column it targets.
    EXPECT_FALSE(f.store.setItemField(pk, QStringLiteral("extras"),
                                      QStringLiteral("not json"), &err));
    EXPECT_FALSE(f.store.setItemField(pk, QStringLiteral("extras"),
                                      QStringLiteral("[1]"), &err))
        << "extras is an object";
    EXPECT_FALSE(f.store.setItemField(pk, QStringLiteral("lanes"),
                                      QStringLiteral(R"({"a":1})"), &err))
        << "lanes is an array";
    EXPECT_FALSE(f.store.setItemField(pk, QStringLiteral("lanes"),
                                      QStringLiteral("[1]"), &err))
        << "lanes is an array of STRINGS";

    // A refusal must not have written anything.
    ASSERT_TRUE(q.exec());
    ASSERT_TRUE(q.next());
    EXPECT_EQ(q.value(0).toString().toStdString(), std::string(R"(["core"])"));
    EXPECT_EQ(q.value(2).toString().toStdString(), std::string(R"({"a":2,"b":1})"));
}

// INV-14 leg (a) — below the bound NOTHING is evicted.
TEST(RoadmapStoreSchema, Inv14LosslessBelowTheCap) {
    Fixture f(1024 * 1024);  // generous: 60 small revisions sit well below it
    QString err;
    ASSERT_TRUE(f.store.open(&err)) << err.toStdString();
    const qint64 p = f.project(QStringLiteral("alpha"));
    const qint64 s = f.section(p);
    const qint64 pk = f.item(p, s, QStringLiteral("A-1"), 0);

    for (int i = 0; i < 60; ++i) {
        const QString at = QStringLiteral("2026-07-30T09:15:00Z");
        ASSERT_TRUE(f.store.appendHistory(pk, at, i, QStringLiteral("status"),
                                          QStringLiteral("planned"),
                                          QStringLiteral("shipped"), &err))
            << "revision " << i << ": " << err.toStdString();
    }

    QSqlQuery q(RoadmapStoreTestAccess::db(f.store));
    ASSERT_TRUE(q.exec(QStringLiteral("SELECT COUNT(*) FROM history")));
    ASSERT_TRUE(q.next());
    EXPECT_EQ(q.value(0).toInt(), 60)
        << "a per-item cap evicting oldest-first destroys the only copy of what "
           "the model's section 6 says the export exists to preserve";
}

// INV-14 leg (b) — AT the bound the history write fails and REPORTS, while the
// item write it accompanies still succeeds.
TEST(RoadmapStoreSchema, Inv14AtCapRefusesAndReports) {
    Fixture f(64);  // tiny: a couple of revisions crosses it
    QString err;
    ASSERT_TRUE(f.store.open(&err)) << err.toStdString();
    const qint64 p = f.project(QStringLiteral("alpha"));
    const qint64 s = f.section(p);
    const qint64 pk = f.item(p, s, QStringLiteral("A-1"), 0);

    int accepted = 0;
    bool refused = false;
    for (int i = 0; i < 20 && !refused; ++i) {
        err.clear();
        if (f.store.appendHistory(pk, QStringLiteral("2026-07-30T09:15:00Z"), i,
                                  QStringLiteral("status"), QStringLiteral("planned"),
                                  QStringLiteral("shipped"), &err))
            ++accepted;
        else
            refused = true;
    }
    EXPECT_TRUE(refused) << "the cap must eventually refuse";
    EXPECT_GT(accepted, 0) << "writes below the cap must succeed";
    EXPECT_FALSE(err.isEmpty())
        << "the refusal must REPORT — a silently dropped revision is "
           "indistinguishable from one that never happened";

    // The item write it accompanies still succeeds.
    err.clear();
    EXPECT_TRUE(f.store.setItemField(pk, QStringLiteral("status"),
                                     QStringLiteral("shipped"), &err))
        << err.toStdString();
}

// INV-17 — the store and BOTH WAL sidecars are 0600, asserted with the
// connection still open after a write (it is the write that creates them).
TEST(RoadmapStoreSchema, Inv17StoreAndSidecarsAreOwnerOnly) {
    Fixture f;
    QString err;
    ASSERT_TRUE(f.store.open(&err)) << err.toStdString();
    const qint64 p = f.project(QStringLiteral("alpha"));
    f.section(p);  // a committed write, so -wal / -shm exist

    const QString base = f.store.path();
    const int want = 0600;
    for (const QString &suffix :
         {QString(), QStringLiteral("-wal"), QStringLiteral("-shm")}) {
        const QString path = base + suffix;
        ASSERT_TRUE(QFile::exists(path))
            << path.toStdString()
            << " must exist — a write through an OPEN WAL connection creates the "
               "sidecars; a checkpoint does not, and closing deletes them";
        EXPECT_EQ(fileMode(path), want)
            << path.toStdString()
            << " must be 0600 — the sidecars carry the same content, including "
               "visibility:internal items";
    }
}

// INV-20 — every item is filed exactly once.
TEST(RoadmapStoreSchema, Inv20ItemFiledExactlyOnce) {
    Fixture f;
    QString err;
    ASSERT_TRUE(f.store.open(&err)) << err.toStdString();
    const qint64 p = f.project(QStringLiteral("alpha"));
    const qint64 s = f.section(p);
    const qint64 pk = f.item(p, s, QStringLiteral("A-1"), 0);

    // (a) exactly one element, in the section written to.
    QSqlQuery q(RoadmapStoreTestAccess::db(f.store));
    q.prepare(QStringLiteral(
        "SELECT COUNT(*), MIN(section_id) FROM element WHERE kind = 'item' AND item_pk = ?"));
    q.addBindValue(pk);
    ASSERT_TRUE(q.exec());
    ASSERT_TRUE(q.next());
    EXPECT_EQ(q.value(0).toInt(), 1);
    EXPECT_EQ(q.value(1).toLongLong(), s);

    // (b) a SECOND filing is refused by elem_item_uq. A section_id column on
    // item could not express this at all.
    QSqlQuery dup(RoadmapStoreTestAccess::db(f.store));
    dup.prepare(QStringLiteral(
        "INSERT INTO element (section_id, position, kind, item_pk) VALUES (?, 77, 'item', ?)"));
    dup.addBindValue(s);
    dup.addBindValue(pk);
    EXPECT_FALSE(dup.exec()) << "an item must not be filed twice";

    // (c) a failed element insert rolls the ITEM back — no unfiled item
    // survives. Position 0 is taken, so UNIQUE(section_id, position) fails the
    // element while the item insert has already succeeded in the same tx.
    RoadmapStore::ItemWrite w;
    w.projectId = p;
    w.sectionId = s;
    w.position = 0;  // collides
    w.id = QStringLiteral("A-2");
    w.status = QStringLiteral("planned");
    w.headline = QStringLiteral("h");
    w.kind = QStringLiteral("implement");
    w.source = QStringLiteral("test");
    err.clear();
    EXPECT_FALSE(f.store.putItem(w, &err).has_value());

    QSqlQuery orphan(RoadmapStoreTestAccess::db(f.store));
    ASSERT_TRUE(orphan.exec(QStringLiteral("SELECT COUNT(*) FROM item WHERE id = 'A-2'")));
    ASSERT_TRUE(orphan.next());
    EXPECT_EQ(orphan.value(0).toInt(), 0)
        << "a failed element insert must roll the item back, or an unfiled item "
           "survives — which is what the removed NOT NULL column used to prevent";
}

// --- ANTS-3765's four STORE-surface invariants -------------------------------
// Filed here with the rest of ANTS-3756's write-path invariants rather than in
// the migration directory, because they constrain store methods.
//
// They are ANTS-3765 INV-7/8/9/10 in that spec and INV-22/23/24/25 in
// ANTS-3756's own list, which is the numbering used here: this directory
// already tests ANTS-3756's INV-7, INV-8 and INV-10, all three of which mean
// something else entirely, so carrying the migration spec's numbers into these
// test names would leave two permanent meanings for one label.

// INV-22 (ANTS-3765 INV-7) — begin() refuses to nest, and reports.
TEST(RoadmapStoreSchema, Inv22BeginRefusesToNest) {
    Fixture f;
    QString err;
    ASSERT_TRUE(f.store.open(&err)) << err.toStdString();
    const qint64 p = f.project(QStringLiteral("alpha"));
    const qint64 s = f.section(p);

    ASSERT_TRUE(f.store.begin(&err)) << err.toStdString();
    EXPECT_TRUE(f.store.inTransaction());

    const qint64 pk = f.item(p, s, QStringLiteral("A-1"), 0);

    err.clear();
    EXPECT_FALSE(f.store.begin(&err))
        << "a nested begin() must refuse — a no-op here would make the caller's "
           "commit() end a transaction it did not open";
    EXPECT_FALSE(err.isEmpty()) << "the refusal must REPORT";
    EXPECT_TRUE(f.store.inTransaction())
        << "a refused begin() must leave the open transaction alone";

    // The first transaction is still the live one, and still commits its writes.
    err.clear();
    EXPECT_TRUE(f.store.commit(&err)) << err.toStdString();
    EXPECT_FALSE(f.store.inTransaction());

    QSqlQuery q(RoadmapStoreTestAccess::db(f.store));
    q.prepare(QStringLiteral("SELECT COUNT(*) FROM item WHERE item_pk = ?"));
    q.addBindValue(pk);
    ASSERT_TRUE(q.exec());
    ASSERT_TRUE(q.next());
    EXPECT_EQ(q.value(0).toInt(), 1)
        << "the first transaction's writes must survive its own commit";

    // commit()/rollback() with none open refuse rather than silently succeeding.
    err.clear();
    EXPECT_FALSE(f.store.commit(&err)) << "commit() with no transaction open";
    EXPECT_FALSE(err.isEmpty());
    err.clear();
    EXPECT_FALSE(f.store.rollback(&err)) << "rollback() with no transaction open";
    EXPECT_FALSE(err.isEmpty());
}

// INV-23 (ANTS-3765 INV-8) — putItem() is atomic with or without an enclosing
// transaction, and never rolls back one it does not own.
TEST(RoadmapStoreSchema, Inv23PutItemNeverRollsBackATransactionItDoesNotOwn) {
    Fixture f;
    QString err;
    ASSERT_TRUE(f.store.open(&err)) << err.toStdString();
    const qint64 p = f.project(QStringLiteral("alpha"));
    const qint64 s = f.section(p);

    // (a) the standalone case: no transaction open, so putItem owns and commits
    // its own, and leaves none open behind it.
    const qint64 standalone = f.item(p, s, QStringLiteral("A-1"), 0);
    EXPECT_GT(standalone, 0);
    EXPECT_FALSE(f.store.inTransaction());

    // (b) inside a transaction the caller rolls back: neither the item nor its
    // element row survives.
    ASSERT_TRUE(f.store.begin(&err)) << err.toStdString();
    const qint64 inner = f.item(p, s, QStringLiteral("A-2"), 1);
    EXPECT_GT(inner, 0);
    ASSERT_TRUE(f.store.rollback(&err)) << err.toStdString();

    QSqlQuery gone(RoadmapStoreTestAccess::db(f.store));
    ASSERT_TRUE(gone.exec(QStringLiteral("SELECT COUNT(*) FROM item WHERE id = 'A-2'")));
    ASSERT_TRUE(gone.next());
    EXPECT_EQ(gone.value(0).toInt(), 0) << "putItem() must not commit inside a "
                                           "caller's transaction";
    QSqlQuery goneElem(RoadmapStoreTestAccess::db(f.store));
    ASSERT_TRUE(goneElem.exec(QStringLiteral(
        "SELECT COUNT(*) FROM element WHERE position = 1 AND kind = 'item'")));
    ASSERT_TRUE(goneElem.next());
    EXPECT_EQ(goneElem.value(0).toInt(), 0) << "nor its element row";

    // (c) the leg that matters — a FAILING putItem inside an open transaction
    // must not abort the caller's transaction from the inside. Without this,
    // load() carries on believing it is in a transaction, every later write
    // autocommits and PERSISTS, and the report says the load was clean.
    ASSERT_TRUE(f.store.begin(&err)) << err.toStdString();
    RoadmapStore::ItemWrite bad;
    bad.projectId = p;
    bad.sectionId = s;
    bad.position = 0;             // collides with A-1: UNIQUE (section_id, position)
    bad.id = QStringLiteral("A-3");
    bad.status = QStringLiteral("planned");
    bad.headline = QStringLiteral("h");
    bad.kind = QStringLiteral("implement");
    bad.source = QStringLiteral("test");
    err.clear();
    EXPECT_FALSE(f.store.putItem(bad, &err).has_value());
    EXPECT_FALSE(err.isEmpty());
    EXPECT_TRUE(f.store.inTransaction())
        << "a failed putItem() must leave the caller's transaction OPEN — an "
           "internal ROLLBACK here silently drops every later write into "
           "autocommit, where it persists";

    // The caller's own unwind is what must be observed, and it must still work.
    const qint64 after = f.item(p, s, QStringLiteral("A-4"), 2);
    EXPECT_GT(after, 0);
    ASSERT_TRUE(f.store.rollback(&err)) << err.toStdString();

    QSqlQuery survivors(RoadmapStoreTestAccess::db(f.store));
    ASSERT_TRUE(survivors.exec(QStringLiteral("SELECT COUNT(*) FROM item")));
    ASSERT_TRUE(survivors.next());
    EXPECT_EQ(survivors.value(0).toInt(), 1)
        << "only the standalone item may survive: the write after the failure "
           "must have been rolled back by the CALLER's rollback()";
}

// INV-24 (ANTS-3765 INV-9) — the two JSON-writing methods store canonical JSON;
// the two prose-writing ones store their text verbatim.
TEST(RoadmapStoreSchema, Inv24JsonWritersCanonicaliseAndProseWritersDoNot) {
    Fixture f;
    QString err;
    ASSERT_TRUE(f.store.open(&err)) << err.toStdString();
    const qint64 p = f.project(QStringLiteral("alpha"));
    const qint64 s = f.section(p);

    // setLegend() — canonical: keys sorted, no whitespace.
    QJsonObject legend;
    legend.insert(QStringLiteral("b"), QStringLiteral("in progress"));
    legend.insert(QStringLiteral("a"), QStringLiteral("planned"));
    ASSERT_TRUE(f.store.setLegend(p, legend, &err)) << err.toStdString();

    QSqlQuery lq(RoadmapStoreTestAccess::db(f.store));
    lq.prepare(QStringLiteral("SELECT legend FROM project WHERE project_id = ?"));
    lq.addBindValue(p);
    ASSERT_TRUE(lq.exec());
    ASSERT_TRUE(lq.next());
    EXPECT_EQ(lq.value(0).toString().toStdString(),
              std::string(R"({"a":"planned","b":"in progress"})"));

    // addElement(kind='table') — canonical, from deliberately out-of-order input.
    ASSERT_TRUE(f.store.addElement(s, 0, QStringLiteral("table"),
                                   QStringLiteral(R"({ "rows": [["x"]], "header": ["h"] })"),
                                   &err))
        << err.toStdString();

    // addElement(kind='narration') — VERBATIM, even when the prose happens to
    // look like JSON. ANTS-3756 § 2.3 calls canonicalising prose undefined
    // rather than merely wasteful.
    const QString prose = QStringLiteral(R"({"b":1,"a":2}  trailing prose)");
    ASSERT_TRUE(f.store.addElement(s, 1, QStringLiteral("narration"), prose, &err))
        << err.toStdString();

    QSqlQuery eq(RoadmapStoreTestAccess::db(f.store));
    eq.prepare(QStringLiteral(
        "SELECT kind, payload FROM element WHERE section_id = ? ORDER BY position"));
    eq.addBindValue(s);
    ASSERT_TRUE(eq.exec());
    ASSERT_TRUE(eq.next());
    EXPECT_EQ(eq.value(0).toString().toStdString(), std::string("table"));
    EXPECT_EQ(eq.value(1).toString().toStdString(),
              std::string(R"({"header":["h"],"rows":[["x"]]})"));
    ASSERT_TRUE(eq.next());
    EXPECT_EQ(eq.value(0).toString().toStdString(), std::string("narration"));
    EXPECT_EQ(eq.value(1).toString().toStdString(), prose.toStdString())
        << "narration payload must round-trip byte for byte";

    // setSectionIntro() — prose, verbatim, likewise.
    const QString intro = QStringLiteral("  Two  spaces and {\"b\":1,\"a\":2}\n");
    ASSERT_TRUE(f.store.setSectionIntro(s, intro, &err)) << err.toStdString();
    QSqlQuery iq(RoadmapStoreTestAccess::db(f.store));
    iq.prepare(QStringLiteral("SELECT intro FROM section WHERE section_id = ?"));
    iq.addBindValue(s);
    ASSERT_TRUE(iq.exec());
    ASSERT_TRUE(iq.next());
    EXPECT_EQ(iq.value(0).toString().toStdString(), intro.toStdString());
}

// INV-25 (ANTS-3765 INV-10) — addElement() cannot file an item and fileItem()
// cannot double-file one, so putItem()/fileItem() stay the only filing paths.
TEST(RoadmapStoreSchema, Inv25FilingPathsAreClosed) {
    Fixture f;
    QString err;
    ASSERT_TRUE(f.store.open(&err)) << err.toStdString();
    const qint64 p = f.project(QStringLiteral("alpha"));
    const qint64 s = f.section(p);
    const qint64 pk = f.item(p, s, QStringLiteral("A-1"), 0);

    // addElement() refuses kind='item' OUTRIGHT — it has no item_pk parameter,
    // so it could not produce a well-formed filing even if it tried.
    //
    // The assertion is on the refusal's SHAPE, not merely on its existence, and
    // that is forced by the DDL: `CHECK ((kind='item') = (item_pk IS NOT NULL))`
    // refuses this insert too, so a method that passed `kind` straight through
    // would also return false. What distinguishes them is which layer spoke —
    // a misuse of the API, or a constraint violation the caller now has to
    // parse — so the error text is where the invariant is observable.
    err.clear();
    EXPECT_FALSE(f.store.addElement(s, 1, QStringLiteral("item"),
                                    QStringLiteral("payload"), &err));
    EXPECT_TRUE(err.contains(QStringLiteral("cannot file an item")))
        << "must be refused by addElement() as a misuse, not by the DDL CHECK "
           "as a constraint violation; got: " << err.toStdString();

    // fileItem() refuses an item that is already filed — same reasoning:
    // elem_item_uq also catches it, as a constraint violation rather than a
    // reported refusal.
    err.clear();
    EXPECT_FALSE(f.store.fileItem(pk, s, 1, &err));
    EXPECT_TRUE(err.contains(QStringLiteral("already filed")))
        << "must be refused by fileItem()'s own check; got: " << err.toStdString();

    // unfileItem() is the inverse and the only way back: it removes the filing
    // of ONE item without touching the section's other element rows, which is
    // what the rebuild needs for an item whose stored section the plan no
    // longer carries.
    ASSERT_TRUE(f.store.addElement(s, 9, QStringLiteral("narration"),
                                   QStringLiteral("keep me"), &err))
        << err.toStdString();
    ASSERT_TRUE(f.store.unfileItem(pk, &err)) << err.toStdString();

    QSqlQuery kept(RoadmapStoreTestAccess::db(f.store));
    kept.prepare(QStringLiteral("SELECT COUNT(*) FROM element WHERE section_id = ?"));
    kept.addBindValue(s);
    ASSERT_TRUE(kept.exec());
    ASSERT_TRUE(kept.next());
    EXPECT_EQ(kept.value(0).toInt(), 1)
        << "unfileItem() must take the item's filing and nothing else — the "
           "narration row in the same section is payload nothing re-inserts";

    // ANTS-3760 — fileItem() refuses a section in another project, as
    // putItem() does ("Items are never global"). No schema constraint catches
    // it, so without the method's own check the row would simply land.
    const qint64 otherP = f.project(QStringLiteral("beta"));
    const qint64 otherS = f.section(otherP);
    err.clear();
    EXPECT_FALSE(f.store.fileItem(pk, otherS, 1, &err))
        << "fileItem() filed an item in another project's section";
    EXPECT_TRUE(err.contains(QStringLiteral("not in project")))
        << "must be refused by fileItem()'s own same-project check; got: "
        << err.toStdString();

    // And fileItem() FILES an item that is not filed — the case § 2.6's element
    // rebuild needs and the whole reason the method exists.
    err.clear();
    ASSERT_TRUE(f.store.fileItem(pk, s, 3, &err)) << err.toStdString();

    QSqlQuery q(RoadmapStoreTestAccess::db(f.store));
    q.prepare(QStringLiteral(
        "SELECT COUNT(*), MIN(position) FROM element WHERE kind = 'item' AND item_pk = ?"));
    q.addBindValue(pk);
    ASSERT_TRUE(q.exec());
    ASSERT_TRUE(q.next());
    EXPECT_EQ(q.value(0).toInt(), 1);
    EXPECT_EQ(q.value(1).toInt(), 3);
}

// ============================================================================
// ANTS-3782 — section.source_path: the column, its writer and its reader.
// Numbered from 26, past ANTS-3756's highest, so no bare Inv<N> in this file
// resolves two ways (that spec already has an INV-15).
// ============================================================================

// -------------------------------------------------------- ANTS-3782 INV-26 --
// The column is reachable through the TYPED surface, for both the NULL and the
// path case. Asserted against raw SQL, never a round-trip through the writer: a
// writer compared with its own idea of the value cannot distinguish a stored
// value from a default, which is the ANTS-3767 failure one column along.
TEST(RoadmapStoreSchema, Inv26SourcePathReadableThroughSectionRow) {
    Fixture f;
    QString err;
    ASSERT_TRUE(f.store.open(&err)) << err.toStdString();
    const qint64 pid = f.project(QStringLiteral("p"));

    const auto live = f.store.addSection(pid, QStringLiteral("live"),
                                         QStringLiteral("Live"), 2, 0,
                                         std::nullopt, &err);
    ASSERT_TRUE(live.has_value()) << err.toStdString();
    const auto arch = f.store.addSection(pid, QStringLiteral("0-6-features"),
                                         QStringLiteral("Features"), 3, 1,
                                         std::nullopt, &err);
    ASSERT_TRUE(arch.has_value()) << err.toStdString();

    // A section with no source written at all keeps the DDL NULL...
    auto row = f.store.readSection(*live, &err);
    ASSERT_TRUE(row.has_value()) << err.toStdString();
    EXPECT_FALSE(row->sourcePath.has_value())
        << "INV-26: an unwritten column reads back as nullopt, which is exactly "
           "what the live roadmap means — so no backfill is ever needed";

    // ...and one written explicitly reads back byte for byte.
    const QString rel = QStringLiteral("docs/roadmap/0.6.md");
    ASSERT_TRUE(f.store.setSectionSource(*arch, rel, &err)) << err.toStdString();
    row = f.store.readSection(*arch, &err);
    ASSERT_TRUE(row.has_value()) << err.toStdString();
    ASSERT_TRUE(row->sourcePath.has_value())
        << "INV-26: breaks when SectionRow gains the field but readSection()'s "
           "SELECT does not — every row then reads back nullopt, and the "
           "live-roadmap leg PASSES while this one fails";
    EXPECT_EQ(*row->sourcePath, rel);

    // The oracle is raw SQL, not the writer.
    QSqlQuery q(RoadmapStoreTestAccess::db(f.store));
    ASSERT_TRUE(q.exec(QStringLiteral(
        "SELECT source_path FROM section WHERE slug = '0-6-features'")));
    ASSERT_TRUE(q.next());
    EXPECT_EQ(q.value(0).toString(), rel);
    ASSERT_TRUE(q.exec(QStringLiteral(
        "SELECT source_path IS NULL FROM section WHERE slug = 'live'")));
    ASSERT_TRUE(q.next());
    EXPECT_EQ(q.value(0).toInt(), 1) << "SQL NULL, not the empty string";

    // Writing nullopt back returns the row to the live-roadmap state.
    ASSERT_TRUE(f.store.setSectionSource(*arch, std::nullopt, &err))
        << err.toStdString();
    row = f.store.readSection(*arch, &err);
    ASSERT_TRUE(row.has_value());
    EXPECT_FALSE(row->sourcePath.has_value())
        << "a rotated section that becomes live again must clear to NULL";
}

// An ENGAGED optional holding an empty string stores '', and does NOT fold to
// NULL the way setSectionIntro() deliberately does. Folding would make
// "unplaceable, stored anyway" indistinguishable from "the live roadmap".
TEST(RoadmapStoreSchema, Inv26EmptySourcePathIsNotFoldedToNull) {
    Fixture f;
    QString err;
    ASSERT_TRUE(f.store.open(&err)) << err.toStdString();
    const qint64 pid = f.project(QStringLiteral("p"));
    const auto sid = f.store.addSection(pid, QStringLiteral("s"),
                                        QStringLiteral("S"), 2, 0, std::nullopt, &err);
    ASSERT_TRUE(sid.has_value()) << err.toStdString();

    ASSERT_TRUE(f.store.setSectionSource(*sid, QString(), &err)) << err.toStdString();
    const auto row = f.store.readSection(*sid, &err);
    ASSERT_TRUE(row.has_value()) << err.toStdString();
    ASSERT_TRUE(row->sourcePath.has_value())
        << "INV-26: breaks when this method inherits setSectionIntro()'s "
           "empty-to-NULL fold — '' is a meaningless INTRO and a WRONG source "
           "path, and collapsing them loses the one distinction std::optional "
           "is here to carry";
    EXPECT_TRUE(row->sourcePath->isEmpty());
}

// ------------------------------- ANTS-3782 INV-27 / ANTS-3796 INV-6 --------
// This change does not move the schema version. ANTS-3796 INV-6 is the same
// assertion for section.position and rides on this test rather than
// duplicating it — the argument is identical (no store is reachable from
// user-facing code, so a bump would manufacture an upgrade case nothing
// implements in order to migrate zero stores), and a second copy would be a
// second thing to keep true.
//
// ANTS-3796's INV-6 deliberately drops the leg ANTS-3782's carried, that the
// three export goldens still import: that cannot hold across ANTS-3796,
// because the record shape is what changed and § 4 regenerates them.
//
// **The `kSchemaVersion == 1` leg is RETIRED (ANTS-3815).** That bump is the one
// this test's old message named as entitled to move the constant, and it was made
// deliberately, together with the rung that climbs to it. The name stays: it is a
// handle cited from two specs' invariants (ANTS-3782 INV-27, ANTS-3796 INV-6) and
// renaming it strands both, so it becomes historical exactly as
// `Inv8DdlBuiltAndClimbedStoresMatch` already is. What survives is the leg that
// was always the load-bearing one — a store this build CREATES is stamped with
// this build's version, whatever that version is.
TEST(RoadmapStoreSchema, Inv27SchemaVersionStillOne) {
    Fixture f;
    QString err;
    ASSERT_TRUE(f.store.open(&err)) << err.toStdString();
    QSqlQuery q(RoadmapStoreTestAccess::db(f.store));
    ASSERT_TRUE(q.exec(QStringLiteral("PRAGMA user_version")));
    ASSERT_TRUE(q.next());
    EXPECT_EQ(q.value(0).toInt(), RoadmapStore::kSchemaVersion)
        << "a store this build creates must be stamped with this build's version";
}

// ------------------------------------------- ANTS-3815 INV-1 ---------------
// project.source_format exists as TEXT NOT NULL DEFAULT '' with a CHECK admitting
// exactly '' and detectRoadmapFormat()'s three dialects.
//
// This test builds through the DDL and NEVER climbs, which is why a defective
// RUNG leaves it green — that mutation is ANTS-3815 INV-4's to catch, in
// roadmap_store_upgrade.
TEST(RoadmapStoreSchema, Ants3815Inv1SourceFormatColumn) {
    Fixture f;
    QString err;
    ASSERT_TRUE(f.store.open(&err)) << err.toStdString();

    // (a) declared shape. `dflt_value` holds the default EXPRESSION, not an empty
    // string: for DEFAULT '' it is the two-character SQL text '' — measured,
    // quote(dflt_value) returns ''''''. Asserting an empty string here would be
    // unsatisfiable against a correct column.
    bool found = false;
    {
        QSqlQuery q(RoadmapStoreTestAccess::db(f.store));
        ASSERT_TRUE(q.exec(QStringLiteral("PRAGMA table_info(project)")));
        while (q.next()) {
            if (q.value(1).toString() != QStringLiteral("source_format"))
                continue;
            found = true;
            EXPECT_EQ(q.value(2).toString().toStdString(), std::string("TEXT"));
            EXPECT_EQ(q.value(3).toInt(), 1) << "the column must be NOT NULL";
            EXPECT_EQ(q.value(4).toString().toStdString(), std::string("''"))
                << "dflt_value is the default expression, so DEFAULT '' reads as "
                   "the two-character text ''";
        }
    }
    ASSERT_TRUE(found) << "project has no source_format column";

    // (b) the CHECK. The row is INSERTED FIRST, and that is not incidental: an
    // UPDATE matching no row SUCCEEDS in SQLite — the very behaviour
    // setProjectSourceFormat() checks numRowsAffected() for — so against the empty
    // project table a fresh store starts with, this leg would be vacuously green.
    const qint64 pid = f.project(QStringLiteral("p"));
    ASSERT_GT(pid, 0);

    for (const QString &ok : {QStringLiteral(""), QStringLiteral("ants-v1"),
                              QStringLiteral("github-task-list"),
                              QStringLiteral("pass-headings")}) {
        EXPECT_TRUE(f.store.setProjectSourceFormat(pid, ok, &err))
            << ok.toStdString() << ": " << err.toStdString();
    }

    err.clear();
    EXPECT_FALSE(f.store.setProjectSourceFormat(pid, QStringLiteral("klingon"), &err))
        << "the CHECK must refuse a format outside detectRoadmapFormat()'s range";
    EXPECT_FALSE(err.isEmpty()) << "a refusal must carry its reason";

    // The refused write left the last accepted value in place.
    const auto row = f.store.readProject(pid, &err);
    ASSERT_TRUE(row.has_value()) << err.toStdString();
    EXPECT_EQ(row->sourceFormat.toStdString(), std::string("pass-headings"));
}

// ANTS-6649 row 1336 — an UPDATE matching no row succeeds in SQLite, so each
// setter checks that it wrote one row, as setProjectSourceFormat() does. A
// project exists, so the missing row is the only reason to refuse.
TEST(RoadmapStoreSchema, Ants6649SettersRefuseAMissingRow) {
    Fixture f;
    QString err;
    ASSERT_TRUE(f.store.open(&err)) << err.toStdString();
    ASSERT_GT(f.project(QStringLiteral("p")), 0);
    constexpr qint64 kNone = 999999;

    const auto refuses = [&](const char *what, auto &&call) {
        err.clear();
        EXPECT_FALSE(call()) << what << " claimed a write to a missing row";
        EXPECT_FALSE(err.isEmpty()) << what << ": a refusal must carry its reason";
    };
    refuses("setSectionSource", [&] {
        return f.store.setSectionSource(kNone, QStringLiteral("x.md"), &err); });
    refuses("setSectionSlug", [&] {
        return f.store.setSectionSlug(kNone, QStringLiteral("s"), &err); });
    refuses("setSectionIntro", [&] {
        return f.store.setSectionIntro(kNone, QStringLiteral("intro"), &err); });
    refuses("updateSection", [&] {
        return f.store.updateSection(kNone, QStringLiteral("T"), 2, 0, std::nullopt, &err); });
    refuses("setLegend", [&] {
        return f.store.setLegend(kNone, QJsonObject{{QStringLiteral("planned"),
                                                     QStringLiteral("Planned")}}, &err); });
    refuses("reassignItemId", [&] {
        return f.store.reassignItemId(kNone, QStringLiteral("P-1"), &err); });
    ASSERT_TRUE(f.store.begin(&err)) << err.toStdString();
    refuses("setFeedbackExportSha", [&] {
        return f.store.setFeedbackExportSha(kNone, QStringLiteral("ab"), &err); });
    f.store.rollback();
}

// ANTS-6965 — setElementPayload() checks the row exists, then writes outside a
// transaction, so the row can be gone by the UPDATE. A temp trigger makes the
// UPDATE match nothing, as a delete from another connection would: RAISE(IGNORE)
// drops the row's change without an error, so only a check that the UPDATE
// wrote one row can see it.
TEST(RoadmapStoreSchema, Ants6965SetElementPayloadRefusesAVanishedRow) {
    Fixture f;
    QString err;
    ASSERT_TRUE(f.store.open(&err)) << err.toStdString();
    const qint64 sid = f.section(f.project(QStringLiteral("p")));
    ASSERT_TRUE(f.store.addElement(sid, 0, QStringLiteral("narration"),
                                   QStringLiteral("before"), &err))
        << err.toStdString();
    QSqlQuery q(RoadmapStoreTestAccess::db(f.store));
    ASSERT_TRUE(q.exec(QStringLiteral(
        "CREATE TEMP TRIGGER elem_vanish BEFORE UPDATE ON element BEGIN "
        "SELECT RAISE(IGNORE); END")))
        << q.lastError().text().toStdString();

    err.clear();
    EXPECT_FALSE(f.store.setElementPayload(sid, 0, QStringLiteral("after"), &err))
        << "an UPDATE that wrote no row was reported as a write";
    EXPECT_EQ(err.toStdString(), QStringLiteral("no element at section %1 position 0")
                                     .arg(sid).toStdString());
}

// ANTS-6649 row 1339 — a prefix may end in `-<digits>` (`ANTS-99`), and its
// ids then match `ANTS-[0-9]*`. Only an all-digit suffix counts toward ANTS.
TEST(RoadmapStoreSchema, Ants6649LongerPrefixDoesNotFeedShorterOnesFloor) {
    Fixture f;
    QString err;
    ASSERT_TRUE(f.store.open(&err)) << err.toStdString();
    const qint64 pid = f.project(QStringLiteral("p"));
    const qint64 sid = f.section(pid);
    f.item(pid, sid, QStringLiteral("ANTS-0003"), 0);
    f.item(pid, sid, QStringLiteral("ANTS-99-0001"), 1);
    f.item(pid, sid, QStringLiteral("ANTS-S0004"), 2);
    f.item(pid, sid, QStringLiteral("ANTS-S7-0001"), 3);
    EXPECT_EQ(f.store.maxAllocatedId(pid, QStringLiteral("ANTS"), &err).value_or(-1), 3);
    EXPECT_EQ(f.store.maxSynthesisedId(pid, QStringLiteral("ANTS"), &err).value_or(-1), 4);
    EXPECT_EQ(f.store.maxAllocatedId(pid, QStringLiteral("ANTS-99"), &err).value_or(-1), 1);
}

// ANTS-6733 L14-19 — a failed duplicate check is a failure, not "no duplicate".
// A temp view shadows `relationship` for this connection: reading it raises an
// integer overflow, and an INSTEAD OF trigger accepts the insert and does
// nothing, so only the check fails. The trigger body is a bare SELECT because
// older SQLite refuses a qualified table name inside a trigger.
TEST(RoadmapStoreSchema, Ants6733FailedDuplicateCheckRefuses) {
    Fixture f;
    QString err;
    ASSERT_TRUE(f.store.open(&err)) << err.toStdString();
    const qint64 pid = f.project(QStringLiteral("p"));
    const qint64 sid = f.section(pid);
    const qint64 a = f.item(pid, sid, QStringLiteral("P-0001"), 0);
    const qint64 b = f.item(pid, sid, QStringLiteral("P-0002"), 1);
    QSqlQuery q(RoadmapStoreTestAccess::db(f.store));
    ASSERT_TRUE(q.exec(QStringLiteral(
        "CREATE TEMP VIEW relationship(type, src_pk, dst_pk) AS "
        "SELECT 'relates-to', abs(-9223372036854775807 - 1), 0")))
        << q.lastError().text().toStdString();
    ASSERT_TRUE(q.exec(QStringLiteral(
        "CREATE TEMP TRIGGER rel_through INSTEAD OF INSERT ON relationship BEGIN "
        "SELECT 1; END")))
        << q.lastError().text().toStdString();

    err.clear();
    EXPECT_FALSE(f.store.relateItems(QStringLiteral("relates-to"), a, b, &err))
        << "a duplicate check that failed was read as no duplicate";
    EXPECT_FALSE(err.isEmpty());
}

// ANTS-6649 row 1340 — fileItem() names what is missing, rather than calling a
// missing section or item a project mismatch with "project -1".
TEST(RoadmapStoreSchema, Ants6649FileItemNamesAMissingRow) {
    Fixture f;
    QString err;
    ASSERT_TRUE(f.store.open(&err)) << err.toStdString();
    const qint64 pid = f.project(QStringLiteral("p"));
    const qint64 sid = f.section(pid);
    const qint64 pk = f.item(pid, sid, QStringLiteral("P-0001"), 0);
    {   // unfile it, so the already-filed check is not what refuses
        QSqlQuery q(RoadmapStoreTestAccess::db(f.store));
        q.prepare(QStringLiteral("DELETE FROM element WHERE item_pk = ?"));
        q.addBindValue(pk);
        ASSERT_TRUE(q.exec()) << q.lastError().text().toStdString();
    }

    err.clear();
    EXPECT_FALSE(f.store.fileItem(pk, 999999, 0, &err));
    EXPECT_EQ(err, QStringLiteral("no section 999999")) << err.toStdString();
    err.clear();
    EXPECT_FALSE(f.store.fileItem(999999, sid, 0, &err));
    EXPECT_EQ(err, QStringLiteral("no item 999999")) << err.toStdString();
}

// ANTS-4503 — the history cap is documented in BYTES everywhere (the ctor
// argument, historyCapBytes(), ANTS_HISTORY_CAP_BYTES, and appendHistory's own
// refusal message) while three different units were being counted:
//
//   SQLite length()   — characters
//   QString::size()   — UTF-16 code units
//   what is claimed   — UTF-8 bytes
//
// They agree on ASCII and diverge on everything else, and this corpus is full of
// emoji status markers, em dashes and non-Latin text. Not a live bug — both
// sides of the comparison used one unit, so the cap functioned — but it enforced
// a size several times the one it names.
//
// The fixture is deliberately three-way: "status" is ASCII (6 of each unit),
// U+1F4CB is 4 bytes / 2 UTF-16 units / 1 character, and U+2705 is 3 / 1 / 1. Any
// two units being confused gives a different total, so no wrong unit passes.
TEST(RoadmapStoreSchema, Ants4503HistoryIsMeasuredInUtf8Bytes) {
    Fixture f(1024 * 1024);
    QString err;
    ASSERT_TRUE(f.store.open(&err)) << err.toStdString();
    const qint64 p  = f.project(QStringLiteral("alpha"));
    const qint64 s  = f.section(p);
    const qint64 pk = f.item(p, s, QStringLiteral("A-1"), 0);

    const QString field = QStringLiteral("status");         // 6 bytes
    const QString oldV  = QString::fromUtf8("\xF0\x9F\x93\x8B");  // U+1F4CB, 4 bytes
    const QString newV  = QString::fromUtf8("\xE2\x9C\x85");      // U+2705,  3 bytes
    ASSERT_TRUE(f.store.appendHistory(pk, QStringLiteral("2026-08-28T00:00:00Z"),
                                      0, field, oldV, newV, &err))
        << err.toStdString();

    const qint64 utf8 = field.toUtf8().size() + oldV.toUtf8().size()
                        + newV.toUtf8().size();
    ASSERT_EQ(utf8, 13) << "fixture drift: the three-way spread is the test";
    EXPECT_EQ(f.store.historyBytes(), utf8)
        << "historyBytes() must count UTF-8 bytes; SQLite length() would give 8 "
           "(characters) and QString::size() 9 (UTF-16 code units)";
}

// The stored measure and the in-advance predicate must count the same unit, or
// a caller asking "will this fit?" is answered about a different quantity than
// the one appendHistory then refuses on.
TEST(RoadmapStoreSchema, Ants4503CapPredicateUsesTheSameUnit) {
    const QString oldV = QString::fromUtf8("\xF0\x9F\x93\x8B");  // 4 bytes, 2 units
    // A cap that admits the UTF-16 measure but not the UTF-8 one, so the two
    // answers differ and only the byte reading refuses.
    Fixture f(10);
    QString err;
    ASSERT_TRUE(f.store.open(&err)) << err.toStdString();
    const qint64 p  = f.project(QStringLiteral("alpha"));
    const qint64 s  = f.section(p);
    const qint64 pk = f.item(p, s, QStringLiteral("A-1"), 0);

    // A stored row the units disagree on: "f" + U+1F4CB + "x" is 6 bytes and 4
    // UTF-16 units, so 5 more passes the cap of 10 in bytes only.
    ASSERT_TRUE(f.store.appendHistory(pk, QStringLiteral("2026-08-28T00:00:00Z"),
                                      0, QStringLiteral("f"), oldV, QStringLiteral("x"), &err))
        << err.toStdString();
    EXPECT_TRUE(f.store.historyWouldExceedCap(5))
        << "the stored total is not measured in UTF-8 bytes";

    // "kind" (4) + U+1F4CB (4) + U+1F4CB (4) = 12 bytes > 10; as UTF-16 units it
    // is 8 and would fit.
    EXPECT_TRUE(f.store.historyWouldExceedCap(
        QStringLiteral("kind").toUtf8().size() + oldV.toUtf8().size()
        + oldV.toUtf8().size()));
    EXPECT_FALSE(f.store.appendHistory(pk, QStringLiteral("2026-08-28T00:00:00Z"),
                                       0, QStringLiteral("kind"), oldV, oldV, &err))
        << "the write must refuse on the same unit the predicate answered on";
}

// ANTS-5046 — RoadmapStore::historyWouldExceedCap() calls historyBytes(),
// which sums the byte length of every history row, and appendHistory() calls
// it for EACH row it writes; the migration loader checks a second time after
// a refusal. So one migration costs (rows written × total history bytes),
// inside BEGIN IMMEDIATE on the machine-global store, on the single MCP
// worker. ANTS-3756 § 4 says the writer keeps a running total rather than
// re-summing per write.
//
// historyMeasureCount() is the observable — it counts calls to
// historyBytes(). Under a running total, one begin()...commit() spanning N
// appendHistory() calls measures the table AT MOST ONCE (the first call
// establishes the total; every later append only adds to it, never re-sums).
// Contract: spec.md INV-26 leg one.
TEST(RoadmapStoreSchema, Ants5046RunningTotalMeasuresAtMostOncePerTransaction) {
    Fixture f(1024 * 1024);  // generous cap: nothing here is meant to refuse
    QString err;
    ASSERT_TRUE(f.store.open(&err)) << err.toStdString();
    const qint64 p  = f.project(QStringLiteral("alpha"));
    const qint64 s  = f.section(p);
    const qint64 pk = f.item(p, s, QStringLiteral("A-1"), 0);

    ASSERT_TRUE(f.store.begin(&err)) << err.toStdString();
    const int before = f.store.historyMeasureCount();
    const int kRows = 5;
    for (int i = 0; i < kRows; ++i) {
        ASSERT_TRUE(f.store.appendHistory(pk, QStringLiteral("2026-09-11T00:00:00Z"), i,
                                          QStringLiteral("status"), QStringLiteral("planned"),
                                          QStringLiteral("shipped"), &err))
            << "revision " << i << ": " << err.toStdString();
    }
    const int after = f.store.historyMeasureCount();
    ASSERT_TRUE(f.store.commit(&err)) << err.toStdString();

    EXPECT_LE(after - before, 1)
        << "ANTS-3756 § 4: a running total measures once per transaction, not "
           "once per row — " << kRows
        << " appendHistory() calls inside one begin()...commit() raised "
           "historyMeasureCount() by "
        << (after - before) << ", expected at most 1";
}

// ANTS-5046 GUARD — already true today (historyBytes() re-sums the live
// table on every call, so its VALUE is always exact — only its cost is
// wrong). Whatever measurement strategy the fix uses, this must keep holding:
// the total across a transaction must stay exact — checked with a multi-byte
// UTF-8 value (an em dash) so a running total that drifted by counting
// characters or UTF-16 units instead of bytes would fail this too — and a
// write landing exactly on the cap is still refused. Contract: spec.md
// INV-26 leg two.
TEST(RoadmapStoreSchema, Ants5046RunningTotalStaysExactAndCapStillBinds) {
    const QString field = QStringLiteral("status");           // 6 bytes
    const QString oldV  = QString::fromUtf8("\xE2\x80\x94");  // U+2014 EM DASH, 3 bytes
    const QString newV  = QStringLiteral("shipped");          // 7 bytes
    const qint64 perRow = field.toUtf8().size() + oldV.toUtf8().size() + newV.toUtf8().size();
    ASSERT_EQ(perRow, 16);

    const int kRows = 5;
    // Cap fits exactly kRows rows and refuses the (kRows+1)th.
    Fixture f(perRow * kRows);
    QString err;
    ASSERT_TRUE(f.store.open(&err)) << err.toStdString();
    const qint64 p  = f.project(QStringLiteral("alpha"));
    const qint64 s  = f.section(p);
    const qint64 pk = f.item(p, s, QStringLiteral("A-1"), 0);

    ASSERT_TRUE(f.store.begin(&err)) << err.toStdString();
    for (int i = 0; i < kRows; ++i) {
        ASSERT_TRUE(f.store.appendHistory(pk, QStringLiteral("2026-09-11T00:00:00Z"), i,
                                          field, oldV, newV, &err))
            << "revision " << i << ": " << err.toStdString();
    }
    EXPECT_EQ(f.store.historyBytes(), perRow * kRows)
        << "the total must equal the exact UTF-8 byte sum of what was "
           "written, mid-transaction";

    err.clear();
    EXPECT_FALSE(f.store.appendHistory(pk, QStringLiteral("2026-09-11T00:00:00Z"), kRows,
                                       field, oldV, newV, &err))
        << "a write landing exactly on the cap must still be refused";
    EXPECT_FALSE(err.isEmpty());

    ASSERT_TRUE(f.store.commit(&err)) << err.toStdString();
    EXPECT_EQ(f.store.historyBytes(), perRow * kRows)
        << "the total after commit must still be exact — the refused row must "
           "not have been added to it";
}

// ANTS-5046 GUARD — deregisterProject() deletes a project's history rows
// inside the CALLER's open transaction when one is open. A write that only
// fits once those rows are gone must be judged against the post-delete
// total. Already true today (historyBytes() re-measures live on every call,
// so the delete is always visible to the next check); the fix must keep it
// true — a running-total cache the delete does not know to drop or adjust
// would keep refusing a write that now fits. Contract: spec.md INV-26 leg
// three.
TEST(RoadmapStoreSchema, Ants5046DeregisterInsideTransactionUnblocksTheCap) {
    const QString field = QStringLiteral("status");
    const QString oldV  = QStringLiteral("planned");
    const QString newV  = QStringLiteral("shipped");
    const qint64 perRow = field.toUtf8().size() + oldV.toUtf8().size()
                          + newV.toUtf8().size();  // 20

    Fixture f(perRow);  // room for exactly one row
    QString err;
    ASSERT_TRUE(f.store.open(&err)) << err.toStdString();

    const qint64 pOld  = f.project(QStringLiteral("old"));
    const qint64 sOld  = f.section(pOld);
    const qint64 pkOld = f.item(pOld, sOld, QStringLiteral("O-1"), 0);
    ASSERT_TRUE(f.store.appendHistory(pkOld, QStringLiteral("2026-09-11T00:00:00Z"), 0,
                                      field, oldV, newV, &err))
        << "fills the cap exactly: " << err.toStdString();

    const qint64 pNew  = f.project(QStringLiteral("new"));
    const qint64 sNew  = f.section(pNew);
    const qint64 pkNew = f.item(pNew, sNew, QStringLiteral("N-1"), 0);

    ASSERT_TRUE(f.store.begin(&err)) << err.toStdString();
    err.clear();
    EXPECT_FALSE(f.store.appendHistory(pkNew, QStringLiteral("2026-09-11T00:00:00Z"), 0,
                                       field, oldV, newV, &err))
        << "the cap is already full from the old project's row";

    RoadmapStore::DeregisterCounts counts;
    err.clear();
    ASSERT_TRUE(f.store.deregisterProject(pOld, QStringLiteral("2026-09-11T00:00:00Z"),
                                          &counts, &err)) << err.toStdString();
    EXPECT_EQ(counts.history, 1);

    err.clear();
    EXPECT_TRUE(f.store.appendHistory(pkNew, QStringLiteral("2026-09-11T00:00:00Z"), 0,
                                      field, oldV, newV, &err))
        << "the old project's history row is gone; the same write must now "
           "fit: " << err.toStdString();
    ASSERT_TRUE(f.store.commit(&err)) << err.toStdString();
}

// ANTS-6649 row 154 — the same leg for deleteItem(), which the migration's
// element rebuild calls inside its transaction: the item's history rows are
// gone, so a write that now fits must not be refused on a stale total.
TEST(RoadmapStoreSchema, Ants5046DeleteItemInsideTransactionUnblocksTheCap) {
    const QString field = QStringLiteral("status");
    const QString oldV  = QStringLiteral("planned");
    const QString newV  = QStringLiteral("shipped");
    const qint64 perRow = field.toUtf8().size() + oldV.toUtf8().size()
                          + newV.toUtf8().size();

    Fixture f(perRow);  // room for exactly one row
    QString err;
    ASSERT_TRUE(f.store.open(&err)) << err.toStdString();
    const qint64 p    = f.project(QStringLiteral("p"));
    const qint64 s    = f.section(p);
    const qint64 pkA  = f.item(p, s, QStringLiteral("P-1"), 0);
    const qint64 pkB  = f.item(p, s, QStringLiteral("P-2"), 1);
    ASSERT_TRUE(f.store.appendHistory(pkA, QStringLiteral("2026-11-10T00:00:00Z"), 0,
                                      field, oldV, newV, &err)) << err.toStdString();

    ASSERT_TRUE(f.store.begin(&err)) << err.toStdString();
    err.clear();
    EXPECT_FALSE(f.store.appendHistory(pkB, QStringLiteral("2026-11-10T00:00:00Z"), 0,
                                       field, oldV, newV, &err))
        << "the cap is full from P-1's row";
    err.clear();
    ASSERT_TRUE(f.store.deleteItem(pkA, &err)) << err.toStdString();
    err.clear();
    EXPECT_TRUE(f.store.appendHistory(pkB, QStringLiteral("2026-11-10T00:00:00Z"), 0,
                                      field, oldV, newV, &err))
        << "P-1 and its history are gone; the same write must now fit: "
        << err.toStdString();
    ASSERT_TRUE(f.store.commit(&err)) << err.toStdString();
}

// ANTS-5046 RED — a failed measurement is not "no history": historyBytes()
// must return std::nullopt, never an engaged 0, and historyWouldExceedCap()
// must fail CLOSED (refuse) rather than read nullopt as "nothing to compare
// against, so admit the write". Forces a REAL failure: no transaction is
// open on the primary connection, so a second connection on the same file
// can drop the `history` table out from under it and the SUM query then
// fails for real — not a mock, the same shape of failure a corrupted or
// mid-migration store would produce. Contract: spec.md INV-26 leg four.
TEST(RoadmapStoreSchema, Ants5046FailedMeasurementIsNotEmpty) {
    Fixture f(1024 * 1024);
    QString err;
    ASSERT_TRUE(f.store.open(&err)) << err.toStdString();
    const qint64 p  = f.project(QStringLiteral("alpha"));
    const qint64 s  = f.section(p);
    const qint64 pk = f.item(p, s, QStringLiteral("A-1"), 0);
    ASSERT_TRUE(f.store.appendHistory(pk, QStringLiteral("2026-09-11T00:00:00Z"), 0,
                                      QStringLiteral("status"), QStringLiteral("planned"),
                                      QStringLiteral("shipped"), &err))
        << err.toStdString();

    ASSERT_TRUE(f.store.historyBytes().has_value())
        << "sanity: the measure must succeed before it is made to fail for real";

    {
        const QString connName = QStringLiteral("ants5046-drop-history");
        QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), connName);
        db.setDatabaseName(f.dir.path() + QStringLiteral("/roadmap.sqlite"));
        ASSERT_TRUE(db.open()) << db.lastError().text().toStdString();
        QSqlQuery drop(db);
        ASSERT_TRUE(drop.exec(QStringLiteral("DROP TABLE history")))
            << drop.lastError().text().toStdString();
        db.close();
    }
    QSqlDatabase::removeDatabase(QStringLiteral("ants5046-drop-history"));

    const auto measured = f.store.historyBytes();
    EXPECT_FALSE(measured.has_value())
        << "a SUM over a table that no longer exists is a FAILED measurement, "
           "not an empty history; got "
        << (measured ? *measured : -1) << " instead of nullopt";

    // ANTS-7337 — enough bytes that the database's size cannot settle it,
    // so the answer rests on the failed sum.
    const auto bound = f.store.storeBytes();
    ASSERT_TRUE(bound.has_value());
    EXPECT_TRUE(f.store.historyWouldExceedCap(f.store.historyCapBytes() - *bound + 1))
        << "ANTS-5046: a failed measurement must fail CLOSED (refuse), not "
           "read as an empty history that turns the cap off";
}

// ANTS-7337 — a store far below its cap admits history without summing the
// table: the database's size bounds the history it holds. A write the bound
// cannot settle is still summed and refused. Contract: spec.md INV-26 leg five.
TEST(RoadmapStoreSchema, Ants7337UnderTheCapNeedsNoSum) {
    Fixture f(64 * 1024 * 1024);
    QString err;
    ASSERT_TRUE(f.store.open(&err)) << err.toStdString();
    const qint64 p  = f.project(QStringLiteral("alpha"));
    const qint64 s  = f.section(p);
    const qint64 pk = f.item(p, s, QStringLiteral("A-1"), 0);

    const int before = f.store.historyMeasureCount();
    for (int i = 0; i < 5; ++i)
        ASSERT_TRUE(f.store.appendHistory(pk, QStringLiteral("2026-12-15T00:00:00Z"), i,
                                          QStringLiteral("status"), QStringLiteral("planned"),
                                          QStringLiteral("shipped"), &err))
            << "revision " << i << ": " << err.toStdString();
    EXPECT_EQ(f.store.historyMeasureCount(), before)
        << "five writes far below the cap summed the history table";

    EXPECT_TRUE(f.store.historyWouldExceedCap(f.store.historyCapBytes()))
        << "a write the size bound cannot settle must still be measured and refused";
    EXPECT_GT(f.store.historyMeasureCount(), before);
}

// ANTS-7416 — deleteElement() reads the row's kind, then deletes outside a
// transaction, so the row can be gone by the DELETE. The same temp-trigger
// stand-in as Ants6965 above: only a check that the DELETE removed one row
// can see it.
TEST(RoadmapStoreSchema, Ants7416DeleteElementRefusesAVanishedRow) {
    Fixture f;
    QString err;
    ASSERT_TRUE(f.store.open(&err)) << err.toStdString();
    const qint64 sid = f.section(f.project(QStringLiteral("p")));
    ASSERT_TRUE(f.store.addElement(sid, 0, QStringLiteral("narration"),
                                   QStringLiteral("before"), &err))
        << err.toStdString();
    QSqlQuery q(RoadmapStoreTestAccess::db(f.store));
    ASSERT_TRUE(q.exec(QStringLiteral(
        "CREATE TEMP TRIGGER elem_vanish BEFORE DELETE ON element BEGIN "
        "SELECT RAISE(IGNORE); END")))
        << q.lastError().text().toStdString();

    err.clear();
    EXPECT_FALSE(f.store.deleteElement(sid, 0, &err))
        << "a DELETE that removed no row was reported as a delete";
    EXPECT_EQ(err.toStdString(), QStringLiteral("no element at section %1 position 0")
                                     .arg(sid).toStdString());
}

// ANTS-7416 — the element-kind read and the "this prefix's all-digit
// suffixes" id filter each have one home, so a fix to either reaches every
// caller.
TEST(RoadmapStoreSchema, Ants7416KindReadAndIdFilterHaveOneHome) {
    QFile src(QStringLiteral(ANTS_SRC_DIR "/roadmapstore.cpp"));
    ASSERT_TRUE(src.open(QIODevice::ReadOnly));
    const QString text = QString::fromUtf8(src.readAll());
    EXPECT_EQ(text.count(QStringLiteral("SELECT kind FROM element WHERE")), 1);
    EXPECT_EQ(text.count(QStringLiteral("NOT GLOB '*[^0-9]*'")), 1);
}

// ANTS-7457 — the store's file-local helpers carry plain names, as their
// siblings do; the rs prefix explained nothing.
TEST(RoadmapStoreSchema, Ants7457NoRsPrefixedHelpers) {
    QFile src(QStringLiteral(ANTS_SRC_DIR "/roadmapstore.cpp"));
    ASSERT_TRUE(src.open(QIODevice::ReadOnly));
    const QString text = QString::fromUtf8(src.readAll());
    for (const char *old : {"rsCanonicalisePayload", "rsScopeClause", "rsBindScope",
                            "rsDaySpread"})
        EXPECT_FALSE(text.contains(QLatin1String(old))) << old;
}

// ANTS-7093 — createSchema() decides and sequences; the DDL it runs lives in
// freshSchemaDdl(), outside its body.
TEST(RoadmapStoreSchema, Ants7093CreateSchemaHoldsNoDdl) {
    QFile src(QStringLiteral(ANTS_SRC_DIR "/roadmapstore.cpp"));
    ASSERT_TRUE(src.open(QIODevice::ReadOnly));
    const QString text = QString::fromUtf8(src.readAll());
    const qsizetype from = text.indexOf(QStringLiteral("\nbool RoadmapStore::createSchema("));
    ASSERT_GE(from, 0);
    const qsizetype to = text.indexOf(QStringLiteral("\n}\n"), from);
    ASSERT_GT(to, from);
    EXPECT_FALSE(text.mid(from, to - from).contains(QStringLiteral("R\"(CREATE")));
}

// ANTS-8072 — a row loop that fails part way refuses; it never returns the rows
// read so far as the whole list.
TEST(RoadmapStoreSchema, Ants8072AFailedReadIsNotAShortList) {
    Fixture f;
    ASSERT_TRUE(f.store.open());
    const qint64 p = f.project(QStringLiteral("demo"));
    const qint64 s = f.section(p);
    const QString marker = QStringLiteral("LASTPAGEMARKER");
    for (int i = 0; i < 200; ++i) {
        RoadmapStore::ItemWrite w;
        w.projectId = p;
        w.sectionId = s;
        w.position = i;
        w.id = QStringLiteral("DEMO-%1").arg(i + 1, 4, 10, QLatin1Char('0'));
        w.status = QStringLiteral("planned");
        w.headline = (i == 180 ? marker : QString()) + QString(600, QLatin1Char('h'));
        w.kind = QStringLiteral("implement");
        w.source = QStringLiteral("test");
        QString err;
        ASSERT_TRUE(f.store.putItem(w, &err)) << err.toStdString();
    }
    const QString path = f.dir.path() + QStringLiteral("/roadmap.sqlite");
    {
        QSqlDatabase raw = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"),
                                                     QStringLiteral("ants8072"));
        raw.setDatabaseName(path);
        ASSERT_TRUE(raw.open());
        QSqlQuery q(raw);
        ASSERT_TRUE(q.exec(QStringLiteral("PRAGMA wal_checkpoint(TRUNCATE)")));
    }
    QSqlDatabase::removeDatabase(QStringLiteral("ants8072"));
    RoadmapStore reader(path);   // its page cache holds none of the item pages
    ASSERT_TRUE(reader.open());

    QFile db(path);
    ASSERT_TRUE(db.open(QIODevice::ReadWrite));
    const qint64 at = db.readAll().indexOf(marker.toUtf8());
    ASSERT_GE(at, 0);
    ASSERT_TRUE(db.seek(at - at % 4096));
    ASSERT_EQ(db.write("\xff", 1), 1);   // the page's type byte
    db.close();

    QString err;
    const auto items = reader.listItems(p, &err);
    EXPECT_FALSE(items) << "returned " << (items ? items->size() : 0) << " rows";
    EXPECT_FALSE(err.isEmpty());
}
