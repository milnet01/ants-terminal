// ANTS-4803 — feature-conformance test for serving the `pass-headings`
// dialect from the store.
//
// The measured gap: the migration read this dialect correctly — sections,
// items, bodies, ids folded to PASS-N-M — but nothing rendered it back, so the
// store was WRITE-ONLY for such a project. Every store-side benefit (source of
// truth, op:"render", drift detection, cross-project reporting) was
// unavailable, and the reporting project de-registered twice rather than leave
// stale rows in the machine-global figures.
//
// The load-bearing case is INV-1: migrate, render, then migrate THAT and
// render again. Byte-stability across the second trip is what proves the
// render is the migration's inverse. Comparing against the author's own seed
// would be the wrong bar — a render canonicalises, exactly as the ants-v1 one
// does — and would fail for reasons that are not defects.

#include "../../_support/expect.h"

#include "passheadingwrite.h"
#include "roadmapparse.h"
#include "roadmapmigrate.h"
#include "roadmapmigrateload.h"
#include "roadmaprender.h"
#include "roadmapsource.h"
#include "roadmapstore.h"
#include "../../_support/roadmapstoreaccess.h"

#include <gtest/gtest.h>

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QIODevice>
#include <QSqlError>
#include <QSqlQuery>
#include <QString>
#include <QStringLiteral>
#include <QTemporaryDir>

#include <memory>

ANTS_TEST_SCOPE();

namespace {

// A pass-headings roadmap: `#### Pass N.M` blocks, a `- **Status**:` line
// each, a sub-pass, and section headings around them.
const char *kSeed =
    "# Demo — Roadmap\n"
    "\n"
    "## Phase 4\n"
    "\n"
    "#### Pass 43.5 Harden the parser against a truncated frame.\n"
    "- **Status**: done\n"
    "  The frame length is validated before the body is read.\n"
    "\n"
    "#### Pass 43.5.B Follow-up: the same check on the reply path.\n"
    "- **Status**: todo\n"
    "\n"
    "## Phase 5\n"
    "\n"
    "#### Pass 44.1 Retire the legacy transport.\n"
    "- **Status**: in-progress\n"
    "  Blocked on the 43.5 follow-up.\n";

bool writeFile(const QString &path, const QByteArray &body) {
    QDir().mkpath(QFileInfo(path).path());
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    const bool ok = (f.write(body) == body.size());
    f.close();
    return ok;
}

QString readAll(const QString &path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return QString();
    return QString::fromUtf8(f.readAll());
}

std::unique_ptr<RoadmapStore> openStore(const QString &path) {
    // Never a default-constructed RoadmapStore: that resolves defaultPath()
    // under XDG_DATA_HOME, i.e. the developer's REAL machine-global store.
    // Access::Bulk is named rather than defaulted — a migration load refuses
    // any other mode.
    auto store = std::make_unique<RoadmapStore>(
        path, RoadmapStore::kDefaultHistoryCapBytes, RoadmapStore::Access::Bulk);
    QString err;
    if (!store->open(&err)) {
        ADD_FAILURE() << "store open: " << err.toStdString();
        return nullptr;
    }
    return store;
}

// Migrate `md` at a fresh root, delete the seed, render the store back, and
// return what landed on disk. Deleting the seed is what stops a render that
// never ran from passing: without it the author's own bytes are still there
// and every assertion below would hold for the wrong reason.
QString migrateThenRender(QTemporaryDir &dir, const QString &leaf,
                          const QByteArray &md, bool *gateEngaged = nullptr) {
    const QString root = dir.filePath(leaf);
    if (!writeFile(root + QStringLiteral("/ROADMAP.md"), md)) {
        ADD_FAILURE() << "seed write failed"; return QString();
    }
    auto store = openStore(dir.filePath(leaf + QStringLiteral("-store.sqlite")));
    if (!store) return QString();

    QString err;
    const auto disc = RoadmapMigrate::findRoadmaps(root, &err);
    if (!disc) { ADD_FAILURE() << "findRoadmaps: " << err.toStdString(); return QString(); }
    const auto plan = RoadmapMigrate::planFrom(
        *disc, QStringLiteral("Demo"), QStringLiteral("demo"));
    RoadmapMigrateLoad::Options lopts;
    lopts.changedAt   = QStringLiteral("2026-09-03T10:00:00Z");
    lopts.projectRoot = root;
    const auto loaded = RoadmapMigrateLoad::load(*store, plan, lopts);
    if (!loaded.ok) {
        ADD_FAILURE() << "migration load: " << loaded.error.toStdString();
        return QString();
    }

    if (gateEngaged) {
        // The gate this item was filed about: does the read seam now serve
        // this dialect from the store, or fall back to markdown?
        RoadmapSource::RoadmapText text = RoadmapSource::RoadmapText::fromFile(
            root + QStringLiteral("/ROADMAP.md"));
        *gateEngaged =
            RoadmapSource::migratedProject(*store, root, text).has_value();
    }

    if (!QFile::remove(root + QStringLiteral("/ROADMAP.md"))) {
        ADD_FAILURE() << "could not remove the seed before rendering";
        return QString();
    }
    RoadmapRender::Options ropts;
    ropts.liveRoadmapPath = QStringLiteral("ROADMAP.md");
    ropts.dialect         = QStringLiteral("pass-headings");
    const auto outcome =
        RoadmapRender::render(*store, loaded.projectId, root, ropts, &err);
    if (!outcome) { ADD_FAILURE() << "render: " << err.toStdString(); return QString(); }
    if (!outcome->gateFailures.isEmpty()) {
        ADD_FAILURE() << "render gate refused: "
                      << outcome->gateFailures.join(QStringLiteral(", ")).toStdString();
        return QString();
    }
    return readAll(root + QStringLiteral("/ROADMAP.md"));
}

}  // namespace

