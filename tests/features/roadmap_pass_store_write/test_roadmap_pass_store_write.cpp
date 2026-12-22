// ANTS-5334 — writes on a store-served pass-headings roadmap go through the
// store. Contract: tests/features/roadmap_pass_store_write/spec.md
//
// Behavioural, through the roadmap_log verbs: each case migrates a small
// `#### Pass N.M` roadmap into a store at RoadmapStore::defaultPath() (redirected
// into the case's sandbox, as roadmap_write_half does), drives a `*ForTest`
// entry point, and re-opens the store to assert what landed.

#include "../../_support/xdg_guard.h"

#include "remotecontrol.h"
#include "roadmapclock.h"
#include "roadmapmigrate.h"
#include "roadmapmigrateload.h"
#include "roadmapmigrateverb.h"
#include "roadmapparse.h"
#include "roadmapstore.h"

#include <gtest/gtest.h>

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QString>
#include <QDate>
#include <QTemporaryDir>

#include <memory>

namespace {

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

// ANTS-5395 — RetroDB's shape: dated Status lines, `---` between passes.
const char *kDated =
    "# Demo — Roadmap\n"
    "\n"
    "## Phase 59\n"
    "\n"
    "#### Pass 59.41 Close the cache on shutdown.\n"
    "- **Status**: planned (2026-09-01). Lanes: cache, shutdown.\n"
    "The cache is flushed but never closed.\n"
    "\n"
    "---\n"
    "\n"
    "#### Pass 59.42 Log the close.\n"
    "- **Status**: planned (2026-09-01). Lanes: logging.\n"
    "\n"
    "---\n";

// ANTS-5404 — RetroDB's blocks (roadmap.md at 075f494, Passes 59.64, 59.72,
// 59.71), prose shortened, bullets and Status lines exact. A Resolution sits
// above Status; Source and Progress bullets follow it; the project writes
// `shipped (date)`, never `done`.
const char *kRetro =
    "# Demo — Roadmap\n"
    "\n"
    "## Phase 59\n"
    "\n"
    "#### Pass 59.64 MISSING DOCUMENT — the launcher subsystem has no spec (HIGH, M)\n"
    "- **Target**: a new `docs/specs/launcher.md`.\n"
    "- **Resolution** (2026-09-26, docs only, 60bdc74): the spec is accepted.\n"
    "- **Status**: shipped (2026-09-26). Lanes: launch, docs.\n"
    "- **Source**: review-code launch lane 2026-09-01.\n"
    "---\n"
    "\n"
    "#### Pass 59.72 A container-relative media value still resolves against the bundle (MEDIUM, S)\n"
    "- **Target**: `services/media_cleanup.py::_resolve_media_path`.\n"
    "- **Resolution** (2026-09-26, v3.23.13, 9ed9d45): fixed rather than deleted.\n"
    "- **Status**: shipped (2026-09-26). Lanes: media, packaging.\n"
    "- **Source**: in-session 2026-09-02.\n"
    "\n"
    "---\n"
    "\n"
    "#### Pass 59.71 ACTION REQUIRED — rotate the PSN NPSSO token (HIGH, S)\n"
    "- **Target**: the live PSN NPSSO credential.\n"
    "- **Status**: planned (2026-09-02). Lanes: security, packaging.\n"
    "- **Source**: in-session 2026-09-01 (`a5e0939`).\n"
    "- **Progress** (2026-09-26): the user chose to rotate the token.\n"
    "  Waiting on the user.\n"
    "\n"
    "---\n";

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

// NEVER default-construct RoadmapStore: defaultPath() resolves the developer's
// REAL store under XDG_DATA_HOME, which every case redirects first.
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

// Write the seed at <tmp>/proj and return its canonical root. With `migrate`,
// also load it into the sandboxed store (Bulk, closed before the verb runs).
QString seed(ants_test::XdgGuard &guard, const QTemporaryDir &tmp, bool migrate,
             qint64 *projectId = nullptr, const char *body = kSeed) {
    guard.setEnv("XDG_DATA_HOME",
                 QDir(tmp.path()).filePath(QStringLiteral("xdg")).toUtf8());
    const QString rawRoot = QDir(tmp.path()).filePath(QStringLiteral("proj"));
    if (!writeFile(rawRoot + QStringLiteral("/ROADMAP.md"), QByteArray(body)))
        return QString();
    QString root = QFileInfo(rawRoot).canonicalFilePath();
    if (!migrate) return root;

    auto store = openStore(RoadmapStore::Access::Bulk);
    if (!store) return QString();
    QString err;
    const auto disc = RoadmapMigrate::findRoadmaps(root, &err);
    if (!disc) { ADD_FAILURE() << "findRoadmaps: " << err.toStdString(); return QString(); }
    const auto plan =
        RoadmapMigrate::planFrom(*disc, QStringLiteral("Demo"), QStringLiteral("demo"));
    RoadmapMigrateLoad::Options opts;
    opts.changedAt   = QStringLiteral("2026-09-25T10:00:00Z");
    opts.projectRoot = root;
    const auto out = RoadmapMigrateLoad::load(*store, plan, opts);
    if (!out.ok) { ADD_FAILURE() << "migration load: " << out.error.toStdString(); return QString(); }
    if (projectId) *projectId = out.projectId;
    return root;
}

std::optional<RoadmapStore::ItemWrite> itemOf(const QString &id, qint64 projectId) {
    auto store = openStore(RoadmapStore::Access::Interactive);
    if (!store) return std::nullopt;
    QString err;
    const auto pk = store->findItem(projectId, id, &err);
    if (!pk) return std::nullopt;
    return store->readItem(*pk, &err);
}

QJsonObject req(const QString &root, const QString &op) {
    QJsonObject r;
    r[QStringLiteral("caller_cwd")] = root;
    r[QStringLiteral("op")]         = op;
    return r;
}

}  // namespace

// INV-1
TEST(RoadmapPassStoreWrite, Inv1FlipWritesThroughTheStore) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    const QString root = seed(guard, tmp, /*migrate=*/true, &projectId);
    ASSERT_FALSE(root.isEmpty());

    QJsonObject r = req(root, QStringLiteral("flip"));
    r[QStringLiteral("id")]        = QStringLiteral("PASS-43-5-B");
    r[QStringLiteral("to_status")] = QStringLiteral("shipped");
    QJsonObject resp;
    {
        RemoteControl rc(nullptr);
        resp = rc.cmdRoadmapLogFlipForTest(r).object();
    }
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(resp).toJson().toStdString();
    EXPECT_EQ(resp.value(QStringLiteral("format")).toString(), QStringLiteral("pass-headings"));

    const auto item = itemOf(QStringLiteral("PASS-43-5-B"), projectId);
    ASSERT_TRUE(item.has_value());
    EXPECT_EQ(item->status, QStringLiteral("shipped"))
        << "the flip did not reach the store";
    const QString file = QString::fromUtf8(readAll(root + QStringLiteral("/ROADMAP.md")));
    EXPECT_TRUE(file.contains(QStringLiteral(
        "#### Pass 43.5.B Follow-up: the same check on the reply path.\n- **Status**: done")))
        << file.toStdString();
}

