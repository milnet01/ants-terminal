// ANTS-4958 — op:"delete_section" and op:"move_section".
// Contract: tests/features/roadmap_log_section_ops/spec.md
//
// Behavioural, through roadmap_log itself: each case migrates a small
// markdown fixture into a sandboxed store and reads the rendered file back.

#include "../../_support/expect.h"
#include "../../_support/xdg_guard.h"

#include "remotecontrol.h"
#include "roadmapmigrate.h"
#include "roadmapmigrateload.h"
#include "roadmapstore.h"
#include "../../_support/roadmapstoreaccess.h"

#include <gtest/gtest.h>

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSqlError>
#include <QSqlQuery>
#include <QString>
#include <QStringLiteral>
#include <QTemporaryDir>

#include <memory>
#include <optional>
#include <string>

ANTS_TEST_SCOPE();

namespace {

bool writeFile(const QString &path, const QByteArray &body) {
    QDir().mkpath(QFileInfo(path).path());
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    const bool ok = (f.write(body) == body.size());
    f.close();
    return ok;
}

QByteArray readAll(const QString &path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return QByteArray();
    return f.readAll();
}

bool has(const std::string &hay, const char *needle) {
    return hay.find(needle) != std::string::npos;
}

// NEVER default-construct RoadmapStore: defaultPath() resolves the developer's
// REAL machine-global store under XDG_DATA_HOME.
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

const char *kPad =
    "Intro paragraph that exists purely to pad this fixture past the 1 KiB\n"
    "minimum-parseable-size gate the roadmap_log write paths enforce before\n"
    "they will trust an ants-v1 walk. Lorem ipsum dolor sit amet, consectetur\n"
    "adipiscing elit, sed do eiusmod tempor incididunt ut labore et dolore\n"
    "magna aliqua. Ut enim ad minim veniam, quis nostrud exercitation ullamco\n"
    "laboris nisi ut aliquip ex ea commodo consequat. Duis aute irure dolor in\n"
    "reprehenderit in voluptate velit esse cillum dolore eu fugiat nulla\n"
    "pariatur. Excepteur sint occaecat cupidatat non proident, sunt in culpa\n"
    "qui officia deserunt mollit anim id est laborum. Sed ut perspiciatis unde\n"
    "omnis iste natus error sit voluptatem accusantium doloremque laudantium,\n"
    "totam rem aperiam, eaque ipsa quae ab illo inventore veritatis et quasi\n"
    "architecto beatae vitae dicta sunt explicabo. Nemo enim ipsam voluptatem\n"
    "quia voluptas sit aspernatur aut odit aut fugit, sed quia consequuntur\n"
    "magni dolores eos qui ratione voluptatem sequi nesciunt neque porro.\n"
    "Quisquam est, qui dolorem ipsum quia dolor sit amet, consectetur, adipisci\n"
    "velit, sed quia non numquam eius modi tempora incidunt ut labore.\n";

QByteArray fixture() {
    QByteArray b =
        "<!-- ants-roadmap-format: 1 -->\n"
        "\n"
        "# Demo \xE2\x80\x94 Roadmap\n"
        "\n";
    b += kPad;
    b += "\n"
        "## Work\n"
        "\n"
        "- \xF0\x9F\x93\x8B [DEMO-0007] **An open item.**\n"
        "  Layman: A thing to do.\n"
        "  Kind: implement.\n"
        "  Source: seed.\n"
        "\n"
        "## Later\n"
        "\n"
        "- \xF0\x9F\x93\x8B [DEMO-0008] **A later item.**\n"
        "  Layman: A later thing.\n"
        "  Kind: implement.\n"
        "  Source: seed.\n"
        "\n"
        "## Empty\n"
        "\n"
        "The emptied section's intro.\n"
        "\n"
        "| left | right |\n"
        "|------|-------|\n"
        "| one  | two   |\n"
        "\n"
        "## Parent\n"
        "\n"
        "### Child\n"
        "\n"
        "- \xF0\x9F\x93\x8B [DEMO-0009] **A child item.**\n"
        "  Layman: A child thing.\n"
        "  Kind: implement.\n"
        "  Source: seed.\n"
        "\n";
    return b;
}

QString seedMigrated(ants_test::XdgGuard &guard, const QTemporaryDir &tmp,
                     qint64 *projectId, const QByteArray &body = fixture()) {
    guard.setEnv("XDG_DATA_HOME",
                 QDir(tmp.path()).filePath(QStringLiteral("xdg")).toUtf8());
    const QString rawRoot = QDir(tmp.path()).filePath(QStringLiteral("proj"));
    if (!writeFile(rawRoot + QStringLiteral("/ROADMAP.md"), body))
        return QString();
    QString root = QFileInfo(rawRoot).canonicalFilePath();

    auto store = openStore(RoadmapStore::Access::Bulk);
    if (!store) return QString();
    QString err;
    const auto disc = RoadmapMigrate::findRoadmaps(root, &err);
    if (!disc) { ADD_FAILURE() << "findRoadmaps: " << err.toStdString(); return QString(); }
    const auto plan =
        RoadmapMigrate::planFrom(*disc, QStringLiteral("Demo"), QStringLiteral("demo"));
    RoadmapMigrateLoad::Options opts;
    opts.changedAt   = QStringLiteral("2026-08-05T10:00:00Z");
    opts.projectRoot = root;
    const auto out = RoadmapMigrateLoad::load(*store, plan, opts);
    if (!out.ok) { ADD_FAILURE() << "migration load: " << out.error.toStdString(); return QString(); }
    *projectId = out.projectId;
    return root;
}



QString roadmapPath(const QString &root) {
    return QDir(root).filePath(QStringLiteral("ROADMAP.md"));
}

struct Fx {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    qint64 projectId = 0;
    QString root;
    bool ok(const QByteArray &body = fixture()) {
        if (!tmp.isValid()) return false;
        root = seedMigrated(guard, tmp, &projectId, body);
        return !root.isEmpty();
    }
};


QJsonObject sectionReq(const QString &root, const QString &section) {
    QJsonObject req;
    req[QStringLiteral("caller_cwd")] = root;
    req[QStringLiteral("section")]    = section;
    return req;
}

size_t at(const std::string &md, const char *needle) {
    const size_t p = md.find(needle);
    EXPECT_NE(p, std::string::npos) << needle << " is not in:\n" << md;
    return p;
}

// ANTS-6951 — files a level-2 section of docs/roadmap/0.5.md between Parent
// and Child in store order. It renders in its own file, so ROADMAP.md keeps
// Child under Parent, but a walk over the store's order meets it inside
// Parent's subtree.
bool interleaveOtherFileSection(const Fx &fx) {
    auto store = openStore(RoadmapStore::Access::Interactive);
    if (!store) return false;
    QString err;
    const auto rows = store->listSectionsOrdered(fx.projectId, &err);
    if (!rows) { ADD_FAILURE() << "listSectionsOrdered: " << err.toStdString(); return false; }
    int childPos = -1;
    for (const auto &s : *rows)
        if (s.slug == QLatin1String("child")) childPos = s.position;
    if (childPos < 0) { ADD_FAILURE() << "the fixture has no child section"; return false; }
    for (const auto &s : *rows) {
        if (s.position >= childPos
            && !store->updateSection(s.sectionId, s.title, s.level, s.position + 1,
                                     s.parentId, &err)) {
            ADD_FAILURE() << "updateSection: " << err.toStdString();
            return false;
        }
    }
    const auto id = store->addSection(fx.projectId, QStringLiteral("0-5-elsewhere"),
                                      QStringLiteral("Elsewhere"), 2, childPos,
                                      std::nullopt, &err);
    if (!id || !store->setSectionSource(*id, QStringLiteral("docs/roadmap/0.5.md"), &err)) {
        ADD_FAILURE() << "filing the other file's section: " << err.toStdString();
        return false;
    }
    return true;
}

}  // namespace

