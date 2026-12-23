// Feature-conformance test for ANTS-4908 — Colony's work queue: the store's
// record and the rules over it.
// Contract: docs/specs/ANTS-4908-colony-work-queue.md (pointer: spec.md here).
//
// Every store is a file in a QTemporaryDir, never RoadmapStore::defaultPath().

#include "../../_support/roadmapstoreaccess.h"

#include "colonyqueue.h"
#include "roadmapexport.h"
#include "roadmapmigrateverb.h"
#include "roadmaprender.h"
#include "roadmapstore.h"

#include <gtest/gtest.h>

#include <QBuffer>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <QSqlQuery>
#include <QStringList>
#include <QTemporaryDir>
#include <QTimeZone>
#include <QVariant>

#include <functional>
#include <future>
#include <latch>
#include <memory>
#include <utility>
#include <vector>

namespace {

const QDateTime kNow(QDate(2026, 12, 23), QTime(1, 0), QTimeZone::utc());
const QString kOwnerA = QStringLiteral("/work/demo-colony/A");
const QString kOwnerB = QStringLiteral("/work/demo-colony/B");
const QJsonArray kLane{QStringLiteral("src/foo.cpp"), QStringLiteral("tests/features/foo/")};
const QJsonObject kDone{{"outcome", "done"}, {"summary", "Built."},
                        {"commit", "0123abc"}, {"changes", QJsonArray()}};

std::string dump(const QJsonObject &o) {
    return QJsonDocument(o).toJson(QJsonDocument::Compact).toStdString();
}
bool ok(const QJsonObject &r) { return r.value(QStringLiteral("ok")).toBool(); }
std::string code(const QJsonObject &r) {
    return r.value(QStringLiteral("code")).toString().toStdString();
}
std::string id(const QJsonObject &r) {
    return r.value(QStringLiteral("id")).toString().toStdString();
}
QString itemId(int n) { return QStringLiteral("DEMO-%1").arg(n, 4, 10, QLatin1Char('0')); }

// A project of `items` planned items, DEMO-0001 up. Each carries another
// `extras` key, one that sorts after "colony".
struct Fixture {
    QTemporaryDir dir;
    std::unique_ptr<RoadmapStore> store;
    qint64 project = 0;

    QString path() const { return dir.filePath(QStringLiteral("store.sqlite")); }
    QString root() const { return dir.filePath(QStringLiteral("proj")); }

    bool init(int items) {
        QString err;
        store = std::make_unique<RoadmapStore>(path());
        if (!dir.isValid() || !QDir().mkpath(root()) || !store->open(&err)) {
            ADD_FAILURE() << "open: " << err.toStdString();
            return false;
        }
        project = store->registerProject(root(), QStringLiteral("Demo"),
                                         QStringLiteral("demo"), &err).value_or(0);
        const auto section = store->addSection(project, QStringLiteral("work"),
                                               QStringLiteral("Work"), 2, 0, std::nullopt, &err);
        if (!section) {
            ADD_FAILURE() << "seed: " << err.toStdString();
            return false;
        }
        for (int i = 1; i <= items; ++i)
            if (!add(*section, i, itemId(i)))
                return false;
        return true;
    }
    bool add(qint64 section, int position, const QString &itemId) {
        RoadmapStore::ItemWrite w;
        w.projectId = project;
        w.sectionId = section;
        w.position = position;
        w.id = itemId;
        w.status = QStringLiteral("planned");
        w.headline = QStringLiteral("Item %1.").arg(position);
        w.kind = QStringLiteral("implement");
        w.source = QStringLiteral("test");
        w.layman = QStringLiteral("A plain sentence.");
        w.lastModified = QStringLiteral("2026-01-01");
        w.extras = {{QStringLiteral("source_kind"), QStringLiteral("odd")}};
        QString err;
        const bool put = store->putItem(w, &err).has_value();
        EXPECT_TRUE(put) << "seed: " << err.toStdString();
        return put;
    }

