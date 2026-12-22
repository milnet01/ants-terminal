// ANTS-3425 — end-to-end regression: roadmap_query by-id (and ids[])
// must honour max_body_bytes. Drives RemoteControl::cmdRoadmapQuery live
// against a seeded temp ROADMAP.md (path resolved from caller_cwd, so the
// null m_main is never dereferenced), mirroring the changelog_log_writer
// live-drive pattern. ANTS-3402 shipped max_body_bytes but its coverage was
// source-scrape only; the cached body stayed pre-truncated to the 2000
// default, making the raised cap inert. This test locks the behaviour.

#include "../../_support/expect.h"
#include "mcpspill.h"
#include "remotecontrol.h"

#include <gtest/gtest.h>

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QIODevice>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <QString>
#include <QStringLiteral>
#include <QTemporaryDir>

ANTS_TEST_SCOPE();

namespace {

// ants-v1 roadmap with one planned bullet whose body runs well past the
// 2000-char list cap (~3000 chars of prose across indented continuation
// lines), so a 6000-byte id fetch can return a body strictly longer than
// 2000 only when the cache stores it above the default cap.
QByteArray roadmapWithLongBody() {
    QByteArray md =
        "# Roadmap\n\n"
        "## Work\n\n"
        "- \xF0\x9F\x93\x8B [ANTS-7777] **Long-body epic.**\n";
    // 60 continuation lines × ~50 chars ≈ 3000-char body.
    for (int i = 0; i < 60; ++i) {
        md += "  Lorem ipsum dolor sit amet consectetur adipiscing.\n";
    }
    md += "  Kind: feature.\n";
    md += "  Source: test.\n";
    return md;
}

// ANTS-3736 fixture — a body whose FIRST and LAST prose lines are distinct
// sentinels, so a test can prove which end(s) of the body survived the cap.
// `lines` sets the size: 60 clears the 2000 list cap, 400 clears the 16384
// store cap (the case max_body_bytes could never reach before the fix).
QByteArray roadmapWithSentinelBody(int lines) {
    QByteArray md =
        "# Roadmap\n\n"
        "## Work\n\n"
        "- \xF0\x9F\x93\x8B [ANTS-7777] **Long-body epic.**\n"
        "  HEADSENTINEL this epic converts the level mesh.\n";
    for (int i = 0; i < lines; ++i) {
        md += "  Lorem ipsum dolor sit amet consectetur adipiscing.\n";
    }
    md += "  TAILSENTINEL current status phase L1d has shipped.\n";
    md += "  Kind: feature.\n";
    md += "  Source: test.\n";
    return md;
}

// ANTS-4091 fixture — N long-bodied bullets (ANTS-7800…), so a wide ids[]
// fetch can prove the scaled default still falls back to the 2000 floor.
QByteArray roadmapWithNLongBullets(int n, int lines = 60) {
    QByteArray md = "# Roadmap\n\n## Work\n\n";
    for (int b = 0; b < n; ++b) {
        md += "- \xF0\x9F\x93\x8B [ANTS-";
        md += QByteArray::number(7800 + b);
        md += "] **Long-body epic.**\n";
        for (int i = 0; i < lines; ++i) {
            md += "  Lorem ipsum dolor sit amet consectetur adipiscing.\n";
        }
        md += "  Kind: feature.\n";
        md += "  Source: test.\n";
    }
    return md;
}

bool writeFile(const QString &path, const QByteArray &body) {
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    const bool ok = (f.write(body) == body.size());
    f.close();
    return ok;
}

QString rmPath(const QString &root) {
    return QDir(root).filePath(QStringLiteral("ROADMAP.md"));
}

// Pull the `body` string for a given id out of a bullets[] array.
QString bodyForId(const QJsonArray &bullets, const QString &id) {
    for (const auto &v : bullets) {
        const QJsonObject o = v.toObject();
        if (o.value(QStringLiteral("id")).toString() == id) {
            return o.value(QStringLiteral("body")).toString();
        }
    }
    return {};
}

}  // namespace

// INV-1 — a single-id fetch with max_body_bytes:6000 returns the fuller body.
TEST(roadmap_query_id_body_cap, Inv1IdHonoursMaxBodyBytes) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(writeFile(rmPath(tmp.path()), roadmapWithLongBody()));

    RemoteControl rc(nullptr);
    QJsonObject req;
    req[QStringLiteral("caller_cwd")]     = tmp.path();
    req[QStringLiteral("id")]             = QStringLiteral("ANTS-7777");
    req[QStringLiteral("max_body_bytes")] = 2500;
    req[QStringLiteral("include_body")]   = true;
    const QJsonObject resp = rc.cmdRoadmapQuery(req).object();

    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << resp.value(QStringLiteral("error")).toString().toStdString();
    ASSERT_TRUE(resp.value(QStringLiteral("found")).toBool());
    const QString body =
        bodyForId(resp.value(QStringLiteral("bullets")).toArray(),
                  QStringLiteral("ANTS-7777"));
    // The body is ~3000 chars, so a 2500 cap lands exactly: a 2000 list
    // cap leaking through, or the argument being ignored, both miss it.
    EXPECT_EQ(body.size(), 2500)
        << "id fetch must honour max_body_bytes (got " << body.size() << ")";
}

// INV-2 — the plural ids[] path applies the same raised cap.
TEST(roadmap_query_id_body_cap, Inv2IdsHonoursMaxBodyBytes) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(writeFile(rmPath(tmp.path()), roadmapWithLongBody()));

    RemoteControl rc(nullptr);
    QJsonObject req;
    req[QStringLiteral("caller_cwd")]     = tmp.path();
    QJsonArray ids;
    ids.append(QStringLiteral("ANTS-7777"));
    req[QStringLiteral("ids")]            = ids;
    req[QStringLiteral("max_body_bytes")] = 6000;
    req[QStringLiteral("include_body")]   = true;
    const QJsonObject resp = rc.cmdRoadmapQuery(req).object();

    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << resp.value(QStringLiteral("error")).toString().toStdString();
    const QString body =
        bodyForId(resp.value(QStringLiteral("bullets")).toArray(),
                  QStringLiteral("ANTS-7777"));
    EXPECT_GT(body.size(), 2000)
        << "ids[] fetch must honour max_body_bytes (got " << body.size()
        << " chars)";
}

// INV-3 — a plain list fetch (no id/ids/max_body_bytes) still caps at 2000.
TEST(roadmap_query_id_body_cap, Inv3ListStaysCappedAt2000) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(writeFile(rmPath(tmp.path()), roadmapWithLongBody()));

    RemoteControl rc(nullptr);
    QJsonObject req;
    req[QStringLiteral("caller_cwd")]   = tmp.path();
    req[QStringLiteral("include_body")] = true;
    const QJsonObject resp = rc.cmdRoadmapQuery(req).object();

    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << resp.value(QStringLiteral("error")).toString().toStdString();
    const QJsonArray bullets = resp.value(QStringLiteral("bullets")).toArray();
    const QString body = bodyForId(bullets, QStringLiteral("ANTS-7777"));
    // List emission re-truncates to the 2000 list cap; the raised store
    // cap is reserved for the targeted id/ids fetch.
    EXPECT_EQ(body.size(), 2000)
        << "list emission must stay at the 2000 cap (got " << body.size()
        << ")";
    for (const auto &v : bullets) {
        if (v.toObject().value(QStringLiteral("id")).toString() ==
            QLatin1String("ANTS-7777")) {
            EXPECT_TRUE(
                v.toObject().value(QStringLiteral("body_truncated")).toBool())
                << "the long-body bullet must be flagged body_truncated in a "
                   "list fetch";
        }
    }
}

