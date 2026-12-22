// Feature-conformance test for ANTS-4470 (op:"annotate_batch"), ANTS-4466 (the
// store path's from_status/to_status) and ANTS-4464 (write_path + the store
// path's post_bullets echo). See
// tests/features/roadmap_log_annotate_batch/spec.md.
//
// INV-6's case is the reported one and cannot be reached on the markdown path:
// it needs a store whose status DISAGREES with the file, which is what a
// `git checkout --` of ROADMAP.md leaves behind. So the store cases migrate a
// temp project, then rewrite the file underneath it.

#include "../../_support/xdg_guard.h"

#include "remotecontrol.h"
#include "roadmapmigrate.h"
#include "roadmapmigrateload.h"
#include "roadmapstore.h"
#include "roadmapwrite.h"

#include <gtest/gtest.h>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QIODevice>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QString>
#include <QStringLiteral>
#include <QTemporaryDir>

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace {

// ants-v1 seed, padded past kRoadmapMinParseableSize (1024 B) so the ants-v1
// walker fallback engages. 📋 = U+1F4CB.
QByteArray seedV1() {
    return QByteArray(
        "# Test Roadmap\n\n"
        "Intro paragraph that exists purely to pad the file past the\n"
        "1 KiB minimum-parseable-size gate the flip path enforces before\n"
        "it will trust an ants-v1 walk. Lorem ipsum dolor sit amet,\n"
        "consectetur adipiscing elit, sed do eiusmod tempor incididunt\n"
        "ut labore et dolore magna aliqua. Ut enim ad minim veniam, quis\n"
        "nostrud exercitation ullamco laboris nisi ut aliquip ex ea\n"
        "commodo consequat. Duis aute irure dolor in reprehenderit in\n"
        "voluptate velit esse cillum dolore eu fugiat nulla pariatur.\n"
        "Excepteur sint occaecat cupidatat non proident, sunt in culpa\n"
        "qui officia deserunt mollit anim id est laborum. More padding\n"
        "to be safe and clear the gate with comfortable headroom for the\n"
        "parser and the size check above. Sed ut perspiciatis unde omnis\n"
        "iste natus error sit voluptatem accusantium doloremque laudantium,\n"
        "totam rem aperiam, eaque ipsa quae ab illo inventore veritatis et\n"
        "quasi architecto beatae vitae dicta sunt explicabo. Nemo enim\n"
        "ipsam voluptatem quia voluptas sit aspernatur aut odit aut fugit.\n"
        "\n"
        "## Work Items\n\n"
        "- \xF0\x9F\x93\x8B [ANTS-0042] **First bullet.**\n"
        "  Kind: chore.\n"
        "  Layman: The first seeded item, in one plain sentence.\n"
        "  Source: seed.\n"
        "- \xF0\x9F\x93\x8B [ANTS-0043] **Second bullet.**\n"
        "  Kind: chore.\n"
        "  Layman: The second seeded item, in one plain sentence.\n"
        "  Source: seed.\n"
        "- \xF0\x9F\x93\x8B [ANTS-0044] **Third bullet.**\n"
        "  Kind: chore.\n"
        "  Layman: The third seeded item, in one plain sentence.\n"
        "  Source: seed.\n"
        "\n");
}

bool writeFile(const QString &path, const QByteArray &body) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    const bool ok = (f.write(body) == body.size());
    f.close();
    return ok;
}

QByteArray readFile(const QString &path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return {};
    return f.readAll();
}

QString roadmapPath(const QString &root) {
    return QDir(root).filePath(QStringLiteral("ROADMAP.md"));
}

QJsonObject loc(const QString &id, const QString &note = QString()) {
    QJsonObject o;
    o[QStringLiteral("id")] = id;
    if (!note.isEmpty()) o[QStringLiteral("note")] = note;
    return o;
}

QJsonObject batchReq(const QString &root, const QString &op,
                     const QJsonArray &locators) {
    QJsonObject o;
    o[QStringLiteral("caller_cwd")] = root;
    o[QStringLiteral("op")]         = op;
    o[QStringLiteral("locators")]   = locators;
    return o;
}

bool contains(const std::string &hay, const std::string &needle) {
    return hay.find(needle) != std::string::npos;
}

// NEVER default-construct RoadmapStore: defaultPath() resolves the developer's
// REAL store under XDG_DATA_HOME. Every store case here redirects that first.
std::unique_ptr<RoadmapStore> openStore(RoadmapStore::Access access) {
    auto store = std::make_unique<RoadmapStore>(
        RoadmapStore::defaultPath(), RoadmapStore::kDefaultHistoryCapBytes,
        access);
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
    if (!writeFile(roadmapPath(raw), seedV1())) return QString();
    return QFileInfo(raw).canonicalFilePath();
}

