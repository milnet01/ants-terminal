// ANTS-4985 — roadmap_query `source` provenance filter. See spec.md.
//
// Drives RemoteControl::cmdRoadmapQuery live against a seeded temp roadmap,
// the same shape roadmap_query_kind_filter uses (the null m_main is never
// dereferenced on this path).

#include "../../_support/roadmap_migrated_store.h"
#include "../../_support/xdg_guard.h"
#include "remotecontrol.h"

#include <gtest/gtest.h>

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QIODevice>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>

namespace {

// Deliberately mirrors the real corpus: two live spellings for one
// provenance, a dated suffix on each, and review-derived items whose KIND is
// not review-shaped — which is the whole reason this filter exists.
QByteArray roadmapWithSources() {
    return QByteArray(
        "# Roadmap\n\n"
        "## Work\n\n"
        "- \xF0\x9F\x93\x8B [ANTS-9101] **Old-spelling review finding.**\n"
        "  Kind: review-fix.\n"
        "  Source: indie-review-2026-05-13.\n"
        "- \xF0\x9F\x93\x8B [ANTS-9102] **New-spelling review finding.**\n"
        "  Kind: fix.\n"
        "  Source: code-quality-review-2026-08-20.\n"
        "- \xF0\x9F\x93\x8B [ANTS-9103] **A review finding that is not a fix.**\n"
        "  Kind: perf.\n"
        "  Source: indie-review-2026-06-04.\n"
        "- \xF0\x9F\x93\x8B [ANTS-9106] **A perf item from elsewhere.**\n"
        "  Kind: perf.\n"
        "  Source: user-request-2026-07-01.\n"
        "- \xF0\x9F\x93\x8B [ANTS-9107] **A bullet with no Source line at all.**\n"
        "  Kind: implement.\n"
        "- \xF0\x9F\x93\x8B [ANTS-9104] **Planned work, no review.**\n"
        "  Kind: implement.\n"
        "  Source: planned.\n"
        "- \xE2\x9C\x85 [ANTS-9105] **A shipped review finding.**\n"
        "  Kind: review-fix.\n"
        "  Source: indie-review-2026-05-13.\n");
}

bool writeFile(const QString &path, const QByteArray &body) {
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    const bool ok = (f.write(body) == body.size());
    f.close();
    return ok;
}

QStringList idsOf(const QJsonObject &resp) {
    QStringList out;
    for (const auto &v : resp.value(QStringLiteral("bullets")).toArray())
        out << v.toObject().value(QStringLiteral("id")).toString();
    return out;
}

QJsonObject queryWith(const QString &root, const QJsonObject &extra) {
    RemoteControl rc(nullptr);
    QJsonObject req = extra;
    req[QStringLiteral("caller_cwd")] = root;
    return rc.cmdRoadmapQuery(req).object();
}

QString seed(QTemporaryDir &tmp) {
    EXPECT_TRUE(tmp.isValid());
    EXPECT_TRUE(writeFile(QDir(tmp.path()).filePath(QStringLiteral("ROADMAP.md")),
                          roadmapWithSources()));
    return tmp.path();
}

}  // namespace

