// Feature-conformance test for ANTS-3809 — the write half. Contract:
// tests/features/roadmap_write_half/spec.md
//
// Behavioural, through the roadmap_log verbs themselves: every case migrates a
// small markdown fixture into a store at RoadmapStore::defaultPath() (redirected
// into the case's sandbox), drives a `*ForTest` entry point, and then re-opens
// the store to assert what actually landed. Migrating rather than hand-building
// matters — a hand-built store can hold rows the loader never writes, and an
// invariant asserted against one is asserted against a state the product cannot
// reach.

#include "../../_support/expect.h"
#include "../../_support/srcgrep.h"
#include "../../_support/xdg_guard.h"

#include "mcpprojection.h"
#include "remotecontrol.h"
#include "roadmapclock.h"
#include "roadmapmigrate.h"
#include "roadmapmigrateload.h"
#include "roadmapparse.h"
#include "roadmaprender.h"
#include "roadmapstore.h"
#include "roadmapwrite.h"

#include <gtest/gtest.h>

#include <QByteArray>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileDevice>
#include <QFileInfo>
#include <QHash>
#include <QStandardPaths>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QScopeGuard>
#include <QString>
#include <QStringLiteral>
#include <QTemporaryDir>

#include <algorithm>
#include <memory>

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

// NEVER default-construct RoadmapStore: defaultPath() resolves the developer's
// REAL store under XDG_DATA_HOME. Every case redirects XDG_DATA_HOME first, and
// `Access` is the THIRD parameter, after the history cap.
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

// ~1.2 KiB of intro prose, so the file clears kRoadmapMinParseableSize (1024 B)
// — below it the flip paths will not trust an ants-v1 walk and refuse
// unrecognised_format before any locator is tried.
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

// The highest-id fixture the cases share: one open item at DEMO-0007 (so the
// corpus floor has something to prove), one shipped item, and a Bundles section
// carrying a GFM table for INV-8.
//
// `withGateOffender` adds a THIRD item that trips the render's INV-5 gate — a
// public OPEN item with no `Layman:`. It has to be a different item from the one
// INV-1 then flips: the gate reads the state the write produced, so flipping the
// offender itself to `shipped` would clear the very condition under test.
// ANTS-4434 widened `withGateOffender` from a bool to a COUNT. One offender and
// two are different states, not degrees of the same one: at one, a single-item
// repair is the last outstanding and commits; at two, each single repair is
// refused by the other and rolls back, so the project cannot be repaired one
// item at a time at all. A bool cannot express the second.
QByteArray fixture(int gateOffenders = 0) {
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
        "  Layman: A thing.\n"
        "  Kind: implement.\n"
        "  Source: seed.\n"
        "\n"
        "- \xE2\x9C\x85 [DEMO-0003] **A shipped item.**\n"
        "  Layman: Another thing.\n"
        "  Kind: fix.\n"
        "  Source: seed.\n"
        "\n";
    if (gateOffenders >= 1)
        b += "- \xF0\x9F\x93\x8B [DEMO-0005] **An open item with no Layman line.**\n"
             "  Kind: chore.\n"
             "  Source: seed.\n"
             "\n";
    if (gateOffenders >= 2)
        b += "- \xF0\x9F\x93\x8B [DEMO-0006] **A second open item with no Layman line.**\n"
             "  Kind: chore.\n"
             "  Source: seed.\n"
             "\n";
    b +=
         "## Bundles\n"
         "\n"
         "| Bundle | Status |\n"
         "|---|---|\n"
         "| one | open |\n";
    return b;
}

// Redirect XDG_DATA_HOME into the sandbox, write the fixture, and migrate it —
// findRoadmaps → planFrom → load, the migration as a consumer runs it. Bulk,
// because RoadmapMigrateLoad::load() refuses an Interactive connection
// (ANTS-3765 INV-12); closed before the verb under test runs.
QString seedMigrated(ants_test::XdgGuard &guard, const QTemporaryDir &tmp,
                     const QByteArray &markdown, qint64 *projectId) {
    guard.setEnv("XDG_DATA_HOME",
                 QDir(tmp.path()).filePath(QStringLiteral("xdg")).toUtf8());

    const QString rawRoot = QDir(tmp.path()).filePath(QStringLiteral("proj"));
    if (!writeFile(rawRoot + QStringLiteral("/ROADMAP.md"), markdown))
        return QString();
    // The store keys a project on its CANONICAL root (ANTS-3756 INV-8), and
    // /tmp is a symlink on some hosts.
    QString root = QFileInfo(rawRoot).canonicalFilePath();

    auto store = openStore(RoadmapStore::Access::Bulk);
    if (!store) return QString();
    QString err;
    const auto disc = RoadmapMigrate::findRoadmaps(root, &err);
    if (!disc) {
        ADD_FAILURE() << "findRoadmaps: " << err.toStdString();
        return QString();
    }
    const auto plan =
        RoadmapMigrate::planFrom(*disc, QStringLiteral("Demo"), QStringLiteral("demo"));
    RoadmapMigrateLoad::Options opts;
    opts.changedAt   = QStringLiteral("2026-08-05T10:00:00Z");
    opts.projectRoot = root;
    const auto out = RoadmapMigrateLoad::load(*store, plan, opts);
    if (!out.ok) {
        ADD_FAILURE() << "migration load: " << out.error.toStdString();
        return QString();
    }
    *projectId = out.projectId;
    return root;
}

QJsonObject appendReq(const QString &root, const QString &headline) {
    QJsonObject req;
    req[QStringLiteral("caller_cwd")] = root;
    req[QStringLiteral("op")]         = QStringLiteral("append");
    req[QStringLiteral("section")]    = QStringLiteral("work");
    req[QStringLiteral("status")]     = QStringLiteral("planned");
    req[QStringLiteral("headline")]   = headline;
    req[QStringLiteral("kind")]       = QStringLiteral("implement");
    req[QStringLiteral("source")]     = QStringLiteral("test");
    req[QStringLiteral("layman")]     = QStringLiteral("A new thing.");
    return req;
}

QString statusOf(const QString &id, qint64 projectId) {
    auto store = openStore(RoadmapStore::Access::Interactive);
    if (!store) return QString();
    QString err;
    const auto pk = store->findItem(projectId, id, &err);
    if (!pk) return QString();
    const auto item = store->readItem(*pk, &err);
    return item ? item->status : QString();
}

// ANTS-4434 — the gate reads the `layman` COLUMN, so the column is what a
// repair has to be asserted against. Asserting on the rendered file instead
// would pass on a body that merely contains the text without the trailer having
// been parsed into the column the gate consults.
QString laymanOf(const QString &id, qint64 projectId) {
    auto store = openStore(RoadmapStore::Access::Interactive);
    if (!store) return QString();
    QString err;
    const auto pk = store->findItem(projectId, id, &err);
    if (!pk) return QString();
    const auto item = store->readItem(*pk, &err);
    return item ? item->layman : QString();
}

}  // namespace

// ---------------------------------------------------------------- INV-1 -----

// A failed render leaves the store as it was. The reachable failure is the
// render's own gate, and since ANTS-4628 that means the write's OWN offender:
// the flip below targets DEMO-0005, which is open and carries no Layman line,
// so touching it puts it in the gate's scope and the write is refused. The
// store must not keep the status change made behind that refusal.
//
// It targeted the BLAMELESS DEMO-0007 until 2026-08-24, when the gate was
// per project and an unrelated offender was enough to refuse any write. That
// is no longer a failure at all — Ants4628UntouchedDebtDoesNotBlockAWrite
// below now asserts it SUCCEEDS — so INV-1 needed a failure it can still
// reach. Flipping to in-progress and not to shipped is load-bearing: shipped
// is closed, closed items are never gated, and the write would pass for the
// wrong reason.
TEST(RoadmapWriteHalf, Inv1RenderFailureRollsBack) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    const QString root =
        seedMigrated(guard, tmp, fixture(/*gateOffenders=*/1), &projectId);
    ASSERT_FALSE(root.isEmpty());

    QJsonObject resp;
    {
        RemoteControl rc(nullptr);
        QJsonObject req;
        req[QStringLiteral("caller_cwd")] = root;
        req[QStringLiteral("op")]         = QStringLiteral("flip");
        req[QStringLiteral("to_status")]  = QStringLiteral("in-progress");
        req[QStringLiteral("id")]         = QStringLiteral("DEMO-0005");
        resp = rc.cmdRoadmapLogFlipForTest(req).object();
    }

    EXPECT_FALSE(resp.value(QStringLiteral("ok")).toBool());
    EXPECT_EQ(resp.value(QStringLiteral("code")).toString(),
              QStringLiteral("render_gate_unmet"));
    // The refusal names the offender, which since ANTS-4628 is an item this
    // write touched — so it is always one the caller can act on.
    const QJsonArray gateFailures =
        resp.value(QStringLiteral("gate_failures")).toArray();
    ASSERT_EQ(gateFailures.size(), 1);
    EXPECT_EQ(gateFailures.at(0).toString(), QStringLiteral("DEMO-0005"));

    EXPECT_EQ(statusOf(QStringLiteral("DEMO-0005"), projectId),
              QStringLiteral("planned"))
        << "a store write must not survive the render that refused it";
}

// ------------------------------------------------------------- ANTS-4593 -----

// A dry run runs `mutate` inside the transaction and rolls it back (ANTS-4548),
// so the caller's candidate row IS in the store when the gate evaluates. Its id
// was then reported in `gate_failures` beside genuine offenders — and it exists
// nowhere afterwards, so a caller greps for it, finds nothing, and cannot tell
// a bad input from a diverged store.
//
// The two need different actions: fix the call, versus go and repair the
// roadmap. They are now different keys.
TEST(RoadmapWriteHalf, Ants4593PreviewOwnIdIsNotAGateFailure) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    // No pre-existing offenders: the ONLY thing the gate can catch is the row
    // this call proposes, which is the case that must not read as project debt.
    const QString root =
        seedMigrated(guard, tmp, fixture(/*gateOffenders=*/0), &projectId);
    ASSERT_FALSE(root.isEmpty());

    QJsonObject resp;
    {
        RemoteControl rc(nullptr);
        QJsonObject req;
        req[QStringLiteral("caller_cwd")] = root;
        req[QStringLiteral("op")]         = QStringLiteral("append");
        req[QStringLiteral("section")]    = QStringLiteral("work");
        req[QStringLiteral("status")]     = QStringLiteral("planned");
        req[QStringLiteral("kind")]       = QStringLiteral("chore");
        req[QStringLiteral("source")]     = QStringLiteral("test");
        req[QStringLiteral("headline")]   =
            QStringLiteral("A bullet with no Layman line.");
        req[QStringLiteral("dry_run")]    = true;      // the whole point
        resp = rc.cmdRoadmapLogAppendForTest(req).object();
    }

    EXPECT_FALSE(resp.value(QStringLiteral("ok")).toBool());
    EXPECT_EQ(resp.value(QStringLiteral("code")).toString(),
              QStringLiteral("render_gate_unmet"));

    // The preview's own candidate is reported apart from real offenders...
    const QJsonArray own =
        resp.value(QStringLiteral("request_gate_failures")).toArray();
    ASSERT_EQ(own.size(), 1)
        << "the row this call proposes must be named, and named separately";

    // ...and gate_failures, which elsewhere names ids that really exist, is
    // empty. This is the assertion that fails against the pre-fix tree.
    EXPECT_TRUE(resp.value(QStringLiteral("gate_failures")).toArray().isEmpty())
        << "a rolled-back candidate id must never appear in gate_failures";

    // The message must not send the caller looking for that id in the roadmap.
    const QString err = resp.value(QStringLiteral("error")).toString();
    EXPECT_NE(err.indexOf(QStringLiteral("this call would append")), -1)
        << "when the only offender is the proposed row, the refusal is about "
           "the arguments, not about the roadmap: " << err.toStdString();

    // And nothing was written — the id is genuinely rolled back.
    EXPECT_TRUE(statusOf(own.at(0).toString(), projectId).isEmpty())
        << "the candidate row must not survive the preview that named it";
}

// ------------------------------------------------------------- ANTS-4591 -----

// ANTS-4556 gave the FILE-backed bad_section refusal ranked `candidates[]` +
// `sections_total`. This arm — the one every migrated project takes — kept a
// bare message, so the discoverability feature reached the path almost nobody
// runs. Same shape ANTS-4634 had to repair for `would_be_id`.
TEST(RoadmapWriteHalf, Ants4591StoreSectionRefusalRanksCandidates) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    const QString root =
        seedMigrated(guard, tmp, fixture(/*gateOffenders=*/0), &projectId);
    ASSERT_FALSE(root.isEmpty());

    QJsonObject resp;
    {
        RemoteControl rc(nullptr);
        QJsonObject req;
        req[QStringLiteral("caller_cwd")] = root;
        req[QStringLiteral("op")]         = QStringLiteral("append");
        // A near-miss of the fixture's real "work" heading, so the ranker has
        // something to find. A slug sharing no characters would prove nothing.
        req[QStringLiteral("section")]    = QStringLiteral("wrok");
        req[QStringLiteral("status")]     = QStringLiteral("planned");
        req[QStringLiteral("kind")]       = QStringLiteral("chore");
        req[QStringLiteral("source")]     = QStringLiteral("test");
        req[QStringLiteral("layman")]     = QStringLiteral("A summary.");
        req[QStringLiteral("headline")]   = QStringLiteral("A bullet.");
        resp = rc.cmdRoadmapLogAppendForTest(req).object();
    }

    EXPECT_FALSE(resp.value(QStringLiteral("ok")).toBool());
    EXPECT_EQ(resp.value(QStringLiteral("code")).toString(),
              QStringLiteral("section_not_found"));
    // sections_total is what tells a caller whether an empty candidates list
    // means "no near miss" or "no sections at all".
    EXPECT_GT(resp.value(QStringLiteral("sections_total")).toInt(), 0);
    const QJsonArray cands =
        resp.value(QStringLiteral("candidates")).toArray();
    ASSERT_FALSE(cands.isEmpty())
        << "a near-miss slug must be offered, or the caller's only route is a "
           "full section_index round-trip";
    QStringList got;
    for (const auto &v : cands) got << v.toString();
    EXPECT_TRUE(got.contains(QStringLiteral("work")))
        << "ranker did not surface the obvious near miss: "
        << got.join(QStringLiteral(",")).toStdString();
}

// ------------------------------------------------------------- ANTS-4628 -----

// The inversion of ANTS-4434's deadlock, and the case that proves the gate's
// scope really is the items a write touched.
//
// Under whole-project scoping a single repair could not land while any other
// offender remained: the fix applied inside the transaction, the gate then
// refused on the rest, and the rollback took the good repair with it. Measured
// on the live store 2026-08-23 — MAME_Curator had exactly two offenders and
// annotating either came back render_gate_unmet naming only the OTHER.
//
// With the scope narrowed, repairing one offender touches only that item, so
// the gate sees no in-scope offender and it commits. Both halves are asserted:
// the repair lands, AND the other offender is still uncured afterwards — which
// is what proves it was ignored rather than silently fixed.
TEST(RoadmapWriteHalf, Ants4628SingleItemRepairNowCommits) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    const QString root =
        seedMigrated(guard, tmp, fixture(/*gateOffenders=*/2), &projectId);
    ASSERT_FALSE(root.isEmpty());

    // A note declares the trailer key when `Layman:` is first on its own
    // line — whichever line that is; mid-line it would be prose, and the
    // column would stay empty.
    const QString repair = QStringLiteral("Layman: A plain-language summary.");

    const auto repairOne = [&](const QString &id) {
        RemoteControl rc(nullptr);
        QJsonObject req;
        req[QStringLiteral("caller_cwd")] = root;
        req[QStringLiteral("op")]         = QStringLiteral("annotate");
        req[QStringLiteral("id")]         = id;
        req[QStringLiteral("note")]       = repair;
        return rc.cmdRoadmapLogFlipForTest(req).object();
    };

    // Repair ONE of the two. It touches only DEMO-0005, so only DEMO-0005 is
    // judged, and the repair inside the transaction leaves nothing in scope to
    // refuse. Before ANTS-4628 this was refused by DEMO-0006 and rolled back.
    {
        const QJsonObject resp = repairOne(QStringLiteral("DEMO-0005"));
        EXPECT_TRUE(resp.value(QStringLiteral("ok")).toBool())
            << "a single repair must commit now that the gate judges only what "
               "the write touched; got code "
            << resp.value(QStringLiteral("code")).toString().toStdString();
        EXPECT_FALSE(laymanOf(QStringLiteral("DEMO-0005"), projectId).isEmpty())
            << "the repair must have survived the commit";
    }

    // The OTHER offender is untouched and still uncured. This is the half that
    // makes the case meaningful: it proves DEMO-0006 was left out of the gate's
    // scope, rather than the render having quietly cured or dropped it.
    EXPECT_TRUE(laymanOf(QStringLiteral("DEMO-0006"), projectId).isEmpty())
        << "an untouched offender must be neither judged nor modified";
    EXPECT_EQ(statusOf(QStringLiteral("DEMO-0006"), projectId),
              QStringLiteral("planned"));

    // And the batch route still works — it is no longer the only escape, but it
    // is still how N items are repaired in one call.
    {
        const QJsonObject resp = repairOne(QStringLiteral("DEMO-0006"));
        EXPECT_TRUE(resp.value(QStringLiteral("ok")).toBool());
        EXPECT_FALSE(laymanOf(QStringLiteral("DEMO-0006"), projectId).isEmpty());
    }

    // Both together via flip_batch: still passes, still commits.
    QJsonObject batch;
    {
        RemoteControl rc(nullptr);
        QJsonObject req;
        req[QStringLiteral("caller_cwd")] = root;
        req[QStringLiteral("op")]         = QStringLiteral("flip_batch");
        // The status they already hold — flip_batch is the only op taking N
        // locators with per-locator notes, so a same-status flip is how a batch
        // annotate is expressed. Flipping them to something else would clear
        // `isOpen` and pass the gate for the wrong reason.
        req[QStringLiteral("to_status")] = QStringLiteral("planned");
        QJsonArray locators;
        for (const QString &id : {QStringLiteral("DEMO-0005"),
                                  QStringLiteral("DEMO-0006")}) {
            QJsonObject loc;
            loc[QStringLiteral("id")]   = id;
            loc[QStringLiteral("note")] = repair;
            locators.append(loc);
        }
        req[QStringLiteral("locators")] = locators;
        batch = rc.cmdRoadmapLogFlipBatchForTest(req).object();
    }

    EXPECT_TRUE(batch.value(QStringLiteral("ok")).toBool())
        << "one batch repairing every offender must pass the gate; got code "
        << batch.value(QStringLiteral("code")).toString().toStdString();
    EXPECT_TRUE(batch.value(QStringLiteral("skipped")).toArray().isEmpty());

    for (const QString &id : {QStringLiteral("DEMO-0005"),
                              QStringLiteral("DEMO-0006")}) {
        EXPECT_FALSE(laymanOf(id, projectId).isEmpty())
            << id.toStdString() << " must carry a layman value after the batch";
        EXPECT_EQ(statusOf(id, projectId), QStringLiteral("planned"))
            << "the same-status flip must leave the item open, so the gate was "
               "satisfied by the repair rather than by the item closing";
    }
}

// ANTS-4628 — the case the whole change exists for: an untouched offender does
// not block an unrelated write. This is the exact scenario
// `Inv1RenderFailureRollsBack` asserted the OPPOSITE of until 2026-08-24, so
// the pair of them is the before/after of the decision.
TEST(RoadmapWriteHalf, Ants4628UntouchedDebtDoesNotBlockAWrite) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    const QString root =
        seedMigrated(guard, tmp, fixture(/*gateOffenders=*/1), &projectId);
    ASSERT_FALSE(root.isEmpty());

    // DEMO-0007 is blameless — open, and carrying its Layman line. DEMO-0005 is
    // an offender and is NOT touched by this flip.
    QJsonObject resp;
    {
        RemoteControl rc(nullptr);
        QJsonObject req;
        req[QStringLiteral("caller_cwd")] = root;
        req[QStringLiteral("op")]         = QStringLiteral("flip");
        req[QStringLiteral("to_status")]  = QStringLiteral("shipped");
        req[QStringLiteral("id")]         = QStringLiteral("DEMO-0007");
        resp = rc.cmdRoadmapLogFlipForTest(req).object();
    }

    EXPECT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << "an untouched offender must not refuse this write; got code "
        << resp.value(QStringLiteral("code")).toString().toStdString();
    EXPECT_EQ(statusOf(QStringLiteral("DEMO-0007"), projectId),
              QStringLiteral("shipped"));

    // The offender is still an offender. The write was not allowed through by
    // the debt having been cleared behind the caller's back.
    EXPECT_TRUE(laymanOf(QStringLiteral("DEMO-0005"), projectId).isEmpty());
    EXPECT_EQ(statusOf(QStringLiteral("DEMO-0005"), projectId),
              QStringLiteral("planned"));
}

// ANTS-4628 — and the other side of it, which is what stops the narrowing from
// being an exemption: a write that touches an offender is still refused, and
// the refusal names that item and no other.
TEST(RoadmapWriteHalf, Ants4628WriteIsStillRefusedByItsOwnOffender) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    const QString root =
        seedMigrated(guard, tmp, fixture(/*gateOffenders=*/2), &projectId);
    ASSERT_FALSE(root.isEmpty());

    // A note that does NOT declare the trailer: it edits the body and leaves
    // the layman column empty, so the item stays an offender and, being
    // touched, is in scope.
    QJsonObject resp;
    {
        RemoteControl rc(nullptr);
        QJsonObject req;
        req[QStringLiteral("caller_cwd")] = root;
        req[QStringLiteral("op")]         = QStringLiteral("annotate");
        req[QStringLiteral("id")]         = QStringLiteral("DEMO-0005");
        req[QStringLiteral("note")]       = QStringLiteral("Just some prose.");
        resp = rc.cmdRoadmapLogFlipForTest(req).object();
    }

    EXPECT_FALSE(resp.value(QStringLiteral("ok")).toBool());
    EXPECT_EQ(resp.value(QStringLiteral("code")).toString(),
              QStringLiteral("render_gate_unmet"));

    const QJsonArray failures =
        resp.value(QStringLiteral("gate_failures")).toArray();
    ASSERT_EQ(failures.size(), 1)
        << "only the touched offender is judged — DEMO-0006 is untouched and "
           "must not appear";
    EXPECT_EQ(failures.at(0).toString(), QStringLiteral("DEMO-0005"));
}

// ANTS-4628 — op:render on a project carrying legacy debt. Its mutation writes
// no item, so its scope is empty and it publishes. This is the deadlock
// dissolving: before the change this refused render_gate_unmet, and since the
// ids live only in the store, no locator could reach them to repair them.
TEST(RoadmapWriteHalf, Ants4628RenderPublishesPastLegacyDebt) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    const QString root =
        seedMigrated(guard, tmp, fixture(/*gateOffenders=*/2), &projectId);
    ASSERT_FALSE(root.isEmpty());
    const QString roadmap = root + QStringLiteral("/ROADMAP.md");
    const QByteArray before = readAll(roadmap);
    ASSERT_FALSE(before.isEmpty());

    RemoteControl rc(nullptr);
    QJsonObject r;
    r[QStringLiteral("caller_cwd")] = root;
    r[QStringLiteral("op")]         = QStringLiteral("render");
    const QJsonObject env = rc.cmdRoadmapLogRenderForTest(r).object();

    ASSERT_TRUE(env.value(QStringLiteral("ok")).toBool())
        << "op:render must publish past untouched gate debt; code="
        << env.value(QStringLiteral("code")).toString().toStdString();
    EXPECT_FALSE(env.value(QStringLiteral("files_written")).toArray().isEmpty());
    EXPECT_NE(readAll(roadmap), before);

    // Both offenders are still uncured. The publish did not invent summaries to
    // get past its own gate, which would be the wrong way to make this pass.
    EXPECT_TRUE(laymanOf(QStringLiteral("DEMO-0005"), projectId).isEmpty());
    EXPECT_TRUE(laymanOf(QStringLiteral("DEMO-0006"), projectId).isEmpty());
    for (const QString &id : {QStringLiteral("DEMO-0005"), QStringLiteral("DEMO-0006")})
        EXPECT_EQ(statusOf(id, projectId), QStringLiteral("planned"));
}

// ---------------------------------------------------------------- INV-2 -----

// The render is the only writer: append puts the item in the STORE and the file
// is the render's output, not a splice. The envelope's declared field
// difference (ANTS-3793 INV-2) is the observable half.
TEST(RoadmapWriteHalf, Inv2RenderIsTheOnlyWriter) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    const QString root = seedMigrated(guard, tmp, fixture(), &projectId);
    ASSERT_FALSE(root.isEmpty());

    QJsonObject resp;
    {
        RemoteControl rc(nullptr);
        resp = rc.cmdRoadmapLogAppendForTest(
                     appendReq(root, QStringLiteral("A stored item.")))
                   .object();
    }
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << resp.value(QStringLiteral("code")).toString().toStdString() << ": "
        << resp.value(QStringLiteral("error")).toString().toStdString();

    EXPECT_FALSE(resp.value(QStringLiteral("files_written")).toArray().isEmpty());
    EXPECT_GT(resp.value(QStringLiteral("items_rendered")).toInt(), 0);
    EXPECT_FALSE(resp.contains(QStringLiteral("line")))
        << "a store has no lines";
    EXPECT_FALSE(resp.contains(QStringLiteral("bytes_written")));

    const QString newId = resp.value(QStringLiteral("id")).toString();
    ASSERT_FALSE(newId.isEmpty());
    {
        auto store = openStore(RoadmapStore::Access::Interactive);
        ASSERT_NE(store, nullptr);
        QString err;
        EXPECT_TRUE(store->findItem(projectId, newId, &err).has_value())
            << "the item must be in the store, not only in the file";
    }
    EXPECT_TRUE(readAll(root + QStringLiteral("/ROADMAP.md"))
                    .contains(newId.toUtf8()))
        << "the render must have published the new item";
}

// ---------------------------------------------------------------- INV-3 -----

// Allocation floors to the committed corpus and records itself in the store;
// .roadmap-counter is neither read nor written.
TEST(RoadmapWriteHalf, Inv3Allocation) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    const QString root = seedMigrated(guard, tmp, fixture(), &projectId);
    ASSERT_FALSE(root.isEmpty());

    RemoteControl rc(nullptr);

    const QJsonObject first =
        rc.cmdRoadmapLogAppendForTest(appendReq(root, QStringLiteral("First.")))
            .object();
    ASSERT_TRUE(first.value(QStringLiteral("ok")).toBool())
        << first.value(QStringLiteral("error")).toString().toStdString();
    EXPECT_EQ(first.value(QStringLiteral("id")).toString(),
              QStringLiteral("DEMO-0008"))
        << "allocation must floor to the corpus high-water (DEMO-0007), not "
           "restart at 0001";

    const QJsonObject second =
        rc.cmdRoadmapLogAppendForTest(appendReq(root, QStringLiteral("Second.")))
            .object();
    ASSERT_TRUE(second.value(QStringLiteral("ok")).toBool())
        << second.value(QStringLiteral("error")).toString().toStdString();
    EXPECT_EQ(second.value(QStringLiteral("id")).toString(),
              QStringLiteral("DEMO-0009"));

    QJsonObject hinted = appendReq(root, QStringLiteral("Hinted."));
    hinted[QStringLiteral("id_hint")] = 5;
    const QJsonObject taken = rc.cmdRoadmapLogAppendForTest(hinted).object();
    EXPECT_FALSE(taken.value(QStringLiteral("ok")).toBool());
    EXPECT_EQ(taken.value(QStringLiteral("code")).toString(),
              QStringLiteral("id_taken"));

    EXPECT_FALSE(QFile::exists(root + QStringLiteral("/.roadmap-counter")))
        << "the store path must not create the counter file";

    // Nor is one that is there read.
    ASSERT_TRUE(writeFile(root + QStringLiteral("/.roadmap-counter"), "500\n"));
    const QJsonObject third =
        rc.cmdRoadmapLogAppendForTest(appendReq(root, QStringLiteral("Third.")))
            .object();
    EXPECT_EQ(third.value(QStringLiteral("id")).toString(),
              QStringLiteral("DEMO-0010"))
        << QJsonDocument(third).toJson().toStdString();
}

