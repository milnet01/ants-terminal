// Session saves use per-process temp files and check writes — see spec.md.
// ANTS-5106. Source-scrape of src/sessionmanager.cpp.

#include "savedtabslock.h"
#include "secureio.h"

#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QString>
#include <QTemporaryDir>

#include <gtest/gtest.h>

#include <memory>
#include <thread>

namespace {

QString source(const char *rel = "sessionmanager.cpp") {
    QFile f(QFileInfo(QString::fromUtf8(__FILE__)).absolutePath()
            + QStringLiteral("/../../../src/") + QString::fromLatin1(rel));
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) return QString();
    return QString::fromUtf8(f.readAll());
}

QString body(const QString &src, const QString &signature) {
    const int start = src.indexOf(signature);
    if (start < 0) return QString();
    const int end = src.indexOf(QStringLiteral("\n}\n"), start);
    return end < 0 ? QString() : src.mid(start, end - start);
}

}  // namespace

// INV-1
TEST(SessionSaveGuards, TempNamesArePerProcess) {
    const QString s = source();
    ASSERT_FALSE(s.isEmpty());
    for (const char *sig : {"void SessionManager::saveSession(",
                            "void SessionManager::saveTabOrder("}) {
        const QString b = body(s, QString::fromLatin1(sig));
        ASSERT_FALSE(b.isEmpty()) << sig;
        EXPECT_TRUE(b.contains(QStringLiteral("QCoreApplication::applicationPid()")))
            << sig << " writes a temp name another running copy shares";
    }
}

// INV-2
TEST(SessionSaveGuards, TabOrderChecksItsWrite) {
    const QString tabOrder = body(source(), QStringLiteral("void SessionManager::saveTabOrder("));
    ASSERT_FALSE(tabOrder.isEmpty());
    EXPECT_TRUE(tabOrder.contains(QStringLiteral("writeFileAtomicOwnerOnly(")));
    const QString b = body(source("secureio.h"),
                           QStringLiteral("inline bool writeFileAtomicOwnerOnly("));
    ASSERT_FALSE(b.isEmpty());
    const int check = b.indexOf(QStringLiteral("file.write(data) != data.size() || !file.flush()"));
    const int rename = b.indexOf(QStringLiteral("std::rename("));
    ASSERT_GE(rename, 0);
    ASSERT_GE(check, 0) << "a short write is renamed over the tab order";
    EXPECT_LT(check, rename);
}

// INV-3
TEST(SessionSaveGuards, SweepMatchesPerProcessNames) {
    const QString s = source();
    EXPECT_TRUE(s.contains(QStringLiteral("\"tab_order.txt.*.tmp\"")));
    EXPECT_TRUE(s.contains(QStringLiteral("\"session_*.dat.*.tmp\"")));
}

// INV-4 (ANTS-6472) — a failed close keeps the previous file too. The stand-in
// flush closes the descriptor, so QFile's own close fails.
TEST(SessionSaveGuards, FailedCloseKeepsThePreviousFile) {
    QTemporaryDir tmp;
    const QString path = tmp.filePath(QStringLiteral("tab_order.txt"));
    const QString tmpPath = path + QStringLiteral(".tmp");
    ASSERT_TRUE(writeFileAtomicOwnerOnly(path, tmpPath, "old\n", "test",
                                         TempPerms::Refuse));
    g_fsyncTempForTest = [](int fd) { ::close(fd); return 0; };
    QString why;
    const bool ok = writeFileAtomicOwnerOnly(path, tmpPath, "new\n", "test",
                                             TempPerms::Refuse, &why);
    g_fsyncTempForTest = nullptr;
    EXPECT_FALSE(ok) << "a failed close must not be renamed into place";
    EXPECT_TRUE(why.contains(QStringLiteral("close of"))) << why.toStdString();
    QFile f(path);
    ASSERT_TRUE(f.open(QIODevice::ReadOnly));
    EXPECT_EQ(f.readAll(), QByteArray("old\n"));
    EXPECT_FALSE(QFile::exists(tmpPath)) << "the temp file must be removed";
}

// INV-4 (ANTS-6472) — a failed flush to disk keeps the previous file and
// removes the temp file.
TEST(SessionSaveGuards, FailedFsyncKeepsThePreviousFile) {
    QTemporaryDir tmp;
    const QString path = tmp.filePath(QStringLiteral("tab_order.txt"));
    const QString tmpPath = path + QStringLiteral(".tmp");
    ASSERT_TRUE(writeFileAtomicOwnerOnly(path, tmpPath, "old\n", "test",
                                         TempPerms::Refuse));
    g_fsyncTempForTest = [](int) { errno = EIO; return -1; };
    QString why;
    const bool ok = writeFileAtomicOwnerOnly(path, tmpPath, "new\n", "test",
                                             TempPerms::Refuse, &why);
    g_fsyncTempForTest = nullptr;
    EXPECT_FALSE(ok) << "a failed fsync must not be renamed into place";
    EXPECT_FALSE(why.isEmpty());
    QFile f(path);
    ASSERT_TRUE(f.open(QIODevice::ReadOnly));
    EXPECT_EQ(f.readAll(), QByteArray("old\n"));
    EXPECT_FALSE(QFile::exists(tmpPath)) << "the temp file must be removed";
}