// INV-1 — prefix match, case-insensitive, composing with status.
TEST(RoadmapQuerySourceFilter, Inv1PrefixNarrowsAndComposesWithStatus) {
    QTemporaryDir tmp; const QString root = seed(tmp);

    QJsonObject a;
    a[QStringLiteral("source")] = QStringLiteral("indie-review");
    const QJsonObject all = queryWith(root, a);
    ASSERT_TRUE(all.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(all).toJson().toStdString();
    QStringList ids = idsOf(all);
    ids.sort();
    EXPECT_EQ(ids, (QStringList{"ANTS-9101", "ANTS-9103", "ANTS-9105"}))
        << "prefix must match the dated suffixes; got "
        << ids.join(QStringLiteral(",")).toStdString();

    // Case-folded: the filter must not depend on how the caller typed it.
    QJsonObject upper;
    upper[QStringLiteral("source")] = QStringLiteral("INDIE-Review");
    EXPECT_EQ(idsOf(queryWith(root, upper)).size(), 3);

    // The question that motivated the item: which review items are OPEN.
    QJsonObject b;
    b[QStringLiteral("source")] = QStringLiteral("indie-review");
    b[QStringLiteral("status")] = QStringLiteral("active");
    QStringList open = idsOf(queryWith(root, b));
    open.sort();
    EXPECT_EQ(open, (QStringList{"ANTS-9101", "ANTS-9103"}))
        << "the shipped one must drop out";
}

// INV-2 — an array matches on ANY prefix. The standard keeps two live
// spellings for one provenance, so this is required, not convenience.
TEST(RoadmapQuerySourceFilter, Inv2ArrayMatchesAnyPrefix) {
    QTemporaryDir tmp; const QString root = seed(tmp);

    QJsonObject a;
    a[QStringLiteral("source")] = QJsonArray{QStringLiteral("indie-review"),
                                             QStringLiteral("code-quality-review")};
    QStringList ids = idsOf(queryWith(root, a));
    ids.sort();
    EXPECT_EQ(ids, (QStringList{"ANTS-9101", "ANTS-9102", "ANTS-9103", "ANTS-9105"}))
        << "both live review spellings must match in ONE call";
    EXPECT_FALSE(ids.contains(QStringLiteral("ANTS-9104")))
        << "planned work is not review-derived";
}

// INV-3 — provenance and kind are independent axes and intersect.
TEST(RoadmapQuerySourceFilter, Inv3ComposesWithKind) {
    QTemporaryDir tmp; const QString root = seed(tmp);

    // Guard against a vacuous pass: TWO items are Kind: perf, so `kind` alone
    // cannot produce this answer and the source axis has to do real work.
    QJsonObject kindOnly;
    kindOnly[QStringLiteral("kind")] = QStringLiteral("perf");
    QStringList byKind = idsOf(queryWith(root, kindOnly));
    byKind.sort();
    ASSERT_EQ(byKind, (QStringList{"ANTS-9103", "ANTS-9106"}))
        << "fixture must have two perf items or INV-3 proves nothing";

    QJsonObject a;
    a[QStringLiteral("source")] = QStringLiteral("indie-review");
    a[QStringLiteral("kind")]   = QStringLiteral("perf");
    EXPECT_EQ(idsOf(queryWith(root, a)), (QStringList{"ANTS-9103"}))
        << "a review-derived item whose kind is NOT review-shaped is exactly "
           "what kind alone cannot find — 30 of this project's 36 look like "
           "this";
}

// INV-4 — present but empty refuses. Returning everything would read as
// "it all came from there", which is the bad_kind failure mode.
TEST(RoadmapQuerySourceFilter, Inv4EmptyFilterRefusesRatherThanMatchingAll) {
    QTemporaryDir tmp; const QString root = seed(tmp);

    for (const QJsonValue &empty : {QJsonValue(QStringLiteral("")),
                                    QJsonValue(QStringLiteral("   ")),
                                    QJsonValue(QJsonArray{})}) {
        QJsonObject a;
        a[QStringLiteral("source")] = empty;
        const QJsonObject r = queryWith(root, a);
        EXPECT_FALSE(r.value(QStringLiteral("ok")).toBool())
            << "an empty source filter must refuse, not return the full set";
        EXPECT_EQ(r.value(QStringLiteral("code")).toString(),
                  QStringLiteral("bad_args"));
    }
}

// INV-8 (ANTS-5094) — the prefix list is bounded. Every prefix is tested
// against every bullet, so an unbounded array is an unbounded scan. Over the
// cap refuses rather than truncating: a silently shortened filter returns a
// result that looks complete.
TEST(RoadmapQuerySourceFilter, Inv8PrefixListOverTheCapRefuses) {
    QTemporaryDir tmp; const QString root = seed(tmp);
    QJsonArray many;
    for (int i = 0; i < 33; ++i) many.append(QStringLiteral("p%1").arg(i));
    QJsonObject a;
    a[QStringLiteral("source")] = many;
    const QJsonObject r = queryWith(root, a);
    EXPECT_FALSE(r.value(QStringLiteral("ok")).toBool());
    EXPECT_EQ(r.value(QStringLiteral("code")).toString(), QStringLiteral("bad_args"));

    many.removeLast();   // 32 is allowed
    a[QStringLiteral("source")] = many;
    EXPECT_TRUE(queryWith(root, a).value(QStringLiteral("ok")).toBool());
}

// INV-5 — the echo, so a zero-row answer is readable.
TEST(RoadmapQuerySourceFilter, Inv5EnvelopeEchoesPrefixesAndDropCount) {
    QTemporaryDir tmp; const QString root = seed(tmp);

    QJsonObject a;
    a[QStringLiteral("source")] = QStringLiteral("no-such-provenance");
    const QJsonObject r = queryWith(root, a);
    ASSERT_TRUE(r.value(QStringLiteral("ok")).toBool());
    EXPECT_TRUE(idsOf(r).isEmpty());
    const QJsonArray echoed = r.value(QStringLiteral("source")).toArray();
    ASSERT_EQ(echoed.size(), 1);
    EXPECT_EQ(echoed.at(0).toString(), QStringLiteral("no-such-provenance"));
    EXPECT_GT(r.value(QStringLiteral("source_filtered_out")).toInt(), 0)
        << "zero rows with a positive drop count says the filter RAN and "
           "matched nothing — an empty list alone cannot say that";
}

// INV-6 — source is a first-class field, like kind and lanes.
TEST(RoadmapQuerySourceFilter, Inv6BulletsCarrySourceAsAField) {
    QTemporaryDir tmp; const QString root = seed(tmp);

    QJsonObject a;
    a[QStringLiteral("id")] = QStringLiteral("ANTS-9103");
    const QJsonObject r = queryWith(root, a);
    ASSERT_TRUE(r.value(QStringLiteral("ok")).toBool());
    const QJsonArray bullets = r.value(QStringLiteral("bullets")).toArray();
    ASSERT_EQ(bullets.size(), 1);
    EXPECT_EQ(bullets.at(0).toObject().value(QStringLiteral("source")).toString(),
              QStringLiteral("indie-review-2026-06-04"))
        << "source must be readable without parsing it back out of `body`";
}

// ANTS-4985 — what a bullet with NO `Source:` line reports. The standard
// states two rules that both reach it: 3.5.3 says such a bullet "reads as"
// Source: planned, and 3.10.2 says missing fields come back as empty
// strings. They prescribe different values on the same read, so the document
// cannot name a winner without knowing which the code does. This is that
// answer, locked.
TEST(RoadmapQuerySourceFilter, Inv7AbsentSourceReportsEmptyNotTheDefault) {
    QTemporaryDir tmp; const QString root = seed(tmp);

    QJsonObject a;
    a[QStringLiteral("id")] = QStringLiteral("ANTS-9107");
    const QJsonObject r = queryWith(root, a);
    ASSERT_TRUE(r.value(QStringLiteral("ok")).toBool());
    const QJsonArray bullets = r.value(QStringLiteral("bullets")).toArray();
    ASSERT_EQ(bullets.size(), 1);
    EXPECT_EQ(bullets.at(0).toObject().value(QStringLiteral("source")).toString(),
              QString())
        << "the envelope reports the ABSENCE; `planned` is a reader-side "
           "classification, not a value the parser invents. If this ever "
           "returns \"planned\", roadmap-format.md 3.10.2 is the passage to "
           "change, not this test.";

    // ...and therefore a source:"planned" filter does NOT collect it.
    QJsonObject f;
    f[QStringLiteral("source")] = QStringLiteral("planned");
    EXPECT_FALSE(idsOf(queryWith(root, f)).contains(QStringLiteral("ANTS-9107")))
        << "a bullet with no Source line must not be swept up by a filter for "
           "the default value — that would make the filter answer a question "
           "about classification rather than about what is written.";
}

// ---------------------------------------------------------------- INV-9..11 --
// ANTS-4119 / ANTS-4993 — mode:"sources" lists the provenance vocabulary with
// counts, so a caller can choose a `source` prefix instead of guessing one.

namespace {

QJsonObject rowFor(const QJsonObject &resp, const QString &source) {
    for (const auto &v : resp.value(QStringLiteral("sources")).toArray())
        if (v.toObject().value(QStringLiteral("source")).toString() == source)
            return v.toObject();
    return QJsonObject();
}

}  // namespace

// INV-9 — the default groups by the value with its date removed, and counts
// open and shipped items per group.
TEST(RoadmapQuerySourceFilter, Inv9SourcesModeGroupsByStemWithCounts) {
    QTemporaryDir tmp; const QString root = seed(tmp);
    QJsonObject req;
    req[QStringLiteral("mode")] = QStringLiteral("sources");
    const QJsonObject resp = queryWith(root, req);
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(resp).toJson().toStdString();
    EXPECT_EQ(resp.value(QStringLiteral("group")).toString(), QStringLiteral("stem"));

    const QJsonObject indie = rowFor(resp, QStringLiteral("indie-review"));
    EXPECT_EQ(indie.value(QStringLiteral("active_count")).toInt(), 2)
        << QJsonDocument(resp).toJson().toStdString();
    EXPECT_EQ(indie.value(QStringLiteral("shipped_count")).toInt(), 1);
    EXPECT_EQ(indie.value(QStringLiteral("total_count")).toInt(), 3);
    EXPECT_EQ(rowFor(resp, QStringLiteral("code-quality-review"))
                  .value(QStringLiteral("active_count")).toInt(), 1);
    EXPECT_EQ(rowFor(resp, QStringLiteral("planned"))
                  .value(QStringLiteral("total_count")).toInt(), 1);
    // The busiest group comes first.
    EXPECT_EQ(resp.value(QStringLiteral("sources")).toArray().first().toObject()
                  .value(QStringLiteral("source")).toString(),
              QStringLiteral("indie-review"));
    EXPECT_FALSE(resp.contains(QStringLiteral("bullets")));
}

// INV-10 — source_group:"exact" keeps each distinct value, and the `source`
// prefix filter narrows which values are counted.
TEST(RoadmapQuerySourceFilter, Inv10SourcesModeExactAndPrefixFilter) {
    QTemporaryDir tmp; const QString root = seed(tmp);
    QJsonObject req;
    req[QStringLiteral("mode")]         = QStringLiteral("sources");
    req[QStringLiteral("source_group")] = QStringLiteral("exact");
    req[QStringLiteral("source")]       = QStringLiteral("indie-review");
    const QJsonObject resp = queryWith(root, req);
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(resp).toJson().toStdString();
    EXPECT_EQ(resp.value(QStringLiteral("sources")).toArray().size(), 2)
        << QJsonDocument(resp).toJson().toStdString();
    EXPECT_EQ(rowFor(resp, QStringLiteral("indie-review-2026-05-13"))
                  .value(QStringLiteral("total_count")).toInt(), 2);
    EXPECT_EQ(rowFor(resp, QStringLiteral("indie-review-2026-06-04"))
                  .value(QStringLiteral("active_count")).toInt(), 1);
}

// INV-11 — row selectors and a bad grouping are refused, never ignored.
TEST(RoadmapQuerySourceFilter, Inv11SourcesModeRefusals) {
    QTemporaryDir tmp; const QString root = seed(tmp);
    QJsonObject withId;
    withId[QStringLiteral("mode")] = QStringLiteral("sources");
    withId[QStringLiteral("id")]   = QStringLiteral("ANTS-9101");
    EXPECT_EQ(queryWith(root, withId).value(QStringLiteral("code")).toString(),
              QStringLiteral("bad_mode_combo"));
    QJsonObject withSection;
    withSection[QStringLiteral("mode")]    = QStringLiteral("sources");
    withSection[QStringLiteral("section")] = QStringLiteral("work");
    EXPECT_EQ(queryWith(root, withSection).value(QStringLiteral("code")).toString(),
              QStringLiteral("bad_mode_combo"));
    QJsonObject withIds;
    withIds[QStringLiteral("mode")] = QStringLiteral("sources");
    withIds[QStringLiteral("ids")]  = QJsonArray{QStringLiteral("ANTS-9101")};
    EXPECT_EQ(queryWith(root, withIds).value(QStringLiteral("code")).toString(),
              QStringLiteral("bad_mode_combo"));
    QJsonObject badGroup;
    badGroup[QStringLiteral("mode")]         = QStringLiteral("sources");
    badGroup[QStringLiteral("source_group")] = QStringLiteral("month");
    EXPECT_EQ(queryWith(root, badGroup).value(QStringLiteral("code")).toString(),
              QStringLiteral("bad_args"));
}

// ANTS-7273 — sources mode caps `limit` at 500, as the list path does.
TEST(RoadmapQuerySourceFilter, Ants7273SourcesLimitIsCappedAt500) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    QByteArray md("# Roadmap\n\n## Work\n\n");
    for (int i = 0; i < 501; ++i)
        md += QStringLiteral("- \U0001F4CB [ANTS-%1] **Item %1.**\n  Source: src-%1.\n")
                  .arg(10000 + i).toUtf8();
    ASSERT_TRUE(writeFile(QDir(tmp.path()).filePath(QStringLiteral("ROADMAP.md")), md));
    QJsonObject huge;
    huge[QStringLiteral("mode")]         = QStringLiteral("sources");
    huge[QStringLiteral("source_group")] = QStringLiteral("exact");
    huge[QStringLiteral("limit")]        = 100000;
    const QJsonObject resp = queryWith(tmp.path(), huge);
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool());
    EXPECT_EQ(resp.value(QStringLiteral("distinct_count")).toInt(), 501);
    EXPECT_EQ(resp.value(QStringLiteral("sources")).toArray().size(), 500);
    EXPECT_TRUE(resp.value(QStringLiteral("truncated")).toBool());
}

