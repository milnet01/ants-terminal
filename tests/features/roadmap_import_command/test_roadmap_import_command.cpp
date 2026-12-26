// Feature-conformance test for ANTS-5244 INV-1..INV-4 — restoring one project
// from its export with --import-roadmap.
// Contract: tests/features/roadmap_import_command/spec.md

#include <gtest/gtest.h>

#include "roadmapexport.h"
#include "roadmapstore.h"
#include "../../_support/roadmapstoreaccess.h"
#include "../../_support/testfiles.h"

#include <QBuffer>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSqlError>
#include <QSqlQuery>
#include <QTemporaryDir>
#include <QTextStream>

#ifndef ANTS_SRC_DIR
#  error "ANTS_SRC_DIR compile definition required"
#endif
#ifndef ANTS_EXPORT_GOLDEN_DIR
#  error "ANTS_EXPORT_GOLDEN_DIR compile definition required"
#endif

namespace {

// A committed export holding every record type, including a cross-project
// link, so a restore that drops any of them changes the re-export.
QString goldenAlpha() {
    return QStringLiteral(ANTS_EXPORT_GOLDEN_DIR) + QStringLiteral("/alpha.jsonl");
}

int runImport(const QString &store, const QString &file, const QString &root,
              QString *printed = nullptr) {
    QString text;
    QTextStream ts(&text);
    const int rc = RoadmapExport::runImportCommand(store, file, root, ts);
    ts.flush();
    if (printed)
        *printed = std::move(text);  // a copy: `ts` still writes into `text`
    return rc;
}

// The project "alpha" as one stream, history included.
QByteArray exportedInOne(RoadmapStore &store) {
    QBuffer out;
    QString err;
    EXPECT_TRUE(out.open(QIODevice::WriteOnly)
                && RoadmapExport::writeProject(store, QStringLiteral("alpha"), &out, &err))
        << err.toStdString();
    return out.data();
}

}  // namespace

// INV-1 — handled before QApplication, like --export-roadmaps.
TEST(RoadmapImportCommand, Inv1FlagHandledBeforeQApplication) {
    const QString src = QString::fromUtf8(
        ants_test::slurpBytes(QStringLiteral(ANTS_SRC_DIR) + QStringLiteral("/main.cpp")));
    const qsizetype flag = src.indexOf(QStringLiteral("\"--import-roadmap\""));
    const qsizetype app  = src.indexOf(QStringLiteral("QApplication app("));
    ASSERT_GE(flag, 0) << "main.cpp never handles --import-roadmap";
    ASSERT_GE(app, 0);
    EXPECT_LT(flag, app) << "--import-roadmap must be handled before QApplication";
}

// ANTS-6620 — the import and the export run only as the first argument. A
// scan of every argv slot ran an import from another option's value
// (`--remote-text --import-roadmap a b`).
TEST(RoadmapImportCommand, Ants6620FlagsHonouredOnlyAsFirstArgument) {
    const QString src = QString::fromUtf8(
        ants_test::slurpBytes(QStringLiteral(ANTS_SRC_DIR) + QStringLiteral("/main.cpp")));
    ASSERT_FALSE(src.isEmpty());
    for (const char *flag : {"--import-roadmap", "--export-roadmaps"}) {
        const QString first =
            QStringLiteral("qstrcmp(argv[1], \"%1\")").arg(QLatin1String(flag));
        const QString any =
            QStringLiteral("qstrcmp(argv[i], \"%1\")").arg(QLatin1String(flag));
        EXPECT_TRUE(src.contains(first)) << flag << " must be read from argv[1]";
        EXPECT_FALSE(src.contains(any)) << flag << " must not be matched in any argv slot";
    }
}