    QJsonObject queue(int n, const QDateTime &now = kNow) {
        return ColonyQueue::queue(*store, project, itemId(n), kLane, now);
    }
    QJsonObject claim(const QString &owner, const QString &which = {},
                      const QDateTime &now = kNow) {
        return ColonyQueue::claim(*store, project, owner, which, now);
    }
    QJsonObject record(int n) {
        const auto rows = store->colonyRows(project, itemId(n));
        return rows && !rows->isEmpty() ? rows->first().record : QJsonObject();
    }
    // One column of an item, straight from the table.
    QString raw(int n, const char *column) {
        QSqlQuery q(RoadmapStoreTestAccess::db(*store));
        q.prepare(QStringLiteral("SELECT %1 FROM item WHERE id = ?").arg(QLatin1String(column)));
        q.addBindValue(itemId(n));
        return q.exec() && q.next() ? q.value(0).toString() : QStringLiteral("<no row>");
    }
    qint64 scalar(const char *sql) {
        QSqlQuery q(RoadmapStoreTestAccess::db(*store));
        return q.exec(QLatin1String(sql)) && q.next() ? q.value(0).toLongLong() : -1;
    }
    QByteArray exported() {
        QBuffer out;
        out.open(QIODevice::WriteOnly);
        QString err;
        EXPECT_TRUE(RoadmapExport::writeProject(*store, QStringLiteral("demo"), &out, &err))
            << err.toStdString();
        return out.data();
    }
    QHash<QString, QString> rendered() {
        RoadmapRender::Options o;
        o.liveRoadmapPath = root() + QStringLiteral("/ROADMAP.md");
        o.dryRun = true;
        QHash<QString, QString> files;
        QString err;
        const auto out = RoadmapRender::render(*store, project, root(), o, &err, &files);
        EXPECT_TRUE(out.has_value()) << err.toStdString();
        return files;
    }
};

}  // namespace

// INV-1 — one task, one owner, however many claim at once.
TEST(ColonyQueue, Inv1ConcurrentClaimsNeverShareATask) {
    Fixture f;
    ASSERT_TRUE(f.init(5));
    for (int i = 1; i <= 5; ++i)
        ASSERT_TRUE(ok(f.queue(i)));

    std::latch open(8);   // every store is open before the first claim
    std::vector<std::future<QJsonObject>> workers;
    for (int i = 0; i < 8; ++i)
        workers.push_back(std::async(std::launch::async, [&f, &open, i] {
            RoadmapStore own(f.path());
            QString err;
            const bool opened = own.open(&err);
            open.arrive_and_wait();
            if (!opened)
                return QJsonObject{{"open_failed", err}};
            return ColonyQueue::claim(own, f.project,
                                      QStringLiteral("/work/%1").arg(i), {}, kNow);
        }));

    QSet<QString> claimed;
    int empty = 0;
    for (auto &w : workers) {
        const QJsonObject r = w.get();
        EXPECT_TRUE(ok(r)) << dump(r);
        if (r.value(QStringLiteral("empty")).toBool())
            ++empty;
        else
            claimed.insert(r.value(QStringLiteral("id")).toString());
    }
    EXPECT_EQ(claimed.size(), 5) << "two workers were given one task";
    EXPECT_EQ(empty, 3);
}

// INV-2 — a write that cannot take the lock says so and changes nothing.
TEST(ColonyQueue, Inv2ABlockedWriteIsAFailureNotAnEmptyQueue) {
    Fixture f;
    ASSERT_TRUE(f.init(3));
    ASSERT_TRUE(ok(f.queue(1)));
    ASSERT_TRUE(ok(f.queue(2)));
    ASSERT_EQ(id(f.claim(kOwnerA)), "DEMO-0001");

    RoadmapStore blocked(f.path());
    ASSERT_TRUE(blocked.open());
    ASSERT_TRUE(QSqlQuery(RoadmapStoreTestAccess::db(blocked))
                    .exec(QStringLiteral("PRAGMA busy_timeout = 50")));
    const QString one = itemId(1), two = itemId(2), three = itemId(3);
    const QDateTime later = kNow.addSecs(300);
    const std::vector<std::pair<const char *, std::function<QJsonObject()>>> ops{
        {"queue", [&] { return ColonyQueue::queue(blocked, f.project, three, kLane, later); }},
        {"claim", [&] { return ColonyQueue::claim(blocked, f.project, kOwnerB, {}, later); }},
        // Two that would write nothing, so only the refused lock can stop them.
        {"resumed claim", [&] { return ColonyQueue::claim(blocked, f.project, kOwnerA, {}, later); }},
        {"early heartbeat", [&] { return ColonyQueue::heartbeat(blocked, f.project, kOwnerA, one, kNow); }},
        {"heartbeat", [&] { return ColonyQueue::heartbeat(blocked, f.project, kOwnerA, one, later); }},
        {"report", [&] { return ColonyQueue::report(blocked, f.project, kOwnerA, one, kDone); }},
        {"release", [&] { return ColonyQueue::release(blocked, f.project, {}, one, {}, later); }},
        {"remove", [&] { return ColonyQueue::remove(blocked, f.project, two); }},
    };
    const QByteArray before = f.raw(1, "extras").toUtf8() + f.raw(2, "extras").toUtf8()
        + f.raw(3, "extras").toUtf8();
    ASSERT_TRUE(f.store->begin());
    for (const auto &[name, call] : ops)
        EXPECT_EQ(code(call()), "store_failed") << name;
    ASSERT_TRUE(f.store->rollback());
    EXPECT_EQ(f.raw(1, "extras").toUtf8() + f.raw(2, "extras").toUtf8()
                  + f.raw(3, "extras").toUtf8(), before);
    // With the lock free the same calls work, so the lock was the refusal.
    for (const auto &[name, call] : ops)
        EXPECT_NE(code(call()), "store_failed") << name;
}

