// ANTS-3583 — feature-conformance test for roadmap_query prose-roadmap
// warning parity across status filters. Source-scrape harness (matching the
// sibling roadmap_query_narrator_filter / mcp_roadmap_status_filter tests);
// no GUI, no Roadmap fixture.

#include "../../_support/expect.h"
#include "../../_support/srcgrep.h"

#include <gtest/gtest.h>

#include <string>

#include "remotecontrol.h"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QString>
#include <QTemporaryDir>

ANTS_TEST_SCOPE();

namespace {

bool contains(const std::string &hay, const std::string &needle) {
    return hay.find(needle) != std::string::npos;
}


// The warning fields of one live query over `md`.
QJsonObject liveStatus(const QByteArray &md, const QString &status) {
    QTemporaryDir tmp;
    QFile f(tmp.path() + QStringLiteral("/ROADMAP.md"));
    if (!f.open(QIODevice::WriteOnly)) return {};
    f.write(md);
    f.close();
    RemoteControl rc(nullptr);
    return rc.cmdRoadmapQuery({{QStringLiteral("caller_cwd"), tmp.path()},
                               {QStringLiteral("status"), status}}).object();
}

}  // namespace

// INV-1 — on the empty-result path the handler scans the whole cached
// bullet set (file-level, filter-independent) for any id-bearing bullet.
TEST(roadmap_query_prose_no_id_warning, Inv1FileLevelIdBearingScan) {
    expect_reset();
    const std::string cpp = ants_test::slurpRemoteControl();
    expect(contains(cpp, "ANTS-3583"),
           "INV-1: ANTS-3583 anchor present in remotecontrol.cpp");
    expect(contains(cpp, "fileHasIdBearingBullet"),
           "INV-1: file-level id-bearing scan flag present");
    // The scan iterates the cached bullet set through the same drop helper
    // the emission loop uses, so 'id-bearing' means the same thing here.
    expect(contains(cpp, "std::as_const(rc.m_roadmapCacheBullets)"),
           "INV-1: scan iterates the whole cached bullet set");
    expect(contains(cpp, "fileHasIdBearingBullet = true; break;"),
           "INV-1: early-exit on the first id-bearing bullet keeps it O(1)");
    EXPECT_EQ(0, expect_failures());
}

// INV-2 — zero id-bearing bullets => parseable_bullets:0 + a "format not
// recognised" warning, on every status filter.
TEST(roadmap_query_prose_no_id_warning, Inv2ParseableBulletsSignalAndWarning) {
    expect_reset();
    const std::string cpp = ants_test::slurpRemoteControl();
    expect(contains(cpp, "out[\"parseable_bullets\"] = 0"),
           "INV-2: machine-detectable parseable_bullets:0 emitted");
    expect(contains(cpp, "no [PROJ-NNNN]-tagged bullets that "),
           "INV-2: warning names the unrecognised-format cause");
    expect(contains(cpp, "NOT \\\"no outstanding "),
           "INV-2: warning explicitly disclaims the 'no work left' reading");
    EXPECT_EQ(0, expect_failures());
}

// INV-3 — filter-independence: the new branch is gated on the file-level
// scan + the two opt-in flags, NOT on the post-status pre-prune count
// (n.beforeIdPrune, the value the status filter was able to zero). It must
// precede the ANTS-1538 branch that reads that count.
TEST(roadmap_query_prose_no_id_warning, Inv3GatedOnFileScanNotPostStatusCount) {
    expect_reset();
    const std::string cpp = ants_test::slurpRemoteControl();
    expect(contains(cpp, "if (!fileHasIdBearingBullet &&"),
           "INV-3: branch gated on the file-level scan (not the post-status "
           "count)");
    // Ordering: the ANTS-3583 parseable_bullets branch must appear before the
    // ANTS-1538 n.beforeIdPrune branch so it supersedes it for the
    // prose-roadmap case on status:'all' too.
    const std::string::size_type parseablePos =
        cpp.find("out[\"parseable_bullets\"] = 0");
    const std::string::size_type preIdPrunePos =
        cpp.find("} else if (n.beforeIdPrune > 0 &&");
    expect(parseablePos != std::string::npos &&
           preIdPrunePos != std::string::npos &&
           parseablePos < preIdPrunePos,
           "INV-3: parseable_bullets branch precedes the n.beforeIdPrune "
           "branch");
    const QByteArray prose =
        "# Roadmap\n\n## Work\n\n"
        "- \xF0\x9F\x93\x8B Trust-model gaps in IPC sockets.\n";
    for (const char *status : {"planned", "all"}) {
        const QJsonObject r = liveStatus(prose, QLatin1String(status));
        EXPECT_EQ(r.value(QStringLiteral("parseable_bullets")).toInt(-1), 0)
            << status << QJsonDocument(r).toJson().constData();
    }
    const QJsonObject tagged = liveStatus(
        "# Roadmap\n\n## Work\n\n- \xF0\x9F\x93\x8B [ANTS-7001] **One.**\n",
        QStringLiteral("considered"));
    ASSERT_TRUE(tagged.value(QStringLiteral("ok")).toBool());
    EXPECT_FALSE(tagged.contains(QStringLiteral("parseable_bullets")));
    EXPECT_FALSE(tagged.contains(QStringLiteral("warning")));
    EXPECT_EQ(0, expect_failures());
}

