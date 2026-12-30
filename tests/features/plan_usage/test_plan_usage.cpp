// Contract: spec.md beside this file (ANTS-5182).

#include "../../_support/srcgrep.h"
#include "../../_support/window_sandbox.h"

#include "claudestatuswidgets.h"
#include "claudeupdatewrapper.h"
#include "planusage.h"

#include <gtest/gtest.h>

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QLabel>
#include <QLayout>
#include <QLocale>
#include <QStatusBar>
#include <QTemporaryDir>

#include <optional>
#include <string>

namespace {

constexpr qint64 kHour = 60 * 60 * 1000;
const qint64 kNow = QDateTime(QDate(2027, 1, 1), QTime(12, 0)).toMSecsSinceEpoch();

QByteArray limit(const char *kind, double percent, qint64 resetsMs) {
    return QStringLiteral(R"({"kind":"%1","percentUsed":%2,"resetsAt":"%3"})")
        .arg(QLatin1String(kind)).arg(percent)
        .arg(QDateTime::fromMSecsSinceEpoch(resetsMs).toUTC().toString(Qt::ISODateWithMs)).toUtf8();
}

QByteArray report(const QByteArrayList &limits) {
    return R"({"rateLimits":[)" + limits.join(',') + "]}";
}

bool writeFile(const QString &path, const QByteArray &text) {
    QFile f(path);
    return QDir().mkpath(QFileInfo(path).path()) && f.open(QIODevice::WriteOnly) && f.write(text) == text.size();
}

class PlanUsageFile : public ::testing::Test {
protected:
    // The file's report, as if a figure had just moved.
    PlanUsage from(const QByteArray &text) {
        EXPECT_TRUE(writeFile(m_tmp.filePath(QStringLiteral("p.json")), text));
        std::optional<PlanUsage> usage = PlanUsage::read(m_tmp.filePath(QStringLiteral("p.json")));
        EXPECT_TRUE(usage.has_value()) << text.toStdString();
        if (!usage) return {};
        EXPECT_LT(qAbs(usage->readMs - QDateTime::currentMSecsSinceEpoch()), kHour);
        usage->readMs = kNow;
        return *usage;
    }
    QTemporaryDir m_tmp;
};

}  // namespace

TEST_F(PlanUsageFile, Inv3TheFaceNamesEachLimit) {
    EXPECT_EQ(from(report({limit("seven_day", 6, kNow + 9 * kHour), limit("some_new_kind", 9, kNow + kHour),
                           limit("five_hour", 45.9, kNow + kHour)})).face(kNow),
              QStringLiteral("Plan: 5 h 45% · week 6%"));
    EXPECT_EQ(from(report({limit("spend_limit", 104.2, kNow + kHour)})).face(kNow), QStringLiteral("Plan: spend 104%"));
    for (const char *bad : {"[]", R"({"rateLimits":[{"kind":"five_hour"}]})", R"({"rateLimits":7})"})
        EXPECT_TRUE(from(bad).face(kNow).isEmpty()) << bad;
    const std::optional<PlanUsage> absent = PlanUsage::read(m_tmp.filePath(QStringLiteral("absent")));
    ASSERT_TRUE(absent.has_value());
    EXPECT_TRUE(absent->face(kNow).isEmpty());
}

TEST_F(PlanUsageFile, Inv4AWindowThatStartedAgainIsLeftOut) {
    const PlanUsage usage = from(report({limit("five_hour", 45, kNow + kHour), limit("seven_day", 6, kNow + 9 * kHour)}));
    EXPECT_EQ(usage.face(kNow + kHour), QStringLiteral("Plan: week 6%"));
    EXPECT_FALSE(usage.tooltip(kNow + kHour).contains(QStringLiteral("Five-hour")));
    EXPECT_TRUE(usage.face(kNow + 9 * kHour).isEmpty());
    EXPECT_TRUE(usage.tooltip(kNow + 9 * kHour).isEmpty());
    EXPECT_EQ(from(R"({"rateLimits":[{"kind":"seven_day","percentUsed":3}]})").face(kNow), QStringLiteral("Plan: week 3%"))
        << "a limit with no end stays";
}

TEST_F(PlanUsageFile, Inv4AReadingLastsADay) {
    const PlanUsage usage = from(report({limit("seven_day", 6, kNow + 100 * kHour)}));
    EXPECT_FALSE(usage.face(kNow + 24 * kHour).isEmpty());
    EXPECT_TRUE(usage.face(kNow + 25 * kHour).isEmpty());
}

TEST_F(PlanUsageFile, Inv5TheHoverTextSaysItInWords) {
    PlanUsage usage = from(report({limit("five_hour", 79.5, kNow + kHour), limit("seven_day", 80, kNow + 48 * kHour),
                                   limit("spend_limit", 100, kNow + kHour)}));
    usage.readMs = kNow - kHour;
    const QStringList lines = usage.tooltip(kNow).split(u'\n');
    const auto time = [](qint64 ms) { return QLocale().toString(QDateTime::fromMSecsSinceEpoch(ms).time(), QLocale::ShortFormat); };
    ASSERT_EQ(lines.size(), 7) << usage.tooltip(kNow).toStdString();
    EXPECT_EQ(lines[2], QStringLiteral("Five-hour limit: 79.5% used, starts again at %1.").arg(time(kNow + kHour)));
    EXPECT_TRUE(lines[3].startsWith(QStringLiteral("Weekly limit: 80% used, starts again at ")));
    EXPECT_TRUE(lines[3].endsWith(QStringLiteral(". Nearly used up.")));
    EXPECT_TRUE(lines[4].endsWith(QStringLiteral(". Used up.")));
    EXPECT_EQ(lines[6], QStringLiteral("These figures last changed at %1.").arg(time(kNow - kHour)));
}

