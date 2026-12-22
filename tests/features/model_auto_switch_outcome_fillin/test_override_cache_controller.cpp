// ANTS-1890 INV-7 behavioural tests — controller-side override cool-down
// cache. Companion to the source-grep tests in
// test_model_auto_switch_outcome_fillin.cpp (which lives in test_claude);
// these tests instantiate a live ClaudeStatusBarController (only available
// in test_claude where ants_claude_lib + GUI libs link) and exercise the
// cache via the two seams the spec named:
//   (a) seedOverrideCacheFromLedger(fixturePath) at bootstrap
//   (b) fillPendingLedgerOutcomes(fixturePath) at the 2 s tick
//
// The lastOverrideMsForProject(project) accessor returns -1 for unknown
// keys and the cached ms for known keys.

#include <gtest/gtest.h>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStatusBar>
#include <QTemporaryFile>
#include <QTextStream>

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QTemporaryDir>

#include "claudeintegration.h"
#include "claudestatuswidgets.h"
#include "modelautoswitch.h"
#include "modelswitchledger.h"
#include "../../_support/xdg_guard.h"

namespace {

// Build one ledger record as the on-disk JSONL line. ts is ISO-8601 Z.
QString recordLine(const QString &project, const QString &fromTier,
                   const QString &toTier, const QString &ts,
                   bool userOverrideWithin5, bool pending)
{
    ModelSwitchLedger::Record r;
    r.ts          = ts;
    r.project     = project;
    r.fromTier    = fromTier;
    r.toTier      = toTier;
    r.trigger     = QStringLiteral("auto");
    r.scoreReason = QStringLiteral("test");
    r.outcome.userOverrideWithin5 = userOverrideWithin5;
    r.outcome.pending             = pending;
    QJsonObject obj = ModelSwitchLedger::toJson(r);
    return QJsonDocument(obj).toJson(QJsonDocument::Compact);
}

void writeLedger(QTemporaryFile &f, const QStringList &lines)
{
    ASSERT_TRUE(f.open());
    QTextStream out(&f);
    for (const QString &line : lines) out << line << "\n";
    f.close();
}

}  // namespace

// INV-7 (a) — the fill-in populates the cache as a pending record settles to a
// user override.
TEST(ModelAutoSwitchOutcomeFillinController, OverrideCachePopulatedByFillIn) {
    QTemporaryDir home;
    ASSERT_TRUE(home.isValid());
    ants_test::XdgGuard env;
    env.setEnv("HOME", home.path().toUtf8());

    const QString project = home.filePath(QStringLiteral("proj"));
    const QString sessions = home.filePath(QStringLiteral(".claude/projects/")
        + ClaudeIntegration::encodeProjectPath(project));
    ASSERT_TRUE(QDir().mkpath(sessions));
    // The user moves the model back a minute after the first switch.
    QFile transcript(sessions + QStringLiteral("/s.jsonl"));
    ASSERT_TRUE(transcript.open(QIODevice::WriteOnly));
    transcript.write("{\"type\":\"user\",\"timestamp\":\"2026-05-26T10:01:00Z\","
                     "\"message\":{\"role\":\"user\",\"content\":\"/model opus\"}}\n");
    transcript.close();

    const QString ts = QStringLiteral("2026-05-26T10:00:00Z");
    QTemporaryFile f;
    // The second switch settles the first.
    writeLedger(f, {
        recordLine(project, QStringLiteral("opus"), QStringLiteral("sonnet"), ts,
                   /*userOverrideWithin5*/ false, /*pending*/ true),
        recordLine(project, QStringLiteral("sonnet"), QStringLiteral("haiku"),
                   QStringLiteral("2026-05-26T10:05:00Z"), false, /*pending*/ true),
    });

    QStatusBar bar;
    ClaudeStatusBarController controller(&bar, nullptr);
    EXPECT_EQ(controller.lastOverrideMsForProject(project), -1);

    controller.fillPendingLedgerOutcomes(f.fileName());

    EXPECT_EQ(controller.lastOverrideMsForProject(project),
              ModelSwitchLedger::parseIso8601Ms(ts));
}