// INV-4 (ANTS-3736) — a body truncated at the 2000 list cap keeps BOTH ends.
// On an append-only progress-log body the head says what the item is and the
// tail says where it currently stands; head-only truncation silently served
// the OLDEST text as the answer to "what is the state of this?".
TEST(roadmap_query_id_body_cap, Inv4TruncatedBodyKeepsHeadAndTail) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(writeFile(rmPath(tmp.path()), roadmapWithSentinelBody(60)));

    RemoteControl rc(nullptr);
    QJsonObject req;
    req[QStringLiteral("caller_cwd")]   = tmp.path();
    req[QStringLiteral("include_body")] = true;
    const QJsonObject resp = rc.cmdRoadmapQuery(req).object();

    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << resp.value(QStringLiteral("error")).toString().toStdString();
    const QString body =
        bodyForId(resp.value(QStringLiteral("bullets")).toArray(),
                  QStringLiteral("ANTS-7777"));
    EXPECT_EQ(body.size(), 2000) << "elided body must land exactly on the cap";
    EXPECT_TRUE(body.contains(QStringLiteral("HEADSENTINEL")))
        << "head must survive truncation";
    EXPECT_TRUE(body.contains(QStringLiteral("TAILSENTINEL")))
        << "tail must survive truncation — it carries the CURRENT status";
    EXPECT_TRUE(body.contains(QStringLiteral("[body elided")))
        << "the elision must be explicit, not a silent join";
}

// INV-5 (ANTS-3736) — the fix must apply at the CACHE truncation site too.
// A body past the 16384 store cap lost its tail before any emission cap ran,
// so no max_body_bytes setting could reach it — the reporter's "unreachable
// at any setting". Ceiling fetch on an oversized body must still show the tail.
TEST(roadmap_query_id_body_cap, Inv5TailSurvivesTheStoreCap) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(writeFile(rmPath(tmp.path()), roadmapWithSentinelBody(400)));

    RemoteControl rc(nullptr);
    QJsonObject req;
    req[QStringLiteral("caller_cwd")]     = tmp.path();
    req[QStringLiteral("id")]             = QStringLiteral("ANTS-7777");
    req[QStringLiteral("include_body")]   = true;
    req[QStringLiteral("max_body_bytes")] = 16384;
    const QJsonObject resp = rc.cmdRoadmapQuery(req).object();

    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << resp.value(QStringLiteral("error")).toString().toStdString();
    const QString body =
        bodyForId(resp.value(QStringLiteral("bullets")).toArray(),
                  QStringLiteral("ANTS-7777"));
    EXPECT_GT(body.size(), 2000);
    EXPECT_TRUE(body.contains(QStringLiteral("TAILSENTINEL")))
        << "a body over the store cap must still surface its tail";
}

// INV-6 (ANTS-4091) — a targeted fetch's DEFAULT cap scales with the id
// count, so a single-id fetch of a body under the store cap returns it
// WHOLE. Head+tail elision keeps both ends and drops the MIDDLE — where a
// bullet's resume plan sits — and on a targeted fetch that cost is
// avoidable: the caller has already narrowed the payload to the ids named.
TEST(roadmap_query_id_body_cap, Inv6TargetedDefaultReturnsWholeBody) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(writeFile(rmPath(tmp.path()), roadmapWithSentinelBody(60)));

    RemoteControl rc(nullptr);
    QJsonObject req;
    req[QStringLiteral("caller_cwd")]   = tmp.path();
    req[QStringLiteral("id")]           = QStringLiteral("ANTS-7777");
    req[QStringLiteral("include_body")] = true;   // NO max_body_bytes
    const QJsonObject resp = rc.cmdRoadmapQuery(req).object();

    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << resp.value(QStringLiteral("error")).toString().toStdString();
    const QString body =
        bodyForId(resp.value(QStringLiteral("bullets")).toArray(),
                  QStringLiteral("ANTS-7777"));
    EXPECT_GT(body.size(), 2000)
        << "an unqualified id fetch must not fall back to the 2000 list cap";
    EXPECT_FALSE(body.contains(QStringLiteral("[body elided")))
        << "a ~3 K body is under the store cap — nothing should be elided";
    EXPECT_TRUE(body.contains(QStringLiteral("HEADSENTINEL")));
    EXPECT_TRUE(body.contains(QStringLiteral("TAILSENTINEL")));

    // A one-element ids[] is the same targeted fetch (n == 1).
    QJsonObject req2;
    req2[QStringLiteral("caller_cwd")]   = tmp.path();
    QJsonArray ids;
    ids.append(QStringLiteral("ANTS-7777"));
    req2[QStringLiteral("ids")]          = ids;
    req2[QStringLiteral("include_body")] = true;
    const QJsonObject resp2 = rc.cmdRoadmapQuery(req2).object();
    ASSERT_TRUE(resp2.value(QStringLiteral("ok")).toBool());
    const QString body2 =
        bodyForId(resp2.value(QStringLiteral("bullets")).toArray(),
                  QStringLiteral("ANTS-7777"));
    EXPECT_EQ(body2, body) << "ids:[X] must behave as id:X";

    // The one-id default is the store cap, so a body past it lands on it.
    ASSERT_TRUE(writeFile(rmPath(tmp.path()), roadmapWithSentinelBody(400)));
    RemoteControl rc3(nullptr);
    EXPECT_EQ(bodyForId(rc3.cmdRoadmapQuery(req).object()
                            .value(QStringLiteral("bullets")).toArray(),
                        QStringLiteral("ANTS-7777")).size(), 16384);
}

// INV-7 (ANTS-4091) — the `/n` divisor is what makes INV-6 safe: a 9-id
// fetch (16384 / 9 < 2000) falls to the 2000 floor, so the targeted path's
// total body payload stays bounded however many ids are named.
TEST(roadmap_query_id_body_cap, Inv7ScaledDefaultKeepsPayloadBounded) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(writeFile(rmPath(tmp.path()), roadmapWithNLongBullets(9)));

    RemoteControl rc(nullptr);
    QJsonObject req;
    req[QStringLiteral("caller_cwd")] = tmp.path();
    QJsonArray ids;
    for (int i = 0; i < 9; ++i) {
        ids.append(QStringLiteral("ANTS-%1").arg(7800 + i));
    }
    req[QStringLiteral("ids")]          = ids;
    req[QStringLiteral("include_body")] = true;   // NO max_body_bytes
    const QJsonObject resp = rc.cmdRoadmapQuery(req).object();

    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << resp.value(QStringLiteral("error")).toString().toStdString();
    const QJsonArray bullets = resp.value(QStringLiteral("bullets")).toArray();
    ASSERT_EQ(bullets.size(), 9);
    for (const auto &v : bullets) {
        const QJsonObject o = v.toObject();
        EXPECT_EQ(o.value(QStringLiteral("body")).toString().size(), 2000)
            << "a 9-id fetch must emit at the 2000 floor, not the store cap";
        EXPECT_TRUE(o.value(QStringLiteral("body_truncated")).toBool());
    }
}

// INV-8 (ANTS-4091) — the elision marker names the remedy. ANTS-3736's
// marker said text was elided but not how to read it; it must stay
// count-free so it is byte-stable across calls.
TEST(roadmap_query_id_body_cap, Inv8ElisionMarkerNamesTheRemedy) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(writeFile(rmPath(tmp.path()), roadmapWithSentinelBody(60)));

    RemoteControl rc(nullptr);
    QJsonObject req;
    req[QStringLiteral("caller_cwd")]   = tmp.path();
    req[QStringLiteral("include_body")] = true;   // list path — elides at 2000
    const QString body =
        bodyForId(rc.cmdRoadmapQuery(req).object()
                      .value(QStringLiteral("bullets")).toArray(),
                  QStringLiteral("ANTS-7777"));

    ASSERT_TRUE(body.contains(QStringLiteral("[body elided")));
    EXPECT_TRUE(body.contains(QStringLiteral("max_body_bytes")))
        << "the marker must name how to read the elided span";

    RemoteControl rc2(nullptr);
    const QString body2 =
        bodyForId(rc2.cmdRoadmapQuery(req).object()
                      .value(QStringLiteral("bullets")).toArray(),
                  QStringLiteral("ANTS-7777"));
    EXPECT_EQ(body, body2)
        << "the marker must carry no counts — byte-stable across calls";

    // Bodies of different lengths share one marker, so it counts nothing.
    const auto marker = [](const QString &b) {
        const int a = b.indexOf(QStringLiteral("[body elided"));
        return a < 0 ? QString() : b.mid(a, b.indexOf(QLatin1Char(']'), a) - a + 1);
    };
    QTemporaryDir longer;
    ASSERT_TRUE(longer.isValid());
    ASSERT_TRUE(writeFile(rmPath(longer.path()), roadmapWithSentinelBody(400)));
    req[QStringLiteral("caller_cwd")] = longer.path();
    RemoteControl rc3(nullptr);
    const QString body3 =
        bodyForId(rc3.cmdRoadmapQuery(req).object()
                      .value(QStringLiteral("bullets")).toArray(),
                  QStringLiteral("ANTS-7777"));
    EXPECT_EQ(marker(body3), marker(body));
}

