// Contract: spec.md beside this file (ANTS-5636).

#include "../../_support/window_sandbox.h"

#include "config.h"
#include "mainwindow.h"
#include "sessionlogs.h"
#include "settingsdialog.h"
#include "terminalwidget.h"

#include <gtest/gtest.h>

#include <QDateTime>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QPushButton>
#include <QSpinBox>
#include <QTimer>

namespace {

using ants_test::waitUntil;

class SessionLogAge : public ::testing::Test {
protected:
    void SetUp() override {
        ASSERT_TRUE(m_box.init());
        ASSERT_TRUE(QDir().mkpath(SessionLogs::folder()));
    }

    static QString pathOf(const char *name) { return SessionLogs::folder() + u'/' + QLatin1String(name); }
    static bool age(const QString &path, int days) {
        QFile f(path);
        return f.open(QIODevice::ReadWrite)
            && f.setFileTime(QDateTime::currentDateTimeUtc().addDays(-days), QFileDevice::FileModificationTime);
    }
    static bool make(const char *name, int daysOld) {
        QFile f(pathOf(name));
        return f.open(QIODevice::WriteOnly) && f.write("x") == 1 && (f.close(), age(pathOf(name), daysOld));
    }

    ants_test::WindowSandbox m_box;
};

}  // namespace

TEST_F(SessionLogAge, Inv1OnlyOldLogsGo) {
    ASSERT_TRUE(make("session_20260101_101010.log", 31));
    ASSERT_TRUE(make("session_20260101_101010_2.log", 400));
    ASSERT_TRUE(make("session_20260102_101010.log", 29));
    ASSERT_TRUE(make("notes.log", 400));
    ASSERT_TRUE(make("Session_notes.LOG", 400));
    ASSERT_TRUE(QFile::link(pathOf("notes.log"), pathOf("session_link.log")));

    EXPECT_EQ(SessionLogs::removeOlderThan(0), 0) << "0 keeps every log";
    EXPECT_TRUE(QFile::exists(pathOf("session_20260101_101010.log")));

    EXPECT_EQ(SessionLogs::removeOlderThan(30), 2);
    EXPECT_FALSE(QFile::exists(pathOf("session_20260101_101010.log")));
    EXPECT_FALSE(QFile::exists(pathOf("session_20260101_101010_2.log")));
    EXPECT_TRUE(QFile::exists(pathOf("session_20260102_101010.log")));
    EXPECT_TRUE(QFile::exists(pathOf("notes.log")));
    EXPECT_TRUE(QFile::exists(pathOf("Session_notes.LOG")));
    EXPECT_TRUE(QFileInfo(pathOf("session_link.log")).isSymLink());
}

TEST_F(SessionLogAge, Inv2ALogInUseStays) {
    TerminalWidget w;
    w.setSessionLogging(true);
    ASSERT_TRUE(w.sessionLogging());
    const QStringList logs = QDir(SessionLogs::folder()).entryList({QStringLiteral("session_*.log")}, QDir::Files);
    ASSERT_EQ(logs.size(), 1);
    const QString log = SessionLogs::folder() + u'/' + logs.first();
    ASSERT_TRUE(age(log, 60));

    EXPECT_EQ(SessionLogs::removeOlderThan(30), 0);
    EXPECT_TRUE(QFile::exists(log)) << "a tab's own log was deleted under it";
    w.setSessionLogging(false);
    ASSERT_TRUE(age(log, 60));
    EXPECT_EQ(SessionLogs::removeOlderThan(30), 1);
}

TEST_F(SessionLogAge, Inv3TheSettingIsHeldShownAndSaved) {
    Config cfg;
    EXPECT_EQ(cfg.sessionLogKeepDays(), 30);
    cfg.setSessionLogKeepDays(-5);
    EXPECT_EQ(cfg.sessionLogKeepDays(), 0);
    cfg.setSessionLogKeepDays(1'000'000);
    EXPECT_EQ(cfg.sessionLogKeepDays(), 3650);

    cfg.setSessionLogKeepDays(0);
    SettingsDialog dlg(&cfg);
    auto *days = dlg.findChild<QSpinBox *>(QStringLiteral("sessionLogKeepDays"));
    ASSERT_NE(days, nullptr);
    EXPECT_EQ(days->text(), QStringLiteral("Forever"));
    days->setValue(7);
    dlg.findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Apply)->click();
    EXPECT_EQ(Config().sessionLogKeepDays(), 7);
}

// Forgetting the user's "Forever" would delete what they chose to keep.
TEST_F(SessionLogAge, Inv5AnUnreadableSettingDeletesNothing) {
    const QString path = Config::configPath();
    ASSERT_TRUE(QDir().mkpath(QFileInfo(path).path()));
    const auto daysFor = [&path](const QByteArray &text) {
        QFile f(path);
        EXPECT_TRUE(f.open(QIODevice::WriteOnly) && f.write(text) == text.size());
        f.close();
        return Config().sessionLogKeepDays();
    };
    EXPECT_EQ(daysFor("{\"session_log_keep_days\": 12}"), 12);
    EXPECT_EQ(daysFor("{}"), 30);
    EXPECT_EQ(daysFor("{\"session_log_keep_days\": 12,,}"), 0) << "a damaged file";
    EXPECT_EQ(daysFor("{\"session_log_keep_days\": \"0\"}"), 0);
    EXPECT_EQ(daysFor("{\"session_log_keep_days\": null}"), 0);
    ASSERT_TRUE(QFile::remove(path));
    EXPECT_EQ(Config().sessionLogKeepDays(), 30) << "no settings yet";
    ASSERT_TRUE(QFile::link(m_box.tmp.filePath(QStringLiteral("not-mounted/config.json")), path));
    EXPECT_EQ(Config().sessionLogKeepDays(), 0) << "a link whose target is missing";
}

TEST_F(SessionLogAge, Inv4AWindowSweepsWithTheSettingAsItIs) {
    ASSERT_TRUE(make("session_20260101_101010.log", 10));
    ASSERT_TRUE(make("session_20260102_101010.log", 5));
    {
        Config cfg;
        cfg.setSessionLogKeepDays(7);
    }
    MainWindow w;
    // The sweep runs on a worker, oldest name first.
    EXPECT_TRUE(waitUntil([] { return !QFile::exists(pathOf("session_20260101_101010.log")); }));
    EXPECT_TRUE(QFile::exists(pathOf("session_20260102_101010.log")));

    // The user picks 3 days in another window, then a day passes.
    {
        Config cfg;
        cfg.setSessionLogKeepDays(3);
    }
    EXPECT_TRUE(waitUntil([&w] {
        for (auto *timer : w.findChildren<QTimer *>())
            if (timer->isActive() && timer->interval() == 24 * 60 * 60 * 1000)
                QMetaObject::invokeMethod(timer, "timeout");
        return !QFile::exists(pathOf("session_20260102_101010.log"));
    }));
}