// INV-3 — a repeated claim is the same claim.
TEST(ColonyQueue, Inv3ARepeatedClaimResumes) {
    Fixture f;
    ASSERT_TRUE(f.init(2));
    ASSERT_TRUE(ok(f.queue(1)));
    ASSERT_TRUE(ok(f.queue(2)));

    const QJsonObject first = f.claim(kOwnerA);
    EXPECT_EQ(id(first), "DEMO-0001");
    EXPECT_FALSE(first.contains(QStringLiteral("resumed")));
    EXPECT_EQ(first.value(QStringLiteral("lane")).toArray(), kLane);
    EXPECT_EQ(first.value(QStringLiteral("headline")).toString().toStdString(), "Item 1.");

    // An id matches whatever its case, as everywhere in the store.
    for (const QString &again : {QString(), itemId(1), itemId(1).toLower()}) {
        const QJsonObject r = f.claim(kOwnerA, again);
        EXPECT_EQ(id(r), "DEMO-0001") << dump(r);
        EXPECT_TRUE(r.value(QStringLiteral("resumed")).toBool()) << dump(r);
        EXPECT_EQ(r.value(QStringLiteral("attempts")).toInt(), 1);
    }
    const QJsonObject second = f.claim(kOwnerA, itemId(2));
    EXPECT_EQ(code(second), "claim_held");
    EXPECT_EQ(second.value(QStringLiteral("held_id")).toString(), itemId(1));
}

// § 2.3 — the oldest first, then the lower number; a closed item is skipped.
TEST(ColonyQueue, ClaimTakesTheLongestQueuedOpenItem) {
    Fixture f;
    ASSERT_TRUE(f.init(4));
    ASSERT_TRUE(ok(f.queue(4)));
    ASSERT_TRUE(ok(f.queue(3, kNow.addSecs(10))));
    ASSERT_TRUE(ok(f.queue(2, kNow.addSecs(10))));
    ASSERT_TRUE(ok(f.queue(1, kNow.addSecs(20))));
    const auto pk = f.store->findItem(f.project, itemId(4));
    ASSERT_TRUE(pk);
    ASSERT_TRUE(f.store->setItemField(*pk, QStringLiteral("status"), QStringLiteral("shipped")));

    // Tied with items 2 and 3, stored after them and longer: its prefix is first.
    const auto section = f.store->readItem(*pk)->sectionId;
    ASSERT_TRUE(f.add(section, 5, QStringLiteral("ABC-00001")));
    ASSERT_TRUE(ok(ColonyQueue::queue(*f.store, f.project, QStringLiteral("ABC-00001"), kLane,
                                      kNow.addSecs(10))));

    EXPECT_EQ(code(f.claim(kOwnerA, itemId(4))), "item_closed");
    EXPECT_EQ(code(f.queue(4)), "item_closed");
    ASSERT_TRUE(f.store->setItemField(*pk, QStringLiteral("status"), QStringLiteral("dropped")));
    EXPECT_EQ(code(f.queue(4)), "item_closed");

    const QJsonObject listed = ColonyQueue::list(*f.store, f.project, {}, kNow);
    QStringList order;
    for (const auto &t : listed.value(QStringLiteral("tasks")).toArray())
        order << t.toObject().value(QStringLiteral("id")).toString();
    EXPECT_EQ(order.join(QLatin1Char(' ')).toStdString(),
              "DEMO-0004 ABC-00001 DEMO-0002 DEMO-0003 DEMO-0001");

    EXPECT_EQ(id(f.claim(QStringLiteral("/work/E"))), "ABC-00001");
    EXPECT_EQ(id(f.claim(kOwnerA)), "DEMO-0002");
    EXPECT_EQ(id(f.claim(kOwnerB)), "DEMO-0003");
    EXPECT_EQ(id(f.claim(QStringLiteral("/work/C"))), "DEMO-0001");
    EXPECT_TRUE(f.claim(QStringLiteral("/work/D")).value(QStringLiteral("empty")).toBool());
}