// INV-2 — into a store that does not exist yet: exit 0, findable by root, and
// the re-export is byte-identical to the file restored.
TEST(RoadmapImportCommand, Inv2RestoreIsFaithfulAndFindable) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString storePath = tmp.path() + QStringLiteral("/store/roadmap.sqlite");
    const QString root = tmp.path() + QStringLiteral("/alpha-root");
    ASSERT_TRUE(QDir().mkpath(root));
    ASSERT_FALSE(QFileInfo::exists(storePath));

    QString printed;
    ASSERT_EQ(runImport(storePath, goldenAlpha(), root, &printed), 0)
        << printed.toStdString();
    EXPECT_TRUE(printed.contains(QStringLiteral("roadmap_log op:\"render\"")))
        << printed.toStdString();

    RoadmapStore store(storePath, RoadmapStore::kDefaultHistoryCapBytes,
                       RoadmapStore::Access::Bulk);
    QString err;
    ASSERT_TRUE(store.open(&err)) << err.toStdString();
    const auto byRoot = store.projectIdForRoot(root, &err);
    const auto bySlug = store.projectIdForSlug(QStringLiteral("alpha"), &err);
    ASSERT_TRUE(byRoot.has_value()) << "restored project is not findable by its root";
    ASSERT_TRUE(bySlug.has_value());
    EXPECT_EQ(*byRoot, *bySlug);

    EXPECT_EQ(exportedInOne(store), ants_test::slurpBytes(goldenAlpha()));
}

// INV-3 — the export's project already present, or the root already held by
// another project: exit 1, the store unchanged. The deregister route is named
// only where one row holds both the root and the slug (ANTS-5366 § 2.6):
// deregistering frees neither, so elsewhere it would lead nowhere.
TEST(RoadmapImportCommand, Inv3RestoreNeverOverwrites) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString storePath = tmp.path() + QStringLiteral("/roadmap.sqlite");
    const QString rootA = tmp.path() + QStringLiteral("/a");
    const QString rootB = tmp.path() + QStringLiteral("/b");
    ASSERT_TRUE(QDir().mkpath(rootA));
    ASSERT_TRUE(QDir().mkpath(rootB));
    ASSERT_EQ(runImport(storePath, goldenAlpha(), rootA), 0);
    const auto exportAlpha = [&](const QString &name) {
        RoadmapStore store(storePath, RoadmapStore::kDefaultHistoryCapBytes,
                           RoadmapStore::Access::Bulk);
        QString err;
        const QString path = tmp.path() + QStringLiteral("/") + name;
        EXPECT_TRUE(store.open(&err)
                    && RoadmapExport::exportProject(store, QStringLiteral("alpha"), path, &err))
            << err.toStdString();
        return ants_test::slurpBytes(path);
    };
    const QByteArray before = exportAlpha(QStringLiteral("before.jsonl"));
    ASSERT_FALSE(before.isEmpty());

    // Same project again, at a fresh root.
    QString printed;
    EXPECT_EQ(runImport(storePath, goldenAlpha(), rootB, &printed), 1);
    EXPECT_FALSE(printed.contains(QStringLiteral("op:\"deregister\""))) << printed.toStdString();
    EXPECT_TRUE(printed.contains(QStringLiteral("restore into another store")))
        << printed.toStdString();

    // Same project again, at its own root: one row holds both, so deregistering
    // then restoring is a real route and is named.
    EXPECT_EQ(runImport(storePath, goldenAlpha(), rootA, &printed), 1);
    EXPECT_TRUE(printed.contains(QStringLiteral("op:\"deregister\""))) << printed.toStdString();

    // A different project at a root the store already holds.
    {
        RoadmapStore store(storePath, RoadmapStore::kDefaultHistoryCapBytes,
                           RoadmapStore::Access::Bulk);
        QString err;
        ASSERT_TRUE(store.open(&err)) << err.toStdString();
        ASSERT_TRUE(store.registerProject(rootB, QStringLiteral("Other"),
                                          QStringLiteral("other"), &err).has_value())
            << err.toStdString();
    }
    const QString renamed = tmp.path() + QStringLiteral("/renamed.jsonl");
    {
        QByteArray body = ants_test::slurpBytes(goldenAlpha());
        body.replace("\"name\":\"Alpha\",\"project\":\"alpha\"",
                     "\"name\":\"Delta\",\"project\":\"delta\"");
        QFile f(renamed);
        ASSERT_TRUE(f.open(QIODevice::WriteOnly));
        f.write(body);
    }
    EXPECT_EQ(runImport(storePath, renamed, rootB, &printed), 1);
    EXPECT_FALSE(printed.contains(QStringLiteral("op:\"deregister\""))) << printed.toStdString();

    RoadmapStore store(storePath, RoadmapStore::kDefaultHistoryCapBytes,
                       RoadmapStore::Access::Bulk);
    QString err;
    ASSERT_TRUE(store.open(&err)) << err.toStdString();
    EXPECT_EQ(store.projectIdForRoot(rootA, &err), store.projectIdForSlug(QStringLiteral("alpha"), &err));
    EXPECT_EQ(store.projectIdForRoot(rootB, &err), store.projectIdForSlug(QStringLiteral("other"), &err));
    EXPECT_FALSE(store.projectIdForSlug(QStringLiteral("delta"), &err).has_value())
        << "a refused restore left its project row behind";
    EXPECT_EQ(exportAlpha(QStringLiteral("after.jsonl")), before)
        << "a refused restore changed the existing project";
}