// ANTS-4971 — a kind filter that empties a set of id-bearing bullets is named
// as the cause. The ID-filter warning, which called a well-formed roadmap
// malformed, no longer fires. Live, through the real verb, in both the
// full-file and the section arm.
TEST(roadmap_query_prose_no_id_warning, Ants4971KindFilterIsNamedNotTheIdFilter) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    {
        QFile f(tmp.path() + QStringLiteral("/ROADMAP.md"));
        ASSERT_TRUE(f.open(QIODevice::WriteOnly));
        f.write("# Roadmap\n\n## Work\n\n"
                "- \xF0\x9F\x93\x8B [ANTS-7001] **First fix.**\n"
                "  Kind: fix.\n"
                "  Source: test.\n"
                "- \xF0\x9F\x93\x8B [ANTS-7002] **Second fix.**\n"
                "  Kind: fix.\n"
                "  Source: test.\n");
    }
    for (const bool withSection : {false, true}) {
        QJsonObject req;
        req[QStringLiteral("caller_cwd")] = tmp.path();
        req[QStringLiteral("status")]     = QStringLiteral("planned");
        req[QStringLiteral("kind")]       = QStringLiteral("release");
        if (withSection) req[QStringLiteral("section")] = QStringLiteral("work");
        RemoteControl rc(nullptr);
        const QJsonObject o = rc.cmdRoadmapQuery(req).object();
        const char *arm = withSection ? "section" : "full-file";
        ASSERT_TRUE(o.value(QStringLiteral("ok")).toBool())
            << arm << ": " << QJsonDocument(o).toJson().constData();
        EXPECT_EQ(o.value(QStringLiteral("count")).toInt(), 0) << arm;
        const QString w = o.value(QStringLiteral("warning")).toString();
        EXPECT_FALSE(w.contains(QStringLiteral("default ID-filter dropped")))
            << arm << " arm blamed the ID filter: " << w.toStdString();
        EXPECT_TRUE(w.contains(QStringLiteral("kind/source filter")))
            << arm << " arm did not name the filter that emptied the set: "
            << w.toStdString();
    }
}