TEST(RoadmapLogSectionOps, DeleteEmptySectionReturnsWhatItHeld) {
    Fx fx; ASSERT_TRUE(fx.ok());
    RemoteControl rc(nullptr);
    const QJsonObject resp =
        rc.cmdRoadmapLogDeleteSectionForTest(sectionReq(fx.root, QStringLiteral("empty"))).object();
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(resp).toJson().toStdString();
    EXPECT_TRUE(has(resp.value(QStringLiteral("removed_intro")).toString().toStdString(),
                    "The emptied section's intro."));
    const QByteArray removed = QJsonDocument(
        resp.value(QStringLiteral("removed_elements")).toArray())
        .toJson(QJsonDocument::Compact);
    for (const char *cell : {"left", "right", "one", "two"})
        EXPECT_TRUE(removed.contains(cell)) << cell << " in " << removed.toStdString();
    const std::string md = readAll(roadmapPath(fx.root)).toStdString();
    EXPECT_FALSE(has(md, "## Empty"));
    EXPECT_TRUE(has(md, "## Parent")) << "a neighbour went with it";
}

TEST(RoadmapLogSectionOps, DeleteRefusedWhileAnItemIsFiled) {
    Fx fx; ASSERT_TRUE(fx.ok());
    const QByteArray before = readAll(roadmapPath(fx.root));
    RemoteControl rc(nullptr);
    const QJsonObject resp =
        rc.cmdRoadmapLogDeleteSectionForTest(sectionReq(fx.root, QStringLiteral("work"))).object();
    EXPECT_EQ(resp.value(QStringLiteral("code")).toString(), QStringLiteral("section_not_empty"));
    EXPECT_EQ(resp.value(QStringLiteral("item_ids")).toArray().size(), 1);
    // ANTS-7274 — the stored id, not its lower-cased fold.
    EXPECT_EQ(resp.value(QStringLiteral("item_ids")).toArray().at(0).toString(),
              QStringLiteral("DEMO-0007"));
    EXPECT_EQ(readAll(roadmapPath(fx.root)), before);
}

