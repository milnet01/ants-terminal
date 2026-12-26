// ANTS-8038 — roadmap_log corrects an old review name in `source`, warns about a
// review name it does not know, and warns when a new item takes a retired kind.
// Contract: spec.md beside this file.
#include "remotecontrol.h"

#include <gtest/gtest.h>
#include "../../_support/roadmap_migrated_store.h"
#include "../../_support/xdg_guard.h"
#include "../../_support/testfiles.h"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QString>
#include <QTemporaryDir>

#include <string>

namespace {

// A project with one open item, served by a store in its own XDG folder or
// edited as a file.
struct Project {
    QTemporaryDir xdg, dir;
    ants_test::XdgGuard env;

    explicit Project(bool migrated) {
        env.setEnv("XDG_DATA_HOME", xdg.path().toLocal8Bit());
        QFile f(path());
        EXPECT_TRUE(f.open(QIODevice::WriteOnly));
        f.write("<!-- ants-roadmap-format: 1 -->\n\n# Demo — Roadmap\n\n");
        f.write(QByteArray("Preamble prose. ").repeated(80));
        f.write("\n\n## Work\n\n"
                "- \xF0\x9F\x93\x8B [DEMO-0007] **An open item.**\n"
                "  Layman: A thing.\n  Kind: implement.\n  Source: fixture.\n");
        f.close();
        QFile counter(dir.path() + QStringLiteral("/.roadmap-counter"));
        EXPECT_TRUE(counter.open(QIODevice::WriteOnly));
        counter.write("7\n");
        counter.close();
        if (migrated) {
            EXPECT_TRUE(ants_test::migrateDefaultStore(dir.path()));
        }
    }

    QString path() const { return dir.path() + QStringLiteral("/ROADMAP.md"); }

    std::string text() const {
        return ants_test::slurpFile(path());
    }

    QJsonObject request(const char *op) const {
        QJsonObject req;
        req[QStringLiteral("caller_cwd")] = dir.path();
        req[QStringLiteral("op")]         = QLatin1String(op);
        return req;
    }

    QJsonObject append(const char *kind, const char *source, const char *body = "",
                       bool dryRun = false) const {
        QJsonObject req = request("append");
        req[QStringLiteral("section")]  = QStringLiteral("work");
        req[QStringLiteral("status")]   = QStringLiteral("planned");
        req[QStringLiteral("headline")] = QStringLiteral("A finding.");
        req[QStringLiteral("layman")]   = QStringLiteral("A plain sentence.");
        req[QStringLiteral("kind")]     = QLatin1String(kind);
        req[QStringLiteral("source")]   = QLatin1String(source);
        if (*body) req[QStringLiteral("body")] = QLatin1String(body);
        if (dryRun) req[QStringLiteral("dry_run")] = true;
        RemoteControl rc(nullptr);
        return rc.cmdRoadmapLogAppendForTest(req).object();
    }
};

QJsonArray warningsWith(const QJsonObject &reply, const char *code) {
    QJsonArray hits;
    for (const auto &w : reply.value(QStringLiteral("warnings")).toArray())
        if (w.toObject().value(QStringLiteral("code")).toString() == QLatin1String(code))
            hits.append(w);
    return hits;
}

std::string dump(const QJsonObject &o) { return QJsonDocument(o).toJson().toStdString(); }

constexpr const char *kKindCode    = "kind_ignores_review_provenance";
constexpr const char *kFixedCode   = "source_normalized";
constexpr const char *kUnknownCode = "unknown_review_source";

}  // namespace

TEST(RoadmapLogReviewKindAdvisory, Inv1RetiredKindWarnsAndIsWritten) {
    for (const bool migrated : {false, true}) {
        for (const char *kind : {"review-fix", "audit-fix"}) {
            const Project p(migrated);
            const QJsonObject out = p.append(kind, "review-code-2026-12-23");
            ASSERT_TRUE(out.value(QStringLiteral("ok")).toBool()) << dump(out);
            EXPECT_EQ(out.contains(QStringLiteral("items_rendered")), migrated) << dump(out);
            const QJsonArray hits = warningsWith(out, kKindCode);
            ASSERT_EQ(hits.size(), 1) << dump(out);
            EXPECT_EQ(hits.at(0).toObject().value(QStringLiteral("suggested_kind")).toString(),
                      QStringLiteral("fix"));
            EXPECT_TRUE(ants_test::contains(p.text(), (std::string("Kind: ") + kind + ".").c_str())) << p.text();
        }
    }
}