bool migrate(const QString &root) {
    auto store = openStore(RoadmapStore::Access::Bulk);
    if (!store) return false;
    QString err;
    const auto disc = RoadmapMigrate::findRoadmaps(root, &err);
    if (!disc) {
        ADD_FAILURE() << "findRoadmaps: " << err.toStdString();
        return false;
    }
    const auto plan = RoadmapMigrate::planFrom(*disc, QStringLiteral("Demo"),
                                               QStringLiteral("ants"));
    RoadmapMigrateLoad::Options opts;
    opts.changedAt   = QStringLiteral("2026-08-24T10:00:00Z");
    opts.projectRoot = root;
    const auto out = RoadmapMigrateLoad::load(*store, plan, opts);
    if (!out.ok) {
        ADD_FAILURE() << "migration load: " << out.error.toStdString();
        return false;
    }
    return true;
}

}  // namespace

// ── INV-1 / INV-2 — the batch appends N notes and flips nothing ────────────

TEST(roadmap_log_annotate_batch, Inv1AppendsEveryNoteAndFlipsNothing) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(writeFile(roadmapPath(tmp.path()), seedV1()));

    RemoteControl rc(nullptr);
    QJsonArray locs;
    locs.append(loc(QStringLiteral("ANTS-0042"), QStringLiteral("Note one.")));
    locs.append(loc(QStringLiteral("ANTS-0043"), QStringLiteral("Note two.")));
    locs.append(loc(QStringLiteral("ANTS-0044"), QStringLiteral("Note three.")));
    const QJsonObject resp = rc.cmdRoadmapLogFlipBatchForTest(
        batchReq(tmp.path(), QStringLiteral("annotate_batch"), locs)).object();

    EXPECT_TRUE(resp.value(QStringLiteral("ok")).toBool());
    EXPECT_EQ(resp.value(QStringLiteral("op")).toString(),
              QStringLiteral("annotate_batch"));
    EXPECT_EQ(resp.value(QStringLiteral("annotated_count")).toInt(), 3);
    EXPECT_EQ(resp.value(QStringLiteral("skipped_count")).toInt(), 0);
    // ANTS-7011 — nothing changed status, so nothing is reported as flipped.
    EXPECT_FALSE(resp.contains(QStringLiteral("flipped")));
    EXPECT_FALSE(resp.contains(QStringLiteral("flipped_count")));

    const std::string md = readFile(roadmapPath(tmp.path())).toStdString();
    EXPECT_TRUE(contains(md, "Note one."));
    EXPECT_TRUE(contains(md, "Note two."));
    EXPECT_TRUE(contains(md, "Note three."));
    // INV-1 — every status emoji is exactly as seeded. This is the assertion
    // that separates annotate_batch from flip_batch-with-notes.
    EXPECT_TRUE(contains(md, "- \xF0\x9F\x93\x8B [ANTS-0042] **First bullet.**"));
    EXPECT_TRUE(contains(md, "- \xF0\x9F\x93\x8B [ANTS-0043] **Second bullet.**"));
    EXPECT_TRUE(contains(md, "- \xF0\x9F\x93\x8B [ANTS-0044] **Third bullet.**"));
    EXPECT_FALSE(contains(md, "\xE2\x9C\x85 [ANTS-00"))
        << "annotate_batch must not ship a status emoji anywhere";
}

// INV-5 — no batch-wide to_status; each row carries its own unchanged status.
TEST(roadmap_log_annotate_batch, Inv5NoBatchWideToStatus) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(writeFile(roadmapPath(tmp.path()), seedV1()));

    RemoteControl rc(nullptr);
    QJsonArray locs;
    locs.append(loc(QStringLiteral("ANTS-0042"), QStringLiteral("Note one.")));
    const QJsonObject resp = rc.cmdRoadmapLogFlipBatchForTest(
        batchReq(tmp.path(), QStringLiteral("annotate_batch"), locs)).object();

    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool());
    EXPECT_FALSE(resp.contains(QStringLiteral("to_status")))
        << "a single batch-wide to_status could only be wrong under annotate";

    const QJsonArray rows = resp.value(QStringLiteral("annotated")).toArray();
    ASSERT_EQ(rows.size(), 1);
    const QJsonObject row = rows.at(0).toObject();
    EXPECT_EQ(row.value(QStringLiteral("to_status")).toString(),
              QString::fromUtf8("\xF0\x9F\x93\x8B"));
    EXPECT_EQ(row.value(QStringLiteral("from_status")).toString(),
              row.value(QStringLiteral("to_status")).toString());
}