// INV-2
TEST(RoadmapPassStoreWrite, Inv2DryRunPreviewsWithoutWriting) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    const QString root = seed(guard, tmp, true, &projectId);
    ASSERT_FALSE(root.isEmpty());
    const QByteArray before = readAll(root + QStringLiteral("/ROADMAP.md"));

    QJsonObject r = req(root, QStringLiteral("flip"));
    r[QStringLiteral("id")]        = QStringLiteral("PASS-43-5-B");
    r[QStringLiteral("to_status")] = QStringLiteral("shipped");
    r[QStringLiteral("dry_run")]   = true;
    QJsonObject resp;
    {
        RemoteControl rc(nullptr);
        resp = rc.cmdRoadmapLogFlipForTest(r).object();
    }
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(resp).toJson().toStdString();
    EXPECT_FALSE(resp.value(QStringLiteral("would_write")).toArray().isEmpty())
        << "a store-path preview names the file it would write";
    EXPECT_EQ(itemOf(QStringLiteral("PASS-43-5-B"), projectId).value().status,
              QStringLiteral("planned"));
    EXPECT_EQ(readAll(root + QStringLiteral("/ROADMAP.md")), before);
}

// INV-3
TEST(RoadmapPassStoreWrite, Inv3AnnotateAppendsToTheStoredBody) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    const QString root = seed(guard, tmp, true, &projectId);
    ASSERT_FALSE(root.isEmpty());

    QJsonObject r = req(root, QStringLiteral("annotate"));
    r[QStringLiteral("id")]   = QStringLiteral("PASS-44-1");
    r[QStringLiteral("note")] = QStringLiteral("Unblocked: the follow-up landed.");
    QJsonObject resp;
    {
        RemoteControl rc(nullptr);
        resp = rc.cmdRoadmapLogFlipForTest(r).object();
    }
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(resp).toJson().toStdString();
    const auto item = itemOf(QStringLiteral("PASS-44-1"), projectId);
    ASSERT_TRUE(item.has_value());
    EXPECT_TRUE(item->body.contains(QStringLiteral("Unblocked: the follow-up landed.")))
        << item->body.toStdString();
    EXPECT_EQ(item->status, QStringLiteral("in-progress"));
}

// INV-4
TEST(RoadmapPassStoreWrite, Inv4OpsWithNoStoreRouteRefuse) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    const QString root = seed(guard, tmp, true, &projectId);
    ASSERT_FALSE(root.isEmpty());
    const QByteArray before = readAll(root + QStringLiteral("/ROADMAP.md"));
    const QString bodyBefore = itemOf(QStringLiteral("PASS-44-1"), projectId).value().body;

    QJsonObject loc;
    loc[QStringLiteral("id")]   = QStringLiteral("PASS-43-5-B");
    loc[QStringLiteral("note")] = QStringLiteral("A batch note.");
    QJsonObject flipBatch = req(root, QStringLiteral("flip_batch"));
    flipBatch[QStringLiteral("to_status")] = QStringLiteral("shipped");
    flipBatch[QStringLiteral("locators")]  = QJsonArray{loc};
    QJsonObject annotateBatch = req(root, QStringLiteral("annotate_batch"));
    QJsonObject annotateLoc = loc;
    annotateLoc[QStringLiteral("id")] = QStringLiteral("PASS-44-1");
    annotateBatch[QStringLiteral("locators")] = QJsonArray{annotateLoc};

    // ANTS-5641 — append, append_batch and amend_body gained a store route;
    // the two batch status ops are what is left.
    RemoteControl rc(nullptr);
    const struct { const char *op; QJsonObject resp; } cases[] = {
        {"flip_batch",     rc.cmdRoadmapLogFlipBatchForTest(flipBatch).object()},
        {"annotate_batch", rc.cmdRoadmapLogFlipBatchForTest(annotateBatch).object()},
    };
    for (const auto &c : cases) {
        EXPECT_FALSE(c.resp.value(QStringLiteral("ok")).toBool()) << c.op;
        EXPECT_EQ(c.resp.value(QStringLiteral("code")).toString(),
                  QStringLiteral("unsupported_format"))
            << c.op << ": " << QJsonDocument(c.resp).toJson().toStdString();
        // ANTS-5396 — the refusal names the route that works.
        EXPECT_TRUE(c.resp.value(QStringLiteral("error")).toString()
                        .contains(QStringLiteral("roadmap_migrate")))
            << c.op << " refused without naming roadmap_migrate: "
            << QJsonDocument(c.resp).toJson().toStdString();
    }
    EXPECT_EQ(readAll(root + QStringLiteral("/ROADMAP.md")), before)
        << "a refused op wrote the file behind the store";
    EXPECT_EQ(itemOf(QStringLiteral("PASS-43-5-B"), projectId).value().status,
              QStringLiteral("planned"));
    EXPECT_EQ(itemOf(QStringLiteral("PASS-44-1"), projectId).value().body, bodyBefore);
}

// INV-16 (ANTS-5805) — a repeated flip or annotate must not recommend the batch
// op INV-4 refuses. RetroDB followed the hint and got unsupported_format. On a
// pass project the store does not serve, flip_batch writes the file, so the
// hint stays there.
TEST(RoadmapPassStoreWrite, Ants5805NoBatchHintWhereTheBatchOpRefuses) {
    const auto twice = [](const QString &root, const QString &op, const QString &id,
                          const QString &key, const QString &first,
                          const QString &second) {
        RemoteControl rc(nullptr);
        QJsonObject r = req(root, op);
        r[QStringLiteral("id")] = id;
        r[key] = first;
        const QJsonObject a = rc.cmdRoadmapLog(r).object();
        EXPECT_TRUE(a.value(QStringLiteral("ok")).toBool())
            << QJsonDocument(a).toJson().toStdString();
        r[key] = second;
        const QJsonObject b = rc.cmdRoadmapLog(r).object();
        EXPECT_TRUE(b.value(QStringLiteral("ok")).toBool())
            << QJsonDocument(b).toJson().toStdString();
        return b;
    };
    const QString toKey   = QStringLiteral("to_status");
    const QString noteKey = QStringLiteral("note");

    {
        ants_test::XdgGuard guard;
        QTemporaryDir tmp;
        ASSERT_TRUE(tmp.isValid());
        const QString root = seed(guard, tmp, /*migrate=*/true);
        ASSERT_FALSE(root.isEmpty());
        const QJsonObject flip = twice(root, QStringLiteral("flip"),
            QStringLiteral("PASS-43-5-B"), toKey,
            QStringLiteral("in-progress"), QStringLiteral("shipped"));
        EXPECT_TRUE(flip.value(QStringLiteral("batch_hint")).isUndefined())
            << "store-served flip recommends flip_batch, which refuses: "
            << QJsonDocument(flip).toJson().toStdString();
        const QJsonObject note = twice(root, QStringLiteral("annotate"),
            QStringLiteral("PASS-44-1"), noteKey,
            QStringLiteral("First note."), QStringLiteral("Second note."));
        EXPECT_TRUE(note.value(QStringLiteral("batch_hint")).isUndefined())
            << "store-served annotate recommends annotate_batch, which refuses: "
            << QJsonDocument(note).toJson().toStdString();
    }
    {
        ants_test::XdgGuard guard;
        QTemporaryDir tmp;
        ASSERT_TRUE(tmp.isValid());
        const QString root = seed(guard, tmp, /*migrate=*/false);
        ASSERT_FALSE(root.isEmpty());
        const QJsonObject flip = twice(root, QStringLiteral("flip"),
            QStringLiteral("PASS-43-5-B"), toKey,
            QStringLiteral("in-progress"), QStringLiteral("shipped"));
        const QJsonValue hint = flip.value(QStringLiteral("batch_hint"));
        ASSERT_TRUE(hint.isString())
            << "the file-served pass project lost its hint: "
            << QJsonDocument(flip).toJson().toStdString();
        EXPECT_TRUE(hint.toString().contains(QStringLiteral("flip_batch")));
    }
}

