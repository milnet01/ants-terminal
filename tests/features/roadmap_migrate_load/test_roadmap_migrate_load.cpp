// Feature-conformance test for ANTS-3765 INV-1..6 and INV-11..15 — the roadmap
// migration load half.
// Contract: tests/features/roadmap_migrate_load/spec.md
//
// The plans are CONSTRUCTED, never parsed. That is what makes INV-1's fault
// injectable — ANTS-3757's status vocabulary is total, so no real source file
// can produce an off-enum status — and it keeps every other test's input to the
// one property it is about.

#include <gtest/gtest.h>

#include "roadmapmigrateload.h"
#include "../../_support/roadmapstoreaccess.h"

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QSqlQuery>
#include <QTemporaryDir>

#include <algorithm>
#include <climits>

namespace {

using RoadmapMigrate::MigrationPlan;
using RoadmapMigrate::PlannedElement;
using RoadmapMigrate::PlannedItem;
using RoadmapMigrate::PlannedSection;

PlannedSection section(const QString &slug, int level = 2) {
    PlannedSection s;
    s.slug = slug;
    s.title = slug;
    s.level = level;
    return s;
}

// `id` empty ⇒ the id-less shape ANTS-3757 plans for a bullet with no id token:
// no idOrigin, idAllocationOwed set, and provenance.id already `migrated`.
PlannedItem item(const QString &id, const QString &headline, const QString &slug,
                 int position) {
    PlannedItem it;
    it.id = id;
    it.status = QStringLiteral("planned");
    it.headline = headline;
    it.kind = QStringLiteral("implement");
    it.source = QStringLiteral("test");
    it.sectionSlug = slug;
    it.position = position;
    if (id.isEmpty()) {
        it.idAllocationOwed = true;
        it.provenance.insert(QStringLiteral("id"), QStringLiteral("migrated"));
    } else {
        it.idOrigin = QStringLiteral("parsed");
        it.provenance.insert(QStringLiteral("id"), QStringLiteral("asserted"));
    }
    return it;
}

MigrationPlan planOf(const QVector<PlannedItem> &items,
                     const QVector<PlannedSection> &sections = {section(QStringLiteral("s"))}) {
    MigrationPlan p;
    p.projectName = QStringLiteral("proj");
    p.exportSlug = QStringLiteral("proj");
    // ANTS-3766 § 2.1 — one Source replaces the old sourcePath/format pair.
    // Index 0 is the live roadmap, so it stores SQL NULL and never reaches
    // ANTS-3782 § 2.4's membership test.
    RoadmapMigrate::Source src;
    src.path = QStringLiteral("/nowhere/ROADMAP.md");
    src.format = QStringLiteral("ants-v1");
    p.sources.append(src);
    p.sections = sections;
    p.items = items;
    return p;
}

struct Fixture {
    QTemporaryDir dir;
    RoadmapStore store;
    QString root;

    explicit Fixture(qint64 historyCap = RoadmapStore::kDefaultHistoryCapBytes,
                     RoadmapStore::Access access = RoadmapStore::Access::Bulk)
        : store(dir.path() + QStringLiteral("/roadmap.sqlite"), historyCap, access) {
        root = dir.path() + QStringLiteral("/proj");
        QDir().mkpath(root);
    }

    RoadmapMigrateLoad::Options opts(bool dryRun = false) const {
        RoadmapMigrateLoad::Options o;
        // One stamp per migration, never per row — and the same stamp across
        // runs here on purpose: INV-14 exists because a caller doing that is
        // not misusing anything.
        o.changedAt = QStringLiteral("2026-08-01T10:00:00Z");
        o.projectRoot = root;
        o.dryRun = dryRun;
        return o;
    }

    int count(const QString &table) {
        QSqlQuery q(RoadmapStoreTestAccess::db(store));
        if (!q.exec(QStringLiteral("SELECT COUNT(*) FROM ") + table) || !q.next())
            return -1;
        return q.value(0).toInt();
    }

    QString scalar(const QString &sql) {
        QSqlQuery q(RoadmapStoreTestAccess::db(store));
        if (!q.exec(sql) || !q.next())
            return QStringLiteral("<query failed>");
        return q.value(0).toString();
    }
};

bool hasNote(const RoadmapMigrateLoad::Outcome &o, const char *code) {
    for (const RoadmapMigrate::Note &n : o.notes) {
        if (n.code == QLatin1String(code))
            return true;
    }
    return false;
}

}  // namespace

// INV-1 / INV-11 — one project is one transaction, and the project row exists
// exactly when that project's plan committed.
TEST(RoadmapMigrateLoad, Inv1And11ProjectIsOneTransaction) {
    Fixture f;
    QString err;
    ASSERT_TRUE(f.store.open(&err)) << err.toStdString();

    // The Nth item violates a CHECK. An off-enum status is unreachable from any
    // real source file, which is exactly why the plan is built rather than
    // parsed: the fault has to be injectable to be tested at all.
    QVector<PlannedItem> items{
        item(QStringLiteral("A-1"), QStringLiteral("one"), QStringLiteral("s"), 0),
        item(QStringLiteral("A-2"), QStringLiteral("two"), QStringLiteral("s"), 1),
        item(QStringLiteral("A-3"), QStringLiteral("three"), QStringLiteral("s"), 2),
    };
    items[1].status = QStringLiteral("bogus");

    const auto bad = RoadmapMigrateLoad::load(f.store, planOf(items), f.opts());
    EXPECT_FALSE(bad.ok);
    EXPECT_FALSE(bad.error.isEmpty());
    EXPECT_TRUE(hasNote(bad, "project_refused"));

    // No row in ANY table this load would have written — including the first
    // item, which the shipped self-committing putItem() would have left behind.
    for (const QString &table : {QStringLiteral("project"), QStringLiteral("section"),
                                 QStringLiteral("item"), QStringLiteral("element"),
                                 QStringLiteral("id_prefix"), QStringLiteral("history")}) {
        EXPECT_EQ(f.count(table), 0)
            << table.toStdString() << " must be empty after a failed load";
    }

    // And the other direction: after a successful load there is exactly one
    // project row, keyed on the canonical root.
    items[1].status = QStringLiteral("planned");
    const auto good = RoadmapMigrateLoad::load(f.store, planOf(items), f.opts());
    ASSERT_TRUE(good.ok) << good.error.toStdString();
    EXPECT_EQ(f.count(QStringLiteral("project")), 1);
    EXPECT_EQ(f.count(QStringLiteral("item")), 3);
    EXPECT_EQ(good.itemsInserted, 3);
    EXPECT_EQ(f.scalar(QStringLiteral("SELECT root FROM project")).toStdString(),
              QFileInfo(f.root).canonicalFilePath().toStdString());
}

// INV-2 leg (a) — a re-run over an unchanged source of ID-BEARING items changes
// no item and writes no history.
TEST(RoadmapMigrateLoad, Inv2ReRunWithIdsIsIdempotent) {
    Fixture f;
    QString err;
    ASSERT_TRUE(f.store.open(&err)) << err.toStdString();

    const MigrationPlan p = planOf({
        item(QStringLiteral("A-1"), QStringLiteral("one"), QStringLiteral("s"), 0),
        item(QStringLiteral("A-2"), QStringLiteral("two"), QStringLiteral("s"), 1),
    });

    const auto first = RoadmapMigrateLoad::load(f.store, p, f.opts());
    ASSERT_TRUE(first.ok) << first.error.toStdString();
    EXPECT_EQ(first.itemsInserted, 2);

    const auto again = RoadmapMigrateLoad::load(f.store, p, f.opts());
    ASSERT_TRUE(again.ok) << again.error.toStdString();
    EXPECT_EQ(again.itemsInserted, 0);
    EXPECT_EQ(again.itemsUpdated, 0);
    EXPECT_EQ(again.itemsUnchanged, 2);
    EXPECT_EQ(again.itemsOrphaned, 0);
    EXPECT_EQ(again.itemsDeleted, 0);
    EXPECT_EQ(f.count(QStringLiteral("history")), 0)
        << "a re-run that changed nothing must not fill the audit trail with "
           "changes that did not happen";
    EXPECT_EQ(f.count(QStringLiteral("item")), 2);
}

// INV-2 leg (b) — the leg that matters, because ~40% of the corpus is id-less.
// Matched by id alone, every id-less item is re-inserted with a freshly
// allocated id on every run and its predecessor orphaned.
TEST(RoadmapMigrateLoad, Inv2ReRunWithoutIdsIsIdempotent) {
    Fixture f;
    QString err;
    ASSERT_TRUE(f.store.open(&err)) << err.toStdString();

    const MigrationPlan p = planOf({
        item(QString(), QStringLiteral("one"), QStringLiteral("s"), 0),
        item(QString(), QStringLiteral("two"), QStringLiteral("s"), 1),
    });

    const auto first = RoadmapMigrateLoad::load(f.store, p, f.opts());
    ASSERT_TRUE(first.ok) << first.error.toStdString();
    EXPECT_EQ(first.itemsInserted, 2);
    EXPECT_EQ(first.idsAllocated, 2);
    EXPECT_TRUE(hasNote(first, "id_allocated"));

    const auto again = RoadmapMigrateLoad::load(f.store, p, f.opts());
    ASSERT_TRUE(again.ok) << again.error.toStdString();
    EXPECT_EQ(again.itemsInserted, 0)
        << "an id-less item re-read from source must match the row the last run "
           "allocated an id for, not become a second copy of it";
    EXPECT_EQ(again.itemsOrphaned, 0);
    EXPECT_EQ(again.itemsDeleted, 0);
    EXPECT_EQ(again.idsAllocated, 0) << "and no id may be burnt doing it";
    EXPECT_EQ(again.itemsUnchanged, 2);
    EXPECT_EQ(f.count(QStringLiteral("item")), 2);
    EXPECT_EQ(f.count(QStringLiteral("history")), 0);
}

// Regression, found by re-running the real Ants roadmap on 2026-08-13 rather
// than by any invariant. § 2.6 matches on `(project_id, id_fold)` — the store's
// own identity — and § 2.6.1 matches an id-less item on the far weaker
// (section, headline, migrated) key. Both consume from one pool, so walking the
// plan in document order lets the weak claim take a row the strong one needs.
//
// It is reachable because § 2.8 allocates synthesised ids out of the same
// number space the project's own `.roadmap-counter` allocates from: run 1 gave
// an id-less bullet PROJ-0001, and an author later filed a real PROJ-0001. On
// re-run the id-less bullet reached that row first, and the real one fell
// through to the insert branch carrying an id the store already held — UNIQUE
// (project_id, id_fold), which rolls back the whole project. One collision cost
// every item in the plan.
TEST(RoadmapMigrateLoad, IdBearingItemClaimsItsRowBeforeAnIdlessRematch) {
    Fixture f;
    QString err;
    ASSERT_TRUE(f.store.open(&err)) << err.toStdString();

    const auto first = RoadmapMigrateLoad::load(
        f.store, planOf({item(QString(), QStringLiteral("one"), QStringLiteral("s"), 0)}),
        f.opts());
    ASSERT_TRUE(first.ok) << first.error.toStdString();
    ASSERT_EQ(first.idsAllocated, 1);
    // ANTS-4500 — synthesis draws from its own namespace.
    ASSERT_EQ(f.scalar(QStringLiteral("SELECT id FROM item")),
              QStringLiteral("PROJ-S0001"));

    // The id-less bullet is still id-less in source and still comes FIRST in
    // document order; a bullet naming the invented id arrives after it, so both
    // keys compete for the one row.
    const auto again = RoadmapMigrateLoad::load(
        f.store,
        planOf({item(QString(), QStringLiteral("one"), QStringLiteral("s"), 0),
                item(QStringLiteral("PROJ-S0001"), QStringLiteral("filed by hand"),
                     QStringLiteral("s"), 1)}),
        f.opts());
    ASSERT_TRUE(again.ok)
        << "a duplicate id must not abort the project: " << again.error.toStdString();

    // The id owns the row it names...
    EXPECT_EQ(f.scalar(QStringLiteral(
                  "SELECT headline FROM item WHERE id = 'PROJ-S0001'")),
              QStringLiteral("filed by hand"));
    // ...and the id-less bullet is inserted afresh above the high-water, the
    // degradation § 2.6.1 accepts.
    EXPECT_EQ(f.count(QStringLiteral("item")), 2);
    EXPECT_EQ(again.itemsInserted, 1);
    EXPECT_EQ(again.idsAllocated, 1);
    EXPECT_EQ(f.scalar(QStringLiteral(
                  "SELECT id FROM item WHERE headline = 'one'")),
              QStringLiteral("PROJ-S0002"));
}

// The same collision from the other side, and the root cause of it. § 2.8 step
// 2 reads "`idHighWater()` when the row exists, OTHERWISE the plan's maximum",
// and the two terms are not alternatives: the stored row is what this store has
// allocated, the plan's maximum is what the source file already contains. A
// project files ids into ROADMAP.md between migrations without the store
// hearing about it, so the file runs ahead and the stored row alone re-issues a
// live id.
TEST(RoadmapMigrateLoad, AllocationClearsTheSourceFilesOwnIdsNotJustTheStores) {
    Fixture f;
    QString err;
    ASSERT_TRUE(f.store.open(&err)) << err.toStdString();

    const auto first = RoadmapMigrateLoad::load(
        f.store,
        planOf({item(QStringLiteral("PROJ-0005"), QStringLiteral("five"),
                     QStringLiteral("s"), 0),
                item(QString(), QStringLiteral("one"), QStringLiteral("s"), 1)}),
        f.opts());
    ASSERT_TRUE(first.ok) << first.error.toStdString();
    // ANTS-4500 — the invented id comes from the SYNTHESIS namespace, so the
    // file's own PROJ-0005 no longer bounds it: the two live in different
    // spaces and cannot collide. The file-side term that still matters is the
    // synthesis floor's third, over the plan's own `-S` ids, and
    // tests/features/roadmap_synth_id/ INV-3 owns it.
    ASSERT_EQ(f.scalar(QStringLiteral(
                  "SELECT id FROM item WHERE headline = 'one'")),
              QStringLiteral("PROJ-S0001"));
    ASSERT_EQ(f.scalar(QStringLiteral(
                  "SELECT high_water FROM id_prefix WHERE prefix = 'PROJ#S'")),
              QStringLiteral("1"));
    // The real counter is ENSURED so idPrefixFor() can resolve the project's
    // prefix, and left at zero: synthesis does not spend the real space.
    ASSERT_EQ(f.scalar(QStringLiteral(
                  "SELECT high_water FROM id_prefix WHERE prefix = 'PROJ'")),
              QStringLiteral("0"));

    // Between runs a human files PROJ-0007 straight into the source file, and
    // adds one more bullet with no id. The synthesis high-water still says 1.
    const auto again = RoadmapMigrateLoad::load(
        f.store,
        planOf({item(QStringLiteral("PROJ-0005"), QStringLiteral("five"),
                     QStringLiteral("s"), 0),
                item(QString(), QStringLiteral("one"), QStringLiteral("s"), 1),
                item(QStringLiteral("PROJ-0007"), QStringLiteral("seven"),
                     QStringLiteral("s"), 2),
                item(QString(), QStringLiteral("two"), QStringLiteral("s"), 3)}),
        f.opts());
    ASSERT_TRUE(again.ok)
        << "allocation must not re-issue an id the source file already carries: "
        << again.error.toStdString();

    EXPECT_EQ(f.scalar(QStringLiteral(
                  "SELECT id FROM item WHERE headline = 'two'")),
              QStringLiteral("PROJ-S0002"))
        << "the second invented id continues the synthesis counter";
    EXPECT_EQ(f.scalar(QStringLiteral(
                  "SELECT headline FROM item WHERE id = 'PROJ-0007'")),
              QStringLiteral("seven"));
    EXPECT_EQ(f.count(QStringLiteral("item")), 4);

    // The source file's own -S id bounds the next invented one.
    const auto third = RoadmapMigrateLoad::load(
        f.store,
        planOf({item(QStringLiteral("PROJ-0005"), QStringLiteral("five"),
                     QStringLiteral("s"), 0),
                item(QString(), QStringLiteral("one"), QStringLiteral("s"), 1),
                item(QStringLiteral("PROJ-0007"), QStringLiteral("seven"),
                     QStringLiteral("s"), 2),
                item(QString(), QStringLiteral("two"), QStringLiteral("s"), 3),
                item(QStringLiteral("PROJ-S0007"), QStringLiteral("eight"),
                     QStringLiteral("s"), 4),
                item(QString(), QStringLiteral("three"), QStringLiteral("s"), 5)}),
        f.opts());
    ASSERT_TRUE(third.ok) << third.error.toStdString();
    EXPECT_EQ(f.scalar(QStringLiteral("SELECT id FROM item WHERE headline = 'three'")),
              QStringLiteral("PROJ-S0008"));
}