// ANTS-4362 — the id/ids paths return bodies WITHOUT include_body while a
// status- or section-filtered query strips them unless asked. That asymmetry
// is deliberate (a targeted fetch is a handful of bullets, a status filter can
// match the whole roadmap) but it was SILENT, so a filtered reply read as
// though those bullets simply had no bodies — and orienting on a queue is
// exactly the filtered shape. Games_Hub picked between two candidates on
// headlines alone because of it.
TEST(roadmap_query_id_body_cap, Ants4362FilteredQuerySaysBodiesWereWithheld) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(writeFile(rmPath(tmp.path()), roadmapWithLongBody()));
    RemoteControl rc(nullptr);

    // (a) filtered, no include_body → bodies withheld, and it SAYS so.
    QJsonObject filtered;
    filtered[QStringLiteral("caller_cwd")] = tmp.path();
    filtered[QStringLiteral("status")]     = QStringLiteral("all");
    const QJsonObject fr = rc.cmdRoadmapQuery(filtered).object();
    ASSERT_TRUE(fr.value(QStringLiteral("ok")).toBool());
    ASSERT_FALSE(fr.value(QStringLiteral("bullets")).toArray().isEmpty());
    EXPECT_TRUE(fr.value(QStringLiteral("bodies_omitted")).toBool())
        << "a filtered query that withheld bodies must say so";
    EXPECT_FALSE(fr.contains(QStringLiteral("bodies_omitted_reason")))
        << "ANTS-7350: the include_body schema says why, not every reply";

    // (b) the same filter WITH include_body → no marker, bodies present.
    filtered[QStringLiteral("include_body")] = true;
    const QJsonObject wr = rc.cmdRoadmapQuery(filtered).object();
    EXPECT_FALSE(wr.contains(QStringLiteral("bodies_omitted")))
        << "nothing was withheld, so nothing should be claimed";

    // (c) an id fetch never withholds, so it must not carry the marker
    // either — the marker means "withheld", not "this is a list".
    QJsonObject byId;
    byId[QStringLiteral("caller_cwd")] = tmp.path();
    byId[QStringLiteral("id")]         = QStringLiteral("ANTS-7777");
    EXPECT_FALSE(rc.cmdRoadmapQuery(byId).object()
                     .contains(QStringLiteral("bodies_omitted")));
}

// ANTS-4400 — each bullet carries `input_index`, its position in the `ids`
// array the caller sent.
//
// Results are in DOCUMENT order, which is documented and correct — but the
// natural use of `ids` is "compare these two, in the order I care about", and
// a caller who zips the result against its own input array silently
// mis-pairs. Fetching FIBR-0249 and FIBR-0248 returned 0248 first because it
// sits earlier in the file.
//
// The cheaper of the two offered fixes: no `order:"input"` mode, just the
// position, so a caller restores its ordering without a dict comprehension.
TEST(roadmap_query_id_body_cap, Ants4400IdsCarryInputIndex) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    QByteArray md =
        "# Roadmap\n\n"
        "## Work\n\n"
        "- \xF0\x9F\x93\x8B [ANTS-0001] **Earlier in the file.**\n"
        "  Kind: feature.\n"
        "  Source: test.\n\n"
        "- \xF0\x9F\x93\x8B [ANTS-0002] **Later in the file.**\n"
        "  Kind: feature.\n"
        "  Source: test.\n";
    ASSERT_TRUE(writeFile(rmPath(tmp.path()), md));

    RemoteControl rc(nullptr);
    QJsonObject req;
    req[QStringLiteral("caller_cwd")] = tmp.path();
    // Asked for in REVERSE document order — the shape that mis-pairs.
    QJsonArray ids;
    ids.append(QStringLiteral("ANTS-0002"));
    ids.append(QStringLiteral("ANTS-0001"));
    req[QStringLiteral("ids")] = ids;
    const QJsonObject resp = rc.cmdRoadmapQuery(req).object();
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << resp.value(QStringLiteral("error")).toString().toStdString();

    const QJsonArray bullets = resp.value(QStringLiteral("bullets")).toArray();
    ASSERT_EQ(bullets.size(), 2);
    // Document order is unchanged — the fix adds a field, it does not reorder.
    EXPECT_EQ(bullets.at(0).toObject().value(QStringLiteral("id")).toString(),
              QStringLiteral("ANTS-0001"))
        << "results stay in DOCUMENT order; that behaviour is deliberate";
    // …and each bullet says where the CALLER asked for it.
    EXPECT_EQ(bullets.at(0).toObject().value(QStringLiteral("input_index")).toInt(-1), 1);
    EXPECT_EQ(bullets.at(1).toObject().value(QStringLiteral("input_index")).toInt(-1), 0)
        << "without this a caller zipping bullets[] against its own ids[] "
           "pairs each bullet with the wrong request";
}

// ---------------------------------------------------------------------------
// ANTS-4630 — the MIDDLE of a body past the store cap must be reachable.
//
// ANTS-3736 keeps the head and the tail and drops the middle; ANTS-4091 gave
// the marker a remedy to name. But the elision fires at CACHE BUILD, at the
// 16 KiB store cap, and `max_body_bytes` clamped to that same 16 KiB — so for
// any body over the cap the named remedy could not reach past the wall that
// produced it. The spill did not rescue it either: the body is elided before
// the response is serialised, so read_spill pages already-elided text (the
// marker itself was measured sitting INSIDE the spilled payload).
//
// A body whose middle is a sentinel proves the whole span is reachable, where
// the head/tail sentinels only ever proved the two ends were.

namespace {

// ~51 KiB body carrying three positional sentinels. MID sits past the head
// the elision retains and before its 1 KiB tail — inside the elided span.
QByteArray roadmapWithMiddleSentinelBody(int lines) {
    QByteArray md =
        "# Roadmap\n\n"
        "## Work\n\n"
        "- \xF0\x9F\x93\x8B [ANTS-7777] **Long-body epic.**\n"
        "  HEADSENTINEL this epic converts the level mesh.\n";
    for (int i = 0; i < lines; ++i) {
        if (i == lines / 2)
            md += "  MIDSENTINEL the resume plan for phase L1c lives here.\n";
        md += "  Lorem ipsum dolor sit amet consectetur adipiscing.\n";
    }
    md += "  TAILSENTINEL current status phase L1d has shipped.\n";
    md += "  Kind: feature.\n";
    md += "  Source: test.\n";
    return md;
}

}  // namespace

// INV-9 (ANTS-4630) — a single-id fetch may raise max_body_bytes past the
// 16 KiB store cap, and the middle of an oversized body comes back with it.
TEST(roadmap_query_id_body_cap, Inv9SingleIdReachesTheMiddleOfALongBody) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(writeFile(rmPath(tmp.path()),
                          roadmapWithMiddleSentinelBody(1000)));

    RemoteControl rc(nullptr);
    QJsonObject req;
    req[QStringLiteral("caller_cwd")]     = tmp.path();
    req[QStringLiteral("id")]             = QStringLiteral("ANTS-7777");
    req[QStringLiteral("include_body")]   = true;
    req[QStringLiteral("max_body_bytes")] = 200000;   // past the old ceiling
    const QJsonObject resp = rc.cmdRoadmapQuery(req).object();

    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << resp.value(QStringLiteral("error")).toString().toStdString();
    const QString body =
        bodyForId(resp.value(QStringLiteral("bullets")).toArray(),
                  QStringLiteral("ANTS-7777"));

    EXPECT_GT(body.size(), 16384)
        << "a single-id fetch must be able to exceed the 16 KiB store cap";
    EXPECT_TRUE(body.contains(QStringLiteral("HEADSENTINEL")));
    EXPECT_TRUE(body.contains(QStringLiteral("MIDSENTINEL")))
        << "the elided MIDDLE is the whole defect — it must be reachable";
    EXPECT_TRUE(body.contains(QStringLiteral("TAILSENTINEL")));
    EXPECT_FALSE(body.contains(QStringLiteral("[body elided")))
        << "a cap above the body length must not elide at all";
}