// ------------------------------------------------------------- INV-12..14 --
// ANTS-8038 — from_review asks RoadmapParse::sourceOrigin, on a project edited
// as a file and on one the roadmap store serves.

namespace {

struct ReviewProject {
    QTemporaryDir xdg, proj;
    ants_test::XdgGuard env;

    explicit ReviewProject(bool migrated) {
        env.setEnv("XDG_DATA_HOME", xdg.path().toLocal8Bit());
        QByteArray md("<!-- ants-roadmap-format: 1 -->\n\n# Demo\n\n## Work\n\n");
        const struct { const char *id, *mark, *kind, *source; } kItems[] = {
            {"DEMO-0001", "\xF0\x9F\x93\x8B", "fix",  "full-review-2026-09-14"},
            {"DEMO-0002", "\xF0\x9F\x93\x8B", "perf", "indie-review-2026-05-13"},
            {"DEMO-0003", "\xE2\x9C\x85",     "fix",  "review-code-2026-12-20"},
            {"DEMO-0004", "\xF0\x9F\x93\x8B", "fix",
             "user-request-2026-09-14 (after a full-review)"},
            {"DEMO-0005", "\xF0\x9F\x93\x8B", "fix",  "planned"},
        };
        for (const auto &i : kItems)
            md += QByteArray("- ") + i.mark + " [" + i.id + "] **Item " + i.id
                  + ".**\n  Layman: A thing.\n  Kind: " + i.kind + ".\n  Source: "
                  + i.source + ".\n";
        EXPECT_TRUE(writeFile(QDir(proj.path()).filePath(QStringLiteral("ROADMAP.md")), md));
        if (migrated)
            EXPECT_TRUE(ants_test::migrateDefaultStore(proj.path()));
    }