// INV-3 — to_status is refused, not ignored, and nothing is written.
TEST(roadmap_log_annotate_batch, Inv3RefusesToStatus) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(writeFile(roadmapPath(tmp.path()), seedV1()));
    const QByteArray before = readFile(roadmapPath(tmp.path()));

    RemoteControl rc(nullptr);
    QJsonArray locs;
    locs.append(loc(QStringLiteral("ANTS-0042"), QStringLiteral("Note one.")));
    QJsonObject req =
        batchReq(tmp.path(), QStringLiteral("annotate_batch"), locs);
    req[QStringLiteral("to_status")] = QStringLiteral("shipped");
    const QJsonObject resp =
        rc.cmdRoadmapLogFlipBatchForTest(req).object();

    EXPECT_FALSE(resp.value(QStringLiteral("ok")).toBool());
    EXPECT_EQ(resp.value(QStringLiteral("code")).toString(),
              QStringLiteral("bad_op_combo"));
    EXPECT_EQ(readFile(roadmapPath(tmp.path())), before)
        << "a refused annotate_batch must not touch the file";
}

// INV-4 — a noteless locator is skipped; its siblings still apply.
TEST(roadmap_log_annotate_batch, Inv4NotelessLocatorSkippedNotBatch) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(writeFile(roadmapPath(tmp.path()), seedV1()));

    RemoteControl rc(nullptr);
    QJsonArray locs;
    locs.append(loc(QStringLiteral("ANTS-0042"), QStringLiteral("Kept note.")));
    locs.append(loc(QStringLiteral("ANTS-0043")));            // no note
    const QJsonObject resp = rc.cmdRoadmapLogFlipBatchForTest(
        batchReq(tmp.path(), QStringLiteral("annotate_batch"), locs)).object();

    EXPECT_TRUE(resp.value(QStringLiteral("ok")).toBool());
    EXPECT_EQ(resp.value(QStringLiteral("annotated_count")).toInt(), 1);
    ASSERT_EQ(resp.value(QStringLiteral("skipped_count")).toInt(), 1);
    const QJsonObject s =
        resp.value(QStringLiteral("skipped")).toArray().at(0).toObject();
    EXPECT_EQ(s.value(QStringLiteral("code")).toString(),
              QStringLiteral("missing_field"));
    EXPECT_EQ(s.value(QStringLiteral("locator_index")).toInt(), 1);

    EXPECT_TRUE(contains(readFile(roadmapPath(tmp.path())).toStdString(),
                         "Kept note."));
}

// ANTS-7801 — the batch ops name a skipped entry by one key, input_index: its
// position in the call's input array. append_batch said bullet_index and
// annotate_batch locator_index, so a caller mapping rows back mis-assigned ids.
TEST(roadmap_log_annotate_batch, Ants7801SkippedRowsShareTheInputIndexKey) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(writeFile(roadmapPath(tmp.path()), seedV1()));
    RemoteControl rc(nullptr);

    QJsonArray locs;
    locs.append(loc(QStringLiteral("ANTS-0042"), QStringLiteral("Kept note.")));
    locs.append(loc(QStringLiteral("ANTS-0043")));            // no note
    const QJsonObject annotated = rc.cmdRoadmapLogFlipBatchForTest(
        batchReq(tmp.path(), QStringLiteral("annotate_batch"), locs)).object();

    QJsonObject good;
    good[QStringLiteral("headline")] = QStringLiteral("A new item.");
    good[QStringLiteral("status")]   = QStringLiteral("planned");
    good[QStringLiteral("kind")]     = QStringLiteral("chore");
    good[QStringLiteral("source")]   = QStringLiteral("test");
    good[QStringLiteral("layman")]   = QStringLiteral("A new item, in one plain sentence.");
    QJsonObject bad = good;
    bad[QStringLiteral("headline")] = QString();
    QJsonObject batch;
    batch[QStringLiteral("caller_cwd")] = tmp.path();
    batch[QStringLiteral("op")]         = QStringLiteral("append_batch");
    batch[QStringLiteral("section")]    = QStringLiteral("work-items");
    batch[QStringLiteral("bullets")]    = QJsonArray{good, bad};
    const QJsonObject appended = rc.cmdRoadmapLogAppendBatchForTest(batch).object();

    for (const auto &[op, env] : {std::pair{"annotate_batch", annotated},
                                  std::pair{"append_batch", appended}}) {
        SCOPED_TRACE(op);
        ASSERT_EQ(1, env.value(QStringLiteral("skipped_count")).toInt())
            << QJsonDocument(env).toJson().toStdString();
        const QJsonObject s =
            env.value(QStringLiteral("skipped")).toArray().at(0).toObject();
        ASSERT_TRUE(s.value(QStringLiteral("input_index")).isDouble())
            << "skipped row has no input_index";
        EXPECT_EQ(1, s.value(QStringLiteral("input_index")).toInt());
    }
}