// INV-10 (ANTS-4630) — the lift is scoped to a SINGLE id. A wide ids[] fetch
// keeps its ceiling, so one call cannot pull N oversized bodies inline.
TEST(roadmap_query_id_body_cap, Inv10WideIdsFetchKeepsItsCeiling) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(writeFile(rmPath(tmp.path()), roadmapWithNLongBullets(3, 400)));

    RemoteControl rc(nullptr);
    QJsonObject req;
    req[QStringLiteral("caller_cwd")] = tmp.path();
    QJsonArray ids;
    for (int i = 0; i < 3; ++i) ids.append(QStringLiteral("ANTS-%1").arg(7800 + i));
    req[QStringLiteral("ids")]            = ids;
    req[QStringLiteral("include_body")]   = true;
    req[QStringLiteral("max_body_bytes")] = 200000;
    const QJsonObject resp = rc.cmdRoadmapQuery(req).object();

    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool());
    const QJsonArray bullets = resp.value(QStringLiteral("bullets")).toArray();
    ASSERT_EQ(bullets.size(), 3);
    for (const auto &v : bullets) {
        const QString body = v.toObject().value(QStringLiteral("body")).toString();
        EXPECT_LE(body.size(), 16384) << "the raised ceiling is single-id only";
        EXPECT_TRUE(body.contains(QStringLiteral("[body elided")));
    }
}

// INV-11 (ANTS-4630) — the marker must name a remedy that works AT THE SIZE
// THAT TRIGGERED IT. Naming max_body_bytes was true only below the store cap;
// above it the argument was clamped to less than the body.
TEST(roadmap_query_id_body_cap, Inv11MarkerRemedyWorksAtTheTriggeringSize) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(writeFile(rmPath(tmp.path()),
                          roadmapWithMiddleSentinelBody(1000)));
    RemoteControl rc(nullptr);

    // The list path elides and names a remedy.
    QJsonObject list;
    list[QStringLiteral("caller_cwd")]   = tmp.path();
    list[QStringLiteral("include_body")] = true;
    const QJsonObject listResp = rc.cmdRoadmapQuery(list).object();
    const QString elided =
        bodyForId(listResp.value(QStringLiteral("bullets")).toArray(),
                  QStringLiteral("ANTS-7777"));
    ASSERT_TRUE(elided.contains(QStringLiteral("[body elided")))
        << "a body this size must still elide on the list path";

    // Following that remedy on this very bullet must return the whole body.
    QJsonObject targeted;
    targeted[QStringLiteral("caller_cwd")]     = tmp.path();
    targeted[QStringLiteral("id")]             = QStringLiteral("ANTS-7777");
    targeted[QStringLiteral("include_body")]   = true;
    targeted[QStringLiteral("max_body_bytes")] = 200000;
    const QString full =
        bodyForId(rc.cmdRoadmapQuery(targeted).object()
                      .value(QStringLiteral("bullets")).toArray(),
                  QStringLiteral("ANTS-7777"));
    EXPECT_TRUE(full.contains(QStringLiteral("MIDSENTINEL")))
        << "the marker's own advice must reach the span the marker replaced";
}

// ---------------------------------------------------------------------------
// ANTS-4904 — reading the TAIL of an append-only bullet.
//
// Reported by finbreak. A long-running bullet is a progress log: each session
// appends a `Progress (date):` note, so the current state is the LAST
// paragraph. ANTS-3736 already keeps a 1 KiB tail, and the reporter saw its
// marker — what they could not do was ask for the tail ALONE. Raising
// max_body_bytes raises the head with it, and at 100000 the reply spilled and
// its rows_preview dropped the body entirely, so the closing paragraph took
// three calls and a hand-picked byte offset. Guessing that offset too high
// misses the note silently, which is the half that makes it unsafe.

// INV-4904a — a truncated body says how big it really is, so a caller can
// tell what fraction it holds instead of inferring one.
TEST(roadmap_query_id_body_cap, Ants4904TruncatedBodyReportsItsTrueSize) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(writeFile(rmPath(tmp.path()), roadmapWithSentinelBody(400)));

    RemoteControl rc(nullptr);
    QJsonObject req;
    req[QStringLiteral("caller_cwd")]     = tmp.path();
    req[QStringLiteral("id")]             = QStringLiteral("ANTS-7777");
    req[QStringLiteral("max_body_bytes")] = 4000;
    req[QStringLiteral("include_body")]   = true;
    const QJsonObject resp = rc.cmdRoadmapQuery(req).object();
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool());

    const QJsonArray bullets = resp.value(QStringLiteral("bullets")).toArray();
    ASSERT_FALSE(bullets.isEmpty());
    const QJsonObject b = bullets.at(0).toObject();
    ASSERT_TRUE(b.value(QStringLiteral("body_truncated")).toBool())
        << "the fixture body is far past the cap";

    const int reported = b.value(QStringLiteral("body_bytes")).toInt(-1);
    const int emitted  = b.value(QStringLiteral("body")).toString().size();
    EXPECT_GT(reported, emitted)
        << "body_bytes must be the WHOLE body's size, not the emitted "
           "slice's — that is the number an offset is computed from";
    EXPECT_GT(reported, 16000)
        << "the 400-line fixture body runs well past the store cap";
}

// INV-4904b — body_from_end returns the END of the body in ONE call, with the
// elision at the front, and small enough not to spill.
TEST(roadmap_query_id_body_cap, Ants4904BodyFromEndReturnsTheTail) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(writeFile(rmPath(tmp.path()), roadmapWithSentinelBody(400)));

    RemoteControl rc(nullptr);
    QJsonObject req;
    req[QStringLiteral("caller_cwd")]      = tmp.path();
    req[QStringLiteral("id")]              = QStringLiteral("ANTS-7777");
    req[QStringLiteral("max_body_bytes")]  = 2500;
    req[QStringLiteral("include_body")]    = true;
    req[QStringLiteral("body_from_end")]   = true;
    const QJsonObject resp = rc.cmdRoadmapQuery(req).object();
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool());

    const QJsonArray bullets = resp.value(QStringLiteral("bullets")).toArray();
    ASSERT_FALSE(bullets.isEmpty());
    const QString body =
        bullets.at(0).toObject().value(QStringLiteral("body")).toString();

    EXPECT_TRUE(body.contains(QStringLiteral("TAILSENTINEL")))
        << "the last line is the whole point of the flag";
    EXPECT_FALSE(body.contains(QStringLiteral("HEADSENTINEL")))
        << "a tail read must not spend its budget on the head";
    EXPECT_TRUE(body.startsWith(QStringLiteral("…"))
                || body.contains(QStringLiteral("[body elided")))
        << "the elision must be at the FRONT, so a reader can see the "
           "earlier text is missing: " << body.left(120).toStdString();
    EXPECT_LE(body.size(), 2500)
        << "the cap still binds — a small reply is what stops the spill";
}

// INV-4904c — the flag is inert where nothing was truncated, so a caller can
// pass it unconditionally.
TEST(roadmap_query_id_body_cap, Ants4904InertOnAShortBody) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(writeFile(rmPath(tmp.path()), roadmapWithSentinelBody(2)));

    RemoteControl rc(nullptr);
    QJsonObject req;
    req[QStringLiteral("caller_cwd")]     = tmp.path();
    req[QStringLiteral("id")]             = QStringLiteral("ANTS-7777");
    req[QStringLiteral("max_body_bytes")] = 8000;
    req[QStringLiteral("include_body")]   = true;
    req[QStringLiteral("body_from_end")]  = true;
    const QJsonObject resp = rc.cmdRoadmapQuery(req).object();
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool());

    const QJsonObject b =
        resp.value(QStringLiteral("bullets")).toArray().at(0).toObject();
    const QString body = b.value(QStringLiteral("body")).toString();
    EXPECT_TRUE(body.contains(QStringLiteral("HEADSENTINEL")));
    EXPECT_TRUE(body.contains(QStringLiteral("TAILSENTINEL")));
    EXPECT_FALSE(b.value(QStringLiteral("body_truncated")).toBool());
    EXPECT_FALSE(body.contains(QStringLiteral("[body elided")))
        << "nothing was elided, so nothing may claim to have been";
}