TEST(RoadmapLogReviewKindAdvisory, Inv2PlainFixFromAReviewIsSilent) {
    for (const bool migrated : {false, true}) {
        const Project p(migrated);
        const QJsonObject out = p.append("fix", "review-code-2026-12-23");
        ASSERT_TRUE(out.value(QStringLiteral("ok")).toBool()) << dump(out);
        EXPECT_FALSE(out.contains(QStringLiteral("warnings"))) << dump(out);
    }
}

TEST(RoadmapLogReviewKindAdvisory, Inv3OldSpellingIsCorrected) {
    for (const bool migrated : {false, true}) {
        for (const char *body : {"", "Prose.\nSource: indie-review-2026-11-20.\nMore prose."}) {
            const Project p(migrated);
            const QJsonObject out = p.append("fix", "indie-review-2026-11-20", body);
            ASSERT_TRUE(out.value(QStringLiteral("ok")).toBool()) << dump(out);
            const QJsonArray hits = warningsWith(out, kFixedCode);
            // One for the argument, one for the body's own line.
            ASSERT_EQ(hits.size(), *body ? 2 : 1) << dump(out);
            for (const auto &hit : hits) {
                const QJsonObject w = hit.toObject();
                EXPECT_EQ(w.value(QStringLiteral("from")).toString(),
                          QStringLiteral("indie-review-2026-11-20"));
                EXPECT_EQ(w.value(QStringLiteral("to")).toString(),
                          QStringLiteral("review-code-2026-11-20"));
            }
            EXPECT_EQ(hits.last().toObject().contains(QStringLiteral("in")), bool(*body));
            EXPECT_TRUE(ants_test::contains(p.text(), "Source: review-code-2026-11-20.")) << p.text();
            EXPECT_FALSE(ants_test::contains(p.text(), "indie-review")) << p.text();
        }
    }
}

TEST(RoadmapLogReviewKindAdvisory, Inv4UnknownReviewNameIsKept) {
    for (const bool migrated : {false, true}) {
        const Project p(migrated);
        const QJsonObject out = p.append("fix", "full-review-2026-11-20");
        ASSERT_TRUE(out.value(QStringLiteral("ok")).toBool()) << dump(out);
        EXPECT_EQ(warningsWith(out, kUnknownCode).size(), 1) << dump(out);
        EXPECT_TRUE(warningsWith(out, kFixedCode).isEmpty()) << dump(out);
        EXPECT_TRUE(ants_test::contains(p.text(), "Source: full-review-2026-11-20.")) << p.text();
    }
}

TEST(RoadmapLogReviewKindAdvisory, Inv5DryRunWarnsToo) {
    for (const bool migrated : {false, true}) {
        const Project p(migrated);
        const std::string before = p.text();
        const QJsonObject out = p.append("audit-fix", "audit-2026-11-20", "", /*dryRun=*/true);
        ASSERT_TRUE(out.value(QStringLiteral("ok")).toBool()) << dump(out);
        EXPECT_EQ(warningsWith(out, kKindCode).size(), 1) << dump(out);
        EXPECT_EQ(warningsWith(out, kFixedCode).size(), 1) << dump(out);
        EXPECT_EQ(p.text(), before);
    }
}

TEST(RoadmapLogReviewKindAdvisory, Inv6BatchWarnsOncePerFindingNamingIds) {
    for (const bool migrated : {false, true}) {
        const Project p(migrated);
        QJsonArray bullets;
        for (const char *source : {"", "", "vestige-review-2026-11-20"}) {
            QJsonObject b;
            b[QStringLiteral("headline")] = QStringLiteral("Finding %1.").arg(bullets.size());
            b[QStringLiteral("layman")]   = QStringLiteral("A plain sentence.");
            if (*source) b[QStringLiteral("source")] = QLatin1String(source);
            bullets.append(b);
        }
        QJsonObject req = p.request("append_batch");
        req[QStringLiteral("section")] = QStringLiteral("work");
        req[QStringLiteral("status")]  = QStringLiteral("planned");
        req[QStringLiteral("kind")]    = QStringLiteral("review-fix");
        req[QStringLiteral("source")]  = QStringLiteral("cold-eyes-2026-11-20");
        req[QStringLiteral("bullets")] = bullets;

        RemoteControl rc(nullptr);
        const QJsonObject out = rc.cmdRoadmapLogAppendBatchForTest(req).object();
        ASSERT_TRUE(out.value(QStringLiteral("ok")).toBool()) << dump(out);
        const QJsonArray ids = out.value(QStringLiteral("ids")).toArray();
        ASSERT_EQ(ids.size(), 3) << dump(out);

        const auto bulletsOf = [&](const char *code) {
            const QJsonArray hits = warningsWith(out, code);
            EXPECT_EQ(hits.size(), 1) << code << "\n" << dump(out);
            return hits.at(0).toObject().value(QStringLiteral("bullets")).toArray();
        };
        EXPECT_EQ(bulletsOf(kKindCode), ids);
        EXPECT_EQ(bulletsOf(kFixedCode), (QJsonArray{ids.at(0), ids.at(1)}));
        EXPECT_EQ(bulletsOf(kUnknownCode), (QJsonArray{ids.at(2)}));
        EXPECT_TRUE(ants_test::contains(p.text(), "Source: review-contract-2026-11-20.")) << p.text();
    }
}