// INV-4 — a stale claim is shown, never handed on, and its holder can renew it.
TEST(ColonyQueue, Inv4AStaleClaimStaysWithItsHolder) {
    Fixture f;
    ASSERT_TRUE(f.init(1));
    ASSERT_TRUE(ok(f.queue(1)));
    ASSERT_EQ(id(f.claim(kOwnerA)), "DEMO-0001");
    const auto stale = [&f](const QDateTime &at) {
        return ColonyQueue::list(*f.store, f.project, {}, at)
            .value(QStringLiteral("tasks")).toArray().at(0).toObject()
            .value(QStringLiteral("stale")).toBool();
    };
    EXPECT_FALSE(stale(kNow.addSecs(ColonyQueue::kStaleAfterSec)));

    const QDateTime late = kNow.addSecs(ColonyQueue::kStaleAfterSec + 1);
    EXPECT_TRUE(stale(late));
    EXPECT_TRUE(f.claim(kOwnerB, {}, late).value(QStringLiteral("empty")).toBool());
    const QJsonObject named = f.claim(kOwnerB, itemId(1), late);
    EXPECT_EQ(code(named), "claim_held");
    EXPECT_EQ(named.value(QStringLiteral("owner")).toString(), kOwnerA);

    const QJsonObject beat = ColonyQueue::heartbeat(*f.store, f.project, kOwnerA, itemId(1), late);
    EXPECT_TRUE(beat.value(QStringLiteral("renewed")).toBool()) << dump(beat);
    EXPECT_FALSE(stale(late));
}

// INV-5 — a released task is lost to its former holder, held anew or not.
TEST(ColonyQueue, Inv5AFormerHolderChangesNothing) {
    Fixture f;
    ASSERT_TRUE(f.init(1));
    ASSERT_TRUE(ok(f.queue(1)));
    ASSERT_EQ(id(f.claim(kOwnerA)), "DEMO-0001");
    const QString reason = QStringLiteral("The build was red.");
    ASSERT_TRUE(ok(ColonyQueue::release(*f.store, f.project, {}, itemId(1), reason, kNow)));

    const auto expectLost = [&f](const char *when) {
        const QJsonObject before = f.record(1);
        EXPECT_EQ(code(ColonyQueue::heartbeat(*f.store, f.project, kOwnerA, itemId(1),
                                              kNow.addSecs(300))), "claim_lost") << when;
        EXPECT_EQ(code(ColonyQueue::report(*f.store, f.project, kOwnerA, itemId(1), kDone)),
                  "claim_lost") << when;
        EXPECT_EQ(code(ColonyQueue::release(*f.store, f.project, kOwnerA, itemId(1), {}, kNow)),
                  "claim_lost") << when;
        EXPECT_EQ(f.record(1), before) << when;
    };
    EXPECT_FALSE(f.record(1).contains(QStringLiteral("owner")));
    EXPECT_FALSE(f.record(1).contains(QStringLiteral("heartbeat_at")));
    expectLost("the task is queued again");
    const QJsonObject next = f.claim(kOwnerB);
    EXPECT_EQ(next.value(QStringLiteral("failure")).toString(), reason) << dump(next);
    EXPECT_EQ(next.value(QStringLiteral("attempts")).toInt(), 2);
    expectLost("another worker holds it");
}