// INV-7 (b) — bootstrap seed. Same fixture; verify the controller
// reads it during the explicit seed call (called from attach() in
// production; the test injects the path directly).
TEST(ModelAutoSwitchOutcomeFillinController, OverrideCacheSeededOnConstruction) {
    QStatusBar bar;
    ClaudeStatusBarController controller(&bar, nullptr);

    QTemporaryFile f;
    const QString projectA = QStringLiteral("/tmp/projA");
    const QString projectB = QStringLiteral("/tmp/projB");
    writeLedger(f, {
        recordLine(projectA, QStringLiteral("opus"), QStringLiteral("haiku"),
                   QStringLiteral("2026-05-26T09:00:00Z"),
                   /*userOverride*/ true, /*pending*/ false),
        recordLine(projectA, QStringLiteral("opus"), QStringLiteral("sonnet"),
                   QStringLiteral("2026-05-26T11:00:00Z"),
                   /*userOverride*/ true, /*pending*/ false),
        recordLine(projectB, QStringLiteral("opus"), QStringLiteral("haiku"),
                   QStringLiteral("2026-05-26T08:00:00Z"),
                   /*userOverride*/ false, /*pending*/ false),  // not override
        recordLine(projectB, QStringLiteral("opus"), QStringLiteral("haiku"),
                   QStringLiteral("2026-05-26T12:00:00Z"),
                   /*userOverride*/ true, /*pending*/ true),    // pending
    });

    controller.seedOverrideCacheFromLedger(f.fileName());

    // projectA: two override records; cache must hold the MAX ts (11:00).
    EXPECT_EQ(controller.lastOverrideMsForProject(projectA),
              ModelSwitchLedger::parseIso8601Ms(
                  QStringLiteral("2026-05-26T11:00:00Z")));

    // projectB: one record was not an override, one was pending → neither
    // counts. Cache lookup returns -1 sentinel.
    EXPECT_EQ(controller.lastOverrideMsForProject(projectB), -1);

    // Unknown project: -1 sentinel (INV-8 per-project scope foundation).
    EXPECT_EQ(controller.lastOverrideMsForProject(
                  QStringLiteral("/tmp/never_seen")), -1);
}

// INV-7 — an empty or missing ledger leaves the cache empty (no crash).
TEST(ModelAutoSwitchOutcomeFillinController, OverrideCacheEmptyOnMissingLedger) {
    QStatusBar bar;
    ClaudeStatusBarController controller(&bar, nullptr);

    controller.seedOverrideCacheFromLedger(QStringLiteral("/no/such/ledger.jsonl"));
    EXPECT_EQ(controller.lastOverrideMsForProject(QStringLiteral("/tmp/x")), -1);
}

