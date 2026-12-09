// Feature-conformance test for ANTS-7888 — a renamed project's old slug still
// receives its mail.
// Contract: tests/features/roadmap_slug_alias/spec.md, which points at
// docs/specs/ANTS-7888-slug-alias.md.
//
// Every case drives a store inside a QTemporaryDir. NEVER default-construct
// RoadmapStore here: the default path is the developer's real store. The one
// handler case points XDG_DATA_HOME into the temporary dir first.

#include <gtest/gtest.h>

#include "remotecontrol.h"
#include "roadmapexport.h"
#include "roadmapmigrateverb.h"
#include "roadmapstore.h"
#include "../../_support/roadmapstoreaccess.h"
#include "../../_support/xdg_guard.h"

#include <QBuffer>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSqlQuery>
#include <QStringList>
#include <QTemporaryDir>

#include <memory>

namespace {

constexpr const char *kT = "2026-12-08T10:00:00Z";

// Projects A (slug "a") and B (slug "b"), each with a real root, since
// registerProject() refuses a root that does not canonicalise.
struct Fixture {
    QTemporaryDir dir;
    std::unique_ptr<RoadmapStore> store;
    qint64 a = 0, b = 0;

    QString path() const { return dir.filePath(QStringLiteral("store.sqlite")); }
    QString rootOf(const QString &leaf) const {
        QDir().mkpath(dir.filePath(leaf));
        return QFileInfo(dir.filePath(leaf)).canonicalFilePath();
    }
    bool open() {
        store = std::make_unique<RoadmapStore>(path());
        QString err;
        return store->open(&err);
    }
    // The verbs open their own connection; the fixture's is closed first.
    void close() { store.reset(); }
    qint64 add(const QString &slug) {
        QString err;
        const auto pk = store->registerProject(rootOf(slug), slug, slug, &err);
        return pk ? *pk : 0;
    }
    bool init() {
        if (!dir.isValid() || !open())
            return false;
        a = add(QStringLiteral("a"));
        b = add(QStringLiteral("b"));
        return a && b;
    }
    bool rename(qint64 id, const QString &slug) {
        QString err;
        const bool ok = store->setProjectIdentity(id, slug, QStringLiteral("name"), &err);
        if (!ok) ADD_FAILURE() << "rename to " << slug.toStdString() << ": " << err.toStdString();
        return ok;
    }
    QString slugOf(qint64 id) {
        QString err;
        const auto row = store->readProject(id, &err,
                                            RoadmapStore::Visibility::IncludeDeregistered);
        return row ? row->exportSlug : QStringLiteral("<no row: %1>").arg(err);
    }
    // A project's aliases joined by commas, or "<query failed>" while the
    // table does not exist.
    std::string aliasesOf(qint64 id) {
        QSqlQuery q(RoadmapStoreTestAccess::db(*store));
        q.prepare(QStringLiteral(
            "SELECT alias FROM project_alias WHERE project_id = ? ORDER BY alias"));
        q.addBindValue(id);
        if (!q.exec())
            return "<query failed>";
        QStringList out;
        while (q.next()) out << q.value(0).toString();
        return out.join(QLatin1Char(',')).toStdString();
    }
    int count(const QString &sql) {
        QSqlQuery q(RoadmapStoreTestAccess::db(*store));
        return q.exec(sql) && q.next() ? q.value(0).toInt() : -1;
    }
    int inboxSize(qint64 id) {
        QVector<RoadmapStore::Message> inbox;
        int unacked = 0;
        QString err;
        return store->inboxFor(id, true, 0, 0, &inbox, &unacked, &err) ? int(inbox.size()) : -1;
    }
};

std::string s(const QString &q) { return q.toStdString(); }
std::string s(const QJsonObject &o) { return QJsonDocument(o).toJson().toStdString(); }

// A minimal ants-v1 roadmap, so roadmap_migrate's register path reaches its
// slug checks.
QByteArray demoRoadmap() {
    return "<!-- ants-roadmap-format: 1 -->\n\n# Demo — Roadmap\n\n## Work\n\n"
           "- \xF0\x9F\x93\x8B [DEMO-0001] **An open item.**\n"
           "  Layman: A thing.\n  Kind: implement.\n  Source: test.\n";
}

}  // namespace