// § 2.3 — the states a report, a removal and a requeue move between.
TEST(ColonyQueue, AReportedTaskWaitsForTheOrchestrator) {
    Fixture f;
    ASSERT_TRUE(f.init(2));
    EXPECT_EQ(code(ColonyQueue::remove(*f.store, f.project, itemId(1))), "not_queued");
    EXPECT_EQ(code(f.claim(kOwnerA, itemId(1))), "not_queued");
    EXPECT_EQ(code(f.queue(9)), "bullet_not_found");
    ASSERT_TRUE(ok(f.queue(1)));
    ASSERT_EQ(id(f.claim(kOwnerA)), "DEMO-0001");
    EXPECT_EQ(code(f.queue(1)), "claim_held");
    EXPECT_EQ(code(ColonyQueue::remove(*f.store, f.project, itemId(1))), "claim_held");

    const auto report = [&f](const QJsonObject &request) {
        return ColonyQueue::report(*f.store, f.project, kOwnerA, itemId(1), request);
    };
    for (const char *key : {"summary", "commit", "changes"}) {
        QJsonObject without = kDone;
        without.remove(QLatin1String(key));
        EXPECT_EQ(code(report(without)), "missing_field") << key;
    }
    EXPECT_EQ(code(report({{"outcome", "finished"}, {"summary", "x"}})), "bad_args");

    const auto with = [](QJsonObject o, const char *key, const QJsonValue &v) {
        o[QLatin1String(key)] = v;
        return o;
    };
    const QJsonObject name{{"kind", "name"}, {"old", "a.b"}, {"new", "a.c"}, {"language", "lua"}};
    const QJsonObject behaviour{{"kind", "behaviour"}, {"sites", QJsonArray{"src/x.cpp"}},
                                {"reader", "the orchestrator"}, {"language", QJsonValue::Null}};
    for (const QJsonObject &bad : {QJsonObject(), with(name, "language", QString()),
                                   with(name, "note", "x"), with(name, "kind", "other"),
                                   with(behaviour, "sites", QJsonArray()),
                                   with(behaviour, "language", "lua"),
                                   with(behaviour, "note", "x")})
        EXPECT_EQ(code(report(with(kDone, "changes", QJsonArray{name, bad}))), "bad_args")
            << dump(bad);
    const QJsonObject good = with(kDone, "changes", QJsonArray{name, behaviour});
    ASSERT_TRUE(ok(report(good)));
    EXPECT_EQ(f.record(1).value(QStringLiteral("report")).toObject(), good);
    const QJsonObject whole = ColonyQueue::list(*f.store, f.project, itemId(1), kNow.addSecs(5));
    EXPECT_EQ(whole.value(QStringLiteral("record")).toObject(), f.record(1)) << dump(whole);
    EXPECT_EQ(whole.value(QStringLiteral("outcome")).toString().toStdString(), "done");
    EXPECT_EQ(whole.value(QStringLiteral("status")).toString().toStdString(), "planned");
    EXPECT_EQ(code(ColonyQueue::list(*f.store, f.project, itemId(2), kNow)), "not_queued");

    // The holder is done with it; a new worker cannot take it either.
    EXPECT_EQ(code(ColonyQueue::release(*f.store, f.project, kOwnerA, itemId(1), {}, kNow)),
              "claim_lost");
    EXPECT_EQ(code(f.claim(kOwnerB, itemId(1))), "not_queued");
    EXPECT_EQ(code(f.queue(1)), "claim_held");
    const QJsonObject counts = ColonyQueue::list(*f.store, f.project, {}, kNow)
                                   .value(QStringLiteral("counts")).toObject();
    EXPECT_EQ(counts.value(QStringLiteral("reported")).toInt(), 1) << dump(counts);

    ASSERT_TRUE(ok(ColonyQueue::release(*f.store, f.project, {}, itemId(1), {}, kNow)));
    EXPECT_FALSE(f.record(1).contains(QStringLiteral("report")));
    ASSERT_TRUE(ok(ColonyQueue::remove(*f.store, f.project, itemId(1))));
    EXPECT_TRUE(f.record(1).isEmpty());

    // A reported task can go without being queued again.
    ASSERT_TRUE(ok(f.queue(1)));
    ASSERT_EQ(id(f.claim(kOwnerA)), "DEMO-0001");
    ASSERT_TRUE(ok(report(good)));
    EXPECT_TRUE(ok(ColonyQueue::remove(*f.store, f.project, itemId(1))));
    EXPECT_TRUE(f.record(1).isEmpty());
}