// INV-1 — migrate then render is byte-stable: rendering the render's own
// output reproduces it exactly. This is the property that makes the store
// safe to serve this dialect from, and it fails outright against the pre-fix
// renderer, which emits ants-v1 bullets for every dialect.
TEST(RoadmapRenderPassHeadings, Inv1MigrateThenRenderIsByteStable) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());

    const QString first =
        migrateThenRender(tmp, QStringLiteral("a"), QByteArray(kSeed));
    ASSERT_FALSE(first.isEmpty()) << "first render produced nothing";
    EXPECT_TRUE(first.contains(QStringLiteral("#### Pass 43.5 ")))
        << "the render must emit pass headings, not bullets:\n"
        << first.toStdString();
    EXPECT_TRUE(first.contains(QStringLiteral("- **Status**:")))
        << "each pass block carries its Status line";

    const QString second =
        migrateThenRender(tmp, QStringLiteral("b"), first.toUtf8());
    ASSERT_FALSE(second.isEmpty()) << "second render produced nothing";
    // ANTS-5230 / ANTS-5231 — this used to pass only because the ants-v1 format
    // marker was stamped on the published file and suppressed the second
    // migration's detection. INV-5 now pins that the marker is gone and INV-6
    // that the Status line does not multiply, so equality here is the render
    // being an inverse rather than the marker masking a compounding copy.
    EXPECT_EQ(first, second)
        << "migrate->render is not byte-stable; the render is not the "
           "migration's inverse for this dialect";
}

// INV-2 — the read seam serves a migrated pass-headings project from the
// store. This is the gate the item is named for: before, it returned
// "legitimately markdown-served" and the rows were written but never read.
TEST(RoadmapRenderPassHeadings, Inv2ReadSeamServesPassHeadingsFromTheStore) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    bool engaged = false;
    const QString rendered =
        migrateThenRender(tmp, QStringLiteral("g"), QByteArray(kSeed), &engaged);
    ASSERT_FALSE(rendered.isEmpty());
    EXPECT_TRUE(engaged)
        << "a migrated pass-headings project must be served from the store; "
           "write-only is the defect this item was filed about";
}