// INV-1 — mail to an old slug reaches the renamed project, single and listed.
TEST(RoadmapSlugAlias, Inv1MailToAnAliasReachesTheRenamedProject) {
    Fixture f;
    ASSERT_TRUE(f.init());
    ASSERT_TRUE(f.rename(f.a, QStringLiteral("a2")));

    qint64 id = 0;
    QString code, err, aliasOf;
    EXPECT_TRUE(f.store->sendMessage(f.b, QStringLiteral("a"), QStringLiteral("one"),
                                     QStringLiteral("s"), QString::fromLatin1(kT), &id,
                                     &code, &err, &aliasOf))
        << s(code) << " " << s(err);
    EXPECT_EQ(s(aliasOf), "a2");

    QVector<RoadmapStore::BroadcastOutcome> outs;
    ASSERT_TRUE(f.store->sendToMany(f.b, {QStringLiteral("a")}, QStringLiteral("two"),
                                    QStringLiteral("s"), QString::fromLatin1(kT), false,
                                    &outs, &code, &err))
        << s(err);
    ASSERT_EQ(outs.size(), 1);
    EXPECT_TRUE(outs.at(0).code.isEmpty()) << s(outs.at(0).code);
    EXPECT_EQ(s(outs.at(0).aliasOf), "a2");
    EXPECT_EQ(f.inboxSize(f.a), 2);
}

// INV-1's handler leg: the reply, the dry-run reply and a list entry say
// alias_of; a dry run writes nothing.
TEST(RoadmapSlugAlias, Inv1HandlerRepliesCarryAliasOf) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ants_test::XdgGuard guard;
    guard.setEnv("XDG_DATA_HOME", tmp.filePath(QStringLiteral("xdg")).toUtf8());
    ASSERT_TRUE(RoadmapStore::defaultPath().startsWith(tmp.path()))
        << "the store must be sandboxed: " << s(RoadmapStore::defaultPath());
    const auto mk = [&](const char *leaf) {
        QDir().mkpath(tmp.filePath(QLatin1String(leaf)));
        return QFileInfo(tmp.filePath(QLatin1String(leaf))).canonicalFilePath();
    };
    const QString alpha = mk("alpha"), beta = mk("beta");
    qint64 alphaId = 0;
    const auto inbox = [&] {
        RoadmapStore store(RoadmapStore::defaultPath());
        QString err;
        QVector<RoadmapStore::Message> rows;
        int unacked = 0;
        return store.open(&err) && store.inboxFor(alphaId, true, 0, 0, &rows, &unacked, &err)
            ? int(rows.size()) : -1;
    };
    {
        RoadmapStore store(RoadmapStore::defaultPath());
        QString err;
        ASSERT_TRUE(store.open(&err)) << s(err);
        alphaId = store.registerProject(alpha, QStringLiteral("alpha"),
                                        QStringLiteral("alpha"), &err).value_or(0);
        ASSERT_GT(alphaId, 0) << s(err);
        ASSERT_TRUE(store.registerProject(beta, QStringLiteral("beta"),
                                          QStringLiteral("beta"), &err).has_value());
        ASSERT_TRUE(store.setProjectIdentity(alphaId, QStringLiteral("alpha2"),
                                             QStringLiteral("alpha"), &err)) << s(err);
    }
    RemoteControl rc(nullptr);
    const auto call = [&](QJsonObject req) {
        req[QStringLiteral("caller_cwd")] = beta;
        req[QStringLiteral("op")]         = QStringLiteral("send");
        req[QStringLiteral("body")]       = QStringLiteral("hi");
        if (!req.contains(QStringLiteral("to")))
            req[QStringLiteral("to")] = QStringLiteral("alpha");
        return rc.cmdSessionMessage(req).object();
    };

    const QJsonObject preview = call({{QStringLiteral("dry_run"), true}});
    EXPECT_TRUE(preview.value(QStringLiteral("would_send")).toBool()) << s(preview);
    EXPECT_EQ(s(preview.value(QStringLiteral("alias_of")).toString()), "alpha2") << s(preview);
    EXPECT_EQ(inbox(), 0) << "a dry run wrote a row";

    const QJsonObject sent = call({});
    EXPECT_GT(sent.value(QStringLiteral("message_id")).toDouble(), 0) << s(sent);
    EXPECT_EQ(s(sent.value(QStringLiteral("alias_of")).toString()), "alpha2") << s(sent);
    EXPECT_EQ(s(sent.value(QStringLiteral("to")).toString()), "alpha")
        << "to echoes what the caller sent";

    const QJsonObject listed = call({{QStringLiteral("to"), QJsonArray{QStringLiteral("alpha")}}});
    const QJsonArray went = listed.value(QStringLiteral("sent")).toArray();
    ASSERT_EQ(went.size(), 1) << s(listed);
    EXPECT_EQ(s(went.at(0).toObject().value(QStringLiteral("alias_of")).toString()), "alpha2")
        << s(listed);
    EXPECT_EQ(inbox(), 2);
}