// INV-4 — every locator noteless still refuses the whole call.
TEST(roadmap_log_annotate_batch, Inv4AllNotelessRefusesWholeCall) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(writeFile(roadmapPath(tmp.path()), seedV1()));
    const QByteArray before = readFile(roadmapPath(tmp.path()));

    RemoteControl rc(nullptr);
    QJsonArray locs;
    locs.append(loc(QStringLiteral("ANTS-0042")));
    locs.append(loc(QStringLiteral("ANTS-0043")));
    const QJsonObject resp = rc.cmdRoadmapLogFlipBatchForTest(
        batchReq(tmp.path(), QStringLiteral("annotate_batch"), locs)).object();

    EXPECT_FALSE(resp.value(QStringLiteral("ok")).toBool());
    EXPECT_EQ(resp.value(QStringLiteral("code")).toString(),
              QStringLiteral("missing_field"));
    EXPECT_EQ(resp.value(QStringLiteral("op")).toString(),
              QStringLiteral("annotate_batch"));
    EXPECT_EQ(readFile(roadmapPath(tmp.path())), before);
}

// INV-7 — the markdown path names itself.
TEST(roadmap_log_annotate_batch, Inv7MarkdownPathDeclaresPatch) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(writeFile(roadmapPath(tmp.path()), seedV1()));

    RemoteControl rc(nullptr);
    QJsonArray locs;
    locs.append(loc(QStringLiteral("ANTS-0042"), QStringLiteral("Note one.")));
    const QJsonObject resp = rc.cmdRoadmapLogFlipBatchForTest(
        batchReq(tmp.path(), QStringLiteral("annotate_batch"), locs)).object();

    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool());
    EXPECT_EQ(resp.value(QStringLiteral("write_path")).toString(),
              QStringLiteral("patch"));
}

// INV-1, INV-2, INV-7 — a dry run counts under would_annotate_count, names its
// write path, writes nothing, and takes headline and line_range locators.
TEST(roadmap_log_annotate_batch, DryRunTakesHeadlineAndLineRange) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(writeFile(roadmapPath(tmp.path()), seedV1()));
    const QByteArray before = readFile(roadmapPath(tmp.path()));
    const int third = before.left(before.indexOf("[ANTS-0044]")).count('\n') + 1;

    RemoteControl rc(nullptr);
    QJsonObject r = batchReq(tmp.path(), QStringLiteral("annotate_batch"), QJsonArray{
        QJsonObject{{QStringLiteral("headline"), QStringLiteral("First bullet.")},
                    {QStringLiteral("note"), QStringLiteral("By headline.")}},
        QJsonObject{{QStringLiteral("line_range"), QJsonArray{third, third}},
                    {QStringLiteral("note"), QStringLiteral("By range.")}}});
    r[QStringLiteral("dry_run")] = true;
    const QJsonObject resp = rc.cmdRoadmapLog(r).object();

    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(resp).toJson().toStdString();
    EXPECT_EQ(resp.value(QStringLiteral("would_annotate_count")).toInt(), 2)
        << QJsonDocument(resp).toJson().toStdString();
    EXPECT_EQ(resp.value(QStringLiteral("write_path")).toString(),
              QStringLiteral("patch"));
    EXPECT_EQ(readFile(roadmapPath(tmp.path())), before);
}

// INV-1 — an `anchor` locator names a GFM bullet by its caret anchor.
TEST(roadmap_log_annotate_batch, AnchorLocatorAnnotatesThatBullet) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(writeFile(roadmapPath(tmp.path()),
                          "# Test Roadmap\n\n"
                          "## Work Items\n\n"
                          "- [ ] First gfm bullet. ^demo-0001\n"
                          "- [ ] Second gfm bullet. ^demo-0002\n"
                          "\n"));

    RemoteControl rc(nullptr);
    const QJsonObject resp = rc.cmdRoadmapLogFlipBatchForTest(batchReq(
        tmp.path(), QStringLiteral("annotate_batch"),
        QJsonArray{QJsonObject{
            {QStringLiteral("anchor"), QStringLiteral("demo-0002")},
            {QStringLiteral("note"), QStringLiteral("By anchor.")}}})).object();

    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(resp).toJson().toStdString();
    EXPECT_EQ(resp.value(QStringLiteral("annotated_count")).toInt(), 1);
    const QByteArray md = readFile(roadmapPath(tmp.path()));
    EXPECT_GT(md.indexOf("By anchor."), md.indexOf("^demo-0002"))
        << md.constData();
}

