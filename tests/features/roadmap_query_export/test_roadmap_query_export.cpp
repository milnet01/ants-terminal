// ANTS-7901 — roadmap_query mode:"export": a project's whole roadmap in one
// reply. Contract: spec.md beside this file.
//
// Behavioural, through the verb: each case migrates a markdown project into a
// sandboxed store and calls roadmap_query.

#include "../../_support/xdg_guard.h"

#include "remotecontrol.h"
#include "roadmapmigrate.h"
#include "roadmapmigrateload.h"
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
#include <QTemporaryDir>

#include <memory>
#include <string>

namespace {

constexpr int kItems = 60;        // 60 bodies of ~3 KB: far past one 20 KB page
constexpr int kBodyChars = 3000;  // past the list path's ~2,000-character cut

bool writeFile(const QString &path, const QByteArray &body) {
    QDir().mkpath(QFileInfo(path).path());
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    return f.write(body) == body.size();
}

std::string dump(const QJsonObject &o) {
    return QJsonDocument(o).toJson().toStdString().substr(0, 2000);
}

QByteArray bodyFor(int n) {
    QByteArray line = "  Item " + QByteArray::number(n) + " body:";
    while (line.size() < kBodyChars) line += " lorem ipsum dolor sit amet";
    return line + "\n";
}

QByteArray fixture() {
    QByteArray b = "<!-- ants-roadmap-format: 1 -->\n\n# Demo \xE2\x80\x94 Roadmap\n\n"
                   "## Work\n\n### Sub\n\n";
    for (int n = 1; n <= kItems; ++n) {
        if (n == kItems / 2 + 1) b += "## Later\n\n";
        b += "- \xF0\x9F\x93\x8B [DEMO-" + QByteArray::number(1000 + n) + "] **Item "
           + QByteArray::number(n) + ".**\n" + bodyFor(n)
           + "  Kind: implement.\n  Source: seed.\n\n";
    }
    return b;
}

// NEVER default-construct RoadmapStore: defaultPath() resolves the developer's
// REAL store under XDG_DATA_HOME, which the guard redirects first.
struct Fx {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    QString root;
    bool ok() {
        if (!tmp.isValid()) return false;
        guard.setEnv("XDG_DATA_HOME",
                     QDir(tmp.path()).filePath(QStringLiteral("xdg")).toUtf8());
        const QString raw = QDir(tmp.path()).filePath(QStringLiteral("demo"));
        if (!writeFile(raw + QStringLiteral("/ROADMAP.md"), fixture())) return false;
        root = QFileInfo(raw).canonicalFilePath();
        RoadmapStore store(RoadmapStore::defaultPath(),
                           RoadmapStore::kDefaultHistoryCapBytes,
                           RoadmapStore::Access::Bulk);
        QString err;
        if (!store.open(&err)) { ADD_FAILURE() << err.toStdString(); return false; }
        const auto disc = RoadmapMigrate::findRoadmaps(root, &err);
        if (!disc) { ADD_FAILURE() << err.toStdString(); return false; }
        RoadmapMigrateLoad::Options opts;
        opts.changedAt   = QStringLiteral("2026-12-09T10:00:00Z");
        opts.projectRoot = root;
        const auto out = RoadmapMigrateLoad::load(
            store, RoadmapMigrate::planFrom(*disc, QStringLiteral("Demo"),
                                            QStringLiteral("demo")), opts);
        if (!out.ok) { ADD_FAILURE() << out.error.toStdString(); return false; }
        return true;
    }
};

QJsonObject query(RemoteControl &rc, const QString &root, QJsonObject req) {
    req[QStringLiteral("caller_cwd")] = root;
    return rc.cmdRoadmapQueryForTest(req).object();
}

}  // namespace