// INV-2 — every earlier name resolves to the project under its current slug.
TEST(RoadmapSlugAlias, Inv2ARenameKeepsEveryEarlierName) {
    Fixture f;
    ASSERT_TRUE(f.init());
    ASSERT_TRUE(f.rename(f.a, QStringLiteral("a2")));
    ASSERT_TRUE(f.rename(f.a, QStringLiteral("a3")));
    for (const char *old : {"a", "a2"}) {
        QString err;
        const auto t = f.store->resolveSlugOrAlias(QLatin1String(old), &err);
        ASSERT_TRUE(t.has_value()) << old << " " << s(err);
        EXPECT_EQ(t->projectId, f.a) << old;
        EXPECT_EQ(s(t->exportSlug), "a3") << old;
        EXPECT_TRUE(t->viaAlias) << old;
    }
    const auto now = f.store->resolveSlugOrAlias(QStringLiteral("a3"));
    ASSERT_TRUE(now.has_value());
    EXPECT_FALSE(now->viaAlias);
}

// INV-3 — taking back an old name leaves no alias for it, through the store
// and through roadmap_migrate op:"rename".
TEST(RoadmapSlugAlias, Inv3TakingBackAnOldNameDropsItsAlias) {
    Fixture f;
    ASSERT_TRUE(f.init());
    ASSERT_TRUE(f.rename(f.a, QStringLiteral("a2")));
    ASSERT_TRUE(f.rename(f.a, QStringLiteral("a")));
    EXPECT_EQ(f.aliasesOf(f.a), "a2");
    const auto t = f.store->resolveSlugOrAlias(QStringLiteral("a"));
    ASSERT_TRUE(t.has_value());
    EXPECT_FALSE(t->viaAlias);

    // The verb leg, on B.
    const QString rootB = f.rootOf(QStringLiteral("b"));
    f.close();
    for (const char *slug : {"b2", "b"}) {
        RoadmapMigrateVerb::RenameRequest r;
        r.root       = rootB;
        r.exportSlug = QLatin1String(slug);
        const QJsonObject env = RoadmapMigrateVerb::rename(f.path(), r);
        EXPECT_TRUE(env.value(QStringLiteral("renamed")).toBool()) << slug << s(env);
    }
    ASSERT_TRUE(f.open());
    EXPECT_EQ(s(f.slugOf(f.b)), "b");
    EXPECT_EQ(f.aliasesOf(f.b), "b2");
}