// INV-4 — an unreadable file or a root that is not a directory: exit 2, and
// no store is created.
TEST(RoadmapImportCommand, Inv4BadArgumentsCreateNoStore) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString storePath = tmp.path() + QStringLiteral("/roadmap.sqlite");
    const QString root = tmp.path() + QStringLiteral("/root");
    ASSERT_TRUE(QDir().mkpath(root));

    EXPECT_EQ(runImport(storePath, tmp.path() + QStringLiteral("/missing.jsonl"), root), 2);
    EXPECT_EQ(runImport(storePath, goldenAlpha(), tmp.path() + QStringLiteral("/no-such-dir")), 2);
    EXPECT_EQ(runImport(storePath, goldenAlpha(), goldenAlpha()), 2) << "a file is not a root";
    EXPECT_FALSE(QFileInfo::exists(storePath));
}

// INV-5 (ANTS-6648) — a project lookup whose QUERY fails stops the import with
// exit 2, naming the lookup. It was read as "absent", and the import went on
// to rebuildProject(), where the UNIQUE columns were the only guard left.
TEST(RoadmapImportCommand, Inv5FailedLookupStopsTheImport) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString storePath = tmp.path() + QStringLiteral("/roadmap.sqlite");
    const QString root = tmp.path() + QStringLiteral("/root");
    ASSERT_TRUE(QDir().mkpath(root));
    {
        RoadmapStore store(storePath, RoadmapStore::kDefaultHistoryCapBytes,
                           RoadmapStore::Access::Bulk);
        QString err;
        ASSERT_TRUE(store.open(&err)) << err.toStdString();
        QSqlQuery q(RoadmapStoreTestAccess::db(store));
        ASSERT_TRUE(q.exec(QStringLiteral("ALTER TABLE project RENAME TO project_gone")))
            << q.lastError().text().toStdString();
    }

    QString printed;
    EXPECT_EQ(runImport(storePath, goldenAlpha(), root, &printed), 2) << printed.toStdString();
    EXPECT_TRUE(printed.contains(QStringLiteral("cannot look up"))) << printed.toStdString();
}