// ANTS-7838 — a shipped item whose record was lost takes its old number back:
// only when no item holds the number, and without moving the next allocation.
TEST(RoadmapWriteHalf, Ants7838ShippedItemMayTakeAFreeLowerId) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    const QString root = seedMigrated(guard, tmp, fixture(), &projectId);
    ASSERT_FALSE(root.isEmpty());
    RemoteControl rc(nullptr);
    const auto append = [&](const char *headline, const char *status, int hint) {
        QJsonObject req = appendReq(root, QString::fromLatin1(headline));
        req[QStringLiteral("status")] = QString::fromLatin1(status);
        if (hint > 0)
            req[QStringLiteral("id_hint")] = hint;
        return rc.cmdRoadmapLogAppendForTest(req).object();
    };

    // DEMO-0007 is filed.
    const QJsonObject held = append("Held.", "shipped", 7);
    EXPECT_EQ(held.value(QStringLiteral("code")).toString(), QStringLiteral("id_taken"));

    // Zero, or a value that is no number, names no id.
    QJsonObject junk = appendReq(root, QStringLiteral("Junk."));
    junk[QStringLiteral("status")] = QStringLiteral("shipped");
    for (const QJsonValue &v : {QJsonValue(0), QJsonValue(-3), QJsonValue(QStringLiteral("abc"))}) {
        junk[QStringLiteral("id_hint")] = v;
        EXPECT_EQ(rc.cmdRoadmapLogAppendForTest(junk).object()
                      .value(QStringLiteral("code")).toString(), QStringLiteral("bad_args"));
    }

    const QJsonObject far = append("Far ahead.", "planned", 20);
    ASSERT_TRUE(far.value(QStringLiteral("ok")).toBool())
        << far.value(QStringLiteral("error")).toString().toStdString();

    // 15 is free: planned work may not have it, shipped work may, once.
    EXPECT_EQ(append("Planned.", "planned", 15).value(QStringLiteral("code")).toString(),
              QStringLiteral("id_taken"));
    const QJsonObject back = append("Restored.", "shipped", 15);
    EXPECT_TRUE(back.value(QStringLiteral("ok")).toBool())
        << back.value(QStringLiteral("error")).toString().toStdString();
    EXPECT_EQ(back.value(QStringLiteral("id")).toString(), QStringLiteral("DEMO-0015"));
    EXPECT_EQ(append("Again.", "shipped", 15).value(QStringLiteral("code")).toString(),
              QStringLiteral("id_taken"));

    EXPECT_EQ(append("Next.", "planned", 0).value(QStringLiteral("id")).toString(),
              QStringLiteral("DEMO-0021"));
}

// ---------------------------------------------------------------- INV-4 -----

// A body write re-derives the trailer columns the request did not supply. This
// is what makes the render's Layman: gate remediable — the line is body text in
// markdown and a column in the store.
TEST(RoadmapWriteHalf, Inv4BodyDerivesColumns) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    const QString root = seedMigrated(guard, tmp, fixture(), &projectId);
    ASSERT_FALSE(root.isEmpty());

    {
        RemoteControl rc(nullptr);
        QJsonObject req;
        req[QStringLiteral("caller_cwd")] = root;
        req[QStringLiteral("op")]         = QStringLiteral("annotate");
        req[QStringLiteral("id")]         = QStringLiteral("DEMO-0007");
        // Lanes:, because the fixture body carries no Lanes: line — every
        // matcher takes its FIRST match, so a key the fixture already has
        // would test the parser's ordering rather than the re-derivation.
        req[QStringLiteral("note")] = QStringLiteral("Lanes: vt, core.");
        const QJsonObject resp = rc.cmdRoadmapLogFlipForTest(req).object();
        ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
            << resp.value(QStringLiteral("error")).toString().toStdString();
    }

    auto store = openStore(RoadmapStore::Access::Interactive);
    ASSERT_NE(store, nullptr);
    QString err;
    const auto pk = store->findItem(projectId, QStringLiteral("DEMO-0007"), &err);
    ASSERT_TRUE(pk.has_value());
    const auto item = store->readItem(*pk, &err);
    ASSERT_TRUE(item.has_value()) << err.toStdString();

    ASSERT_EQ(item->lanes.size(), 2)
        << "the note's Lanes: line must reach the COLUMN, not only the body";
    EXPECT_EQ(item->lanes.at(0), QStringLiteral("vt"));
    EXPECT_EQ(item->lanes.at(1), QStringLiteral("core"));
    // A key neither body yields is untouched — it came from a request argument
    // or the migration, and this op has no opinion about it.
    EXPECT_TRUE(item->evidence.isEmpty());
    EXPECT_EQ(item->kind, QStringLiteral("implement"));
}

// ---------------------------------------------------------------- INV-5 -----

// A column write the body would out-vote is refused before anything is written.
TEST(RoadmapWriteHalf, Inv5BodyShadowed) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    const QString root = seedMigrated(guard, tmp, fixture(), &projectId);
    ASSERT_FALSE(root.isEmpty());

    QJsonObject resp;
    {
        RemoteControl rc(nullptr);
        QJsonObject req = appendReq(root, QStringLiteral("A shadowed item."));
        req[QStringLiteral("kind")] = QStringLiteral("fix");
        // A stale trailer line in the body — anchored, and the likeliest
        // shadowing shape there is.
        req[QStringLiteral("body")] = QStringLiteral("Kind: refactor.");
        resp = rc.cmdRoadmapLogAppendForTest(req).object();
    }

    EXPECT_FALSE(resp.value(QStringLiteral("ok")).toBool());
    EXPECT_EQ(resp.value(QStringLiteral("code")).toString(),
              QStringLiteral("body_shadowed"));
    const QString message = resp.value(QStringLiteral("error")).toString();
    EXPECT_TRUE(message.contains(QStringLiteral("refactor"))) << message.toStdString();
    EXPECT_TRUE(message.contains(QStringLiteral("stale trailer")))
        << "an anchored match's remedy is to delete or correct that line: "
        << message.toStdString();

    auto store = openStore(RoadmapStore::Access::Interactive);
    ASSERT_NE(store, nullptr);
    QString err;
    EXPECT_FALSE(store->findItem(projectId, QStringLiteral("DEMO-0008"), &err)
                     .has_value())
        << "a refused append must write nothing";
}

// ---------------------------------------------------------------- INV-6 -----

// line_range cannot be served by the store, and is refused PER LOCATOR so a
// mixed batch still applies its others.
TEST(RoadmapWriteHalf, Inv6LineRangeRefused) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    const QString root = seedMigrated(guard, tmp, fixture(), &projectId);
    ASSERT_FALSE(root.isEmpty());

    QJsonObject resp;
    {
        RemoteControl rc(nullptr);
        QJsonObject byRange;
        byRange[QStringLiteral("line_range")] = QJsonArray{ 1, 9999 };
        QJsonObject byId;
        byId[QStringLiteral("id")] = QStringLiteral("DEMO-0007");

        QJsonObject req;
        req[QStringLiteral("caller_cwd")] = root;
        req[QStringLiteral("op")]         = QStringLiteral("flip_batch");
        // in-progress, not shipped: the fixture's OTHER item is already
        // shipped, so a range that silently matched everything would be
        // invisible against that target and visible against this one.
        req[QStringLiteral("to_status")]  = QStringLiteral("in-progress");
        req[QStringLiteral("locators")]   = QJsonArray{ byRange, byId };
        resp = rc.cmdRoadmapLogFlipBatchForTest(req).object();
    }

    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << resp.value(QStringLiteral("error")).toString().toStdString();
    const QJsonArray skipped = resp.value(QStringLiteral("skipped")).toArray();
    ASSERT_EQ(skipped.size(), 1);
    EXPECT_EQ(skipped.at(0).toObject().value(QStringLiteral("code")).toString(),
              QStringLiteral("locator_unsupported"));
    EXPECT_EQ(skipped.at(0).toObject().value(QStringLiteral("locator_index")).toInt(), 0);
    EXPECT_EQ(resp.value(QStringLiteral("flipped_count")).toInt(), 1)
        << "the id locator in the same batch must still apply";

    EXPECT_EQ(statusOf(QStringLiteral("DEMO-0007"), projectId),
              QStringLiteral("in-progress"));
    EXPECT_EQ(statusOf(QStringLiteral("DEMO-0003"), projectId),
              QStringLiteral("shipped"))
        << "the refused range must not have flipped the whole roadmap";
}

// ---------------------------------------------------------------- INV-7 -----

// dry_run commits nothing on the store path either — the sequence stops after
// the dry render and rolls back.
TEST(RoadmapWriteHalf, Inv7DryRunCommitsNothing) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    const QString root = seedMigrated(guard, tmp, fixture(), &projectId);
    ASSERT_FALSE(root.isEmpty());

    const QByteArray before = readAll(root + QStringLiteral("/ROADMAP.md"));
    ASSERT_FALSE(before.isEmpty());

    QJsonObject resp;
    {
        RemoteControl rc(nullptr);
        QJsonObject req = appendReq(root, QStringLiteral("A previewed item."));
        req[QStringLiteral("dry_run")] = true;
        resp = rc.cmdRoadmapLogAppendForTest(req).object();
    }

    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << resp.value(QStringLiteral("error")).toString().toStdString();
    EXPECT_TRUE(resp.value(QStringLiteral("dry_run")).toBool());
    // ANTS-4634 — the key moved, the invariant did not: a preview still tells
    // you the id a real call would allocate, now under `would_be_id`. This
    // assertion read `id` and was the reason the store path kept emitting it
    // after ANTS-4508 forbade exactly that — the rule reached the markdown
    // branch, and a test here held the store branch at the old behaviour.
    EXPECT_EQ(resp.value(QStringLiteral("would_be_id")).toString(),
              QStringLiteral("DEMO-0008"))
        << "a preview still reports the id a real call would allocate";
    EXPECT_FALSE(resp.contains(QStringLiteral("id")))
        << "and not under `id`, which a caller reading one field takes for a "
           "reservation (ANTS-4508)";

    {
        auto store = openStore(RoadmapStore::Access::Interactive);
        ASSERT_NE(store, nullptr);
        QString err;
        EXPECT_FALSE(
            store->findItem(projectId, QStringLiteral("DEMO-0008"), &err).has_value())
            << "dry_run must commit nothing to the store";
    }
    EXPECT_EQ(readAll(root + QStringLiteral("/ROADMAP.md")), before)
        << "dry_run must leave ROADMAP.md byte-identical";
}

// ---------------------------------------------------------------- INV-8 -----

// bundle_row is a read-modify-write of ONE kind='table' element's canonical
// JSON payload — a store assertion, not a rendered-line one.
TEST(RoadmapWriteHalf, Inv8BundleRow) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    const QString root = seedMigrated(guard, tmp, fixture(), &projectId);
    ASSERT_FALSE(root.isEmpty());

    QJsonObject resp;
    {
        RemoteControl rc(nullptr);
        QJsonObject req;
        req[QStringLiteral("caller_cwd")] = root;
        req[QStringLiteral("op")]         = QStringLiteral("bundle_row");
        req[QStringLiteral("section")]    = QStringLiteral("bundles");
        req[QStringLiteral("cells")] =
            QJsonArray{ QStringLiteral("two"), QStringLiteral("done") };
        resp = rc.cmdRoadmapLogBundleRowForTest(req).object();
    }
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << resp.value(QStringLiteral("code")).toString().toStdString() << ": "
        << resp.value(QStringLiteral("error")).toString().toStdString();
    EXPECT_FALSE(resp.value(QStringLiteral("created_table")).toBool())
        << "the migrated table must be read-modify-written, not re-created";

    auto store = openStore(RoadmapStore::Access::Interactive);
    ASSERT_NE(store, nullptr);
    QString err;
    const auto sectionId =
        store->findSection(projectId, QStringLiteral("bundles"), &err);
    ASSERT_TRUE(sectionId.has_value()) << err.toStdString();
    const auto elements = store->listElements(*sectionId, &err);
    ASSERT_TRUE(elements.has_value()) << err.toStdString();

    int tables = 0;
    QJsonObject payload;
    for (const RoadmapStore::ElementRow &e : *elements) {
        if (e.kind != QLatin1String("table")) continue;
        ++tables;
        payload = QJsonDocument::fromJson(
                      e.payload.value_or(QString()).toUtf8()).object();
    }
    ASSERT_EQ(tables, 1) << "the op must not insert a second table element";
    const QJsonArray rows = payload.value(QStringLiteral("rows")).toArray();
    ASSERT_EQ(rows.size(), 2);
    EXPECT_EQ(rows.at(1).toArray().at(0).toString(), QStringLiteral("two"));
    EXPECT_EQ(rows.at(1).toArray().at(1).toString(), QStringLiteral("done"));
    EXPECT_EQ(payload.value(QStringLiteral("header")).toArray().size(), 2);
}

// --------------------------------------------------------------- ANTS-3838 --

// `provenance.id` records who SUPPLIED the id, and the two append branches did
// not supply it the same way. roadmap-data-model.md § 7.7 reserves
// `store-generated` for § 4.1's `write (store-populated)` fields, and § 4.1
// marks `id` exactly that — so a counter/high-water allocation is the store's
// value and only an `id_strategy:"stable_prefix"` id is the author's.
//
// Both legs are asserted in one case on purpose: a single-branch assertion
// would pass against a writer that hardcodes either value, which is the defect
// this locks. `id_origin` is checked alongside to pin that the two fields are
// NOT the same question — it stays `synthesised` however the id arrived.
TEST(RoadmapWriteHalf, Ants3838ProvenanceIdPerBranch) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    const QString root = seedMigrated(guard, tmp, fixture(), &projectId);
    ASSERT_FALSE(root.isEmpty());

    const auto provenanceIdOf = [&](const QString &id) {
        auto store = openStore(RoadmapStore::Access::Interactive);
        if (!store) return QString();
        QString err;
        const auto pk = store->findItem(projectId, id, &err);
        if (!pk) return QString();
        const auto item = store->readItem(*pk, &err);
        if (!item) return QString();
        return item->provenance.value(QStringLiteral("id")).toString();
    };
    const auto idOriginOf = [&](const QString &id) {
        auto store = openStore(RoadmapStore::Access::Interactive);
        if (!store) return QString();
        QString err;
        const auto pk = store->findItem(projectId, id, &err);
        if (!pk) return QString();
        const auto item = store->readItem(*pk, &err);
        return item ? item->idOrigin : QString();
    };

    // Leg 1 — the store allocated the id. Nobody asserted it.
    QString allocatedId;
    {
        RemoteControl rc(nullptr);
        const QJsonObject resp =
            rc.cmdRoadmapLogAppendForTest(
                  appendReq(root, QStringLiteral("Allocated id.")))
                .object();
        ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
            << resp.value(QStringLiteral("error")).toString().toStdString();
        allocatedId = resp.value(QStringLiteral("id")).toString();
    }
    ASSERT_FALSE(allocatedId.isEmpty());
    EXPECT_EQ(provenanceIdOf(allocatedId), QStringLiteral("store-generated"))
        << "an id the store allocated was not supplied by the author — "
           "roadmap-data-model.md § 7.7 over § 4.1's `write "
           "(store-populated)` marking";

    // Leg 2 — the caller pinned the id. That one really is asserted.
    {
        RemoteControl rc(nullptr);
        QJsonObject req = appendReq(root, QStringLiteral("Pinned id."));
        req[QStringLiteral("id_strategy")] = QStringLiteral("stable_prefix");
        req[QStringLiteral("stable_id")]   = QStringLiteral("Demo-SP1");
        const QJsonObject resp =
            rc.cmdRoadmapLogAppendForTest(req).object();
        ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
            << resp.value(QStringLiteral("error")).toString().toStdString();
        EXPECT_EQ(resp.value(QStringLiteral("id")).toString(),
                  QStringLiteral("Demo-SP1"));
    }
    EXPECT_EQ(provenanceIdOf(QStringLiteral("Demo-SP1")),
              QStringLiteral("asserted"))
        << "a caller-pinned stable_id WAS supplied by the author";

    // Leg 3 — `append_batch` is a second, separately-written store path with
    // the same choice to make. Covering only `append` would let the batch path
    // revert unnoticed, which is how the two diverged in the first place.
    QString batchId;
    {
        RemoteControl rc(nullptr);
        QJsonObject bullet;
        bullet[QStringLiteral("status")]   = QStringLiteral("planned");
        bullet[QStringLiteral("headline")] = QStringLiteral("Batched item.");
        bullet[QStringLiteral("kind")]     = QStringLiteral("implement");
        bullet[QStringLiteral("source")]   = QStringLiteral("test");
        bullet[QStringLiteral("layman")]   = QStringLiteral("A batched thing.");

        QJsonObject req;
        req[QStringLiteral("caller_cwd")] = root;
        req[QStringLiteral("op")]         = QStringLiteral("append_batch");
        req[QStringLiteral("section")]    = QStringLiteral("work");
        req[QStringLiteral("bullets")]    = QJsonArray{ bullet };
        const QJsonObject resp =
            rc.cmdRoadmapLogAppendBatchForTest(req).object();
        ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
            << resp.value(QStringLiteral("error")).toString().toStdString();
        // The store path's batch envelope carries a flat `ids` array (and
        // `applied_count`), not the markdown path's per-bullet objects.
        EXPECT_EQ(resp.value(QStringLiteral("applied_count")).toInt(), 1);
        const QJsonArray ids = resp.value(QStringLiteral("ids")).toArray();
        ASSERT_EQ(ids.size(), 1);
        batchId = ids.at(0).toString();
    }
    ASSERT_FALSE(batchId.isEmpty());
    EXPECT_EQ(provenanceIdOf(batchId), QStringLiteral("store-generated"))
        << "append_batch allocates ids the same way append does, so it must "
           "record them the same way";

    // The two fields answer different questions, so they must not move
    // together: `id_origin` is `synthesised` on all branches (ANTS-3809's
    // already-settled ruling), whatever `provenance.id` says.
    EXPECT_EQ(idOriginOf(allocatedId), QStringLiteral("synthesised"));
    EXPECT_EQ(idOriginOf(QStringLiteral("Demo-SP1")),
              QStringLiteral("synthesised"));
    EXPECT_EQ(idOriginOf(batchId), QStringLiteral("synthesised"));
}


// ------------------------------------------------------------- ANTS-4463 ----

// A dry run emits NO past-tense field.
//
// Reported by LocalWebServerManager, who verified three ways that nothing was
// written — git status clean, a grep for the note text returning 0, the bullet
// still planned — while the envelope said `files_written:["…/ROADMAP.md"]` and
// `note_appended:true`. The only signal that nothing happened was the `dry_run`
// flag beside them, so a caller branching on `files_written` (the obvious field
// to check) read a preview as a completed write. On a phase close that is a
// bullet silently left open while the session reports it shipped.
//
// The fix keeps both properties they asked for: the misleading NAME is gone, so
// it cannot be misread, and the useful VALUE survives under `would_write` —
// matching what changelog_log's dry_run already documents for `bytes`.
TEST(RoadmapWriteHalf, Ants4463DryRunEmitsNoPastTenseFields) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    const QString root = seedMigrated(guard, tmp, fixture(), &projectId);
    ASSERT_FALSE(root.isEmpty());

    RemoteControl rc(nullptr);

    QJsonObject req = appendReq(root, QStringLiteral("A dry-run only bullet."));
    req[QStringLiteral("dry_run")] = true;
    const QJsonObject dry = rc.cmdRoadmapLogAppendForTest(req).object();

    ASSERT_TRUE(dry.value(QStringLiteral("ok")).toBool())
        << "precondition: the dry run itself must succeed; got code="
        << dry.value(QStringLiteral("code")).toString().toStdString()
        << " error=" << dry.value(QStringLiteral("error")).toString().toStdString();
    EXPECT_TRUE(dry.value(QStringLiteral("dry_run")).toBool());

    EXPECT_FALSE(dry.contains(QStringLiteral("files_written")))
        << "ANTS-4463: `files_written` is an assertion that the write "
           "happened. On a preview it is absent, not merely accompanied by a "
           "flag — an absent field cannot be misread";
    EXPECT_FALSE(dry.contains(QStringLiteral("note_appended")))
        << "ANTS-4463: the same defect in a boolean — the past tense IS the "
           "claim";

    // The information is not lost, only honestly named.
    ASSERT_TRUE(dry.contains(QStringLiteral("would_write")))
        << "ANTS-4463: dropping the misleading name must not cost the caller "
           "the list of files the write would touch";
    EXPECT_FALSE(dry.value(QStringLiteral("would_write")).toArray().isEmpty());

    // And the real write is unchanged — the past-tense field is correct there
    // precisely because the action did happen.
    QJsonObject realReq = appendReq(root, QStringLiteral("A real bullet."));
    const QJsonObject real = rc.cmdRoadmapLogAppendForTest(realReq).object();
    ASSERT_TRUE(real.value(QStringLiteral("ok")).toBool());
    EXPECT_FALSE(real.contains(QStringLiteral("dry_run")));
    EXPECT_TRUE(real.contains(QStringLiteral("files_written")))
        << "the real path keeps the past-tense name — this fix narrows the "
           "claim to the path where it is true, it does not remove it";
    EXPECT_FALSE(real.contains(QStringLiteral("would_write")));
}


// ANTS-7947 — the same rule inside flip_batch's per-item rows, on the store path.
TEST(RoadmapWriteHalf, Ants7947FlipBatchPreviewNamesTheNoteInTheFutureTense) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    const QString root = seedMigrated(guard, tmp, fixture(), &projectId);
    ASSERT_FALSE(root.isEmpty());
    RemoteControl rc(nullptr);

    const QJsonObject added = rc.cmdRoadmapLogAppendForTest(
        appendReq(root, QStringLiteral("A bullet to flip."))).object();
    ASSERT_TRUE(added.value(QStringLiteral("ok")).toBool());

    QJsonObject req;
    req[QStringLiteral("caller_cwd")] = root;
    req[QStringLiteral("op")]         = QStringLiteral("flip_batch");
    req[QStringLiteral("to_status")]  = QStringLiteral("shipped");
    req[QStringLiteral("locators")]   = QJsonArray{QJsonObject{
        {QStringLiteral("id"), added.value(QStringLiteral("id"))},
        {QStringLiteral("note"), QStringLiteral("Previewed.")}}};
    req[QStringLiteral("dry_run")]    = true;
    const QJsonObject dry = rc.cmdRoadmapLogFlipBatchForTest(req).object();
    ASSERT_TRUE(dry.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(dry).toJson().toStdString();
    const QJsonObject row =
        dry.value(QStringLiteral("flipped")).toArray().at(0).toObject();
    EXPECT_TRUE(row.value(QStringLiteral("note_would_append")).toBool());
    EXPECT_FALSE(row.contains(QStringLiteral("note_appended")));
}

// ------------------------------------------------- ANTS-4462 / ANTS-4465 ----

// The publish reports the hand-edits it overwrote.
//
// On a migrated project every roadmap_log op re-renders the WHOLE file from the
// store, so any byte that arrived from outside the store is silently reverted.
// Two reporters hit the same mechanism from opposite ends: LocalWebServerManager
// edited the file preamble by hand and watched the next `flip` put it back
// (ANTS-4465), and finbreak hand-flipped two bullets to shipped with ~40 lines
// of resolution prose and found the store still serving the pre-edit text —
// where the next write would have published the stale version over them
// (ANTS-4462's data-loss half). Both landed under an `ok:true` envelope with
// nothing in it saying anything had been lost, and `items_rendered` matching
// the file's bullet count reads as reassurance while counting items, not
// content.
//
// One measurement answers both: render the store BEFORE the mutation and
// compare that against the file on disk. What differs is exactly what did not
// come from the store.
TEST(RoadmapWriteHalf, Ants4462ReportsDiscardedExternalEdits) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    const QString root = seedMigrated(guard, tmp, fixture(), &projectId);
    ASSERT_FALSE(root.isEmpty());
    const QString roadmap = root + QStringLiteral("/ROADMAP.md");

    RemoteControl rc(nullptr);

    // 1. The FIRST write after a migration, which is not the quiet case and
    //    must not be dressed up as one. A just-migrated file has never been
    //    rendered, so it still carries the author's bytes wherever the store
    //    keeps a canonical form instead — this fixture's table separator is
    //    `|---|---|` and the render emits `| --- | --- |` (ANTS-3832 stores a
    //    table as canonical JSON rather than replaying it). That is text the
    //    publish really is about to overwrite, so reporting it is the honest
    //    answer, not a false positive. It fires once per project and then goes
    //    quiet, because the write that reports it also canonicalises the file.
    const QJsonObject first =
        rc.cmdRoadmapLogAppendForTest(appendReq(root, QStringLiteral("A first bullet."))).object();
    ASSERT_TRUE(first.value(QStringLiteral("ok")).toBool())
        << "precondition: code=" << first.value(QStringLiteral("code")).toString().toStdString()
        << " error=" << first.value(QStringLiteral("error")).toString().toStdString();
    ASSERT_TRUE(first.contains(QStringLiteral("publish_overwrote_file_text")))
        << "ANTS-4462: the field is absent only when nothing measured the file. "
           "A store-backed write measured it, so it must report — silence here "
           "is indistinguishable from the defect";
    EXPECT_TRUE(first.value(QStringLiteral("publish_overwrote_file_text")).toBool())
        << "the migration's own normalisation is a real overwrite and is "
           "reported as one; suppressing it would mean modelling which "
           "differences are cosmetic, which is a judgement this check does not "
           "have and should not invent";
    EXPECT_GE(first.value(QStringLiteral("discarded_edit_lines")).toInt(), 1);

    // 2. The second write, over a file the render itself just wrote. This is
    //    the arm that matters most: a check that cried wolf on every healthy
    //    write would be worse than no check, because it would be switched off.
    const QJsonObject clean =
        rc.cmdRoadmapLogAppendForTest(appendReq(root, QStringLiteral("A clean bullet."))).object();
    ASSERT_TRUE(clean.value(QStringLiteral("ok")).toBool());
    EXPECT_FALSE(clean.value(QStringLiteral("publish_overwrote_file_text")).toBool())
        << "a write over a file that is already the store's own render "
           "discards nothing";
    EXPECT_FALSE(clean.contains(QStringLiteral("discarded_edit_lines")))
        << "the count rides on the true arm only; a zero on every healthy "
           "write is a field nobody reads";

    // 3. Now the reported defect: edit the file outside the store. The preamble
    //    is ANTS-4465's own case — it is outside every bullet, so no verb can
    //    write it and a hand-edit is the ONLY way to change it.
    QByteArray hand = readAll(roadmap);
    ASSERT_FALSE(hand.isEmpty());
    const QByteArray marker = "> **Current version:** 9.9.9 — set by hand.\n";
    const int cut = hand.indexOf('\n');
    ASSERT_GT(cut, 0);
    hand.insert(cut + 1, marker);
    ASSERT_TRUE(writeFile(roadmap, hand));

    const QJsonObject dirty =
        rc.cmdRoadmapLogAppendForTest(appendReq(root, QStringLiteral("A bullet after the hand-edit."))).object();
    ASSERT_TRUE(dirty.value(QStringLiteral("ok")).toBool())
        << "the report must not become a refusal: one hand-edit anywhere would "
           "then brick every op on the project — the shape render_gate_unmet "
           "HAD when these items were filed (ANTS-4628 has since scoped that "
           "gate; drift is per FILE and has no equivalent scope, so the "
           "argument stands)";
    EXPECT_TRUE(dirty.value(QStringLiteral("publish_overwrote_file_text")).toBool())
        << "ANTS-4465: the hand-written preamble line was overwritten by the "
           "re-render and the envelope said nothing";
    EXPECT_GE(dirty.value(QStringLiteral("discarded_edit_lines")).toInt(), 1)
        << "ANTS-4465: the caller needs the size of what was lost, not just "
           "that something was";

    // The revert itself is the behaviour being reported, not a second bug: the
    // store is primary and the render publishes it. What the fix adds is that
    // the caller is told.
    EXPECT_FALSE(readAll(roadmap).contains(marker))
        << "precondition for the assertions above: the hand-edit really was "
           "discarded, so the report is describing something that happened";

    // 4. And the drift is not sticky — the write that reported it also
    //    republished the file, so the next write starts clean again.
    const QJsonObject after =
        rc.cmdRoadmapLogAppendForTest(appendReq(root, QStringLiteral("A bullet after the revert."))).object();
    ASSERT_TRUE(after.value(QStringLiteral("ok")).toBool());
    EXPECT_FALSE(after.value(QStringLiteral("publish_overwrote_file_text")).toBool())
        << "a stale true would train callers to ignore the field";
}