// INV-5 — boundary: holds before and after the fix.
TEST(RoadmapPassStoreWrite, Inv5UnmigratedPassProjectStillWritesTheFile) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = seed(guard, tmp, /*migrate=*/false);
    ASSERT_FALSE(root.isEmpty());

    QJsonObject r = req(root, QStringLiteral("flip"));
    r[QStringLiteral("id")]        = QStringLiteral("PASS-43-5-B");
    r[QStringLiteral("to_status")] = QStringLiteral("shipped");
    QJsonObject resp;
    {
        RemoteControl rc(nullptr);
        resp = rc.cmdRoadmapLogFlipForTest(r).object();
    }
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(resp).toJson().toStdString();
    EXPECT_EQ(resp.value(QStringLiteral("format")).toString(), QStringLiteral("pass-headings"));
    const QString file = QString::fromUtf8(readAll(root + QStringLiteral("/ROADMAP.md")));
    EXPECT_TRUE(file.contains(QStringLiteral(
        "#### Pass 43.5.B Follow-up: the same check on the reply path.\n- **Status**: done")))
        << file.toStdString();
}

// ANTS-5395 — RetroDB's shape: a dated Status line carrying Lanes mid-line,
// and a `---` closing each pass. A flip to shipped with a note must re-date
// the Status line, keep the rest of it, and keep the note inside the item.
TEST(RoadmapPassStoreWrite, Ants5395FlipRedatesAndKeepsTheNoteInside) {
    // A fixed date, so a run across midnight cannot split it.
    struct ClockGuard {
        ~ClockGuard() { RoadmapClock::setTodayForTest(QDate()); }
    } clockGuard;
    RoadmapClock::setTodayForTest(QDate(2026, 3, 1));
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    const QString root = seed(guard, tmp, /*migrate=*/true, &projectId, kDated);
    ASSERT_FALSE(root.isEmpty());

    QJsonObject flip = req(root, QStringLiteral("flip"));
    flip[QStringLiteral("id")]        = QStringLiteral("PASS-59-41");
    flip[QStringLiteral("to_status")] = QStringLiteral("shipped");
    flip[QStringLiteral("note")]      = QStringLiteral("Closed in the shutdown hook.");
    RemoteControl rc(nullptr);
    const QJsonObject resp = rc.cmdRoadmapLogFlipForTest(flip).object();
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(resp).toJson().toStdString();

    const auto item = itemOf(QStringLiteral("PASS-59-41"), projectId);
    ASSERT_TRUE(item.has_value());
    const QString today = QStringLiteral("2026-03-01");
    EXPECT_TRUE(item->body.contains(QStringLiteral("(%1). Lanes: cache, shutdown.")
                                        .arg(today)))
        << "the Status line kept its planning date or lost its Lanes:\n"
        << item->body.toStdString();
    const qsizetype noteAt = item->body.indexOf(QStringLiteral("Closed in the shutdown hook."));
    const qsizetype ruleAt = item->body.lastIndexOf(QStringLiteral("---"));
    ASSERT_GE(noteAt, 0) << item->body.toStdString();
    ASSERT_GE(ruleAt, 0) << "the separator is gone:\n" << item->body.toStdString();
    EXPECT_LT(noteAt, ruleAt) << "the note landed after the pass's separator:\n"
                              << item->body.toStdString();
    // The neighbouring pass is untouched.
    EXPECT_TRUE(itemOf(QStringLiteral("PASS-59-42"), projectId).value().body.contains(
        QStringLiteral("planned (2026-09-01)")));
}

// ANTS-5395 — the file path's annotate (an unmigrated project) keeps the note
// inside the pass too, above its `---`, by the same rule as the store route.
TEST(RoadmapPassStoreWrite, Ants5395FileAnnotateKeepsTheNoteInside) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = seed(guard, tmp, /*migrate=*/false, nullptr, kDated);
    ASSERT_FALSE(root.isEmpty());

    QJsonObject ann = req(root, QStringLiteral("annotate"));
    ann[QStringLiteral("id")]   = QStringLiteral("PASS-59-41");
    ann[QStringLiteral("note")] = QStringLiteral("A note for the first pass.");
    RemoteControl rc(nullptr);
    const QJsonObject resp = rc.cmdRoadmapLogFlipForTest(ann).object();
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(resp).toJson().toStdString();

    const QByteArray file = readAll(root + QStringLiteral("/ROADMAP.md"));
    const qsizetype noteAt = file.indexOf("A note for the first pass.");
    const qsizetype ruleAt = file.indexOf("---");
    ASSERT_GE(noteAt, 0) << file.toStdString();
    EXPECT_LT(noteAt, ruleAt) << "the note landed after the first pass's separator:\n"
                              << file.toStdString();
}

// ANTS-5404 — RetroDB's re-test of ANTS-5395: a shipping note is a Resolution
// bullet directly above the Status line, and the Status line keeps the word
// this roadmap uses (`shipped`), not the canonical `done`. The Progress bullet
// after the Status line is untouched.
TEST(RoadmapPassStoreWrite, Ants5404ShippingNoteIsAResolutionAboveStatus) {
    // A fixed date, so a run across midnight cannot split it.
    struct ClockGuard {
        ~ClockGuard() { RoadmapClock::setTodayForTest(QDate()); }
    } clockGuard;
    RoadmapClock::setTodayForTest(QDate(2026, 3, 1));
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    const QString root = seed(guard, tmp, /*migrate=*/true, &projectId, kRetro);
    ASSERT_FALSE(root.isEmpty());

    QJsonObject flip = req(root, QStringLiteral("flip"));
    flip[QStringLiteral("id")]        = QStringLiteral("PASS-59-71");
    flip[QStringLiteral("to_status")] = QStringLiteral("shipped");
    flip[QStringLiteral("note")]      = QStringLiteral("Token rotated.");
    RemoteControl rc(nullptr);
    const QJsonObject resp = rc.cmdRoadmapLogFlipForTest(flip).object();
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(resp).toJson().toStdString();

    const QString today = QStringLiteral("2026-03-01");
    const QString want = QStringLiteral(
        "- **Resolution** (%1): Token rotated.\n"
        "- **Status**: shipped (%1). Lanes: security, packaging.\n").arg(today);
    const auto item = itemOf(QStringLiteral("PASS-59-71"), projectId);
    ASSERT_TRUE(item.has_value());
    EXPECT_TRUE(item->body.contains(want)) << item->body.toStdString();
    EXPECT_TRUE(item->body.contains(QStringLiteral(
        "- **Progress** (2026-09-26): the user chose to rotate the token.\n"
        "  Waiting on the user.")))
        << "the Progress bullet after the Status line moved:\n"
        << item->body.toStdString();

    const QString file = QString::fromUtf8(readAll(root + QStringLiteral("/ROADMAP.md")));
    EXPECT_TRUE(file.contains(want)) << file.toStdString();
    EXPECT_FALSE(file.contains(QStringLiteral("**Status**: done")))
        << "the render wrote the canonical keyword over the project's own:\n"
        << file.toStdString();
}