TEST(RoadmapLogSectionOps, DeleteRefusedWithSubsections) {
    Fx fx; ASSERT_TRUE(fx.ok());
    RemoteControl rc(nullptr);
    const QJsonObject resp =
        rc.cmdRoadmapLogDeleteSectionForTest(sectionReq(fx.root, QStringLiteral("parent"))).object();
    EXPECT_EQ(resp.value(QStringLiteral("code")).toString(),
              QStringLiteral("section_has_subsections"));
}

TEST(RoadmapLogSectionOps, MoveAfterStepsPastTheAnchorsSubsections) {
    Fx fx; ASSERT_TRUE(fx.ok());
    RemoteControl rc(nullptr);
    QJsonObject req = sectionReq(fx.root, QStringLiteral("later"));
    req[QStringLiteral("after_section")] = QStringLiteral("parent");
    const QJsonObject resp = rc.cmdRoadmapLogMoveSectionForTest(req).object();
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(resp).toJson().toStdString();
    const std::string md = readAll(roadmapPath(fx.root)).toStdString();
    EXPECT_LT(at(md, "## Work"), at(md, "## Empty"));
    EXPECT_LT(at(md, "### Child"), at(md, "## Later"))
        << "the move landed inside the anchor's subsections";
    EXPECT_LT(at(md, "## Later"), at(md, "[DEMO-0008]")) << "its item moved with it";
}

TEST(RoadmapLogSectionOps, MoveBeforeTakesSubsectionsAlong) {
    Fx fx; ASSERT_TRUE(fx.ok());
    RemoteControl rc(nullptr);
    QJsonObject req = sectionReq(fx.root, QStringLiteral("parent"));
    req[QStringLiteral("before_section")] = QStringLiteral("work");
    const QJsonObject resp = rc.cmdRoadmapLogMoveSectionForTest(req).object();
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(resp).toJson().toStdString();
    EXPECT_EQ(resp.value(QStringLiteral("sections_moved")).toInt(), 2);
    const std::string md = readAll(roadmapPath(fx.root)).toStdString();
    EXPECT_LT(at(md, "## Parent"), at(md, "### Child"));
    EXPECT_LT(at(md, "### Child"), at(md, "## Work"));
    EXPECT_LT(at(md, "## Work"), at(md, "## Later"));
}

TEST(RoadmapLogSectionOps, MoveRefusals) {
    Fx fx; ASSERT_TRUE(fx.ok());
    const QByteArray before = readAll(roadmapPath(fx.root));
    RemoteControl rc(nullptr);
    struct Case { const char *section, *key, *anchor; };
    for (const Case c : {Case{"later", "before_section", "child"},   // would adopt
                         Case{"parent", "after_section", "child"}}) { // into itself
        QJsonObject req = sectionReq(fx.root, QString::fromLatin1(c.section));
        req[QString::fromLatin1(c.key)] = QString::fromLatin1(c.anchor);
        const QJsonObject resp = rc.cmdRoadmapLogMoveSectionForTest(req).object();
        EXPECT_EQ(resp.value(QStringLiteral("code")).toString(), QStringLiteral("bad_args"))
            << c.section << " " << c.key << " " << c.anchor;
    }
    QJsonObject both = sectionReq(fx.root, QStringLiteral("later"));
    both[QStringLiteral("after_section")]  = QStringLiteral("work");
    both[QStringLiteral("before_section")] = QStringLiteral("work");
    EXPECT_EQ(rc.cmdRoadmapLogMoveSectionForTest(both).object()
                  .value(QStringLiteral("code")).toString(), QStringLiteral("bad_args"));
    EXPECT_EQ(readAll(roadmapPath(fx.root)), before);
}