// INV-6 — annotate_batch on the store path reports the store's status.
TEST(roadmap_log_annotate_batch, Inv6BatchReportsStoreStatus) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = seedProject(guard, tmp);
    ASSERT_FALSE(root.isEmpty());
    ASSERT_TRUE(migrate(root));

    RemoteControl rc(nullptr);
    QJsonObject flip;
    flip[QStringLiteral("caller_cwd")] = root;
    flip[QStringLiteral("op")]         = QStringLiteral("flip");
    flip[QStringLiteral("id")]         = QStringLiteral("ANTS-0042");
    flip[QStringLiteral("to_status")]  = QStringLiteral("shipped");
    ASSERT_TRUE(rc.cmdRoadmapLogFlipForTest(flip).object()
                    .value(QStringLiteral("ok")).toBool());
    ASSERT_TRUE(writeFile(roadmapPath(root), seedV1()));

    const QJsonObject resp = rc.cmdRoadmapLogFlipBatchForTest(batchReq(
        root, QStringLiteral("annotate_batch"),
        QJsonArray{loc(QStringLiteral("ANTS-0042"),
                       QStringLiteral("Progress note."))})).object();
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(resp).toJson().toStdString();
    EXPECT_EQ(resp.value(QStringLiteral("annotated")).toArray().at(0).toObject()
                  .value(QStringLiteral("to_status")).toString(),
              QString::fromUtf8("\xE2\x9C\x85"));
}

// INV-7 — and so does the single-item op, on the same path.
TEST(roadmap_log_annotate_batch, Inv7SingleAnnotateDeclaresPatch) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(writeFile(roadmapPath(tmp.path()), seedV1()));

    RemoteControl rc(nullptr);
    QJsonObject req;
    req[QStringLiteral("caller_cwd")] = tmp.path();
    req[QStringLiteral("op")]         = QStringLiteral("annotate");
    req[QStringLiteral("id")]         = QStringLiteral("ANTS-0042");
    req[QStringLiteral("note")]       = QStringLiteral("Single note.");
    const QJsonObject resp = rc.cmdRoadmapLogFlipForTest(req).object();

    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << resp.value(QStringLiteral("error")).toString().toStdString();
    EXPECT_EQ(resp.value(QStringLiteral("write_path")).toString(),
              QStringLiteral("patch"));
    // The patch path still carries the fields ANTS-4464 found missing on the
    // other one — this is the shape the reporter saw on their FIRST call.
    EXPECT_TRUE(resp.contains(QStringLiteral("note_line")));
    EXPECT_TRUE(resp.contains(QStringLiteral("line")));
}

// ── INV-6 — the reported divergence, on the store path ─────────────────────

// The store says shipped, the file says planned, and the envelope must report
// what the render committed. Before ANTS-4466 this returned 📋.
TEST(roadmap_log_annotate_batch, Inv6StorePathReportsStoreStatusNotFile) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = seedProject(guard, tmp);
    ASSERT_FALSE(root.isEmpty());
    ASSERT_TRUE(migrate(root));

    RemoteControl rc(nullptr);

    // 1. Flip in the store, through the store path.
    QJsonObject flip;
    flip[QStringLiteral("caller_cwd")] = root;
    flip[QStringLiteral("op")]         = QStringLiteral("flip");
    flip[QStringLiteral("id")]         = QStringLiteral("ANTS-0042");
    flip[QStringLiteral("to_status")]  = QStringLiteral("shipped");
    const QJsonObject flipResp = rc.cmdRoadmapLogFlipForTest(flip).object();
    ASSERT_TRUE(flipResp.value(QStringLiteral("ok")).toBool())
        << flipResp.value(QStringLiteral("error")).toString().toStdString();
    ASSERT_EQ(flipResp.value(QStringLiteral("write_path")).toString(),
              QStringLiteral("render"))
        << "this case is only meaningful on the store path";

    // 2. Revert the FILE underneath the store — the reported `git checkout --`.
    ASSERT_TRUE(writeFile(roadmapPath(root), seedV1()));

    // 3. Annotate. The render restores ✅; the envelope must say so.
    QJsonObject ann;
    ann[QStringLiteral("caller_cwd")] = root;
    ann[QStringLiteral("op")]         = QStringLiteral("annotate");
    ann[QStringLiteral("id")]         = QStringLiteral("ANTS-0042");
    ann[QStringLiteral("note")]       = QStringLiteral("Progress note.");
    const QJsonObject resp = rc.cmdRoadmapLogFlipForTest(ann).object();

    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << resp.value(QStringLiteral("error")).toString().toStdString();
    EXPECT_EQ(resp.value(QStringLiteral("to_status")).toString(),
              QString::fromUtf8("\xE2\x9C\x85"))
        << "to_status must be the committed result, not the stale file read";
    EXPECT_EQ(resp.value(QStringLiteral("from_status")).toString(),
              QString::fromUtf8("\xE2\x9C\x85"));
    // INV-6 — the divergence is surfaced rather than resolved silently.
    EXPECT_EQ(resp.value(QStringLiteral("file_status")).toString(),
              QString::fromUtf8("\xF0\x9F\x93\x8B"));
    EXPECT_EQ(resp.value(QStringLiteral("write_path")).toString(),
              QStringLiteral("render"));
}