// INV-4 — one namespace: every writer of a slug refuses another project's alias.
TEST(RoadmapSlugAlias, Inv4AnAliasIsHeldAgainstEveryWriter) {
    Fixture f;
    ASSERT_TRUE(f.init());
    ASSERT_TRUE(f.rename(f.a, QStringLiteral("a2")));
    QString err;

    const QString rootC = f.rootOf(QStringLiteral("c"));
    EXPECT_FALSE(f.store->registerProject(rootC, QStringLiteral("c"), QStringLiteral("a"), &err))
        << "registerProject took another project's alias";
    EXPECT_EQ(f.count(QStringLiteral("SELECT count(*) FROM project WHERE export_slug = 'a'")), 0);

    EXPECT_FALSE(f.store->setProjectIdentity(f.b, QStringLiteral("a"), QStringLiteral("b"), &err));
    EXPECT_EQ(s(f.slugOf(f.b)), "b");

    // The rebuild: B's export with its slug changed to "a".
    QBuffer out;
    ASSERT_TRUE(out.open(QIODevice::WriteOnly));
    ASSERT_TRUE(RoadmapExport::writeProject(*f.store, QStringLiteral("b"), &out, &err)) << s(err);
    QByteArray jsonl = out.data();
    const QByteArray from = "\"project\":\"b\"";
    ASSERT_TRUE(jsonl.contains(from)) << jsonl.left(200).toStdString();
    jsonl.replace(jsonl.indexOf(from), from.size(), "\"project\":\"a\"");
    QBuffer in(&jsonl);
    ASSERT_TRUE(in.open(QIODevice::ReadOnly));
    EXPECT_FALSE(RoadmapExport::rebuildProject(*f.store, &in, &err))
        << "rebuildProject inserted a project under another project's alias";
    EXPECT_EQ(f.count(QStringLiteral("SELECT count(*) FROM project WHERE export_slug = 'a'")), 0);

    // The verbs: registering a new root, and renaming B.
    const QString rootD = f.rootOf(QStringLiteral("d"));
    {
        QFile md(rootD + QStringLiteral("/ROADMAP.md"));
        ASSERT_TRUE(md.open(QIODevice::WriteOnly));
        md.write(demoRoadmap());
    }
    const QString rootB = f.rootOf(QStringLiteral("b"));
    f.close();
    RoadmapMigrateVerb::Request reg;
    reg.projectRoot = rootD;
    reg.projectName = QStringLiteral("D");
    reg.exportSlug  = QStringLiteral("a");
    reg.changedAt   = QString::fromLatin1(kT);
    RoadmapMigrateVerb::RenameRequest ren;
    ren.root       = rootB;
    ren.exportSlug = QStringLiteral("a");
    for (const QJsonObject &env : {RoadmapMigrateVerb::run(f.path(), reg),
                                   RoadmapMigrateVerb::rename(f.path(), ren)}) {
        EXPECT_EQ(s(env.value(QStringLiteral("code")).toString()), "slug_collision") << s(env);
        EXPECT_EQ(s(env.value(QStringLiteral("alias_of")).toString()), "a2") << s(env);
    }
}

// INV-5 — the exact lookups do not see aliases.
TEST(RoadmapSlugAlias, Inv5ExactLookupsDoNotSeeAliases) {
    Fixture f;
    ASSERT_TRUE(f.init());
    ASSERT_TRUE(f.rename(f.a, QStringLiteral("a2")));
    QString err;
    EXPECT_FALSE(f.store->projectIdForSlug(QStringLiteral("a"), &err).has_value());
    EXPECT_FALSE(f.store->readProjectBySlug(QStringLiteral("a"), &err,
                                            RoadmapStore::Visibility::IncludeDeregistered)
                     .has_value());
    // The alias exists, so the nullopts above are about exactness, not absence.
    const auto t = f.store->resolveSlugOrAlias(QStringLiteral("a"));
    ASSERT_TRUE(t.has_value());
    EXPECT_TRUE(t->viaAlias);
}

