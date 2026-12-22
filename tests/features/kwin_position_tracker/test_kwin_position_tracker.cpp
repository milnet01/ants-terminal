// Feature-conformance test for tests/features/kwin_position_tracker/spec.md.
//
// Locks ANTS-1045 — XcbPositionTracker → KWinPositionTracker rename,
// KWin-presence env-var guard, and QScopeGuard cleanup of the temp
// script file. INV-1 through INV-6 (and the b/c sub-INVs).
//
// Exit 0 = all invariants hold.

#include "kwinpositiontracker.h"

#include "../../_support/xdg_guard.h"

#include <QApplication>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <QWidget>

#include <cstdio>
#include <cstdlib>
#include <regex>
#include <sstream>
#include <string>
#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"

namespace {


bool contains(const std::string &hay, const std::string &needle) {
    return hay.find(needle) != std::string::npos;
}

void fail(const char *label, const char *why) {
    ADD_FAILURE_AT(__FILE__, __LINE__) << "[" << label << "] " << why;
}

// INV-1 carve-out: lines starting with `//` or ` *` may mention the
// old name (rename-history comment). Returns true if the line is a
// comment line.
bool isCommentLine(const std::string &line) {
    size_t i = 0;
    while (i < line.size() && (line[i] == ' ' || line[i] == '\t')) ++i;
    if (i + 1 >= line.size()) return false;
    if (line[i] == '/' && line[i + 1] == '/') return true;
    if (line[i] == '*') return true;
    return false;
}

QStringList tempEntriesByGlob(const QString &glob) {
    return QDir(QDir::tempPath()).entryList(QStringList{glob},
                                            QDir::Files | QDir::NoDotAndDotDot);
}

}  // namespace