// INV-6 — file_status rides the true arm: absent when the two agree.
TEST(roadmap_log_annotate_batch, Inv6NoFileStatusWhenStoreAndFileAgree) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = seedProject(guard, tmp);
    ASSERT_FALSE(root.isEmpty());
    ASSERT_TRUE(migrate(root));

    RemoteControl rc(nullptr);
    QJsonObject ann;
    ann[QStringLiteral("caller_cwd")] = root;
    ann[QStringLiteral("op")]         = QStringLiteral("annotate");
    ann[QStringLiteral("id")]         = QStringLiteral("ANTS-0042");
    ann[QStringLiteral("note")]       = QStringLiteral("Healthy note.");
    const QJsonObject resp = rc.cmdRoadmapLogFlipForTest(ann).object();

    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << resp.value(QStringLiteral("error")).toString().toStdString();
    ASSERT_EQ(resp.value(QStringLiteral("write_path")).toString(),
              QStringLiteral("render"));
    EXPECT_FALSE(resp.contains(QStringLiteral("file_status")))
        << "a key present on every write restating from_status is unread";
}

// INV-8 — the store path honours return:"headline_only".
TEST(roadmap_log_annotate_batch, Inv8StorePathEmitsPostBullets) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = seedProject(guard, tmp);
    ASSERT_FALSE(root.isEmpty());
    ASSERT_TRUE(migrate(root));

    RemoteControl rc(nullptr);
    QJsonObject ann;
    ann[QStringLiteral("caller_cwd")] = root;
    ann[QStringLiteral("op")]         = QStringLiteral("annotate");
    ann[QStringLiteral("id")]         = QStringLiteral("ANTS-0042");
    ann[QStringLiteral("note")]       = QStringLiteral("Echoed note.");
    ann[QStringLiteral("return")]     = QStringLiteral("headline_only");
    const QJsonObject resp = rc.cmdRoadmapLogFlipForTest(ann).object();

    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << resp.value(QStringLiteral("error")).toString().toStdString();
    ASSERT_EQ(resp.value(QStringLiteral("write_path")).toString(),
              QStringLiteral("render"));
    const QJsonArray pb = resp.value(QStringLiteral("post_bullets")).toArray();
    ASSERT_EQ(pb.size(), 1);
    EXPECT_EQ(pb.at(0).toObject().value(QStringLiteral("id")).toString(),
              QStringLiteral("ANTS-0042"));
    EXPECT_EQ(pb.at(0).toObject().value(QStringLiteral("status")).toString(),
              QStringLiteral("planned"));
}

// INV-1 on the store path — annotate_batch writes N notes and no status.
TEST(roadmap_log_annotate_batch, Inv1StorePathBatchLeavesStatusAlone) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = seedProject(guard, tmp);
    ASSERT_FALSE(root.isEmpty());
    ASSERT_TRUE(migrate(root));

    RemoteControl rc(nullptr);
    QJsonArray locs;
    locs.append(loc(QStringLiteral("ANTS-0042"), QStringLiteral("Store note A.")));
    locs.append(loc(QStringLiteral("ANTS-0043"), QStringLiteral("Store note B.")));
    const QJsonObject resp = rc.cmdRoadmapLogFlipBatchForTest(
        batchReq(root, QStringLiteral("annotate_batch"), locs)).object();

    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << resp.value(QStringLiteral("error")).toString().toStdString();
    EXPECT_EQ(resp.value(QStringLiteral("op")).toString(),
              QStringLiteral("annotate_batch"));
    EXPECT_EQ(resp.value(QStringLiteral("write_path")).toString(),
              QStringLiteral("render"));
    EXPECT_FALSE(resp.contains(QStringLiteral("to_status")));

    const std::string md = readFile(roadmapPath(root)).toStdString();
    EXPECT_TRUE(contains(md, "Store note A."));
    EXPECT_TRUE(contains(md, "Store note B."));
    EXPECT_FALSE(contains(md, "\xE2\x9C\x85 [ANTS-00"))
        << "annotate_batch must not flip anything on the store path either";
}

// ── INV-9 (ANTS-5095) — an all-failed store batch refuses under its own op ──