// ANTS-4681 — a write trusts the publish stamp instead of re-rendering the
// pre-image, but only while the store is the one the stamp recorded. The
// shortcut changes no output on an honest stamp, so a FORGED one is the only
// way to see which path ran: it vouches for a hand-edited file, and the write
// that believes it reports nothing.
TEST(RoadmapWriteHalf, Ants4681StampVouchesOnlyWhileTheStoreIsUnchanged) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    const QString root = seedMigrated(guard, tmp, fixture(), &projectId);
    ASSERT_FALSE(root.isEmpty());
    const QString roadmap = root + QStringLiteral("/ROADMAP.md");
    RemoteControl rc(nullptr);

    // The first write canonicalises the file and stamps it.
    ASSERT_TRUE(rc.cmdRoadmapLogAppendForTest(appendReq(root, QStringLiteral("First.")))
                    .object().value(QStringLiteral("ok")).toBool());
    const auto liveAbs = RoadmapRender::resolveLivePath(root, QStringLiteral("ROADMAP.md"));
    ASSERT_TRUE(liveAbs);
    const QString stampPath = RoadmapRender::publishStampPath(*liveAbs);
    const auto stamp = RoadmapRender::readPublishStamp(*liveAbs);
    ASSERT_TRUE(stamp) << "a committed write must leave a publish stamp";
    EXPECT_TRUE(stamp->files.contains(*liveAbs)) << "the stamp lists every file it owns";

    // Hand-edit the file, then re-stamp it as if the render had written it.
    const auto editAndForge = [&](const QByteArray &line) {
        QByteArray hand = readAll(roadmap);
        hand.insert(hand.indexOf('\n') + 1, line);
        ASSERT_TRUE(writeFile(roadmap, hand));
        QJsonObject o = QJsonDocument::fromJson(readAll(stampPath)).object();
        const QString sha = QString::fromLatin1(
            QCryptographicHash::hash(hand, QCryptographicHash::Sha256).toHex());
        QJsonObject files = o.value(QStringLiteral("files")).toObject();
        files[*liveAbs] = sha;
        o[QStringLiteral("files")] = files;
        o[QStringLiteral("file_sha256")] = sha;
        ASSERT_TRUE(writeFile(stampPath, QJsonDocument(o).toJson()));
    };

    // 1. File and store both match the stamp: the pre-image is not rendered.
    editAndForge("> Vouched for by a forged stamp.\n");
    const QJsonObject trusted =
        rc.cmdRoadmapLogAppendForTest(appendReq(root, QStringLiteral("Second."))).object();
    ASSERT_TRUE(trusted.value(QStringLiteral("ok")).toBool());
    EXPECT_FALSE(trusted.value(QStringLiteral("publish_overwrote_file_text")).toBool())
        << "a stamp matching the file and the store is trusted";

    // 2. The store moves behind the stamp: the full check runs and finds the edit.
    editAndForge("> Not vouched for: the store moved.\n");
    {
        auto store = openStore(RoadmapStore::Access::Interactive);
        ASSERT_TRUE(store);
        QString err;
        const auto pk = store->findItem(projectId, QStringLiteral("DEMO-0003"), &err);
        ASSERT_TRUE(pk) << err.toStdString();
        ASSERT_TRUE(store->begin(&err));
        ASSERT_TRUE(store->setItemField(*pk, QStringLiteral("headline"),
                                        QStringLiteral("Changed in the store."), &err))
            << err.toStdString();
        ASSERT_TRUE(store->commit(&err));
    }
    const QJsonObject checked =
        rc.cmdRoadmapLogAppendForTest(appendReq(root, QStringLiteral("Third."))).object();
    ASSERT_TRUE(checked.value(QStringLiteral("ok")).toBool());
    EXPECT_TRUE(checked.value(QStringLiteral("publish_overwrote_file_text")).toBool())
        << "a store that changed since the stamp voids it";
}

// ANTS-5879 — a render given the live path relative to the project root still
// stamps it. contentOf is keyed by the resolved path, so the raw option never
// matched and no stamp was written.
TEST(RoadmapWriteHalf, Ants5879RelativeLivePathIsStamped) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    const QString root = seedMigrated(guard, tmp, fixture(), &projectId);
    ASSERT_FALSE(root.isEmpty());
    auto store = openStore(RoadmapStore::Access::Interactive);
    ASSERT_TRUE(store);
    RoadmapRender::Options opts;
    opts.liveRoadmapPath = QStringLiteral("ROADMAP.md");
    QString err;
    const auto out = RoadmapRender::render(*store, projectId, root, opts, &err);
    ASSERT_TRUE(out && out->committed) << err.toStdString();
    EXPECT_TRUE(RoadmapRender::readPublishStamp(root + QStringLiteral("/ROADMAP.md")));
}

// ANTS-4729 — the renderer's own format marker is not a discarded hand-edit.
//
// Reported from Rolodex: on a migrated project whose ROADMAP.md was rendered
// before the format marker existed, the first write reported
// publish_overwrote_file_text:true — the marker comment and its blank line, which
// the RENDER emits and the older file never had. Every content counter in the
// same envelope read zero.
//
// The flag is documented as the one place a silently discarded hand-edit
// surfaces, so a session is told to stop and investigate whenever it fires.
// Here the investigation finds nothing anybody wrote — which is how a
// high-trust flag becomes one that gets skimmed, and how a genuine discard
// later gets waved through.
TEST(RoadmapWriteHalf, Ants4729RenderOnlyMarkerIsNotADiscard) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    const QString root = seedMigrated(guard, tmp, fixture(), &projectId);
    ASSERT_FALSE(root.isEmpty());
    const QString roadmap = root + QStringLiteral("/ROADMAP.md");

    RemoteControl rc(nullptr);

    // Canonicalise first: this write publishes the store's render, so the file
    // becomes exactly what the render emits — marker included. Without it the
    // migration's own normalisation would be in the diff too, and the test
    // could not attribute the flag to the marker alone.
    ASSERT_TRUE(rc.cmdRoadmapLogAppendForTest(
                      appendReq(root, QStringLiteral("A canonicalising bullet.")))
                    .object()
                    .value(QStringLiteral("ok"))
                    .toBool());

    const QByteArray rendered = readAll(roadmap);
    ASSERT_TRUE(rendered.contains("ants-roadmap-format"))
        << "precondition: the render emits the format marker, which is the "
           "line this test strips; without it there is no render-only line "
           "and the test would pass vacuously";

    // Strip ONLY the marker line, reproducing a file rendered before it
    // existed. Nothing else changes, so every remaining difference is a line
    // the render holds and the file lacks.
    QByteArrayList lines = rendered.split('\n');
    int removed = 0;
    for (int i = 0; i < lines.size(); ++i) {
        if (lines.at(i).contains("ants-roadmap-format")) {
            lines.removeAt(i);
            ++removed;
            break;
        }
    }
    ASSERT_EQ(1, removed);
    ASSERT_TRUE(writeFile(roadmap, lines.join('\n')));

    const QJsonObject env =
        rc.cmdRoadmapLogAppendForTest(
              appendReq(root, QStringLiteral("A bullet after the marker was stripped.")))
            .object();
    ASSERT_TRUE(env.value(QStringLiteral("ok")).toBool())
        << "precondition: code="
        << env.value(QStringLiteral("code")).toString().toStdString();

    EXPECT_TRUE(readAll(roadmap).contains("ants-roadmap-format"))
        << "precondition for the assertions below: the render really did "
           "re-add the marker, so there WAS a difference to classify";
    EXPECT_FALSE(env.value(QStringLiteral("publish_overwrote_file_text")).toBool())
        << "ANTS-4729: the marker is a line the RENDER adds and the file "
           "lacked. An addition can never be content the publish discarded, "
           "so flagging it fires this check on the renderer's own output";
    EXPECT_FALSE(env.contains(QStringLiteral("discarded_edit_lines")))
        << "the count rides the true arm only, so a false flag must not "
           "carry one";
}

// ANTS-4730 — check_sync reports sync_checked on BOTH arms.
//
// Reported from perch. The schema says sync_checked:false means nobody looked
// and is NOT a clean bill of health — which instructs a caller to branch on
// that field before trusting the answer. On the in-sync arm the envelope
// carried file_in_sync:true and no sync_checked key at all, so a caller doing
// exactly what the schema said read absent as falsy and concluded nobody
// looked, on the one response that proves somebody did. The key was emitted
// only where it would be false, which defeats the misread it exists to
// prevent — and lands on the careful caller rather than the careless one.
TEST(RoadmapWriteHalf, Ants4730SyncCheckedPresentOnTheHealthyArm) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    const QString root = seedMigrated(guard, tmp, fixture(), &projectId);
    ASSERT_FALSE(root.isEmpty());

    RemoteControl rc(nullptr);
    // Publish first, so the file IS the store's render and the check takes its
    // HEALTHY arm — the arm the defect was on.
    ASSERT_TRUE(rc.cmdRoadmapLogAppendForTest(
                      appendReq(root, QStringLiteral("A canonicalising bullet.")))
                    .object()
                    .value(QStringLiteral("ok"))
                    .toBool());

    QJsonObject req;
    req[QStringLiteral("caller_cwd")] = root;
    req[QStringLiteral("check_sync")] = true;
    const QJsonObject env = rc.cmdRoadmapQuery(req).object();

    ASSERT_TRUE(env.value(QStringLiteral("ok")).toBool())
        << "precondition: code="
        << env.value(QStringLiteral("code")).toString().toStdString();
    ASSERT_TRUE(env.value(QStringLiteral("file_in_sync")).toBool())
        << "precondition: the write above published the store, so the file is "
           "in sync and this is the healthy arm";
    ASSERT_TRUE(env.contains(QStringLiteral("sync_checked")))
        << "ANTS-4730: absence on the arm that proves the check ran is read "
           "as falsy by a caller following the schema, so it reports that "
           "nobody looked";
    EXPECT_TRUE(env.value(QStringLiteral("sync_checked")).toBool())
        << "the render-and-compare ran, so the field must say so";
}

// ANTS-7184 — mode:"ledger" answers check_sync as mode:"report" does
// (ANTS-4818), rather than accepting the argument and dropping it.
TEST(RoadmapWriteHalf, Ants7184LedgerAnswersCheckSync) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    const QString root = seedMigrated(guard, tmp, fixture(), &projectId);
    ASSERT_FALSE(root.isEmpty());

    RemoteControl rc(nullptr);
    ASSERT_TRUE(rc.cmdRoadmapLogAppendForTest(
                      appendReq(root, QStringLiteral("A canonicalising bullet.")))
                    .object()
                    .value(QStringLiteral("ok"))
                    .toBool());

    QJsonObject req;
    req[QStringLiteral("caller_cwd")] = root;
    req[QStringLiteral("mode")] = QStringLiteral("ledger");
    req[QStringLiteral("check_sync")] = true;
    const QJsonObject env = rc.cmdRoadmapQuery(req).object();
    ASSERT_TRUE(env.value(QStringLiteral("ok")).toBool())
        << env.value(QStringLiteral("code")).toString().toStdString();
    ASSERT_TRUE(env.contains(QStringLiteral("sync_checked"))) << "check_sync was dropped";
    EXPECT_TRUE(env.value(QStringLiteral("sync_checked")).toBool());
    EXPECT_TRUE(env.value(QStringLiteral("file_in_sync")).toBool());
}

// ANTS-7808 — a range git rejects in a repository is the caller's mistake,
// so mode:"ledger" refuses it rather than answering ok:true with the failure
// tucked into commits_skipped.
TEST(RoadmapWriteHalf, Ants7808LedgerRefusesABadRange) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    const QString root = seedMigrated(guard, tmp, fixture(), &projectId);
    ASSERT_FALSE(root.isEmpty());
    const auto git = [&root](const QStringList &args) {
        QProcess p;
        p.setWorkingDirectory(root);
        p.start(QStringLiteral("git"),
                QStringList{QStringLiteral("-c"), QStringLiteral("user.name=t"),
                            QStringLiteral("-c"), QStringLiteral("user.email=t@example.invalid"),
                            QStringLiteral("-c"), QStringLiteral("core.hooksPath=/dev/null"),
                            QStringLiteral("-c"), QStringLiteral("commit.gpgsign=false")} + args);
        return p.waitForFinished(10000) && p.exitStatus() == QProcess::NormalExit &&
               p.exitCode() == 0;
    };
    ASSERT_TRUE(git({QStringLiteral("init"), QStringLiteral("-q")}));
    ASSERT_TRUE(git({QStringLiteral("commit"), QStringLiteral("-q"),
                     QStringLiteral("--allow-empty"), QStringLiteral("-m"),
                     QStringLiteral("first")}));

    RemoteControl rc(nullptr);
    const auto ledger = [&](const QString &range) {
        QJsonObject req;
        req[QStringLiteral("caller_cwd")] = root;
        req[QStringLiteral("mode")] = QStringLiteral("ledger");
        req[QStringLiteral("range")] = range;
        return rc.cmdRoadmapQuery(req).object();
    };
    const QJsonObject good = ledger(QStringLiteral("HEAD"));
    ASSERT_TRUE(good.value(QStringLiteral("ok")).toBool())
        << good.value(QStringLiteral("error")).toString().toStdString();
    EXPECT_EQ(good.value(QStringLiteral("commits_checked")).toInt(), 1)
        << "control: a good range reads the one commit";

    const QJsonObject bad = ledger(QStringLiteral("nosuchtag..HEAD"));
    EXPECT_FALSE(bad.value(QStringLiteral("ok")).toBool())
        << "a bad range answered ok:true; commits_skipped="
        << bad.value(QStringLiteral("commits_skipped")).toString().toStdString();
    EXPECT_EQ(bad.value(QStringLiteral("code")).toString(), QStringLiteral("bad_args"));
    EXPECT_TRUE(bad.value(QStringLiteral("error")).toString().contains(QStringLiteral("nosuchtag")))
        << "the refusal must be the range's, not another bad_args";
}

// ANTS-4715 — shipped_since / shipped_until answer WHICH ids closed in a
// window.
//
// mode:"report" gives counts over a window and no ids, and no other mode took
// a date range, so the natural release-time question — what shipped this cycle
// that the changelog does not mention — could not be asked through the verb.
// This project's own release gate had to open roadmap.sqlite directly, which
// makes a release check depend on the schema rather than on the interface.
TEST(RoadmapWriteHalf, Ants4715ShippedWindowNarrowsTheListPath) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    const QString root = seedMigrated(guard, tmp, fixture(), &projectId);
    ASSERT_FALSE(root.isEmpty());

    RemoteControl rc(nullptr);
    const QJsonObject added =
        rc.cmdRoadmapLogAppendForTest(
              appendReq(root, QStringLiteral("A bullet that ships.")))
            .object();
    ASSERT_TRUE(added.value(QStringLiteral("ok")).toBool());
    const QString shippedId = added.value(QStringLiteral("id")).toString();
    ASSERT_FALSE(shippedId.isEmpty());

    const QJsonObject kept =
        rc.cmdRoadmapLogAppendForTest(
              appendReq(root, QStringLiteral("A bullet that stays open.")))
            .object();
    ASSERT_TRUE(kept.value(QStringLiteral("ok")).toBool());
    const QString openId = kept.value(QStringLiteral("id")).toString();
    ASSERT_FALSE(openId.isEmpty());

    QJsonObject flip;
    flip[QStringLiteral("caller_cwd")] = root;
    flip[QStringLiteral("op")]         = QStringLiteral("flip");
    flip[QStringLiteral("id")]         = shippedId;
    flip[QStringLiteral("to_status")]  = QStringLiteral("shipped");
    // Pinned, so no midnight falls between the flip and the query; in the
    // future, so a ship date read from the real clock falls outside.
    const QDate pinned(2099, 6, 15);
    const auto unpin = qScopeGuard([] { RoadmapClock::setTodayForTest(QDate()); });
    RoadmapClock::setTodayForTest(pinned);
    ASSERT_TRUE(rc.cmdRoadmapLogFlipForTest(flip)
                    .object()
                    .value(QStringLiteral("ok"))
                    .toBool());

    const QString today = pinned.toString(QStringLiteral("yyyy-MM-dd"));
    const auto idsOf = [](const QJsonObject &env) {
        QStringList ids;
        for (const auto &v : env.value(QStringLiteral("bullets")).toArray())
            ids << v.toObject().value(QStringLiteral("id")).toString();
        return ids;
    };

    // The window containing today's flip.
    QJsonObject req;
    req[QStringLiteral("caller_cwd")]    = root;
    req[QStringLiteral("shipped_since")] = today;
    const QJsonObject win = rc.cmdRoadmapQuery(req).object();
    ASSERT_TRUE(win.value(QStringLiteral("ok")).toBool())
        << "code=" << win.value(QStringLiteral("code")).toString().toStdString();

    const QStringList got = idsOf(win);
    EXPECT_TRUE(got.contains(shippedId))
        << "the item flipped today must fall inside a window starting today";
    EXPECT_FALSE(got.contains(openId))
        << "an item that never shipped carries no ship date and cannot fall "
           "in any window";
    EXPECT_GE(win.value(QStringLiteral("shipped_in_window")).toInt(), 1)
        << "the store's own count ships beside the rows, so an id the store "
           "dated but the file lacks stays visible — which is the gap a "
           "release audit is hunting";

    // Half-open at the top: `today` as the EXCLUSIVE bound must exclude what
    // shipped today. That property is what lets two adjacent windows tile
    // without double-counting a boundary date.
    QJsonObject before;
    before[QStringLiteral("caller_cwd")]    = root;
    before[QStringLiteral("shipped_until")] = today;
    const QJsonObject none = rc.cmdRoadmapQuery(before).object();
    ASSERT_TRUE(none.value(QStringLiteral("ok")).toBool());
    EXPECT_FALSE(idsOf(none).contains(shippedId))
        << "an inclusive upper bound would count today's ship in this window "
           "AND in the next one";

    // Refused rather than ignored where the branch that would honour it is not
    // the branch that runs.
    QJsonObject combo;
    combo[QStringLiteral("caller_cwd")]    = root;
    combo[QStringLiteral("id")]            = shippedId;
    combo[QStringLiteral("shipped_since")] = today;
    const QJsonObject bad = rc.cmdRoadmapQuery(combo).object();
    EXPECT_FALSE(bad.value(QStringLiteral("ok")).toBool());
    EXPECT_EQ(bad.value(QStringLiteral("code")).toString(),
              QStringLiteral("bad_mode_combo"))
        << "a silently ignored window returns something that looks like a "
           "release list and is not one";

    // ANTS-6730 — version= answers on the section path too, which never
    // applies the window.
    QJsonObject byVersion;
    byVersion[QStringLiteral("caller_cwd")]    = root;
    byVersion[QStringLiteral("version")]       = QStringLiteral("0.1.0");
    byVersion[QStringLiteral("shipped_since")] = today;
    const QJsonObject versionCombo = rc.cmdRoadmapQuery(byVersion).object();
    EXPECT_FALSE(versionCombo.value(QStringLiteral("ok")).toBool());
    EXPECT_EQ(versionCombo.value(QStringLiteral("code")).toString(),
              QStringLiteral("bad_mode_combo"))
        << "version= takes the section path, where the window is not applied";

    // A malformed date is refused, not quietly read as "no window".
    QJsonObject junk;
    junk[QStringLiteral("caller_cwd")]    = root;
    junk[QStringLiteral("shipped_since")] = QStringLiteral("last Tuesday");
    const QJsonObject badDate = rc.cmdRoadmapQuery(junk).object();
    EXPECT_FALSE(badDate.value(QStringLiteral("ok")).toBool());
    EXPECT_EQ(badDate.value(QStringLiteral("code")).toString(),
              QStringLiteral("bad_args"));
}

// ANTS-4614 — op:"render" publishes the store with no semantic change.
//
// roadmap_migrate reports markdown_rewritten:false honestly (ANTS-4482) and
// nothing owned the doing half: the canonical re-render landed only on the next
// semantic write. On LottoTracker that was not cosmetic — the file carried two
// id dialects the store would normalise, so a wanted normalisation sat
// undelivered. The only route was to invent a semantic write purely as a render
// trigger, which pollutes the roadmap with a bullet nobody wanted, and the
// migration stayed unverifiable from the repo side: a clean git status after
// migrating is indistinguishable from the migration never having run.
TEST(RoadmapWriteHalf, Ants4614RenderPublishesWithoutASemanticWrite) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    const QString root = seedMigrated(guard, tmp, fixture(), &projectId);
    ASSERT_FALSE(root.isEmpty());
    const QString roadmap = root + QStringLiteral("/ROADMAP.md");

    // Straight after migration the file is still the author's bytes — the
    // migration computed a normalisation and could not land it.
    const QByteArray before = readAll(roadmap);
    ASSERT_FALSE(before.isEmpty());

    RemoteControl rc(nullptr);
    QJsonObject r;
    r[QStringLiteral("caller_cwd")] = root;
    r[QStringLiteral("op")]         = QStringLiteral("render");
    const QJsonObject env = rc.cmdRoadmapLogRenderForTest(r).object();

    ASSERT_TRUE(env.value(QStringLiteral("ok")).toBool())
        << "code=" << env.value(QStringLiteral("code")).toString().toStdString()
        << " error=" << env.value(QStringLiteral("error")).toString().toStdString();
    EXPECT_EQ(env.value(QStringLiteral("op")).toString(), QStringLiteral("render"));
    EXPECT_FALSE(env.value(QStringLiteral("files_written")).toArray().isEmpty())
        << "ANTS-4614: the publish must name what it wrote";
    EXPECT_GT(env.value(QStringLiteral("items_rendered")).toInt(), 0);
    EXPECT_GT(env.value(QStringLiteral("bytes_written")).toDouble(), 0.0)
        << "ANTS-4614: the caller needs to see the render landed without "
           "re-reading the file";

    // The artefact: the file really changed, and it changed into the store's
    // own render. Without this the op could report success having done nothing,
    // which is the state it was filed to end.
    EXPECT_NE(readAll(roadmap), before)
        << "ANTS-4614: the normalisation must actually land";

    // And no bullet was invented to trigger it. That is the whole point: the
    // workaround this replaces added a roadmap item nobody wanted. The fixture
    // carries two, and after the publish it must still carry exactly two.
    auto store = openStore(RoadmapStore::Access::Interactive);
    ASSERT_NE(store, nullptr);
    QString err;
    const auto items = store->readItems(projectId, &err);
    ASSERT_TRUE(items.has_value()) << err.toStdString();
    EXPECT_EQ(items->size(), 2)
        << "ANTS-4614: render must add no items — it is not a semantic write";
}

// ANTS-4614 — idempotence. The second render publishes the same bytes and
// reports no drift, which is what makes the op safe to reach for: a caller who
// is unsure whether the file is current can just run it.
TEST(RoadmapWriteHalf, Ants4614SecondRenderIsQuiet) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    const QString root = seedMigrated(guard, tmp, fixture(), &projectId);
    ASSERT_FALSE(root.isEmpty());
    const QString roadmap = root + QStringLiteral("/ROADMAP.md");

    RemoteControl rc(nullptr);
    QJsonObject r;
    r[QStringLiteral("caller_cwd")] = root;
    r[QStringLiteral("op")]         = QStringLiteral("render");
    ASSERT_TRUE(rc.cmdRoadmapLogRenderForTest(r).object()
                    .value(QStringLiteral("ok")).toBool());
    const QByteArray settled = readAll(roadmap);

    const QJsonObject again = rc.cmdRoadmapLogRenderForTest(r).object();
    ASSERT_TRUE(again.value(QStringLiteral("ok")).toBool());
    EXPECT_FALSE(again.value(QStringLiteral("publish_overwrote_file_text")).toBool())
        << "ANTS-4614: a render over the store's own output discards nothing";
    EXPECT_EQ(readAll(roadmap), settled)
        << "ANTS-4614: the render is idempotent";
}

// ANTS-4614 — dry_run previews and writes nothing. ANTS-4463's tense rule
// reaches this op like every other: a past-tense name IS the assertion, so a
// preview must not carry one.
TEST(RoadmapWriteHalf, Ants4614DryRunPreviewsAndWritesNothing) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    const QString root = seedMigrated(guard, tmp, fixture(), &projectId);
    ASSERT_FALSE(root.isEmpty());
    const QString roadmap = root + QStringLiteral("/ROADMAP.md");
    const QByteArray before = readAll(roadmap);

    RemoteControl rc(nullptr);
    QJsonObject r;
    r[QStringLiteral("caller_cwd")] = root;
    r[QStringLiteral("op")]         = QStringLiteral("render");
    r[QStringLiteral("dry_run")]    = true;
    const QJsonObject env = rc.cmdRoadmapLogRenderForTest(r).object();

    ASSERT_TRUE(env.value(QStringLiteral("ok")).toBool());
    EXPECT_TRUE(env.value(QStringLiteral("dry_run")).toBool());
    EXPECT_FALSE(env.value(QStringLiteral("would_write")).toArray().isEmpty())
        << "ANTS-4614: a preview must still say what it WOULD write";
    EXPECT_FALSE(env.contains(QStringLiteral("files_written")))
        << "ANTS-4463: no past-tense field on a preview";
    EXPECT_FALSE(env.contains(QStringLiteral("bytes_written")))
        << "ANTS-4463: no bytes were written, so the assertion must be absent";
    EXPECT_EQ(readAll(roadmap), before)
        << "ANTS-4614: a preview must leave the file byte-identical";
}

// ANTS-4615 — one count cannot be acted on. A status flip that changed nothing
// reported discarded_edit_lines:84; of those, the overwhelming majority were 24
// bullets moving from an older bold-id form to the canonical bracketed one, and
// ONE was a sentence that no longer exists anywhere in the file. A single number
// mixing the two trains callers to wave the flag through, which the reporter
// says is what nearly happened.
//
// This does NOT suppress anything — ANTS-4462's case above is explicit that
// deciding which differences are cosmetic is a judgement this check should not
// invent, and `discarded_edit_lines` keeps counting every drifted line in both
// directions. What is added is a BREAKDOWN of the file's own lines plus the
// lost text itself, so the caller can act instead of guessing.
TEST(RoadmapWriteHalf, Ants4615SplitsRestyledFromLostText) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    const QString root = seedMigrated(guard, tmp, fixture(), &projectId);
    ASSERT_FALSE(root.isEmpty());
    const QString roadmap = root + QStringLiteral("/ROADMAP.md");

    RemoteControl rc(nullptr);
    // Canonicalise first, so the migration's own normalisation is spent and
    // this case measures only what it plants.
    ASSERT_TRUE(rc.cmdRoadmapLogAppendForTest(
        appendReq(root, QStringLiteral("A settling bullet."))).object()
        .value(QStringLiteral("ok")).toBool());

    QByteArray hand = readAll(roadmap);
    ASSERT_FALSE(hand.isEmpty());

    // (a) RESTYLED — the same bullet in an older id dialect. Every word of it
    //     survives into the render; only the styling differs. This is the class
    //     that made up 24 of the reporter's 84.
    const QByteArray canonical = "- \xF0\x9F\x93\x8B [DEMO-0008] **A settling bullet.**";
    const QByteArray restyled  = "- TODO **DEMO-0008** A settling bullet.";
    ASSERT_TRUE(hand.contains(canonical))
        << "precondition: the render's canonical bullet form was not found";
    hand.replace(canonical, restyled);

    // (b) LOST — a sentence that exists only in the file. This is the one line
    //     out of 84 that actually mattered, and the one a caller must see.
    const QByteArray lost =
        "> A hand-written sentence that exists nowhere in the store.\n";
    const int cut = hand.indexOf('\n');
    ASSERT_GT(cut, 0);
    hand.insert(cut + 1, lost);
    ASSERT_TRUE(writeFile(roadmap, hand));

    const QJsonObject env = rc.cmdRoadmapLogAppendForTest(
        appendReq(root, QStringLiteral("A bullet after the hand-edits."))).object();
    ASSERT_TRUE(env.value(QStringLiteral("ok")).toBool());
    ASSERT_TRUE(env.value(QStringLiteral("publish_overwrote_file_text")).toBool())
        << "precondition: both hand-edits should have registered as drift";

    // The total is unchanged in meaning — still every drifted line, both
    // directions. ANTS-4462's contract is not narrowed by this item.
    EXPECT_GE(env.value(QStringLiteral("discarded_edit_lines")).toInt(), 2);

    // The split. `discarded_text_lines` is the number to act on.
    EXPECT_GE(env.value(QStringLiteral("discarded_restyled_lines")).toInt(), 1)
        << "ANTS-4615: the id-dialect line's text survives; it is restyling";
    EXPECT_EQ(env.value(QStringLiteral("discarded_text_lines")).toInt(), 1)
        << "ANTS-4615: exactly one line's text does not survive — if restyling "
           "leaks into this count the field is as unusable as the single total";
    EXPECT_EQ(env.value(QStringLiteral("discard_reason")).toString(),
              QStringLiteral("text_lost"))
        << "ANTS-4957: lost text outranks the restyle beside it";

    // And the lost text is NAMED. A count alone still leaves the caller
    // grepping for a sentence they have to remember writing, which is how
    // ANTS-4596 was found.
    const QJsonArray text = env.value(QStringLiteral("discarded_text")).toArray();
    ASSERT_EQ(text.size(), 1) << "ANTS-4615: the lost line must be reported";
    EXPECT_TRUE(text.at(0).toString().contains(
        QStringLiteral("exists nowhere in the store")))
        << "got: " << text.at(0).toString().toStdString();
}