// ANTS-3560 / ANTS-4423 — a query that matches nothing on id-bearing bullets is
// named as the cause, with the count searched, in both arms; the section arm
// says so. The ID-filter warning, which prescribed flags that cannot help a
// keyword miss, does not fire. Live, through the real verb.
TEST(roadmap_query_prose_no_id_warning, Ants4423QueryMissIsNamedInBothArms) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    {
        QFile f(tmp.path() + QStringLiteral("/ROADMAP.md"));
        ASSERT_TRUE(f.open(QIODevice::WriteOnly));
        f.write("# Roadmap\n\n## Work\n\n"
                "- \xF0\x9F\x93\x8B [ANTS-7001] **First fix.**\n"
                "- \xF0\x9F\x93\x8B [ANTS-7002] **Second fix.**\n");
    }
    for (const bool withSection : {false, true}) {
        QJsonObject req;
        req[QStringLiteral("caller_cwd")] = tmp.path();
        req[QStringLiteral("query")]      = QStringLiteral("zzqq-absent");
        if (withSection) req[QStringLiteral("section")] = QStringLiteral("work");
        RemoteControl rc(nullptr);
        const QJsonObject o = rc.cmdRoadmapQuery(req).object();
        const char *arm = withSection ? "section" : "full-file";
        ASSERT_TRUE(o.value(QStringLiteral("ok")).toBool())
            << arm << ": " << QJsonDocument(o).toJson().constData();
        EXPECT_EQ(o.value(QStringLiteral("count")).toInt(), 0) << arm;
        const QString w = o.value(QStringLiteral("warning")).toString();
        const QString expected = withSection
            ? QStringLiteral("no bullet in this section matched query \"zzqq-absent\" "
                             "(2 id-bearing bullet(s) searched)")
            : QStringLiteral("no bullet matched query \"zzqq-absent\" "
                             "(2 id-bearing bullet(s) searched)");
        EXPECT_TRUE(w.startsWith(expected))
            << arm << " arm did not name the query miss: " << w.toStdString();
        EXPECT_FALSE(w.contains(QStringLiteral("default ID-filter dropped")))
            << arm << " arm blamed the ID filter: " << w.toStdString();
    }
}

// ANTS-7297 (keyword filter INV-11) — `query` and `body_match` are matched
// WHOLE. Both were cut to their 200-character echo cap before matching, so a
// long regex lost its tail: cut inside a group it was refused, and cut after
// a `|` it kept an empty alternative that matched every bullet and line.
TEST(roadmap_query_prose_no_id_warning, Ants7297LongQueryIsMatchedWhole) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    {
        QFile f(tmp.path() + QStringLiteral("/ROADMAP.md"));
        ASSERT_TRUE(f.open(QIODevice::WriteOnly));
        f.write("# Roadmap\n\n## Work\n\n"
                "- \xF0\x9F\x93\x8B [ANTS-7001] **First fix.**\n"
                "  alpha line\n"
                "- \xF0\x9F\x93\x8B [ANTS-7002] **Second fix.**\n"
                "  second-body line\n"
                "  other line\n");
    }
    // 199 x's and a '|' fill the old cap exactly, so the old cut kept
    // "xxx…x|", whose empty right-hand side matches everything.
    const QString pad = QString(199, QChar('x')) + QChar('|');

    QJsonObject req;
    req[QStringLiteral("caller_cwd")] = tmp.path();
    req[QStringLiteral("regex")]      = true;
    req[QStringLiteral("query")]      = pad + QStringLiteral("second (fix|thing)");
    {
        RemoteControl rc(nullptr);
        const QJsonObject o = rc.cmdRoadmapQuery(req).object();
        ASSERT_TRUE(o.value(QStringLiteral("ok")).toBool())
            << QJsonDocument(o).toJson().constData();
        ASSERT_EQ(o.value(QStringLiteral("count")).toInt(), 1)
            << "query was not matched whole: "
            << QJsonDocument(o).toJson().constData();
        EXPECT_EQ(o.value(QStringLiteral("bullets")).toArray().at(0).toObject()
                      .value(QStringLiteral("id")).toString(),
                  QStringLiteral("ANTS-7002"));
        EXPECT_LE(o.value(QStringLiteral("query")).toString().size(), 200)
            << "the echo keeps its cap";
        // ANTS-7827 — a clipped echo says it is clipped, so a caller does not
        // read the shortened echo as the pattern that was matched.
        EXPECT_TRUE(o.value(QStringLiteral("query")).toString().endsWith(QChar(0x2026)))
            << "a clipped echo carries no ellipsis: "
            << o.value(QStringLiteral("query")).toString().right(20).toStdString();
    }

    req.remove(QStringLiteral("regex"));
    req[QStringLiteral("query")]            = QStringLiteral("Second fix");
    req[QStringLiteral("include_body")]     = true;
    req[QStringLiteral("body_match")]       = pad + QStringLiteral("second-body");
    req[QStringLiteral("body_match_regex")] = true;
    {
        RemoteControl rc(nullptr);
        const QJsonObject o = rc.cmdRoadmapQuery(req).object();
        ASSERT_TRUE(o.value(QStringLiteral("ok")).toBool())
            << QJsonDocument(o).toJson().constData();
        ASSERT_EQ(o.value(QStringLiteral("count")).toInt(), 1);
        const QJsonObject row =
            o.value(QStringLiteral("bullets")).toArray().at(0).toObject();
        EXPECT_EQ(row.value(QStringLiteral("body_lines_dropped")).toInt(), 1)
            << "body_match was not matched whole: "
            << QJsonDocument(row).toJson().constData();
    }
}