TEST(RoadmapLogReviewKindAdvisory, Inv7FieldEditCorrectsAndWarns) {
    const Project p(/*migrated=*/true);
    RemoteControl rc(nullptr);

    QJsonObject one = p.request("amend_field");
    one[QStringLiteral("id")]    = QStringLiteral("DEMO-0007");
    one[QStringLiteral("field")] = QStringLiteral("source");
    one[QStringLiteral("value")] = QStringLiteral("audit-2026-11-20");
    const QJsonObject single = rc.cmdRoadmapLogAmendFieldForTest(one).object();
    ASSERT_TRUE(single.value(QStringLiteral("ok")).toBool()) << dump(single);
    EXPECT_EQ(warningsWith(single, kFixedCode).size(), 1) << dump(single);
    EXPECT_TRUE(ants_test::contains(p.text(), "Source: check-code-2026-11-20.")) << p.text();

    QJsonObject amendment;
    amendment[QStringLiteral("id")]    = QStringLiteral("DEMO-0007");
    amendment[QStringLiteral("field")] = QStringLiteral("source");
    amendment[QStringLiteral("value")] = QStringLiteral("test-review-2026-11-20");
    QJsonObject many = p.request("amend_field_batch");
    many[QStringLiteral("amendments")] = QJsonArray{amendment};
    const QJsonObject batch = rc.cmdRoadmapLogAmendFieldForTest(many).object();
    ASSERT_TRUE(batch.value(QStringLiteral("ok")).toBool()) << dump(batch);
    const QJsonArray hits = warningsWith(batch, kFixedCode);
    ASSERT_EQ(hits.size(), 1) << dump(batch);
    EXPECT_EQ(hits.at(0).toObject().value(QStringLiteral("bullets")).toArray(),
              (QJsonArray{QStringLiteral("DEMO-0007")}));
    EXPECT_TRUE(ants_test::contains(p.text(), "Source: review-tests-2026-11-20.")) << p.text();

    // A retired kind on an item that exists is a correction of the record.
    one[QStringLiteral("field")] = QStringLiteral("kind");
    one[QStringLiteral("value")] = QStringLiteral("review-fix");
    const QJsonObject kind = rc.cmdRoadmapLogAmendFieldForTest(one).object();
    ASSERT_TRUE(kind.value(QStringLiteral("ok")).toBool()) << dump(kind);
    EXPECT_TRUE(warningsWith(kind, kKindCode).isEmpty()) << dump(kind);
}

TEST(RoadmapLogReviewKindAdvisory, Inv8ProseIsLeftAlone) {
    for (const bool migrated : {false, true}) {
        const Project p(migrated);
        const QJsonObject out = p.append("fix", "indie-review-2026-11-20",
                                         "The first note gave Source: indie-review-2026-11-20.");
        ASSERT_TRUE(out.value(QStringLiteral("ok")).toBool()) << dump(out);
        EXPECT_EQ(warningsWith(out, kFixedCode).size(), 1) << dump(out);
        EXPECT_TRUE(ants_test::contains(p.text(), "gave Source: indie-review-2026-11-20.")) << p.text();
        EXPECT_TRUE(ants_test::contains(p.text(), "  Source: review-code-2026-11-20.")) << p.text();
    }
}

TEST(RoadmapLogReviewKindAdvisory, Inv9AWrappedBodyLineIsCorrected) {
    for (const bool migrated : {false, true}) {
        const Project p(migrated);
        const QJsonObject out =
            p.append("fix", "indie-review-2026-11-20 (lane 4, the parser)",
                     "Prose.\nSource: indie-review-2026-11-20 (lane 4,\nthe parser).");
        ASSERT_TRUE(out.value(QStringLiteral("ok")).toBool()) << dump(out);
        EXPECT_EQ(warningsWith(out, kFixedCode).size(), 2) << dump(out);
        EXPECT_TRUE(ants_test::contains(p.text(), "Source: review-code-2026-11-20 (lane 4,\n")) << p.text();
        EXPECT_FALSE(ants_test::contains(p.text(), "indie-review")) << p.text();
    }
}