// The rules hold for a caller that is not the verb: no id names no task.
TEST(ColonyQueue, AnEmptyIdNamesNoTask) {
    Fixture f;
    ASSERT_TRUE(f.init(1));
    ASSERT_TRUE(ok(f.queue(1)));
    ASSERT_EQ(id(f.claim(kOwnerA)), "DEMO-0001");
    const QJsonObject before = f.record(1);
    EXPECT_EQ(code(ColonyQueue::release(*f.store, f.project, {}, {}, {}, kNow)), "missing_field");
    EXPECT_EQ(code(ColonyQueue::report(*f.store, f.project, kOwnerA, {}, kDone)), "missing_field");
    EXPECT_EQ(f.record(1), before);
}

// INV-7 — an `extras` write from a copy read before the claim keeps the claim.
TEST(ColonyQueue, Inv7AClaimSurvivesAnotherExtrasWrite) {
    Fixture f;
    ASSERT_TRUE(f.init(1));
    const auto pk = f.store->findItem(f.project, itemId(1));
    ASSERT_TRUE(pk);
    QJsonObject older = f.store->readItem(*pk)->extras;
    ASSERT_TRUE(ok(f.queue(1)));
    ASSERT_EQ(id(f.claim(kOwnerA)), "DEMO-0001");
    const QJsonObject claimed = f.record(1);
    EXPECT_EQ(f.store->readItem(*pk)->extras, older) << "the record reached an ordinary reader";

    older[QStringLiteral("note")] = QStringLiteral("added");
    ASSERT_TRUE(f.store->setItemField(*pk, QStringLiteral("extras"),
                                      RoadmapStore::canonicalJson(older)));
    EXPECT_EQ(f.record(1), claimed);
    EXPECT_EQ(f.store->readItem(*pk)->extras, older);
}

// INV-7 — so does a re-run of the migration, which sees nothing to change.
TEST(ColonyQueue, Inv7AClaimSurvivesAMigration) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString raw = dir.filePath(QStringLiteral("proj"));
    ASSERT_TRUE(QDir().mkpath(raw));
    QFile md(raw + QStringLiteral("/ROADMAP.md"));
    ASSERT_TRUE(md.open(QIODevice::WriteOnly));
    // A kind the migration does not know becomes extras.source_kind.
    md.write("<!-- ants-roadmap-format: 1 -->\n\n# Demo\n\n## Work\n\n"
             "- \xF0\x9F\x93\x8B [DEMO-0001] **An open item.**\n"
             "  Layman: A thing.\n  Kind: gizmo.\n  Source: test.\n");
    md.close();
    RoadmapMigrateVerb::Request req;
    req.projectRoot = QFileInfo(raw).canonicalFilePath();
    req.projectName = QStringLiteral("Demo");
    req.exportSlug = QStringLiteral("demo");
    req.changedAt = QStringLiteral("2026-08-06T10:00:00Z");
    req.backup = false;
    const QString path = dir.filePath(QStringLiteral("store.sqlite"));
    const QJsonObject first = RoadmapMigrateVerb::run(path, req);
    ASSERT_TRUE(ok(first)) << dump(first);

    RoadmapStore store(path);
    ASSERT_TRUE(store.open());
    const auto project = store.projectIdForRoot(req.projectRoot);
    ASSERT_TRUE(project);
    ASSERT_TRUE(ok(ColonyQueue::queue(store, *project, itemId(1), kLane, kNow)));
    ASSERT_TRUE(ok(ColonyQueue::claim(store, *project, kOwnerA, {}, kNow)));
    const QJsonObject claimed = store.colonyRows(*project)->first().record;

    const QJsonObject again = RoadmapMigrateVerb::run(path, req);
    ASSERT_TRUE(ok(again)) << dump(again);
    EXPECT_TRUE(again.value(QStringLiteral("updated_items")).toArray().isEmpty()) << dump(again);
    const auto rows = store.colonyRows(*project);
    ASSERT_TRUE(rows);
    ASSERT_EQ(rows->size(), 1) << "the migration erased the claim";
    EXPECT_EQ(rows->first().record, claimed);
    EXPECT_TRUE(store.readItem(rows->first().itemPk)->extras
                    .contains(QStringLiteral("source_kind")))
        << "the premise: the item carries an extras key of its own";
}