// INV-3 — the designator survives the trip. The store keeps only the
// synthesised id, so the render recovers "43.5" from "PASS-43-5"; a sub-pass
// must survive too, since that is what distinguishes a parent from its child.
TEST(RoadmapRenderPassHeadings, Inv3DesignatorRecoveryIsTheExactInverse) {
    for (const char *d : {"43.5", "43.5.B", "1.0", "127.99.Alpha2"}) {
        const QString designator = QString::fromLatin1(d);
        const QString id = PassHeadingWrite::passIdFromDesignator(designator);
        ASSERT_FALSE(id.isEmpty()) << d;
        EXPECT_EQ(PassHeadingWrite::designatorFromPassId(id), designator)
            << "round trip lost the designator for " << d;
    }
    // An id of another shape yields nothing rather than a wrong designator.
    EXPECT_TRUE(PassHeadingWrite::designatorFromPassId(
        QStringLiteral("ANTS-4803")).isEmpty());
    EXPECT_TRUE(PassHeadingWrite::designatorFromPassId(QString()).isEmpty());
}

// INV-4 — the dialect switch does not leak. An ants-v1 project still renders
// as bullets, which is the regression a shared render path could cause.
TEST(RoadmapRenderPassHeadings, Inv4AntsV1StillRendersAsBullets) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = tmp.filePath(QStringLiteral("v1"));
    const QByteArray md =
        "<!-- ants-roadmap-format: 1 -->\n"
        "\n"
        "# Demo — Roadmap\n"
        "\n"
        "## Work\n"
        "\n"
        "- \xF0\x9F\x93\x8B [DEMO-0001] **An ordinary bullet item.**\n"
        "  Layman: Ordinary.\n"
        "  Kind: implement.\n"
        "  Source: test.\n";
    ASSERT_TRUE(writeFile(root + QStringLiteral("/ROADMAP.md"), md));
    auto store = openStore(tmp.filePath(QStringLiteral("v1-store.sqlite")));
    ASSERT_TRUE(store != nullptr);

    QString err;
    const auto disc = RoadmapMigrate::findRoadmaps(root, &err);
    ASSERT_TRUE(disc.has_value()) << err.toStdString();
    const auto plan = RoadmapMigrate::planFrom(
        *disc, QStringLiteral("Demo"), QStringLiteral("demo"));
    RoadmapMigrateLoad::Options lopts;
    lopts.changedAt   = QStringLiteral("2026-09-03T10:00:00Z");
    lopts.projectRoot = root;
    const auto loaded = RoadmapMigrateLoad::load(*store, plan, lopts);
    ASSERT_TRUE(loaded.ok) << loaded.error.toStdString();
    ASSERT_TRUE(QFile::remove(root + QStringLiteral("/ROADMAP.md")));

    RoadmapRender::Options ropts;
    ropts.liveRoadmapPath = QStringLiteral("ROADMAP.md");
    // dialect left unset — the default must remain the bullet form.
    const auto outcome =
        RoadmapRender::render(*store, loaded.projectId, root, ropts, &err);
    ASSERT_TRUE(outcome.has_value()) << err.toStdString();

    const QString rendered = readAll(root + QStringLiteral("/ROADMAP.md"));
    EXPECT_TRUE(rendered.contains(QStringLiteral("[DEMO-0001]")))
        << "an ants-v1 project must still render as bullets:\n"
        << rendered.toStdString();
    EXPECT_FALSE(rendered.contains(QStringLiteral("#### Pass ")))
        << "the pass-headings emission leaked into the bullet dialect";
}