// ANTS-5327 — a REFLOW is not lost text. Vestige and RetroArch each saw
// hundreds of text_lost lines on a file whose every word survived: the render
// splits a head line carrying its body into head plus continuation, so no one
// render line matches the file's line. Here the file joins a bullet's head to
// its continuation, which is the same shape from the other side. A sentence
// that exists nowhere in the store stays beside it as the control.
TEST(RoadmapWriteHalf, Ants5327CountsAReflowAsRestyledNotLost) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    const QString root = seedMigrated(guard, tmp, fixture(), &projectId);
    ASSERT_FALSE(root.isEmpty());
    const QString roadmap = root + QStringLiteral("/ROADMAP.md");

    RemoteControl rc(nullptr);
    ASSERT_TRUE(rc.cmdRoadmapLogAppendForTest(
        appendReq(root, QStringLiteral("A settling bullet."))).object()
        .value(QStringLiteral("ok")).toBool());

    QByteArray hand = readAll(roadmap);
    const QByteArray head = "- \xF0\x9F\x93\x8B [DEMO-0008] **A settling bullet.**";
    const int h = hand.indexOf(head);
    ASSERT_GE(h, 0) << "precondition: the canonical bullet was not found";
    const int eol = hand.indexOf('\n', h);
    ASSERT_GT(eol, h);
    int next = eol + 1;
    while (next < hand.size() && hand.at(next) == ' ') ++next;
    ASSERT_NE(hand.at(next), '\n') << "precondition: the bullet has no continuation";
    hand.replace(eol, next - eol, " ");   // head and continuation on one line

    const int cut = hand.indexOf('\n');
    ASSERT_GT(cut, 0);
    hand.insert(cut + 1,
        "> A hand-written sentence that exists nowhere in the store.\n");
        // Two words that occur in the render, apart from the run above: too short
    // a match to excuse, so this line is lost text.
    hand += "\n> shipped item\n";
ASSERT_TRUE(writeFile(roadmap, hand));

    const QJsonObject env = rc.cmdRoadmapLogAppendForTest(
        appendReq(root, QStringLiteral("A bullet after the reflow."))).object();
    ASSERT_TRUE(env.value(QStringLiteral("ok")).toBool());
    ASSERT_TRUE(env.value(QStringLiteral("publish_overwrote_file_text")).toBool());
    EXPECT_GE(env.value(QStringLiteral("discarded_restyled_lines")).toInt(), 1)
        << "ANTS-5327: the joined line's words all survive into the render";
    EXPECT_EQ(env.value(QStringLiteral("discarded_text_lines")).toInt(), 2)
        << "ANTS-5327: only the planted sentence is lost; the reflow is not";
    const QJsonArray text = env.value(QStringLiteral("discarded_text")).toArray();
    ASSERT_EQ(text.size(), 2);
    EXPECT_TRUE(text.at(1).toString().contains(QStringLiteral("shipped item")))
        << "got: " << text.at(1).toString().toStdString();
    EXPECT_TRUE(text.at(0).toString().contains(
        QStringLiteral("exists nowhere in the store")))
        << "got: " << text.at(0).toString().toStdString();
}

// ANTS-5286 — a line with no letter or digit holds no text, so it is not
// `discarded_text`: a convert refuses on that count now, and a `***` rule it
// drops would otherwise refuse every such convert. The sentence is the control.
TEST(RoadmapWriteHalf, Ants5286LineWithoutTextIsNotLostText) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    const QString root = seedMigrated(guard, tmp, fixture(), &projectId);
    ASSERT_FALSE(root.isEmpty());
    const QString roadmap = root + QStringLiteral("/ROADMAP.md");

    RemoteControl rc(nullptr);
    ASSERT_TRUE(rc.cmdRoadmapLogAppendForTest(
        appendReq(root, QStringLiteral("A settling bullet."))).object()
        .value(QStringLiteral("ok")).toBool());

    QByteArray hand = readAll(roadmap);
    const int cut = hand.indexOf('\n');
    ASSERT_GT(cut, 0);
    hand.insert(cut + 1,
        "***\n> A hand-written sentence that exists nowhere in the store.\n");
    ASSERT_TRUE(writeFile(roadmap, hand));

    const QJsonObject env = rc.cmdRoadmapLogAppendForTest(
        appendReq(root, QStringLiteral("A bullet after the rule."))).object();
    ASSERT_TRUE(env.value(QStringLiteral("ok")).toBool());
    EXPECT_EQ(env.value(QStringLiteral("discarded_text_lines")).toInt(), 1)
        << "ANTS-5286: `***` carries no text and must not count as lost";
    const QJsonArray text = env.value(QStringLiteral("discarded_text")).toArray();
    ASSERT_EQ(text.size(), 1);
    EXPECT_TRUE(text.at(0).toString().contains(
        QStringLiteral("exists nowhere in the store")))
        << "got: " << text.at(0).toString().toStdString();
}

// ANTS-4615 — the named lines are capped at 20, and the cap says so.
TEST(RoadmapWriteHalf, Ants4615CapsTheNamedLostLines) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    const QString root = seedMigrated(guard, tmp, fixture(), &projectId);
    ASSERT_FALSE(root.isEmpty());
    const QString roadmap = root + QStringLiteral("/ROADMAP.md");

    RemoteControl rc(nullptr);
    ASSERT_TRUE(rc.cmdRoadmapLogAppendForTest(
        appendReq(root, QStringLiteral("A settling bullet."))).object()
        .value(QStringLiteral("ok")).toBool());

    QByteArray hand = readAll(roadmap);
    const int cut = hand.indexOf('\n');
    ASSERT_GT(cut, 0);
    QByteArray lost;
    for (int i = 0; i < 21; ++i)
        lost += "> Hand-written sentence number " + QByteArray::number(i)
              + " that exists nowhere.\n";
    hand.insert(cut + 1, lost);
    ASSERT_TRUE(writeFile(roadmap, hand));

    const QJsonObject env = rc.cmdRoadmapLogAppendForTest(
        appendReq(root, QStringLiteral("A bullet after the hand-edits."))).object();
    ASSERT_TRUE(env.value(QStringLiteral("ok")).toBool());
    EXPECT_EQ(env.value(QStringLiteral("discarded_text_lines")).toInt(), 21);
    EXPECT_EQ(env.value(QStringLiteral("discarded_text")).toArray().size(), 20);
    EXPECT_TRUE(env.value(QStringLiteral("discarded_text_truncated")).toBool());
}

// ANTS-4614 — a file-served project has no store to publish from, so render
// refuses instead of reporting a publish it did not make.
TEST(RoadmapWriteHalf, Ants4614RenderRefusesAFileServedProject) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    guard.setEnv("XDG_DATA_HOME",
                 QDir(tmp.path()).filePath(QStringLiteral("xdg")).toUtf8());
    const QString root = QDir(tmp.path()).filePath(QStringLiteral("proj"));
    const QString roadmap = root + QStringLiteral("/ROADMAP.md");
    ASSERT_TRUE(writeFile(roadmap, fixture()));

    RemoteControl rc(nullptr);
    QJsonObject r;
    r[QStringLiteral("caller_cwd")] = root;
    r[QStringLiteral("op")]         = QStringLiteral("render");
    const QJsonObject env = rc.cmdRoadmapLogRenderForTest(r).object();

    EXPECT_FALSE(env.value(QStringLiteral("ok")).toBool());
    EXPECT_EQ(env.value(QStringLiteral("code")).toString(),
              QStringLiteral("project_not_registered"))
        << QJsonDocument(env).toJson().toStdString();
    EXPECT_EQ(readAll(roadmap), fixture());
}

// ANTS-4839 — whose text is it? A project keeping a frozen branch sees a large
// `text_lost` figure on an ordinary one-item write, because the file there is
// an older publication of this same store. The fields were honest and
// unreadable, so a caller who does not know that commits a large unrelated
// diff into whatever change they were making.
//
// The hint narrows the population without claiming safety. That second half is
// the point: a hand-edited BODY belongs to a known bullet and lands in the same
// count, so a reassurance here would be ANTS-4522's failure in a new place.
TEST(RoadmapWriteHalf, Ants4839LostTextHintNamesTheStoreWithoutClaimingSafety) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    const QString root = seedMigrated(guard, tmp, fixture(), &projectId);
    ASSERT_FALSE(root.isEmpty());
    const QString roadmap = root + QStringLiteral("/ROADMAP.md");

    RemoteControl rc(nullptr);
    // A clean write drifts nothing, so it must carry no hint at all: a hint on
    // every write is a hint nobody reads.
    const QJsonObject clean = rc.cmdRoadmapLogAppendForTest(
        appendReq(root, QStringLiteral("A settling bullet."))).object();
    ASSERT_TRUE(clean.value(QStringLiteral("ok")).toBool());
    EXPECT_FALSE(clean.contains(QStringLiteral("discard_hint")))
        << "the hint must ride the lost-text arm only";

    // Plant a line that exists only in the file, which is what scores as lost.
    QByteArray hand = readAll(roadmap);
    ASSERT_FALSE(hand.isEmpty());
    const QByteArray lost =
        "> A hand-written sentence that exists nowhere in the store.\n";
    const int cut = hand.indexOf('\n');
    ASSERT_GT(cut, 0);
    hand.insert(cut + 1, lost);
    ASSERT_TRUE(writeFile(roadmap, hand));

    const QJsonObject env = rc.cmdRoadmapLogAppendForTest(
        appendReq(root, QStringLiteral("A bullet after the hand-edit."))).object();
    ASSERT_TRUE(env.value(QStringLiteral("ok")).toBool());
    ASSERT_GT(env.value(QStringLiteral("discarded_text_lines")).toInt(), 0)
        << "precondition: the planted line should score as lost text";

    const QString hint = env.value(QStringLiteral("discard_hint")).toString();
    ASSERT_FALSE(hint.isEmpty()) << "ANTS-4839: lost text must carry the hint";
    // Rendering first would lose the same text, so no hint may suggest it.
    EXPECT_FALSE(env.contains(QStringLiteral("drift_hint")));

    // It names WHY the claim is exact rather than a guess: the guard that would
    // have refused the write is what proves every id is known.
    EXPECT_TRUE(hint.contains(QStringLiteral("render_would_drop")))
        << "got: " << hint.toStdString();

    // And it refuses to say the write was safe. If this assertion is ever
    // relaxed the hint becomes the thing it was written to prevent.
    EXPECT_TRUE(hint.contains(QStringLiteral("does NOT follow")))
        << "the hint must not claim nothing was lost; got: "
        << hint.toStdString();
    EXPECT_TRUE(hint.contains(QStringLiteral("discarded_backup_paths")))
        << "the hint must point at where the overwritten file was kept";
}

// ANTS-4695 — a punctuation-only change to the author's own prose is neither
// a dialect restyle nor lost text, and lumping it into `restyled` is what let
// a render report `discarded_text_lines: 0` while every Layman line in the
// file was about to change. The Layman: parse drops one trailing period by
// design (ANTS-1154 INV-4), so a project whose Layman lines were hand-authored
// with periods hits this on its first render — thirty of thirty, in the report.
TEST(RoadmapWriteHalf, Ants4695CountsRepunctuationApartFromRestyling) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    const QString root = seedMigrated(guard, tmp, fixture(), &projectId);
    ASSERT_FALSE(root.isEmpty());
    const QString roadmap = root + QStringLiteral("/ROADMAP.md");

    RemoteControl rc(nullptr);
    // Store a Layman value with NO terminal period. That is the state a
    // MIGRATED project is left in: the markdown parse chops one trailing
    // period on the way into the column (ANTS-1154 INV-4), so an author who
    // wrote "…is normal." has "…is normal" stored. Setting it directly is the
    // same end state without depending on the migration fixture's prose.
    QJsonObject req = appendReq(root, QStringLiteral("A settling bullet."));
    req[QStringLiteral("layman")] = QStringLiteral("A new thing");
    ASSERT_TRUE(rc.cmdRoadmapLogAppendForTest(req).object()
        .value(QStringLiteral("ok")).toBool());

        {
        QJsonObject q;
        q[QStringLiteral("caller_cwd")] = root;
        q[QStringLiteral("check_sync")] = true;
        EXPECT_FALSE(rc.cmdRoadmapQuery(q).object().contains(QStringLiteral("drift_repunctuated")));
    }
QByteArray hand = readAll(roadmap);
    ASSERT_FALSE(hand.isEmpty());

    // ANTS-4955 — the render writes the stop back, so the published line ends
    // in one although the column does not.
    const QByteArray rendered = "**Layman:** A new thing.";
    ASSERT_TRUE(hand.contains(rendered + "\n"))
        << "precondition: the render's Layman line was not found";

    // Now the author's own file, which ends the sentence differently.
    hand.replace(rendered + "\n", "**Layman:** A new thing!\n");
    ASSERT_TRUE(writeFile(roadmap, hand));

    {
        QJsonObject q;
        q[QStringLiteral("caller_cwd")] = root;
        q[QStringLiteral("check_sync")] = true;
        const QJsonObject s = rc.cmdRoadmapQuery(q).object();
        EXPECT_GE(s.value(QStringLiteral("drift_repunctuated")).toInt(), 1)
            << QJsonDocument(s).toJson().toStdString();
    }

    const QJsonObject env = rc.cmdRoadmapLogAppendForTest(
        appendReq(root, QStringLiteral("A bullet after the hand-edit."))).object();
    ASSERT_TRUE(env.value(QStringLiteral("ok")).toBool());
    ASSERT_TRUE(env.value(QStringLiteral("publish_overwrote_file_text")).toBool())
        << "precondition: the period should have registered as drift";

    EXPECT_GE(env.value(QStringLiteral("discarded_repunctuated_lines")).toInt(), 1)
        << "ANTS-4695: a terminal-punctuation change must be counted, and "
           "counted as its own thing";

    // The two claims either side of it are unchanged, and that is the point:
    // `discarded_text_lines: 0` must keep meaning "your text is untouched".
    EXPECT_EQ(env.value(QStringLiteral("discarded_text_lines")).toInt(), 0)
        << "ANTS-4695: punctuation is not lost prose";
    EXPECT_EQ(env.value(QStringLiteral("discarded_restyled_lines")).toInt(), 0)
        << "ANTS-4695: nor is it a dialect restyle — if it leaks back into "
           "that count the caller is where they started";
    EXPECT_EQ(env.value(QStringLiteral("discard_reason")).toString(),
              QStringLiteral("punctuation")) << "ANTS-4957";
}

// ANTS-4957 — a file the render only restyles (an older render, or one
// restored from git) loses nothing. The flag still fires, and the reason says
// it is safe, so a caller previewing a recovery is not told it discards edits.
TEST(RoadmapWriteHalf, Ants4957RestyleOnlyDriftSaysSo) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    const QString root = seedMigrated(guard, tmp, fixture(), &projectId);
    ASSERT_FALSE(root.isEmpty());
    const QString roadmap = root + QStringLiteral("/ROADMAP.md");

    RemoteControl rc(nullptr);
    ASSERT_TRUE(rc.cmdRoadmapLogAppendForTest(
        appendReq(root, QStringLiteral("A settling bullet."))).object()
        .value(QStringLiteral("ok")).toBool());
    QByteArray hand = readAll(roadmap);
    const QByteArray canonical = "- \xF0\x9F\x93\x8B [DEMO-0008] **A settling bullet.**";
    ASSERT_TRUE(hand.contains(canonical));
    hand.replace(canonical, "- TODO **DEMO-0008** A settling bullet.");
    ASSERT_TRUE(writeFile(roadmap, hand));

    QJsonObject dry = appendReq(root, QStringLiteral("A bullet after the restyle."));
    dry[QStringLiteral("dry_run")] = true;
    const QJsonObject env = rc.cmdRoadmapLogAppendForTest(dry).object();
    ASSERT_TRUE(env.value(QStringLiteral("would_overwrite_file_text")).toBool());
    EXPECT_EQ(env.value(QStringLiteral("would_discard_reason")).toString(),
              QStringLiteral("restyle_only"));
}

// ANTS-4965 — a whitespace-only change is structure: an indent or an aligned
// column the render flattens. It used to count as restyling, the same number a
// benign dialect rewrite produces, so a preview that was about to destroy a
// nested list read as safe.
TEST(RoadmapWriteHalf, Ants4965CountsWhitespaceChangesAsStructure) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    const QString root = seedMigrated(guard, tmp, fixture(), &projectId);
    ASSERT_FALSE(root.isEmpty());
    const QString roadmap = root + QStringLiteral("/ROADMAP.md");

    RemoteControl rc(nullptr);
    QJsonObject req = appendReq(root, QStringLiteral("A settling bullet."));
    req[QStringLiteral("layman")] = QStringLiteral("A new thing");
    ASSERT_TRUE(rc.cmdRoadmapLogAppendForTest(req).object()
        .value(QStringLiteral("ok")).toBool());

        {
        QJsonObject q;
        q[QStringLiteral("caller_cwd")] = root;
        q[QStringLiteral("check_sync")] = true;
        EXPECT_FALSE(rc.cmdRoadmapQuery(q).object().contains(QStringLiteral("drift_restructured")));
    }
QByteArray hand = readAll(roadmap);
    const QByteArray rendered = "  **Layman:** A new thing.\n";
    ASSERT_TRUE(hand.contains(rendered)) << "precondition: the Layman line was not found";
    // The same characters, nested one level deeper, as a hand-indented list is.
    hand.replace(rendered, "      **Layman:**   A new thing.\n");
    ASSERT_TRUE(writeFile(roadmap, hand));

    {
        QJsonObject q;
        q[QStringLiteral("caller_cwd")] = root;
        q[QStringLiteral("check_sync")] = true;
        const QJsonObject s = rc.cmdRoadmapQuery(q).object();
        EXPECT_GE(s.value(QStringLiteral("drift_restructured")).toInt(), 1)
            << QJsonDocument(s).toJson().toStdString();
    }

    QJsonObject dry = appendReq(root, QStringLiteral("A bullet after the hand-edit."));
    dry[QStringLiteral("dry_run")] = true;
    const QJsonObject env = rc.cmdRoadmapLogAppendForTest(dry).object();
    ASSERT_TRUE(env.value(QStringLiteral("ok")).toBool());
    ASSERT_TRUE(env.value(QStringLiteral("would_overwrite_file_text")).toBool());
    EXPECT_EQ(env.value(QStringLiteral("would_discard_structure_lines")).toInt(), 1)
        << "ANTS-4965: a whitespace-only change must be counted as structure";
    EXPECT_EQ(env.value(QStringLiteral("would_discard_restyled_lines")).toInt(), 0)
        << "ANTS-4965: and not as a restyle, where it looked benign";
    EXPECT_EQ(env.value(QStringLiteral("would_discard_text_lines")).toInt(), 0);
    // ANTS-4957 — one key names the worst thing at stake.
    EXPECT_EQ(env.value(QStringLiteral("would_discard_reason")).toString(),
              QStringLiteral("structure"));
}

// ANTS-4615 — the quiet case. A healthy write must not start emitting the new
// fields: a breakdown present on every write is a breakdown nobody reads, which
// is the failure mode the item is about in the first place.
TEST(RoadmapWriteHalf, Ants4615BreakdownRidesOnTheTrueArmOnly) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    const QString root = seedMigrated(guard, tmp, fixture(), &projectId);
    ASSERT_FALSE(root.isEmpty());

    RemoteControl rc(nullptr);
    ASSERT_TRUE(rc.cmdRoadmapLogAppendForTest(
        appendReq(root, QStringLiteral("A settling bullet."))).object()
        .value(QStringLiteral("ok")).toBool());

    const QJsonObject clean = rc.cmdRoadmapLogAppendForTest(
        appendReq(root, QStringLiteral("A clean bullet."))).object();
    ASSERT_TRUE(clean.value(QStringLiteral("ok")).toBool());
    ASSERT_FALSE(clean.value(QStringLiteral("publish_overwrote_file_text")).toBool())
        << "precondition: the second write should be clean";
    EXPECT_FALSE(clean.contains(QStringLiteral("discarded_text_lines")));
    EXPECT_FALSE(clean.contains(QStringLiteral("discarded_restyled_lines")));
    EXPECT_FALSE(clean.contains(QStringLiteral("discarded_text")));
}

// A preview reports what the real call WOULD discard, in the future tense.
//
// ANTS-4463 settled the rule for this envelope: a past-tense name IS the
// assertion, so a dry run must not carry one. The same rule reaches these two
// fields — and a preview is exactly where a caller most wants the warning,
// because it is the call made before deciding whether to write at all.
TEST(RoadmapWriteHalf, Ants4462DryRunUsesTheFutureTense) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    const QString root = seedMigrated(guard, tmp, fixture(), &projectId);
    ASSERT_FALSE(root.isEmpty());
    const QString roadmap = root + QStringLiteral("/ROADMAP.md");

    QByteArray hand = readAll(roadmap);
    ASSERT_FALSE(hand.isEmpty());
    const int cut = hand.indexOf('\n');
    ASSERT_GT(cut, 0);
    hand.insert(cut + 1, "> A line no verb can write.\n");
    ASSERT_TRUE(writeFile(roadmap, hand));

    RemoteControl rc(nullptr);
    QJsonObject req = appendReq(root, QStringLiteral("A previewed bullet."));
    req[QStringLiteral("dry_run")] = true;
    const QJsonObject dry = rc.cmdRoadmapLogAppendForTest(req).object();

    ASSERT_TRUE(dry.value(QStringLiteral("ok")).toBool())
        << "precondition: code=" << dry.value(QStringLiteral("code")).toString().toStdString();
    EXPECT_TRUE(dry.value(QStringLiteral("would_overwrite_file_text")).toBool())
        << "ANTS-4462: the preview is where the warning is worth most";
    EXPECT_GE(dry.value(QStringLiteral("would_discard_edit_lines")).toInt(), 1);
    EXPECT_FALSE(dry.contains(QStringLiteral("publish_overwrote_file_text")))
        << "ANTS-4463: a dry run discarded nothing, so it must not say it did";
    EXPECT_FALSE(dry.contains(QStringLiteral("discarded_edit_lines")));

    // And a preview writes nothing, so the hand-edit is still there.
    EXPECT_TRUE(readAll(roadmap).contains("> A line no verb can write."));
}

// ANTS-4984 — the old key named a cause (a hand edit) the check cannot know:
// a stale render or a store that fell behind looks the same. The key that says
// only what is measured replaced it, in both tenses. ANTS-5613 — after one
// release as an alias, the old pair is no longer emitted on any arm.
TEST(RoadmapWriteHalf, Ants4984OverwroteFileTextNamesWhatItMeasured) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    const QString root = seedMigrated(guard, tmp, fixture(), &projectId);
    ASSERT_FALSE(root.isEmpty());
    const QString roadmap = root + QStringLiteral("/ROADMAP.md");

    QByteArray hand = readAll(roadmap);
    const int cut = hand.indexOf('\n');
    ASSERT_GT(cut, 0);
    hand.insert(cut + 1, "> A line no verb can write.\n");
    ASSERT_TRUE(writeFile(roadmap, hand));

    RemoteControl rc(nullptr);
    QJsonObject req = appendReq(root, QStringLiteral("A previewed bullet."));
    req[QStringLiteral("dry_run")] = true;
    const QJsonObject dry = rc.cmdRoadmapLogAppendForTest(req).object();
    ASSERT_TRUE(dry.value(QStringLiteral("ok")).toBool());
    EXPECT_TRUE(dry.value(QStringLiteral("would_overwrite_file_text")).toBool())
        << "the preview names what it measured";
    EXPECT_FALSE(dry.contains(QStringLiteral("would_discard_external_edits")));
    EXPECT_FALSE(dry.contains(QStringLiteral("publish_overwrote_file_text")))
        << "ANTS-4463: a dry run overwrote nothing";

    const QJsonObject first = rc.cmdRoadmapLogAppendForTest(
        appendReq(root, QStringLiteral("A written bullet."))).object();
    ASSERT_TRUE(first.value(QStringLiteral("ok")).toBool());
    EXPECT_TRUE(first.value(QStringLiteral("publish_overwrote_file_text")).toBool());
    EXPECT_FALSE(first.contains(QStringLiteral("discarded_external_edits")));
    EXPECT_FALSE(first.contains(QStringLiteral("would_overwrite_file_text")));

    const QJsonObject clean = rc.cmdRoadmapLogAppendForTest(
        appendReq(root, QStringLiteral("A clean bullet."))).object();
    ASSERT_TRUE(clean.value(QStringLiteral("ok")).toBool());
    ASSERT_TRUE(clean.contains(QStringLiteral("publish_overwrote_file_text")))
        << "a checked clean write says false; absence means nobody looked";
    EXPECT_FALSE(clean.value(QStringLiteral("publish_overwrote_file_text")).toBool());
    EXPECT_FALSE(clean.contains(QStringLiteral("discarded_external_edits")));
}


// ------------------------------------------------------------- ANTS-4475 ----

// roadmap_log accepts changelog_log's spelling of the same act.
//
// The two sibling write verbs both append an entry to a Markdown record and
// name the op differently — `append` here, `add` there — and each already
// takes a batch variant under the OTHER convention's stem (append_batch /
// add_batch), which is what makes reaching for the wrong one natural rather
// than careless. A LocalWebServerManager session wrote both calls in one
// message and was refused on the spelling alone.
//
// Aliased on the ANTS-3698 precedent (roadmap_query takes `filter` for
// `status`). The reporter was explicit that the refusal itself was a GOOD one
// — it named the op, said it was unknown, and enumerated every valid value —
// so this is filed as cheap-to-fix, not as a defect in the error path.
//
// Driven through cmdRoadmapLog, NOT through the *ForTest seam: the alias lives
// in the op dispatch, and the seam enters BELOW it. A first cut of this test
// used the seam, passed against pre-fix source, and proved nothing — the
// dispatch it was meant to exercise was never reached.
TEST(RoadmapWriteHalf, Ants4475OpAliasAcceptsTheSiblingSpelling) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    const QString root = seedMigrated(guard, tmp, fixture(), &projectId);
    ASSERT_FALSE(root.isEmpty());

    RemoteControl rc(nullptr);

    // `add_batch` is the half that can be asserted all the way to a write:
    // append_batch is main-window-independent, so it completes under a
    // headless RemoteControl.
    QJsonObject one = appendReq(root, QStringLiteral("Filed under add_batch."));
    one.remove(QStringLiteral("op"));
    one.remove(QStringLiteral("caller_cwd"));
    one.remove(QStringLiteral("section"));
    QJsonArray bullets;
    bullets.append(one);

    QJsonObject batch;
    batch[QStringLiteral("caller_cwd")] = root;
    batch[QStringLiteral("op")]         = QStringLiteral("add_batch");
    batch[QStringLiteral("section")]    = QStringLiteral("work");
    batch[QStringLiteral("bullets")]    = bullets;
    const QJsonObject resp = rc.cmdRoadmapLog(batch).object();

    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << "ANTS-4475: `add_batch` is changelog_log's spelling of this same "
           "act and must not be refused; got code="
        << resp.value(QStringLiteral("code")).toString().toStdString()
        << " error=" << resp.value(QStringLiteral("error")).toString()
                            .toStdString();
    EXPECT_EQ(resp.value(QStringLiteral("applied_count")).toInt(), 1);

    // The alias is a way IN, never a second name to learn: the envelope keeps
    // reporting the canonical op, so nothing downstream learns the alias.
    EXPECT_EQ(resp.value(QStringLiteral("op")).toString(),
              QStringLiteral("append_batch"))
        << "ANTS-4475: echoing the alias back would teach it as a primary "
           "name and split the vocabulary this fix exists to converge";

    // The singular `add` reaches the append path too. It cannot complete under
    // a headless RemoteControl (that path needs a main window), so what is
    // asserted is that it is no longer turned away at the DISPATCH — pre-fix
    // this was bad_op_combo.
    QJsonObject single = appendReq(root, QStringLiteral("Filed under add."));
    single[QStringLiteral("op")] = QStringLiteral("add");
    const QJsonObject singleResp = rc.cmdRoadmapLog(single).object();
    EXPECT_NE(singleResp.value(QStringLiteral("code")).toString(),
              QStringLiteral("bad_op_combo"))
        << "ANTS-4475: `add` must route to the append path rather than being "
           "refused as an unknown op";
    // no_main is the append path's own refusal, so it got that far.
    EXPECT_EQ(singleResp.value(QStringLiteral("code")).toString(),
              QStringLiteral("no_main"));
}