// ANTS-6733 L14-07 — pass 3 gives a weak-key match the source's id. The match
// record must name that id, not the synthesised one it replaced.
TEST(RoadmapMigrateLoad, Ants6733ReassignedMatchNamesTheNewId) {
    Fixture f;
    QString err;
    ASSERT_TRUE(f.store.open(&err)) << err.toStdString();
    const auto first = RoadmapMigrateLoad::load(
        f.store, planOf({item(QString(), QStringLiteral("one"), QStringLiteral("s"), 0)}),
        f.opts());
    ASSERT_TRUE(first.ok) << first.error.toStdString();
    ASSERT_EQ(f.scalar(QStringLiteral("SELECT id FROM item")), QStringLiteral("PROJ-S0001"));

    const auto again = RoadmapMigrateLoad::load(
        f.store,
        planOf({item(QStringLiteral("PROJ-0042"), QStringLiteral("one"), QStringLiteral("s"), 0)}),
        f.opts());
    ASSERT_TRUE(again.ok) << again.error.toStdString();
    ASSERT_TRUE(hasNote(again, "id_reassigned"));
    ASSERT_EQ(again.itemMatches.size(), 1);
    EXPECT_TRUE(again.itemMatches.at(0).matched);
    EXPECT_EQ(again.itemMatches.at(0).matchedId, QStringLiteral("proj-0042"));
}

// INV-2, the synthetic root section — regression, found by running the ten
// real project roadmaps rather than by any invariant test. A section carrying
// content above the first heading has an empty slug AND title, and the read
// half leaves both DEFAULT-CONSTRUCTED, which QSqlQuery binds as SQL NULL
// against two NOT NULL columns. Every other test here names its sections, and
// a named slug is never null.
TEST(RoadmapMigrateLoad, RootSectionWithEmptySlugLoadsAndRerunsOnce) {
    Fixture f;
    QString err;
    ASSERT_TRUE(f.store.open(&err)) << err.toStdString();

    PlannedSection root;          // slug, title: default-constructed, i.e. NULL
    root.level = 0;
    const MigrationPlan p =
        planOf({item(QStringLiteral("A-1"), QStringLiteral("above the first heading"),
                     QString(), 0)},
               {root});

    const auto first = RoadmapMigrateLoad::load(f.store, p, f.opts());
    ASSERT_TRUE(first.ok) << first.error.toStdString()
                          << " — a null slug is refused by section.slug NOT NULL";
    EXPECT_EQ(f.count(QStringLiteral("section")), 1);

    // And it must be FOUND again, not created again: `slug = NULL` is never
    // true, so a re-run would insert a second root — and SQLite's UNIQUE treats
    // NULLs as distinct, so nothing would stop it.
    const auto again = RoadmapMigrateLoad::load(f.store, p, f.opts());
    ASSERT_TRUE(again.ok) << again.error.toStdString();
    EXPECT_EQ(f.count(QStringLiteral("section")), 1)
        << "the root section must be resolved on a re-run, not duplicated";
    EXPECT_EQ(again.itemsInserted, 0);
    EXPECT_EQ(again.itemsUnchanged, 1);
}

// INV-2, the ambiguous id-less group — found by running the corpus, not by any
// leg above. § 2.6.1 refused to match when two stored items in one section
// share a headline and were both migration-allocated, on the reasoning that
// picking one of two could move history onto the wrong item. Measured against
// 3D_Engine (2026-08-01), that refusal costs more than it protects: 15 such
// items, so every re-run inserts 15 and orphans 15 — for ever, unbounded, on a
// source nobody edited. Two byte-identical headlines in one section are
// indistinguishable by every field the plan carries, so "the wrong one" is not
// an observable state; pairing them by order is.
TEST(RoadmapMigrateLoad, Inv2AmbiguousIdlessGroupPairsByOrderNotByGuessing) {
    Fixture f;
    QString err;
    ASSERT_TRUE(f.store.open(&err)) << err.toStdString();

    const MigrationPlan p = planOf({
        item(QString(), QStringLiteral("same headline"), QStringLiteral("s"), 0),
        item(QString(), QStringLiteral("same headline"), QStringLiteral("s"), 1),
        item(QString(), QStringLiteral("distinct"), QStringLiteral("s"), 2),
    });

    const auto first = RoadmapMigrateLoad::load(f.store, p, f.opts());
    ASSERT_TRUE(first.ok) << first.error.toStdString();
    EXPECT_EQ(first.itemsInserted, 3);

    const auto again = RoadmapMigrateLoad::load(f.store, p, f.opts());
    ASSERT_TRUE(again.ok) << again.error.toStdString();
    EXPECT_EQ(again.itemsInserted, 0)
        << "an ambiguous group re-inserted every run grows the store without "
           "bound on a source that never changed";
    EXPECT_EQ(again.itemsOrphaned, 0);
    EXPECT_EQ(again.itemsDeleted, 0);
    EXPECT_EQ(again.idsAllocated, 0);
    EXPECT_EQ(again.itemsUnchanged, 3);
    EXPECT_EQ(f.count(QStringLiteral("item")), 3);

    // A third run, because unbounded growth is the failure and two runs cannot
    // show a trend.
    const auto third = RoadmapMigrateLoad::load(f.store, p, f.opts());
    ASSERT_TRUE(third.ok) << third.error.toStdString();
    EXPECT_EQ(f.count(QStringLiteral("item")), 3);

    // The human is still told the source has an ambiguity, because the pairing
    // is by order and order is the only thing distinguishing them.
    EXPECT_TRUE(hasNote(again, "ambiguous_rematch"));
}

// INV-3 — a re-run never clears a field the plan does not carry.
TEST(RoadmapMigrateLoad, Inv3ReRunKeepsFieldsThePlanDoesNotCarry) {
    Fixture f;
    QString err;
    ASSERT_TRUE(f.store.open(&err)) << err.toStdString();

    const MigrationPlan p =
        planOf({item(QStringLiteral("A-1"), QStringLiteral("one"), QStringLiteral("s"), 0)});
    ASSERT_TRUE(RoadmapMigrateLoad::load(f.store, p, f.opts()).ok);

    // `milestone` and not `priority`: a source file can carry a priority.
    const qint64 pk =
        f.scalar(QStringLiteral("SELECT item_pk FROM item WHERE id = 'A-1'")).toLongLong();
    ASSERT_TRUE(f.store.setItemField(pk, QStringLiteral("milestone"),
                                     QStringLiteral("0.9.0"), &err))
        << err.toStdString();

    const auto again = RoadmapMigrateLoad::load(f.store, p, f.opts());
    ASSERT_TRUE(again.ok) << again.error.toStdString();
    EXPECT_EQ(f.scalar(QStringLiteral("SELECT milestone FROM item WHERE id = 'A-1'"))
                  .toStdString(),
              std::string("0.9.0"))
        << "a re-run writing a whole ItemWrite rather than the differing fields "
           "silently destroys every human edit";
}

// ANTS-5287 — four items, so dropping one stays under § 2.7's guard
// (1 * 4 does not exceed 4); two of two would be half the project.
namespace {
QVector<PlannedItem> fourItems() {
    return {
        item(QStringLiteral("A-1"), QStringLiteral("one"), QStringLiteral("s"), 0),
        item(QStringLiteral("A-2"), QStringLiteral("two"), QStringLiteral("s"), 1),
        item(QStringLiteral("A-3"), QStringLiteral("three"), QStringLiteral("s"), 2),
        item(QStringLiteral("A-4"), QStringLiteral("four"), QStringLiteral("s"), 3),
    };
}

int noteCount(const RoadmapMigrateLoad::Outcome &o, const char *code);   // defined below
}  // namespace

// INV-4 — ANTS-5287: an item absent from source is deleted, and reported.
TEST(RoadmapMigrateLoad, Inv4AbsentItemIsDeletedAndReported) {
    Fixture f;
    QString err;
    ASSERT_TRUE(f.store.open(&err)) << err.toStdString();

    QVector<PlannedItem> items = fourItems();
    ASSERT_TRUE(RoadmapMigrateLoad::load(f.store, planOf(items), f.opts()).ok);
    // Give the fourth a history row, so the delete is shown to take it too:
    // an initial load writes none.
    items[3].headline = QStringLiteral("four, edited");
    ASSERT_TRUE(RoadmapMigrateLoad::load(f.store, planOf(items), f.opts()).ok);
    ASSERT_EQ(f.count(QStringLiteral("history")), 1);

    items.removeLast();
    const auto out = RoadmapMigrateLoad::load(f.store, planOf(items), f.opts());
    ASSERT_TRUE(out.ok) << out.error.toStdString();
    EXPECT_EQ(out.itemsDeleted, 1);
    EXPECT_EQ(out.itemsStored, 4);
    EXPECT_EQ(out.itemsOrphaned, 0);
    EXPECT_EQ(noteCount(out, "deleted_item"), 1);
    EXPECT_EQ(f.count(QStringLiteral("item")), 3);
    EXPECT_EQ(f.count(QStringLiteral("history")), 0) << "its history must go with it";
    EXPECT_EQ(f.scalar(QStringLiteral("SELECT COUNT(*) FROM item WHERE id = 'A-4'"))
                  .toStdString(),
              std::string("0"));
    // ANTS-3756 INV-20 for the survivors: each filed exactly once.
    EXPECT_EQ(f.scalar(QStringLiteral(
                           "SELECT COUNT(*) FROM item i WHERE (SELECT COUNT(*) FROM "
                           "element e WHERE e.item_pk = i.item_pk AND e.kind = 'item') != 1"))
                  .toStdString(),
              std::string("0"));
    EXPECT_EQ(f.count(QStringLiteral("element")), 3);
}

// INV-17 — ANTS-5287: deleting more than a quarter refuses without the flag.
TEST(RoadmapMigrateLoad, Inv17MassDeletionRefusesUnlessAccepted) {
    Fixture f;
    QString err;
    ASSERT_TRUE(f.store.open(&err)) << err.toStdString();
    const QVector<PlannedItem> items = fourItems();
    ASSERT_TRUE(RoadmapMigrateLoad::load(f.store, planOf(items), f.opts()).ok);
    const MigrationPlan half = planOf({items[0], items[1]});

    // A dry run refuses exactly where the real run would (INV-13).
    const auto dry = RoadmapMigrateLoad::load(f.store, half, f.opts(/*dryRun=*/true));
    EXPECT_FALSE(dry.ok);
    EXPECT_TRUE(hasNote(dry, "mass_deletion"));

    const auto refused = RoadmapMigrateLoad::load(f.store, half, f.opts());
    EXPECT_FALSE(refused.ok);
    EXPECT_TRUE(hasNote(refused, "mass_deletion"));
    EXPECT_TRUE(hasNote(refused, "project_refused"));
    EXPECT_EQ(refused.itemsDeleted, 2) << "the would-be count";
    EXPECT_EQ(refused.itemsStored, 4);
    EXPECT_EQ(noteCount(refused, "deleted_item"), 2) << "the refusal names what would go";
    EXPECT_EQ(f.count(QStringLiteral("item")), 4) << "a refusal writes nothing";

    auto accept = f.opts();
    accept.acceptDeletions = true;
    const auto taken = RoadmapMigrateLoad::load(f.store, half, accept);
    ASSERT_TRUE(taken.ok) << taken.error.toStdString();
    EXPECT_EQ(taken.itemsDeleted, 2);
    EXPECT_EQ(f.count(QStringLiteral("item")), 2);
}

// INV-17's boundary — exactly a quarter (1 of 4) is not refused.
TEST(RoadmapMigrateLoad, Inv17QuarterIsTheBoundary) {
    Fixture f;
    QString err;
    ASSERT_TRUE(f.store.open(&err)) << err.toStdString();
    QVector<PlannedItem> items = fourItems();
    ASSERT_TRUE(RoadmapMigrateLoad::load(f.store, planOf(items), f.opts()).ok);
    items.removeLast();
    const auto out = RoadmapMigrateLoad::load(f.store, planOf(items), f.opts());
    ASSERT_TRUE(out.ok) << out.error.toStdString();
    EXPECT_EQ(out.itemsDeleted, 1);
}

// INV-18 — ANTS-5287: a referenced absent item is kept; so is any absent item
// under keepAbsent, the convert path's setting.
TEST(RoadmapMigrateLoad, Inv18ReferencedOrKeptItemIsRetained) {
    Fixture f;
    QString err;
    ASSERT_TRUE(f.store.open(&err)) << err.toStdString();
    QVector<PlannedItem> items = fourItems();
    ASSERT_TRUE(RoadmapMigrateLoad::load(f.store, planOf(items), f.opts()).ok);

    QSqlQuery q(RoadmapStoreTestAccess::db(f.store));
    ASSERT_TRUE(q.exec(QStringLiteral(
        "INSERT INTO relationship (type, src_pk, dst_pk) SELECT 'relates-to', "
        "(SELECT item_pk FROM item WHERE id = 'A-1'), "
        "(SELECT item_pk FROM item WHERE id = 'A-4')")));

    items.removeLast();
    const auto kept = RoadmapMigrateLoad::load(f.store, planOf(items), f.opts());
    ASSERT_TRUE(kept.ok) << kept.error.toStdString();
    EXPECT_EQ(kept.itemsDeleted, 0);
    EXPECT_EQ(kept.itemsOrphaned, 1);
    EXPECT_TRUE(hasNote(kept, "orphaned_item"));
    EXPECT_EQ(f.count(QStringLiteral("item")), 4);
    EXPECT_EQ(f.scalar(QStringLiteral(
                           "SELECT COUNT(*) FROM element e JOIN item i ON e.item_pk = "
                           "i.item_pk WHERE i.id = 'A-4'"))
                  .toStdString(),
              std::string("1"))
        << "a kept item stays filed once";

    // keepAbsent — unreferenced this time, and still kept.
    ASSERT_TRUE(q.exec(QStringLiteral("DELETE FROM relationship")));
    auto keep = f.opts();
    keep.keepAbsent = true;
    const auto held = RoadmapMigrateLoad::load(f.store, planOf(items), keep);
    ASSERT_TRUE(held.ok) << held.error.toStdString();
    EXPECT_EQ(held.itemsDeleted, 0);
    EXPECT_EQ(held.itemsOrphaned, 1);
    EXPECT_EQ(f.count(QStringLiteral("item")), 4);
}

// INV-5 — ordering is rebuilt without a UNIQUE collision.
TEST(RoadmapMigrateLoad, Inv5OrderingIsRebuiltNotShifted) {
    Fixture f;
    QString err;
    ASSERT_TRUE(f.store.open(&err)) << err.toStdString();

    const QVector<PlannedItem> forward{
        item(QStringLiteral("A-1"), QStringLiteral("one"), QStringLiteral("s"), 0),
        item(QStringLiteral("A-2"), QStringLiteral("two"), QStringLiteral("s"), 1),
        item(QStringLiteral("A-3"), QStringLiteral("three"), QStringLiteral("s"), 2),
    };
    ASSERT_TRUE(RoadmapMigrateLoad::load(f.store, planOf(forward), f.opts()).ok);
    const int elementsBefore = f.count(QStringLiteral("element"));

    QVector<PlannedItem> reversed{forward[2], forward[1], forward[0]};
    for (int i = 0; i < reversed.size(); ++i)
        reversed[i].position = i;
    const auto again = RoadmapMigrateLoad::load(f.store, planOf(reversed), f.opts());
    ASSERT_TRUE(again.ok) << again.error.toStdString()
                          << " — an in-place position shift fails at the first row "
                             "whose new position is still held by one that has not moved";

    EXPECT_EQ(f.count(QStringLiteral("element")), elementsBefore);
    // The ORDER BY has to be inside a subquery: SQLite applies a bare ORDER BY
    // after aggregation, so it would not order what group_concat() concatenates.
    EXPECT_EQ(f.scalar(QStringLiteral(
                           "SELECT group_concat(id, ',') FROM "
                           "(SELECT i.id FROM element e JOIN item i "
                           " ON i.item_pk = e.item_pk WHERE e.kind = 'item' "
                           " ORDER BY e.position)"))
                  .toStdString(),
              std::string("A-3,A-2,A-1"));
    // Exactly 0..n-1, no gaps and no duplicates.
    EXPECT_EQ(f.scalar(QStringLiteral(
                           "SELECT group_concat(position, ',') FROM "
                           "(SELECT DISTINCT position FROM element ORDER BY position)"))
                  .toStdString(),
              std::string("0,1,2"));
}