// ---- ANTS-6951: INV-3 and INV-4 skip another file's section inside a subtree

TEST(RoadmapLogSectionOps, DeleteSeesSubsectionsPastAnotherFilesSection) {
    Fx fx; ASSERT_TRUE(fx.ok());
    ASSERT_TRUE(interleaveOtherFileSection(fx));
    RemoteControl rc(nullptr);
    const QJsonObject resp =
        rc.cmdRoadmapLogDeleteSectionForTest(sectionReq(fx.root, QStringLiteral("parent"))).object();
    EXPECT_EQ(resp.value(QStringLiteral("code")).toString(),
              QStringLiteral("section_has_subsections"))
        << QJsonDocument(resp).toJson().toStdString();
}

TEST(RoadmapLogSectionOps, MoveAfterStepsPastAnotherFilesSection) {
    Fx fx; ASSERT_TRUE(fx.ok());
    ASSERT_TRUE(interleaveOtherFileSection(fx));
    RemoteControl rc(nullptr);
    QJsonObject req = sectionReq(fx.root, QStringLiteral("later"));
    req[QStringLiteral("after_section")] = QStringLiteral("parent");
    const QJsonObject resp = rc.cmdRoadmapLogMoveSectionForTest(req).object();
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(resp).toJson().toStdString();
    const std::string md = readAll(roadmapPath(fx.root)).toStdString();
    EXPECT_FALSE(has(md, "## Elsewhere")) << "the other file's section is not in ROADMAP.md";
    EXPECT_LT(at(md, "### Child"), at(md, "## Later"))
        << "the move stopped at the other file's section and adopted Child";
}

TEST(RoadmapLogSectionOps, MoveTakesSubsectionsPastAnotherFilesSection) {
    Fx fx; ASSERT_TRUE(fx.ok());
    ASSERT_TRUE(interleaveOtherFileSection(fx));
    RemoteControl rc(nullptr);
    QJsonObject req = sectionReq(fx.root, QStringLiteral("parent"));
    req[QStringLiteral("before_section")] = QStringLiteral("work");
    const QJsonObject resp = rc.cmdRoadmapLogMoveSectionForTest(req).object();
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(resp).toJson().toStdString();
    EXPECT_EQ(resp.value(QStringLiteral("sections_moved")).toInt(), 2)
        << "Parent and Child move; the other file's section stays";
    const std::string md = readAll(roadmapPath(fx.root)).toStdString();
    EXPECT_LT(at(md, "## Parent"), at(md, "### Child"));
    EXPECT_LT(at(md, "### Child"), at(md, "## Work")) << "Child was left behind";
}

TEST(RoadmapLogSectionOps, CreateSectionStepsPastAnotherFilesSection) {
    Fx fx; ASSERT_TRUE(fx.ok());
    ASSERT_TRUE(interleaveOtherFileSection(fx));
    RemoteControl rc(nullptr);
    QJsonObject req;
    req[QStringLiteral("caller_cwd")]    = fx.root;
    req[QStringLiteral("op")]            = QStringLiteral("create_section");
    req[QStringLiteral("after_section")] = QStringLiteral("parent");
    req[QStringLiteral("level")]         = 2;
    req[QStringLiteral("title")]         = QStringLiteral("Added");
    const QJsonObject resp = rc.cmdRoadmapLogCreateSectionForTest(req).object();
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(resp).toJson().toStdString();
    const std::string md = readAll(roadmapPath(fx.root)).toStdString();
    EXPECT_LT(at(md, "### Child"), at(md, "## Added"))
        << "the new section stopped at the other file's section and adopted Child";
}