// ANTS-4947 — three op:"annotate" calls in one session against one id, on a
// project whose file is already the store's own render. The reporter saw all
// three return ok, and the THIRD report publish_overwrote_file_text with
// discarded_text carrying note 2 verbatim: the file held a note the fresh
// render did not, so the store had lost a write its own envelope had confirmed.
// Nothing outside the store touched the file.
TEST(RoadmapWriteHalf, Ants4947SequentialAnnotatesKeepEveryNote) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    const QString root = seedMigrated(guard, tmp, fixture(), &projectId);
    ASSERT_FALSE(root.isEmpty());
    const QString roadmap = root + QStringLiteral("/ROADMAP.md");

    // Canonicalise first. A just-migrated file has never been rendered, so its
    // first write legitimately reports the migration's own normalisation
    // (Ants4462ReportsDiscardedExternalEdits step 1). The reported sequence ran
    // on a long-migrated project, so it starts from an already-rendered file.
    {
        RemoteControl rc(nullptr);
        const QJsonObject seed = rc.cmdRoadmapLogAppendForTest(
            appendReq(root, QStringLiteral("A canonicalising bullet."))).object();
        ASSERT_TRUE(seed.value(QStringLiteral("ok")).toBool());
    }

    const auto annotate = [&](const QString &note) {
        RemoteControl rc(nullptr);
        QJsonObject req;
        req[QStringLiteral("caller_cwd")] = root;
        req[QStringLiteral("op")]         = QStringLiteral("annotate");
        req[QStringLiteral("id")]         = QStringLiteral("DEMO-0007");
        req[QStringLiteral("note")]       = note;
        return rc.cmdRoadmapLogFlipForTest(req).object();
    };

    const QStringList notes = {
        QStringLiteral("Progress (2026-09-08): the first note."),
        QStringLiteral("Progress (2026-09-08): the second note."),
        QStringLiteral("Progress (2026-09-08): the third note."),
    };

    for (const QString &n : notes) {
        const QJsonObject r = annotate(n);
        ASSERT_TRUE(r.value(QStringLiteral("ok")).toBool())
            << "code=" << r.value(QStringLiteral("code")).toString().toStdString()
            << " error=" << r.value(QStringLiteral("error")).toString().toStdString();
        EXPECT_TRUE(r.value(QStringLiteral("note_appended")).toBool())
            << "the envelope claimed the note landed: " << n.toStdString();
        EXPECT_FALSE(r.value(QStringLiteral("publish_overwrote_file_text")).toBool())
            << "nothing outside the store touched this file, so a discard here "
               "is the verb overwriting a write it made itself; discarded_text="
            << QJsonDocument(r.value(QStringLiteral("discarded_text")).toArray())
                   .toJson(QJsonDocument::Compact).toStdString();
    }

    // The whole point: every confirmed note is still in the published file.
    const QByteArray published = readAll(roadmap);
    ASSERT_FALSE(published.isEmpty());
    for (const QString &n : notes)
        EXPECT_TRUE(published.contains(n.toUtf8()))
            << "a note the verb confirmed is absent from the file it published: "
            << n.toStdString();
}

// ANTS-4947, the lead the one-line tests above cannot reach: the report's
// discard was 32 lines, so the lost note was long and multi-line. Same
// sequence shape as the report — short, LONG, short — run twice: once with
// blank lines inside the long note, once with a line inside it opening on a
// trailer key, which ANTS-4549 reads as a declaration rather than prose.
TEST(RoadmapWriteHalf, Ants4947LongMultiParagraphNoteSurvives) {
    const auto runSequence = [](const QString &longNote, const char *label) {
        ants_test::XdgGuard guard;
        QTemporaryDir tmp;
        ASSERT_TRUE(tmp.isValid());
        qint64 projectId = 0;
        const QString root = seedMigrated(guard, tmp, fixture(), &projectId);
        ASSERT_FALSE(root.isEmpty());
        {
            RemoteControl rc(nullptr);
            ASSERT_TRUE(rc.cmdRoadmapLogAppendForTest(
                            appendReq(root, QStringLiteral("A canonicalising bullet.")))
                            .object().value(QStringLiteral("ok")).toBool());
        }
        const QStringList notes = {
            QStringLiteral("Progress (2026-09-08): the first note."),
            longNote,
            QStringLiteral("Progress (2026-09-08): the third note."),
        };
        for (const QString &n : notes) {
            RemoteControl rc(nullptr);
            QJsonObject req;
            req[QStringLiteral("caller_cwd")] = root;
            req[QStringLiteral("op")]         = QStringLiteral("annotate");
            req[QStringLiteral("id")]         = QStringLiteral("DEMO-0007");
            req[QStringLiteral("note")]       = n;
            const QJsonObject r = rc.cmdRoadmapLogFlipForTest(req).object();
            ASSERT_TRUE(r.value(QStringLiteral("ok")).toBool())
                << label << ": code="
                << r.value(QStringLiteral("code")).toString().toStdString()
                << " error=" << r.value(QStringLiteral("error")).toString().toStdString();
            EXPECT_FALSE(r.value(QStringLiteral("publish_overwrote_file_text")).toBool())
                << label << ": the verb discarded text it wrote itself; discarded_text="
                << QJsonDocument(r.value(QStringLiteral("discarded_text")).toArray())
                       .toJson(QJsonDocument::Compact).toStdString();
        }
        // Compare line by line: the render indents a body, so a multi-line
        // note is never one contiguous substring of the file.
        const QByteArray published = readAll(root + QStringLiteral("/ROADMAP.md"));
        ASSERT_FALSE(published.isEmpty());
        for (const QString &n : notes)
            for (const QString &line : n.split(QLatin1Char('\n'))) {
                const QString t = line.trimmed();
                if (t.isEmpty()) continue;
                EXPECT_TRUE(published.contains(t.toUtf8()))
                    << label << ": a confirmed note line is absent from the file: "
                    << t.toStdString();
            }
    };

    QStringList paras;
    for (int p = 1; p <= 3; ++p) {
        QStringList lines;
        for (int l = 1; l <= 9; ++l)
            lines << QStringLiteral("Paragraph %1, line %2 of a long progress note that")
                         .arg(p).arg(l)
                  + QStringLiteral(" wraps.");
        paras << lines.join(QLatin1Char('\n'));
    }
    const QString blankLines =
        QStringLiteral("Progress (2026-09-08): a long note.\n") + paras.join(QStringLiteral("\n\n"));
    runSequence(blankLines, "blank-line paragraphs");

    const QString trailerKey = QStringLiteral("Progress (2026-09-08): a long note.\n")
        + paras.at(0) + QStringLiteral("\nSource: a line opening on a trailer key.\n")
        + paras.at(1);
    runSequence(trailerKey, "line opening on Source:");
}

// ANTS-4947, the second hypothesis the report names: two sessions on one
// project. Each RemoteControl owns its own cached RoadmapStore connection
// (m_roadmapStore), so this is what two concurrent CC sessions are, reduced to
// one process. The reported signature is note 1 surviving, note 2 destroyed,
// note 3 landing — which is what a connection reading a body that predates the
// other's commit produces exactly.
TEST(RoadmapWriteHalf, Ants4947InterleavedSessionsKeepEveryNote) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    const QString root = seedMigrated(guard, tmp, fixture(), &projectId);
    ASSERT_FALSE(root.isEmpty());
    const QString roadmap = root + QStringLiteral("/ROADMAP.md");

    // Both connections are open for the whole sequence — that is the variable
    // under test. A fresh RemoteControl per call re-opens the store and cannot
    // hold a stale snapshot.
    RemoteControl a(nullptr);
    RemoteControl b(nullptr);

    {
        const QJsonObject seed = a.cmdRoadmapLogAppendForTest(
            appendReq(root, QStringLiteral("A canonicalising bullet."))).object();
        ASSERT_TRUE(seed.value(QStringLiteral("ok")).toBool());
    }

    const auto annotate = [&](RemoteControl &rc, const QString &note) {
        QJsonObject req;
        req[QStringLiteral("caller_cwd")] = root;
        req[QStringLiteral("op")]         = QStringLiteral("annotate");
        req[QStringLiteral("id")]         = QStringLiteral("DEMO-0007");
        req[QStringLiteral("note")]       = note;
        return rc.cmdRoadmapLogFlipForTest(req).object();
    };

    const QString n1 = QStringLiteral("Progress (2026-09-08): the first note.");
    const QString n2 = QStringLiteral("Progress (2026-09-08): the second note.");
    const QString n3 = QStringLiteral("Progress (2026-09-08): the third note.");

    const QJsonObject r1 = annotate(a, n1);
    ASSERT_TRUE(r1.value(QStringLiteral("ok")).toBool());
    const QJsonObject r2 = annotate(b, n2);
    ASSERT_TRUE(r2.value(QStringLiteral("ok")).toBool());
    EXPECT_TRUE(r2.value(QStringLiteral("note_appended")).toBool());
    const QJsonObject r3 = annotate(a, n3);
    ASSERT_TRUE(r3.value(QStringLiteral("ok")).toBool());

    EXPECT_FALSE(r3.value(QStringLiteral("publish_overwrote_file_text")).toBool())
        << "the third write reported discarding text nobody outside the store "
           "wrote; discarded_text="
        << QJsonDocument(r3.value(QStringLiteral("discarded_text")).toArray())
               .toJson(QJsonDocument::Compact).toStdString();

    const QByteArray published = readAll(roadmap);
    ASSERT_FALSE(published.isEmpty());
    EXPECT_TRUE(published.contains(n1.toUtf8())) << "note 1 lost";
    EXPECT_TRUE(published.contains(n2.toUtf8()))
        << "note 2 was confirmed by its own envelope and is absent from the "
           "file — the reported data loss";
    EXPECT_TRUE(published.contains(n3.toUtf8())) << "note 3 lost";
}

// ANTS-4947, the half that is independent of the cause. Text the publish
// overwrites is announced in discarded_text — capped, and then gone. A caller
// told their prose was destroyed has nothing left to restore it from but a
// twenty-line echo in a response they may already have discarded.
//
// `lost` lines are by driftLines()'s own definition text the render reproduces
// in NO styling, so the file about to be overwritten is the only copy. Keep it,
// and name where.
TEST(RoadmapWriteHalf, Ants4947DiscardedTextIsRecoverable) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    const QString root = seedMigrated(guard, tmp, fixture(), &projectId);
    ASSERT_FALSE(root.isEmpty());
    const QString roadmap = root + QStringLiteral("/ROADMAP.md");

    RemoteControl rc(nullptr);

    // Canonicalise, so the drift under test is the hand-edit and not the
    // migration's own normalisation.
    ASSERT_TRUE(rc.cmdRoadmapLogAppendForTest(
        appendReq(root, QStringLiteral("A canonicalising bullet."))).object()
        .value(QStringLiteral("ok")).toBool());

    // Prose the render reproduces nowhere, so it classifies as lost rather than
    // restyled — the arm where the file is the only copy.
    const QByteArray marker =
        "> A sentence that exists in no store column and in no other styling.\n";
    QByteArray hand = readAll(roadmap);
    ASSERT_FALSE(hand.isEmpty());
    const int cut = hand.indexOf('\n');
    ASSERT_GT(cut, 0);
    hand.insert(cut + 1, marker);
    ASSERT_TRUE(writeFile(roadmap, hand));

    const QJsonObject dirty = rc.cmdRoadmapLogAppendForTest(
        appendReq(root, QStringLiteral("A bullet after the hand-edit."))).object();
    ASSERT_TRUE(dirty.value(QStringLiteral("ok")).toBool());
    ASSERT_GE(dirty.value(QStringLiteral("discarded_text_lines")).toInt(), 1)
        << "precondition: this case only means anything on the lost-text arm";
    ASSERT_FALSE(readAll(roadmap).contains(marker))
        << "precondition: the publish really did overwrite it";

    const QJsonArray backups =
        dirty.value(QStringLiteral("discarded_backup_paths")).toArray();
    ASSERT_EQ(backups.size(), 1)
        << "ANTS-4947: text the publish destroyed must be recoverable, and the "
           "envelope must say from where";
    const QString kept = backups.at(0).toString();
    EXPECT_TRUE(QFileInfo::exists(kept))
        << "the named backup does not exist: " << kept.toStdString();
    EXPECT_TRUE(readAll(kept).contains(marker))
        << "the backup exists but does not carry the discarded text";

    // Outside the project: a sibling file would dirty git status on every
    // occurrence, in a repository the caller is usually mid-commit on.
    EXPECT_FALSE(kept.startsWith(root))
        << "the backup was written into the project tree: " << kept.toStdString();
}

// A write that discards only RESTYLED or REPUNCTUATED lines destroys nothing —
// that text survives in the render, in another styling. Copying the file there
// would put a backup beside every project's first post-migration write and
// train the reader to ignore the field that matters.
TEST(RoadmapWriteHalf, Ants4947RestyleOnlyDriftKeepsNoBackup) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    const QString root = seedMigrated(guard, tmp, fixture(), &projectId);
    ASSERT_FALSE(root.isEmpty());

    RemoteControl rc(nullptr);
    const QJsonObject first = rc.cmdRoadmapLogAppendForTest(
        appendReq(root, QStringLiteral("A first bullet."))).object();
    ASSERT_TRUE(first.value(QStringLiteral("ok")).toBool());
    ASSERT_TRUE(first.value(QStringLiteral("publish_overwrote_file_text")).toBool())
        << "precondition: the migration's own normalisation is reported";
    ASSERT_EQ(first.value(QStringLiteral("discarded_text_lines")).toInt(), 0)
        << "precondition: this fixture's first write restyles and loses nothing";

    EXPECT_FALSE(first.contains(QStringLiteral("discarded_backup_paths")))
        << "a restyle destroys no text, so there is nothing to keep";
}

// ---------------------------------------------------------------- ANTS-5087 --
// ANTS-3809 § 4: "The write transaction is held across the *validating* render
// only", and it warns that reading it as "both walks" would double the lock
// window for nothing. The pre-image render ANTS-4462 / ANTS-4465 added later is
// a THIRD walk, and it sat inside the transaction — so BEGIN IMMEDIATE spanned
// two render walks plus the file reparse externalDrift() performs, against a
// section that accounts for one.
//
// Structural, and deliberately so. The pre-image measures the store as it
// stands before mutate() touches it; that is the same measurement on either
// side of begin(), so moving it changes no output and no behavioural assertion
// can see it. What it changes is how long the write lock is held. The drift
// cases above are what prove the measurement itself is unchanged.
TEST(RoadmapWriteHalf, Ants5087PreImageRendersBeforeBeginImmediate) {
    const std::string body = ants_test::squashWhitespace(
        ants_test::slurpFunctionBody(
            ants_test::stripComments(
                ants_test::slurpFile(ANTS_SOURCE_DIR "/src/roadmapwrite.cpp")),
            "Result commitAndRender("));
    ASSERT_FALSE(body.empty()) << "commitAndRender's body did not scrape";

    const std::size_t preImage = body.find("preImageDrift(");   // ANTS-7418
    const std::size_t begin    = body.find("store.begin(");
    ASSERT_NE(preImage, std::string::npos)
        << "the pre-image drift measurement moved or was renamed";
    ASSERT_NE(begin, std::string::npos) << "store.begin() moved or was renamed";

    EXPECT_LT(preImage, begin)
        << "the pre-image render is diagnostic and must run BEFORE "
           "BEGIN IMMEDIATE, so the write lock spans the validating render only";
}

// The same section costs a render as listSections + listItems + one readItem()
// per item, and names ANTS-3816's batched reader as the remedy if it lands:
// "both walks get it for free". It landed — RoadmapStore::readItems, whose
// header records the measurement that earned it and says in terms that
// "RoadmapRender::render() builds exactly this hash by hand today". The render
// is the caller that never collected.
TEST(RoadmapWriteHalf, Ants5087RenderReadsEveryItemInOneQuery) {
    const std::string body = ants_test::squashWhitespace(
        ants_test::slurpFunctionBody(
            ants_test::stripComments(
                ants_test::slurpFile(ANTS_SOURCE_DIR "/src/roadmaprender.cpp")),
            "std::optional<Composition> compose("));   // ANTS-6916
    ASSERT_FALSE(body.empty()) << "compose()'s body did not scrape";

    EXPECT_NE(body.find("readItems("), std::string::npos)
        << "the render reads every item of the project in one query";
    // `readItems(` does not contain `readItem(`, so this needle cannot match
    // the batched call above it.
    EXPECT_EQ(body.find("readItem("), std::string::npos)
        << "one readItem() per item is the N+1 ANTS-3816 was built to replace";
}

// The dialect decides how the whole file is REWRITTEN, and the lookup that
// answers it discarded its error: a failed read returned an empty string, which
// the render reads as ants-v1. A transient SQL error on that one row would have
// republished a pass-headings roadmap as bullets, with ok:true.
//
// Structural, and for the usual reason: there is no seam that makes one
// RoadmapStore query fail. An ABSENT project row is a different case and is
// already refused downstream by the render ("no project with id N"), so it
// cannot stand in for this one.
TEST(RoadmapWriteHalf, Ants5087UnreadableDialectRefusesTheWrite) {
    const std::string src = ants_test::stripComments(
        ants_test::slurpFile(ANTS_SOURCE_DIR "/src/roadmapwrite.cpp"));

    // ANTS-7417 — the lookup moved to RoadmapRender, shared with RoadmapSource.
    const std::string lookup =
        ants_test::squashWhitespace(ants_test::slurpFunctionBody(
            ants_test::stripComments(
                ants_test::slurpFile(ANTS_SOURCE_DIR "/src/roadmaprender.cpp")),
            "std::optional<QString> dialectOf("));
    ASSERT_FALSE(lookup.empty()) << "dialectOf's body did not scrape";
    EXPECT_NE(lookup.find("return std::nullopt"), std::string::npos)
        << "a failed lookup must be distinguishable from an absent row";

    const std::string body =
        ants_test::squashWhitespace(
            ants_test::slurpFunctionBody(src, "Result commitAndRender("));
    ASSERT_FALSE(body.empty()) << "commitAndRender's body did not scrape";
    // The publish path takes the dialect through an engaged check and aborts
    // when it is absent, rather than assigning it straight into Options.
    EXPECT_EQ(body.find("opts.dialect = dialectOf("), std::string::npos)
        << "the publish must not take the lookup's result unchecked";
    const auto check = body.find("if (!dialect)");
    ASSERT_NE(check, std::string::npos)
        << "the publish must refuse a dialect it could not read";
    // The guarded block, to its matching brace, must leave the function.
    const auto open = body.find('{', check);
    ASSERT_NE(open, std::string::npos);
    auto close = open;
    for (int depth = 0; close < body.size(); ++close) {
        depth += body[close] == '{' ? 1 : body[close] == '}' ? -1 : 0;
        if (depth == 0) break;
    }
    EXPECT_NE(body.substr(open, close - open).find("return "), std::string::npos)
        << "the unread-dialect branch does not return";
}

// ANTS-5087 — the directory those backups land in is bounded. Nothing removed
// one before this, so it grew for the life of the install, on the home drive,
// holding copies of files nobody asked to keep.
//
// The cap is asserted through a real discarding write rather than by calling
// the pruner: what matters is that a write prunes, not that a pruner exists.
// The filler files are stamped OLDER than the one this write makes, so the
// backup it just took is the one that must survive — a prune that kept an
// arbitrary 200 would pass a count check while dropping the only copy of the
// text the caller was just told about.
TEST(RoadmapWriteHalf, Ants5087DiscardedBackupsAreBounded) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    const QString root = seedMigrated(guard, tmp, fixture(), &projectId);
    ASSERT_FALSE(root.isEmpty());
    const QString roadmap = root + QStringLiteral("/ROADMAP.md");

    // The same location keepDiscarded() resolves, under the redirected XDG root.
    const QString dir =
        QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation)
        + QStringLiteral("/ants-terminal/discarded");
    ASSERT_TRUE(QDir().mkpath(dir));
    ASSERT_TRUE(dir.startsWith(tmp.path()))
        << "the sandbox is not redirected; this case would prune the real "
           "directory: " << dir.toStdString();

    // Comfortably past any cap, and back-dated so they sort as the oldest.
    const QDateTime old = QDateTime::currentDateTimeUtc().addDays(-30);
    for (int i = 0; i < 260; ++i) {
        const QString p =
            QStringLiteral("%1/filler-%2.bak").arg(dir).arg(i, 4, 10, QLatin1Char('0'));
        ASSERT_TRUE(writeFile(p, QByteArray("older\n")));
        QFile f(p);
        ASSERT_TRUE(f.open(QIODevice::ReadWrite));
        ASSERT_TRUE(f.setFileTime(old, QFileDevice::FileModificationTime));
        f.close();
    }
    const auto count = [&] {
        return QDir(dir).entryList({QStringLiteral("*.bak")}, QDir::Files).size();
    };
    ASSERT_EQ(count(), 260);

    RemoteControl rc(nullptr);
    ASSERT_TRUE(rc.cmdRoadmapLogAppendForTest(
        appendReq(root, QStringLiteral("A canonicalising bullet."))).object()
        .value(QStringLiteral("ok")).toBool());

    const QByteArray marker =
        "> A sentence that exists in no store column and in no other styling.\n";
    QByteArray hand = readAll(roadmap);
    ASSERT_FALSE(hand.isEmpty());
    const int cut = hand.indexOf('\n');
    ASSERT_GT(cut, 0);
    hand.insert(cut + 1, marker);
    ASSERT_TRUE(writeFile(roadmap, hand));

    const QJsonObject dirty = rc.cmdRoadmapLogAppendForTest(
        appendReq(root, QStringLiteral("A bullet after the hand-edit."))).object();
    ASSERT_TRUE(dirty.value(QStringLiteral("ok")).toBool());
    const QJsonArray backups =
        dirty.value(QStringLiteral("discarded_backup_paths")).toArray();
    ASSERT_EQ(backups.size(), 1)
        << "precondition: this write must really have kept a backup";

    EXPECT_LE(count(), 200)
        << "the discarded-text directory is unbounded; it held " << count()
        << " files after a write";
    EXPECT_TRUE(QFileInfo::exists(backups.at(0).toString()))
        << "the prune dropped the backup this very write reported";
}

// ANTS-5087 — the parse memo can be dropped, and the dispatch worker drops it.
//
// parseBullets memoises the last document parsed on each thread: the text and
// the records, which on this project's own roadmap is over ten megabytes of
// UTF-16. On the GUI thread that is the point. On a dispatch worker it is dead
// the moment the call returns, and nothing dropped it, so each worker sat on a
// copy of the last roadmap it touched for the life of the process.
//
// Two halves, because either alone is useless: the release must actually free
// the memo, and something must call it.
TEST(RoadmapWriteHalf, Ants5087ParseMemoIsReleasableAndReleased) {
    const QString doc = QString::fromUtf8(
        "<!-- ants-roadmap-format: 1 -->\n"
        "\n"
        "## Work\n"
        "\n"
        "- \xF0\x9F\x93\x8B [DEMO-0042] **A bullet to memoise.**\n"
        "  Kind: chore.\n"
        "  Source: seed.\n");

    // A parse leaves something behind; the release says so, and a second
    // release has nothing left to report.
    RoadmapParse::releaseParseMemo();
    const auto first = RoadmapParse::parseBullets(doc, {});
    ASSERT_FALSE(first.isEmpty()) << "the fixture parsed to nothing";
    EXPECT_TRUE(RoadmapParse::releaseParseMemo())
        << "a parse left no memo to drop";
    EXPECT_FALSE(RoadmapParse::releaseParseMemo())
        << "the memo was not actually dropped";

    // The memo is an optimisation, so dropping it changes no answer.
    const auto again = RoadmapParse::parseBullets(doc, {});
    ASSERT_EQ(again.size(), first.size());
    EXPECT_EQ(again.first().id, first.first().id);

    // The call site. A release nothing calls frees nothing, and the GUI
    // thread's memo must NOT be dropped — so this asserts the worker's posted
    // job, not some general teardown.
    // ANTS-3833 — every RemoteControl TU, never one named file: a verb that
    // moved to a sibling TU must not read as a verb that was deleted, and
    // RcTuSplit INV-4 refuses a test that names one.
    const std::string rc = ants_test::squashWhitespace(
        ants_test::stripComments(ants_test::slurpRemoteControl()));
    const std::size_t dispatched = rc.find("const QJsonDocument out = dispatch(reqObj);");
    ASSERT_NE(dispatched, std::string::npos)
        << "the worker's posted job moved or was renamed";
    const std::size_t released = rc.find("RoadmapParse::releaseParseMemo()", dispatched);
    ASSERT_NE(released, std::string::npos)
        << "the dispatch worker never drops its parse memo";
    // Immediately after the dispatch, before the reply is posted back: inside
    // the same job, so a call that parses one roadmap twice still hits.
    EXPECT_LT(released - dispatched, std::size_t(200))
        << "the release is not in the worker job that just finished";
}

// ANTS-4844 — op:"flip" EDITS an existing bullet where op:"append" adds a new
// one, which makes it the higher-stakes of the two, and it had the weaker
// preview: append has echoed its would-be bullet since ANTS-2077 and flip
// echoed nothing, so the only way to see what a flip produced was to run it
// for real and read the file back — which is what dry_run exists to avoid.
//
// The load-bearing assertion is that the DRY RUN shows the POST-flip status.
// The bullet is rendered inside the write sequence, in the one window where
// the mutated row exists; a preview that rendered it after commitAndRender()
// returned would show the PRE-flip status, because a dry run has rolled back
// by then. That would be a preview confidently showing the wrong thing, which
// is this item's own complaint reproduced rather than fixed.
TEST(RoadmapWriteHalf, Ants4844FlipDryRunEchoesThePostFlipBullet) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    const QString root = seedMigrated(guard, tmp, fixture(), &projectId);
    ASSERT_FALSE(root.isEmpty());

    RemoteControl rc(nullptr);
    const QJsonObject made = rc.cmdRoadmapLogAppendForTest(
        appendReq(root, QStringLiteral("A bullet to flip."))).object();
    ASSERT_TRUE(made.value(QStringLiteral("ok")).toBool());
    const QString id = made.value(QStringLiteral("id")).toString();
    ASSERT_FALSE(id.isEmpty());

    const QString planned = QString::fromUtf8("\xF0\x9F\x93\x8B");
    const QString shipped = QString::fromUtf8("\xE2\x9C\x85");

    QJsonObject flip;
    flip[QStringLiteral("caller_cwd")] = root;
    flip[QStringLiteral("op")]         = QStringLiteral("flip");
    flip[QStringLiteral("id")]         = id;
    flip[QStringLiteral("to_status")]  = QStringLiteral("shipped");
    // ANTS-5263 — the whole bullet is opt-in since the echo went compact.
    flip[QStringLiteral("return")]     = QStringLiteral("full");

    // --- the preview ---
    QJsonObject dry = flip;
    dry[QStringLiteral("dry_run")] = true;
    const QJsonObject preview = rc.cmdRoadmapLogFlipForTest(dry).object();
    ASSERT_TRUE(preview.value(QStringLiteral("ok")).toBool())
        << preview.value(QStringLiteral("error")).toString().toStdString();

    const QString wouldBe =
        preview.value(QStringLiteral("would_be_bullet")).toString();
    ASSERT_FALSE(wouldBe.isEmpty())
        << "ANTS-4844: a flip preview must echo the bullet it would produce";

    // THE assertion. Rendered inside the transaction, so it is the flipped
    // state; rendered after it, this would still read as planned.
    EXPECT_TRUE(wouldBe.contains(shipped))
        << "the preview must show the POST-flip status; got: "
        << wouldBe.toStdString();
    EXPECT_FALSE(wouldBe.contains(planned))
        << "the preview still shows the pre-flip status, so it was rendered "
           "outside the write sequence; got: " << wouldBe.toStdString();
    EXPECT_TRUE(wouldBe.contains(id)) << wouldBe.toStdString();

    // ANTS-4508's rule: a preview never reports under the key a real write
    // uses, or a caller reading one field takes it for a write that happened.
    EXPECT_FALSE(preview.contains(QStringLiteral("bullet")))
        << "a preview must not use the past-tense key";

    // --- and the real write ---
    const QJsonObject real = rc.cmdRoadmapLogFlipForTest(flip).object();
    ASSERT_TRUE(real.value(QStringLiteral("ok")).toBool())
        << real.value(QStringLiteral("error")).toString().toStdString();
    const QString wrote = real.value(QStringLiteral("bullet")).toString();
    EXPECT_FALSE(wrote.isEmpty())
        << "the real write echoes the bullet under the past-tense key";
    EXPECT_TRUE(wrote.contains(shipped)) << wrote.toStdString();
    EXPECT_FALSE(real.contains(QStringLiteral("would_be_bullet")))
        << "a completed write must not use the future-tense key";

    // The preview predicted the write. If these ever diverge the echo is
    // decoration rather than a preview.
    EXPECT_EQ(wouldBe.toStdString(), wrote.toStdString());
}

// ANTS-4844 — op:"annotate" shares the flip envelope, and its note lands in
// the body, which is part of the rendered bullet. So the same echo answers
// "where did my note go?" without a read-back.
TEST(RoadmapWriteHalf, Ants4844AnnotateEchoesTheBulletCarryingTheNote) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    const QString root = seedMigrated(guard, tmp, fixture(), &projectId);
    ASSERT_FALSE(root.isEmpty());

    RemoteControl rc(nullptr);
    const QJsonObject made = rc.cmdRoadmapLogAppendForTest(
        appendReq(root, QStringLiteral("A bullet to annotate."))).object();
    ASSERT_TRUE(made.value(QStringLiteral("ok")).toBool());
    const QString id = made.value(QStringLiteral("id")).toString();
    ASSERT_FALSE(id.isEmpty());

    QJsonObject req;
    req[QStringLiteral("caller_cwd")] = root;
    req[QStringLiteral("op")]         = QStringLiteral("annotate");
    req[QStringLiteral("id")]         = id;
    req[QStringLiteral("note")]       = QStringLiteral("A distinctive closure line.");
    req[QStringLiteral("dry_run")]    = true;
    req[QStringLiteral("return")]     = QStringLiteral("full");   // ANTS-5263

    const QJsonObject preview = rc.cmdRoadmapLogFlipForTest(req).object();
    ASSERT_TRUE(preview.value(QStringLiteral("ok")).toBool())
        << preview.value(QStringLiteral("error")).toString().toStdString();

    const QString wouldBe =
        preview.value(QStringLiteral("would_be_bullet")).toString();
    ASSERT_FALSE(wouldBe.isEmpty());
    EXPECT_TRUE(wouldBe.contains(QStringLiteral("A distinctive closure line.")))
        << "the echoed bullet must carry the note the annotate would append; "
           "got: " << wouldBe.toStdString();
}