TEST(KwinPositionTracker, Main) {
    // ANTS-2062 — guard the env vars this TEST mutates (TMPDIR set below;
    // KDE_FULL_SESSION / XDG_CURRENT_DESKTOP unset+set further down) so
    // none leak into sibling tests in this gtest bundle. (PATH already has
    // its own balanced save/restore around the no-kwin probe.)
    ants_test::XdgGuard xdg;
    xdg.guardEnv("KDE_FULL_SESSION");
    xdg.guardEnv("XDG_CURRENT_DESKTOP");

    // ANTS-1434: isolate the kwin_pos_ants_* temp-file scans (INV-4b /
    // INV-5c) from cross-test contamination under full-parallel `ctest
    // -L features`. Point TMPDIR at a private dir so both the tracker's
    // QTemporaryFile writes and the glob below resolve to it
    // (QDir::tempPath() reads TMPDIR live on Unix). Without this, a
    // concurrent test or a leftover file from a prior/killed run can
    // inflate the absolute count and trip the failure-path assertion.
    QTemporaryDir tmpIsolation;
    ASSERT_TRUE(tmpIsolation.isValid())
        << "could not create a private TMPDIR for isolation";
    xdg.setEnv("TMPDIR", tmpIsolation.path().toUtf8());

    const std::string headerPath = KWINPOS_H;
    const std::string sourcePath = KWINPOS_CPP;
    const std::string mainwinH   = MAINWINDOW_H;
    const std::string cmakeLists = CMAKELISTS_TXT;

    const std::string header = ants_test::slurpFile(headerPath.c_str());
    const std::string source = ants_test::slurpFile(sourcePath.c_str());
    const std::string mwH    = ants_test::slurpFile(mainwinH.c_str());
    const std::string mwCpp  = ants_test::slurpMainWindow();
    const std::string cmake  = ants_test::slurpFile(cmakeLists.c_str());
    if (header.empty() || source.empty() || mwH.empty() ||
        mwCpp.empty() || cmake.empty())
        fail("INV-1", "one of the source files not readable");

    // INV-1: class renamed.
    if (!contains(header, "class KWinPositionTracker"))
        fail("INV-1", "KWinPositionTracker class declaration missing");

    // INV-2: file renamed (header path itself proves the new name lives;
    // the old paths must NOT exist).
    {
        const std::string oldHdr = std::string(SRC_DIR) + "/xcbpositiontracker.h";
        const std::string oldCpp = std::string(SRC_DIR) + "/xcbpositiontracker.cpp";
        if (QFileInfo::exists(QString::fromStdString(oldHdr)))
            fail("INV-2", "old src/xcbpositiontracker.h still exists");
        if (QFileInfo::exists(QString::fromStdString(oldCpp)))
            fail("INV-2", "old src/xcbpositiontracker.cpp still exists");
        if (!QFileInfo::exists(QString::fromStdString(headerPath)) ||
            !QFileInfo::exists(QString::fromStdString(sourcePath)))
            fail("INV-2", "new kwinpositiontracker files missing");
    }

    // INV-3: no `XcbPositionTracker` references outside comments
    // anywhere in src/, CMakeLists, packaging.
    auto scanForOldName = [&](const std::string &where,
                              const std::string &body) -> int {
        std::stringstream ss(body);
        std::string line;
        int hits = 0;
        while (std::getline(ss, line)) {
            if (!contains(line, "XcbPositionTracker")) continue;
            if (isCommentLine(line)) continue;
            std::fprintf(stderr,
                "[INV-3] FAIL: non-comment XcbPositionTracker reference in %s: %s\n",
                where.c_str(), line.c_str());
            ++hits;
        }
        return hits;
    };
    int leakHits = 0;
    leakHits += scanForOldName("kwinpositiontracker.h", header);
    leakHits += scanForOldName("kwinpositiontracker.cpp", source);
    leakHits += scanForOldName("mainwindow.h", mwH);
    leakHits += scanForOldName("mainwindow.cpp", mwCpp);
    leakHits += scanForOldName("CMakeLists.txt", cmake);
    // The rest of src/, and packaging/ apart from the release notes, which
    // record the rename.
    for (const char *root : {SRC_DIR, SRC_DIR "/../packaging"}) {
        QDirIterator it(QString::fromUtf8(root), QDir::Files,
                        QDirIterator::Subdirectories);
        while (it.hasNext()) {
            const QString path = it.next();
            if (path.endsWith(QStringLiteral("/changelog")) ||
                path.endsWith(QStringLiteral(".metainfo.xml")))
                continue;
            leakHits += scanForOldName(path.toStdString(),
                ants_test::slurpFile(path.toStdString()));
        }
    }
    if (leakHits > 0)
        fail("INV-3", "the old class name is still used");

    // INV-4: KWin-presence guard. ANTS-1142 (0.7.69) lifted the
    // KDE_FULL_SESSION / XDG_CURRENT_DESKTOP env-var checks out
    // of setPosition() and into the `kwinPresent()` free function
    // in kwinpositiontracker.h. The test verifies (a) the env-var
    // literals live in the header, and (b) runKWinScript() calls
    // kwinPresent() before any QTemporaryFile is constructed.
    if (!contains(header, "KDE_FULL_SESSION"))
        fail("INV-4",
            "KDE_FULL_SESSION env-var check missing in kwinpositiontracker.h");
    if (!contains(header, "XDG_CURRENT_DESKTOP"))
        fail("INV-4",
            "XDG_CURRENT_DESKTOP env-var check missing in kwinpositiontracker.h");
    if (!contains(header, "inline bool kwinPresent"))
        fail("INV-4",
            "kwinPresent() helper missing in kwinpositiontracker.h "
            "(ANTS-1142 lift)");
    // Scope ordering checks to runKWinScript's body, the one chain
    // setPosition() and MainWindow both use.
    const std::string fnBody = ants_test::slurpFunctionBody(
        ants_test::stripComments(source), "void runKWinScript(");
    if (fnBody.empty())
        fail("INV-4", "runKWinScript() definition not found");
    {
        const size_t firstGuard = fnBody.find("kwinPresent(");
        const std::regex tempCtor(R"(QTemporaryFile\s+\w+\()");
        std::smatch tempMatch;
        if (firstGuard == std::string::npos)
            fail("INV-4",
                "kwinPresent() not invoked in runKWinScript() — guard missing");
        if (!std::regex_search(fnBody, tempMatch, tempCtor))
            fail("INV-4",
                "no QTemporaryFile constructor call in runKWinScript()");
        const size_t firstTempCtor = static_cast<size_t>(tempMatch.position(0));
        if (firstGuard >= firstTempCtor)
            fail("INV-4",
                "kwinPresent() must appear before QTemporaryFile ctor (guard placement)");
    }

    // INV-4b: behavioural drive of the bail. With both env vars
    // unset, setPosition() must NOT write a kwin_pos_ants_* file.
    {
        unsetenv("KDE_FULL_SESSION");
        unsetenv("XDG_CURRENT_DESKTOP");
        const QStringList before = tempEntriesByGlob(
            QStringLiteral("kwin_pos_ants_*"));
        QWidget dummy;
        KWinPositionTracker tracker(&dummy);
        tracker.setPosition(0, 0);
        const QStringList after = tempEntriesByGlob(
            QStringLiteral("kwin_pos_ants_*"));
        if (after != before)
            fail("INV-4b",
                "setPosition() wrote a temp file despite both env vars unset");
    }

    // INV-5: the guard removes the file, and is dismissed in the same function.
    if (!std::regex_search(fnBody, std::regex(
            R"(qScopeGuard\s*\(\s*\[[^\]]*\]\s*\{[^}]*QFile::remove\s*\()")))
        fail("INV-5", "the qScopeGuard body does not call QFile::remove");
    if (!contains(fnBody, "cleanup.dismiss();"))
        fail("INV-5", "dismiss() not called in runKWinScript()");

    // INV-5b: qScopeGuard *call* line < first QTemporaryFile
    // *constructor* line (both scoped to the function body and
    // matched as expressions so comments don't false-match).
    {
        const std::regex guardCall(R"(qScopeGuard\s*\()");
        const std::regex tempCtor(R"(QTemporaryFile\s+\w+\()");
        std::smatch g, t;
        if (!std::regex_search(fnBody, g, guardCall))
            fail("INV-5b", "qScopeGuard call not found in runKWinScript()");
        if (!std::regex_search(fnBody, t, tempCtor))
            fail("INV-5b",
                "QTemporaryFile constructor not found in runKWinScript()");
        if (static_cast<size_t>(g.position(0)) >=
            static_cast<size_t>(t.position(0)))
            fail("INV-5b",
                "qScopeGuard must precede QTemporaryFile constructor (ordering)");
    }

    // INV-6: TOCTOU fix preserved + no hardcoded path regression.
    if (!contains(source, "QTemporaryFile"))
        fail("INV-6", "QTemporaryFile call removed (TOCTOU regression)");
    if (!contains(source, "setAutoRemove(false)"))
        fail("INV-6",
            "setAutoRemove(false) call removed (cleanup contract regression)");
    // Negative literal-path check across src/.
    {
        QDir srcDir(SRC_DIR);
        const QStringList entries =
            srcDir.entryList(QStringList{QStringLiteral("*.cpp"),
                                         QStringLiteral("*.h")},
                             QDir::Files, QDir::NoSort);
        for (const QString &name : entries) {
            const std::string body = ants_test::slurpFile(
                (std::string(SRC_DIR) + "/" + name.toStdString()).c_str());
            if (contains(body, "/tmp/kwin_pos_ants")) {
                ADD_FAILURE() << "[INV-6] hardcoded /tmp/kwin_pos_ants path in "
                              << name.toStdString();
            }
        }
    }

    // INV-5c (behavioural cleanup on failure): set KWin gate to
    // "true" but break dbus-send by overriding PATH to an empty
    // dir. The temp file should be cleaned up after the QProcess
    // settles.
    {
        setenv("KDE_FULL_SESSION", "true", 1);
        const QByteArray savedPath = qgetenv("PATH");
        setenv("PATH", "", 1);
        const QStringList before = tempEntriesByGlob(
            QStringLiteral("kwin_pos_ants_*"));
        QWidget dummy;
        KWinPositionTracker tracker(&dummy);
        tracker.setPosition(7, 7);
        // Pump events so the QProcess errorOccurred / finished lambdas
        // fire and remove the temp file. ANTS-1434: poll-until-clean
        // (early break the instant the count returns to baseline)
        // rather than a fixed 500 ms spin — the async cleanup can lag
        // past 500 ms when the CPU is saturated by the full-parallel
        // suite, which is what produced the flake. ~5 s ceiling.
        QStringList after = tempEntriesByGlob(
            QStringLiteral("kwin_pos_ants_*"));
        for (int i = 0; i < 500 && after.size() > before.size(); ++i) {
            QCoreApplication::processEvents(
                QEventLoop::AllEvents, 10);
            after = tempEntriesByGlob(
                QStringLiteral("kwin_pos_ants_*"));
        }
        // Restore PATH for any post-test work.
        setenv("PATH", savedPath.constData(), 1);
        if (after.size() > before.size())
            ADD_FAILURE() << "[INV-5c] " << (after.size() - before.size())
                          << " new temp files left behind on failure path";
    }

    // Positive control for INV-4b and INV-5c: with the gate open a script file
    // is written, and a failing dbus-send still sees it go. The stand-in
    // records that the file it was handed existed.
    {
        QTemporaryDir bin;
        ASSERT_TRUE(bin.isValid());
        const QString marker = bin.path() + QStringLiteral("/saw-script");
        QFile fake(bin.path() + QStringLiteral("/dbus-send"));
        ASSERT_TRUE(fake.open(QIODevice::WriteOnly));
        fake.write("#!/bin/sh\n"
                   "for a; do case \"$a\" in string:*kwin_pos_ants_*.js)\n"
                   "  [ -f \"${a#string:}\" ] && echo yes > '" +
                   marker.toLocal8Bit() + "';;\n"
                   "esac; done\nexit 1\n");
        fake.close();
        ASSERT_TRUE(fake.setPermissions(QFile::ReadOwner | QFile::WriteOwner |
                                        QFile::ExeOwner));

        setenv("KDE_FULL_SESSION", "true", 1);
        EXPECT_TRUE(kwinPresent()) << "[INV-4] the gate stays shut under KDE";
        const QByteArray savedPath = qgetenv("PATH");
        setenv("PATH", bin.path().toLocal8Bit().constData(), 1);
        QWidget dummy;
        KWinPositionTracker tracker(&dummy);
        tracker.setPosition(7, 7);
        const auto pending = [&] {
            return !QFileInfo::exists(marker) ||
                   !tempEntriesByGlob(QStringLiteral("kwin_pos_ants_*")).isEmpty();
        };
        for (int i = 0; i < 500 && pending(); ++i)
            QCoreApplication::processEvents(QEventLoop::AllEvents |
                                            QEventLoop::WaitForMoreEvents, 10);
        setenv("PATH", savedPath.constData(), 1);
        EXPECT_TRUE(QFileInfo::exists(marker))
            << "[INV-5c] setPosition() wrote no script file for dbus-send";
        EXPECT_TRUE(tempEntriesByGlob(QStringLiteral("kwin_pos_ants_*")).isEmpty())
            << "[INV-5c] the script file outlived a failed dbus-send";
    }

    std::fprintf(stderr, "OK — KWinPositionTracker INVs hold.\n");
    return;
}