// ANTS-5404 — an annotate note is a Progress bullet at the end of the item,
// above its `---`, not a bare line folded into the bullet before it.
TEST(RoadmapPassStoreWrite, Ants5404AnnotateNoteIsAProgressBullet) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    const QString root = seed(guard, tmp, /*migrate=*/true, &projectId, kRetro);
    ASSERT_FALSE(root.isEmpty());

    QJsonObject ann = req(root, QStringLiteral("annotate"));
    ann[QStringLiteral("id")]   = QStringLiteral("PASS-59-72");
    ann[QStringLiteral("note")] = QStringLiteral("Checked on a second library.");
    RemoteControl rc(nullptr);
    const QJsonObject resp = rc.cmdRoadmapLogFlipForTest(ann).object();
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(resp).toJson().toStdString();

    const QString today = QDate::currentDate().toString(Qt::ISODate);
    const auto item = itemOf(QStringLiteral("PASS-59-72"), projectId);
    ASSERT_TRUE(item.has_value());
    const QString want = QStringLiteral(
        "- **Source**: in-session 2026-09-02.\n"
        "- **Progress** (%1): Checked on a second library.").arg(today);
    EXPECT_TRUE(item->body.contains(want)) << item->body.toStdString();
    EXPECT_EQ(item->status, QStringLiteral("shipped"));
}

// ANTS-5404 — the file path's annotate writes the same bullet.
TEST(RoadmapPassStoreWrite, Ants5404FileAnnotateNoteIsABullet) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = seed(guard, tmp, /*migrate=*/false, nullptr, kRetro);
    ASSERT_FALSE(root.isEmpty());

    QJsonObject ann = req(root, QStringLiteral("annotate"));
    ann[QStringLiteral("id")]   = QStringLiteral("PASS-59-72");
    ann[QStringLiteral("note")] = QStringLiteral("Checked on a second library.");
    RemoteControl rc(nullptr);
    const QJsonObject resp = rc.cmdRoadmapLogFlipForTest(ann).object();
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(resp).toJson().toStdString();

    const QString today = QDate::currentDate().toString(Qt::ISODate);
    const QString file = QString::fromUtf8(readAll(root + QStringLiteral("/ROADMAP.md")));
    EXPECT_TRUE(file.contains(QStringLiteral(
        "- **Source**: in-session 2026-09-02.\n"
        "- **Progress** (%1): Checked on a second library.\n").arg(today)))
        << file.toStdString();
}

// ANTS-5407 — a pass block declares its lanes on the Status line
// (`- **Status**: shipped (date). Lanes: launch, docs.`). The import reads them
// into the lanes column, and the render does not write them a second time.
TEST(RoadmapPassStoreWrite, Ants5407StatusLineLanesReachTheStore) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    const QString root = seed(guard, tmp, /*migrate=*/true, &projectId, kRetro);
    ASSERT_FALSE(root.isEmpty());

    const auto shipped = itemOf(QStringLiteral("PASS-59-64"), projectId);
    ASSERT_TRUE(shipped.has_value());
    EXPECT_EQ(shipped->lanes, (QStringList{QStringLiteral("launch"), QStringLiteral("docs")}));
    const auto planned = itemOf(QStringLiteral("PASS-59-71"), projectId);
    ASSERT_TRUE(planned.has_value());
    EXPECT_EQ(planned->lanes,
              (QStringList{QStringLiteral("security"), QStringLiteral("packaging")}));

    // A write re-renders the file: the Lanes stay once, on the Status line.
    QJsonObject ann = req(root, QStringLiteral("annotate"));
    ann[QStringLiteral("id")]   = QStringLiteral("PASS-59-64");
    ann[QStringLiteral("note")] = QStringLiteral("Lanes check.");
    RemoteControl rc(nullptr);
    ASSERT_TRUE(rc.cmdRoadmapLogFlipForTest(ann).object()
                    .value(QStringLiteral("ok")).toBool());
    const QString file = QString::fromUtf8(readAll(root + QStringLiteral("/ROADMAP.md")));
    EXPECT_EQ(file.count(QStringLiteral("Lanes: launch, docs")), 1) << file.toStdString();
}

// ---------------------------------------------------------------------------
// ANTS-5641 — append, append_batch, amend_body, set_body and amend_headline
// write through the store on a store-served pass-headings roadmap.
// ---------------------------------------------------------------------------
namespace {

// RetroDB's section shape: `---` between passes, none after the section's last.
const char *kOpenEnd =
    "# Demo — Roadmap\n"
    "\n"
    "## Phase 59\n"
    "\n"
    "#### Pass 59.41 Close the cache on shutdown.\n"
    "- **Status**: planned (2026-09-01). Lanes: cache, shutdown.\n"
    "The cache is flushed but never closed.\n"
    "\n"
    "---\n"
    "\n"
    "#### Pass 59.42 Log the close.\n"
    "- **Status**: planned (2026-09-01). Lanes: logging.\n"
    "\n"
    "## Done index\n"
    "\n"
    "Nothing yet.\n";

// Re-import the rendered file into the same store. A store write that put the
// row a re-import would produce leaves nothing for it to change.
RoadmapMigrateLoad::Outcome reimport(const QString &root) {
    auto store = openStore(RoadmapStore::Access::Bulk);
    if (!store) return {};
    QString err;
    const auto disc = RoadmapMigrate::findRoadmaps(root, &err);
    if (!disc) { ADD_FAILURE() << "findRoadmaps: " << err.toStdString(); return {}; }
    const auto plan =
        RoadmapMigrate::planFrom(*disc, QStringLiteral("Demo"), QStringLiteral("demo"));
    RoadmapMigrateLoad::Options opts;
    opts.changedAt   = QStringLiteral("2026-10-10T10:00:00Z");
    opts.projectRoot = root;
    return RoadmapMigrateLoad::load(*store, plan, opts);
}

void expectReimportIsANoOp(const QString &root) {
    const auto out = reimport(root);
    ASSERT_TRUE(out.ok) << out.error.toStdString();
    EXPECT_EQ(out.itemsInserted, 0) << "the file holds an item the store did not";
    EXPECT_EQ(out.itemsUpdated, 0) << "a re-import would rewrite a field the write stored";
    EXPECT_EQ(out.itemsDeleted, 0);
}

QJsonObject passAppend(const QString &root, const QString &section,
                       const QString &pass, const QString &headline) {
    QJsonObject r = req(root, QStringLiteral("append"));
    r[QStringLiteral("section")]  = section;
    r[QStringLiteral("status")]   = QStringLiteral("planned");
    r[QStringLiteral("pass")]     = pass;
    r[QStringLiteral("headline")] = headline;
    r[QStringLiteral("body")]     = QStringLiteral("- **Target**: `a.py`.");
    return r;
}

}  // namespace