// ANTS-5263 — `return:"headline_only"` SUPPRESSES the full bullet echo rather
// than adding `post_bullets` beside it.
//
// The flag has always added the compact {id, status, headline} shape. It also
// left the whole rendered bullet in place, so a caller asking for the compact
// form got both — which is incoherent, and is not what anyone passing it
// expects. FinBreak measured the cost: their project's rules mandate a dry_run
// before every write, so a status change on an item with accumulated notes
// echoed its ENTIRE body TWICE — once as `would_be_bullet`, once as `bullet` —
// for a call appending lines they had just composed. Five scalars were used.
//
// The default path is untouched, and the case below asserts that too: the echo
// exists so a caller can see the JOINT result of several edits to one body
// (ANTS-4097), which is real coverage and is not being removed. This obeys a
// flag the caller had to opt into.
TEST(RoadmapWriteHalf, Ants5263HeadlineOnlySuppressesTheBulletEcho) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    const QString root = seedMigrated(guard, tmp, fixture(), &projectId);
    ASSERT_FALSE(root.isEmpty());

    RemoteControl rc(nullptr);
    const QJsonObject made = rc.cmdRoadmapLogAppendForTest(
        appendReq(root, QStringLiteral("A bullet to flip leanly."))).object();
    ASSERT_TRUE(made.value(QStringLiteral("ok")).toBool());
    const QString id = made.value(QStringLiteral("id")).toString();
    ASSERT_FALSE(id.isEmpty());

    const auto flipReq = [&](bool headlineOnly, bool dryRun) {
        QJsonObject r;
        r[QStringLiteral("caller_cwd")] = root;
        r[QStringLiteral("op")]         = QStringLiteral("flip");
        r[QStringLiteral("id")]         = id;
        r[QStringLiteral("to_status")]  = QStringLiteral("in-progress");
        if (dryRun)       r[QStringLiteral("dry_run")] = true;
        r[QStringLiteral("return")] = headlineOnly ? QStringLiteral("headline_only")
                                                   : QStringLiteral("full");
        return r;
    };

    // return:"full" still echoes. Asserted first and in the same case, so a
    // change that removed the echo outright cannot pass by deleting the way
    // back to it (ANTS-5263 made it opt-in, not gone).
    const QJsonObject loud = rc.cmdRoadmapLogFlipForTest(flipReq(false, true)).object();
    ASSERT_TRUE(loud.value(QStringLiteral("ok")).toBool())
        << loud.value(QStringLiteral("error")).toString().toStdString();
    EXPECT_FALSE(loud.value(QStringLiteral("would_be_bullet")).toString().isEmpty())
        << "return:\"full\" must still echo the bullet";

    // Opted in: the compact shape INSTEAD OF the bullet, not beside it.
    const QJsonObject lean = rc.cmdRoadmapLogFlipForTest(flipReq(true, true)).object();
    ASSERT_TRUE(lean.value(QStringLiteral("ok")).toBool())
        << lean.value(QStringLiteral("error")).toString().toStdString();
    EXPECT_FALSE(lean.contains(QStringLiteral("would_be_bullet")))
        << "return:\"headline_only\" still echoed the whole bullet — the "
           "caller asked for the compact form and got both: "
        << QJsonDocument(lean).toJson().toStdString();
    // The compact shape must actually arrive, or this is a deletion rather
    // than a substitution.
    EXPECT_FALSE(lean.value(QStringLiteral("post_bullets")).toArray().isEmpty())
        << "post_bullets missing — headline_only must still answer, leanly: "
        << QJsonDocument(lean).toJson().toStdString();

    // And on a REAL write, under the past-tense key.
    const QJsonObject real = rc.cmdRoadmapLogFlipForTest(flipReq(true, false)).object();
    ASSERT_TRUE(real.value(QStringLiteral("ok")).toBool())
        << real.value(QStringLiteral("error")).toString().toStdString();
    EXPECT_FALSE(real.contains(QStringLiteral("bullet")))
        << "a real write under headline_only still echoed the bullet: "
        << QJsonDocument(real).toJson().toStdString();
}

// ------------------------------------------------------------- ANTS-5267 -----

// The gate's prose names at most 25 ids (kNameCap), states the true total and
// says how many it left out; `gate_failures` carries every one. Before the cap
// the prose joined every id unbounded, and a whole-project write (460 ids on
// Vestige) was cut mid-list by the transport with no marker.
TEST(RoadmapWriteHalf, Ants5267GateProseCapsTheNamedIds) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    QByteArray md =
        "<!-- ants-roadmap-format: 1 -->\n"
        "\n"
        "# Demo \xE2\x80\x94 Roadmap\n"
        "\n";
    md += kPad;
    md += "\n## Work\n\n";
    QJsonArray locators;
    for (int i = 10; i < 40; ++i) {   // 30 open items with no Layman: line
        const QString id = QStringLiteral("DEMO-00%1").arg(i);
        md += "- \xF0\x9F\x93\x8B [" + id.toUtf8() + "] **Item " +
              QByteArray::number(i) + ".**\n  Kind: chore.\n  Source: seed.\n\n";
        QJsonObject loc;
        loc[QStringLiteral("id")] = id;
        locators.append(loc);
    }
    qint64 projectId = 0;
    const QString root = seedMigrated(guard, tmp, md, &projectId);
    ASSERT_FALSE(root.isEmpty());

    QJsonObject resp;
    {
        RemoteControl rc(nullptr);
        QJsonObject req;
        req[QStringLiteral("caller_cwd")] = root;
        req[QStringLiteral("op")]         = QStringLiteral("flip_batch");
        req[QStringLiteral("to_status")]  = QStringLiteral("in-progress");
        req[QStringLiteral("locators")]   = locators;
        resp = rc.cmdRoadmapLogFlipBatchForTest(req).object();
    }
    ASSERT_EQ(resp.value(QStringLiteral("code")).toString(),
              QStringLiteral("render_gate_unmet"))
        << QJsonDocument(resp).toJson().toStdString();
    EXPECT_EQ(resp.value(QStringLiteral("gate_failures")).toArray().size(), 30)
        << "the structured list must carry every offender";
    const QString error = resp.value(QStringLiteral("error")).toString();
    EXPECT_TRUE(error.contains(QStringLiteral("30 open item(s)"))) << error.toStdString();
    EXPECT_TRUE(error.contains(QStringLiteral("+5 more"))) << error.toStdString();
    EXPECT_FALSE(error.contains(QStringLiteral("DEMO-0039")))
        << "the 30th id is past the cap and must not be named in the prose: "
        << error.toStdString();
}

// ------------------------------------------------------------- ANTS-4982 -----

// append_batch's call-level `status` is the fallback for a bullet that carries
// none, as the call-level `pass` is; a bullet's own status still wins. Before,
// every bullet without one refused bad_status 'unknown status ""'.
TEST(RoadmapWriteHalf, Ants4982CallLevelStatusIsTheFallback) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    const QString root = seedMigrated(guard, tmp, fixture(), &projectId);
    ASSERT_FALSE(root.isEmpty());

    auto bullet = [](const QString &headline) {
        QJsonObject b;
        b[QStringLiteral("headline")] = headline;
        b[QStringLiteral("kind")]     = QStringLiteral("implement");
        b[QStringLiteral("source")]   = QStringLiteral("test");
        b[QStringLiteral("layman")]   = QStringLiteral("A new thing.");
        return b;
    };
    QJsonObject own = bullet(QStringLiteral("Carries its own status."));
    own[QStringLiteral("status")] = QStringLiteral("in-progress");

    QJsonObject resp;
    {
        RemoteControl rc(nullptr);
        QJsonObject req;
        req[QStringLiteral("caller_cwd")] = root;
        req[QStringLiteral("op")]         = QStringLiteral("append_batch");
        req[QStringLiteral("section")]    = QStringLiteral("work");
        req[QStringLiteral("status")]     = QStringLiteral("planned");
        req[QStringLiteral("bullets")]    =
            QJsonArray{bullet(QStringLiteral("Takes the call-level status.")), own};
        resp = rc.cmdRoadmapLogAppendBatchForTest(req).object();
    }
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(resp).toJson().toStdString();
    EXPECT_TRUE(resp.value(QStringLiteral("skipped")).toArray().isEmpty())
        << QJsonDocument(resp).toJson().toStdString();
    const QJsonArray ids = resp.value(QStringLiteral("ids")).toArray();
    ASSERT_EQ(ids.size(), 2);
    EXPECT_EQ(statusOf(ids.at(0).toString(), projectId), QStringLiteral("planned"));
    EXPECT_EQ(statusOf(ids.at(1).toString(), projectId), QStringLiteral("in-progress"));
}

// ------------------------------------------------------------- ANTS-5722 -----

namespace {
QJsonObject bulletNoSource(const QString &headline) {
    QJsonObject b;
    b[QStringLiteral("headline")] = headline;
    b[QStringLiteral("kind")]     = QStringLiteral("implement");
    b[QStringLiteral("layman")]   = QStringLiteral("A new thing.");
    return b;
}
}  // namespace

// append_batch's call-level `source` is the fallback for a bullet that carries
// none, as `status` is; a bullet's own source still wins. Before, every such
// bullet was skipped missing_field and the batch filed nothing.
TEST(RoadmapWriteHalf, Ants5722CallLevelSourceIsTheFallback) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    const QString root = seedMigrated(guard, tmp, fixture(), &projectId);
    ASSERT_FALSE(root.isEmpty());

    QJsonObject own = bulletNoSource(QStringLiteral("Carries its own source."));
    own[QStringLiteral("source")] = QStringLiteral("own-source");

    QJsonObject resp;
    {
        RemoteControl rc(nullptr);
        QJsonObject req;
        req[QStringLiteral("caller_cwd")] = root;
        req[QStringLiteral("op")]         = QStringLiteral("append_batch");
        req[QStringLiteral("section")]    = QStringLiteral("work");
        req[QStringLiteral("status")]     = QStringLiteral("planned");
        req[QStringLiteral("source")]     = QStringLiteral("call-source");
        req[QStringLiteral("bullets")]    =
            QJsonArray{bulletNoSource(QStringLiteral("Takes the call-level source.")), own};
        resp = rc.cmdRoadmapLogAppendBatchForTest(req).object();
    }
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool()) << QJsonDocument(resp).toJson().toStdString();
    EXPECT_TRUE(resp.value(QStringLiteral("skipped")).toArray().isEmpty()) << QJsonDocument(resp).toJson().toStdString();
    const QJsonArray ids = resp.value(QStringLiteral("ids")).toArray();
    ASSERT_EQ(ids.size(), 2) << QJsonDocument(resp).toJson().toStdString();

    auto sourceOf = [projectId](const QString &id) {
        auto store = openStore(RoadmapStore::Access::Interactive);
        if (!store) return QString();
        QString err;
        const auto pk = store->findItem(projectId, id, &err);
        if (!pk) return QString();
        const auto item = store->readItem(*pk, &err);
        return item ? item->source : QString();
    };
    EXPECT_EQ(sourceOf(ids.at(0).toString()), QStringLiteral("call-source"));
    EXPECT_EQ(sourceOf(ids.at(1).toString()), QStringLiteral("own-source"));
}

// `kind` and `lanes` fall back to the call level the same way, and a bullet's
// own values still win. Before, a bullet with no kind was skipped bad_kind and
// a bullet with no lanes filed none.
TEST(RoadmapWriteHalf, Ants5735CallLevelKindAndLanesAreTheFallback) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    const QString root = seedMigrated(guard, tmp, fixture(), &projectId);
    ASSERT_FALSE(root.isEmpty());

    QJsonObject bare;
    bare[QStringLiteral("headline")] = QStringLiteral("Takes the call-level kind and lanes.");
    bare[QStringLiteral("layman")]   = QStringLiteral("A new thing.");
    QJsonObject own = bulletNoSource(QStringLiteral("Carries its own kind and lanes."));
    own[QStringLiteral("lanes")] = QJsonArray{QStringLiteral("own-lane")};

    QJsonObject resp;
    {
        RemoteControl rc(nullptr);
        QJsonObject req;
        req[QStringLiteral("caller_cwd")] = root;
        req[QStringLiteral("op")]         = QStringLiteral("append_batch");
        req[QStringLiteral("section")]    = QStringLiteral("work");
        req[QStringLiteral("status")]     = QStringLiteral("planned");
        req[QStringLiteral("source")]     = QStringLiteral("call-source");
        req[QStringLiteral("kind")]       = QStringLiteral("fix");
        req[QStringLiteral("lanes")]      = QJsonArray{QStringLiteral("call-lane")};
        req[QStringLiteral("bullets")]    = QJsonArray{bare, own};
        resp = rc.cmdRoadmapLogAppendBatchForTest(req).object();
    }
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool()) << QJsonDocument(resp).toJson().toStdString();
    EXPECT_TRUE(resp.value(QStringLiteral("skipped")).toArray().isEmpty()) << QJsonDocument(resp).toJson().toStdString();
    const QJsonArray ids = resp.value(QStringLiteral("ids")).toArray();
    ASSERT_EQ(ids.size(), 2) << QJsonDocument(resp).toJson().toStdString();

    auto itemOf = [projectId](const QString &id) {
        std::optional<RoadmapStore::ItemWrite> out;
        auto store = openStore(RoadmapStore::Access::Interactive);
        if (!store) return out;
        QString err;
        const auto pk = store->findItem(projectId, id, &err);
        if (pk) out = store->readItem(*pk, &err);
        return out;
    };
    const auto first  = itemOf(ids.at(0).toString());
    const auto second = itemOf(ids.at(1).toString());
    ASSERT_TRUE(first && second);
    EXPECT_EQ(first->kind,  QStringLiteral("fix"));
    EXPECT_EQ(first->lanes, QStringList{QStringLiteral("call-lane")});
    EXPECT_EQ(second->kind,  QStringLiteral("implement"));
    EXPECT_EQ(second->lanes, QStringList{QStringLiteral("own-lane")});
}

// A second single-item write of the same op on one project, minutes after the
// first, names that op's batch form in `batch_hint`; the first write does not.
// Before, nothing pointed a session filing items one at a time at the batch ops.
TEST(RoadmapWriteHalf, Ants5735RepeatedSingleWritesHintTheBatchOp) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    const QString root = seedMigrated(guard, tmp, fixture(), &projectId);
    ASSERT_FALSE(root.isEmpty());

    RemoteControl rc(nullptr);
    const auto write = [&](const QString &op, const QString &key, const QString &value) {
        QJsonObject req;
        req[QStringLiteral("caller_cwd")] = root;
        req[QStringLiteral("op")]         = op;
        req[QStringLiteral("id")]         = QStringLiteral("DEMO-0007");
        req[key]                          = value;
        return rc.cmdRoadmapLog(req).object();
    };
    const auto hintOf = [](const QJsonObject &r) {
        EXPECT_TRUE(r.value(QStringLiteral("ok")).toBool()) << QJsonDocument(r).toJson().toStdString();
        return r.value(QStringLiteral("batch_hint"));
    };

    const QString noteKey = QStringLiteral("note");
    EXPECT_TRUE(hintOf(write(QStringLiteral("annotate"), noteKey, QStringLiteral("First note."))).isUndefined());
    const QJsonValue annotateHint =
        hintOf(write(QStringLiteral("annotate"), noteKey, QStringLiteral("Second note.")));
    ASSERT_TRUE(annotateHint.isString());
    EXPECT_TRUE(annotateHint.toString().contains(QStringLiteral("annotate_batch")));

    // A different op is its own count: the first flip after two annotates
    // carries no hint, the second names flip_batch.
    const QString toKey = QStringLiteral("to_status");
    EXPECT_TRUE(hintOf(write(QStringLiteral("flip"), toKey, QStringLiteral("in-progress"))).isUndefined());
    const QJsonValue flipHint =
        hintOf(write(QStringLiteral("flip"), toKey, QStringLiteral("planned")));
    ASSERT_TRUE(flipHint.isString());
    EXPECT_TRUE(flipHint.toString().contains(QStringLiteral("flip_batch")));
}

// ANTS-6496 — the batch-hint clock keeps an entry only while it can still
// produce a hint. Structural: the map is private to rlBatchHint, and no reply
// shows its size.
TEST(RoadmapWriteHalf, Ants6496BatchHintClockIsBounded) {
    const std::string body = ants_test::slurpFunctionBody(
        ants_test::stripComments(ants_test::slurpFile(
            ANTS_SOURCE_DIR "/src/remotecontrol_roadmap_query_verb.cpp")),
        "QString rlBatchHint(");
    ASSERT_FALSE(body.empty()) << "rlBatchHint's body did not scrape";
    EXPECT_NE(body.find("lastWriteMs.removeIf("), std::string::npos)
        << "entries past the hint window must be dropped";
    EXPECT_NE(body.find("lastWriteMs.size() >= kMaxBatchHintKeys"), std::string::npos)
        << "the map needs a named cap, compared against its size";
}

// A dry run returns a `plan_id`; a call carrying only that id applies the
// previewed request, once. Before, applying a preview meant sending the whole
// payload a second time.
TEST(RoadmapWriteHalf, Ants5704PlanIdAppliesTheDryRun) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    const QString root = seedMigrated(guard, tmp, fixture(), &projectId);
    ASSERT_FALSE(root.isEmpty());

    auto bodyOf = [projectId]() {
        auto store = openStore(RoadmapStore::Access::Interactive);
        if (!store) return QString();
        QString err;
        const auto pk = store->findItem(projectId, QStringLiteral("DEMO-0007"), &err);
        const auto item = pk ? store->readItem(*pk, &err) : std::nullopt;
        return item ? item->body : QString();
    };
    const QString note = QStringLiteral("Applied through a plan.");

    RemoteControl rc(nullptr);
    QJsonObject preview;
    preview[QStringLiteral("caller_cwd")] = root;
    preview[QStringLiteral("op")]         = QStringLiteral("annotate");
    preview[QStringLiteral("id")]         = QStringLiteral("DEMO-0007");
    preview[QStringLiteral("note")]       = note;
    preview[QStringLiteral("dry_run")]    = true;
    const QJsonObject dry = rc.cmdRoadmapLog(preview).object();
    ASSERT_TRUE(dry.value(QStringLiteral("ok")).toBool()) << QJsonDocument(dry).toJson().toStdString();
    const QString planId = dry.value(QStringLiteral("plan_id")).toString();
    ASSERT_FALSE(planId.isEmpty()) << QJsonDocument(dry).toJson().toStdString();
    EXPECT_FALSE(bodyOf().contains(note));

    QJsonObject apply;
    apply[QStringLiteral("caller_cwd")] = root;
    apply[QStringLiteral("plan_id")]    = planId;

    // A payload argument beside plan_id refuses, and leaves the plan usable.
    QJsonObject mixed = apply;
    mixed[QStringLiteral("note")] = QStringLiteral("Something else.");
    const QJsonObject mixedResp = rc.cmdRoadmapLog(mixed).object();
    EXPECT_FALSE(mixedResp.value(QStringLiteral("ok")).toBool());
    EXPECT_EQ(mixedResp.value(QStringLiteral("code")).toString(), QStringLiteral("bad_args"));

    // ANTS-6431 — an op other than the previewed one refuses; the same op is
    // harmless and is accepted, below.
    QJsonObject otherOp = apply;
    otherOp[QStringLiteral("op")] = QStringLiteral("flip");
    const QJsonObject otherResp = rc.cmdRoadmapLog(otherOp).object();
    EXPECT_FALSE(otherResp.value(QStringLiteral("ok")).toBool());
    EXPECT_EQ(otherResp.value(QStringLiteral("code")).toString(), QStringLiteral("bad_args"));
    apply[QStringLiteral("op")] = QStringLiteral("annotate");

    const QJsonObject applied = rc.cmdRoadmapLog(apply).object();
    ASSERT_TRUE(applied.value(QStringLiteral("ok")).toBool()) << QJsonDocument(applied).toJson().toStdString();
    EXPECT_FALSE(applied.value(QStringLiteral("dry_run")).toBool());
    EXPECT_FALSE(applied.contains(QStringLiteral("plan_id")));
    EXPECT_TRUE(bodyOf().contains(note));

    // One use: the same id again, or an id never issued, refuses plan_not_found.
    EXPECT_EQ(rc.cmdRoadmapLog(apply).object().value(QStringLiteral("code")).toString(),
              QStringLiteral("plan_not_found"));
    apply[QStringLiteral("plan_id")] = QStringLiteral("0000000000000000");
    EXPECT_EQ(rc.cmdRoadmapLog(apply).object().value(QStringLiteral("code")).toString(),
              QStringLiteral("plan_not_found"));
}

// A batch that files nothing says so in a `warning`, and the `fields=`
// projection keeps a `warning` whatever the caller names (ANTS-4698). Before,
// fields:["ok","ids"] narrowed it to {ok:true, ids:[]}: no sign of a skip.
TEST(RoadmapWriteHalf, Ants5722NothingFiledWarnsThroughFields) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    const QString root = seedMigrated(guard, tmp, fixture(), &projectId);
    ASSERT_FALSE(root.isEmpty());

    QJsonObject resp;
    {
        RemoteControl rc(nullptr);
        QJsonObject req;
        req[QStringLiteral("caller_cwd")] = root;
        req[QStringLiteral("op")]         = QStringLiteral("append_batch");
        req[QStringLiteral("section")]    = QStringLiteral("work");
        req[QStringLiteral("status")]     = QStringLiteral("planned");
        QJsonObject bad = bulletNoSource(QStringLiteral("Has an unknown kind."));
        bad[QStringLiteral("kind")]   = QStringLiteral("no-such-kind");
        bad[QStringLiteral("source")] = QStringLiteral("test");
        req[QStringLiteral("bullets")] = QJsonArray{bad};
        resp = rc.cmdRoadmapLogAppendBatchForTest(req).object();
    }
    ASSERT_EQ(resp.value(QStringLiteral("applied_count")).toInt(-1), 0) << QJsonDocument(resp).toJson().toStdString();
    ASSERT_TRUE(resp.value(QStringLiteral("warning")).isString()) << QJsonDocument(resp).toJson().toStdString();

    const QString narrowed = mcp::projectFields(
        QString::fromUtf8(QJsonDocument(resp).toJson(QJsonDocument::Compact)),
        QJsonArray{QStringLiteral("ok"), QStringLiteral("ids")});
    const QJsonObject n = QJsonDocument::fromJson(narrowed.toUtf8()).object();
    ASSERT_TRUE(n.value(QStringLiteral("warning")).isString()) << narrowed.toStdString();
    EXPECT_TRUE(n.value(QStringLiteral("warning")).toString()
                    .contains(QStringLiteral("skipped")))
        << narrowed.toStdString();
}

// ------------------------------------------------------------- ANTS-5358 -----

namespace {
QJsonObject flipLoc(const QString &id, const QString &toStatus = QString()) {
    QJsonObject loc;
    loc[QStringLiteral("id")] = id;
    if (!toStatus.isEmpty()) loc[QStringLiteral("to_status")] = toStatus;
    return loc;
}
}  // namespace

// A locator's own to_status wins; the call-level one fills the rest.
TEST(RoadmapWriteHalf, Ants5358PerLocatorStatusOnTheStore) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    const QString root = seedMigrated(guard, tmp, fixture(), &projectId);
    ASSERT_FALSE(root.isEmpty());
    QJsonObject resp;
    {
        RemoteControl rc(nullptr);
        QJsonObject req;
        req[QStringLiteral("caller_cwd")] = root;
        req[QStringLiteral("op")]         = QStringLiteral("flip_batch");
        req[QStringLiteral("to_status")]  = QStringLiteral("shipped");
        req[QStringLiteral("locators")]   = QJsonArray{
            flipLoc(QStringLiteral("DEMO-0007")),
            flipLoc(QStringLiteral("DEMO-0003"), QStringLiteral("in-progress"))};
        resp = rc.cmdRoadmapLogFlipBatchForTest(req).object();
    }
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(resp).toJson().toStdString();
    EXPECT_EQ(statusOf(QStringLiteral("DEMO-0007"), projectId), QStringLiteral("shipped"));
    EXPECT_EQ(statusOf(QStringLiteral("DEMO-0003"), projectId), QStringLiteral("in-progress"));
}

// With every locator carrying its own, the call-level to_status may be
// omitted, and the envelope then carries no batch-wide one.
TEST(RoadmapWriteHalf, Ants5358EveryLocatorOwnStatusNeedsNoCallLevel) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    const QString root = seedMigrated(guard, tmp, fixture(), &projectId);
    ASSERT_FALSE(root.isEmpty());
    QJsonObject resp, refused;
    {
        RemoteControl rc(nullptr);
        QJsonObject req;
        req[QStringLiteral("caller_cwd")] = root;
        req[QStringLiteral("op")]         = QStringLiteral("flip_batch");
        req[QStringLiteral("locators")]   = QJsonArray{
            flipLoc(QStringLiteral("DEMO-0007"), QStringLiteral("in-progress")),
            flipLoc(QStringLiteral("DEMO-0003"), QStringLiteral("considered"))};
        resp = rc.cmdRoadmapLogFlipBatchForTest(req).object();
        // One locator with no status and no call-level fallback: the call
        // refuses, naming both places a status can go.
        req[QStringLiteral("locators")] = QJsonArray{
            flipLoc(QStringLiteral("DEMO-0007"), QStringLiteral("shipped")),
            flipLoc(QStringLiteral("DEMO-0003"))};
        refused = rc.cmdRoadmapLogFlipBatchForTest(req).object();
    }
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(resp).toJson().toStdString();
    EXPECT_FALSE(resp.contains(QStringLiteral("to_status")));
    EXPECT_EQ(statusOf(QStringLiteral("DEMO-0007"), projectId), QStringLiteral("in-progress"));
    EXPECT_EQ(statusOf(QStringLiteral("DEMO-0003"), projectId), QStringLiteral("considered"));
    EXPECT_EQ(refused.value(QStringLiteral("code")).toString(), QStringLiteral("missing_field"))
        << QJsonDocument(refused).toJson().toStdString();
}

// The markdown path (a project the store does not serve) honours it too.
TEST(RoadmapWriteHalf, Ants5358PerLocatorStatusOnTheFile) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    guard.setEnv("XDG_DATA_HOME", QDir(tmp.path()).filePath(QStringLiteral("xdg")).toUtf8());
    const QString rawRoot = QDir(tmp.path()).filePath(QStringLiteral("proj"));
    ASSERT_TRUE(writeFile(rawRoot + QStringLiteral("/ROADMAP.md"), fixture()));
    const QString root = QFileInfo(rawRoot).canonicalFilePath();
    QJsonObject resp;
    {
        RemoteControl rc(nullptr);
        QJsonObject req;
        req[QStringLiteral("caller_cwd")] = root;
        req[QStringLiteral("op")]         = QStringLiteral("flip_batch");
        req[QStringLiteral("to_status")]  = QStringLiteral("shipped");
        req[QStringLiteral("locators")]   = QJsonArray{
            flipLoc(QStringLiteral("DEMO-0007")),
            flipLoc(QStringLiteral("DEMO-0003"), QStringLiteral("in-progress"))};
        resp = rc.cmdRoadmapLogFlipBatchForTest(req).object();
    }
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(resp).toJson().toStdString();
    const QString file = QString::fromUtf8(readAll(root + QStringLiteral("/ROADMAP.md")));
    EXPECT_TRUE(file.contains(QStringLiteral("✅ [DEMO-0007]"))) << file.toStdString();
    EXPECT_TRUE(file.contains(QStringLiteral("\U0001F6A7 [DEMO-0003]"))) << file.toStdString();
}

// ------------------------------------------------------------- ANTS-5344 -----

namespace {
QJsonObject sectionBullet(const QString &headline, const QString &section = QString()) {
    QJsonObject b;
    b[QStringLiteral("headline")] = headline;
    b[QStringLiteral("status")]   = QStringLiteral("planned");
    b[QStringLiteral("kind")]     = QStringLiteral("implement");
    b[QStringLiteral("source")]   = QStringLiteral("test");
    b[QStringLiteral("layman")]   = QStringLiteral("A new thing.");
    if (!section.isEmpty()) b[QStringLiteral("section")] = section;
    return b;
}

QJsonObject sectionBatchReq(const QString &root, const QJsonArray &bullets) {
    QJsonObject req;
    req[QStringLiteral("caller_cwd")] = root;
    req[QStringLiteral("op")]         = QStringLiteral("append_batch");
    req[QStringLiteral("section")]    = QStringLiteral("work");
    req[QStringLiteral("bullets")]    = bullets;
    return req;
}
}  // namespace