// ANTS-7315 — a section whose stored elements already match the plan is left
// alone: an unchanged re-run writes no element row, and an edit rewrites only
// the section it is in.
TEST(RoadmapMigrateLoad, Ants7315UnchangedSectionIsNotRewritten) {
    Fixture f;
    QString err;
    ASSERT_TRUE(f.store.open(&err)) << err.toStdString();

    const auto narration = [](const QString &slug, int position, const QString &text) {
        PlannedElement e;
        e.kind = QStringLiteral("narration");
        e.payload = text;
        e.sectionSlug = slug;
        e.position = position;
        return e;
    };
    MigrationPlan p = planOf(
        {
            item(QStringLiteral("A-1"), QStringLiteral("one"), QStringLiteral("s"), 0),
            item(QStringLiteral("A-2"), QStringLiteral("two"), QStringLiteral("s"), 2),
            item(QStringLiteral("A-3"), QStringLiteral("three"), QStringLiteral("t"), 0),
        },
        {section(QStringLiteral("s")), section(QStringLiteral("t"))});
    p.elements = {narration(QStringLiteral("s"), 1, QStringLiteral("between")),
                  narration(QStringLiteral("t"), 1, QStringLiteral("after"))};

    const auto first = RoadmapMigrateLoad::load(f.store, p, f.opts());
    ASSERT_TRUE(first.ok) << first.error.toStdString();
    EXPECT_EQ(first.elementsWritten, 5);
    EXPECT_EQ(first.elementsUnchanged, 0);

    const auto again = RoadmapMigrateLoad::load(f.store, p, f.opts());
    ASSERT_TRUE(again.ok) << again.error.toStdString();
    EXPECT_EQ(again.elementsWritten, 0) << "an unchanged re-run rewrote element rows";
    EXPECT_EQ(again.elementsUnchanged, 5);

    p.elements[1].payload = QStringLiteral("after, edited");
    const auto edited = RoadmapMigrateLoad::load(f.store, p, f.opts());
    ASSERT_TRUE(edited.ok) << edited.error.toStdString();
    EXPECT_EQ(edited.elementsWritten, 2) << "only section t changed";
    EXPECT_EQ(edited.elementsUnchanged, 3);
    EXPECT_EQ(f.scalar(QStringLiteral(
                           "SELECT payload FROM element WHERE kind = 'narration' AND "
                           "section_id = (SELECT section_id FROM section WHERE slug = 't')"))
                  .toStdString(),
              std::string("after, edited"));
    EXPECT_EQ(f.count(QStringLiteral("element")), 5);
}

// ANTS-7315 — a plan naming one slug twice loads as it did when each section
// was looked up by query: the second heading finds the row the first added.
// Reachable: an emoji-only heading slugs to "", as the root section does.
TEST(RoadmapMigrateLoad, Ants7315RepeatedSlugInOnePlanStillLoads) {
    Fixture f;
    QString err;
    ASSERT_TRUE(f.store.open(&err)) << err.toStdString();

    const auto r = RoadmapMigrateLoad::load(
        f.store,
        planOf({item(QStringLiteral("A-1"), QStringLiteral("one"), QStringLiteral("x"), 0)},
               {section(QStringLiteral("x")), section(QStringLiteral("x"))}),
        f.opts());
    ASSERT_TRUE(r.ok) << r.error.toStdString();
    EXPECT_EQ(f.count(QStringLiteral("section")), 1);
}

// INV-6 — a rolled-back load allocates no id. Two legs, and the expected value
// is stated in both: "asserts the high-water" is satisfiable by a test that
// asserts nothing.
TEST(RoadmapMigrateLoad, Inv6RolledBackLoadAllocatesNoId) {
    Fixture f;
    QString err;
    ASSERT_TRUE(f.store.open(&err)) << err.toStdString();

    QVector<PlannedItem> items{
        item(QString(), QStringLiteral("one"), QStringLiteral("s"), 0),
        item(QString(), QStringLiteral("two"), QStringLiteral("s"), 1),
    };
    items[1].status = QStringLiteral("bogus");   // fails after the first allocation

    // Leg 1, the first run: no id_prefix row at all.
    const auto failed = RoadmapMigrateLoad::load(f.store, planOf(items), f.opts());
    ASSERT_FALSE(failed.ok);
    EXPECT_EQ(f.count(QStringLiteral("id_prefix")), 0)
        << "an id burnt by a failed run is an id that exists in no document and "
           "blocks a future one";

    // Leg 2, a re-run: exactly the pre-run high-water. The project has to exist
    // for a counter to be seeded against it, so a good load comes first.
    items[1].status = QStringLiteral("planned");
    const auto ok = RoadmapMigrateLoad::load(f.store, planOf(items), f.opts());
    ASSERT_TRUE(ok.ok) << ok.error.toStdString();
    // ANTS-4500 — named explicitly, because a synthesising run now writes TWO
    // id_prefix rows: the `#S` counter it advances and the real prefix it
    // ensures. An unqualified SELECT returns whichever the index yields first,
    // so it would raise one row and assert the other.
    const QString prefix = QStringLiteral("PROJ#S");
    ASSERT_TRUE(f.store.raiseIdHighWater(ok.projectId, prefix, 41, &err))
        << err.toStdString();

    QVector<PlannedItem> more{items[0], items[1],
                             item(QString(), QStringLiteral("three"),
                                  QStringLiteral("s"), 2)};
    more[2].status = QStringLiteral("bogus");
    const auto failedAgain = RoadmapMigrateLoad::load(f.store, planOf(more), f.opts());
    ASSERT_FALSE(failedAgain.ok);
    EXPECT_EQ(f.scalar(QStringLiteral(
                            "SELECT high_water FROM id_prefix WHERE prefix = 'PROJ#S'"))
                  .toStdString(),
              std::string("41"));
}

// INV-12 — a load against an Interactive store is refused.
TEST(RoadmapMigrateLoad, Inv12InteractiveStoreIsRefused) {
    Fixture f(RoadmapStore::kDefaultHistoryCapBytes, RoadmapStore::Access::Interactive);
    QString err;
    ASSERT_TRUE(f.store.open(&err)) << err.toStdString();

    const auto refused = RoadmapMigrateLoad::load(
        f.store,
        planOf({item(QStringLiteral("A-1"), QStringLiteral("one"), QStringLiteral("s"), 0)}),
        f.opts());
    EXPECT_FALSE(refused.ok)
        << "a 5 s deadline against a migration-sized transaction fails SOMETIMES, "
           "which is worse than failing always";
    EXPECT_EQ(f.count(QStringLiteral("project")), 0);
    EXPECT_EQ(f.count(QStringLiteral("item")), 0);
}

// INV-13 — dryRun writes nothing and reports what a real run would have done.
TEST(RoadmapMigrateLoad, Inv13DryRunReportsTheRealRun) {
    Fixture f;
    QString err;
    ASSERT_TRUE(f.store.open(&err)) << err.toStdString();

    QVector<PlannedSection> sections{section(QStringLiteral("s"))};
    MigrationPlan p = planOf({item(QStringLiteral("A-1"), QStringLiteral("one"),
                                   QStringLiteral("s"), 0),
                              item(QString(), QStringLiteral("two"),
                                   QStringLiteral("s"), 1)},
                             sections);
    PlannedElement narration;
    narration.kind = QStringLiteral("narration");
    narration.payload = QStringLiteral("some prose");
    narration.sectionSlug = QStringLiteral("s");
    narration.position = 2;
    p.elements.push_back(narration);

    const auto dry = RoadmapMigrateLoad::load(f.store, p, f.opts(/*dryRun=*/true));
    ASSERT_TRUE(dry.ok) << dry.error.toStdString();
    for (const QString &table : {QStringLiteral("project"), QStringLiteral("section"),
                                 QStringLiteral("item"), QStringLiteral("element"),
                                 QStringLiteral("id_prefix")}) {
        EXPECT_EQ(f.count(table), 0)
            << table.toStdString() << " must be untouched by a dry run";
    }

    const auto real = RoadmapMigrateLoad::load(f.store, p, f.opts());
    ASSERT_TRUE(real.ok) << real.error.toStdString();

    // Count by count, EXCLUDING projectId — that is a rowid the dry run rolled
    // back, so any equality between the two would pass or fail on SQLite's rowid
    // reuse rather than on this invariant.
    EXPECT_EQ(dry.itemsInserted, real.itemsInserted);
    EXPECT_EQ(dry.itemsUpdated, real.itemsUpdated);
    EXPECT_EQ(dry.itemsUnchanged, real.itemsUnchanged);
    EXPECT_EQ(dry.itemsOrphaned, real.itemsOrphaned);
    EXPECT_EQ(dry.itemsDeleted, real.itemsDeleted);
    EXPECT_EQ(dry.itemsStored, real.itemsStored);
    EXPECT_EQ(dry.idsAllocated, real.idsAllocated);
    EXPECT_EQ(dry.sectionsWritten, real.sectionsWritten);
    EXPECT_EQ(dry.elementsWritten, real.elementsWritten);
    EXPECT_EQ(dry.historyRows, real.historyRows);
    EXPECT_EQ(dry.notes.size(), real.notes.size());
    EXPECT_GT(real.elementsWritten, 0) << "a dry run that short-circuits before "
                                          "the constraint-bearing writes is a "
                                          "syntax check wearing an atomicity "
                                          "check's clothes";
}

// INV-14 — a re-run's history rows never collide, even when two runs are given
// the SAME stamp. The trigger is a caller doing something entirely reasonable.
TEST(RoadmapMigrateLoad, Inv14HistorySeqContinuesAcrossRunsWithOneStamp) {
    Fixture f;
    QString err;
    ASSERT_TRUE(f.store.open(&err)) << err.toStdString();

    QVector<PlannedItem> items{
        item(QStringLiteral("A-1"), QStringLiteral("one"), QStringLiteral("s"), 0)};
    ASSERT_TRUE(RoadmapMigrateLoad::load(f.store, planOf(items), f.opts()).ok);

    items[0].headline = QStringLiteral("edited once");
    const auto second = RoadmapMigrateLoad::load(f.store, planOf(items), f.opts());
    ASSERT_TRUE(second.ok) << second.error.toStdString();
    EXPECT_EQ(second.itemsUpdated, 1);

    items[0].headline = QStringLiteral("edited twice");
    const auto third = RoadmapMigrateLoad::load(f.store, planOf(items), f.opts());
    ASSERT_TRUE(third.ok)
        << third.error.toStdString()
        << " — seq restarting at 0 per run collides on UNIQUE (item_pk, "
           "changed_at, seq) and aborts the whole project";

    EXPECT_EQ(f.count(QStringLiteral("history")), 2);
    EXPECT_EQ(f.scalar(QStringLiteral(
                           "SELECT group_concat(seq, ',') FROM "
                           "(SELECT seq FROM history ORDER BY seq)"))
                  .toStdString(),
              std::string("0,1"));
}

// INV-15 — a history write refused at the cap does not abort the project. The
// only exception to INV-1, and asserted rather than merely written down.
TEST(RoadmapMigrateLoad, Inv15HistoryCapDoesNotAbortTheProject) {
    Fixture f(8);   // tiny: the first re-run update crosses it
    QString err;
    ASSERT_TRUE(f.store.open(&err)) << err.toStdString();

    QVector<PlannedItem> items{
        item(QStringLiteral("A-1"), QStringLiteral("one"), QStringLiteral("s"), 0)};
    ASSERT_TRUE(RoadmapMigrateLoad::load(f.store, planOf(items), f.opts()).ok);

    items[0].headline = QStringLiteral("edited");
    const auto capped = RoadmapMigrateLoad::load(f.store, planOf(items), f.opts());
    EXPECT_TRUE(capped.ok)
        << capped.error.toStdString()
        << " — losing a project's whole migration because its audit trail is "
           "full inverts the priority between the data and the record of it";
    EXPECT_TRUE(hasNote(capped, "history_capped"));
    EXPECT_EQ(f.scalar(QStringLiteral("SELECT headline FROM item WHERE id = 'A-1'"))
                  .toStdString(),
              std::string("edited"))
        << "the item update the refused history row accompanies must commit";
    EXPECT_EQ(f.count(QStringLiteral("history")), 0);
}

// ============================================================================
// ANTS-3766 INV-9 / INV-10 and ANTS-3782 INV-14 / INV-28.
// These are the legs that need a STORE, which is why they live here rather
// than in roadmap_migrate_read.
// ============================================================================

namespace {

QString archivesDir() {
    return QString::fromUtf8(ANTS_MIGRATE_FIXTURE_DIR) + QStringLiteral("/archives");
}

// A committed archive root copied into a temp directory. INV-9 and INV-4
// MUTATE their fixture (both append to the live file between two plans), and a
// test that edits a committed fixture in place corrupts every later assertion
// in the same run and shows up as a dirty working tree.
struct CopiedRoot {
    QTemporaryDir dir;
    QString root;
    explicit CopiedRoot(const char *name) {
        root = dir.path() + QStringLiteral("/root");
        const QString src = archivesDir() + QLatin1Char('/') + QString::fromUtf8(name);
        QDirIterator walk(src, QDir::Files | QDir::Hidden, QDirIterator::Subdirectories);
        while (walk.hasNext()) {
            const QString from = walk.next();
            const QString to = root + QLatin1Char('/') + QDir(src).relativeFilePath(from);
            QDir().mkpath(QFileInfo(to).absolutePath());
            QFile::copy(from, to);
        }
    }
    void appendToLiveRoadmap(const QString &text) const {
        QFile f(root + QStringLiteral("/ROADMAP.md"));
        EXPECT_TRUE(f.open(QIODevice::Append | QIODevice::Text));
        f.write(text.toUtf8());
    }
    MigrationPlan plan() const {
        QString err;
        const auto disc = RoadmapMigrate::findRoadmaps(root, &err);
        EXPECT_TRUE(disc.has_value()) << err.toStdString();
        if (!disc) return {};
        return RoadmapMigrate::planFrom(*disc, QStringLiteral("arch"),
                                        QStringLiteral("arch"));
    }
};

// A source_path read straight out of SQL, so the assertion's oracle is the
// column rather than the writer's idea of it.
QString sqlSourcePath(RoadmapStore &store, const QString &slug) {
    QSqlQuery q(RoadmapStoreTestAccess::db(store));
    q.prepare(QStringLiteral("SELECT source_path FROM section WHERE slug = ?"));
    q.addBindValue(slug);
    if (!q.exec() || !q.next()) return QStringLiteral("<no row>");
    return q.value(0).isNull() ? QStringLiteral("<NULL>") : q.value(0).toString();
}

}  // namespace