// ANTS-6229 — the conservatism cache keeps the ledger's inputs, not the
// multiplier, so a session that stops being mechanical gets the full
// penalty on the next tick. One regretted downgrade, below the floor, gives
// regret 100 %: the mechanical multiplier is the halved penalty, the
// non-mechanical one the full kCalibrationDwellMult.
TEST(ModelAutoSwitchOutcomeFillinController, ConservatismCacheFollowsMechanicalFlag) {
    QTemporaryDir cache;
    ASSERT_TRUE(cache.isValid());
    ants_test::XdgGuard env;
    env.setEnv("XDG_CACHE_HOME", cache.path().toUtf8());

    const QString project = QStringLiteral("/ants6229-project");
    ModelSwitchLedger::Record r;
    r.ts          = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
    r.project     = project;
    r.fromTier    = QStringLiteral("opus");
    r.toTier      = QStringLiteral("haiku");
    r.trigger     = QStringLiteral("auto");
    r.scoreReason = QStringLiteral("test");
    r.epoch       = ModelSwitchLedger::kSwitcherEpoch;
    r.outcome.userOverrideWithin5    = true;
    r.outcome.overrideUndidDowngrade = true;
    r.outcome.pending                = false;
    const QString ledger = ModelSwitchLedger::defaultLedgerPath();
    ASSERT_TRUE(ledger.startsWith(cache.path())) << ledger.toStdString();
    ASSERT_TRUE(ModelSwitchLedger::appendRecord(ledger, r));

    QStatusBar bar;
    ClaudeStatusBarController controller(&bar, nullptr);
    const double full = ModelAutoSwitch::kCalibrationDwellMult;
    const double halved = 1.0 + (full - 1.0) * 0.5;

    // First tick fills the cache while the session is mechanical.
    ASSERT_DOUBLE_EQ(controller.conservatismMultiplierFor(project, 0, true), halved)
        << "test setup: the ledger did not give a calibrating high-regret picture";
    // Next tick, inside the TTL, the session is no longer mechanical.
    EXPECT_DOUBLE_EQ(controller.conservatismMultiplierFor(project, 2000, false), full)
        << "ANTS-6229: a multiplier cached on a mechanical tick was returned "
           "on a non-mechanical one";
    // And back: the cached inputs give the halved penalty again.
    EXPECT_DOUBLE_EQ(controller.conservatismMultiplierFor(project, 4000, true), halved);
}

namespace {

QString g6485Ledger;
QStringList g6485OtherInstanceLines;
bool g6485OtherInstanceWrote = false;

void writeLines(const QString &path, const QStringList &lines)
{
    QFile f(path);
    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate))
        f.write((lines.join(QLatin1Char('\n')) + QLatin1Char('\n')).toUtf8());
}

void ants6485OtherInstanceWrites()
{
    writeLines(g6485Ledger, g6485OtherInstanceLines);
    g6485OtherInstanceWrote = true;
}

}  // namespace

// ANTS-6485 — the fill-in writes back only the records it changed. Between
// its read and its write, another instance evicts the oldest record and
// appends one. Writing back an unchanged copy of the evicted record would
// bring it back, at the end of the file and out of time order.
TEST(ModelAutoSwitchOutcomeFillinController, Ants6485FillWritesBackOnlyWhatItChanged) {
    QTemporaryDir home;
    ASSERT_TRUE(home.isValid());
    ants_test::XdgGuard env;
    env.setEnv("HOME", home.path().toUtf8());

    // The fill skips a project with no transcript, so give it one.
    const QString project = home.filePath(QStringLiteral("proj"));
    const QString sessions = home.filePath(QStringLiteral(".claude/projects/")
        + ClaudeIntegration::encodeProjectPath(project));
    ASSERT_TRUE(QDir().mkpath(sessions));
    writeLines(sessions + QStringLiteral("/s.jsonl"), {QStringLiteral("{}")});

    const QString opus = QStringLiteral("opus");
    const QString sonnet = QStringLiteral("sonnet");
    const QString haiku = QStringLiteral("haiku");
    const QString evicted = recordLine(QStringLiteral("/elsewhere"), opus, sonnet,
        QStringLiteral("2026-05-26T09:00:00Z"), false, /*pending*/ false);
    // The second switch settles the first; the second stays pending.
    const QString first = recordLine(project, opus, sonnet,
        QStringLiteral("2026-05-26T10:00:00Z"), false, /*pending*/ true);
    const QString second = recordLine(project, sonnet, haiku,
        QStringLiteral("2026-05-26T10:05:00Z"), false, /*pending*/ true);
    const QString appended = recordLine(QStringLiteral("/another"), opus, haiku,
        QStringLiteral("2026-05-26T10:10:00Z"), false, /*pending*/ true);

    g6485Ledger = home.filePath(QStringLiteral("ledger.jsonl"));
    writeLines(g6485Ledger, {evicted, first, second});
    g6485OtherInstanceLines = {first, second, appended};
    g6485OtherInstanceWrote = false;

    QStatusBar bar;
    ClaudeStatusBarController controller(&bar, nullptr);
    ModelSwitchLedger::testing::beforeRewrite = ants6485OtherInstanceWrites;
    controller.fillPendingLedgerOutcomes(g6485Ledger);
    ModelSwitchLedger::testing::beforeRewrite = nullptr;
    ASSERT_TRUE(g6485OtherInstanceWrote) << "test setup: the fill wrote nothing";

    const QList<ModelSwitchLedger::Record> after =
        ModelSwitchLedger::readRecords(g6485Ledger);
    QStringList projects;
    for (const ModelSwitchLedger::Record &r : after) projects << r.project;
    EXPECT_EQ(projects.join(QLatin1Char(' ')).toStdString(),
              QStringList({project, project, QStringLiteral("/another")})
                  .join(QLatin1Char(' ')).toStdString())
        << "ANTS-6485: the fill wrote back a record another instance had evicted";
    ASSERT_FALSE(after.isEmpty());
    EXPECT_FALSE(after.first().outcome.pending) << "the fill-in did not land";
}