// A bullet's own `section` wins; the call-level one fills the rest.
TEST(RoadmapWriteHalf, Ants5344PerBulletSectionOnTheStore) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    const QString root = seedMigrated(guard, tmp, fixture(), &projectId);
    ASSERT_FALSE(root.isEmpty());
    QJsonObject resp;
    {
        RemoteControl rc(nullptr);
        resp = rc.cmdRoadmapLogAppendBatchForTest(sectionBatchReq(root, QJsonArray{
            sectionBullet(QStringLiteral("Lands in Work.")),
            sectionBullet(QStringLiteral("Lands in Bundles."), QStringLiteral("bundles"))}))
                   .object();
    }
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(resp).toJson().toStdString();
    EXPECT_TRUE(resp.value(QStringLiteral("skipped")).toArray().isEmpty())
        << QJsonDocument(resp).toJson().toStdString();
    const QString file = QString::fromUtf8(readAll(root + QStringLiteral("/ROADMAP.md")));
    const int bundles = file.indexOf(QStringLiteral("## Bundles"));
    const int work    = file.indexOf(QStringLiteral("**Lands in Work.**"));
    const int other   = file.indexOf(QStringLiteral("**Lands in Bundles.**"));
    ASSERT_GE(bundles, 0) << file.toStdString();
    EXPECT_TRUE(work >= 0 && work < bundles) << file.toStdString();
    EXPECT_GT(other, bundles) << file.toStdString();
}

// An unknown per-bullet section skips that bullet; the others still apply.
TEST(RoadmapWriteHalf, Ants5344UnknownPerBulletSectionSkips) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    const QString root = seedMigrated(guard, tmp, fixture(), &projectId);
    ASSERT_FALSE(root.isEmpty());
    QJsonObject resp;
    {
        RemoteControl rc(nullptr);
        resp = rc.cmdRoadmapLogAppendBatchForTest(sectionBatchReq(root, QJsonArray{
            sectionBullet(QStringLiteral("Lands in Work.")),
            sectionBullet(QStringLiteral("Has no home."), QStringLiteral("nowhere"))}))
                   .object();
    }
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(resp).toJson().toStdString();
    EXPECT_EQ(resp.value(QStringLiteral("ids")).toArray().size(), 1);
    const QJsonArray skipped = resp.value(QStringLiteral("skipped")).toArray();
    ASSERT_EQ(skipped.size(), 1) << QJsonDocument(resp).toJson().toStdString();
    EXPECT_EQ(skipped.at(0).toObject().value(QStringLiteral("code")).toString(),
              QStringLiteral("bad_section"))
        << QJsonDocument(resp).toJson().toStdString();
}

// ANTS-6954 — that skipped[] row is the call-level refusal: the slug's echo is
// cleaned of control characters and the near miss ranks first.
TEST(RoadmapWriteHalf, Ants6954UnknownPerBulletSectionSkipsLikeTheCallLevelRefusal) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    const QString root = seedMigrated(guard, tmp, fixture(), &projectId);
    ASSERT_FALSE(root.isEmpty());
    const QString slug = QStringLiteral("bundles-") + QChar(0x01);
    QJsonObject resp;
    {
        RemoteControl rc(nullptr);
        resp = rc.cmdRoadmapLogAppendBatchForTest(sectionBatchReq(root, QJsonArray{
            sectionBullet(QStringLiteral("Lands in Work.")),
            sectionBullet(QStringLiteral("Has no home."), slug)}))
                   .object();
    }
    const QJsonArray skipped = resp.value(QStringLiteral("skipped")).toArray();
    ASSERT_EQ(skipped.size(), 1) << QJsonDocument(resp).toJson().toStdString();
    const QJsonObject row = skipped.at(0).toObject();
    EXPECT_EQ(row.value(QStringLiteral("bullet_index")).toInt(), 1);
    EXPECT_EQ(row.value(QStringLiteral("code")).toString(), QStringLiteral("bad_section"));
    const QString err = row.value(QStringLiteral("error")).toString();
    EXPECT_FALSE(err.contains(QChar(0x01))) << "the slug was echoed raw: " << err.toStdString();
    EXPECT_TRUE(err.contains(QStringLiteral("bundles-?"))) << err.toStdString();
    const QJsonArray cand = row.value(QStringLiteral("candidates")).toArray();
    ASSERT_FALSE(cand.isEmpty()) << QJsonDocument(resp).toJson().toStdString();
    EXPECT_EQ(cand.at(0).toString(), QStringLiteral("bundles"));
}

// ANTS-6274 — no call-level section is needed when every bullet names its own;
// a bullet left with no section at all still refuses the whole call.
TEST(RoadmapWriteHalf, Ants6274EveryBulletNamesItsSection) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    const QString root = seedMigrated(guard, tmp, fixture(), &projectId);
    ASSERT_FALSE(root.isEmpty());
    QJsonObject resp;
    QJsonObject partial;
    const QByteArray before = readAll(root + QStringLiteral("/ROADMAP.md"));
    {
        RemoteControl rc(nullptr);
        QJsonObject partialReq = sectionBatchReq(root, QJsonArray{
            sectionBullet(QStringLiteral("Has no section.")),
            sectionBullet(QStringLiteral("Lands in Bundles."), QStringLiteral("bundles"))});
        partialReq.remove(QStringLiteral("section"));
        partial = rc.cmdRoadmapLogAppendBatchForTest(partialReq).object();
        EXPECT_EQ(readAll(root + QStringLiteral("/ROADMAP.md")), before);

        QJsonObject req = sectionBatchReq(root, QJsonArray{
            sectionBullet(QStringLiteral("Lands in Work."), QStringLiteral("work")),
            sectionBullet(QStringLiteral("Lands in Bundles."), QStringLiteral("bundles"))});
        req.remove(QStringLiteral("section"));
        resp = rc.cmdRoadmapLogAppendBatchForTest(req).object();
    }
    EXPECT_EQ(partial.value(QStringLiteral("code")).toString(),
              QStringLiteral("missing_field"))
        << QJsonDocument(partial).toJson().toStdString();
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(resp).toJson().toStdString();
    EXPECT_TRUE(resp.value(QStringLiteral("skipped")).toArray().isEmpty())
        << QJsonDocument(resp).toJson().toStdString();
    const QString file = QString::fromUtf8(readAll(root + QStringLiteral("/ROADMAP.md")));
    const int bundles = file.indexOf(QStringLiteral("## Bundles"));
    const int work    = file.indexOf(QStringLiteral("**Lands in Work.**"));
    const int other   = file.indexOf(QStringLiteral("**Lands in Bundles.**"));
    ASSERT_GE(bundles, 0) << file.toStdString();
    EXPECT_TRUE(work >= 0 && work < bundles) << file.toStdString();
    EXPECT_GT(other, bundles) << file.toStdString();
}

// A roadmap the store does not serve refuses rather than filing every
// bullet under the call-level section.
TEST(RoadmapWriteHalf, Ants5344PerBulletSectionOnTheFileRefuses) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    guard.setEnv("XDG_DATA_HOME", QDir(tmp.path()).filePath(QStringLiteral("xdg")).toUtf8());
    const QString rawRoot = QDir(tmp.path()).filePath(QStringLiteral("proj"));
    ASSERT_TRUE(writeFile(rawRoot + QStringLiteral("/ROADMAP.md"), fixture()));
    const QString root = QFileInfo(rawRoot).canonicalFilePath();
    const QByteArray before = readAll(root + QStringLiteral("/ROADMAP.md"));
    QJsonObject resp;
    {
        RemoteControl rc(nullptr);
        resp = rc.cmdRoadmapLogAppendBatchForTest(sectionBatchReq(root, QJsonArray{
            sectionBullet(QStringLiteral("Lands in Bundles."), QStringLiteral("bundles"))}))
                   .object();
    }
    EXPECT_EQ(resp.value(QStringLiteral("code")).toString(),
              QStringLiteral("unsupported_format"))
        << QJsonDocument(resp).toJson().toStdString();
    EXPECT_EQ(readAll(root + QStringLiteral("/ROADMAP.md")), before);
}

// ------------------------------------------------------------- ANTS-5353 -----

namespace {
// A roadmap whose one bullet carries no id, so no prefix can be sniffed. (A
// roadmap with no bullets at all refuses unrecognised_format first.)
QByteArray noIdFixture() {
    QByteArray b =
        "<!-- ants-roadmap-format: 1 -->\n"
        "\n"
        "# Demo \xE2\x80\x94 Roadmap\n"
        "\n";
    b += kPad;
    b += "\n## Work\n\n"
         "- \xF0\x9F\x93\x8B **An item with no id.**\n"
         "  Layman: A thing.\n"
         "  Kind: implement.\n"
         "  Source: seed.\n";
    return b;
}

// A freshly initialised roadmap: one section, no bullets. The store serves it
// once migrated; a file-served one refuses unrecognised_format instead.
QByteArray emptyFixture() {
    QByteArray b =
        "<!-- ants-roadmap-format: 1 -->\n"
        "\n"
        "# Demo \xE2\x80\x94 Roadmap\n"
        "\n";
    b += kPad;
    b += "\n## Work\n\nNothing filed yet.\n";
    return b;
}

bool warnsGuessed(const QJsonObject &resp, const QString &prefix) {
    for (const auto &w : resp.value(QStringLiteral("warnings")).toArray()) {
        const QJsonObject o = w.toObject();
        if (o.value(QStringLiteral("code")).toString() == QStringLiteral("id_prefix_guessed"))
            return o.value(QStringLiteral("prefix")).toString() == prefix;
    }
    return false;
}
}  // namespace

// A file-served project with no ids and no declared prefix: the first append
// takes the folder's letters and says so.
TEST(RoadmapWriteHalf, Ants5353GuessedPrefixWarnsOnTheFile) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    guard.setEnv("XDG_DATA_HOME", QDir(tmp.path()).filePath(QStringLiteral("xdg")).toUtf8());
    const QString rawRoot = QDir(tmp.path()).filePath(QStringLiteral("proj"));
    ASSERT_TRUE(writeFile(rawRoot + QStringLiteral("/ROADMAP.md"), noIdFixture()));
    const QString root = QFileInfo(rawRoot).canonicalFilePath();
    QJsonObject resp;
    {
        RemoteControl rc(nullptr);
        resp = rc.cmdRoadmapLogAppendForTest(appendReq(root, QStringLiteral("First."))).object();
    }
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(resp).toJson().toStdString();
    EXPECT_TRUE(warnsGuessed(resp, QStringLiteral("PROJ")))
        << QJsonDocument(resp).toJson().toStdString();
}

// The same on a freshly migrated project with no items, through append_batch.
TEST(RoadmapWriteHalf, Ants5353GuessedPrefixWarnsOnTheStoreBatch) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    const QString root = seedMigrated(guard, tmp, emptyFixture(), &projectId);
    ASSERT_FALSE(root.isEmpty());
    QJsonObject resp;
    {
        RemoteControl rc(nullptr);
        resp = rc.cmdRoadmapLogAppendBatchForTest(sectionBatchReq(root, QJsonArray{
            sectionBullet(QStringLiteral("First."))})).object();
    }
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(resp).toJson().toStdString();
    EXPECT_TRUE(warnsGuessed(resp, QStringLiteral("PROJ")))
        << QJsonDocument(resp).toJson().toStdString();
}

// A prefix the caller named, or one sniffed from existing ids, is no guess.
TEST(RoadmapWriteHalf, Ants5353ChosenPrefixDoesNotWarn) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    const QString root = seedMigrated(guard, tmp, fixture(), &projectId);
    ASSERT_FALSE(root.isEmpty());
    QJsonObject sniffed, named;
    {
        RemoteControl rc(nullptr);
        sniffed = rc.cmdRoadmapLogAppendForTest(appendReq(root, QStringLiteral("One."))).object();
        QJsonObject req = appendReq(root, QStringLiteral("Two."));
        req[QStringLiteral("id_prefix")] = QStringLiteral("DEMO");
        named = rc.cmdRoadmapLogAppendForTest(req).object();
    }
    ASSERT_TRUE(sniffed.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(sniffed).toJson().toStdString();
    ASSERT_TRUE(named.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(named).toJson().toStdString();
    for (const QJsonObject &r : {sniffed, named})
        for (const auto &w : r.value(QStringLiteral("warnings")).toArray())
            EXPECT_NE(w.toObject().value(QStringLiteral("code")).toString(),
                      QStringLiteral("id_prefix_guessed"))
                << QJsonDocument(r).toJson().toStdString();
}

// ------------------------------------------------------------- ANTS-5371 -----

// A migrated project with no items takes its first batch; the zero-bullet
// format gate belongs to the file path only.
TEST(RoadmapWriteHalf, Ants5371EmptyStoreProjectTakesABatch) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    const QString root = seedMigrated(guard, tmp, emptyFixture(), &projectId);
    ASSERT_FALSE(root.isEmpty());
    QJsonObject resp;
    {
        RemoteControl rc(nullptr);
        resp = rc.cmdRoadmapLogAppendBatchForTest(sectionBatchReq(root, QJsonArray{
            sectionBullet(QStringLiteral("First."))})).object();
    }
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(resp).toJson().toStdString();
    const QJsonArray ids = resp.value(QStringLiteral("ids")).toArray();
    ASSERT_EQ(ids.size(), 1);
    EXPECT_EQ(statusOf(ids.at(0).toString(), projectId), QStringLiteral("planned"));
}

// ANTS-6640 — create_section's gate is file-only too: the same empty project
// takes a new section instead of refusing unrecognised_format.
TEST(RoadmapWriteHalf, Ants6640EmptyStoreProjectTakesACreateSection) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    const QString root = seedMigrated(guard, tmp, emptyFixture(), &projectId);
    ASSERT_FALSE(root.isEmpty());
    QJsonObject req;
    req[QStringLiteral("caller_cwd")]    = root;
    req[QStringLiteral("op")]            = QStringLiteral("create_section");
    req[QStringLiteral("after_section")] = QStringLiteral("work");
    req[QStringLiteral("level")]         = 2;
    req[QStringLiteral("title")]         = QStringLiteral("Later");
    QJsonObject resp;
    {
        RemoteControl rc(nullptr);
        resp = rc.cmdRoadmapLogCreateSectionForTest(req).object();
    }
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(resp).toJson().toStdString();
    EXPECT_TRUE(readAll(root + QStringLiteral("/ROADMAP.md")).contains("## Later"));
}

// ------------------------------------------------------------- ANTS-5283 -----

// A dry run says whether the render would change any bytes: true before the
// first publish of a migrated file, false straight after it.
TEST(RoadmapWriteHalf, Ants5283DryRunSaysWhetherTheRenderWouldChange) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    const QString root = seedMigrated(guard, tmp, fixture(), &projectId);
    ASSERT_FALSE(root.isEmpty());

    RemoteControl rc(nullptr);
    QJsonObject r;
    r[QStringLiteral("caller_cwd")] = root;
    r[QStringLiteral("op")]         = QStringLiteral("render");
    QJsonObject dry = r;
    dry[QStringLiteral("dry_run")] = true;

    const QJsonObject owed = rc.cmdRoadmapLogRenderForTest(dry).object();
    ASSERT_TRUE(owed.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(owed).toJson().toStdString();
    EXPECT_TRUE(owed.value(QStringLiteral("would_change")).toBool())
        << QJsonDocument(owed).toJson().toStdString();

    ASSERT_TRUE(rc.cmdRoadmapLogRenderForTest(r).object()
                    .value(QStringLiteral("ok")).toBool());

    const QJsonObject clean = rc.cmdRoadmapLogRenderForTest(dry).object();
    ASSERT_TRUE(clean.value(QStringLiteral("ok")).toBool());
    ASSERT_TRUE(clean.contains(QStringLiteral("would_change")))
        << QJsonDocument(clean).toJson().toStdString();
    EXPECT_FALSE(clean.value(QStringLiteral("would_change")).toBool())
        << QJsonDocument(clean).toJson().toStdString();
}

// ANTS-5263, second half — with no `return`, a store-served flip or annotate
// echoes the compact post_bullets and not the whole bullet, which grows with
// every note. The compact form still shows the post-flip status (ANTS-4844).
TEST(RoadmapWriteHalf, Ants5263DefaultEchoIsCompact) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    const QString root = seedMigrated(guard, tmp, fixture(), &projectId);
    ASSERT_FALSE(root.isEmpty());
    RemoteControl rc(nullptr);

    QJsonObject flip;
    flip[QStringLiteral("caller_cwd")] = root;
    flip[QStringLiteral("op")]         = QStringLiteral("flip");
    flip[QStringLiteral("id")]         = QStringLiteral("DEMO-0007");
    flip[QStringLiteral("to_status")]  = QStringLiteral("shipped");
    flip[QStringLiteral("note")]       = QStringLiteral("Closed in a test.");
    QJsonObject dry = flip;
    dry[QStringLiteral("dry_run")] = true;

    for (const QJsonObject &req : {dry, flip}) {
        const QJsonObject resp = rc.cmdRoadmapLogFlipForTest(req).object();
        ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
            << QJsonDocument(resp).toJson().toStdString();
        EXPECT_FALSE(resp.contains(QStringLiteral("bullet")) ||
                     resp.contains(QStringLiteral("would_be_bullet")))
            << QJsonDocument(resp).toJson().toStdString();
        const QJsonArray post = resp.value(QStringLiteral("post_bullets")).toArray();
        ASSERT_EQ(post.size(), 1) << QJsonDocument(resp).toJson().toStdString();
        EXPECT_EQ(post.at(0).toObject().value(QStringLiteral("id")).toString(),
                  QStringLiteral("DEMO-0007"));
        EXPECT_EQ(post.at(0).toObject().value(QStringLiteral("status")).toString(),
                  QStringLiteral("shipped"))
            << QJsonDocument(resp).toJson().toStdString();
    }
}

// ANTS-5399 — a semantic write over a file that only drifted in layout buries
// its own change in a whole-file re-layout. The reply now says to publish the
// re-layout alone with op:"render" first. Never on render itself, and never
// when text was lost, where rendering first would lose the same text.
TEST(RoadmapWriteHalf, Ants5399LayoutDriftPointsAtRender) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    const QString root = seedMigrated(guard, tmp, fixture(), &projectId);
    ASSERT_FALSE(root.isEmpty());
    const QString roadmap = root + QStringLiteral("/ROADMAP.md");

    RemoteControl rc(nullptr);
    ASSERT_TRUE(rc.cmdRoadmapLogAppendForTest(
        appendReq(root, QStringLiteral("A settling bullet."))).object()
        .value(QStringLiteral("ok")).toBool());
    const QByteArray canonical = "- \xF0\x9F\x93\x8B [DEMO-0008] **A settling bullet.**";
    const auto restyle = [&] {
        QByteArray hand = readAll(roadmap);
        if (!hand.contains(canonical)) return false;
        hand.replace(canonical, "- TODO **DEMO-0008** A settling bullet.");
        return writeFile(roadmap, hand);
    };
    ASSERT_TRUE(restyle());

    QJsonObject dry = appendReq(root, QStringLiteral("A bullet after the restyle."));
    dry[QStringLiteral("dry_run")] = true;
    QJsonObject env = rc.cmdRoadmapLogAppendForTest(dry).object();
    ASSERT_EQ(env.value(QStringLiteral("would_discard_reason")).toString(),
              QStringLiteral("restyle_only"));
    EXPECT_TRUE(env.value(QStringLiteral("would_drift_hint")).toString()
                    .contains(QStringLiteral("op:\"render\"")))
        << QJsonDocument(env).toJson().toStdString();

    env = rc.cmdRoadmapLogAppendForTest(
        appendReq(root, QStringLiteral("A bullet after the restyle."))).object();
    ASSERT_TRUE(env.value(QStringLiteral("ok")).toBool());
    EXPECT_TRUE(env.value(QStringLiteral("drift_hint")).toString()
                    .contains(QStringLiteral("op:\"render\"")));

    // op:"render" is the remedy, so it does not name itself.
    ASSERT_TRUE(restyle());
    QJsonObject render;
    render[QStringLiteral("caller_cwd")] = root;
    render[QStringLiteral("op")]         = QStringLiteral("render");
    env = rc.cmdRoadmapLog(render).object();
    ASSERT_TRUE(env.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(env).toJson().toStdString();
    EXPECT_TRUE(env.value(QStringLiteral("publish_overwrote_file_text")).toBool());
    EXPECT_FALSE(env.contains(QStringLiteral("drift_hint")));
}

// ------------------------------------------------------------- ANTS-4661 -----

// The documented return/dry_run surface, driven against a MIGRATED project for
// every op that documents it: append, append_batch, flip and flip_batch, each
// as a preview and as a real write, each with return:"headline_only". Two
// fields once landed on one backend and not the other (ANTS-4508's
// `would_be_id`, ANTS-4570's `post_bullets`), and the fixtures that should have
// caught them ran on a fresh counter-strategy project, the path that worked.
//
// The contract this pins: asked for, `post_bullets` is PRESENT and carries one
// row per touched item, whose id is the one the reply names. So an absent key
// means "not asked for" and nothing else.
TEST(RoadmapWriteHalf, Ants4661ReturnSurfaceOnAMigratedProject) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    const QString root = seedMigrated(guard, tmp, fixture(), &projectId);
    ASSERT_FALSE(root.isEmpty());
    RemoteControl rc(nullptr);

    const auto dump = [](const QJsonObject &o) {
        return QJsonDocument(o).toJson().toStdString();
    };
    const auto postIds = [](const QJsonObject &o) {
        QStringList out;
        for (const auto &v : o.value(QStringLiteral("post_bullets")).toArray())
            out << v.toObject().value(QStringLiteral("id")).toString();
        return out;
    };
    const auto strings = [](const QJsonValue &v) {
        QStringList out;
        for (const auto &e : v.toArray()) out << e.toString();
        return out;
    };

    // append -------------------------------------------------------------
    for (const bool dry : {true, false}) {
        QJsonObject req = appendReq(root, QStringLiteral("Appended for 4661."));
        req[QStringLiteral("return")] = QStringLiteral("headline_only");
        if (dry) req[QStringLiteral("dry_run")] = true;
        const QJsonObject r = rc.cmdRoadmapLogAppendForTest(req).object();
        EXPECT_TRUE(r.value(QStringLiteral("ok")).toBool()) << dump(r);
        if (!r.value(QStringLiteral("ok")).toBool()) continue;
        const QString id = r.value(dry ? QStringLiteral("would_be_id")
                                       : QStringLiteral("id")).toString();
        EXPECT_FALSE(id.isEmpty()) << (dry ? "append preview: " : "append: ") << dump(r);
        EXPECT_EQ(postIds(r), QStringList{id})
            << (dry ? "append preview: " : "append: ") << dump(r);
    }

    // append_batch -------------------------------------------------------
    QStringList batchIds;
    for (const bool dry : {true, false}) {
        QJsonObject req;
        req[QStringLiteral("caller_cwd")] = root;
        req[QStringLiteral("op")]         = QStringLiteral("append_batch");
        req[QStringLiteral("section")]    = QStringLiteral("work");
        req[QStringLiteral("return")]     = QStringLiteral("headline_only");
        if (dry) req[QStringLiteral("dry_run")] = true;
        QJsonArray bullets;
        for (const char *h : {"Batch one for 4661.", "Batch two for 4661."}) {
            QJsonObject b;
            b[QStringLiteral("headline")] = QString::fromUtf8(h);
            b[QStringLiteral("status")]   = QStringLiteral("planned");
            b[QStringLiteral("kind")]     = QStringLiteral("implement");
            b[QStringLiteral("source")]   = QStringLiteral("test");
            b[QStringLiteral("layman")]   = QStringLiteral("A new thing.");
            bullets.append(b);
        }
        req[QStringLiteral("bullets")] = bullets;
        const QJsonObject r = rc.cmdRoadmapLogAppendBatchForTest(req).object();
        EXPECT_TRUE(r.value(QStringLiteral("ok")).toBool()) << dump(r);
        if (!r.value(QStringLiteral("ok")).toBool()) continue;
        const QStringList ids = strings(r.value(dry ? QStringLiteral("would_be_ids")
                                                    : QStringLiteral("ids")));
        EXPECT_EQ(ids.size(), 2) << (dry ? "append_batch preview: " : "append_batch: ")
                                 << dump(r);
        EXPECT_EQ(postIds(r), ids)
            << (dry ? "append_batch preview: " : "append_batch: ") << dump(r);
        if (!dry) batchIds = ids;
    }
    EXPECT_EQ(batchIds.size(), 2);

    // flip ---------------------------------------------------------------
    for (const bool dry : {true, false}) {
        QJsonObject req;
        req[QStringLiteral("caller_cwd")] = root;
        req[QStringLiteral("op")]         = QStringLiteral("flip");
        req[QStringLiteral("id")]         = QStringLiteral("DEMO-0007");
        req[QStringLiteral("to_status")]  = QStringLiteral("in-progress");
        req[QStringLiteral("return")]     = QStringLiteral("headline_only");
        if (dry) req[QStringLiteral("dry_run")] = true;
        const QJsonObject r = rc.cmdRoadmapLogFlipForTest(req).object();
        EXPECT_TRUE(r.value(QStringLiteral("ok")).toBool()) << dump(r);
        if (!r.value(QStringLiteral("ok")).toBool()) continue;
        EXPECT_EQ(postIds(r), QStringList{QStringLiteral("DEMO-0007")})
            << (dry ? "flip preview: " : "flip: ") << dump(r);
    }

    // flip_batch ---------------------------------------------------------
    for (const bool dry : {true, false}) {
        QJsonObject req;
        req[QStringLiteral("caller_cwd")] = root;
        req[QStringLiteral("op")]         = QStringLiteral("flip_batch");
        req[QStringLiteral("to_status")]  = QStringLiteral("in-progress");
        req[QStringLiteral("return")]     = QStringLiteral("headline_only");
        if (dry) req[QStringLiteral("dry_run")] = true;
        QJsonArray locators;
        for (const QString &id : batchIds)
            locators.append(QJsonObject{{QStringLiteral("id"), id}});
        req[QStringLiteral("locators")] = locators;
        const QJsonObject r = rc.cmdRoadmapLogFlipBatchForTest(req).object();
        EXPECT_TRUE(r.value(QStringLiteral("ok")).toBool()) << dump(r);
        if (!r.value(QStringLiteral("ok")).toBool()) continue;
        QStringList got = postIds(r);
        got.sort();
        QStringList want = batchIds;
        want.sort();
        EXPECT_EQ(got, want) << (dry ? "flip_batch preview: " : "flip_batch: ")
                             << dump(r);
    }

    // Not asked for: absent. On append, the opt-in op, that is the whole
    // meaning of an absent key.
    const QJsonObject plain = rc.cmdRoadmapLogAppendForTest(
        appendReq(root, QStringLiteral("Plain append for 4661."))).object();
    ASSERT_TRUE(plain.value(QStringLiteral("ok")).toBool()) << dump(plain);
    EXPECT_FALSE(plain.contains(QStringLiteral("post_bullets"))) << dump(plain);
}

// ANTS-6738 — a counter id takes the width the prefix's existing ids use.
// RetroDB's ids are unpadded (PASS-59-297) and an id_hint append issued
// PASS-59-0298. With DEMO-7 and DEMO-3 stored, append, a hinted append and
// append_batch all issue unpadded ids. The padded fixture above keeps four
// digits (Inv3Allocation).
TEST(RoadmapWriteHalf, Ants6738UnpaddedIdsStayUnpadded) {
    const auto dump = [](const QJsonObject &o) {
        return QJsonDocument(o).toJson(QJsonDocument::Compact).toStdString();
    };
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    QByteArray md = fixture();
    md.replace("DEMO-000", "DEMO-");
    const QString root = seedMigrated(guard, tmp, md, &projectId);
    ASSERT_FALSE(root.isEmpty());

    RemoteControl rc(nullptr);
    const QJsonObject plain =
        rc.cmdRoadmapLogAppendForTest(appendReq(root, QStringLiteral("Plain.")))
            .object();
    ASSERT_TRUE(plain.value(QStringLiteral("ok")).toBool()) << dump(plain);
    EXPECT_EQ(plain.value(QStringLiteral("id")).toString(), QStringLiteral("DEMO-8"));

    QJsonObject hinted = appendReq(root, QStringLiteral("Hinted."));
    hinted[QStringLiteral("id_hint")] = 12;
    const QJsonObject h = rc.cmdRoadmapLogAppendForTest(hinted).object();
    ASSERT_TRUE(h.value(QStringLiteral("ok")).toBool()) << dump(h);
    EXPECT_EQ(h.value(QStringLiteral("id")).toString(), QStringLiteral("DEMO-12"));

    QJsonObject bullet;
    bullet[QStringLiteral("status")]   = QStringLiteral("planned");
    bullet[QStringLiteral("headline")] = QStringLiteral("Batched.");
    bullet[QStringLiteral("kind")]     = QStringLiteral("implement");
    bullet[QStringLiteral("source")]   = QStringLiteral("test");
    bullet[QStringLiteral("layman")]   = QStringLiteral("A batched thing.");
    QJsonObject req;
    req[QStringLiteral("caller_cwd")] = root;
    req[QStringLiteral("op")]         = QStringLiteral("append_batch");
    req[QStringLiteral("section")]    = QStringLiteral("work");
    req[QStringLiteral("bullets")]    = QJsonArray{ bullet };
    const QJsonObject b = rc.cmdRoadmapLogAppendBatchForTest(req).object();
    ASSERT_TRUE(b.value(QStringLiteral("ok")).toBool()) << dump(b);
    EXPECT_EQ(b.value(QStringLiteral("ids")).toArray().at(0).toString(),
              QStringLiteral("DEMO-13"));
}