// ANTS-6904 — an elided body is cut between characters, never inside one. Each
// 💭 is two UTF-16 units, so in a body made of them every odd cut point falls
// inside a pair. Four neighbouring caps take both parities at the head cut and
// the tail cut, in both elision directions. A lone half is invalid Unicode, and
// a strict JSON reader refuses the reply.
TEST(roadmap_query_id_body_cap, Ants6904ElisionKeepsWholeCharacters) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    QByteArray md =
        "# Roadmap\n\n## Work\n\n"
        "- \xF0\x9F\x93\x8B [ANTS-7777] **Emoji epic.**\n";
    for (int i = 0; i < 400; ++i)
        md += "  " + QByteArray("\xF0\x9F\x92\xAD").repeated(20) + "\n";
    md += "  Kind: feature.\n  Source: test.\n";
    ASSERT_TRUE(writeFile(rmPath(tmp.path()), md));

    const auto hasLoneSurrogate = [](const QString &s) {
        for (qsizetype i = 0; i < s.size(); ++i) {
            if (s.at(i).isLowSurrogate()) return true;
            if (!s.at(i).isHighSurrogate()) continue;
            if (i + 1 >= s.size() || !s.at(i + 1).isLowSurrogate()) return true;
            ++i;
        }
        return false;
    };
    RemoteControl rc(nullptr);
    for (const bool fromEnd : {false, true}) {
        for (const int cap : {2500, 2501, 2502, 2503}) {
            QJsonObject req;
            req[QStringLiteral("caller_cwd")]     = tmp.path();
            req[QStringLiteral("id")]             = QStringLiteral("ANTS-7777");
            req[QStringLiteral("max_body_bytes")] = cap;
            req[QStringLiteral("include_body")]   = true;
            req[QStringLiteral("body_from_end")]  = fromEnd;
            const QJsonObject resp = rc.cmdRoadmapQuery(req).object();
            ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool());
            const QJsonObject b =
                resp.value(QStringLiteral("bullets")).toArray().at(0).toObject();
            ASSERT_TRUE(b.value(QStringLiteral("body_truncated")).toBool())
                << "the fixture body is far past every cap";
            EXPECT_FALSE(hasLoneSurrogate(b.value(QStringLiteral("body")).toString()))
                << "cap " << cap << (fromEnd ? ", from end" : ", head and tail");
        }
    }
}

// ANTS-4981 — a max_body_bytes below the floor is raised, and the reply says
// so. It was raised silently, so a caller keeping the reply small got a larger
// one with nothing naming the override.
TEST(roadmap_query_id_body_cap, Ants4981ClampIsAnnounced) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(writeFile(rmPath(tmp.path()), roadmapWithLongBody()));

    RemoteControl rc(nullptr);
    QJsonObject req;
    req[QStringLiteral("caller_cwd")]   = tmp.path();
    req[QStringLiteral("id")]           = QStringLiteral("ANTS-7777");
    req[QStringLiteral("include_body")] = true;

    req[QStringLiteral("max_body_bytes")] = 1400;
    const QJsonObject low = rc.cmdRoadmapQuery(req).object();
    ASSERT_TRUE(low.value(QStringLiteral("ok")).toBool())
        << low.value(QStringLiteral("error")).toString().toStdString();
    EXPECT_TRUE(low.value(QStringLiteral("body_cap_clamped")).toBool())
        << "a cap raised to the floor must be announced";
    EXPECT_EQ(low.value(QStringLiteral("max_body_bytes_effective")).toInt(), 2000);

    req[QStringLiteral("max_body_bytes")] = 6000;
    const QJsonObject asked = rc.cmdRoadmapQuery(req).object();
    ASSERT_TRUE(asked.value(QStringLiteral("ok")).toBool());
    EXPECT_FALSE(asked.contains(QStringLiteral("body_cap_clamped")))
        << "a cap applied as asked adds no key";

    // Two ids put the ceiling at the store cap; asking past it is announced.
    req.remove(QStringLiteral("id"));
    req[QStringLiteral("ids")] = QJsonArray{QStringLiteral("ANTS-7777"),
                                            QStringLiteral("ANTS-7778")};
    req[QStringLiteral("max_body_bytes")] = 100000;
    const QJsonObject high = rc.cmdRoadmapQuery(req).object();
    ASSERT_TRUE(high.value(QStringLiteral("ok")).toBool())
        << high.value(QStringLiteral("error")).toString().toStdString();
    EXPECT_TRUE(high.value(QStringLiteral("body_cap_clamped")).toBool())
        << "a cap lowered to the ceiling must be announced";
    EXPECT_EQ(high.value(QStringLiteral("max_body_bytes_effective")).toInt(), 16384);
}

// ---------------------------------------------------------------------------
// ANTS-5477 — shorten, then spill. Six ids at max_body_bytes:5000 came back
// offloaded with no bodies at all (Pressless feedback 2026-09-26). On a
// targeted fetch the offload now waits until the bodies have been shortened
// with the elision marker and the reply still does not fit.

namespace {

QJsonObject sixIdRequest(const QString &root, bool offload) {
    QJsonObject req;
    req[QStringLiteral("caller_cwd")] = root;
    QJsonArray ids;
    for (int i = 0; i < 6; ++i) ids.append(QStringLiteral("ANTS-%1").arg(7800 + i));
    req[QStringLiteral("ids")]            = ids;
    req[QStringLiteral("include_body")]   = true;
    req[QStringLiteral("max_body_bytes")] = 5000;
    if (offload) req[QStringLiteral("offload")] = true;
    return req;
}

}  // namespace

// ANTS-7822 — an ids fetch that would spill returns the rows that fit whole
// and names the rest in remaining_ids, instead of shortening every body.
// Following remaining_ids collects every row, none of them shortened.
TEST(roadmap_query_id_body_cap, Ants7822IdsFetchPagesInsteadOfShrinking) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(writeFile(rmPath(tmp.path()), roadmapWithNLongBullets(6)));

    RemoteControl rc(nullptr);
    QJsonObject req = sixIdRequest(tmp.path(), /*offload*/ true);
    QSet<QString> collected;
    for (int round = 0; round < 6 && !req.value(QStringLiteral("ids")).toArray().isEmpty();
         ++round) {
        const QJsonObject resp = rc.cmdRoadmapQuery(req).object();
        ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
            << resp.value(QStringLiteral("error")).toString().toStdString();
        const qint64 bytes =
            QJsonDocument(resp).toJson(QJsonDocument::Compact).size();
        EXPECT_LT(bytes, mcp::offloadThresholdBytes())
            << "round " << round << ": the reply is " << bytes
            << " bytes; the spill fires at " << mcp::offloadThresholdBytes();
        EXPECT_FALSE(resp.contains(QStringLiteral("bodies_shrunk_to_fit")))
            << "round " << round << ": a paged reply shortens no body";

        const QJsonArray bullets = resp.value(QStringLiteral("bullets")).toArray();
        ASSERT_GE(bullets.size(), 1) << "round " << round;
        EXPECT_EQ(resp.value(QStringLiteral("count")).toInt(), bullets.size());
        for (const auto &v : bullets) {
            const QJsonObject o = v.toObject();
            const QString id = o.value(QStringLiteral("id")).toString();
            EXPECT_FALSE(o.value(QStringLiteral("body")).toString()
                             .contains(QStringLiteral("[body elided")))
                << id.toStdString() << " came back shortened";
            EXPECT_FALSE(collected.contains(id)) << id.toStdString() << " twice";
            collected.insert(id);
        }
        const QJsonValue rest = resp.value(QStringLiteral("remaining_ids"));
        if (round == 0) {
            ASSERT_TRUE(rest.isArray())
                << "six ~3 K rows cannot fit inline, so the first reply must page";
            EXPECT_EQ(rest.toArray().size() + bullets.size(), 6);
        }
        req[QStringLiteral("ids")] = rest.toArray();
    }
    EXPECT_EQ(collected.size(), 6) << "following remaining_ids reaches every id";
}