// --------------------------------------------------------- ANTS-3766 INV-9 --
// Archive items survive an edit to the LIVE file. The edit BETWEEN the two
// loads is the whole invariant: stated as "load the same input twice" this is
// vacuous, because a counter-based slug scheme is perfectly deterministic and
// reproduces its own slugs exactly on an unchanged re-run — it would pass
// against the very design ANTS-3766 § 2.3.1 rejects.
TEST(roadmap_migrate_load, Ants3766Inv9ArchiveItemsSurviveALiveEdit) {
    const CopiedRoot src("baseline");
    QTemporaryDir dbDir;
    RoadmapStore store(dbDir.path() + QStringLiteral("/roadmap.sqlite"),
                       RoadmapStore::kDefaultHistoryCapBytes,
                       RoadmapStore::Access::Bulk);
    QString err;
    ASSERT_TRUE(store.open(&err)) << err.toStdString();

    RoadmapMigrateLoad::Options o;
    o.changedAt = QStringLiteral("2026-08-01T10:00:00Z");
    o.projectRoot = src.root;

    const MigrationPlan first = src.plan();
    ASSERT_EQ(first.sources.size(), 3);
    const auto r1 = RoadmapMigrateLoad::load(store, first, o);
    ASSERT_TRUE(r1.ok) << r1.error.toStdString();
    ASSERT_GT(r1.itemsInserted, 0);

    // Which item ids came from an archive, so the second run's outcome can be
    // read restricted to them.
    QSet<QString> archiveIds;
    for (const auto &it : first.items)
        if (it.sourceIndex >= 1 && !it.id.isEmpty()) archiveIds.insert(it.id.toLower());
    ASSERT_FALSE(archiveIds.isEmpty()) << "0.6.md carries ANTS-1001 and ANTS-1002";

    src.appendToLiveRoadmap(QStringLiteral(
        "\n### ⚡ Performance\n\n"
        "- 📋 [BASE-0007] **A fourth live perf item.**\n  Kind: perf.\n"));

    const MigrationPlan second = src.plan();
    const auto r2 = RoadmapMigrateLoad::load(store, second, o);
    ASSERT_TRUE(r2.ok) << r2.error.toStdString();

    // Every archive item must still be the row the first load wrote.
    for (const QString &id : std::as_const(archiveIds)) {
        QSqlQuery q(RoadmapStoreTestAccess::db(store));
        q.prepare(QStringLiteral("SELECT COUNT(*) FROM item WHERE id_fold = ?"));
        q.addBindValue(id);
        ASSERT_TRUE(q.exec() && q.next());
        EXPECT_EQ(q.value(0).toInt(), 1)
            << "INV-9: " << id.toStdString()
            << " — breaks when archive slugs depend on live-file content "
               "(§ 2.3.1), which re-files the affected section's items under a "
               "shifted slug and orphans the originals. This is the end-to-end "
               "detector for INV-4";
    }
    EXPECT_EQ(r2.itemsInserted, 1)
        << "INV-9: exactly the one item the live edit added — no archive item "
           "is re-inserted";
}

// -------------------------------------------------------- ANTS-3766 INV-10 --
// A plan carrying archive_slug_collision is REFUSED before anything is written.
TEST(roadmap_migrate_load, Ants3766Inv10CollisionPlanIsRefused) {
    const CopiedRoot src("collision");
    QTemporaryDir dbDir;
    RoadmapStore store(dbDir.path() + QStringLiteral("/roadmap.sqlite"),
                       RoadmapStore::kDefaultHistoryCapBytes,
                       RoadmapStore::Access::Bulk);
    QString err;
    ASSERT_TRUE(store.open(&err)) << err.toStdString();

    RoadmapMigrateLoad::Options o;
    o.changedAt = QStringLiteral("2026-08-01T10:00:00Z");
    o.projectRoot = src.root;

    const MigrationPlan plan = src.plan();
    bool planned = false;
    for (const RoadmapMigrate::Note &n : plan.notes)
        if (n.code == QLatin1String("archive_slug_collision")) planned = true;
    ASSERT_TRUE(planned) << "setup: the plan carries the collision";
    const auto out = RoadmapMigrateLoad::load(store, plan, o);
    EXPECT_TRUE(out.error.contains(QStringLiteral("archive_slug_collision")))
        << "another refusal fired: " << out.error.toStdString();
    EXPECT_FALSE(out.ok)
        << "INV-10: breaks when the note is dropped and the duplicate reaches "
           "the store, which SILENTLY MERGES the archive section into the live "
           "one — UNIQUE (project_id, slug) never fires, because § 2.6.1 "
           "resolves every section with findSection() and calls addSection() "
           "only for a genuinely-new slug. A clause asserting an ABORT would "
           "describe a failure that cannot happen and would pass against the "
           "merge it is meant to catch";
    for (const QString &t : {QStringLiteral("project"), QStringLiteral("section"),
                             QStringLiteral("item")}) {
        QSqlQuery q(RoadmapStoreTestAccess::db(store));
        ASSERT_TRUE(q.exec(QStringLiteral("SELECT COUNT(*) FROM ") + t) && q.next());
        EXPECT_EQ(q.value(0).toInt(), 0) << t.toStdString() << " must be empty";
    }
}

// -------------------------------------------------------- ANTS-3782 INV-14 --
// The persisted discriminator is correct AND machine-independent.
TEST(roadmap_migrate_load, Ants3782Inv14SourcePathIsRootRelative) {
    const CopiedRoot src("baseline");
    QTemporaryDir dbDir;
    RoadmapStore store(dbDir.path() + QStringLiteral("/roadmap.sqlite"),
                       RoadmapStore::kDefaultHistoryCapBytes,
                       RoadmapStore::Access::Bulk);
    QString err;
    ASSERT_TRUE(store.open(&err)) << err.toStdString();

    RoadmapMigrateLoad::Options o;
    o.changedAt = QStringLiteral("2026-08-01T10:00:00Z");
    o.projectRoot = src.root;

    const MigrationPlan plan = src.plan();
    ASSERT_EQ(plan.sources.size(), 3);
    const auto out = RoadmapMigrateLoad::load(store, plan, o);
    ASSERT_TRUE(out.ok) << out.error.toStdString();

    // Read back through readSection(), the typed path — INV-26's surface.
    int liveSections = 0, archiveSections = 0;
    for (const auto &s : plan.sections) {
        // The synthetic root's slug is a DEFAULT-CONSTRUCTED QString, which is
        // null rather than empty; the loader stores it through notNull(), so a
        // lookup has to normalise the same way or it misses that one row.
        const QString slug = s.slug.isNull() ? QString::fromUtf8("") : s.slug;
        const auto sid = store.findSection(out.projectId, slug, &err);
        ASSERT_TRUE(sid.has_value()) << slug.toStdString() << ": " << err.toStdString();
        const auto row = store.readSection(*sid, &err);
        ASSERT_TRUE(row.has_value()) << err.toStdString();
        if (s.sourceIndex == 0) {
            ++liveSections;
            EXPECT_FALSE(row->sourcePath.has_value())
                << "INV-14: a live section stores SQL NULL, not a path — " 
                << s.slug.toStdString();
        } else {
            ++archiveSections;
            ASSERT_TRUE(row->sourcePath.has_value()) << s.slug.toStdString();
            const QString want = QStringLiteral("docs/roadmap/") +
                                 QFileInfo(plan.sources.at(s.sourceIndex).path).fileName();
            EXPECT_EQ(*row->sourcePath, want)
                << "INV-14: breaks when load() stores sources[sourceIndex].path "
                   "VERBATIM, which is absolute — the store then works only on "
                   "the machine that wrote it and § 2.5's membership test never "
                   "matches anywhere else";
        }
    }
    EXPECT_GT(liveSections, 0);
    EXPECT_GT(archiveSections, 0) << "0.6.md contributes sections";
    EXPECT_EQ(sqlSourcePath(store, QStringLiteral("0-6-features")),
              QStringLiteral("docs/roadmap/0.6.md"));
}

// --------------------------------------------------------- ANTS-3815 INV-2 --
// The migration records SOURCE INDEX 0's format and no other.
//
// Leg (a). The plan is BUILT, with two sources whose formats DIFFER, so the
// assertion can distinguish index 0 from a plan-level or last-source read. It
// proves the write reads index 0 and nothing more — the test wrote the plan, so
// it cannot also prove index 0 is the live roadmap. That is leg (b)'s job.
TEST(roadmap_migrate_load, Ants3815Inv2aRecordsSourceZerosFormat) {
    Fixture f;
    QString err;
    ASSERT_TRUE(f.store.open(&err)) << err.toStdString();

    MigrationPlan p = planOf({item(QStringLiteral("A-1"), QStringLiteral("one"),
                                   QStringLiteral("s"), 0)});
    ASSERT_EQ(p.sources.size(), 1);
    ASSERT_EQ(p.sources.at(0).format.toStdString(), std::string("ants-v1"));
    // The archive must be a REAL file under the fixture's root: ANTS-3782 § 2.4
    // resolves each source through canonicalFilePath(), which is empty for a path
    // that does not exist, and refuses one it cannot place — so an invented path
    // aborts the load before this invariant is reached.
    const QString archivePath = f.root + QStringLiteral("/docs/roadmap/0.6.md");
    ASSERT_TRUE(QDir().mkpath(QFileInfo(archivePath).absolutePath()));
    {
        QFile a(archivePath);
        ASSERT_TRUE(a.open(QIODevice::WriteOnly | QIODevice::Truncate));
        a.write("# 0.6\n\n- [x] An archived item\n");
    }
    RoadmapMigrate::Source archive;
    archive.path = archivePath;
    archive.format = QStringLiteral("github-task-list");
    p.sources.append(archive);

    const auto out = RoadmapMigrateLoad::load(f.store, p, f.opts());
    ASSERT_TRUE(out.ok) << out.error.toStdString();

    const auto row = f.store.readProject(out.projectId, &err);
    ASSERT_TRUE(row.has_value()) << err.toStdString();
    EXPECT_EQ(row->sourceFormat.toStdString(), std::string("ants-v1"))
        << "INV-2: breaks when the write is keyed off a plan-level or last-source "
           "format, which silently records an ARCHIVE's grammar for the whole "
           "project";
}

// Leg (b). The other half of the precondition: source index 0 really is the live
// roadmap in a plan built from real discovery. The assertion is on the PLAN, not
// on Discovery — Discovery already documents the guarantee, so a leg stopping
// there would test the type that was never in doubt; what is untested is the
// plan builder's order preservation, which is what leg (a) rests on.
TEST(roadmap_migrate_load, Ants3815Inv2bPlanSourceZeroIsTheLiveRoadmap) {
    const CopiedRoot src("baseline");
    const MigrationPlan plan = src.plan();
    ASSERT_GT(plan.sources.size(), 1) << "the fixture must carry archives too";
    EXPECT_EQ(QFileInfo(plan.sources.at(0).path).canonicalFilePath().toStdString(),
              QFileInfo(src.root + QStringLiteral("/ROADMAP.md"))
                  .canonicalFilePath().toStdString())
        << "INV-2: breaks when planFrom() reorders sources — leg (a) stays green "
           "and the stored value becomes an archive's";
}

// --------------------------------------------------------- ANTS-3815 INV-7 --
// Every refusal on the write path aborts the load and names its cause.
TEST(roadmap_migrate_load, Ants3815Inv7SourceFormatWriteRefusals) {
    Fixture f;
    QString err;
    ASSERT_TRUE(f.store.open(&err)) << err.toStdString();

    // A committed project to aim the valid cases at.
    const auto seeded = RoadmapMigrateLoad::load(
        f.store, planOf({item(QStringLiteral("A-1"), QStringLiteral("one"),
                              QStringLiteral("s"), 0)}), f.opts());
    ASSERT_TRUE(seeded.ok) << seeded.error.toStdString();

    // (1) An unknown projectId. THE case that earns numRowsAffected(): an UPDATE
    // matching no row SUCCEEDS in SQLite, so a setter returning the bare exec()
    // result reports having written a project that does not exist — ANTS-3767's
    // failure mode one column along.
    err.clear();
    EXPECT_FALSE(f.store.setProjectSourceFormat(999999, QStringLiteral("ants-v1"), &err));
    EXPECT_FALSE(err.isEmpty()) << "a refusal must carry its reason";

    // (2) A format outside § 2.1's CHECK set.
    err.clear();
    EXPECT_FALSE(f.store.setProjectSourceFormat(seeded.projectId,
                                                QStringLiteral("klingon"), &err));
    EXPECT_FALSE(err.isEmpty());

    // (3) A plan with no sources — refused BEFORE the loader indexes them.
    // QVector::at() is unchecked in a release build, so this guard is what stands
    // between an empty plan and undefined behaviour.
    MigrationPlan empty = planOf({item(QStringLiteral("B-1"), QStringLiteral("two"),
                                       QStringLiteral("s"), 0)});
    empty.sources.clear();
    const auto out = RoadmapMigrateLoad::load(f.store, empty, f.opts());
    EXPECT_FALSE(out.ok);
    EXPECT_FALSE(out.error.isEmpty());
    // And it did not commit: the only project row is the seeded one.
    EXPECT_EQ(f.count(QStringLiteral("project")), 1)
        << "a refused load must leave no project row behind";
    EXPECT_EQ(f.scalar(QStringLiteral(
                  "SELECT COUNT(*) FROM item WHERE id = 'B-1'")).toStdString(),
              std::string("0"));

    // (4) A plan whose LIVE source carries an empty format. § 2.1's CHECK admits
    // '' on purpose — it is what a version-1 row takes when the rung runs — so
    // nothing below Loader::run() would stop this, and it is the one input that
    // manufactures a freshly-migrated row indistinguishable from a pre-bump one.
    // § 2.4 then dispatches that project as version 1 forever, leaving INV-6's
    // drift refusal unreachable for it with no error anywhere.
    //
    // findRoadmaps() cannot produce this; a caller-built plan can, and load()
    // cannot tell the two apart. That is precisely why the guard is in the
    // loader and not left to the column.
    MigrationPlan blank = planOf({item(QStringLiteral("C-1"), QStringLiteral("three"),
                                       QStringLiteral("s"), 0)});
    blank.sources[0].format = QString::fromUtf8("");
    const auto blankOut = RoadmapMigrateLoad::load(f.store, blank, f.opts());
    EXPECT_FALSE(blankOut.ok)
        << "a migration may not record '' — it means \"not recorded\"";
    EXPECT_FALSE(blankOut.error.isEmpty()) << "a refusal must carry its reason";
    EXPECT_EQ(f.scalar(QStringLiteral(
                  "SELECT COUNT(*) FROM item WHERE id = 'C-1'")).toStdString(),
              std::string("0"));
    // The seeded project's recorded format is untouched by the refused load.
    const auto seededRow = f.store.readProject(seeded.projectId, &err);
    ASSERT_TRUE(seededRow.has_value()) << err.toStdString();
    EXPECT_EQ(seededRow->sourceFormat.toStdString(), std::string("ants-v1"));
}

// -------------------------------------------------------- ANTS-3796 INV-4 --
// The migration assigns positions that are a permutation of 0 … n-1 over the
// sections a run's plan names, in document order across all its sources.
//
// Scoped to the PLAN's sections because § 2.3.1 keeps a heading deleted from a
// re-run's source, stale position and all: a whole-table permutation assertion
// would be false on any re-run that dropped a heading, which is an ordinary
// re-run and not an error. This fixture is a first load, so the two sets
// coincide — the scoping is stated so a later re-run leg cannot be added
// against a claim that was never made.
TEST(roadmap_migrate_load, Ants3796Inv4PositionsAreADocumentOrderPermutation) {
    const CopiedRoot src("baseline");
    QTemporaryDir dbDir;
    RoadmapStore store(dbDir.path() + QStringLiteral("/roadmap.sqlite"),
                       RoadmapStore::kDefaultHistoryCapBytes,
                       RoadmapStore::Access::Bulk);
    QString err;
    ASSERT_TRUE(store.open(&err)) << err.toStdString();

    RoadmapMigrateLoad::Options o;
    o.changedAt = QStringLiteral("2026-08-01T10:00:00Z");
    o.projectRoot = src.root;

    const MigrationPlan plan = src.plan();
    ASSERT_EQ(plan.sources.size(), 3);
    const auto out = RoadmapMigrateLoad::load(store, plan, o);
    ASSERT_TRUE(out.ok) << out.error.toStdString();

    // Read back through the typed enumerator, which is what makes the sort key
    // reachable at all — the alternative is SELECT section_id in raw SQL plus a
    // point lookup per row, the reach-past-the-reader § 2.3.1 exists to stop.
    const auto rows = store.listSections(out.projectId, &err);
    ASSERT_TRUE(rows.has_value()) << err.toStdString();
    ASSERT_EQ(rows->size(), plan.sections.size())
        << "a first load writes exactly the plan's sections";

    // Leg 1 — DENSE: the positions are a permutation of 0 … n-1. Asserted here
    // rather than left to a UNIQUE constraint (§ 2.1 declines one), because the
    // reachable bug is a loader that numbers PER SOURCE and restarts at 0 for
    // each archive — which produces duplicates that § 2.2's tie-break then
    // hides behind a plausible slug order.
    QList<int> positions;
    for (const RoadmapStore::SectionRow &r : std::as_const(*rows))
        positions << r.position;
    std::sort(positions.begin(), positions.end());
    QList<int> dense;
    for (int i = 0; i < rows->size(); ++i)
        dense << i;
    EXPECT_EQ(positions, dense)
        << "INV-4: positions are not a permutation of 0 … n-1 — the loader is numbering per "
           "source rather than across the whole plan";

    // Leg 2 — every LIVE-roadmap section precedes every archive section. Index
    // 0 IS the live roadmap (roadmapmigrate.h), so this is a real ordering
    // claim and not the vacuous "an earlier-indexed archive comes first".
    int liveMax = -1, archiveMin = INT_MAX;
    QMap<int, QList<int>> bySource;   // sourceIndex -> that source's positions
    for (const PlannedSection &s : plan.sections) {
        const QString slug = s.slug.isNull() ? QString::fromUtf8("") : s.slug;
        const auto sid = store.findSection(out.projectId, slug, &err);
        ASSERT_TRUE(sid.has_value()) << slug.toStdString() << ": " << err.toStdString();
        const auto row = store.readSection(*sid, &err);
        ASSERT_TRUE(row.has_value()) << err.toStdString();
        if (s.sourceIndex == 0)
            liveMax = std::max(liveMax, row->position);
        else
            archiveMin = std::min(archiveMin, row->position);
        bySource[s.sourceIndex] << row->position;
    }
    ASSERT_GT(liveMax, -1) << "the live roadmap contributes sections";
    ASSERT_LT(archiveMin, INT_MAX) << "0.6.md contributes sections";
    EXPECT_LT(liveMax, archiveMin)
        << "INV-4: an archive section sorted before a live-roadmap one — breaks when the "
           "ordinal is walked in plan order rather than (sourceIndex, firstLine)";

    // Leg 3 — archive sections follow one another in sourceIndex order, so a
    // second rotated file cannot interleave with the first.
    int previousMax = -1;
    for (auto it = bySource.constBegin(); it != bySource.constEnd(); ++it) {
        const auto [lo, hi] = std::minmax_element(it->constBegin(), it->constEnd());
        EXPECT_GT(*lo, previousMax)
            << "source " << it.key() << " interleaves with an earlier source";
        previousMax = *hi;
    }
}