// INV-5 (ANTS-8089)
TEST(SessionSaveGuards, Ants8089SecondCopyIsRefusedAtOnce) {
    QTemporaryDir tmp;
    const QString path = tmp.filePath(QStringLiteral("owner.lock"));
    auto first = std::make_unique<SavedTabsLock>(path);
    ASSERT_TRUE(first->held());

    QElapsedTimer t;
    t.start();
    EXPECT_FALSE(SavedTabsLock(path).held()) << "a second copy took the first one's tabs";
    EXPECT_LT(t.elapsed(), SavedTabsLock::kClosingWaitMs / 2) << "a second copy starts late";

    first.reset();
    EXPECT_TRUE(SavedTabsLock(path).held()) << "the next launch does not get the tabs back";
}

// INV-6 (ANTS-8089)
TEST(SessionSaveGuards, Ants8089RelaunchWaitsForAClosingCopy) {
    QTemporaryDir tmp;
    const QString path = tmp.filePath(QStringLiteral("owner.lock"));
    auto closing = std::make_unique<SavedTabsLock>(path);
    closing->markClosing();
    std::thread save([&closing] {
        QThread::msleep(300);
        closing.reset();
    });
    const SavedTabsLock relaunched(path);
    save.join();
    EXPECT_TRUE(relaunched.held()) << "a quick relaunch opens without the saved tabs";

    // The mark does not outlive the copy that left it.
    QElapsedTimer t;
    t.start();
    EXPECT_FALSE(SavedTabsLock(path).held());
    EXPECT_LT(t.elapsed(), SavedTabsLock::kClosingWaitMs / 2);
}

// INV-6 (ANTS-8089) — a copy stuck while closing does not block the next for ever.
TEST(SessionSaveGuards, Ants8089WaitForAClosingCopyEnds) {
    QTemporaryDir tmp;
    const QString path = tmp.filePath(QStringLiteral("owner.lock"));
    SavedTabsLock stuck(path);
    stuck.markClosing();
    EXPECT_FALSE(SavedTabsLock(path, 100).held());
}

// INV-7 (ANTS-8089)
TEST(SessionSaveGuards, Ants8089OnlyTheOwnerTouchesSavedTabs) {
    struct Site { const char *file, *function, *guard, *touches; };
    for (const Site &site : {
             Site{"mainwindow_sessions.cpp", "void MainWindow::saveAllSessions(",
                  "if (!SessionManager::ownsSavedTabs()) return;", "saveSession"},
             Site{"mainwindow_sessions.cpp", "void MainWindow::saveTabOrderOnly(",
                  "if (!SessionManager::ownsSavedTabs()) return;", "saveProcessTabOrder("},
             Site{"mainwindow_sessions.cpp", "void MainWindow::restoreSessions(",
                  "if (!SessionManager::ownsSavedTabs()) {", "loadTabOrder("},
             Site{"mainwindow_tabcolors.cpp", "void MainWindow::saveTabColorSequence(",
                  "if (!SessionManager::ownsSavedTabs()) return;", "setTabColorSequence("}}) {
        const QString b = body(source(site.file), QString::fromLatin1(site.function));
        ASSERT_FALSE(b.isEmpty()) << site.function;
        const int guard = b.indexOf(QLatin1String(site.guard));
        const int touches = b.indexOf(QLatin1String(site.touches));
        ASSERT_GE(touches, 0) << site.function;
        ASSERT_GE(guard, 0) << site.function << " does not ask who owns the saved tabs";
        EXPECT_LT(guard, touches) << site.function;
    }
    // Every clean-up of old files asks first.
    const QString window = source("mainwindow.cpp");
    const QString cleanup = QStringLiteral("SessionManager::cleanupOldSessions(");
    ASSERT_GE(window.count(cleanup), 1);
    EXPECT_EQ(window.count(cleanup),
              window.count(QStringLiteral("if (SessionManager::ownsSavedTabs()) ") + cleanup));
}

// INV-8 (ANTS-8089)
TEST(SessionSaveGuards, Ants8089AClosingCopyMarksBeforeItSaves) {
    for (const auto &[file, function] : {
             std::pair{"mainwindow.cpp", "void MainWindow::closeEvent("},
             std::pair{"mainwindow_sessions.cpp", "void MainWindow::saveSessionsForShutdown("}}) {
        const QString b = body(source(file), QString::fromLatin1(function));
        const int mark = b.indexOf(QStringLiteral("SessionManager::markSavedTabsClosing()"));
        ASSERT_GE(mark, 0) << function;
        EXPECT_LT(mark, b.indexOf(QStringLiteral("saveAllSessions("))) << function;
    }
    EXPECT_TRUE(source("main.cpp").contains(QStringLiteral("SessionManager::releaseSavedTabs")));
}