// ------------------------------------------------------------- ANTS-5087 ----
//
// ANTS-3793 § 2.1.1 defines a store-built record as what parseBullets() would
// assign if it parsed this item's RENDERED bullet. INV-2 above proved the seam
// SERVES this dialect from the store; it did not check what the records say.
// They were built by rendering every item as an ants-v1 bullet and parsing it
// as one, whatever the dialect — so for a pass-headings project each record
// came from text the file does not contain and never will: `format` reading
// "ants-v1", and a body carrying Kind / Source / Layman lines invented from
// columns this format has no slot for.
//
// The assertion is the definition, run both ways: parse the file the render
// actually wrote, and compare it with what the store hands back.
TEST(RoadmapRenderPassHeadings, Ants5087StoreRecordsMatchTheRenderedFile) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QDir dir(tmp.path());
    const QString root = dir.filePath(QStringLiteral("p"));
    ASSERT_TRUE(QDir().mkpath(root));
    ASSERT_TRUE(writeFile(root + QStringLiteral("/ROADMAP.md"), QByteArray(kSeed)));

    auto store = openStore(dir.filePath(QStringLiteral("p-store.sqlite")));
    ASSERT_TRUE(store);
    QString err;
    const auto disc = RoadmapMigrate::findRoadmaps(root, &err);
    ASSERT_TRUE(disc) << err.toStdString();
    const auto plan = RoadmapMigrate::planFrom(
        *disc, QStringLiteral("Demo"), QStringLiteral("demo"));
    RoadmapMigrateLoad::Options lopts;
    lopts.changedAt   = QStringLiteral("2026-09-18T10:00:00Z");
    lopts.projectRoot = root;
    const auto loaded = RoadmapMigrateLoad::load(*store, plan, lopts);
    ASSERT_TRUE(loaded.ok) << loaded.error.toStdString();

    // Publish, so the file below is the render's own text rather than the seed.
    RoadmapRender::Options ropts;
    ropts.liveRoadmapPath = QStringLiteral("ROADMAP.md");
    ropts.dialect         = QStringLiteral("pass-headings");
    const auto outcome =
        RoadmapRender::render(*store, loaded.projectId, root, ropts, &err);
    ASSERT_TRUE(outcome) << err.toStdString();

    QString published = readAll(root + QStringLiteral("/ROADMAP.md"));
    ASSERT_FALSE(published.isEmpty());

    // ANTS-5230 — the render stamps `ants-roadmap-format: 1` on this file even
    // though it is not in that dialect, and detectRoadmapFormat() returns
    // ants-v1 the moment it sees one. Parsing the file as published therefore
    // yields ZERO records, which would make this case fail for a reason that is
    // not its own. The marker line is dropped here so the comparison below is
    // about the records; the lie itself is ANTS-5230's to fix, and it cannot be
    // fixed alone (see the note on INV-1 above).
    {
        QStringList ls = published.split(QLatin1Char('\n'));
        while (!ls.isEmpty()
               && (ls.first().contains(QLatin1String("ants-roadmap-format"))
                   || ls.first().trimmed().isEmpty()))
            ls.removeFirst();
        published = ls.join(QLatin1Char('\n'));
    }

    const QVector<RoadmapParse::BulletRecord> fromFile =
        RoadmapParse::parseBullets(published, {});
    ASSERT_FALSE(fromFile.isEmpty()) << "the published file parsed to nothing:\n"
                                     << published.left(600).toStdString();
    ASSERT_EQ(fromFile.first().format, QStringLiteral("pass-headings"))
        << "precondition: the file really is in this dialect";

    RoadmapSource::ReadError why = RoadmapSource::ReadError::None;
    const auto fromStore = RoadmapSource::bulletsFromStore(
        *store, loaded.projectId, /*includeArchive=*/false, &why, &err);
    ASSERT_TRUE(fromStore) << err.toStdString();

    ASSERT_EQ(fromStore->size(), fromFile.size())
        << "the store and the file disagree about how many bullets there are";

    for (int i = 0; i < fromFile.size(); ++i) {
        const RoadmapParse::BulletRecord &f = fromFile.at(i);
        const RoadmapParse::BulletRecord &s = fromStore->at(i);
        EXPECT_EQ(s.format, f.format)
            << "record " << i << " reports the wrong dialect";
        EXPECT_EQ(s.id, f.id)              << "record " << i;
        EXPECT_EQ(s.status, f.status)      << "record " << i;
        EXPECT_EQ(s.headline, f.headline)  << "record " << i;
        // The body is where the invented trailers showed up.
        EXPECT_EQ(s.body, f.body)
            << "record " << i << " body differs from the published block:\n"
            << "store: " << s.body.toStdString() << "\n"
            << "file:  " << f.body.toStdString();
        EXPECT_TRUE(s.composedTrailers.isEmpty())
            << "record " << i << " claims a composed trailer line, but this "
               "dialect writes none";
    }
}