// The same fixture through a differently-spelled but EQUIVALENT root stores
// byte-identical values. The symlinked-root leg is the only detector for a
// half-canonicalised conversion; the trailing-slash leg passes against it,
// because QDir normalises that much on its own.
TEST(roadmap_migrate_load, Ants3782Inv14EquivalentRootSpellingsAgree) {
    const CopiedRoot src("baseline");

    const auto storedFor = [&](const QString &rootSpelling) {
        QTemporaryDir dbDir;
        RoadmapStore store(dbDir.path() + QStringLiteral("/roadmap.sqlite"),
                           RoadmapStore::kDefaultHistoryCapBytes,
                           RoadmapStore::Access::Bulk);
        QString err;
        EXPECT_TRUE(store.open(&err)) << err.toStdString();
        RoadmapMigrateLoad::Options o;
        o.changedAt = QStringLiteral("2026-08-01T10:00:00Z");
        o.projectRoot = rootSpelling;
        QString derr;
        const auto disc = RoadmapMigrate::findRoadmaps(rootSpelling, &derr);
        EXPECT_TRUE(disc.has_value()) << derr.toStdString();
        if (!disc) return QStringLiteral("<no discovery>");
        const auto plan = RoadmapMigrate::planFrom(*disc, QStringLiteral("a"),
                                                   QStringLiteral("a"));
        const auto out = RoadmapMigrateLoad::load(store, plan, o);
        EXPECT_TRUE(out.ok) << out.error.toStdString();
        return sqlSourcePath(store, QStringLiteral("0-6-features"));
    };

    const QString plain = storedFor(src.root);
    EXPECT_EQ(plain, QStringLiteral("docs/roadmap/0.6.md"));

    EXPECT_EQ(storedFor(src.root + QLatin1Char('/')), plain)
        << "INV-14: a trailing slash must not change the stored value — and "
           "this leg PASSES against a half-canonicalised conversion, which is "
           "why it cannot be the only one";

    // A path through a symlink: absoluteFilePath() does not resolve one, so
    // canonicalising only ONE side computes a path OUT of the project.
    const QString link = src.dir.path() + QStringLiteral("/link");
    ASSERT_TRUE(QFile::link(src.root, link)) << "could not create the symlink";
    EXPECT_EQ(storedFor(link), plain)
        << "INV-14: breaks when EITHER side of the conversion is left "
           "un-canonicalised — canonicalise only the root and the result is a "
           "path computed OUT of the project (../link/docs/…); canonicalise "
           "only the source and the mirror defect appears. This leg is the only "
           "detector for both";
}

// -------------------------------------------------------- ANTS-3782 INV-28 --
// A source whose stored value would be unplaceable REFUSES the project.
//
// Each leg CONSTRUCTS the plan directly rather than planning a fixture root:
// none of the three shapes is reachable through findRoadmaps(), which
// enumerates only docs/roadmap/ entries matching its regex and rejects
// symlinks. They survive because load() takes a MigrationPlan and cannot tell
// which producer built it — the same technique INV-1 above uses for its
// off-enum status, and for the same reason.
TEST(roadmap_migrate_load, Ants3782Inv28UnplaceableSourceRefusesTheProject) {
    struct Leg {
        const char *what;
        QString sourcePath;                 // relative to the root, or absolute
        bool absolute;
    };

    QTemporaryDir outer;
    const QString root = outer.path() + QStringLiteral("/proj");
    ASSERT_TRUE(QDir().mkpath(root + QStringLiteral("/docs/roadmap")));
    ASSERT_TRUE(QDir().mkpath(root + QStringLiteral("/docs/archive")));
    ASSERT_TRUE(QDir().mkpath(outer.path() + QStringLiteral("/outside")));
    ASSERT_TRUE(QFile::copy(archivesDir() + QStringLiteral("/baseline/docs/roadmap/0.6.md"),
                            root + QStringLiteral("/docs/archive/0.6.md")));
    ASSERT_TRUE(QFile::copy(archivesDir() + QStringLiteral("/baseline/docs/roadmap/0.6.md"),
                            outer.path() + QStringLiteral("/outside/0.6.md")));

    const QVector<Leg> legs = {
        // Leg 1 — a source whose canonicalFilePath() is EMPTY. Qt returns the
        // empty string for a path that does not resolve; in production this is
        // a source deleted between discovery and load.
        {"a source that does not resolve",
         root + QStringLiteral("/docs/roadmap/gone-0.6.md"), true},
        // Leg 2 — canonicalises OUTSIDE the root, yielding a ../ value § 2.5's
        // membership test can never match.
        {"a source outside the project root",
         outer.path() + QStringLiteral("/outside/0.6.md"), true},
        // Leg 3 — INSIDE the root but outside docs/roadmap/. Stores cleanly,
        // matches nothing, and is the same silently-unplaceable section by a
        // quieter route.
        {"a source inside the root but outside docs/roadmap/",
         root + QStringLiteral("/docs/archive/0.6.md"), true},
    };

    for (const Leg &leg : legs) {
        QTemporaryDir dbDir;
        RoadmapStore store(dbDir.path() + QStringLiteral("/roadmap.sqlite"),
                           RoadmapStore::kDefaultHistoryCapBytes,
                           RoadmapStore::Access::Bulk);
        QString err;
        ASSERT_TRUE(store.open(&err)) << err.toStdString();

        MigrationPlan p = planOf({item(QStringLiteral("A-1"),
                                       QStringLiteral("An item."),
                                       QStringLiteral("s"), 0)});
        // planOf() supplies sources[0], the live roadmap; this is the archive
        // whose converted value the guard must reject.
        RoadmapMigrate::Source arc;
        arc.path = leg.sourcePath;
        arc.format = QStringLiteral("ants-v1");
        p.sources.append(arc);

        RoadmapMigrateLoad::Options o;
        o.changedAt = QStringLiteral("2026-08-01T10:00:00Z");
        o.projectRoot = root;

        const auto out = RoadmapMigrateLoad::load(store, p, o);
        EXPECT_FALSE(out.ok) << "INV-28 (" << leg.what << "): expected a refusal";
        bool sawCode = false;
        for (const auto &n : out.notes)
            if (n.code == QLatin1String("source_unplaceable")) sawCode = true;
        EXPECT_TRUE(sawCode)
            << "INV-28 (" << leg.what << "): breaks when the guard is written "
               "as \"refuse a path beginning ../\", which passes legs one and "
               "two and STORES leg three — a section that no render can place "
               "and no error reports, which is § 1's silent loss reappearing "
               "inside the fix for it";
        for (const QString &t : {QStringLiteral("project"), QStringLiteral("section"),
                                 QStringLiteral("item")}) {
            QSqlQuery q(RoadmapStoreTestAccess::db(store));
            ASSERT_TRUE(q.exec(QStringLiteral("SELECT COUNT(*) FROM ") + t) && q.next());
            EXPECT_EQ(q.value(0).toInt(), 0)
                << "INV-28 (" << leg.what << "): " << t.toStdString()
                << " must be empty — nothing is written";
        }
    }
}

// ANTS-3766 § 6.3 — the corpus run, over this project's ACTUAL root.
//
// DISABLED by default, following this project's existing `CorpusCalibration`
// convention: it reads a real tree outside the fixture set, so it is a
// measuring instrument rather than an assertion, and its figures are recorded
// in § 6.3 rather than enforced here. Run it with
//   ctest --test-dir build -R CorpusArchiveRun -V
// after passing ANTS_PROJECT_ROOT, or it self-skips.
//
// § 6.3 asks for three figures: the archive item count reaching the store, the
// SECOND run's Outcome (INV-9 end-to-end on real data), and the slug list
// assigned to the two real archives.
TEST(roadmap_migrate_load, DISABLED_CorpusArchiveRun) {
    const QByteArray envRoot = qgetenv("ANTS_PROJECT_ROOT");
    if (envRoot.isEmpty()) {
        GTEST_SKIP() << "set ANTS_PROJECT_ROOT to the project to migrate";
    }
    const QString root = QString::fromUtf8(envRoot);

    QString err;
    const auto disc = RoadmapMigrate::findRoadmaps(root, &err);
    ASSERT_TRUE(disc.has_value()) << "discovery refused: " << err.toStdString();
    printf("sources: %d\n", int(disc->sources.size()));
    for (const auto &s : disc->sources)
        printf("  %-28s format=%s\n",
               QFileInfo(s.path).fileName().toUtf8().constData(),
               s.format.toUtf8().constData());

    const MigrationPlan plan =
        RoadmapMigrate::planFrom(*disc, QStringLiteral("Ants_Terminal"),
                                 QStringLiteral("ants"));

    // Figure 3 — the slug list assigned to each real archive.
    for (int i = 1; i < plan.sources.size(); ++i) {
        printf("slugs for %s:\n",
               QFileInfo(plan.sources.at(i).path).fileName().toUtf8().constData());
        for (const auto &s : plan.sections)
            if (s.sourceIndex == i)
                printf("    %s\n", s.slug.toUtf8().constData());
    }

    // Figure 1 — archive items reaching the store.
    int archiveItems = 0;
    for (const auto &it : plan.items) if (it.sourceIndex >= 1) ++archiveItems;
    printf("archive items planned: %d (of %d total)\n",
           archiveItems, int(plan.items.size()));
    for (const auto &n : plan.notes)
        printf("note: %-24s src=%d line=%d %s\n", n.code.toUtf8().constData(),
               n.sourceIndex, n.line, n.detail.left(60).toUtf8().constData());

    QTemporaryDir dbDir;
    RoadmapStore store(dbDir.path() + QStringLiteral("/roadmap.sqlite"),
                       RoadmapStore::kDefaultHistoryCapBytes,
                       RoadmapStore::Access::Bulk);
    ASSERT_TRUE(store.open(&err)) << err.toStdString();
    RoadmapMigrateLoad::Options o;
    o.changedAt = QStringLiteral("2026-08-01T10:00:00Z");
    o.projectRoot = root;

    const auto r1 = RoadmapMigrateLoad::load(store, plan, o);
    printf("run 1: ok=%d inserted=%d updated=%d unchanged=%d orphaned=%d "
           "ids=%d sections=%d elements=%d err=%s\n",
           int(r1.ok), r1.itemsInserted, r1.itemsUpdated, r1.itemsUnchanged,
           r1.itemsOrphaned, r1.idsAllocated, r1.sectionsWritten,
           r1.elementsWritten, r1.error.toUtf8().constData());
    ASSERT_TRUE(r1.ok);

    // Figure 2 — the SECOND run's Outcome, on real data.
    const auto r2 = RoadmapMigrateLoad::load(store, plan, o);
    printf("run 2: ok=%d inserted=%d updated=%d unchanged=%d orphaned=%d "
           "ids=%d sections=%d elements=%d\n",
           int(r2.ok), r2.itemsInserted, r2.itemsUpdated, r2.itemsUnchanged,
           r2.itemsOrphaned, r2.idsAllocated, r2.sectionsWritten,
           r2.elementsWritten);

    // What the archives' sections actually stored.
    QSqlQuery q(RoadmapStoreTestAccess::db(store));
    ASSERT_TRUE(q.exec(QStringLiteral(
        "SELECT slug, source_path FROM section WHERE source_path IS NOT NULL "
        "ORDER BY slug")));
    while (q.next())
        printf("stored: %-40s <- %s\n", q.value(0).toString().toUtf8().constData(),
               q.value(1).toString().toUtf8().constData());
}

// ANTS-4428 — two plan items claiming one id_fold are refused BY NAME, before
// the insert turns it into a bare SQL constraint message.
//
// The load is one transaction, so this refusal costs every item in the plan;
// the whole point of the check is that the envelope then says which two bullets
// to edit. Both sources are asserted: the message names the id and both
// `path:line` sites, and nothing is committed.
TEST(RoadmapMigrateLoad, DuplicateIdFoldRefusesWithBothSites) {
    Fixture f;
    QString err;
    ASSERT_TRUE(f.store.open(&err)) << err.toStdString();

    // Case-folded, because that is the store's identity — `UNIQUE
    // (project_id, id_fold)` is over `lower(id)`, so a case-only difference
    // is a collision and not a distinct id.
    QVector<PlannedItem> items{
        item(QStringLiteral("Photo mode"), QStringLiteral("first"), QStringLiteral("s"), 0),
        item(QStringLiteral("A-2"), QStringLiteral("unrelated"), QStringLiteral("s"), 1),
        item(QStringLiteral("photo MODE"), QStringLiteral("second"), QStringLiteral("s"), 2),
    };
    items[0].firstLine = 2850;
    items[2].firstLine = 2903;
    items[2].idOrigin = QStringLiteral("quarantined");

    const auto out = RoadmapMigrateLoad::load(f.store, planOf(items), f.opts());
    EXPECT_FALSE(out.ok) << "a duplicate id_fold must refuse";
    const std::string msg = out.error.toStdString();
    // Each site with its OWN spelling: the fold is case-insensitive, so a
    // message quoting one spelling twice sends the reader after a string that
    // occurs once.
    EXPECT_NE(msg.find("'Photo mode' at"), std::string::npos)
        << "the refusal must quote the FIRST claimant as written: " << msg;
    EXPECT_NE(msg.find("'photo MODE' at"), std::string::npos)
        << "the refusal must quote the SECOND claimant as written: " << msg;
    EXPECT_NE(msg.find(":2850"), std::string::npos)
        << "the refusal must name the FIRST claimant's line: " << msg;
    EXPECT_NE(msg.find(":2903"), std::string::npos)
        << "the refusal must name the SECOND claimant's line: " << msg;
    // The bare SQL abort this replaces. Seeing it again means the check was
    // bypassed and the constraint caught the collision at putItem() instead.
    EXPECT_EQ(msg.find("UNIQUE constraint failed"), std::string::npos) << msg;
    EXPECT_EQ(f.count(QStringLiteral("item")), 0) << "the transaction must roll back";
}