// ANTS-7297 (keyword filter INV-12) — query_headline_only:true matches
// `query` against the headline surfaces only, so a broad term stops
// pulling in every bullet whose body mentions it; query_fields says so.
TEST(roadmap_query_prose_no_id_warning, Ants7297QueryHeadlineOnly) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    {
        QFile f(tmp.path() + QStringLiteral("/ROADMAP.md"));
        ASSERT_TRUE(f.open(QIODevice::WriteOnly));
        f.write("# Roadmap\n\n## Work\n\n"
                "- \xF0\x9F\x93\x8B [ANTS-7001] **First fix.**\n"
                "  Needs the gadget.\n"
                "- \xF0\x9F\x93\x8B [ANTS-7002] **Gadget fix.**\n");
    }
    // The section arm reads its bullets from the section cache, which holds
    // no bodies, when the query needs none.
    for (const bool withSection : {false, true})
    for (const bool headlineOnly : {false, true}) {
        QJsonObject req;
        req[QStringLiteral("caller_cwd")] = tmp.path();
        if (withSection) req[QStringLiteral("section")] = QStringLiteral("work");
        req[QStringLiteral("query")]      = QStringLiteral("gad(get|zet)");
        req[QStringLiteral("regex")]      = true;
        if (headlineOnly) req[QStringLiteral("query_headline_only")] = true;
        RemoteControl rc(nullptr);
        const QJsonObject o = rc.cmdRoadmapQuery(req).object();
        ASSERT_TRUE(o.value(QStringLiteral("ok")).toBool())
            << QJsonDocument(o).toJson().constData();
        const QJsonArray fields = o.value(QStringLiteral("query_fields")).toArray();
        ASSERT_FALSE(fields.isEmpty()) << "query_fields is echoed";
        if (!headlineOnly) {
            EXPECT_EQ(o.value(QStringLiteral("count")).toInt(), 2) << "control";
            EXPECT_TRUE(fields.contains(QStringLiteral("body")));
            continue;
        }
        ASSERT_EQ(o.value(QStringLiteral("count")).toInt(), 1)
            << "a body-only hit was kept: "
            << QJsonDocument(o).toJson().constData();
        EXPECT_EQ(o.value(QStringLiteral("bullets")).toArray().at(0).toObject()
                      .value(QStringLiteral("id")).toString(),
                  QStringLiteral("ANTS-7002"));
        EXPECT_FALSE(fields.contains(QStringLiteral("body")))
            << "query_fields must not claim the body was searched";
    }
}

// ANTS-6281 (keyword filter INV-13) — under regex:true a query starting
// "regex:" gets a query_hint: the prefix is matched as text.
TEST(roadmap_query_prose_no_id_warning, Ants6281LiteralRegexPrefixIsHinted) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    {
        QFile f(tmp.path() + QStringLiteral("/ROADMAP.md"));
        ASSERT_TRUE(f.open(QIODevice::WriteOnly));
        f.write("# Roadmap\n\n## Work\n\n"
                "- \xF0\x9F\x93\x8B [ANTS-7001] **First fix.**\n");
    }
    for (const char *query : {"regex:absent|First", "absent|First"}) {
        RemoteControl rc(nullptr);
        const QJsonObject o = rc.cmdRoadmapQuery(
            {{QStringLiteral("caller_cwd"), tmp.path()},
             {QStringLiteral("regex"), true},
             {QStringLiteral("query"), QLatin1String(query)}}).object();
        ASSERT_TRUE(o.value(QStringLiteral("ok")).toBool())
            << QJsonDocument(o).toJson().constData();
        EXPECT_EQ(o.contains(QStringLiteral("query_hint")),
                  QLatin1String(query).startsWith(QLatin1String("regex:")))
            << QJsonDocument(o).toJson().constData();
    }
}