// INV-6 (ANTS-5622) — history leaves the main file for one file a month, and a
// restore from the set gives back the store the export was made from.
TEST(RoadmapImportCommand, Inv6HistoryIsSplitByMonthAndRestored) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = tmp.path() + QStringLiteral("/root");
    const QString dir = tmp.path() + QStringLiteral("/out");
    ASSERT_TRUE(QDir().mkpath(root) && QDir().mkpath(dir));
    const QString exported = dir + QStringLiteral("/alpha.jsonl");
    const QString july = dir + QStringLiteral("/alpha.history-2026-07.jsonl");
    const QString august = dir + QStringLiteral("/alpha.history-2026-08.jsonl");

    // The golden export holds July's history; add one change in August.
    const QByteArray change = "{\"at\":\"2026-08-01T00:00:00Z\",\"field\":\"status\","
        "\"item\":\"ants-9\",\"new\":\"planned\",\"old\":\"shipped\",\"seq\":0,"
        "\"t\":\"history\"}\n";
    const QString single = tmp.path() + QStringLiteral("/single.jsonl");
    {
        QFile f(single);
        ASSERT_TRUE(f.open(QIODevice::WriteOnly));
        f.write(ants_test::slurpBytes(goldenAlpha()) + change);
    }

    QString err, printed;
    const QString first = tmp.path() + QStringLiteral("/first.sqlite");
    ASSERT_EQ(runImport(first, single, root, &printed), 0) << printed.toStdString();
    QByteArray before;
    {
        RoadmapStore store(first, RoadmapStore::kDefaultHistoryCapBytes,
                           RoadmapStore::Access::Bulk);
        ASSERT_TRUE(store.open(&err)) << err.toStdString();
        before = exportedInOne(store);
        QStringList files;
        ASSERT_TRUE(RoadmapExport::exportProject(store, QStringLiteral("alpha"), exported, &err,
                                                 -1, &files))
            << err.toStdString();
        EXPECT_EQ(files, (QStringList{july, august, exported}));
    }
    const QByteArray main = ants_test::slurpBytes(exported);
    EXPECT_FALSE(main.contains("\"t\":\"history\"")) << main.constData();
    EXPECT_TRUE(main.contains("\"history\":[\"2026-07\",\"2026-08\"]")) << main.constData();
    EXPECT_TRUE(main.contains("\"schema\":2")) << main.constData();
    EXPECT_EQ(ants_test::slurpBytes(july).count('\n'), 2) << ants_test::slurpBytes(july).constData();
    EXPECT_EQ(ants_test::slurpBytes(august), change);

    const QString second = tmp.path() + QStringLiteral("/second.sqlite");
    ASSERT_EQ(runImport(second, exported, root, &printed), 0) << printed.toStdString();
    {
        RoadmapStore store(second, RoadmapStore::kDefaultHistoryCapBytes,
                           RoadmapStore::Access::Bulk);
        ASSERT_TRUE(store.open(&err)) << err.toStdString();
        EXPECT_EQ(exportedInOne(store), before);
    }

    const auto refused = [&](const char *what) {
        const QString store = tmp.path() + QStringLiteral("/refused.sqlite");
        EXPECT_EQ(runImport(store, exported, root, &printed), 1) << what;
        RoadmapStore s(store, RoadmapStore::kDefaultHistoryCapBytes, RoadmapStore::Access::Bulk);
        EXPECT_TRUE(s.open(&err)) << err.toStdString();
        EXPECT_FALSE(s.projectIdForSlug(QStringLiteral("alpha"), &err).has_value())
            << what << " left half a project behind";
    };
    // A record other than history in a history file.
    {
        QFile f(august);
        ASSERT_TRUE(f.open(QIODevice::WriteOnly));
        f.write("{\"prefix\":\"x\",\"high_water\":1,\"t\":\"id_prefix\"}\n");
    }
    refused("a foreign record");
    // A listed month whose file is gone: refused by name, never restored short.
    ASSERT_TRUE(QFile::remove(august));
    refused("a missing month");
    EXPECT_TRUE(printed.contains(august)) << printed.toStdString();
    // A month that is not one never becomes part of a path.
    {
        QByteArray bad = main;
        bad.replace("\"2026-08\"", "\"/../../x\"");
        QFile f(exported);
        ASSERT_TRUE(f.open(QIODevice::WriteOnly));
        f.write(bad);
    }
    refused("a path for a month");
    EXPECT_TRUE(printed.contains(QStringLiteral("is not a history month"))) << printed.toStdString();
}