// ANTS-5662 — an id-bearing bullet whose headline parsed empty (no bold span:
// `- 📋 [X-0001] Plain text.`, or an unclosed `**`) reached putItem() and died
// as `NOT NULL constraint failed: item.headline`, naming no bullet. rusty-psn
// bisected its file four times to find it. The refusal names the bullet's id
// and `path:line`, and holds for a dry run, which is how it was first met.
TEST(RoadmapMigrateLoad, Ants5662EmptyHeadlineRefusesWithItsSite) {
    for (const bool dryRun : {true, false}) {
        Fixture f;
        QString err;
        ASSERT_TRUE(f.store.open(&err)) << err.toStdString();

        QVector<PlannedItem> items{
            item(QStringLiteral("X-0001"), QStringLiteral("fine"), QStringLiteral("s"), 0),
            item(QStringLiteral("X-0002"), QString(), QStringLiteral("s"), 1),
        };
        items[1].firstLine = 42;

        const auto out = RoadmapMigrateLoad::load(f.store, planOf(items), f.opts(dryRun));
        EXPECT_FALSE(out.ok) << "dryRun=" << dryRun;
        const std::string msg = out.error.toStdString();
        EXPECT_NE(msg.find("'X-0002' at /nowhere/ROADMAP.md:42"), std::string::npos)
            << "the refusal must name the bullet and its line: " << msg;
        EXPECT_EQ(msg.find("NOT NULL constraint failed"), std::string::npos) << msg;
        EXPECT_EQ(f.count(QStringLiteral("item")), 0) << "nothing may be written";
    }
}

// The same check must not fire on ids that merely look similar — it keys on the
// case-folded id and nothing else, so a shared prefix or a shared headline is
// not a collision.
TEST(RoadmapMigrateLoad, DistinctIdsAreNotTreatedAsDuplicates) {
    Fixture f;
    QString err;
    ASSERT_TRUE(f.store.open(&err)) << err.toStdString();

    QVector<PlannedItem> items{
        item(QStringLiteral("Photo mode"), QStringLiteral("same headline"),
             QStringLiteral("s"), 0),
        item(QStringLiteral("Photo mode 2"), QStringLiteral("same headline"),
             QStringLiteral("s"), 1),
        item(QString(), QStringLiteral("id-less"), QStringLiteral("s"), 2),
        item(QString(), QStringLiteral("id-less"), QStringLiteral("s"), 3),
    };

    const auto out = RoadmapMigrateLoad::load(f.store, planOf(items), f.opts());
    EXPECT_TRUE(out.ok) << out.error.toStdString();
    EXPECT_EQ(f.count(QStringLiteral("item")), 4);
}

// INV-16 — a defaulted plan value never overwrites a non-empty stored value.
//
// Both plans are constructed rather than parsed, for INV-1's reason applied to
// a different field: `kind` and `source` are trailer LINES, so a source bullet
// that drops them also changes `body`, and a markdown-driven recipe would move
// two columns while claiming to move one.
//
// The two plans differ in BOTH text and provenance, never provenance alone:
// applyPlanFields() opens each iteration with `f.planText == f.storedText` ->
// continue, BEFORE provenanceFor() is consulted, so a plan flipping only the
// provenance map short-circuits on every field, never reaches the rule, and
// raises zero notes while itemsUpdated == 0 passes vacuously.
namespace {

int noteCount(const RoadmapMigrateLoad::Outcome &o, const char *code) {
    int n = 0;
    for (const RoadmapMigrate::Note &note : o.notes) {
        if (note.code == QLatin1String(code))
            ++n;
    }
    return n;
}

// `item()` leaves kind/source provenance unset, which provenanceFor() reads as
// `asserted`. This spells both halves out so the contrast is on the page.
PlannedItem itemWithProv(const QString &id, const QString &kind, const QString &source,
                         const QString &prov) {
    PlannedItem it = item(id, QStringLiteral("headline"), QStringLiteral("s"), 0);
    it.kind = kind;
    it.source = source;
    it.provenance.insert(QStringLiteral("kind"), prov);
    it.provenance.insert(QStringLiteral("source"), prov);
    return it;
}

}  // namespace

TEST(RoadmapMigrateLoad, Inv16DefaultedDoesNotOverwriteAStoredValue) {
    Fixture f;
    QString err;
    ASSERT_TRUE(f.store.open(&err)) << err.toStdString();

    const MigrationPlan asserted =
        planOf({itemWithProv(QStringLiteral("A-1"), QStringLiteral("fix"),
                             QStringLiteral("a-real-source"), QStringLiteral("asserted"))});
    const auto first = RoadmapMigrateLoad::load(f.store, asserted, f.opts());
    ASSERT_TRUE(first.ok) << first.error.toStdString();
    ASSERT_EQ(f.scalar(QStringLiteral("SELECT kind FROM item")), QStringLiteral("fix"));

    // The imported defaults, exactly as makeItem() supplies them when a bullet
    // declares neither: `implement` / `planned`, provenance `defaulted`.
    const MigrationPlan defaulted =
        planOf({itemWithProv(QStringLiteral("A-1"), QStringLiteral("implement"),
                             QStringLiteral("planned"), QStringLiteral("defaulted"))});
    const auto second = RoadmapMigrateLoad::load(f.store, defaulted, f.opts());
    ASSERT_TRUE(second.ok) << second.error.toStdString();

    EXPECT_EQ(f.scalar(QStringLiteral("SELECT kind FROM item")), QStringLiteral("fix"));
    EXPECT_EQ(f.scalar(QStringLiteral("SELECT source FROM item")),
              QStringLiteral("a-real-source"));
    EXPECT_EQ(noteCount(second, "field_conflict"), 2);

    // The leg that matters: a rule suppressing the write but still counting the
    // item reports a change it did not make, which makes INV-2's idempotence
    // claim false on every corpus carrying an undeclared field.
    EXPECT_EQ(second.itemsUpdated, 0);
    EXPECT_EQ(second.itemsUnchanged, 1);
}

// Second leg — the rule constrains UPDATES only, never inserts, so a migration
// can still ADD information. This is the reachable form of that guarantee.
//
// The obvious recipe — a matched item whose stored `source` is empty — is
// UNBUILDABLE and was specified before it was run. `item.source`, `item.kind`
// and `item.status` are all TEXT NOT NULL, and both writers (`putItem()` and
// `setItemField()`) bind an empty QString as SQL NULL, so every attempt to
// seed one aborts on the constraint. Those three are exactly the columns the
// defaulted rule can fire on, so `f.storedEmpty` is unreachable for all of
// them and the empty-stored branch is vacuous on the update path. The ADD that
// actually occurs is a new item, which never reaches applyPlanFields().
TEST(RoadmapMigrateLoad, Inv16DefaultedIsStoredOnAnInsert) {
    Fixture f;
    QString err;
    ASSERT_TRUE(f.store.open(&err)) << err.toStdString();

    const MigrationPlan defaulted =
        planOf({itemWithProv(QStringLiteral("A-1"), QStringLiteral("implement"),
                             QStringLiteral("planned"), QStringLiteral("defaulted"))});
    const auto out = RoadmapMigrateLoad::load(f.store, defaulted, f.opts());
    ASSERT_TRUE(out.ok) << out.error.toStdString();

    // A rule applied to the insert path too would leave these unset or refuse
    // the row outright; the migration would then lose information rather than
    // decline to overwrite it.
    EXPECT_EQ(f.scalar(QStringLiteral("SELECT kind FROM item")), QStringLiteral("implement"));
    EXPECT_EQ(f.scalar(QStringLiteral("SELECT source FROM item")), QStringLiteral("planned"));
    EXPECT_EQ(out.itemsInserted, 1);
    EXPECT_EQ(noteCount(out, "field_conflict"), 0);
}

// ANTS-4501 INV-4 — a re-migration never clears a stamped date.
// Contract: docs/specs/ANTS-4501-roadmap-report.md § 2.2, § 3.
//
// The same shape as Inv3ReRunKeepsFieldsThePlanDoesNotCarry above, and here for
// the same reason: `created`, `last_modified` and `shipped` are outside
// Loader::fieldsOf() because a source file cannot express them, so a re-run must
// never clear one (ANTS-3765 INV-3). This locks that. It breaks the moment the
// three columns are added to the plan's field set — the plan cannot fill them,
// so every one would arrive empty and the empty-does-not-overwrite rule would be
// the only thing between a stamp and its deletion.
//
// It also pins the loader's INSERT half: a fresh load leaves all three NULL. A
// stamp placed inside RoadmapStore::setItemField() or putItem() rather than in
// the roadmap_log callers would date every migrated row to the migration day,
// and INV-2's never-overwrite guard would then make that false date permanent.
TEST(roadmap_migrate_load, Ants4501Inv4ReMigrationKeepsStampedDates) {
    Fixture f;
    QString err;
    ASSERT_TRUE(f.store.open(&err)) << err.toStdString();

    const MigrationPlan p =
        planOf({item(QStringLiteral("A-1"), QStringLiteral("one"), QStringLiteral("s"), 0)});
    ASSERT_TRUE(RoadmapMigrateLoad::load(f.store, p, f.opts()).ok);

    // The insert half: migration stamps nothing.
    EXPECT_EQ(f.scalar(QStringLiteral(
                  "SELECT COUNT(*) FROM item WHERE id = 'A-1' AND created IS NULL "
                  "AND last_modified IS NULL AND shipped IS NULL")),
              QStringLiteral("1"))
        << "the migration loader stamped a date column on insert";

    const qint64 pk =
        f.scalar(QStringLiteral("SELECT item_pk FROM item WHERE id = 'A-1'")).toLongLong();
    ASSERT_TRUE(f.store.setItemField(pk, QStringLiteral("created"),
                                     QStringLiteral("2026-01-02"), &err)) << err.toStdString();
    ASSERT_TRUE(f.store.setItemField(pk, QStringLiteral("last_modified"),
                                     QStringLiteral("2026-02-03"), &err)) << err.toStdString();
    ASSERT_TRUE(f.store.setItemField(pk, QStringLiteral("shipped"),
                                     QStringLiteral("2026-03-04"), &err)) << err.toStdString();

    const auto again = RoadmapMigrateLoad::load(f.store, p, f.opts());
    ASSERT_TRUE(again.ok) << again.error.toStdString();

    EXPECT_EQ(f.scalar(QStringLiteral("SELECT created FROM item WHERE id = 'A-1'")),
              QStringLiteral("2026-01-02"));
    EXPECT_EQ(f.scalar(QStringLiteral("SELECT last_modified FROM item WHERE id = 'A-1'")),
              QStringLiteral("2026-02-03"));
    EXPECT_EQ(f.scalar(QStringLiteral("SELECT shipped FROM item WHERE id = 'A-1'")),
              QStringLiteral("2026-03-04"))
        << "a re-migration cleared a stamped date, so every report figure it "
           "feeds is silently re-derived from an emptier corpus on each run";
}

// ANTS-4483 — the render's INV-5 Layman gate is a property of the roadmap as a
// whole and is fully knowable at migrate time, but it first fires at the next
// write. ANTS-4628 narrowed that to the items a write touches, which makes it a
// per-item trap rather than a project-wide one; it did not remove it. The
// session that hits the refusal is still not the session that ran the
// migration, and has no reason to connect the two.
//
// So the load reports the ids up front. The gate is the render's own, reached
// by a scopeless dry render, not a second copy of the predicate.
TEST(RoadmapMigrateLoad, Ants4483GateFailuresAreReportedAtMigrateTime) {
    Fixture f;
    ASSERT_TRUE(f.store.open());

    // `item()` builds `planned`, which isOpen() accepts, at a default
    // visibility, which isRenderable() accepts. So an item it builds trips the
    // gate exactly when it carries no layman.
    QVector<PlannedItem> items{
        item(QStringLiteral("P-1"), QStringLiteral("no layman"), QStringLiteral("s"), 0),
        item(QStringLiteral("P-2"), QStringLiteral("has layman"), QStringLiteral("s"), 1),
        item(QStringLiteral("P-3"), QStringLiteral("also none"), QStringLiteral("s"), 2),
    };
    items[1].layman = QStringLiteral("A sentence a non-programmer can read.");

    const auto out = RoadmapMigrateLoad::load(f.store, planOf(items), f.opts());
    ASSERT_TRUE(out.ok) << out.error.toStdString();

    // Checked-and-empty and nobody-looked are different answers, so the flag is
    // asserted rather than inferred from the list being non-empty.
    EXPECT_TRUE(out.gateChecked);
    EXPECT_EQ(out.gateFailures.join(QStringLiteral(",")).toStdString(),
              std::string("P-1,P-3"));
}

// ANTS-4483 — and the dry run answers about the state it is PREVIEWING.
//
// This is the test that decides where the check lives. load() rolls its
// transaction back before returning, so a check placed after it would read an
// empty store here and report no failures at all — a confident clean bill of
// health for a migration that lands two ungated items. Only a check inside the
// transaction can see them.
TEST(RoadmapMigrateLoad, Ants4483DryRunGateSeesTheStateItPreviews) {
    Fixture f;
    ASSERT_TRUE(f.store.open());

    QVector<PlannedItem> items{
        item(QStringLiteral("P-1"), QStringLiteral("no layman"), QStringLiteral("s"), 0),
        item(QStringLiteral("P-2"), QStringLiteral("also none"), QStringLiteral("s"), 1),
    };

    const auto dry = RoadmapMigrateLoad::load(f.store, planOf(items), f.opts(true));
    ASSERT_TRUE(dry.ok) << dry.error.toStdString();

    EXPECT_TRUE(dry.gateChecked);
    EXPECT_EQ(dry.gateFailures.join(QStringLiteral(",")).toStdString(),
              std::string("P-1,P-2"));

    // The preview really did roll back: the rows it judged are not there now.
    EXPECT_EQ(f.count(QStringLiteral("item")), 0);
}

// ANTS-4522 — the reviewable plan must not say less than notes[] already
// knows. Games_Hub saw a `field_conflict` note on `headline` while
// updated_items[].fields for the same id listed only `body`, so a session
// doing the recommended thing — preview with dry_run, read updated_items as
// the plan — was told less than the run knew, and told it about the wrong
// column. Worse than no plan, because it reads as coverage.
//
// Both arrays are now filled from the same branches of the same loop, so they
// cannot disagree again.
TEST(RoadmapMigrateLoad, Ants4522SuppressedColumnsAppearInThePlan) {
    Fixture f;
    ASSERT_TRUE(f.store.open());

    PlannedItem first = item(QStringLiteral("P-1"), QStringLiteral("a headline"),
                             QStringLiteral("s"), 0);
    first.body = QStringLiteral("first body");
    ASSERT_TRUE(RoadmapMigrateLoad::load(f.store, planOf({first}), f.opts()).ok);

    // Second run: the headline comes back EMPTY while the stored one is not,
    // which is the "empty does not overwrite" branch — the write is declined
    // and a field_conflict is raised. The body genuinely moves.
    PlannedItem second = item(QStringLiteral("P-1"), QString(),
                              QStringLiteral("s"), 0);
    second.body = QStringLiteral("second body");
    const auto out = RoadmapMigrateLoad::load(f.store, planOf({second}), f.opts());
    ASSERT_TRUE(out.ok) << out.error.toStdString();

    ASSERT_EQ(out.updatedItems.size(), 1);
    const auto &u = out.updatedItems.first();
    EXPECT_EQ(u.id.toStdString(), std::string("P-1"));
    EXPECT_EQ(u.fields.join(QStringLiteral(",")).toStdString(), std::string("body"));
    EXPECT_EQ(u.fieldsSuppressed.join(QStringLiteral(",")).toStdString(),
              std::string("headline"));

    // The note and the plan name the same column. That agreement is the point.
    EXPECT_TRUE(hasNote(out, "field_conflict"));
    // And the stored headline really did survive, so `fields` was right to
    // leave it out — a union would have claimed a change that did not happen.
    EXPECT_EQ(f.scalar(QStringLiteral("SELECT headline FROM item")).toStdString(),
              std::string("a headline"));
}