// INV-8
TEST(RoadmapPassStoreWrite, Ants5641AppendWritesThroughTheStore) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    const QString root = seed(guard, tmp, true, &projectId);
    ASSERT_FALSE(root.isEmpty());
    const QByteArray before = readAll(root + QStringLiteral("/ROADMAP.md"));

    QJsonObject r = passAppend(root, QStringLiteral("phase-5"), QStringLiteral("44.2"),
                               QStringLiteral("A new pass."));
    RemoteControl rc(nullptr);
    QJsonObject dry = r;
    dry[QStringLiteral("dry_run")] = true;
    const QJsonObject preview = rc.cmdRoadmapLogAppendForTest(dry).object();
    ASSERT_TRUE(preview.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(preview).toJson().toStdString();
    EXPECT_EQ(preview.value(QStringLiteral("would_be_id")).toString(),
              QStringLiteral("PASS-44-2"));
    EXPECT_FALSE(itemOf(QStringLiteral("PASS-44-2"), projectId).has_value());
    EXPECT_EQ(readAll(root + QStringLiteral("/ROADMAP.md")), before);

    const QJsonObject resp = rc.cmdRoadmapLogAppendForTest(r).object();
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(resp).toJson().toStdString();
    EXPECT_EQ(resp.value(QStringLiteral("id")).toString(), QStringLiteral("PASS-44-2"));
    EXPECT_EQ(resp.value(QStringLiteral("format")).toString(), QStringLiteral("pass-headings"));
    const auto item = itemOf(QStringLiteral("PASS-44-2"), projectId);
    ASSERT_TRUE(item.has_value()) << "the append did not reach the store";
    EXPECT_EQ(item->status, QStringLiteral("planned"));
    const QString file = QString::fromUtf8(readAll(root + QStringLiteral("/ROADMAP.md")));
    EXPECT_TRUE(file.contains(QStringLiteral(
        "#### Pass 44.2 A new pass.\n- **Status**: todo\n- **Target**: `a.py`.")))
        << file.toStdString();
    expectReimportIsANoOp(root);

    // One designator names one item.
    const QJsonObject again = rc.cmdRoadmapLogAppendForTest(r).object();
    EXPECT_EQ(again.value(QStringLiteral("code")).toString(), QStringLiteral("id_taken"))
        << QJsonDocument(again).toJson().toStdString();
}

// INV-9
TEST(RoadmapPassStoreWrite, Ants5641AppendMovesTheSeparatorOntoThePreviousPass) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    const QString root = seed(guard, tmp, true, &projectId, kOpenEnd);
    ASSERT_FALSE(root.isEmpty());

    RemoteControl rc(nullptr);
    const QJsonObject resp = rc.cmdRoadmapLogAppendForTest(
        passAppend(root, QStringLiteral("phase-59"), QStringLiteral("59.43"),
                   QStringLiteral("Test the close."))).object();
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(resp).toJson().toStdString();
    EXPECT_EQ(resp.value(QStringLiteral("separator_added_to")).toString(),
              QStringLiteral("PASS-59-42"));
    const QString file = QString::fromUtf8(readAll(root + QStringLiteral("/ROADMAP.md")));
    EXPECT_TRUE(file.contains(QStringLiteral(
        "Lanes: logging.\n\n---\n\n#### Pass 59.43 Test the close.")))
        << file.toStdString();
    EXPECT_FALSE(itemOf(QStringLiteral("PASS-59-43"), projectId).value().body
                     .contains(QStringLiteral("---")))
        << "the section's new last pass carries no separator";
    expectReimportIsANoOp(root);
}

// INV-10
TEST(RoadmapPassStoreWrite, Ants5641AppendBatchWritesThroughTheStore) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    const QString root = seed(guard, tmp, true, &projectId, kOpenEnd);
    ASSERT_FALSE(root.isEmpty());

    QJsonObject r = req(root, QStringLiteral("append_batch"));
    r[QStringLiteral("section")] = QStringLiteral("phase-59");
    QJsonArray bullets;
    for (const char *pass : {"59.43", "59.44", "59.41"}) {
        QJsonObject b;
        b[QStringLiteral("status")]   = QStringLiteral("planned");
        b[QStringLiteral("pass")]     = QString::fromLatin1(pass);
        b[QStringLiteral("headline")] = QStringLiteral("Batch pass %1.").arg(pass);
        bullets.append(b);
    }
    r[QStringLiteral("bullets")] = bullets;
    RemoteControl rc(nullptr);
    const QJsonObject resp = rc.cmdRoadmapLogAppendBatchForTest(r).object();
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(resp).toJson().toStdString();
    EXPECT_EQ(resp.value(QStringLiteral("applied_count")).toInt(), 2);
    EXPECT_EQ(resp.value(QStringLiteral("skipped_count")).toInt(), 1)
        << "59.41 already exists and is skipped, not duplicated";
    EXPECT_TRUE(itemOf(QStringLiteral("PASS-59-43"), projectId).has_value());
    EXPECT_TRUE(itemOf(QStringLiteral("PASS-59-44"), projectId).has_value());
    expectReimportIsANoOp(root);
}

// ANTS-6372 — the call-level status is the fallback for a bullet naming none;
// a bullet's own status still wins.
TEST(RoadmapPassStoreWrite, Ants6372CallLevelStatusIsTheBatchFallback) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    const QString root = seed(guard, tmp, true, &projectId, kOpenEnd);
    ASSERT_FALSE(root.isEmpty());

    QJsonObject r = req(root, QStringLiteral("append_batch"));
    r[QStringLiteral("section")] = QStringLiteral("phase-59");
    r[QStringLiteral("status")]  = QStringLiteral("planned");
    QJsonArray bullets;
    for (const char *pass : {"59.43", "59.44"}) {
        QJsonObject b;
        b[QStringLiteral("pass")]     = QString::fromLatin1(pass);
        b[QStringLiteral("headline")] = QStringLiteral("Batch pass %1.").arg(pass);
        bullets.append(b);
    }
    QJsonObject own = bullets.at(1).toObject();
    own[QStringLiteral("status")] = QStringLiteral("in-progress");
    bullets[1] = own;
    r[QStringLiteral("bullets")] = bullets;
    RemoteControl rc(nullptr);
    const QJsonObject resp = rc.cmdRoadmapLogAppendBatchForTest(r).object();
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(resp).toJson().toStdString();
    EXPECT_EQ(resp.value(QStringLiteral("applied_count")).toInt(), 2)
        << QJsonDocument(resp).toJson().toStdString();
    const auto a = itemOf(QStringLiteral("PASS-59-43"), projectId);
    const auto b = itemOf(QStringLiteral("PASS-59-44"), projectId);
    ASSERT_TRUE(a.has_value());
    ASSERT_TRUE(b.has_value());
    EXPECT_EQ(a->status, QStringLiteral("planned"));
    EXPECT_EQ(b->status, QStringLiteral("in-progress"));
}