// ANTS-7274 — a failed section lookup is a store failure, not a missing
// section. Told section_not_found, a caller hunts for a typo in a slug that is
// right. Each of these ops looks the section up by slug.
TEST(RoadmapLogSectionOps, SectionLookupStoreErrorIsStoreFailed) {
    Fx fx; ASSERT_TRUE(fx.ok());
    {
        auto store = openStore(RoadmapStore::Access::Bulk);
        ASSERT_TRUE(store);
        QSqlQuery q(RoadmapStoreTestAccess::db(*store));
        ASSERT_TRUE(q.exec(QStringLiteral("ALTER TABLE section RENAME TO section_gone")))
            << q.lastError().text().toStdString();
    }
    RemoteControl rc(nullptr);
    auto expectStoreFailed = [](const char *op, const QJsonObject &resp) {
        EXPECT_EQ(resp.value(QStringLiteral("code")).toString(), QStringLiteral("store_failed"))
            << op << ": " << QJsonDocument(resp).toJson().toStdString();
    };

    QJsonObject retitle = sectionReq(fx.root, QStringLiteral("work"));
    retitle[QStringLiteral("title")] = QStringLiteral("Renamed");
    expectStoreFailed("retitle_section",
                      rc.cmdRoadmapLogRetitleSectionForTest(retitle).object());

    QJsonObject row = sectionReq(fx.root, QStringLiteral("work"));
    row[QStringLiteral("op")]    = QStringLiteral("bundle_row");
    row[QStringLiteral("cells")] = QJsonArray{QStringLiteral("a"), QStringLiteral("b")};
    expectStoreFailed("bundle_row", rc.cmdRoadmapLogBundleRowForTest(row).object());

    QJsonObject bullet;
    bullet[QStringLiteral("headline")] = QStringLiteral("A new item.");
    bullet[QStringLiteral("status")]   = QStringLiteral("planned");
    bullet[QStringLiteral("kind")]     = QStringLiteral("implement");
    bullet[QStringLiteral("source")]   = QStringLiteral("test");
    QJsonObject batch = sectionReq(fx.root, QStringLiteral("work"));
    batch[QStringLiteral("op")]      = QStringLiteral("append_batch");
    batch[QStringLiteral("bullets")] = QJsonArray{bullet};
    expectStoreFailed("append_batch", rc.cmdRoadmapLogAppendBatchForTest(batch).object());

    // A bullet naming its own section takes a separate lookup.
    QJsonObject own = bullet;
    own[QStringLiteral("section")] = QStringLiteral("later");
    QJsonObject perBullet;
    perBullet[QStringLiteral("caller_cwd")] = fx.root;
    perBullet[QStringLiteral("op")]         = QStringLiteral("append_batch");
    perBullet[QStringLiteral("bullets")]    = QJsonArray{own};
    expectStoreFailed("append_batch per-bullet section",
                      rc.cmdRoadmapLogAppendBatchForTest(perBullet).object());
}

// ANTS-5563 — a release lower than every other, whose lowest is the first `##`,
// is filed before it rather than refused.
TEST(RoadmapLogCreateSectionStore, Ants5563LowestGoesBeforeTheFirstRelease) {
    QByteArray body =
        "<!-- ants-roadmap-format: 1 -->\n\n# Demo \xE2\x80\x94 Roadmap\n\n";
    body += kPad;
    body += "\n## 0.8.0 \xE2\x80\x94 Later\n\n"
            "- \xF0\x9F\x93\x8B [DEMO-0001] **An item.**\n"
            "  Layman: A card sentence.\n  Kind: implement.\n  Source: seed.\n\n";
    Fx fx; ASSERT_TRUE(fx.ok(body));
    RemoteControl rc(nullptr);
    QJsonObject req;
    req[QStringLiteral("caller_cwd")] = fx.root;
    req[QStringLiteral("op")]         = QStringLiteral("create_section");
    req[QStringLiteral("level")]      = 2;
    req[QStringLiteral("title")]      = QStringLiteral("0.1.0 — First");
    const QJsonObject out = rc.cmdRoadmapLogCreateSectionForTest(req).object();
    ASSERT_TRUE(out.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(out).toJson().toStdString();
    EXPECT_EQ(out.value(QStringLiteral("before_section")).toString(),
              QStringLiteral("0-8-0-later"));
    const QString md = QString::fromUtf8(readAll(roadmapPath(fx.root)));
    const qsizetype first = md.indexOf(QStringLiteral("## 0.1.0"));
    const qsizetype later = md.indexOf(QStringLiteral("## 0.8.0"));
    ASSERT_GE(first, 0) << md.toStdString();
    EXPECT_LT(first, later) << "the render must put 0.1.0 above 0.8.0";
}