// ANTS-6648 — a FAILED dialect lookup is a store failure. bulletsFromStore()
// discarded the error and read the project as ants-v1, so a pass-headings
// project's records came from text its file does not contain. RoadmapWrite's
// dialectOf() was fixed for this under ANTS-5087; this copy was not.
TEST(RoadmapRenderPassHeadings, Ants6648FailedDialectLookupIsAStoreFailure) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QDir dir(tmp.path());
    const QString root = dir.filePath(QStringLiteral("p"));
    ASSERT_TRUE(QDir().mkpath(root));
    ASSERT_TRUE(writeFile(root + QStringLiteral("/ROADMAP.md"), QByteArray(kSeed)));

    auto store = openStore(dir.filePath(QStringLiteral("p-store.sqlite")));
    ASSERT_TRUE(store);
    QString err;
    const auto disc = RoadmapMigrate::findRoadmaps(root, &err);
    ASSERT_TRUE(disc) << err.toStdString();
    const auto plan = RoadmapMigrate::planFrom(
        *disc, QStringLiteral("Demo"), QStringLiteral("demo"));
    RoadmapMigrateLoad::Options lopts;
    lopts.changedAt   = QStringLiteral("2026-09-18T10:00:00Z");
    lopts.projectRoot = root;
    const auto loaded = RoadmapMigrateLoad::load(*store, plan, lopts);
    ASSERT_TRUE(loaded.ok) << loaded.error.toStdString();

    // The project row becomes unreadable; the item, section and element
    // tables the rest of the read uses are untouched.
    {
        QSqlQuery q(RoadmapStoreTestAccess::db(*store));
        ASSERT_TRUE(q.exec(QStringLiteral("ALTER TABLE project RENAME TO project_gone")))
            << q.lastError().text().toStdString();    }

    RoadmapSource::ReadError why = RoadmapSource::ReadError::None;
    err.clear();
    const auto fromStore = RoadmapSource::bulletsFromStore(
        *store, loaded.projectId, /*includeArchive=*/false, &why, &err);
    EXPECT_FALSE(fromStore.has_value())
        << "a failed project lookup was read as the ants-v1 dialect";
    EXPECT_EQ(why, RoadmapSource::ReadError::StoreFailed);
    EXPECT_FALSE(err.isEmpty());

    // An ABSENT row is not a failure: it reads as ants-v1.
    {
        QSqlQuery q(RoadmapStoreTestAccess::db(*store));
        ASSERT_TRUE(q.exec(QStringLiteral("ALTER TABLE project_gone RENAME TO project")))
            << q.lastError().text().toStdString();
        ASSERT_TRUE(q.exec(QStringLiteral("PRAGMA foreign_keys = OFF")));
        ASSERT_TRUE(q.exec(QStringLiteral("DELETE FROM project")))
            << q.lastError().text().toStdString();
    }
    err.clear();
    const auto absent = RoadmapSource::bulletsFromStore(
        *store, loaded.projectId, /*includeArchive=*/false, &why, &err);
    ASSERT_TRUE(absent.has_value()) << err.toStdString();
    ASSERT_FALSE(absent->isEmpty());
    for (const RoadmapParse::BulletRecord &rec : *absent)
        EXPECT_NE(rec.format, QStringLiteral("pass-headings"));
}

// INV-5 (ANTS-5230) — a rendered pass-headings file carries no ants-v1 format
// marker and re-detects as its own dialect. The marker made
// detectRoadmapFormat() answer ants-v1 before it looked at a heading, so
// RetroDB's first publish left every roadmap_query refusing.
TEST(RoadmapRenderPassHeadings, Inv5RenderedFileReDetectsAsPassHeadings) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString rendered =
        migrateThenRender(tmp, QStringLiteral("m"), QByteArray(kSeed));
    ASSERT_FALSE(rendered.isEmpty());
    EXPECT_FALSE(rendered.contains(QStringLiteral("ants-roadmap-format")))
        << "the ants-v1 format marker was stamped on a pass-headings file:\n"
        << rendered.toStdString();
    EXPECT_EQ(RoadmapParse::detectRoadmapFormat(rendered.split(QLatin1Char('\n'))),
              QStringLiteral("pass-headings"));
    EXPECT_EQ(RoadmapParse::parseBullets(rendered).size(), 3)
        << "the rendered file must read back as its three pass blocks";
}