// INV-11
TEST(RoadmapPassStoreWrite, Ants5641BodyAndHeadlineEditsWriteThroughTheStore) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    const QString root = seed(guard, tmp, true, &projectId);
    ASSERT_FALSE(root.isEmpty());
    RemoteControl rc(nullptr);

    QJsonObject amend = req(root, QStringLiteral("amend_body"));
    amend[QStringLiteral("id")]       = QStringLiteral("PASS-44-1");
    amend[QStringLiteral("old_text")] = QStringLiteral("Blocked on");
    amend[QStringLiteral("new_text")] = QStringLiteral("Was blocked on");
    const QJsonObject a = rc.cmdRoadmapLogAmendBodyForTest(amend).object();
    ASSERT_TRUE(a.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(a).toJson().toStdString();
    EXPECT_EQ(a.value(QStringLiteral("format")).toString(), QStringLiteral("pass-headings"));
    EXPECT_TRUE(itemOf(QStringLiteral("PASS-44-1"), projectId).value().body
                    .contains(QStringLiteral("Was blocked on the 43.5 follow-up.")));

    QJsonObject head = req(root, QStringLiteral("amend_headline"));
    head[QStringLiteral("id")]       = QStringLiteral("PASS-44-1");
    head[QStringLiteral("old_text")] = QStringLiteral("legacy");
    head[QStringLiteral("new_text")] = QStringLiteral("old");
    const QJsonObject h = rc.cmdRoadmapLogAmendHeadlineForTest(head).object();
    ASSERT_TRUE(h.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(h).toJson().toStdString();

    QJsonObject set = req(root, QStringLiteral("set_body"));
    set[QStringLiteral("id")]       = QStringLiteral("PASS-43-5-B");
    set[QStringLiteral("new_text")] =
        QStringLiteral("- **Status**: todo\n  Scoped to the reply path only.");
    const QJsonObject s = rc.cmdRoadmapLogSetBodyForTest(set).object();
    ASSERT_TRUE(s.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(s).toJson().toStdString();

    const QString file = QString::fromUtf8(readAll(root + QStringLiteral("/ROADMAP.md")));
    EXPECT_TRUE(file.contains(QStringLiteral(
        "#### Pass 44.1 Retire the old transport.\n- **Status**: in-progress\n"
        "  Was blocked on the 43.5 follow-up.")))
        << file.toStdString();
    EXPECT_TRUE(file.contains(QStringLiteral("  Scoped to the reply path only.")))
        << file.toStdString();
    expectReimportIsANoOp(root);
}

// INV-12
TEST(RoadmapPassStoreWrite, Ants5641BodyEditCannotMoveTheStatus) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    const QString root = seed(guard, tmp, true, &projectId);
    ASSERT_FALSE(root.isEmpty());
    const QByteArray before = readAll(root + QStringLiteral("/ROADMAP.md"));

    QJsonObject amend = req(root, QStringLiteral("amend_body"));
    amend[QStringLiteral("id")]       = QStringLiteral("PASS-44-1");
    amend[QStringLiteral("old_text")] = QStringLiteral("in-progress");
    amend[QStringLiteral("new_text")] = QStringLiteral("done");
    RemoteControl rc(nullptr);
    const QJsonObject a = rc.cmdRoadmapLogAmendBodyForTest(amend).object();
    EXPECT_EQ(a.value(QStringLiteral("code")).toString(), QStringLiteral("bad_args"))
        << QJsonDocument(a).toJson().toStdString();
    EXPECT_TRUE(a.value(QStringLiteral("error")).toString()
                    .contains(QStringLiteral("op:\"flip\"")));
    EXPECT_EQ(itemOf(QStringLiteral("PASS-44-1"), projectId).value().status,
              QStringLiteral("in-progress"));
    EXPECT_EQ(readAll(root + QStringLiteral("/ROADMAP.md")), before);
}

// INV-13 — the boundary: a pass project the store does not serve keeps the
// file writer for append and the refusal for amend_body.
TEST(RoadmapPassStoreWrite, Ants5641UnservedPassProjectKeepsTheFileRoutes) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = seed(guard, tmp, /*migrate=*/false);
    ASSERT_FALSE(root.isEmpty());
    RemoteControl rc(nullptr);

    const QJsonObject resp = rc.cmdRoadmapLogAppendForTest(
        passAppend(root, QStringLiteral("phase-5"), QStringLiteral("44.2"),
                   QStringLiteral("A new pass."))).object();
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(resp).toJson().toStdString();
    EXPECT_TRUE(resp.contains(QStringLiteral("bytes_written")))
        << "the file writer, not the store, served it";

    QJsonObject amend = req(root, QStringLiteral("amend_body"));
    amend[QStringLiteral("id")]       = QStringLiteral("PASS-44-1");
    amend[QStringLiteral("old_text")] = QStringLiteral("Blocked on");
    amend[QStringLiteral("new_text")] = QStringLiteral("Was blocked on");
    EXPECT_EQ(rc.cmdRoadmapLogAmendBodyForTest(amend).object()
                  .value(QStringLiteral("code")).toString(),
              QStringLiteral("unsupported_format"));
}

// ANTS-5677 / ANTS-5678 — RetroDB's Pass 59.90 shape: list items with a
// two-space hanging indent under each `- **Key**:` line.
namespace {
const char *kHanging =
    "# Demo — Roadmap\n"
    "\n"
    "## Phase 59\n"
    "\n"
    "#### Pass 59.90 CI cache and cancel settings (LOW, S)\n"
    "- **Target**: `.github/workflows/ci.yml`, the cache and concurrency keys.\n"
    "- **Plan**: one lever per commit. Split each cache into restore and save\n"
    "  steps with an always condition, then fix the concurrency key.\n"
    "- **Verify**: time a cold and a warm CI run before and after each commit and\n"
    "  record both; compare the warm times against the cold ones in the log.\n"
    "- **Status**: planned (2026-09-01). Lanes: ci.\n"
    "\n"
    "#### Pass 59.91 Pin the runner image (LOW, S)\n"
    "- **Status**: planned (2026-09-01). Lanes: ci.\n";
}  // namespace

// INV-14
TEST(RoadmapPassStoreWrite, Ants5677RewrapKeepsTheHangingIndent) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    const QString root = seed(guard, tmp, true, &projectId, kHanging);
    ASSERT_FALSE(root.isEmpty());
    RemoteControl rc(nullptr);

    QJsonObject amend = req(root, QStringLiteral("amend_body"));
    amend[QStringLiteral("id")]       = QStringLiteral("PASS-59-90");
    amend[QStringLiteral("old_text")] = QStringLiteral("each commit and record both;");
    amend[QStringLiteral("new_text")] =
        QStringLiteral("each commit, and record all four times;");
    const QJsonObject a = rc.cmdRoadmapLogAmendBodyForTest(amend).object();
    ASSERT_TRUE(a.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(a).toJson().toStdString();
    ASSERT_TRUE(a.value(QStringLiteral("rewrapped")).toBool())
        << "the case must exercise the rewrap: "
        << QJsonDocument(a).toJson().toStdString();

    const auto item = itemOf(QStringLiteral("PASS-59-90"), projectId);
    ASSERT_TRUE(item.has_value());
    for (const QString &line : item->body.split(QChar('\n'))) {
        if (line.trimmed().isEmpty()) continue;
        EXPECT_TRUE(line.startsWith(QStringLiteral("- ")) ||
                    line.startsWith(QStringLiteral("  ")))
            << "a continuation line lost its hanging indent: [" << line.toStdString()
            << "]\nbody:\n" << item->body.toStdString();
    }
    EXPECT_TRUE(item->body.contains(QStringLiteral("record all four times;")));
}

// INV-15
TEST(RoadmapPassStoreWrite, Ants5678IdFetchReturnsThePassBody) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = seed(guard, tmp, true, nullptr, kHanging);
    ASSERT_FALSE(root.isEmpty());
    RemoteControl rc(nullptr);

    QJsonObject q;
    q[QStringLiteral("caller_cwd")]   = root;
    q[QStringLiteral("id")]           = QStringLiteral("PASS-59-90");
    q[QStringLiteral("include_body")] = true;
    const QJsonObject r = rc.cmdRoadmapQueryForTest(q).object();
    ASSERT_TRUE(r.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(r).toJson().toStdString();
    const QJsonArray bullets = r.value(QStringLiteral("bullets")).toArray();
    ASSERT_EQ(bullets.size(), 1);
    const QString body =
        bullets.at(0).toObject().value(QStringLiteral("body")).toString();
    EXPECT_TRUE(body.startsWith(QStringLiteral("- **Target**:"))) << body.toStdString();
    EXPECT_TRUE(body.contains(QStringLiteral("  record both; compare the warm times")))
        << body.toStdString();
}