// INV-8 — a claim is published nowhere and marks nothing as edited.
TEST(ColonyQueue, Inv8AClaimIsPublishedNowhere) {
    Fixture f;
    ASSERT_TRUE(f.init(1));
    const QByteArray exported = f.exported();
    const QHash<QString, QString> rendered = f.rendered();
    ASSERT_FALSE(rendered.isEmpty());
    const auto digest = f.store->contentDigest(f.project);
    ASSERT_TRUE(digest);
    const QString modified = f.raw(1, "last_modified"), provenance = f.raw(1, "provenance");
    const qint64 history = f.scalar("SELECT count(*) FROM history");

    const auto expectUnchanged = [&](const char *after) {
        EXPECT_FALSE(f.record(1).isEmpty()) << after;
        EXPECT_EQ(f.exported(), exported) << after;
        EXPECT_EQ(f.rendered(), rendered) << after;
        EXPECT_EQ(f.store->contentDigest(f.project), digest) << after;
        EXPECT_EQ(f.raw(1, "last_modified"), modified) << after;
        EXPECT_EQ(f.raw(1, "provenance"), provenance) << after;
        EXPECT_EQ(f.scalar("SELECT count(*) FROM history"), history) << after;
    };
    ASSERT_TRUE(ok(f.queue(1)));
    expectUnchanged("queue");
    ASSERT_EQ(id(f.claim(kOwnerA)), "DEMO-0001");
    expectUnchanged("claim");
    ASSERT_TRUE(ok(ColonyQueue::report(*f.store, f.project, kOwnerA, itemId(1), kDone)));
    expectUnchanged("report");

    // An export written by a build without the guard can carry the key.
    QByteArray leaky = exported;
    const QByteArray key = "\"source_kind\":\"odd\"";
    ASSERT_TRUE(leaky.contains(key));
    leaky.replace(key, "\"colony\":{\"state\":\"claimed\"}," + key);
    QBuffer in(&leaky);
    ASSERT_TRUE(in.open(QIODevice::ReadOnly));
    RoadmapStore other(f.dir.filePath(QStringLiteral("other.sqlite")));
    ASSERT_TRUE(other.open());
    QString err;
    ASSERT_TRUE(RoadmapExport::rebuildProject(other, &in, &err)) << err.toStdString();
    QSqlQuery q(RoadmapStoreTestAccess::db(other));
    ASSERT_TRUE(q.exec(QStringLiteral("SELECT extras FROM item")) && q.next());
    EXPECT_EQ(q.value(0).toString().toStdString(), "{\"source_kind\":\"odd\"}");
}

// INV-9 — the column is canonical JSON after every op.
TEST(ColonyQueue, Inv9TheColumnStaysCanonical) {
    Fixture f;
    ASSERT_TRUE(f.init(1));
    const auto expectCanonical = [&f](const char *after, const QJsonObject &reply) {
        ASSERT_TRUE(ok(reply)) << after << ": " << dump(reply);
        const QString text = f.raw(1, "extras");
        const QJsonObject parsed = QJsonDocument::fromJson(text.toUtf8()).object();
        EXPECT_TRUE(parsed.contains(QStringLiteral("source_kind"))) << after;
        EXPECT_EQ(text.toStdString(), RoadmapStore::canonicalJson(parsed).toStdString()) << after;
    };
    RoadmapStore &s = *f.store;
    expectCanonical("queue", f.queue(1));
    expectCanonical("claim", f.claim(kOwnerA));
    expectCanonical("heartbeat", ColonyQueue::heartbeat(s, f.project, kOwnerA, itemId(1),
                                                        kNow.addSecs(300)));
    expectCanonical("report", ColonyQueue::report(s, f.project, kOwnerA, itemId(1), kDone));
    expectCanonical("release", ColonyQueue::release(s, f.project, {}, itemId(1),
                                                    QStringLiteral("again"), kNow));
    expectCanonical("remove", ColonyQueue::remove(s, f.project, itemId(1)));
}