// INV-6 — a failed alias insert rolls the rename back.
TEST(RoadmapSlugAlias, Inv6AnAliasIsAtomicWithItsRename) {
    Fixture f;
    ASSERT_TRUE(f.init());
    QSqlQuery q(RoadmapStoreTestAccess::db(*f.store));
    ASSERT_TRUE(q.exec(QStringLiteral(
        "INSERT INTO project_alias (alias, project_id) VALUES ('a', %1)").arg(f.b)))
        << "the table must exist for this case to be reachable";
    QString err;
    EXPECT_FALSE(f.store->setProjectIdentity(f.a, QStringLiteral("a2"), QStringLiteral("a"), &err));
    EXPECT_EQ(s(f.slugOf(f.a)), "a");
}

// INV-7 — a deregistered project keeps its aliases, so its mail still arrives.
// ANTS-7889 — a rename moves other projects' links to the new slug in the same
// transaction. relationship.dst_project stores the target as slug text, and
// every resolving join matches it against project.export_slug.
TEST(RoadmapSlugAlias, Ants7889ARenameKeepsLinksToTheProjectResolved) {
    Fixture f;
    ASSERT_TRUE(f.init());
    QString err;
    const auto put = [&](qint64 project, const QString &id) {
        const auto sec = f.store->addSection(project, QStringLiteral(""), QStringLiteral(""), 0, 0,
                                             std::nullopt, &err);
        EXPECT_TRUE(sec.has_value()) << err.toStdString();
        RoadmapStore::ItemWrite w;
        w.projectId = project;
        w.sectionId = sec.value_or(-1);
        w.id        = id;
        w.status    = QStringLiteral("planned");
        w.headline  = QStringLiteral("h");
        w.kind      = QStringLiteral("implement");
        w.source    = QStringLiteral("test");
        const auto pk = f.store->putItem(w, &err);
        EXPECT_TRUE(pk.has_value()) << err.toStdString();
        return pk.value_or(-1);
    };
    const qint64 src = put(f.a, QStringLiteral("aaa-1"));
    put(f.b, QStringLiteral("bbb-1"));
    const QString type = QStringLiteral("relates-to");
    ASSERT_TRUE(f.store->relateCrossProject(type, src, QStringLiteral("b"),
                                            QStringLiteral("bbb-1"), &err))
        << err.toStdString();
    ASSERT_EQ(0, f.store->unresolvedEdgeCount(type, &err).value_or(-1));

    ASSERT_TRUE(f.rename(f.b, QStringLiteral("b2")));
    EXPECT_EQ(0, f.store->unresolvedEdgeCount(type, &err).value_or(-1))
        << "a's link still names b's old slug";
    ASSERT_TRUE(f.rename(f.b, QStringLiteral("b")));
    EXPECT_EQ(0, f.store->unresolvedEdgeCount(type, &err).value_or(-1))
        << "taking back the old name left the link behind";
}

TEST(RoadmapSlugAlias, Inv7ADeregisteredProjectKeepsItsAliases) {
    Fixture f;
    ASSERT_TRUE(f.init());
    ASSERT_TRUE(f.rename(f.a, QStringLiteral("a2")));
    RoadmapStore::DeregisterCounts counts;
    QString err;
    ASSERT_TRUE(f.store->deregisterProject(f.a, QString::fromLatin1(kT), &counts, &err)) << s(err);
    qint64 id = 0;
    QString code;
    EXPECT_TRUE(f.store->sendMessage(f.b, QStringLiteral("a"), QStringLiteral("late"),
                                     QStringLiteral("s"), QString::fromLatin1(kT), &id,
                                     &code, &err))
        << s(code) << " " << s(err);
    EXPECT_EQ(f.inboxSize(f.a), 1);
}