// ANTS-6387 — the pass-headings writers cap a note before the backtracking
// scrub, as the GFM path does (ANTS-1995).
TEST(RoadmapPassStoreWrite, Ants6387OversizeNoteIsRefusedBeforeTheScrub) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = seed(guard, tmp, false);
    ASSERT_FALSE(root.isEmpty());
    const QString huge(5000, QLatin1Char('x'));   // above kRcMaxNoteChars (4096)

    QJsonObject one = req(root, QStringLiteral("annotate"));
    one[QStringLiteral("id")]   = QStringLiteral("PASS-44-1");
    one[QStringLiteral("note")] = huge;
    QJsonObject batch = req(root, QStringLiteral("annotate_batch"));
    batch[QStringLiteral("locators")] = QJsonArray{
        QJsonObject{{QStringLiteral("id"), QStringLiteral("PASS-44-1")},
                    {QStringLiteral("note"), huge}}};
    QJsonObject r1, r2;
    {
        RemoteControl rc(nullptr);
        r1 = rc.cmdRoadmapLogFlipForTest(one).object();
        r2 = rc.cmdRoadmapLogFlipBatchForTest(batch).object();
    }
    EXPECT_EQ(r1.value(QStringLiteral("code")).toString(), QStringLiteral("too_large"))
        << QJsonDocument(r1).toJson().toStdString();
    const QJsonArray skipped = r2.value(QStringLiteral("skipped")).toArray();
    ASSERT_EQ(skipped.size(), 1) << QJsonDocument(r2).toJson().toStdString();
    EXPECT_EQ(skipped.at(0).toObject().value(QStringLiteral("code")).toString(),
              QStringLiteral("too_large"));
}

// ANTS-6391 — pass-headings writes say what the leaked-tool-XML scrub removed,
// as the GFM path does (note_scrubbed_params / body_scrubbed_params).
TEST(RoadmapPassStoreWrite, Ants6391ScrubReportIsReturned) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = seed(guard, tmp, false);
    ASSERT_FALSE(root.isEmpty());
    const QString leaky = QStringLiteral("Landed.<parameter name=\"lanes\">a</parameter>");
    const auto hasLanes = [](const QJsonObject &o, const char *key) {
        return o.value(QString::fromLatin1(key)).toArray()
                .contains(QJsonValue(QStringLiteral("lanes")));
    };

    QJsonObject one = req(root, QStringLiteral("annotate"));
    one[QStringLiteral("id")]   = QStringLiteral("PASS-44-1");
    one[QStringLiteral("note")] = leaky;
    QJsonObject batch = req(root, QStringLiteral("annotate_batch"));
    batch[QStringLiteral("locators")] = QJsonArray{
        QJsonObject{{QStringLiteral("id"), QStringLiteral("PASS-43-5")},
                    {QStringLiteral("note"), leaky}}};
    QJsonObject add = req(root, QStringLiteral("append"));
    add[QStringLiteral("section")]  = QStringLiteral("phase-5");
    add[QStringLiteral("pass")]     = QStringLiteral("44.2");
    add[QStringLiteral("status")]   = QStringLiteral("planned");
    add[QStringLiteral("headline")] = QStringLiteral("Drop the shim.");
    add[QStringLiteral("body")]     = leaky;
    QJsonObject r1, r2, r3;
    {
        RemoteControl rc(nullptr);
        r1 = rc.cmdRoadmapLogFlipForTest(one).object();
        r2 = rc.cmdRoadmapLogFlipBatchForTest(batch).object();
        r3 = rc.cmdRoadmapLogAppendForTest(add).object();
    }
    EXPECT_TRUE(hasLanes(r1, "note_scrubbed_params")) << QJsonDocument(r1).toJson().toStdString();
    const QJsonArray rows = r2.value(QStringLiteral("annotated")).toArray();
    ASSERT_EQ(rows.size(), 1) << QJsonDocument(r2).toJson().toStdString();
    EXPECT_TRUE(hasLanes(rows.at(0).toObject(), "note_scrubbed_params"))
        << QJsonDocument(r2).toJson().toStdString();
    EXPECT_TRUE(hasLanes(r3, "body_scrubbed_params")) << QJsonDocument(r3).toJson().toStdString();
}

// ANTS-6734 (L09-08) — a note that is nothing but leaked tool XML scrubs to
// empty, so annotate_batch skips it as noteless rather than writing an empty
// annotation.
TEST(RoadmapPassStoreWrite, Ants6734NoteEmptyAfterScrubIsSkipped) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = seed(guard, tmp, false);
    ASSERT_FALSE(root.isEmpty());
    QJsonObject batch = req(root, QStringLiteral("annotate_batch"));
    batch[QStringLiteral("locators")] = QJsonArray{
        QJsonObject{{QStringLiteral("id"), QStringLiteral("PASS-43-5")},
                    {QStringLiteral("note"),
                     QStringLiteral("<parameter name=\"lanes\">a</parameter>")}}};
    QJsonObject r;
    {
        RemoteControl rc(nullptr);
        r = rc.cmdRoadmapLogFlipBatchForTest(batch).object();
    }
    EXPECT_TRUE(r.value(QStringLiteral("annotated")).toArray().isEmpty())
        << QJsonDocument(r).toJson().toStdString();
    const QJsonArray skipped = r.value(QStringLiteral("skipped")).toArray();
    ASSERT_EQ(skipped.size(), 1) << QJsonDocument(r).toJson().toStdString();
    EXPECT_EQ(skipped.at(0).toObject().value(QStringLiteral("code")).toString(),
              QStringLiteral("missing_field"));
}

// ANTS-6734 (L09-12) — the file and store append paths place a pass's `---`
// by one rule: copy the section's own last block. Where it is bare (kOpenEnd),
// the rule goes between blocks; where it closes (kDated), so does the new one.
TEST(RoadmapPassStoreWrite, Ants6734FileAppendPutsTheRuleBetweenBlocks) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = seed(guard, tmp, false, nullptr, kOpenEnd);
    ASSERT_FALSE(root.isEmpty());
    RemoteControl rc(nullptr);
    const QJsonObject resp = rc.cmdRoadmapLogAppendForTest(
        passAppend(root, QStringLiteral("phase-59"), QStringLiteral("59.43"),
                   QStringLiteral("Test the close."))).object();
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(resp).toJson().toStdString();
    const QString file = QString::fromUtf8(readAll(root + QStringLiteral("/ROADMAP.md")));
    EXPECT_TRUE(file.contains(QStringLiteral(
        "Lanes: logging.\n\n---\n\n#### Pass 59.43 Test the close.")))
        << file.toStdString();
    EXPECT_TRUE(file.contains(QStringLiteral("`a.py`.\n\n## Done index")))
        << "the section's new last pass carries no separator: " << file.toStdString();
}