TEST(roadmap_log_annotate_batch, Inv9StorePathAllFailedRefuses) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = seedProject(guard, tmp);
    ASSERT_FALSE(root.isEmpty());
    ASSERT_TRUE(migrate(root));
    // A bullet the FILE holds and the store does not: the file walk resolves
    // it, so the call reaches the store path, where the lookup fails. An id in
    // neither is refused by the markdown walk first and never tests this.
    {
        QByteArray md = readFile(roadmapPath(root));
        md += "- \xF0\x9F\x93\x8B [ANTS-0999] **Hand-added, never imported.**\n"
              "  Kind: chore.\n"
              "  Layman: One plain sentence.\n"
              "  Source: seed.\n";
        ASSERT_TRUE(writeFile(roadmapPath(root), md));
    }

    RemoteControl rc(nullptr);
    QJsonArray locs;
    locs.append(loc(QStringLiteral("ANTS-0999"), QStringLiteral("Note one.")));
    const QJsonObject resp = rc.cmdRoadmapLogFlipBatchForTest(
        batchReq(root, QStringLiteral("annotate_batch"), locs)).object();

    EXPECT_FALSE(resp.value(QStringLiteral("ok")).toBool())
        << "every locator failed and the store path still reported success: "
        << QJsonDocument(resp).toJson().toStdString();
    EXPECT_EQ(resp.value(QStringLiteral("op")).toString(),
              QStringLiteral("annotate_batch"))
        << "the store path labels every batch flip_batch";
    EXPECT_EQ(resp.value(QStringLiteral("skipped_count")).toInt(), 1);
    EXPECT_FALSE(resp.value(QStringLiteral("code")).toString().isEmpty());
}

// ── INV-10 — a concurrent edit is refused, not lost (ANTS-6729) ────────────

namespace {

QString storeBody(const QString &root, const QString &id) {
    auto store = openStore(RoadmapStore::Access::Bulk);
    if (!store) return QString();
    QString err;
    const auto pid = store->projectIdForRoot(root, &err);
    if (!pid) { ADD_FAILURE() << "no project: " << err.toStdString(); return QString(); }
    const auto pk = store->findItem(*pid, id, &err);
    if (!pk) { ADD_FAILURE() << "no item: " << err.toStdString(); return QString(); }
    const auto item = store->readItem(*pk, &err);
    if (!item) ADD_FAILURE() << "read: " << err.toStdString();
    return item ? item->body : QString();
}

}  // namespace