// INV-10 — an early heartbeat writes nothing.
TEST(ColonyQueue, Inv10AnEarlyHeartbeatWritesNothing) {
    Fixture f;
    ASSERT_TRUE(f.init(1));
    ASSERT_TRUE(ok(f.queue(1)));
    ASSERT_EQ(id(f.claim(kOwnerA)), "DEMO-0001");
    const auto beat = [&f](int afterSec) {
        const QJsonObject r = ColonyQueue::heartbeat(*f.store, f.project, kOwnerA, itemId(1),
                                                     kNow.addSecs(afterSec));
        EXPECT_TRUE(ok(r)) << dump(r);
        return r.value(QStringLiteral("renewed")).toBool();
    };
    const qint64 before = f.scalar("SELECT total_changes()");
    EXPECT_FALSE(beat(ColonyQueue::kHeartbeatMinSec - 1));
    EXPECT_EQ(f.scalar("SELECT total_changes()"), before);
    EXPECT_TRUE(beat(ColonyQueue::kHeartbeatMinSec));
    EXPECT_GT(f.scalar("SELECT total_changes()"), before);
    // A clock set back must not leave a claim that looks fresh for ever.
    EXPECT_TRUE(beat(-3600));
}

// INV-11 — a lane holds project-relative paths, and a record has a size.
TEST(ColonyQueue, Inv11LanesAndRecordsAreBounded) {
    Fixture f;
    ASSERT_TRUE(f.init(1));
    QJsonArray tooMany;
    for (int i = 0; i <= ColonyQueue::kLaneMaxPaths; ++i)
        tooMany.append(QStringLiteral("f%1").arg(i));
    const auto lane = [](const char *path) { return QJsonArray{QString::fromUtf8(path)}; };
    for (const QJsonValue &bad : {QJsonValue(), QJsonValue("src/a"), QJsonValue(QJsonArray()),
                                  QJsonValue(tooMany), QJsonValue(QJsonArray{7}),
                                  QJsonValue(lane("")), QJsonValue(lane("/")),
                                  QJsonValue(lane("/etc/passwd")), QJsonValue(lane("../other")),
                                  QJsonValue(lane("src/../..")), QJsonValue(lane("./src")),
                                  QJsonValue(lane("src//a")), QJsonValue(lane("src/a\nb"))})
        EXPECT_EQ(code(ColonyQueue::queue(*f.store, f.project, itemId(1), bad, kNow)), "bad_args")
            << dump({{"lane", bad}});
    EXPECT_TRUE(f.record(1).isEmpty());
    tooMany.removeLast();
    EXPECT_TRUE(ok(ColonyQueue::queue(*f.store, f.project, itemId(1), tooMany, kNow)));

    ASSERT_TRUE(ok(f.queue(1)));
    ASSERT_EQ(id(f.claim(kOwnerA)), "DEMO-0001");
    const QJsonObject before = f.record(1);
    QJsonObject huge = kDone;
    huge[QStringLiteral("summary")] = QString(ColonyQueue::kRecordMaxBytes, QLatin1Char('x'));
    EXPECT_EQ(code(ColonyQueue::report(*f.store, f.project, kOwnerA, itemId(1), huge)),
              "too_large");
    EXPECT_EQ(f.record(1), before);

    // The longest reason a release takes still leaves room to claim the task;
    // one that did not would stop every worker behind it.
    const auto releaseWith = [&f](qsizetype length) {
        return ColonyQueue::release(*f.store, f.project, {}, itemId(1),
                                    QString(length, QLatin1Char('x')), kNow);
    };
    qsizetype length = ColonyQueue::kRecordMaxBytes;
    while (length > 0 && code(releaseWith(length)) == "too_large")
        length -= 64;
    ASSERT_GT(length, 0);
    const QJsonObject longOwner = f.claim(QLatin1Char('/') + QString(4000, QLatin1Char('w')));
    EXPECT_TRUE(ok(longOwner)) << code(longOwner);

    // Half a surrogate pair has no canonical JSON; the column keeps its value.
    const QString column = f.raw(1, "extras");
    EXPECT_EQ(code(ColonyQueue::release(*f.store, f.project, {}, itemId(1),
                                        QString(QChar(0xD800)), kNow)), "bad_args");
    EXPECT_EQ(f.raw(1, "extras"), column);
}