// ANTS-6521 — every per-folder map holds at most kMaxProjectKeys folders,
// dropping the one with the oldest time.
TEST(ModelAutoSwitchOutcomeFillinController, Ants6521PerFolderMapsAreCapped) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    ants_test::XdgGuard env;
    env.setEnv("XDG_CACHE_HOME", dir.path().toUtf8());
    QStatusBar bar;
    ClaudeStatusBarController controller(&bar, nullptr);
    const qsizetype cap = ClaudeStatusBarController::kMaxProjectKeys;
    const int n = int(cap) + 36;
    const auto proj = [](int i) { return QStringLiteral("/ants6521/p%1").arg(i); };

    QTemporaryFile f;
    QStringList lines;
    const QDateTime base = QDateTime::fromString(QStringLiteral("2026-05-26T00:00:00Z"), Qt::ISODate);
    for (int i = 0; i < n; ++i)
        lines << recordLine(proj(i), QStringLiteral("opus"), QStringLiteral("haiku"),
                            base.addSecs(60LL * i).toString(Qt::ISODate), true, false);
    writeLedger(f, lines);
    controller.seedOverrideCacheFromLedger(f.fileName());
    EXPECT_EQ(controller.lastOverrideMsForProject(proj(0)), -1) << "the oldest override was kept";
    EXPECT_GT(controller.lastOverrideMsForProject(proj(n - 1)), 0) << "the newest override was dropped";

    const QString nearMiss = dir.filePath(QStringLiteral("nearmiss.jsonl"));
    ModelAutoSwitch::Decision d;
    d.act             = false;
    d.blockedBy       = {QStringLiteral("composer_not_empty")};
    d.currentTier     = ModelRecommender::Tier::Opus;
    d.recommendedTier = ModelRecommender::Tier::Haiku;
    const ModelAutoSwitch::Gate g;
    for (int i = 0; i < n; ++i) {
        controller.maybeEmitNearMiss(d, g, proj(i), 1000LL * i, nearMiss);
        controller.conservatismMultiplierFor(proj(i), 1000LL * i, false);
    }
    EXPECT_LE(controller.largestProjectMapSizeForTest(), cap);

    // The oldest folder left the near-miss throttle with its signature, so
    // the same blocked shape is recorded again for it.
    const auto records = [&] {
        QFile q(nearMiss);
        return q.open(QIODevice::ReadOnly) ? q.readAll().count('\n') : -1;
    };
    const auto before = records();
    controller.maybeEmitNearMiss(d, g, proj(0), 1000LL * n, nearMiss);
    EXPECT_EQ(records(), before + 1);
}