// ANTS-7822 — remaining_ids never names an id already returned, so following
// it ends even when the roadmap holds the same id twice and a page boundary
// falls between the twins.
TEST(roadmap_query_id_body_cap, Ants7822DuplicateIdIsNotNamedAgain) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    // ANTS-7800 once, then ANTS-7801..7805 twice each: eleven long rows.
    QByteArray md = "# Roadmap\n\n## Work\n\n";
    const auto row = [&md](int id) {
        md += "- \xF0\x9F\x93\x8B [ANTS-" + QByteArray::number(id)
            + "] **Long-body epic.**\n";
        for (int i = 0; i < 60; ++i)
            md += "  Lorem ipsum dolor sit amet consectetur adipiscing.\n";
        md += "  Kind: feature.\n";
    };
    row(7800);
    for (int id = 7801; id <= 7805; ++id) { row(id); row(id); }
    ASSERT_TRUE(writeFile(rmPath(tmp.path()), md));

    RemoteControl rc(nullptr);
    QJsonObject req = sixIdRequest(tmp.path(), /*offload*/ true);
    int rounds = 0;
    while (!req.value(QStringLiteral("ids")).toArray().isEmpty() && rounds < 12) {
        ++rounds;
        const QJsonObject resp = rc.cmdRoadmapQuery(req).object();
        ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool());
        QSet<QString> returned;
        for (const auto &v : resp.value(QStringLiteral("bullets")).toArray())
            returned.insert(v.toObject().value(QStringLiteral("id")).toString());
        const QJsonArray rest = resp.value(QStringLiteral("remaining_ids")).toArray();
        for (const auto &v : rest)
            EXPECT_FALSE(returned.contains(v.toString()))
                << "round " << rounds << ": " << v.toString().toStdString()
                << " is both returned and named as remaining";
        req[QStringLiteral("ids")] = rest;
    }
    EXPECT_LT(rounds, 12) << "following remaining_ids did not end";
}

// ANTS-7822 — a paged reply says which limit forced it.
TEST(roadmap_query_id_body_cap, Ants7822PageNamesTheLimit) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(writeFile(rmPath(tmp.path()), roadmapWithNLongBullets(6)));

    RemoteControl rc(nullptr);
    const QJsonObject resp =
        rc.cmdRoadmapQuery(sixIdRequest(tmp.path(), /*offload*/ true)).object();
    ASSERT_TRUE(resp.value(QStringLiteral("remaining_ids")).isArray());
    EXPECT_TRUE(resp.value(QStringLiteral("page_reason")).toString()
                    .contains(QString::number(mcp::offloadThresholdBytes())))
        << "the reason names the inline limit";
}

// ANTS-5477b — with no offload coming, nothing is shortened.
TEST(roadmap_query_id_body_cap, Ants5477NoShrinkWhenNothingWouldSpill) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(writeFile(rmPath(tmp.path()), roadmapWithNLongBullets(6)));

    RemoteControl rc(nullptr);
    QJsonObject req = sixIdRequest(tmp.path(), /*offload*/ false);
    req[QStringLiteral("offload")] = false;
    const QJsonObject resp = rc.cmdRoadmapQuery(req).object();
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool());
    EXPECT_FALSE(resp.contains(QStringLiteral("bodies_shrunk_to_fit")));
    const QJsonArray bullets = resp.value(QStringLiteral("bullets")).toArray();
    ASSERT_EQ(bullets.size(), 6);
    for (const auto &v : bullets) {
        EXPECT_FALSE(v.toObject().value(QStringLiteral("body")).toString()
                         .contains(QStringLiteral("[body elided")))
            << "a ~3 K body under a 5000 cap is returned whole";
    }
}

// ANTS-5477c — a single id asked for past the store cap is left to spill:
// ANTS-4630 made that the route to a long body's middle.
TEST(roadmap_query_id_body_cap, Ants5477SingleIdExplicitCapStillReachesTheMiddle) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(writeFile(rmPath(tmp.path()),
                          roadmapWithMiddleSentinelBody(1000)));

    RemoteControl rc(nullptr);
    QJsonObject req;
    req[QStringLiteral("caller_cwd")]     = tmp.path();
    req[QStringLiteral("id")]             = QStringLiteral("ANTS-7777");
    req[QStringLiteral("include_body")]   = true;
    req[QStringLiteral("max_body_bytes")] = 200000;
    req[QStringLiteral("offload")]        = true;
    const QJsonObject resp = rc.cmdRoadmapQuery(req).object();
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool());
    EXPECT_FALSE(resp.contains(QStringLiteral("bodies_shrunk_to_fit")));
    EXPECT_TRUE(bodyForId(resp.value(QStringLiteral("bullets")).toArray(),
                          QStringLiteral("ANTS-7777"))
                    .contains(QStringLiteral("MIDSENTINEL")))
        << "shortening here would remove the only route to the middle";
}

// ANTS-6918 — the id path measured its reply before adding duplicate_ids, so
// a roadmap with many duplicate ids pushed a reply that "fit" past the limit.
// ANTS-7350 — a fetch now carries only its own ids' descriptors, so sixty
// duplicated ids elsewhere add nothing, and the long body alone is shrunk.
TEST(roadmap_query_id_body_cap, Ants6918IdFetchCarriesOnlyItsOwnDuplicates) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    QByteArray md =
        "# Roadmap\n\n"
        "## Work\n\n"
        "- \xF0\x9F\x93\x8B [ANTS-7777] **Long-body epic.**\n";
    for (int i = 0; i < 400; ++i)
        md += "  Lorem ipsum dolor sit amet consectetur adipiscing.\n";
    md += "  Kind: feature.\n";
    for (int d = 0; d < 60; ++d) {
        for (int copy = 0; copy < 2; ++copy) {
            md += "- \xF0\x9F\x93\x8B [ANTS-";
            md += QByteArray::number(8000 + d);
            md += "] **Duplicated.**\n";
        }
    }
    ASSERT_TRUE(writeFile(rmPath(tmp.path()), md));

    RemoteControl rc(nullptr);
    QJsonObject req;
    req[QStringLiteral("caller_cwd")]   = tmp.path();
    req[QStringLiteral("id")]           = QStringLiteral("ANTS-7777");
    req[QStringLiteral("include_body")] = true;
    req[QStringLiteral("offload")]      = true;
    const QJsonObject resp = rc.cmdRoadmapQuery(req).object();
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << resp.value(QStringLiteral("error")).toString().toStdString();
    EXPECT_FALSE(resp.contains(QStringLiteral("duplicate_ids")))
        << "the fetched id has no duplicate, so no descriptor belongs here";

    const qint64 bytes =
        QJsonDocument(resp).toJson(QJsonDocument::Compact).size();
    EXPECT_LT(bytes, mcp::offloadThresholdBytes())
        << "the reply is " << bytes << " bytes; the spill fires at "
        << mcp::offloadThresholdBytes();
    EXPECT_TRUE(resp.value(QStringLiteral("bodies_shrunk_to_fit")).toBool());
    EXPECT_TRUE(resp.value(QStringLiteral("shrink_reason")).toString()
                    .contains(QString::number(mcp::offloadThresholdBytes())))
        << "ANTS-6825: the reason names the inline limit";
}

// ---------------------------------------------------------------------------
// ANTS-5467 — max_body_bytes on the list and section paths. It applied to
// id/ids fetches only, and the section path emitted bodies up to 16 KiB
// against INV-3's 2000 (claude-config feedback 2026-09-26: 26 rows came back
// with bodies far above the cap asked for). Both paths now emit at one list
// cap, 2000 by default, which max_body_bytes may LOWER to a 400 floor.

namespace {

QJsonObject listRequest(const QString &root, const QString &section, int cap) {
    QJsonObject req;
    req[QStringLiteral("caller_cwd")]   = root;
    req[QStringLiteral("include_body")] = true;
    if (!section.isEmpty()) req[QStringLiteral("section")] = section;
    if (cap > 0) req[QStringLiteral("max_body_bytes")] = cap;
    return req;
}

}  // namespace