// ANTS-4522, the half that was invisible rather than merely incomplete: an item
// whose differences are ALL suppressed changes nothing, so it used to qualify
// for updated_items nowhere and appeared only as a note. Its entry now carries
// an empty `fields` — the honest shape, since nothing moves.
TEST(RoadmapMigrateLoad, Ants4522SuppressionOnlyItemStillAppears) {
    Fixture f;
    ASSERT_TRUE(f.store.open());

    PlannedItem first = item(QStringLiteral("P-1"), QStringLiteral("a headline"),
                             QStringLiteral("s"), 0);
    first.body = QStringLiteral("same body");
    ASSERT_TRUE(RoadmapMigrateLoad::load(f.store, planOf({first}), f.opts()).ok);

    PlannedItem second = item(QStringLiteral("P-1"), QString(),
                              QStringLiteral("s"), 0);
    second.body = QStringLiteral("same body");
    const auto out = RoadmapMigrateLoad::load(f.store, planOf({second}), f.opts());
    ASSERT_TRUE(out.ok) << out.error.toStdString();

    // Nothing moved, so this is not an update...
    EXPECT_EQ(out.itemsUpdated, 0);
    EXPECT_EQ(out.itemsUnchanged, 1);
    // ...and it is still reported, which is what the preview was missing.
    ASSERT_EQ(out.updatedItems.size(), 1);
    EXPECT_TRUE(out.updatedItems.first().fields.isEmpty());
    EXPECT_EQ(out.updatedItems.first().fieldsSuppressed.join(QStringLiteral(","))
                  .toStdString(),
              std::string("headline"));
}

// ANTS-4507 — a field NAME without its values is still a bare count one level
// down: a whitespace re-parse and a real edit both read `fields:["body"]`. Each
// entry now carries the stored and planned text around the first difference,
// and where it starts, for moved and suppressed columns alike.
TEST(RoadmapMigrateLoad, Ants4507PlanCarriesBeforeAndAfterValues) {
    Fixture f;
    ASSERT_TRUE(f.store.open());

    PlannedItem first = item(QStringLiteral("P-1"), QStringLiteral("a headline"),
                             QStringLiteral("s"), 0);
    first.body = QString(100, QLatin1Char('x')) + QStringLiteral(" old tail");
    ASSERT_TRUE(RoadmapMigrateLoad::load(f.store, planOf({first}), f.opts()).ok);

    PlannedItem second = item(QStringLiteral("P-1"), QString(),
                              QStringLiteral("s"), 0);
    second.body = QString(100, QLatin1Char('x')) + QStringLiteral(" new tail");
    const auto out = RoadmapMigrateLoad::load(f.store, planOf({second}), f.opts(true));
    ASSERT_TRUE(out.ok) << out.error.toStdString();

    ASSERT_EQ(out.updatedItems.size(), 1);
    const auto &vals = out.updatedItems.first().values;
    ASSERT_EQ(vals.size(), 2);

    const auto &body = vals.at(1);
    EXPECT_EQ(body.field.toStdString(), std::string("body"));
    EXPECT_FALSE(body.suppressed);
    EXPECT_EQ(body.diffAt, 101);
    // The excerpt opens shortly before the difference, not at the start of a
    // 100-character run nobody needs to read.
    EXPECT_TRUE(body.from.endsWith(QStringLiteral(" old tail"))) << body.from.toStdString();
    EXPECT_TRUE(body.to.endsWith(QStringLiteral(" new tail"))) << body.to.toStdString();
    EXPECT_LT(body.from.size(), 100);

    const auto &head = vals.at(0);
    EXPECT_EQ(head.field.toStdString(), std::string("headline"));
    EXPECT_TRUE(head.suppressed);
    EXPECT_EQ(head.from.toStdString(), std::string("a headline"));
    EXPECT_TRUE(head.to.isEmpty());
    EXPECT_EQ(head.diffAt, 0);
}

// ANTS-4507 — a stored Source ending in a full stop renders unchanged (the
// render adds a stop only where one is missing) and re-imports without it. The
// two values render the same line, so the file cannot hold the difference and
// it is not drift. Measured: 71 of this project's 165 planned updates.
TEST(RoadmapMigrateLoad, Ants4507SourceDifferingOnlyByItsStopIsUnchanged) {
    Fixture f;
    ASSERT_TRUE(f.store.open());

    PlannedItem first = item(QStringLiteral("P-1"), QStringLiteral("a headline"),
                             QStringLiteral("s"), 0);
    first.source = QStringLiteral("in-session-2026-05-16 (follow-on).");
    ASSERT_TRUE(RoadmapMigrateLoad::load(f.store, planOf({first}), f.opts()).ok);

    PlannedItem second = first;
    second.source = QStringLiteral("in-session-2026-05-16 (follow-on)");
    const auto out = RoadmapMigrateLoad::load(f.store, planOf({second}), f.opts(true));
    ASSERT_TRUE(out.ok) << out.error.toStdString();
    EXPECT_EQ(out.itemsUpdated, 0);
    EXPECT_EQ(out.itemsUnchanged, 1);
    EXPECT_TRUE(out.updatedItems.isEmpty());

    // A real change to the value is still one.
    PlannedItem third = first;
    third.source = QStringLiteral("in-session-2026-05-17");
    const auto moved = RoadmapMigrateLoad::load(f.store, planOf({third}), f.opts(true));
    ASSERT_TRUE(moved.ok) << moved.error.toStdString();
    EXPECT_EQ(moved.itemsUpdated, 1);
}

// ---------------------------------------------------------------------------
// ANTS-4343 — INV-19. A synthesised row the source starts declaring becomes
// `parsed`, and no other origin moves. The plans are constructed: no parsed
// source yields an id-bearing item with idOrigin `synthesised`, which is the
// stored state legs (a) and (d) need.
namespace {

PlannedItem withOrigin(const QString &id, const QString &origin,
                       const QString &provId) {
    PlannedItem it = item(id, QStringLiteral("Same headline"), QStringLiteral("s"), 0);
    it.idOrigin = origin;
    it.provenance.insert(QStringLiteral("id"), provId);
    return it;
}

QString idProvenance(Fixture &f) {
    return QJsonDocument::fromJson(
               f.scalar(QStringLiteral("SELECT provenance FROM item")).toUtf8())
        .object()
        .value(QStringLiteral("id"))
        .toString();
}

}  // namespace

TEST(RoadmapMigrateLoad, Inv19SynthesisedRowTheSourceDeclaresBecomesParsed) {
    Fixture f;
    QString err;
    ASSERT_TRUE(f.store.open(&err)) << err.toStdString();

    const auto first = RoadmapMigrateLoad::load(
        f.store,
        planOf({withOrigin(QStringLiteral("X-1"), QStringLiteral("synthesised"),
                           QStringLiteral("migrated"))}),
        f.opts());
    ASSERT_TRUE(first.ok) << first.error.toStdString();
    ASSERT_EQ(f.scalar(QStringLiteral("SELECT id_origin FROM item")),
              QStringLiteral("synthesised"));

    const MigrationPlan declared = planOf(
        {withOrigin(QStringLiteral("X-1"), QStringLiteral("parsed"), QStringLiteral("asserted"))});
    const auto second = RoadmapMigrateLoad::load(f.store, declared, f.opts());
    ASSERT_TRUE(second.ok) << second.error.toStdString();
    EXPECT_EQ(f.scalar(QStringLiteral("SELECT id_origin FROM item")), QStringLiteral("parsed"));
    EXPECT_EQ(idProvenance(f), QStringLiteral("asserted"));
    EXPECT_EQ(f.scalar(QStringLiteral("SELECT COUNT(*) FROM history WHERE field = 'id_origin'")),
              QStringLiteral("1"));
    EXPECT_EQ(second.itemsUpdated, 1);
    EXPECT_EQ(second.itemsUpdatedGoverned, 0);
    ASSERT_EQ(second.updatedItems.size(), 1);
    EXPECT_TRUE(second.updatedItems.first().fields.contains(QStringLiteral("id_origin")));

    // A re-run over the same source finds `parsed` and writes nothing.
    const auto third = RoadmapMigrateLoad::load(f.store, declared, f.opts());
    ASSERT_TRUE(third.ok) << third.error.toStdString();
    EXPECT_EQ(third.itemsUpdated, 0);
    EXPECT_EQ(f.count(QStringLiteral("history")), 1);
}

// Leg (b) — § 2.6.1's fallback: an allocated `-S` row re-matched by headline
// under a hand-written id takes that id AND becomes `parsed`.
TEST(RoadmapMigrateLoad, Inv19FallbackReassignmentAlsoBecomesParsed) {
    Fixture f;
    QString err;
    ASSERT_TRUE(f.store.open(&err)) << err.toStdString();

    const auto first = RoadmapMigrateLoad::load(
        f.store, planOf({item({}, QStringLiteral("Same headline"), QStringLiteral("s"), 0)}),
        f.opts());
    ASSERT_TRUE(first.ok) << first.error.toStdString();
    ASSERT_EQ(f.scalar(QStringLiteral("SELECT id_origin FROM item")),
              QStringLiteral("synthesised"));

    const auto second = RoadmapMigrateLoad::load(
        f.store, planOf({item(QStringLiteral("PROJ-0007"), QStringLiteral("Same headline"),
                              QStringLiteral("s"), 0)}),
        f.opts());
    ASSERT_TRUE(second.ok) << second.error.toStdString();
    EXPECT_EQ(f.count(QStringLiteral("item")), 1);
    EXPECT_EQ(f.scalar(QStringLiteral("SELECT id FROM item")), QStringLiteral("PROJ-0007"));
    EXPECT_EQ(f.scalar(QStringLiteral("SELECT id_origin FROM item")), QStringLiteral("parsed"));
    EXPECT_EQ(idProvenance(f), QStringLiteral("asserted"));
}

// Legs (c) and (d) — no other transition: `quarantined` is not upgraded, and
// `parsed` is never downgraded.
TEST(RoadmapMigrateLoad, Inv19NoOtherOriginTransitionIsWritten) {
    const struct {
        const char *stored;
        const char *plan;
    } legs[] = {{"quarantined", "parsed"}, {"parsed", "quarantined"}};
    for (const auto &leg : legs) {
        Fixture f;
        QString err;
        ASSERT_TRUE(f.store.open(&err)) << err.toStdString();
        const QString stored = QString::fromLatin1(leg.stored);
        const auto first = RoadmapMigrateLoad::load(
            f.store,
            planOf({withOrigin(QStringLiteral("X-1"), stored, QStringLiteral("asserted"))}),
            f.opts());
        ASSERT_TRUE(first.ok) << first.error.toStdString();
        const auto second = RoadmapMigrateLoad::load(
            f.store,
            planOf({withOrigin(QStringLiteral("X-1"), QString::fromLatin1(leg.plan),
                               QStringLiteral("asserted"))}),
            f.opts());
        ASSERT_TRUE(second.ok) << second.error.toStdString();
        EXPECT_EQ(f.scalar(QStringLiteral("SELECT id_origin FROM item")), stored)
            << "stored " << leg.stored << ", plan " << leg.plan;
        EXPECT_EQ(second.itemsUpdated, 0) << "stored " << leg.stored << ", plan " << leg.plan;
    }
}

// Leg (e) — the plan side is the caller's check. An id-less re-match carries no
// plan origin and must stay `synthesised` / `migrated`, or it leaves § 2.6.1's
// key and is deleted and re-inserted on the next run.
TEST(RoadmapMigrateLoad, Inv19IdlessRematchStaysSynthesised) {
    Fixture f;
    QString err;
    ASSERT_TRUE(f.store.open(&err)) << err.toStdString();
    const MigrationPlan idless =
        planOf({item({}, QStringLiteral("Same headline"), QStringLiteral("s"), 0)});
    ASSERT_TRUE(RoadmapMigrateLoad::load(f.store, idless, f.opts()).ok);
    const auto again = RoadmapMigrateLoad::load(f.store, idless, f.opts());
    ASSERT_TRUE(again.ok) << again.error.toStdString();
    EXPECT_EQ(f.scalar(QStringLiteral("SELECT id_origin FROM item")),
              QStringLiteral("synthesised"));
    EXPECT_EQ(idProvenance(f), QStringLiteral("migrated"));
    EXPECT_EQ(again.itemsUpdated, 0);
}

// ANTS-4656 — INV-20. A field_conflict carries the item in Note::id and only
// the column in `detail`; every other note leaves `id` empty.
TEST(RoadmapMigrateLoad, Inv20FieldConflictCarriesTheIdApartFromTheColumn) {
    Fixture f;
    QString err;
    ASSERT_TRUE(f.store.open(&err)) << err.toStdString();
    const auto two = [](const QString &kind, const QString &prov) {
        PlannedItem a = itemWithProv(QStringLiteral("A-1"), kind,
                                     QStringLiteral("a-real-source"), prov);
        PlannedItem b = itemWithProv(QStringLiteral("A-2"), kind,
                                     QStringLiteral("a-real-source"), prov);
        b.headline = QStringLiteral("Second");
        b.position = 1;
        return planOf({a, b});
    };
    ASSERT_TRUE(RoadmapMigrateLoad::load(f.store,
                                         two(QStringLiteral("fix"), QStringLiteral("asserted")),
                                         f.opts())
                    .ok);
    const auto second = RoadmapMigrateLoad::load(
        f.store, two(QStringLiteral("implement"), QStringLiteral("defaulted")), f.opts());
    ASSERT_TRUE(second.ok) << second.error.toStdString();

    QStringList ids;
    for (const RoadmapMigrate::Note &n : second.notes) {
        if (n.code == QLatin1String("field_conflict") && n.detail == QLatin1String("kind")) {
            ids.append(n.id);
            continue;
        }
        EXPECT_TRUE(n.id.isEmpty()) << n.code.toStdString() << ": " << n.detail.toStdString();
    }
    EXPECT_EQ(ids, (QStringList{QStringLiteral("A-1"), QStringLiteral("A-2")}));
}

// ANTS-6649 row 1342 — § 2.11: a load note is about a store row, so it indexes
// no source and carries -1. At the default 0 it claimed the live roadmap. One
// leg per writer: note(), the refusal, and fieldConflict().
TEST(RoadmapMigrateLoad, Ants6649LoadNotesIndexNoSource) {
    Fixture f;
    QString err;
    ASSERT_TRUE(f.store.open(&err)) << err.toStdString();
    const auto expectAllUnindexed = [](const RoadmapMigrateLoad::Outcome &o,
                                       const char *code) {
        int seen = 0;
        for (const RoadmapMigrate::Note &n : o.notes) {
            if (n.code != QLatin1String(code)) continue;
            ++seen;
            EXPECT_EQ(n.sourceIndex, -1) << code;
        }
        EXPECT_GT(seen, 0) << code;
    };

    QVector<PlannedItem> items = fourItems();
    ASSERT_TRUE(RoadmapMigrateLoad::load(f.store, planOf(items), f.opts()).ok);
    const auto refused = RoadmapMigrateLoad::load(f.store, planOf({items[0]}), f.opts());
    // Non-fatal, and a store per leg: one writer's failure must not hide the
    // other two.
    EXPECT_FALSE(refused.ok);
    expectAllUnindexed(refused, "project_refused");
    expectAllUnindexed(refused, "mass_deletion");

    Fixture h;
    ASSERT_TRUE(h.store.open(&err)) << err.toStdString();
    ASSERT_TRUE(RoadmapMigrateLoad::load(h.store, planOf(items), h.opts()).ok);
    items.removeLast();
    const auto deleted = RoadmapMigrateLoad::load(h.store, planOf(items), h.opts());
    EXPECT_TRUE(deleted.ok) << deleted.error.toStdString();
    expectAllUnindexed(deleted, "deleted_item");

    Fixture g;
    ASSERT_TRUE(g.store.open(&err)) << err.toStdString();
    const auto one = [](const QString &kind, const QString &prov) {
        return planOf({itemWithProv(QStringLiteral("A-1"), kind,
                                    QStringLiteral("a-real-source"), prov)});
    };
    ASSERT_TRUE(RoadmapMigrateLoad::load(g.store,
                                         one(QStringLiteral("fix"), QStringLiteral("asserted")),
                                         g.opts())
                    .ok);
    const auto conflict = RoadmapMigrateLoad::load(
        g.store, one(QStringLiteral("implement"), QStringLiteral("defaulted")), g.opts());
    ASSERT_TRUE(conflict.ok) << conflict.error.toStdString();
    expectAllUnindexed(conflict, "field_conflict");
}

