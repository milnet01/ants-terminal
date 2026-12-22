// Feature-conformance test for ANTS-4715 — roadmap_query shipped_since / shipped_until.
// Contract: tests/features/roadmap_query_shipped_window/spec.md
//
// Behavioural through RemoteControl against a migrated store in a sandboxed
// XDG_DATA_HOME.

#include "../../_support/roadmap_migrated_store.h"
#include "../../_support/xdg_guard.h"
#include "remotecontrol.h"
#include "roadmapclock.h"

#include <gtest/gtest.h>

#include <QDate>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonObject>
#include <QScopeGuard>
#include <QStringList>
#include <QTemporaryDir>

namespace {

// A one-item ants-v1 roadmap, migrated. The padding clears the write paths'
// minimum parseable size.
QString seedProject(const QTemporaryDir &tmp) {
    QDir().mkpath(tmp.filePath(QStringLiteral("proj")));
    const QString root =
        QFileInfo(tmp.filePath(QStringLiteral("proj"))).canonicalFilePath();
    QByteArray text = "<!-- ants-roadmap-format: 1 -->\n\n# Demo — Roadmap\n\n";
    for (int i = 0; i < 20; ++i)
        text += "Intro prose that pads this fixture past the size gate.\n";
    text += "\n## Work\n\n"
            "- \xF0\x9F\x93\x8B [DEMO-0007] **An open item.**\n"
            "  Layman: A thing.\n"
            "  Kind: implement.\n"
            "  Source: seed.\n";
    QFile f(root + QStringLiteral("/ROADMAP.md"));
    if (!f.open(QIODevice::WriteOnly) || f.write(text) != text.size())
        return QString();
    f.close();
    return ants_test::migrateDefaultStore(root) ? root : QString();
}

QJsonObject appendReq(const QString &root, const QString &headline) {
    return {{QStringLiteral("caller_cwd"), root},
            {QStringLiteral("op"), QStringLiteral("append")},
            {QStringLiteral("section"), QStringLiteral("work")},
            {QStringLiteral("status"), QStringLiteral("planned")},
            {QStringLiteral("headline"), headline},
            {QStringLiteral("kind"), QStringLiteral("implement")},
            {QStringLiteral("source"), QStringLiteral("test")},
            {QStringLiteral("layman"), QStringLiteral("A new thing.")}};
}

}  // namespace

// ANTS-4715 — shipped_since / shipped_until answer WHICH ids closed in a
// window.
//
// mode:"report" gives counts over a window and no ids, and no other mode took
// a date range, so the natural release-time question — what shipped this cycle
// that the changelog does not mention — could not be asked through the verb.
// This project's own release gate had to open roadmap.sqlite directly, which
// makes a release check depend on the schema rather than on the interface.
TEST(RoadmapQueryShippedWindow, Ants4715ShippedWindowNarrowsTheListPath) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    guard.setEnv("XDG_DATA_HOME", tmp.filePath(QStringLiteral("xdg")).toUtf8());
    const QString root = seedProject(tmp);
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