// INV-6 (ANTS-5231) — one Status line per block, and it stays one across a
// second migrate-render cycle. Before, the render emitted its own line beside
// the author's stored one, and each cycle added a copy.
TEST(RoadmapRenderPassHeadings, Inv6OneStatusLinePerBlockAcrossCycles) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString first =
        migrateThenRender(tmp, QStringLiteral("s1"), QByteArray(kSeed));
    ASSERT_FALSE(first.isEmpty());
    const QString second =
        migrateThenRender(tmp, QStringLiteral("s2"), first.toUtf8());
    ASSERT_FALSE(second.isEmpty());
    for (const QString &doc : {first, second}) {
        // Block by block: document totals let a lost line offset a doubled one.
        const QStringList blocks = doc.split(QStringLiteral("#### Pass "));
        ASSERT_EQ(blocks.size(), 4) << doc.toStdString();
        for (int i = 1; i < blocks.size(); ++i)
            EXPECT_EQ(blocks[i].count(QStringLiteral("**Status**")), 1)
                << "not one Status line in the block:\n" << blocks[i].toStdString();
    }
}

// INV-7 (ANTS-5231) — the author's Status line IS the status slot. A line
// that already means the item's status is kept byte-for-byte (`planned` stays
// `planned`); a line that means another status has only its word rewritten,
// its date and prose kept; a block with none gets the canonical line.
TEST(RoadmapRenderPassHeadings, Inv7AuthorsStatusLineIsTheSlot) {
    const QString body = QStringLiteral(
        "- **Finding**: shipped late.\n"
        "- **Status**: planned (2026-08-06). Lanes: parser.");
    EXPECT_EQ(PassHeadingWrite::formatPassBlock(
                  QStringLiteral("57.1"), QStringLiteral("Late"),
                  QStringLiteral("todo"), body),
              QStringLiteral("#### Pass 57.1 Late\n") + body)
        << "a line that already classifies as the item's status was rewritten";
    EXPECT_EQ(PassHeadingWrite::formatPassBlock(
                  QStringLiteral("57.1"), QStringLiteral("Late"),
                  QStringLiteral("done"), body),
              QStringLiteral("#### Pass 57.1 Late\n"
                             "- **Finding**: shipped late.\n"
                             "- **Status**: done (2026-08-06). Lanes: parser."))
        << "only the status word may change; the date and prose are the author's";
    EXPECT_EQ(PassHeadingWrite::formatPassBlock(
                  QStringLiteral("57.2"), QStringLiteral("None"),
                  QStringLiteral("todo"), QStringLiteral("- **Finding**: x.")),
              QStringLiteral("#### Pass 57.2 None\n- **Status**: todo\n"
                             "- **Finding**: x."))
        << "a block with no Status line gets the canonical one under the heading";
}

// INV-8 (ANTS-5501) — a rendered pass-headings file says it is generated,
// once, at the top: ANTS-4555's notice, which the ants-v1 render places under
// its format marker and this dialect has none of (INV-5). It must not break
// re-detection, and a second migrate-render cycle must not add a second copy.
TEST(RoadmapRenderPassHeadings, Inv8GeneratedNoticeOnceAndStillPassHeadings) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString first =
        migrateThenRender(tmp, QStringLiteral("g1"), QByteArray(kSeed));
    ASSERT_FALSE(first.isEmpty());
    const QString marker = QStringLiteral("Generated from the Ants Terminal roadmap store");
    EXPECT_TRUE(first.split(QLatin1Char('\n')).value(0).contains(marker))
        << "the notice must open the file:\n" << first.left(300).toStdString();
    EXPECT_EQ(first.count(marker), 1);
    EXPECT_EQ(RoadmapParse::detectRoadmapFormat(first.split(QLatin1Char('\n'))),
              QStringLiteral("pass-headings"));

    const QString second =
        migrateThenRender(tmp, QStringLiteral("g2"), first.toUtf8());
    ASSERT_FALSE(second.isEmpty());
    EXPECT_EQ(second.count(marker), 1) << "a re-import doubled the notice";
    EXPECT_EQ(first, second);
}