// INV-1
TEST(RoadmapQueryExport, Inv1ExportReturnsEveryItemWhole) {
    Fx fx; ASSERT_TRUE(fx.ok());
    RemoteControl rc(nullptr);
    const QJsonObject r = query(rc, fx.root, {{QStringLiteral("mode"), QStringLiteral("export")}});
    ASSERT_TRUE(r.value(QStringLiteral("ok")).toBool()) << dump(r);
    EXPECT_EQ(r.value(QStringLiteral("source")).toString(), QStringLiteral("store")) << dump(r);
    EXPECT_FALSE(r.contains(QStringLiteral("truncated")));
    EXPECT_FALSE(r.contains(QStringLiteral("next_offset")));

    const QJsonArray bullets = r.value(QStringLiteral("bullets")).toArray();
    ASSERT_EQ(bullets.size(), kItems);
    EXPECT_EQ(r.value(QStringLiteral("count")).toInt(), kItems);
    for (const auto &v : bullets) {
        const QJsonObject b = v.toObject();
        const QString id = b.value(QStringLiteral("id")).toString();
        const QString body = b.value(QStringLiteral("body")).toString();
        EXPECT_GE(body.size(), kBodyChars - 10) << id.toStdString() << " body was cut";
        EXPECT_FALSE(b.value(QStringLiteral("section_slug")).toString().isEmpty()) << id.toStdString();
        EXPECT_FALSE(b.value(QStringLiteral("status")).toString().isEmpty()) << id.toStdString();
        EXPECT_FALSE(b.value(QStringLiteral("headline")).toString().isEmpty()) << id.toStdString();
    }
    // Whole: the same body an id fetch returns.
    const QJsonObject one = query(rc, fx.root, {{QStringLiteral("id"), QStringLiteral("DEMO-1007")}});
    const QJsonArray oneB = one.value(QStringLiteral("bullets")).toArray();
    ASSERT_EQ(oneB.size(), 1) << dump(one);
    QString exported;
    for (const auto &v : bullets)
        if (v.toObject().value(QStringLiteral("id")).toString() == QStringLiteral("DEMO-1007"))
            exported = v.toObject().value(QStringLiteral("body")).toString();
    EXPECT_EQ(exported.toStdString(),
              oneB.first().toObject().value(QStringLiteral("body")).toString().toStdString());

    const QJsonArray sections = r.value(QStringLiteral("sections")).toArray();
    ASSERT_EQ(sections.size(), 3) << dump(r);
    const char *slugs[] = {"work", "sub", "later"};
    const int levels[] = {2, 3, 2};
    for (int i = 0; i < 3; ++i) {
        const QJsonObject s = sections.at(i).toObject();
        EXPECT_EQ(s.value(QStringLiteral("slug")).toString().toStdString(), slugs[i]);
        EXPECT_EQ(s.value(QStringLiteral("level")).toInt(), levels[i]);
        EXPECT_FALSE(s.value(QStringLiteral("headline")).toString().isEmpty());
    }
}

// INV-2
TEST(RoadmapQueryExport, Inv2ExportRefusesNarrowingArguments) {
    Fx fx; ASSERT_TRUE(fx.ok());
    RemoteControl rc(nullptr);
    const QJsonObject narrowing[] = {
        {{QStringLiteral("id"), QStringLiteral("DEMO-1001")}},
        {{QStringLiteral("ids"), QJsonArray{QStringLiteral("DEMO-1001")}}},
        {{QStringLiteral("section"), QStringLiteral("work")}},
        {{QStringLiteral("version"), QStringLiteral("0.1.0")}},
        {{QStringLiteral("query"), QStringLiteral("Item")}},
        {{QStringLiteral("offset"), 5}},
        {{QStringLiteral("limit"), 5}},
        {{QStringLiteral("bullet_fields"), QJsonArray{QStringLiteral("id")}}},
        {{QStringLiteral("status"), QStringLiteral("active")}},
        {{QStringLiteral("kind"), QStringLiteral("implement")}},
        {{QStringLiteral("max_body_bytes"), 100}},
        {{QStringLiteral("include_body"), false}},
    };
    for (QJsonObject req : narrowing) {
        const std::string arg = req.keys().first().toStdString();
        req[QStringLiteral("mode")] = QStringLiteral("export");
        const QJsonObject r = query(rc, fx.root, req);
        EXPECT_FALSE(r.value(QStringLiteral("ok")).toBool(true)) << arg << dump(r);
        EXPECT_EQ(r.value(QStringLiteral("code")).toString().toStdString(), "bad_mode_combo")
            << arg << dump(r);
    }
    // status:"all" is the export's own default, so it is accepted.
    const QJsonObject all = query(rc, fx.root, {{QStringLiteral("mode"), QStringLiteral("export")},
                                                {QStringLiteral("status"), QStringLiteral("all")}});
    EXPECT_TRUE(all.value(QStringLiteral("ok")).toBool()) << dump(all);
}