// ANTS-7453 — both scripts share one window lookup.
TEST(KwinPositionTracker, ScriptsShareOneWindowLookup) {
    const QString lookup = QStringLiteral("workspace.windowList()");
    const QString move = kwinMoveScript(42, 10, 20);
    const QString center = kwinCenterScript(42);
    EXPECT_EQ(move.count(lookup), 1);
    EXPECT_EQ(center.count(lookup), 1);
    EXPECT_TRUE(move.contains(QStringLiteral("c.pid === 42")));
    EXPECT_TRUE(center.contains(QStringLiteral("c.pid === 42")));
    EXPECT_TRUE(move.contains(QStringLiteral("x: 10,")));
    EXPECT_TRUE(move.contains(QStringLiteral("y: 20,")));
    EXPECT_TRUE(center.contains(QStringLiteral("workspace.clientArea(")));
    EXPECT_FALSE(move.contains(QStringLiteral("%")));
    EXPECT_FALSE(center.contains(QStringLiteral("%")));
}

// INV-7 (ANTS-6625) — two runs with one tag register under different names,
// so one run's unloadScript cannot drop the other's script mid-flight.
TEST(KwinPositionTracker, ScriptNameIsUniquePerCall) {
    const QString first = kwinScriptName(QStringLiteral("center"));
    const QString second = kwinScriptName(QStringLiteral("center"));
    EXPECT_NE(first, second) << "two runs with one tag share a KWin script name";
    const QString prefix = QStringLiteral("ants_terminal_center_%1_")
                               .arg(QCoreApplication::applicationPid());
    for (const QString &name : {first, second}) {
        EXPECT_TRUE(name.startsWith(prefix))
            << "the name lost its tag or pid (RC-52): " << name.toStdString();
    }
}