// ANTS-5467a — both paths shorten a body to the cap asked for, head and tail kept.
TEST(roadmap_query_id_body_cap, Ants5467ListAndSectionHonourASmallerCap) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(writeFile(rmPath(tmp.path()), roadmapWithSentinelBody(60)));

    RemoteControl rc(nullptr);
    for (const QString &section : {QString(), QStringLiteral("work")}) {
        const QJsonObject resp =
            rc.cmdRoadmapQuery(listRequest(tmp.path(), section, 800)).object();
        ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
            << resp.value(QStringLiteral("error")).toString().toStdString();
        const QString body =
            bodyForId(resp.value(QStringLiteral("bullets")).toArray(),
                      QStringLiteral("ANTS-7777"));
        const std::string path = section.isEmpty() ? "list" : "section";
        EXPECT_EQ(body.size(), 800) << path << " path ignored max_body_bytes";
        EXPECT_TRUE(body.contains(QStringLiteral("HEADSENTINEL"))) << path;
        EXPECT_TRUE(body.contains(QStringLiteral("TAILSENTINEL"))) << path;
        EXPECT_FALSE(resp.contains(QStringLiteral("body_cap_clamped")))
            << path << ": a cap applied as asked adds no key";
    }
}

// ANTS-5467b — the section path's default is INV-3's 2000, not the store cap.
TEST(roadmap_query_id_body_cap, Ants5467SectionDefaultsToTheListCap) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(writeFile(rmPath(tmp.path()), roadmapWithSentinelBody(60)));

    RemoteControl rc(nullptr);
    const QJsonObject resp =
        rc.cmdRoadmapQuery(listRequest(tmp.path(), QStringLiteral("work"), 0))
            .object();
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << resp.value(QStringLiteral("error")).toString().toStdString();
    EXPECT_EQ(bodyForId(resp.value(QStringLiteral("bullets")).toArray(),
                        QStringLiteral("ANTS-7777")).size(), 2000)
        << "a section query emits at the 2000 list cap, as INV-3 says";
}

// ANTS-5467c — outside [400, 2000] the cap is clamped, and the reply says so.
TEST(roadmap_query_id_body_cap, Ants5467ListCapClampIsAnnounced) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(writeFile(rmPath(tmp.path()), roadmapWithSentinelBody(60)));

    RemoteControl rc(nullptr);
    const struct { int asked; int applied; } cases[] = {{100, 400}, {6000, 2000}};
    for (const auto &c : cases) {
        const QJsonObject resp =
            rc.cmdRoadmapQuery(listRequest(tmp.path(), QString(), c.asked)).object();
        ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool());
        EXPECT_TRUE(resp.value(QStringLiteral("body_cap_clamped")).toBool())
            << "asked " << c.asked;
        EXPECT_EQ(resp.value(QStringLiteral("max_body_bytes_effective")).toInt(),
                  c.applied);
        EXPECT_EQ(bodyForId(resp.value(QStringLiteral("bullets")).toArray(),
                            QStringLiteral("ANTS-7777")).size(), c.applied);
    }
}

// ---------------------------------------------------------------------------
// ANTS-5468 — body_match keeps only the body lines that match. `query` picks
// which rows come back; this bounds what of each row. claude-config asked for
// it after a staleness triage it ended up scripting over ROADMAP.md.

namespace {

QJsonObject bodyMatchRequest(const QString &root, const QString &pattern) {
    QJsonObject req;
    req[QStringLiteral("caller_cwd")] = root;
    req[QStringLiteral("body_match")] = pattern;
    return req;
}

QJsonObject rowForId(const QJsonArray &bullets, const QString &id) {
    for (const auto &v : bullets)
        if (v.toObject().value(QStringLiteral("id")).toString() == id)
            return v.toObject();
    return {};
}

}  // namespace

// ANTS-5468a — list, section and id paths keep only the matching lines, and
// match the WHOLE body: MIDSENTINEL sits past every emission cap.
TEST(roadmap_query_id_body_cap, Ants5468KeepsOnlyMatchingLines) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(writeFile(rmPath(tmp.path()), roadmapWithMiddleSentinelBody(120)));

    RemoteControl rc(nullptr);
    QJsonObject whole;
    whole[QStringLiteral("caller_cwd")]     = tmp.path();
    whole[QStringLiteral("id")]             = QStringLiteral("ANTS-7777");
    whole[QStringLiteral("max_body_bytes")] = 1048576;
    const int totalLines =
        bodyForId(rc.cmdRoadmapQuery(whole).object()
                      .value(QStringLiteral("bullets")).toArray(),
                  QStringLiteral("ANTS-7777"))
            .split(QLatin1Char('\n')).size();
    ASSERT_GT(totalLines, 120);

    const struct { const char *name; const char *key; const char *value; } paths[] = {
        {"list", nullptr, nullptr},
        {"section", "section", "work"},
        {"id", "id", "ANTS-7777"},
    };
    for (const auto &p : paths) {
        QJsonObject req = bodyMatchRequest(tmp.path(), QStringLiteral("sentinel"));
        if (p.key) req[QLatin1String(p.key)] = QLatin1String(p.value);
        const QJsonObject resp = rc.cmdRoadmapQuery(req).object();
        ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
            << p.name << ": "
            << resp.value(QStringLiteral("error")).toString().toStdString();
        const QJsonObject row =
            rowForId(resp.value(QStringLiteral("bullets")).toArray(),
                     QStringLiteral("ANTS-7777"));
        const QStringList lines =
            row.value(QStringLiteral("body")).toString().split(QLatin1Char('\n'));
        EXPECT_EQ(lines.size(), 3) << p.name << " path kept the wrong lines";
        if (lines.size() != 3) continue;  // the other paths still report
        EXPECT_TRUE(lines[0].contains(QStringLiteral("HEADSENTINEL"))) << p.name;
        EXPECT_TRUE(lines[1].contains(QStringLiteral("MIDSENTINEL"))) << p.name;
        EXPECT_TRUE(lines[2].contains(QStringLiteral("TAILSENTINEL"))) << p.name;
        EXPECT_EQ(row.value(QStringLiteral("body_lines_dropped")).toInt(-1),
                  totalLines - 3) << p.name;
        EXPECT_FALSE(row.value(QStringLiteral("body_truncated")).toBool())
            << p.name << ": three short lines fit every cap";
        EXPECT_EQ(resp.value(QStringLiteral("body_match")).toString(),
                  QStringLiteral("sentinel")) << p.name;
    }
}

// ANTS-5468b — body_match_regex takes a pattern; a bad one is refused.
TEST(roadmap_query_id_body_cap, Ants5468RegexAndBadPattern) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(writeFile(rmPath(tmp.path()), roadmapWithMiddleSentinelBody(20)));

    RemoteControl rc(nullptr);
    QJsonObject req = bodyMatchRequest(tmp.path(), QStringLiteral("^(head|tail)"));
    req[QStringLiteral("body_match_regex")] = true;
    QJsonObject resp = rc.cmdRoadmapQuery(req).object();
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << resp.value(QStringLiteral("error")).toString().toStdString();
    const QString body = bodyForId(resp.value(QStringLiteral("bullets")).toArray(),
                                   QStringLiteral("ANTS-7777"));
    EXPECT_EQ(body.split(QLatin1Char('\n')).size(), 2) << body.toStdString();
    EXPECT_FALSE(body.contains(QStringLiteral("MIDSENTINEL")));

    req[QStringLiteral("body_match")] = QStringLiteral("(unclosed");
    resp = rc.cmdRoadmapQuery(req).object();
    EXPECT_FALSE(resp.value(QStringLiteral("ok")).toBool(true));
    EXPECT_EQ(resp.value(QStringLiteral("code")).toString(),
              QStringLiteral("bad_args"));
}