    QStringList ids(QJsonObject req) const {
        const QJsonObject r = queryWith(proj.path(), req);
        EXPECT_TRUE(r.value(QStringLiteral("ok")).toBool())
            << QJsonDocument(r).toJson().toStdString();
        QStringList out = idsOf(r);
        out.sort();
        return out;
    }
};

}  // namespace

// INV-12 — both values filter, alone and with the other filters, in both row
// shapes.
TEST(RoadmapQuerySourceFilter, Inv12FromReviewFilters) {
    for (const bool migrated : {false, true}) {
        const ReviewProject p(migrated);
        const QString key = QStringLiteral("from_review");
        for (const char *mode : {"bullets", "headline_only"}) {
            const QJsonObject yes{{key, true}, {QStringLiteral("mode"), QLatin1String(mode)}};
            EXPECT_EQ(p.ids(yes), (QStringList{"DEMO-0001", "DEMO-0002", "DEMO-0003"}));
            const QJsonObject no{{key, false}, {QStringLiteral("mode"), QLatin1String(mode)}};
            EXPECT_EQ(p.ids(no), (QStringList{"DEMO-0004", "DEMO-0005"}));
        }
        EXPECT_EQ(p.ids({{key, true}, {QStringLiteral("status"), QStringLiteral("active")}}),
                  (QStringList{"DEMO-0001", "DEMO-0002"}));
        EXPECT_EQ(p.ids({{key, true}, {QStringLiteral("kind"), QStringLiteral("perf")}}),
                  (QStringList{"DEMO-0002"}));
        EXPECT_EQ(p.ids({{key, true}, {QStringLiteral("source"), QStringLiteral("review-code")}}),
                  (QStringList{"DEMO-0003"}));

        const QJsonObject page = queryWith(
            p.proj.path(), {{key, true}, {QStringLiteral("limit"), 2}});
        EXPECT_EQ(idsOf(page).size(), 2);
        EXPECT_EQ(page.value(key), QJsonValue(true));
        EXPECT_EQ(page.value(QStringLiteral("from_review_filtered_out")).toInt(), 2);
    }
}