// ANTS-6780 — one stray padded id does not set the width. RetroDB kept a
// dropped PASS-59-0298 among unpadded ids, and every later append padded.
// DEMO-7 and DEMO-3 with a dropped DEMO-0005: append issues DEMO-8.
TEST(RoadmapWriteHalf, Ants6780OneStrayPaddedIdDoesNotPad) {
    const auto dump = [](const QJsonObject &o) {
        return QJsonDocument(o).toJson(QJsonDocument::Compact).toStdString();
    };
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    QByteArray md = fixture();
    md.replace("DEMO-000", "DEMO-");
    md.replace("## Bundles\n",
               "- \xF0\x9F\x9A\xAB [DEMO-0005] **A dropped item.**\n"
               "  Layman: A dropped thing.\n"
               "  Kind: chore.\n"
               "  Source: seed.\n"
               "\n"
               "## Bundles\n");
    const QString root = seedMigrated(guard, tmp, md, &projectId);
    ASSERT_FALSE(root.isEmpty());

    RemoteControl rc(nullptr);
    const QJsonObject plain =
        rc.cmdRoadmapLogAppendForTest(appendReq(root, QStringLiteral("Plain.")))
            .object();
    ASSERT_TRUE(plain.value(QStringLiteral("ok")).toBool()) << dump(plain);
    EXPECT_EQ(plain.value(QStringLiteral("id")).toString(), QStringLiteral("DEMO-8"));
}

// ANTS-7272 — the markdown path takes the same width rule as the store: an
// unmigrated project whose ids are unpadded gets an unpadded id.
TEST(RoadmapWriteHalf, Ants7272MarkdownPathKeepsThePrefixWidth) {
    const auto dump = [](const QJsonObject &o) {
        return QJsonDocument(o).toJson(QJsonDocument::Compact).toStdString();
    };
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    QByteArray md = fixture();
    md.replace("DEMO-000", "DEMO-");
    QFile f(tmp.path() + QStringLiteral("/ROADMAP.md"));
    ASSERT_TRUE(f.open(QIODevice::WriteOnly));
    f.write(md);
    f.close();
    QFile counter(tmp.path() + QStringLiteral("/.roadmap-counter"));
    ASSERT_TRUE(counter.open(QIODevice::WriteOnly));
    counter.write("7\n");
    counter.close();

    RemoteControl rc(nullptr);
    const QJsonObject plain =
        rc.cmdRoadmapLogAppendForTest(appendReq(tmp.path(), QStringLiteral("Plain.")))
            .object();
    ASSERT_TRUE(plain.value(QStringLiteral("ok")).toBool()) << dump(plain);
    EXPECT_EQ(plain.value(QStringLiteral("id")).toString(), QStringLiteral("DEMO-8"));
}

// ANTS-6916 — a write publishes the text its validating render built. A real
// append builds the project's text as many times as its dry run does: once,
// with no second render after the commit.
TEST(RoadmapWriteHalf, Ants6916WritePublishesTheValidatedText) {
    const auto dump = [](const QJsonObject &o) {
        return QJsonDocument(o).toJson(QJsonDocument::Compact).toStdString();
    };
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    const QString root = seedMigrated(guard, tmp, fixture(), &projectId);
    ASSERT_FALSE(root.isEmpty());

    RemoteControl rc(nullptr);
    // The first write stamps the file, so neither call below takes a pre-image.
    const QJsonObject warm =
        rc.cmdRoadmapLogAppendForTest(appendReq(root, QStringLiteral("Warm-up."))).object();
    ASSERT_TRUE(warm.value(QStringLiteral("ok")).toBool()) << dump(warm);

    QJsonObject dryReq = appendReq(root, QStringLiteral("Previewed."));
    dryReq[QStringLiteral("dry_run")] = true;
    int before = RoadmapRender::testing::compositions;
    const QJsonObject dry = rc.cmdRoadmapLogAppendForTest(dryReq).object();
    const int dryBuilds = RoadmapRender::testing::compositions - before;
    ASSERT_TRUE(dry.value(QStringLiteral("ok")).toBool()) << dump(dry);

    before = RoadmapRender::testing::compositions;
    const QJsonObject real =
        rc.cmdRoadmapLogAppendForTest(appendReq(root, QStringLiteral("Published."))).object();
    const int realBuilds = RoadmapRender::testing::compositions - before;
    ASSERT_TRUE(real.value(QStringLiteral("ok")).toBool()) << dump(real);

    EXPECT_EQ(dryBuilds, 1);
    EXPECT_EQ(realBuilds, dryBuilds) << "the publish rendered the project again";
    EXPECT_TRUE(readAll(root + QStringLiteral("/ROADMAP.md")).contains("Published."));
}

// ANTS-6916 — the other half: another session commits between this write's
// commit and its publish, so the text the dry render built is stale and the
// publish renders again. The file holds both items.
TEST(RoadmapWriteHalf, Ants6916ForeignCommitBeforePublishRendersAgain) {
    const auto dump = [](const QJsonObject &o) {
        return QJsonDocument(o).toJson(QJsonDocument::Compact).toStdString();
    };
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    const QString root = seedMigrated(guard, tmp, fixture(), &projectId);
    ASSERT_FALSE(root.isEmpty());

    RemoteControl rc(nullptr);
    bool fired = false;
    RoadmapWrite::setBeforePublishHookForTest([&rc, &root, &fired, &dump] {
        RoadmapWrite::setBeforePublishHookForTest({});
        fired = true;
        const QJsonObject r = rc.cmdRoadmapLogAppendForTest(
            appendReq(root, QStringLiteral("Other session."))).object();
        EXPECT_TRUE(r.value(QStringLiteral("ok")).toBool()) << dump(r);
    });
    const QJsonObject mine =
        rc.cmdRoadmapLogAppendForTest(appendReq(root, QStringLiteral("This session."))).object();
    RoadmapWrite::setBeforePublishHookForTest({});
    ASSERT_TRUE(fired) << "the seam never ran";
    ASSERT_TRUE(mine.value(QStringLiteral("ok")).toBool()) << dump(mine);

    const QByteArray text = readAll(root + QStringLiteral("/ROADMAP.md"));
    EXPECT_TRUE(text.contains("This session."));
    EXPECT_TRUE(text.contains("Other session."))
        << "the publish wrote text built before another session's commit";
}

// ANTS-6466 — a store append allocates its id and runs the duplicate check
// inside the write transaction. Another session's append lands after this
// call's reads and before its transaction (setBeforeBeginHookForTest): this
// append takes the next id, and an exact-duplicate headline is refused.
TEST(RoadmapWriteHalf, Ants6466AppendRechecksInsideTheTransaction) {
    const auto dump = [](const QJsonObject &o) {
        return QJsonDocument(o).toJson(QJsonDocument::Compact).toStdString();
    };
    struct Leg { const char *name; const char *other; const char *mine; };
    const Leg legs[] = {
        {"id", "Other session.", "This session."},
        {"duplicate", "Same headline.", "Same headline."},
    };
    for (const Leg &leg : legs) {
        SCOPED_TRACE(leg.name);
        ants_test::XdgGuard guard;
        QTemporaryDir tmp;
        ASSERT_TRUE(tmp.isValid());
        qint64 projectId = 0;
        const QString root = seedMigrated(guard, tmp, fixture(), &projectId);
        ASSERT_FALSE(root.isEmpty());

        RemoteControl rc(nullptr);
        QString otherId;
        RoadmapWrite::setBeforeBeginHookForTest([&rc, &root, &otherId, &leg, &dump] {
            RoadmapWrite::setBeforeBeginHookForTest({});
            const QJsonObject r = rc.cmdRoadmapLogAppendForTest(
                appendReq(root, QString::fromUtf8(leg.other))).object();
            EXPECT_TRUE(r.value(QStringLiteral("ok")).toBool()) << dump(r);
            otherId = r.value(QStringLiteral("id")).toString();
        });
        const QJsonObject mine = rc.cmdRoadmapLogAppendForTest(
            appendReq(root, QString::fromUtf8(leg.mine))).object();
        RoadmapWrite::setBeforeBeginHookForTest({});
        ASSERT_EQ(otherId, QStringLiteral("DEMO-0008"));

        auto store = openStore(RoadmapStore::Access::Interactive);
        ASSERT_TRUE(store);
        const auto items = store->listItems(projectId);
        ASSERT_TRUE(items.has_value());
        int mineCount = 0;
        for (const RoadmapStore::ItemRef &i : *items)
            if (i.headline == QString::fromUtf8(leg.mine)) ++mineCount;

        if (QByteArray(leg.name) == "id") {
            EXPECT_TRUE(mine.value(QStringLiteral("ok")).toBool()) << dump(mine);
            EXPECT_EQ(mine.value(QStringLiteral("id")).toString(),
                      QStringLiteral("DEMO-0009"));
            EXPECT_EQ(mineCount, 1);
        } else {
            EXPECT_FALSE(mine.value(QStringLiteral("ok")).toBool()) << dump(mine);
            EXPECT_EQ(mine.value(QStringLiteral("code")).toString(),
                      QStringLiteral("duplicate_item")) << dump(mine);
            EXPECT_EQ(mine.value(QStringLiteral("duplicate_of")).toString(),
                      QStringLiteral("DEMO-0008")) << dump(mine);
            EXPECT_EQ(mineCount, 1) << "the duplicate was written";
        }
    }
}

// ANTS-6781 — append_batch does the same inside its transaction: another
// session's append between this call's reads and its BEGIN moves the batch
// to the next ids, re-resolves its {{id:N}} citations, and an exact-duplicate
// headline refuses the whole call.
TEST(RoadmapWriteHalf, Ants6781AppendBatchRechecksInsideTheTransaction) {
    const auto dump = [](const QJsonObject &o) {
        return QJsonDocument(o).toJson(QJsonDocument::Compact).toStdString();
    };
    const auto bullet = [](const QString &headline, const QString &body) {
        QJsonObject b;
        b[QStringLiteral("status")]   = QStringLiteral("planned");
        b[QStringLiteral("headline")] = headline;
        b[QStringLiteral("kind")]     = QStringLiteral("implement");
        b[QStringLiteral("source")]   = QStringLiteral("test");
        b[QStringLiteral("layman")]   = QStringLiteral("A batched thing.");
        if (!body.isEmpty()) b[QStringLiteral("body")] = body;
        return b;
    };
    struct Leg { const char *name; const char *other; const char *first; };
    const Leg legs[] = {
        {"id", "Other session.", "First of the batch."},
        {"duplicate", "Same headline.", "Same headline."},
    };
    for (const Leg &leg : legs) {
        SCOPED_TRACE(leg.name);
        ants_test::XdgGuard guard;
        QTemporaryDir tmp;
        ASSERT_TRUE(tmp.isValid());
        qint64 projectId = 0;
        const QString root = seedMigrated(guard, tmp, fixture(), &projectId);
        ASSERT_FALSE(root.isEmpty());

        RemoteControl rc(nullptr);
        QString otherId;
        RoadmapWrite::setBeforeBeginHookForTest([&rc, &root, &otherId, &leg, &dump] {
            RoadmapWrite::setBeforeBeginHookForTest({});
            const QJsonObject r = rc.cmdRoadmapLogAppendForTest(
                appendReq(root, QString::fromUtf8(leg.other))).object();
            EXPECT_TRUE(r.value(QStringLiteral("ok")).toBool()) << dump(r);
            otherId = r.value(QStringLiteral("id")).toString();
        });
        QJsonObject req;
        req[QStringLiteral("caller_cwd")] = root;
        req[QStringLiteral("op")]         = QStringLiteral("append_batch");
        req[QStringLiteral("section")]    = QStringLiteral("work");
        req[QStringLiteral("bullets")]    = QJsonArray{
            bullet(QString::fromUtf8(leg.first), QString()),
            bullet(QStringLiteral("Second of the batch."),
                   QStringLiteral("Follows {{id:0}}.")),
        };
        const QJsonObject mine = rc.cmdRoadmapLogAppendBatchForTest(req).object();
        RoadmapWrite::setBeforeBeginHookForTest({});
        ASSERT_EQ(otherId, QStringLiteral("DEMO-0008"));

        auto store = openStore(RoadmapStore::Access::Interactive);
        ASSERT_TRUE(store);
        const auto items = store->listItems(projectId);
        ASSERT_TRUE(items.has_value());
        int firstCount = 0, secondCount = 0;
        qint64 secondPk = 0;
        for (const RoadmapStore::ItemRef &i : *items) {
            if (i.headline == QString::fromUtf8(leg.first)) ++firstCount;
            if (i.headline == QStringLiteral("Second of the batch.")) {
                ++secondCount;
                secondPk = i.itemPk;
            }
        }

        if (QByteArray(leg.name) == "id") {
            ASSERT_TRUE(mine.value(QStringLiteral("ok")).toBool()) << dump(mine);
            EXPECT_EQ(mine.value(QStringLiteral("ids")).toArray(),
                      (QJsonArray{QStringLiteral("DEMO-0009"), QStringLiteral("DEMO-0010")}))
                << dump(mine);
            EXPECT_EQ(firstCount, 1);
            ASSERT_EQ(secondCount, 1);
            const auto second = store->readItem(secondPk);
            ASSERT_TRUE(second.has_value());
            EXPECT_EQ(second->id, QStringLiteral("DEMO-0010"));
            EXPECT_TRUE(second->body.contains(QStringLiteral("Follows DEMO-0009.")))
                << "the citation was not re-resolved: "
                << second->body.toStdString();
        } else {
            EXPECT_FALSE(mine.value(QStringLiteral("ok")).toBool()) << dump(mine);
            EXPECT_EQ(mine.value(QStringLiteral("code")).toString(),
                      QStringLiteral("duplicate_item")) << dump(mine);
            EXPECT_EQ(mine.value(QStringLiteral("duplicate_of")).toString(),
                      QStringLiteral("DEMO-0008")) << dump(mine);
            EXPECT_EQ(firstCount, 1) << "the duplicate was written";
            EXPECT_EQ(secondCount, 0) << "part of a refused batch was written";
        }
    }
}

// ANTS-6737 — § 3.9's unversioned archive survives a migration and a render:
// discovery takes it as a source, its slugs carry `unversioned-`, the load
// places it, and a render writes it back with its item.
TEST(RoadmapWriteHalf, Ants6737UnversionedArchiveMigratesAndRenders) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString rawRoot = QDir(tmp.path()).filePath(QStringLiteral("proj"));
    ASSERT_TRUE(writeFile(rawRoot + QStringLiteral("/docs/roadmap/unversioned.md"),
        "## Shipped, version not known\n"
        "\n"
        "- \xE2\x9C\x85 [DEMO-0002] **Old work.**\n"
        "  Layman: Old thing.\n"
        "  Kind: fix.\n"
        "  Source: seed.\n"));
    qint64 projectId = 0;
    const QString root = seedMigrated(guard, tmp, fixture(), &projectId);
    ASSERT_FALSE(root.isEmpty()) << "the migration refused the archive";

    {
        auto store = openStore(RoadmapStore::Access::Interactive);
        ASSERT_TRUE(store);
        const auto sections = store->listSections(projectId);
        ASSERT_TRUE(sections.has_value());
        bool found = false;
        for (const auto &s : *sections)
            if (s.sourcePath
                && *s.sourcePath == QStringLiteral("docs/roadmap/unversioned.md")) {
                found = true;
                EXPECT_TRUE(s.slug.startsWith(QStringLiteral("unversioned-")))
                    << s.slug.toStdString();
            }
        EXPECT_TRUE(found) << "no section came from unversioned.md";
    }

    RemoteControl rc(nullptr);
    QJsonObject req;
    req[QStringLiteral("caller_cwd")] = root;
    req[QStringLiteral("op")]         = QStringLiteral("render");
    const QJsonObject r = rc.cmdRoadmapLog(req).object();
    ASSERT_TRUE(r.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(r).toJson(QJsonDocument::Compact).toStdString();
    EXPECT_TRUE(readAll(root + QStringLiteral("/docs/roadmap/unversioned.md"))
                    .contains("[DEMO-0002]"));
}

// ------------------------------------------------------------- ANTS-6828 -----
// `before_id` on append and append_batch files the new items directly before a
// named item, in input order, in one call.

TEST(RoadmapWriteHalf, Ants6828AppendFilesBeforeAnItem) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    const QString root = seedMigrated(guard, tmp, fixture(), &projectId);
    ASSERT_FALSE(root.isEmpty());
    QJsonObject req = appendReq(root, QStringLiteral("Filed in the middle."));
    req[QStringLiteral("before_id")] = QStringLiteral("DEMO-0003");
    QJsonObject resp;
    {
        RemoteControl rc(nullptr);
        resp = rc.cmdRoadmapLogAppendForTest(req).object();
    }
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(resp).toJson().toStdString();
    const QString file = QString::fromUtf8(readAll(root + QStringLiteral("/ROADMAP.md")));
    const int open    = file.indexOf(QStringLiteral("[DEMO-0007]"));
    const int added   = file.indexOf(QStringLiteral("**Filed in the middle.**"));
    const int shipped = file.indexOf(QStringLiteral("[DEMO-0003]"));
    ASSERT_GE(added, 0) << file.toStdString();
    EXPECT_LT(open, added) << file.toStdString();
    EXPECT_LT(added, shipped) << file.toStdString();
}

TEST(RoadmapWriteHalf, Ants6828AppendBatchFilesBeforeAnItem) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    const QString root = seedMigrated(guard, tmp, fixture(), &projectId);
    ASSERT_FALSE(root.isEmpty());
    QJsonObject req = sectionBatchReq(root, QJsonArray{
        sectionBullet(QStringLiteral("First new.")),
        sectionBullet(QStringLiteral("Lands in Bundles."), QStringLiteral("bundles")),
        sectionBullet(QStringLiteral("Second new."))});
    req[QStringLiteral("before_id")] = QStringLiteral("DEMO-0007");
    QJsonObject resp;
    {
        RemoteControl rc(nullptr);
        resp = rc.cmdRoadmapLogAppendBatchForTest(req).object();
    }
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(resp).toJson().toStdString();
    const QString file = QString::fromUtf8(readAll(root + QStringLiteral("/ROADMAP.md")));
    const int first   = file.indexOf(QStringLiteral("**First new.**"));
    const int second  = file.indexOf(QStringLiteral("**Second new.**"));
    const int open    = file.indexOf(QStringLiteral("[DEMO-0007]"));
    const int shipped = file.indexOf(QStringLiteral("[DEMO-0003]"));
    const int bundles = file.indexOf(QStringLiteral("## Bundles"));
    const int other   = file.indexOf(QStringLiteral("**Lands in Bundles.**"));
    ASSERT_GE(first, 0) << file.toStdString();
    EXPECT_LT(first, second) << "input order was not kept: " << file.toStdString();
    EXPECT_LT(second, open) << file.toStdString();
    EXPECT_LT(open, shipped) << "the items from before_id on lost their order";
    EXPECT_GT(other, bundles) << "a bullet naming another section left it";
}

// Each breach refuses before anything is written, on both ops.
TEST(RoadmapWriteHalf, Ants6828BadBeforeIdWritesNothing) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    qint64 projectId = 0;
    const QString root = seedMigrated(guard, tmp, fixture(), &projectId);
    ASSERT_FALSE(root.isEmpty());
    const QByteArray before = readAll(root + QStringLiteral("/ROADMAP.md"));
    struct Leg { const char *name; const char *beforeId; const char *section; };
    const Leg legs[] = {
        {"unknown item", "DEMO-0999", "work"},
        {"item in another section", "DEMO-0007", "bundles"},
        {"empty", "", "work"},
    };
    for (const Leg &leg : legs) {
        SCOPED_TRACE(leg.name);
        QJsonObject one = appendReq(root, QStringLiteral("Not filed."));
        one[QStringLiteral("section")]   = QString::fromUtf8(leg.section);
        one[QStringLiteral("before_id")] = QString::fromUtf8(leg.beforeId);
        QJsonObject batch = sectionBatchReq(root, QJsonArray{
            sectionBullet(QStringLiteral("Not filed either."))});
        batch[QStringLiteral("section")]   = QString::fromUtf8(leg.section);
        batch[QStringLiteral("before_id")] = QString::fromUtf8(leg.beforeId);
        RemoteControl rc(nullptr);
        for (const QJsonObject &resp : {rc.cmdRoadmapLogAppendForTest(one).object(),
                                        rc.cmdRoadmapLogAppendBatchForTest(batch).object()}) {
            EXPECT_EQ(resp.value(QStringLiteral("code")).toString(), QStringLiteral("bad_args"))
                << QJsonDocument(resp).toJson().toStdString();
        }
        EXPECT_EQ(readAll(root + QStringLiteral("/ROADMAP.md")), before);
    }
}

// A roadmap the store does not serve has no positions to file by.
TEST(RoadmapWriteHalf, Ants6828BeforeIdOnTheFileRefuses) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    guard.setEnv("XDG_DATA_HOME", QDir(tmp.path()).filePath(QStringLiteral("xdg")).toUtf8());
    const QString rawRoot = QDir(tmp.path()).filePath(QStringLiteral("proj"));
    ASSERT_TRUE(writeFile(rawRoot + QStringLiteral("/ROADMAP.md"), fixture()));
    ASSERT_TRUE(writeFile(rawRoot + QStringLiteral("/.roadmap-counter"), "7\n"));
    const QString root = QFileInfo(rawRoot).canonicalFilePath();
    const QByteArray before = readAll(root + QStringLiteral("/ROADMAP.md"));
    QJsonObject one = appendReq(root, QStringLiteral("Not filed."));
    one[QStringLiteral("before_id")] = QStringLiteral("DEMO-0003");
    QJsonObject batch = sectionBatchReq(root, QJsonArray{
        sectionBullet(QStringLiteral("Not filed either."))});
    batch[QStringLiteral("before_id")] = QStringLiteral("DEMO-0003");
    RemoteControl rc(nullptr);
    for (const QJsonObject &resp : {rc.cmdRoadmapLogAppendForTest(one).object(),
                                    rc.cmdRoadmapLogAppendBatchForTest(batch).object()}) {
        EXPECT_EQ(resp.value(QStringLiteral("code")).toString(),
                  QStringLiteral("unsupported_format"))
            << QJsonDocument(resp).toJson().toStdString();
    }
    EXPECT_EQ(readAll(root + QStringLiteral("/ROADMAP.md")), before);
}

// ANTS-4073 — roadmap-format.md § 3.9's phase archives (`P01.md`,
// `P07.5.md`) survive a migration and a render. Discovery orders them after
// every version archive and before `unversioned.md`; their slugs carry the
// designator lower-cased with `.` as `-` (ANTS-3766 § 2.3); the load places
// them; and a render writes each back with its item.
TEST(RoadmapWriteHalf, Ants4073PhaseArchivesMigrateAndRender) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString rawRoot = QDir(tmp.path()).filePath(QStringLiteral("proj"));
    const auto archive = [&](const char *name, const char *id) {
        return writeFile(rawRoot + QStringLiteral("/docs/roadmap/")
                             + QLatin1String(name),
                         QByteArray("## Closed block\n\n- \xE2\x9C\x85 [") + id
                             + "] **Old work.**\n  Layman: Old thing.\n"
                               "  Kind: fix.\n  Source: seed.\n");
    };
    ASSERT_TRUE(archive("0.6.md", "DEMO-0101"));
    ASSERT_TRUE(archive("P01.md", "DEMO-0102"));
    ASSERT_TRUE(archive("P07.5.md", "DEMO-0103"));
    ASSERT_TRUE(archive("unversioned.md", "DEMO-0104"));
    qint64 projectId = 0;
    const QString root = seedMigrated(guard, tmp, fixture(), &projectId);
    ASSERT_FALSE(root.isEmpty()) << "the migration refused a phase archive";

    {
        QString err;
        const auto disc = RoadmapMigrate::findRoadmaps(root, &err);
        ASSERT_TRUE(disc.has_value()) << err.toStdString();
        QStringList names;
        for (const auto &s : disc->sources)
            names << QFileInfo(s.path).fileName();
        EXPECT_EQ(names, (QStringList{QStringLiteral("ROADMAP.md"),
                                      QStringLiteral("0.6.md"),
                                      QStringLiteral("P07.5.md"),
                                      QStringLiteral("P01.md"),
                                      QStringLiteral("unversioned.md")}))
            << names.join(QLatin1Char(' ')).toStdString();
    }

    {
        auto store = openStore(RoadmapStore::Access::Interactive);
        ASSERT_TRUE(store);
        const auto sections = store->listSections(projectId);
        ASSERT_TRUE(sections.has_value());
        QHash<QString, QString> slugOf;
        for (const auto &s : *sections)
            if (s.sourcePath) slugOf.insert(*s.sourcePath, s.slug);
        EXPECT_EQ(slugOf.value(QStringLiteral("docs/roadmap/P01.md")),
                  QStringLiteral("p01-closed-block"));
        EXPECT_EQ(slugOf.value(QStringLiteral("docs/roadmap/P07.5.md")),
                  QStringLiteral("p07-5-closed-block"));
    }

    RemoteControl rc(nullptr);
    QJsonObject req;
    req[QStringLiteral("caller_cwd")] = root;
    req[QStringLiteral("op")]         = QStringLiteral("render");
    const QJsonObject r = rc.cmdRoadmapLog(req).object();
    ASSERT_TRUE(r.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(r).toJson(QJsonDocument::Compact).toStdString();
    EXPECT_TRUE(readAll(root + QStringLiteral("/docs/roadmap/P01.md"))
                    .contains("[DEMO-0102]"));
    EXPECT_TRUE(readAll(root + QStringLiteral("/docs/roadmap/P07.5.md"))
                    .contains("[DEMO-0103]"));
}

// ANTS-7266 — a write that touches more items than the bullet echo's cap
// (25) previews the same items every time: the ones filed first. It took them
// from a QSet, so hash order chose which 25, and that order moves with the
// hash seed. Each round below re-seeds and builds a fresh set, so pre-fix it
// almost surely picks a different 25 from the expected ones.
TEST(RoadmapWriteHalf, Ants7266TouchedBulletCapPicksAStableSet) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());

    constexpr int kItems = 30;
    QByteArray md =
        "<!-- ants-roadmap-format: 1 -->\n\n# Demo \xE2\x80\x94 Roadmap\n\n";
    md += kPad;
    md += "\n## Work\n\n";
    for (int n = 101; n < 101 + kItems; ++n)
        md += "- \xF0\x9F\x93\x8B [DEMO-0" + QByteArray::number(n) + "] **Item "
              + QByteArray::number(n) + ".**\n  Layman: A thing.\n  Kind: fix.\n"
              "  Source: seed.\n\n";
    qint64 projectId = 0;
    const QString root = seedMigrated(guard, tmp, md, &projectId);
    ASSERT_FALSE(root.isEmpty());

    // The expected 25: the first filed, which is the lowest item_pk.
    QList<QPair<qint64, QString>> byPk;
    {
        auto store = openStore(RoadmapStore::Access::Interactive);
        ASSERT_TRUE(store);
        for (int n = 101; n < 101 + kItems; ++n) {
            const QString id = QStringLiteral("DEMO-0%1").arg(n);
            QString err;
            const auto pk = store->findItem(projectId, id, &err);
            ASSERT_TRUE(pk) << id.toStdString() << ": " << err.toStdString();
            byPk.append({*pk, id});
        }
    }
    std::sort(byPk.begin(), byPk.end());
    QStringList expected;
    for (int i = 0; i < 25; ++i) expected.append(byPk.at(i).second);
    std::sort(expected.begin(), expected.end());

    for (int round = 0; round < 3; ++round) {
        QHashSeed::resetRandomGlobalSeed();
        auto store = openStore(RoadmapStore::Access::Interactive);
        ASSERT_TRUE(store);
        auto mutate = [&](QString *err) {
            for (const auto &p : byPk)
                if (!store->setItemField(p.first, QStringLiteral("headline"),
                                         p.second + QStringLiteral(" edited."),
                                         QStringLiteral("asserted"), err))
                    return false;
            return true;
        };
        RoadmapRender::Outcome outcome;
        QString err;
        const auto r = RoadmapWrite::commitAndRender(
            *store, projectId, root, root + QStringLiteral("/ROADMAP.md"),
            /*dryRun=*/true, mutate, &outcome, &err);
        ASSERT_EQ(r, RoadmapWrite::Result::Ok) << err.toStdString();
        EXPECT_EQ(outcome.touchedBullets.keys().join(u',').toStdString(),
                  expected.join(u',').toStdString())
            << "round " << round << ": the capped echo must be the first 25 filed";
    }
}