TEST(roadmap_log_annotate_batch, Inv10ConcurrentEditIsRefusedNotLost) {
    struct Leg {
        const char *name;
        std::function<QJsonObject(RemoteControl &, const QString &)> run;
    };
    const std::vector<Leg> legs{
        {"annotate", [](RemoteControl &rc, const QString &root) {
             QJsonObject r;
             r[QStringLiteral("caller_cwd")] = root;
             r[QStringLiteral("op")]   = QStringLiteral("annotate");
             r[QStringLiteral("id")]   = QStringLiteral("ANTS-0042");
             r[QStringLiteral("note")] = QStringLiteral("Mine.");
             return rc.cmdRoadmapLogFlipForTest(r).object();
         }},
        {"amend_body", [](RemoteControl &rc, const QString &root) {
             QJsonObject r;
             r[QStringLiteral("caller_cwd")] = root;
             r[QStringLiteral("op")]       = QStringLiteral("amend_body");
             r[QStringLiteral("id")]       = QStringLiteral("ANTS-0042");
             r[QStringLiteral("old_text")] = QStringLiteral("Seed line.");
             r[QStringLiteral("new_text")] = QStringLiteral("Mine.");
             return rc.cmdRoadmapLogAmendBodyForTest(r).object();
         }},
        {"set_body", [](RemoteControl &rc, const QString &root) {   // ANTS-7254
             QJsonObject r;
             r[QStringLiteral("caller_cwd")] = root;
             r[QStringLiteral("op")]       = QStringLiteral("set_body");
             r[QStringLiteral("id")]       = QStringLiteral("ANTS-0042");
             r[QStringLiteral("new_text")] = QStringLiteral("Mine.");
             return rc.cmdRoadmapLogSetBodyForTest(r).object();
         }},
        {"annotate_batch", [](RemoteControl &rc, const QString &root) {
             QJsonArray locs;
             locs.append(loc(QStringLiteral("ANTS-0042"), QStringLiteral("Mine.")));
             return rc.cmdRoadmapLogFlipBatchForTest(
                 batchReq(root, QStringLiteral("annotate_batch"), locs)).object();
         }},
    };
    for (const Leg &leg : legs) {
        SCOPED_TRACE(leg.name);
        ants_test::XdgGuard guard;
        QTemporaryDir tmp;
        ASSERT_TRUE(tmp.isValid());
        const QString root = seedProject(guard, tmp);
        ASSERT_FALSE(root.isEmpty());
        ASSERT_TRUE(migrate(root));

        RemoteControl rc(nullptr);
        // A body line for amend_body to replace; the seed holds only trailers.
        {
            QJsonObject seed;
            seed[QStringLiteral("caller_cwd")] = root;
            seed[QStringLiteral("op")]   = QStringLiteral("annotate");
            seed[QStringLiteral("id")]   = QStringLiteral("ANTS-0042");
            seed[QStringLiteral("note")] = QStringLiteral("Seed line.");
            ASSERT_TRUE(rc.cmdRoadmapLogFlipForTest(seed).object()
                            .value(QStringLiteral("ok")).toBool());
        }
        // The other session's annotate lands after this call's read and
        // before its write transaction. The hook clears itself first, so the
        // nested call does not re-enter it.
        RoadmapWrite::setBeforeBeginHookForTest([&rc, &root] {
            RoadmapWrite::setBeforeBeginHookForTest({});
            QJsonObject other;
            other[QStringLiteral("caller_cwd")] = root;
            other[QStringLiteral("op")]   = QStringLiteral("annotate");
            other[QStringLiteral("id")]   = QStringLiteral("ANTS-0042");
            other[QStringLiteral("note")] = QStringLiteral("Other session.");
            const QJsonObject r = rc.cmdRoadmapLogFlipForTest(other).object();
            EXPECT_TRUE(r.value(QStringLiteral("ok")).toBool())
                << QJsonDocument(r).toJson().toStdString();
        });
        const QJsonObject resp = leg.run(rc, root);
        RoadmapWrite::setBeforeBeginHookForTest({});

        const QString body = storeBody(root, QStringLiteral("ANTS-0042"));
        EXPECT_TRUE(body.contains(QStringLiteral("Other session.")))
            << "the other session's note was overwritten; body:\n"
            << body.toStdString();
        EXPECT_FALSE(resp.value(QStringLiteral("ok")).toBool())
            << QJsonDocument(resp).toJson().toStdString();
        EXPECT_EQ(resp.value(QStringLiteral("code")).toString(),
                  QStringLiteral("item_changed"));
    }
}

// ── INV-11 — a concurrent headline edit is refused, not lost (ANTS-7254) ───

TEST(roadmap_log_annotate_batch, Inv11ConcurrentHeadlineEditIsRefusedNotLost) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = seedProject(guard, tmp);
    ASSERT_FALSE(root.isEmpty());
    ASSERT_TRUE(migrate(root));
    RemoteControl rc(nullptr);
    const auto headlineReq = [&root](const QString &from, const QString &to) {
        QJsonObject r;
        r[QStringLiteral("caller_cwd")] = root;
        r[QStringLiteral("op")]       = QStringLiteral("amend_headline");
        r[QStringLiteral("id")]       = QStringLiteral("ANTS-0042");
        r[QStringLiteral("old_text")] = from;
        r[QStringLiteral("new_text")] = to;
        return r;
    };
    // The other session renames the item after this call read the headline.
    RoadmapWrite::setBeforeBeginHookForTest([&] {
        RoadmapWrite::setBeforeBeginHookForTest({});
        const QJsonObject r = rc.cmdRoadmapLogAmendHeadlineForTest(
            headlineReq(QStringLiteral("bullet"), QStringLiteral("item"))).object();
        EXPECT_TRUE(r.value(QStringLiteral("ok")).toBool())
            << QJsonDocument(r).toJson().toStdString();
    });
    const QJsonObject resp = rc.cmdRoadmapLogAmendHeadlineForTest(
        headlineReq(QStringLiteral("First"), QStringLiteral("Primary"))).object();
    RoadmapWrite::setBeforeBeginHookForTest({});

    auto store = openStore(RoadmapStore::Access::Bulk);
    ASSERT_TRUE(store);
    QString err;
    const auto pid = store->projectIdForRoot(root, &err);
    ASSERT_TRUE(pid) << err.toStdString();
    const auto pk = store->findItem(*pid, QStringLiteral("ANTS-0042"), &err);
    ASSERT_TRUE(pk) << err.toStdString();
    const auto item = store->readItem(*pk, &err);
    ASSERT_TRUE(item) << err.toStdString();
    EXPECT_EQ(item->headline, QStringLiteral("First item."))
        << "the other session's rename was overwritten: " << item->headline.toStdString();
    EXPECT_FALSE(resp.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(resp).toJson().toStdString();
    EXPECT_EQ(resp.value(QStringLiteral("code")).toString(), QStringLiteral("item_changed"));
}