// ANTS-6649 row 1343 — the duplicate-id refusal's quarantine hint speaks only
// for the items whose idOrigin it read: "Neither" when both are quarantined,
// the one id when only one is, and no hint when neither is.
TEST(RoadmapMigrateLoad, Ants6649DuplicateIdHintMatchesBothOrigins) {
    const auto refusal = [](const QString &firstOrigin, const QString &secondOrigin) {
        Fixture f;
        QString err;
        EXPECT_TRUE(f.store.open(&err)) << err.toStdString();
        PlannedItem a = item(QStringLiteral("Photo-mode"), QStringLiteral("One"),
                             QStringLiteral("s"), 0);
        PlannedItem b = item(QStringLiteral("photo-MODE"), QStringLiteral("Two"),
                             QStringLiteral("s"), 1);
        a.idOrigin = firstOrigin;
        b.idOrigin = secondOrigin;
        const auto out = RoadmapMigrateLoad::load(f.store, planOf({a, b}), f.opts());
        EXPECT_FALSE(out.ok);
        return out.error;
    };
    const QString q = QStringLiteral("quarantined");
    const QString p = QStringLiteral("parsed");

    const QString both = refusal(q, q);
    EXPECT_TRUE(both.contains(QLatin1String("Neither is an id-shaped token")))
        << both.toStdString();

    for (const QString &one : {refusal(p, q), refusal(q, p)}) {
        EXPECT_FALSE(one.contains(QLatin1String("Neither"))) << one.toStdString();
        EXPECT_TRUE(one.contains(QLatin1String("is not an id-shaped token")))
            << one.toStdString();
    }
    const QString quarantinedSecond = refusal(p, q);
    EXPECT_TRUE(quarantinedSecond.contains(QLatin1String("'photo-MODE' is not")))
        << quarantinedSecond.toStdString();
    const QString quarantinedFirst = refusal(q, p);
    EXPECT_TRUE(quarantinedFirst.contains(QLatin1String("'Photo-mode' is not")))
        << quarantinedFirst.toStdString();

    const QString neither = refusal(p, p);
    EXPECT_FALSE(neither.contains(QLatin1String("id-shaped"))) << neither.toStdString();
}

// ANTS-6649 row 152 — a link line on an item whose id this load allocates must
// become a relationship row. writeLinks() looked the source item up by its
// parsed id, which an id-less bullet does not have, so the line went into
// neither a row nor `extras.unresolved_links`. Leg (b): the same item matched
// by the weak key on a re-run.
TEST(RoadmapMigrateLoad, LinkLineOnIdLessItemBecomesARow) {
    Fixture f;
    QString err;
    ASSERT_TRUE(f.store.open(&err)) << err.toStdString();

    PlannedItem blocked = item(QString(), QStringLiteral("blocked"), QStringLiteral("s"), 1);
    blocked.links.insert(QStringLiteral("blocked-by"), {QStringLiteral("A-1")});
    const auto first = RoadmapMigrateLoad::load(
        f.store, planOf({item(QStringLiteral("A-1"), QStringLiteral("one"), QStringLiteral("s"), 0),
                         blocked}),
        f.opts());
    ASSERT_TRUE(first.ok) << first.error.toStdString();
    EXPECT_EQ(first.idsAllocated, 1);
    EXPECT_EQ(f.count(QStringLiteral("relationship")), 1)
        << "a resolvable Blocked-by line on an allocated item must be stored";

    // Leg (b) — drop the row, re-run: the item now matches by the weak key.
    QSqlQuery q(RoadmapStoreTestAccess::db(f.store));
    ASSERT_TRUE(q.exec(QStringLiteral("DELETE FROM relationship")));
    const auto again = RoadmapMigrateLoad::load(
        f.store, planOf({item(QStringLiteral("A-1"), QStringLiteral("one"), QStringLiteral("s"), 0),
                         blocked}),
        f.opts());
    ASSERT_TRUE(again.ok) << again.error.toStdString();
    EXPECT_EQ(again.itemsInserted, 0);
    EXPECT_EQ(f.count(QStringLiteral("relationship")), 1)
        << "a weak-key match must write its link rows too";
}

// ANTS-6649 row 156 — a re-migration that deletes A-1 (absent from source)
// must not store A-2's Blocked-by line as a cross-project row naming this
// project's own slug. The id stays in extras.unresolved_links instead.
TEST(RoadmapMigrateLoad, LinkToAnItemThisRunDeletesIsNotStored) {
    Fixture f;
    QString err;
    ASSERT_TRUE(f.store.open(&err)) << err.toStdString();

    // Run 1 stores A-1 and A-2 with no link, so nothing references A-1.
    const auto first = RoadmapMigrateLoad::load(
        f.store, planOf({item(QStringLiteral("A-1"), QStringLiteral("one"), QStringLiteral("s"), 0),
                         item(QStringLiteral("A-2"), QStringLiteral("two"), QStringLiteral("s"), 1)}),
        f.opts());
    ASSERT_TRUE(first.ok) << first.error.toStdString();

    // Run 2 drops A-1 from source and gives A-2 a Blocked-by line naming it.
    PlannedItem two = item(QStringLiteral("A-2"), QStringLiteral("two"), QStringLiteral("s"), 0);
    two.links.insert(QStringLiteral("blocked-by"), {QStringLiteral("A-1")});
    auto opts = f.opts();
    opts.acceptDeletions = true;
    const auto again = RoadmapMigrateLoad::load(f.store, planOf({two}), opts);
    ASSERT_TRUE(again.ok) << again.error.toStdString();
    ASSERT_EQ(again.itemsDeleted, 1) << "this case is only meaningful when A-1 is deleted";
    EXPECT_EQ(f.count(QStringLiteral("relationship")), 0)
        << "a link to the deleted A-1 was stored";
    EXPECT_TRUE(f.scalar(QStringLiteral("SELECT extras FROM item WHERE id = 'A-2'"))
                    .contains(QStringLiteral("unresolved_links")));
}

// ANTS-6790 — a stored section whose slug no longer matches its title is
// re-slugged, not duplicated. Run 1 stores the section under an old slug; run 2
// derives a new slug for the same title. Before the fix, findSection() missed,
// addSection() added a second row, and the old one rendered as an empty copy.
TEST(RoadmapMigrateLoad, Ants6790StaleSlugSectionIsReslugged) {
    Fixture f;
    QString err;
    ASSERT_TRUE(f.store.open(&err)) << err.toStdString();

    PlannedSection old = section(QStringLiteral("old-slug"));
    old.title = QStringLiteral("Colony");
    const auto first = RoadmapMigrateLoad::load(
        f.store,
        planOf({item(QStringLiteral("A-1"), QStringLiteral("one"), QStringLiteral("old-slug"), 0)},
               {old}),
        f.opts());
    ASSERT_TRUE(first.ok) << first.error.toStdString();
    const QString idBefore = f.scalar(QStringLiteral("SELECT section_id FROM section"));

    PlannedSection fresh = section(QStringLiteral("colony"));
    fresh.title = QStringLiteral("Colony");
    const auto again = RoadmapMigrateLoad::load(
        f.store,
        planOf({item(QStringLiteral("A-1"), QStringLiteral("one"), QStringLiteral("colony"), 0)},
               {fresh}),
        f.opts());
    ASSERT_TRUE(again.ok) << again.error.toStdString();
    EXPECT_EQ(f.count(QStringLiteral("section")), 1)
        << "the stale-slug row was kept beside a new one";
    EXPECT_EQ(f.scalar(QStringLiteral("SELECT slug FROM section")).toStdString(), "colony");
    EXPECT_EQ(f.scalar(QStringLiteral("SELECT section_id FROM section")), idBefore)
        << "the existing row is reused, so element and item filing keep pointing at it";
}

// ANTS-6790 — the title match adopts only an unambiguous row: two stale rows
// with one title cannot say which is meant, so the plan's section is added.
TEST(RoadmapMigrateLoad, Ants6790AmbiguousTitleIsNotAdopted) {
    Fixture f;
    QString err;
    ASSERT_TRUE(f.store.open(&err)) << err.toStdString();

    PlannedSection a = section(QStringLiteral("a"));
    PlannedSection b = section(QStringLiteral("b"));
    a.title = b.title = QStringLiteral("Notes");
    ASSERT_TRUE(RoadmapMigrateLoad::load(f.store, planOf({}, {a, b}), f.opts()).ok);

    PlannedSection fresh = section(QStringLiteral("notes"));
    fresh.title = QStringLiteral("Notes");
    const auto again = RoadmapMigrateLoad::load(f.store, planOf({}, {fresh}), f.opts());
    ASSERT_TRUE(again.ok) << again.error.toStdString();
    EXPECT_EQ(f.count(QStringLiteral("section")), 3);
    EXPECT_EQ(f.scalar(QStringLiteral("SELECT COUNT(*) FROM section WHERE slug IN ('a','b')")),
              QStringLiteral("2"));
}

namespace {
// Makes every query that names `column` fail, as a damaged store would.
bool hideColumn(Fixture &f, const char *table, const char *column) {
    QSqlQuery q(RoadmapStoreTestAccess::db(f.store));
    return q.exec(QStringLiteral("ALTER TABLE %1 RENAME COLUMN %2 TO %2_gone")
                      .arg(QLatin1String(table), QLatin1String(column)));
}
}  // namespace

// ANTS-5865 — a provenance read that fails says so, not "no such item".
TEST(RoadmapMigrateLoad, Ants5865FailedReadIsNotAMissingItem) {
    Fixture f;
    ASSERT_TRUE(f.store.open());
    const auto out = RoadmapMigrateLoad::load(
        f.store, planOf({item(QStringLiteral("PROJ-0001"), QStringLiteral("one"),
                              QStringLiteral("s"), 0)}), f.opts());
    ASSERT_TRUE(out.ok) << out.error.toStdString();
    const auto pk = f.store.findItem(out.projectId, QStringLiteral("PROJ-0001"));
    ASSERT_TRUE(pk);
    ASSERT_TRUE(hideColumn(f, "item", "provenance"));

    QString err;
    EXPECT_FALSE(f.store.setItemField(*pk, QStringLiteral("layman"),
                                      QStringLiteral("x"), &err));
    EXPECT_FALSE(err.isEmpty());
    EXPECT_FALSE(err.contains(QStringLiteral("no such item"))) << err.toStdString();
}

// ANTS-5867 — a dependency lookup that fails fails the sync.
TEST(RoadmapMigrateLoad, Ants5867FailedLookupFailsTheSync) {
    Fixture f;
    ASSERT_TRUE(f.store.open());
    const auto out = RoadmapMigrateLoad::load(
        f.store, planOf({item(QStringLiteral("PROJ-0001"), QStringLiteral("one"),
                              QStringLiteral("s"), 0)}), f.opts());
    ASSERT_TRUE(out.ok) << out.error.toStdString();
    const auto pk = f.store.findItem(out.projectId, QStringLiteral("PROJ-0001"));
    ASSERT_TRUE(pk);
    ASSERT_TRUE(hideColumn(f, "item", "id_fold"));

    QString err;
    QStringList unconverted;
    EXPECT_FALSE(f.store.syncConvertedLinks(
        *pk, QStringLiteral("Dependencies: OTHER-0001."), &unconverted, &err));
    EXPECT_FALSE(err.isEmpty());
}

// ANTS-5862 — a link lookup that fails refuses the load rather than filing the
// id as unresolved.
TEST(RoadmapMigrateLoad, Ants5862FailedLinkLookupRefusesTheLoad) {
    Fixture f;
    ASSERT_TRUE(f.store.open());
    ASSERT_TRUE(hideColumn(f, "item", "id_fold"));
    PlannedItem it = item(QStringLiteral("PROJ-0001"), QStringLiteral("one"),
                          QStringLiteral("s"), 0);
    it.links.insert(QStringLiteral("blocked-by"), {QStringLiteral("OTHER-0001")});

    const auto out = RoadmapMigrateLoad::load(f.store, planOf({it}), f.opts());
    EXPECT_FALSE(out.ok);
    EXPECT_TRUE(out.error.startsWith(QStringLiteral("link lookup: ")))
        << out.error.toStdString();
}

// ANTS-5867 — the other endpoint's read failing is not "it declares nothing".
// A temp view makes that one item's body, and only it, unreadable.
TEST(RoadmapMigrateLoad, Ants5867FailedEndpointReadKeepsTheRow) {
    Fixture f;
    ASSERT_TRUE(f.store.open());
    PlannedItem two = item(QStringLiteral("PROJ-0002"), QStringLiteral("two"),
                           QStringLiteral("s"), 1);
    two.body = QStringLiteral("Dependencies: PROJ-0001.");
    const auto out = RoadmapMigrateLoad::load(
        f.store, planOf({item(QStringLiteral("PROJ-0001"), QStringLiteral("one"),
                              QStringLiteral("s"), 0), two}), f.opts());
    ASSERT_TRUE(out.ok) << out.error.toStdString();
    const auto pk = f.store.findItem(out.projectId, QStringLiteral("PROJ-0001"));
    const auto other = f.store.findItem(out.projectId, QStringLiteral("PROJ-0002"));
    ASSERT_TRUE(pk && other);
    ASSERT_EQ(f.count(QStringLiteral("relationship")), 1);

    QSqlQuery q(RoadmapStoreTestAccess::db(f.store));
    ASSERT_TRUE(q.exec(QStringLiteral("PRAGMA main.table_xinfo(item)")));
    QStringList columns;
    while (q.next()) {
        const QString name = q.value(1).toString();
        columns << (name == QLatin1String("body")
            ? QStringLiteral("CASE WHEN item_pk = %1 THEN json('x') ELSE body END AS body")
                  .arg(*other)
            : name);
    }
    ASSERT_TRUE(q.exec(QStringLiteral("CREATE TEMP VIEW item AS SELECT %1 FROM main.item")
                           .arg(columns.join(QStringLiteral(", ")))));

    QString err;
    EXPECT_FALSE(f.store.syncConvertedLinks(*pk, QString(), nullptr, &err));
    EXPECT_FALSE(err.isEmpty());
    EXPECT_EQ(f.count(QStringLiteral("relationship")), 1);
}

// ANTS-8083 — a re-run carrying one extras key keeps the stored source_kind.
TEST(RoadmapMigrateLoad, Ants8083ReRunKeepsTheStoredSourceKind) {
    Fixture f;
    ASSERT_TRUE(f.store.open());
    PlannedItem it = item(QStringLiteral("A-1"), QStringLiteral("one"), QStringLiteral("s"), 0);
    it.extras.insert(QStringLiteral("source_kind"), QStringLiteral("odd"));
    ASSERT_TRUE(RoadmapMigrateLoad::load(f.store, planOf({it}), f.opts()).ok);
    it.extras = QJsonObject{{QStringLiteral("unresolved_path"), QStringLiteral("x")}};
    const auto again = RoadmapMigrateLoad::load(f.store, planOf({it}), f.opts());
    ASSERT_TRUE(again.ok) << again.error.toStdString();
    const QString extras = f.scalar(QStringLiteral("SELECT extras FROM item"));
    EXPECT_TRUE(extras.contains(QStringLiteral("source_kind"))) << extras.toStdString();
    EXPECT_TRUE(extras.contains(QStringLiteral("unresolved_path"))) << extras.toStdString();
}

// ANTS-8083 — an orphan with no element row is filed after the rows of a root
// section the plan does not carry.
TEST(RoadmapMigrateLoad, Ants8083OrphanFilesAfterAnOccupiedRoot) {
    Fixture f;
    ASSERT_TRUE(f.store.open());
    const QVector<PlannedItem> both{
        item(QStringLiteral("A-1"), QStringLiteral("one"), QStringLiteral("s"), 0),
        item(QStringLiteral("A-2"), QStringLiteral("two"), QStringLiteral("s"), 1)};
    MigrationPlan first = planOf(both, {section(QString::fromUtf8("")),
                                        section(QStringLiteral("s"))});
    PlannedElement note;
    note.kind = QStringLiteral("narration");
    note.payload = QStringLiteral("intro");
    note.sectionSlug = QString::fromUtf8("");
    note.position = 0;
    first.elements.append(note);
    const auto loaded = RoadmapMigrateLoad::load(f.store, first, f.opts());
    ASSERT_TRUE(loaded.ok) << loaded.error.toStdString();
    QSqlQuery q(RoadmapStoreTestAccess::db(f.store));
    ASSERT_TRUE(q.exec(QStringLiteral(
        "DELETE FROM element WHERE item_pk = (SELECT item_pk FROM item WHERE id = 'A-2')")));
    auto accept = f.opts();
    accept.keepAbsent = true;
    const auto again = RoadmapMigrateLoad::load(f.store, planOf({both.first()}), accept);
    EXPECT_TRUE(again.ok) << again.error.toStdString();
}