// limits.js writes beside its own folder.
TEST(PlanUsagePill, Inv2BesideTheInstalledAddOn) {
    ants_test::WindowSandbox box;
    ASSERT_TRUE(box.init());
    box.guard.setEnv("ANTS_CLAUDE_WRAPPER_DIR", "");   // put back afterwards
    ClaudeUpdateWrapper::installForTabs();
    EXPECT_TRUE(QFile::exists(QFileInfo(PlanUsage::path()).path() + QStringLiteral("/claude-mod/hooks/limits.js")));
}

TEST(PlanUsagePill, Inv6FollowsTheFile) {
    ants_test::WindowSandbox box;
    ASSERT_TRUE(box.init());
    QStatusBar bar;
    bar.resize(1600, 30);
    ClaudeStatusBarController controller(&bar, nullptr);
    controller.applyTheme(QStringLiteral("Dark"));
    bar.show();
    const auto *pill = bar.findChild<QLabel *>(QStringLiteral("claudePlanChip"));
    ASSERT_NE(pill, nullptr);
    controller.refreshPlanChip();
    EXPECT_TRUE(pill->isHidden());

    const qint64 later = QDateTime::currentMSecsSinceEpoch() + kHour;
    ASSERT_TRUE(writeFile(PlanUsage::path(), report({limit("five_hour", 45, later)})));
    controller.refreshPlanChip();
    EXPECT_FALSE(pill->isHidden());
    EXPECT_EQ(pill->text(), QStringLiteral("Plan: 5 h 45%"));
    EXPECT_TRUE(pill->toolTip().contains(QStringLiteral("45% used")));

    const auto writeDated = [](const QByteArray &text, int minutesAgo) {   // so each write has its own date
        QFile f(PlanUsage::path());
        return writeFile(PlanUsage::path(), text) && f.open(QIODevice::ReadWrite)
            && f.setFileTime(QDateTime::currentDateTime().addSecs(-60 * minutesAgo), QFileDevice::FileModificationTime);
    };
    ASSERT_TRUE(writeDated("{\"rateLimits\":[{", 3));
    controller.refreshPlanChip();
    EXPECT_EQ(pill->text(), QStringLiteral("Plan: 5 h 45%")) << "a part-written file cleared the pill";
    EXPECT_FALSE(pill->isHidden());
    ASSERT_TRUE(writeDated(report({limit("five_hour", 46, later)}), 3));
    controller.refreshPlanChip();
    EXPECT_EQ(pill->text(), QStringLiteral("Plan: 5 h 46%"));
    ASSERT_TRUE(writeDated(report({limit("some_new_kind", 46, later)}), 2));
    controller.refreshPlanChip();
    EXPECT_TRUE(pill->isHidden()) << "a new report without the old limits";

    ASSERT_TRUE(writeDated(report({limit("five_hour", 47, later)}), 1));
    controller.refreshPlanChip();
    EXPECT_FALSE(pill->isHidden());
    ASSERT_TRUE(QFile::remove(PlanUsage::path()));
    controller.refreshPlanChip();
    EXPECT_TRUE(pill->isHidden());
}

TEST(PlanUsagePill, Inv7OnlyWhereThereIsRoom) {
    ants_test::WindowSandbox box;
    ASSERT_TRUE(box.init());
    QStatusBar bar;
    ClaudeStatusBarController controller(&bar, nullptr);
    controller.applyTheme(QStringLiteral("Dark"));
    const auto *pill = bar.findChild<QLabel *>(QStringLiteral("claudePlanChip"));
    ASSERT_NE(pill, nullptr);
    const int least = bar.minimumSizeHint().width();
    ASSERT_TRUE(writeFile(PlanUsage::path(),
                          report({limit("five_hour", 45, QDateTime::currentMSecsSinceEpoch() + kHour)})));
    const auto shownAt = [&](int width) {
        bar.resize(width, 30);
        controller.refreshPlanChip();
        bar.layout()->activate();
        controller.refreshPlanChip();   // the answer must not flip while nothing changes
        return !pill->isHidden();
    };
    EXPECT_FALSE(shownAt(least + 20));
    EXPECT_TRUE(shownAt(least + 600));
    const int pillWidth = pill->sizeHint().width();
    EXPECT_FALSE(shownAt(least + pillWidth + 100)) << "shown until the bar cannot be made narrower";
    EXPECT_TRUE(shownAt(least + pillWidth + 200));
}

TEST(PlanUsagePill, Inv6RefreshedOnTheStatusTick) {
    EXPECT_NE(ants_test::slurpMainWindow().find("connect(m_statusTimer, &QTimer::timeout,\n"
                                                "            m_claudeStatusBarController,\n"
                                                "            &ClaudeStatusBarController::refreshPlanChip)"),
              std::string::npos);
}