TEST(RoadmapPassStoreWrite, Ants6734StoreAppendClosesWhereTheSectionDoes) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    const QString root = seed(guard, tmp, true, &projectId, kDated);
    ASSERT_FALSE(root.isEmpty());
    RemoteControl rc(nullptr);
    const QJsonObject resp = rc.cmdRoadmapLogAppendForTest(
        passAppend(root, QStringLiteral("phase-59"), QStringLiteral("59.43"),
                   QStringLiteral("Test the close."))).object();
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(resp).toJson().toStdString();
    const auto item = itemOf(QStringLiteral("PASS-59-43"), projectId);
    ASSERT_TRUE(item.has_value());
    EXPECT_TRUE(item->body.trimmed().endsWith(QStringLiteral("---")))
        << item->body.toStdString();
    expectReimportIsANoOp(root);
}

// ANTS-7273 — one separator rule. A section whose last pass block closes
// with a longer dash rule is appended to the same way by both routes.
TEST(RoadmapPassStoreWrite, Ants7273LongRuleClosesTheSectionOnBothRoutes) {
    static const char *kLongRule =
        "# Demo — Roadmap\n"
        "\n"
        "## Phase 59\n"
        "\n"
        "#### Pass 59.41 Close the cache on shutdown.\n"
        "- **Status**: planned (2026-09-01). Lanes: cache, shutdown.\n"
        "\n"
        "---\n"
        "\n"
        "#### Pass 59.42 Log the close.\n"
        "- **Status**: planned (2026-09-01). Lanes: logging.\n"
        "\n"
        "-----\n"
        "\n"
        "## Phase 60\n"
        "\n"
        "#### Pass 60.1 Next.\n"
        "- **Status**: planned (2026-09-01). Lanes: cache.\n";
    auto appendOn = [](bool migrate) -> QString {
        ants_test::XdgGuard guard;
        QTemporaryDir tmp;
        if (!tmp.isValid()) return QStringLiteral("<no tmp>");
        const QString root = seed(guard, tmp, migrate, nullptr, kLongRule);
        if (root.isEmpty()) return QStringLiteral("<no seed>");
        RemoteControl rc(nullptr);
        const QJsonObject resp = rc.cmdRoadmapLogAppendForTest(
            passAppend(root, QStringLiteral("phase-59"), QStringLiteral("59.43"),
                       QStringLiteral("Test the close."))).object();
        if (!resp.value(QStringLiteral("ok")).toBool())
            return QString::fromUtf8(QJsonDocument(resp).toJson());
        const QString file = QString::fromUtf8(readAll(root + QStringLiteral("/ROADMAP.md")));
        const auto from = file.indexOf(QStringLiteral("#### Pass 59.42"));
        const auto to   = file.indexOf(QStringLiteral("## Phase 60"));
        return from < 0 || to < from ? file : file.mid(from, to - from);
    };
    const QString viaFile  = appendOn(false);
    const QString viaStore = appendOn(true);
    ASSERT_TRUE(viaFile.contains(QStringLiteral("#### Pass 59.43 Test the close."))) << viaFile.toStdString();
    EXPECT_EQ(viaFile, viaStore) << "file route:\n" << viaFile.toStdString()
                                 << "\nstore route:\n" << viaStore.toStdString();
}

// ANTS-6999 — INV-17. The stored note carries the day it was written; the
// same annotate retried the next day finds it and writes no second copy.
TEST(RoadmapPassStoreWrite, Ants6999NoteRetriedNextDayIsNotWrittenTwice) {
    struct ClockGuard {
        ~ClockGuard() { RoadmapClock::setTodayForTest(QDate()); }
    } clockGuard;
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    const QString root = seed(guard, tmp, /*migrate=*/true, &projectId, kRetro);
    ASSERT_FALSE(root.isEmpty());

    QJsonObject ann = req(root, QStringLiteral("annotate"));
    ann[QStringLiteral("id")]   = QStringLiteral("PASS-59-71");
    ann[QStringLiteral("note")] = QStringLiteral("Checked on a second library.");
    RemoteControl rc(nullptr);
    RoadmapClock::setTodayForTest(QDate(2026, 3, 1));
    const QJsonObject first = rc.cmdRoadmapLogFlipForTest(ann).object();
    ASSERT_TRUE(first.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(first).toJson().toStdString();
    RoadmapClock::setTodayForTest(QDate(2026, 3, 2));
    const QJsonObject retry = rc.cmdRoadmapLogFlipForTest(ann).object();
    ASSERT_TRUE(retry.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(retry).toJson().toStdString();
    EXPECT_TRUE(retry.value(QStringLiteral("note_already_present")).toBool())
        << QJsonDocument(retry).toJson().toStdString();

    const auto item = itemOf(QStringLiteral("PASS-59-71"), projectId);
    ASSERT_TRUE(item.has_value());
    EXPECT_EQ(item->body.count(QStringLiteral("Checked on a second library.")), 1)
        << item->body.toStdString();
    EXPECT_TRUE(item->body.contains(QStringLiteral(
        "- **Progress** (2026-03-01): Checked on a second library.")))
        << item->body.toStdString();
}

// INV-18 — ANTS-7264. planPassText() plans with no id format; a re-import
// (RoadmapMigrateVerb::run) plans with the project's declared one. The rows
// agree only because the pass-headings path never reads the format: this pins
// that, so a parser change that starts reading it fails here, not in a store.
namespace {
QString describe(const RoadmapMigrate::PlannedItem &it) {
    QStringList links;
    for (auto l = it.links.cbegin(); l != it.links.cend(); ++l)
        links << l.key() + QLatin1Char('=') + l.value().join(QLatin1Char(','));
    return QStringList{
        it.id, it.idOrigin, it.status, it.headline, it.kind, it.source, it.layman,
        it.body, it.lanes.join(QLatin1Char(',')), it.evidence.join(QLatin1Char(',')),
        it.sectionSlug, QString::number(it.position),
        QString::fromUtf8(QJsonDocument(it.extras).toJson(QJsonDocument::Compact)),
        links.join(QLatin1Char(';')),
        QString::fromUtf8(QJsonDocument(it.provenance).toJson(QJsonDocument::Compact)),
        QString::number(it.idAllocationOwed), QString::number(it.idInferred),
        QString::number(it.closed), QString::number(it.firstLine),
        QString::number(it.lastLine)}.join(QLatin1Char('|'));
}
}  // namespace

TEST(RoadmapPassStoreWrite, Ants7264PassPlanMatchesAPlanUnderTheDeclaredFormat) {
    RoadmapParse::IdFormat fmt;
    fmt.prefix  = QStringLiteral("PASS");
    fmt.pattern = QStringLiteral("PASS-[0-9]+(?:-[0-9]+)*(?:-[A-Z])?");
    const QString path = QStringLiteral("/nonexistent/ROADMAP.md");
    for (const char *body : {kSeed, kDated, kRetro}) {
        const QString md = QString::fromUtf8(body);
        const auto preview = RoadmapMigrateVerb::planPassText(path, md);

        RoadmapMigrate::Source src;
        src.path     = path;
        src.markdown = md;
        src.format   = QStringLiteral("pass-headings");
        RoadmapMigrate::Discovery disc;
        disc.sources.append(src);
        const auto declared = RoadmapMigrate::planFrom(disc, QString(), QString(), fmt);

        ASSERT_FALSE(preview.items.isEmpty()) << body;
        ASSERT_EQ(preview.items.size(), declared.items.size()) << body;
        for (int i = 0; i < preview.items.size(); ++i)
            EXPECT_EQ(describe(preview.items.at(i)).toStdString(),
                      describe(declared.items.at(i)).toStdString());
        EXPECT_EQ(preview.notes.size(), declared.notes.size()) << body;
    }
}