// INV-13 — a full row says from_review where it holds; a compact row never.
TEST(RoadmapQuerySourceFilter, Inv13FromReviewOnFullRowsOnly) {
    const ReviewProject p(/*migrated=*/true);
    const auto rowOf = [&](const QJsonObject &req) {
        return queryWith(p.proj.path(), req).value(QStringLiteral("bullets")).toArray()
            .at(0).toObject();
    };
    const QString key = QStringLiteral("from_review");
    EXPECT_EQ(rowOf({{QStringLiteral("id"), QStringLiteral("DEMO-0001")}}).value(key),
              QJsonValue(true));
    EXPECT_FALSE(rowOf({{QStringLiteral("id"), QStringLiteral("DEMO-0004")}}).contains(key));
    EXPECT_FALSE(rowOf({{key, true}}).contains(key));
}

// INV-14 — anything but a boolean refuses.
TEST(RoadmapQuerySourceFilter, Inv14FromReviewRefusesANonBoolean) {
    QTemporaryDir tmp; const QString root = seed(tmp);
    const QJsonObject r = queryWith(
        root, {{QStringLiteral("from_review"), QStringLiteral("yes")}});
    EXPECT_FALSE(r.value(QStringLiteral("ok")).toBool());
    EXPECT_EQ(r.value(QStringLiteral("code")).toString(), QStringLiteral("bad_args"));
}