// ANTS-6203, ANTS-7809 — a literal body_match that reads like a pattern and
// matched no line is refused, naming body_match_regex: an empty answer read as
// "nothing holds it" (ANTS-6903). Nothing is refused where the regex route
// would not help.
TEST(roadmap_query_id_body_cap, Ants6203HintsAtRegexOnLiteralMiss) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(writeFile(rmPath(tmp.path()), roadmapWithMiddleSentinelBody(20)));
    RemoteControl rc(nullptr);

    const struct { const char *name; const char *key; const char *value; } paths[] = {
        {"list", nullptr, nullptr},
        {"section", "section", "work"},
        {"id", "id", "ANTS-7777"},
    };
    for (const auto &p : paths) {
        QJsonObject req = bodyMatchRequest(tmp.path(), QStringLiteral("headsentinel|tailsentinel"));
        if (p.key) req[QLatin1String(p.key)] = QLatin1String(p.value);
        const QJsonObject resp = rc.cmdRoadmapQuery(req).object();
        EXPECT_FALSE(resp.value(QStringLiteral("ok")).toBool(true)) << p.name;
        EXPECT_EQ(resp.value(QStringLiteral("code")).toString(), QStringLiteral("bad_args"))
            << p.name;
        EXPECT_TRUE(resp.value(QStringLiteral("error")).toString()
                        .contains(QStringLiteral("body_match_regex"))) << p.name;
    }
    QJsonObject idsReq = bodyMatchRequest(tmp.path(), QStringLiteral("headsentinel|tailsentinel"));
    idsReq[QStringLiteral("ids")] = QJsonArray{QStringLiteral("ANTS-7777")};
    EXPECT_FALSE(rc.cmdRoadmapQuery(idsReq).object().value(QStringLiteral("ok")).toBool(true))
        << "ids";

    // Not refused: a plain word, a pattern that does not compile, a line that
    // did match, and a call already in regex mode. The refusal judges the
    // argument, so an id or ids fetch is refused like a list.
    for (const char *silent : {"nosuchword", "nosuchword(", "sentinel"}) {
        const QJsonObject resp =
            rc.cmdRoadmapQuery(bodyMatchRequest(tmp.path(), QLatin1String(silent))).object();
        EXPECT_TRUE(resp.value(QStringLiteral("ok")).toBool()) << silent;
    }
    QJsonObject regexReq = bodyMatchRequest(tmp.path(), QStringLiteral("nosuch|word"));
    regexReq[QStringLiteral("body_match_regex")] = true;
    EXPECT_TRUE(rc.cmdRoadmapQuery(regexReq).object().value(QStringLiteral("ok")).toBool());
}

// ANTS-6996 — body_match_context keeps that many lines either side of each
// matching line; a value outside 0-10 is refused.
TEST(roadmap_query_id_body_cap, Ants6996ContextLinesAroundAMatch) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    // Body lines: HEADSENTINEL, 10 lorem, MIDSENTINEL, 10 lorem, TAILSENTINEL.
    ASSERT_TRUE(writeFile(rmPath(tmp.path()), roadmapWithMiddleSentinelBody(20)));
    RemoteControl rc(nullptr);

    const struct { int context; int lines; } cases[] = {{0, 1}, {1, 3}, {10, 21}};
    for (const auto &c : cases) {
        QJsonObject req = bodyMatchRequest(tmp.path(), QStringLiteral("midsentinel"));
        req[QStringLiteral("id")] = QStringLiteral("ANTS-7777");
        req[QStringLiteral("body_match_context")] = c.context;
        const QJsonObject resp = rc.cmdRoadmapQuery(req).object();
        ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
            << c.context << ": " << resp.value(QStringLiteral("error")).toString().toStdString();
        const QStringList lines =
            bodyForId(resp.value(QStringLiteral("bullets")).toArray(),
                      QStringLiteral("ANTS-7777")).split(QLatin1Char('\n'));
        EXPECT_EQ(lines.size(), c.lines) << "context " << c.context;
        EXPECT_FALSE(lines.join(QLatin1Char('\n')).contains(QStringLiteral("HEADSENTINEL")))
            << "context " << c.context << " reached past its window";
        EXPECT_TRUE(lines.join(QLatin1Char('\n')).contains(QStringLiteral("MIDSENTINEL")));
    }
    for (int bad : {-1, 11}) {
        QJsonObject req = bodyMatchRequest(tmp.path(), QStringLiteral("midsentinel"));
        req[QStringLiteral("body_match_context")] = bad;
        EXPECT_EQ(rc.cmdRoadmapQuery(req).object().value(QStringLiteral("code")).toString(),
                  QStringLiteral("bad_args")) << bad;
    }
}

// ANTS-7244, ANTS-7809 — on a list, body_match keeps only the rows that hold
// the text, and the envelope counts them. An id or ids fetch keeps its rows,
// so a named item that lacks the text is not read as missing.
TEST(roadmap_query_id_body_cap, Ants7244CountsRowsThatKeptALine) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(writeFile(rmPath(tmp.path()),
        "# Roadmap\n\n## Work\n\n"
        "- \xF0\x9F\x93\x8B [ANTS-7001] **First.**\n  alpha line.\n  other line.\n"
        "- \xF0\x9F\x93\x8B [ANTS-7002] **Second.**\n  beta line.\n"));
    RemoteControl rc(nullptr);

    const struct { const char *pattern; int hit; } cases[] = {{"alpha", 1}, {"line", 2}, {"zzz", 0}};
    for (const auto &c : cases) {
        const QJsonObject resp =
            rc.cmdRoadmapQuery(bodyMatchRequest(tmp.path(), QLatin1String(c.pattern))).object();
        ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool()) << c.pattern;
        EXPECT_EQ(resp.value(QStringLiteral("bullets")).toArray().size(), c.hit)
            << c.pattern << ": a list keeps only the rows holding the text";
        EXPECT_EQ(resp.value(QStringLiteral("body_match_rows_hit")).toInt(-1), c.hit)
            << c.pattern;
        if (c.hit == 0) {
            EXPECT_TRUE(resp.value(QStringLiteral("warning")).toString()
                            .contains(QStringLiteral("body_match")))
                << "an empty list says body_match emptied it";
        }
    }
    // Rows are dropped before paging, so total counts only the rows kept.
    QJsonObject paged = bodyMatchRequest(tmp.path(), QStringLiteral("line"));
    paged[QStringLiteral("limit")] = 1;
    const QJsonObject pagedResp = rc.cmdRoadmapQuery(paged).object();
    EXPECT_EQ(pagedResp.value(QStringLiteral("total")).toInt(-1), 2);
    QJsonObject pagedAlpha = bodyMatchRequest(tmp.path(), QStringLiteral("alpha"));
    pagedAlpha[QStringLiteral("limit")] = 1;
    EXPECT_EQ(rc.cmdRoadmapQuery(pagedAlpha).object().value(QStringLiteral("total")).toInt(-1), 1)
        << "a dropped row still counted in total";
    QJsonObject idReq = bodyMatchRequest(tmp.path(), QStringLiteral("alpha"));
    idReq[QStringLiteral("id")] = QStringLiteral("ANTS-7002");
    const QJsonObject idResp = rc.cmdRoadmapQuery(idReq).object();
    ASSERT_TRUE(idResp.value(QStringLiteral("ok")).toBool());
    EXPECT_EQ(idResp.value(QStringLiteral("bullets")).toArray().size(), 1)
        << "an id fetch keeps its row";
    EXPECT_EQ(idResp.value(QStringLiteral("body_match_rows_hit")).toInt(-1), 0);
}

// ANTS-5468c — refused where no body can be emitted, never silently ignored.
TEST(roadmap_query_id_body_cap, Ants5468RefusedWithoutABody) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(writeFile(rmPath(tmp.path()), roadmapWithMiddleSentinelBody(20)));

    RemoteControl rc(nullptr);
    for (const char *mode : {"headline_only", "section_index", "bundles", "report"}) {
        QJsonObject req = bodyMatchRequest(tmp.path(), QStringLiteral("x"));
        req[QStringLiteral("mode")] = QLatin1String(mode);
        const QJsonObject resp = rc.cmdRoadmapQuery(req).object();
        EXPECT_EQ(resp.value(QStringLiteral("code")).toString(),
                  QStringLiteral("bad_mode_combo")) << mode;
    }
    QJsonObject req = bodyMatchRequest(tmp.path(), QStringLiteral("x"));
    req[QStringLiteral("include_body")] = false;
    EXPECT_EQ(rc.cmdRoadmapQuery(req).object().value(QStringLiteral("code")).toString(),
              QStringLiteral("bad_mode_combo"));
}
