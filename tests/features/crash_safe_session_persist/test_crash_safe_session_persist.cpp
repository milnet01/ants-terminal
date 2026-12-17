// Feature-conformance test for ANTS-1159 — crash-safe session
// persistence wiring. Pure source-grep (no link).
//
// INV labels qualified ANTS-1159-INV-N. See spec.md.

#include "../../_support/expect.h"
#include "../../_support/srcgrep.h"

#include <fstream>
#include <sstream>
#include <string>
#include <gtest/gtest.h>
#include "sessionmanager.h"
#include <QFile>
#include <QTemporaryDir>
#include <sys/stat.h>
#include <unistd.h>

#ifndef SRC_MAINWINDOW_H_PATH
#  error "SRC_MAINWINDOW_H_PATH must be defined by the bundle's compile defs"
#endif
#ifndef ANTS_MAINWINDOW_SOURCES
#  error "ANTS_MAINWINDOW_SOURCES must be defined by the bundle's compile defs"
#endif

ANTS_TEST_SCOPE();

namespace {

std::string readFile(const char *path) {
    std::ifstream f(path);
    if (!f) return {};
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

bool contains(const std::string &hay, const std::string &needle) {
    return hay.find(needle) != std::string::npos;
}

// ANTS-1468 — delegate to the shared string/comment-aware extractor;
// prepend the signature so the returned span matches the original
// (signature line through the matching closing brace).
std::string extractBody(const std::string &source, const std::string &sig) {
    const std::string body = ants_test::slurpFunctionBody(source, sig);
    if (body.empty()) return {};
    const auto sigPos = source.find(sig);
    return source.substr(sigPos, source.find('{', sigPos) - sigPos) + body;
}

TEST(CrashSafeSessionPersist, Inv1_timerMemberDeclaredAndInitialised) {
    expect_reset();
    const std::string h  = readFile(SRC_MAINWINDOW_H_PATH);
    const std::string cp = ants_test::slurpMainWindow();
    ASSERT_FALSE(h.empty())  << "ANTS-1159-INV-1: read mainwindow.h ("  << SRC_MAINWINDOW_H_PATH  << ")";
    ASSERT_FALSE(cp.empty()) << "ANTS-1159-INV-1: read mainwindow.cpp (" << "the MainWindow sources" << ")";

    expect(contains(h, "m_sessionSaveTimer"),
           "ANTS-1159-INV-1: m_sessionSaveTimer declared in mainwindow.h");
    // 30000 ms must appear near the timer setup. Looser grep:
    // either "setInterval(30000)" or "->start(30000)" or "m_sessionSaveTimer"
    // co-located with the literal somewhere in mainwindow.cpp.
    const bool hasInterval =
        contains(cp, "30000")
        && (contains(cp, "m_sessionSaveTimer") || contains(cp, "sessionSaveTimer"));
    expect(hasInterval,
           "ANTS-1159-INV-1: mainwindow.cpp configures m_sessionSaveTimer with 30000 ms");
    EXPECT_EQ(0, expect_failures()) << "Inv1_timerMemberDeclaredAndInitialised failed";
}

TEST(CrashSafeSessionPersist, Inv2_timerConnectedToSaveAllSessions) {
    expect_reset();
    const std::string cp = ants_test::slurpMainWindow();
    ASSERT_FALSE(cp.empty()) << "ANTS-1159-INV-2: read mainwindow.cpp (" << "the MainWindow sources" << ")";

    // connect(m_sessionSaveTimer, &QTimer::timeout, this, &MainWindow::saveAllSessions)
    // — accept either lambda or pmf form. Look for "m_sessionSaveTimer" near
    // "saveAllSessions" within ~200 chars.
    const auto stPos = cp.find("m_sessionSaveTimer");
    bool wired = false;
    if (stPos != std::string::npos) {
        // Walk the file from each occurrence of m_sessionSaveTimer; if any
        // occurrence sits in a connect() that mentions saveAllSessions
        // within 200 chars on either side, the wiring is present.
        std::size_t i = 0;
        while ((i = cp.find("m_sessionSaveTimer", i)) != std::string::npos) {
            const std::size_t lo = i > 200 ? i - 200 : 0;
            const std::string near = cp.substr(lo, 400);
            if (contains(near, "saveAllSessions") && contains(near, "connect(")) {
                wired = true;
                break;
            }
            i += 1;
        }
    }
    expect(wired,
           "ANTS-1159-INV-2: m_sessionSaveTimer::timeout connected to saveAllSessions");
    EXPECT_EQ(0, expect_failures()) << "Inv2_timerConnectedToSaveAllSessions failed";
}

TEST(CrashSafeSessionPersist, Inv3_saveTabOrderOnlyDeclaredAndDefined) {
    expect_reset();
    const std::string h  = readFile(SRC_MAINWINDOW_H_PATH);
    const std::string cp = ants_test::slurpMainWindow();
    ASSERT_FALSE(h.empty())  << "ANTS-1159-INV-3: read mainwindow.h";
    ASSERT_FALSE(cp.empty()) << "ANTS-1159-INV-3: read mainwindow.cpp";

    expect(contains(h, "saveTabOrderOnly"),
           "ANTS-1159-INV-3: saveTabOrderOnly declared in mainwindow.h");
    expect(contains(cp, "MainWindow::saveTabOrderOnly")
            || contains(cp, "saveTabOrderOnly("),
           "ANTS-1159-INV-3: saveTabOrderOnly defined in mainwindow.cpp");
    EXPECT_EQ(0, expect_failures()) << "Inv3_saveTabOrderOnlyDeclaredAndDefined failed";
}

TEST(CrashSafeSessionPersist, Inv4_calledFromNewTab) {
    expect_reset();
    const std::string cp = ants_test::slurpMainWindow();
    ASSERT_FALSE(cp.empty()) << "ANTS-1159-INV-4: read mainwindow.cpp";

    const std::string body = extractBody(cp, "TerminalWidget *MainWindow::openShellTab(");
    expect(!body.empty(), "ANTS-1159-INV-4: openShellTab body extracted");
    const size_t added = body.find("addShellTab(");
    const size_t saved = body.find("saveTabOrderOnly");
    expect(added != std::string::npos && saved != std::string::npos && added < saved,
           "ANTS-1159-INV-4: openShellTab calls saveTabOrderOnly after adding the tab");
    // Both ways a user or a script opens a tab go through it (ANTS-6172:
    // newTabForRemote had its own copy, which never saved the order).
    expect(contains(extractBody(cp, "void MainWindow::newTab()"), "openShellTab("),
           "ANTS-1159-INV-4: newTab opens its tab through openShellTab");
    expect(contains(extractBody(cp, "int MainWindow::newTabForRemote("), "openShellTab("),
           "ANTS-1159-INV-4: newTabForRemote opens its tab through openShellTab");
    EXPECT_EQ(0, expect_failures()) << "Inv4_calledFromNewTab failed";
}

TEST(CrashSafeSessionPersist, Inv5_calledFromPerformTabClose) {
    expect_reset();
    const std::string cp = ants_test::slurpMainWindow();
    ASSERT_FALSE(cp.empty()) << "ANTS-1159-INV-5: read mainwindow.cpp";

    const std::string body = extractBody(cp, "void MainWindow::performTabClose");
    expect(!body.empty(), "ANTS-1159-INV-5: performTabClose body extracted");
    expect(contains(body, "saveTabOrderOnly"),
           "ANTS-1159-INV-5: performTabClose calls saveTabOrderOnly");
    EXPECT_EQ(0, expect_failures()) << "Inv5_calledFromPerformTabClose failed";
}

TEST(CrashSafeSessionPersist, Inv6_connectedToTabMoved) {
    expect_reset();
    const std::string cp = ants_test::slurpMainWindow();
    ASSERT_FALSE(cp.empty()) << "ANTS-1159-INV-6: read mainwindow.cpp";

    // Look for a connect() mentioning tabMoved AND saveTabOrderOnly within
    // 300 chars.
    const auto tmPos = cp.find("tabMoved");
    bool wired = false;
    if (tmPos != std::string::npos) {
        std::size_t i = 0;
        while ((i = cp.find("tabMoved", i)) != std::string::npos) {
            const std::size_t lo = i > 300 ? i - 300 : 0;
            const std::string near = cp.substr(lo, 600);
            if (contains(near, "saveTabOrderOnly") && contains(near, "connect(")) {
                wired = true;
                break;
            }
            i += 1;
        }
    }
    expect(wired,
           "ANTS-1159-INV-6: tabMoved signal connected to saveTabOrderOnly");
    EXPECT_EQ(0, expect_failures()) << "Inv6_connectedToTabMoved failed";
}

TEST(CrashSafeSessionPersist, Inv7_closeEventStopsTimer) {
    expect_reset();
    const std::string cp = ants_test::slurpMainWindow();
    ASSERT_FALSE(cp.empty()) << "ANTS-1159-INV-7: read mainwindow.cpp";

    const std::string body = extractBody(cp, "void MainWindow::closeEvent");
    expect(!body.empty(), "ANTS-1159-INV-7: closeEvent body extracted");

    // The body must call ->stop() on m_sessionSaveTimer BEFORE saveAllSessions().
    const auto stopPos = body.find("m_sessionSaveTimer");
    const auto savePos = body.find("saveAllSessions");
    bool stopFirst = false;
    if (stopPos != std::string::npos && savePos != std::string::npos) {
        // Look for ->stop() near the m_sessionSaveTimer mention.
        const std::size_t windowStart = stopPos;
        const std::size_t windowEnd = std::min(stopPos + 80, body.size());
        const std::string near = body.substr(windowStart, windowEnd - windowStart);
        if (contains(near, "stop") && stopPos < savePos) stopFirst = true;
    }
    expect(stopFirst,
           "ANTS-1159-INV-7: closeEvent stops m_sessionSaveTimer before saveAllSessions");
    EXPECT_EQ(0, expect_failures()) << "Inv7_closeEventStopsTimer failed";
}

TEST(CrashSafeSessionPersist, Inv8_closeEventStillSaves) {
    expect_reset();
    const std::string cp = ants_test::slurpMainWindow();
    ASSERT_FALSE(cp.empty()) << "ANTS-1159-INV-8: read mainwindow.cpp";

    const std::string body = extractBody(cp, "void MainWindow::closeEvent");
    expect(contains(body, "saveAllSessions"),
           "ANTS-1159-INV-8: closeEvent still calls saveAllSessions (no regression)");
    EXPECT_EQ(0, expect_failures()) << "Inv8_closeEventStillSaves failed";
}

TEST(CrashSafeSessionPersist, Inv9_saveTabOrderOnlyShortCircuitGuards) {
    expect_reset();
    const std::string cp = ants_test::slurpMainWindow();
    ASSERT_FALSE(cp.empty()) << "ANTS-1159-INV-9: read mainwindow.cpp";

    const std::string body = extractBody(cp, "void MainWindow::saveTabOrderOnly");
    expect(!body.empty(), "ANTS-1159-INV-9: saveTabOrderOnly body extracted");

    // Both guards must appear: sessionPersistence() check AND
    // m_uptimeTimer.elapsed() < 5000 check.
    expect(contains(body, "sessionPersistence"),
           "ANTS-1159-INV-9: saveTabOrderOnly guards on sessionPersistence()");
    expect(contains(body, "m_uptimeTimer") && contains(body, "5000"),
           "ANTS-1159-INV-9: saveTabOrderOnly guards on 5 s uptime floor");
    EXPECT_EQ(0, expect_failures()) << "Inv9_saveTabOrderOnlyShortCircuitGuards failed";
}

// Restore deleted each tab's .dat once its shell started, and the next
// save was up to 30 s away. A reboot in that window lost every tab
// (reported 2026-10-12).
TEST(CrashSafeSessionPersist, Inv10_restoreRemovesNoSessionFile) {
    expect_reset();
    const std::string cp = ants_test::slurpMainWindow();
    ASSERT_FALSE(cp.empty()) << "ANTS-1159-INV-10: read mainwindow sources";

    const std::string body = extractBody(cp, "void MainWindow::restoreSessions");
    expect(!body.empty(), "ANTS-1159-INV-10: restoreSessions body extracted");
    // ANTS-5225 — a restored tab's history loads in wakeRestoredTab.
    const std::string wake = extractBody(cp, "void MainWindow::wakeRestoredTab");
    expect(contains(wake, "SessionManager::loadSession"),
           "ANTS-1159-INV-10: the extracted wake body is the restore path");
    expect(!contains(body, "removeSession"),
           "ANTS-1159-INV-10: restoreSessions deletes a saved tab before it is re-saved");
    expect(!contains(wake, "removeSession"),
           "ANTS-1159-INV-10: wakeRestoredTab deletes a saved tab before it is re-saved");
    EXPECT_EQ(0, expect_failures()) << "Inv10_restoreRemovesNoSessionFile failed";
}

// A tab_order.txt naming only lost tabs fell back to every stray file and
// reopened a tab closed weeks before (reported 2026-10-12, ANTS-5654).
TEST(CrashSafeSessionPersist, Inv11_strayFilesOnlyWithoutATabOrder) {
    expect_reset();
    const std::string cp = ants_test::slurpMainWindow();
    ASSERT_FALSE(cp.empty()) << "ANTS-1159-INV-11: read mainwindow sources";

    const std::string body = extractBody(cp, "void MainWindow::restoreSessions");
    const size_t guard = body.find("!SessionManager::hasTabOrder()");
    const size_t fallback = body.find("SessionManager::savedSessions()");
    expect(guard != std::string::npos,
           "ANTS-1159-INV-11: restoreSessions checks hasTabOrder() before the fallback");
    expect(fallback != std::string::npos && guard < fallback,
           "ANTS-1159-INV-11: the savedSessions() fallback sits behind that check");
    EXPECT_EQ(0, expect_failures()) << "Inv11_strayFilesOnlyWithoutATabOrder failed";
}

TEST(CrashSafeSessionPersist, Inv12_closingATabRemovesItsFile) {
    expect_reset();
    const std::string cp = ants_test::slurpMainWindow();
    ASSERT_FALSE(cp.empty()) << "ANTS-1159-INV-12: read mainwindow sources";

    const std::string body = extractBody(cp, "void MainWindow::performTabClose");
    expect(!body.empty(), "ANTS-1159-INV-12: performTabClose body extracted");
    expect(contains(body, "SessionManager::removeSession("),
           "ANTS-1159-INV-12: performTabClose removes the tab's session file");
    EXPECT_EQ(0, expect_failures()) << "Inv12_closingATabRemovesItsFile failed";
}

// A reboot ended the process by SIGTERM, which skipped closeEvent's save
// (ANTS-5655).
TEST(CrashSafeSessionPersist, Inv13_sigtermSavesEveryWindow) {
    expect_reset();
    const std::string main = readFile(SRC_MAIN_CPP_PATH);
    ASSERT_FALSE(main.empty()) << "ANTS-1159-INV-13: read src/main.cpp";
    expect(contains(main, "sigaction(SIGTERM"),
           "ANTS-1159-INV-13: main installs a SIGTERM handler");
    // ANTS-7308 — Ctrl+C in the launching terminal saves too, as in ants-mcpd.
    expect(contains(main, "sigaction(SIGINT"),
           "ANTS-7308: main installs the same handler for SIGINT");
    const size_t others = main.find("other->saveSessionsForShutdown()");
    const size_t first = main.find("window.saveSessionsForShutdown()");
    const size_t quit = main.find("QCoreApplication::quit()", first);
    expect(others != std::string::npos && first != std::string::npos && others < first,
           "ANTS-1159-INV-13: other windows save first, the first window last");
    expect(first != std::string::npos && quit != std::string::npos,
           "ANTS-1159-INV-13: the handler quits after saving");

    const std::string cp = ants_test::slurpMainWindow();
    const std::string body = extractBody(cp, "void MainWindow::saveSessionsForShutdown");
    expect(contains(body, "saveAllSessions(/*force=*/true)"),
           "ANTS-1159-INV-13: saveSessionsForShutdown forces saveAllSessions");
    EXPECT_EQ(0, expect_failures()) << "Inv13_sigtermSavesEveryWindow failed";
}

}  // namespace


// ANTS-1159-INV-14 (ANTS-7962) — an unchanged order is not rewritten; a
// changed order, or a missing file, is. A hard link taken after the first
// save keeps that inode: a rewrite renames a new file over the path.
TEST(CrashSafeSessionPersist, Ants7962UnchangedTabOrderIsNotRewritten) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QByteArray oldData = qgetenv("XDG_DATA_HOME");
    qputenv("XDG_DATA_HOME", tmp.path().toUtf8());
    const QString path = SessionManager::sessionDir() + QStringLiteral("/tab_order.txt");
    ASSERT_TRUE(path.startsWith(tmp.path())) << path.toStdString();
    const QString link = tmp.path() + QStringLiteral("/first");
    auto inodeOf = [](const QString &p) {
        struct stat st {};
        return ::stat(QFile::encodeName(p).constData(), &st) == 0 ? st.st_ino : ino_t(0);
    };

    SessionManager::saveTabOrder({QStringLiteral("a"), QStringLiteral("b")}, 1);
    ASSERT_EQ(::link(QFile::encodeName(path).constData(), QFile::encodeName(link).constData()), 0);
    SessionManager::saveTabOrder({QStringLiteral("a"), QStringLiteral("b")}, 1);
    EXPECT_EQ(inodeOf(path), inodeOf(link)) << "an unchanged tab order was rewritten";

    SessionManager::saveTabOrder({QStringLiteral("b"), QStringLiteral("a")}, 1);
    EXPECT_NE(inodeOf(path), inodeOf(link)) << "a changed tab order was not written";
    QFile changed(path);
    ASSERT_TRUE(changed.open(QIODevice::ReadOnly));
    EXPECT_EQ(changed.readAll(), QByteArray("active:1\nb\na\n"));
    changed.close();

    ASSERT_TRUE(QFile::remove(path));
    SessionManager::saveTabOrder({QStringLiteral("b"), QStringLiteral("a")}, 1);
    EXPECT_TRUE(QFile::exists(path)) << "a missing tab order was not rewritten";

    if (oldData.isNull()) qunsetenv("XDG_DATA_HOME");
    else qputenv("XDG_DATA_HOME", oldData);
}