// INV-15 — a reply that applies neither filter refuses it.
TEST(RoadmapQuerySourceFilter, Inv15UnappliedFiltersRefuse) {
    const QJsonObject kReplies[] = {
        {{QStringLiteral("mode"), QStringLiteral("section_index")}},
        {{QStringLiteral("mode"), QStringLiteral("ledger")}},
        {{QStringLiteral("id"), QStringLiteral("DEMO-0001")}},
        {{QStringLiteral("ids"), QJsonArray{QStringLiteral("DEMO-0001")}}}};
    for (const bool migrated : {false, true}) {
        const ReviewProject p(migrated);
        for (const QJsonObject &reply : kReplies) {
            for (const char *key : {"from_review", "priority"}) {
                const QString k = QLatin1String(key);
                QJsonObject req = reply;
                req[k] = k == QLatin1String("priority") ? QJsonValue(2) : QJsonValue(false);
                const QJsonObject r = queryWith(p.proj.path(), req);
                EXPECT_EQ(r.value(QStringLiteral("code")).toString(),
                          QStringLiteral("bad_mode_combo"))
                    << QJsonDocument(req).toJson().toStdString();
                EXPECT_TRUE(r.value(QStringLiteral("error")).toString().contains(k));
                if (reply.contains(QStringLiteral("mode"))) continue;
                req[k] = QJsonValue::Null;   // null is no filter
                EXPECT_TRUE(queryWith(p.proj.path(), req).value(QStringLiteral("ok")).toBool());
            }
        }
    }
}
