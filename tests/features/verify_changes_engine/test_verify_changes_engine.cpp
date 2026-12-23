// Feature-conformance test for ANTS-1289 VerifyEngine.
// Drives VerifyEngine::loadGateConfig + runVerify against synthetic
// project trees under QTemporaryDir. Spec: tests/features/verify_changes_engine/spec.md.

#include "verifyengine.h"

#include <gtest/gtest.h>

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <QThread>

#include <csignal>
#include <cerrno>
#include <sys/types.h>

namespace {

void writeFile(const QString &dir, const QString &rel,
               const QByteArray &body) {
    const QString abs = QDir(dir).filePath(rel);
    QDir().mkpath(QFileInfo(abs).absolutePath());
    QFile f(abs);
    ASSERT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
    f.write(body);
}

VerifyEngine::GateResult *findGate(VerifyEngine::VerifyReport &r,
                                   VerifyEngine::GateName g) {
    for (auto &gr : r.gates) {
        if (gr.name == g) return &gr;
    }
    return nullptr;
}

// ANTS-5063 — poll for `pid` being gone (ESRCH on kill(pid,0)) or zombied
// (/proc/<pid>/stat state 'Z'), up to `maxMs`. `outState` receives the last
// observed state for diagnostics on failure.
bool waitForPidGone(qint64 pid, int maxMs, QString *outState) {
    const int stepMs = 100;
    for (int waited = 0; waited <= maxMs; waited += stepMs) {
        if (::kill(static_cast<pid_t>(pid), 0) != 0 && errno == ESRCH) {
            *outState = QStringLiteral("(no such process — ESRCH)");
            return true;
        }
        QFile statFile(QStringLiteral("/proc/%1/stat").arg(pid));
        if (statFile.open(QIODevice::ReadOnly)) {
            const QString stat = QString::fromUtf8(statFile.readAll());
            // Fields are "pid (comm) state ...". comm may contain spaces
            // or parens, so anchor on the LAST ')' before reading state.
            const int close = stat.lastIndexOf(QChar(')'));
            if (close >= 0 && close + 2 < stat.size()) {
                *outState = stat.mid(close + 2, 1);
                if (*outState == QStringLiteral("Z")) return true;
            }
        } else {
            *outState = QStringLiteral("(/proc entry gone)");
            return true;
        }
        QThread::msleep(stepMs);
    }
    return false;
}

}  // namespace

// ---------------------------------------------------------------------------
// INV-1 — hand-rolled .ants/verify.json takes precedence over auto-detect.
// ---------------------------------------------------------------------------
TEST(VerifyEngine, Inv1HandRolledConfigWins) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    // Set up both: CMakePresets.json (would trigger auto-detect) AND
    // .ants/verify.json (should win).
    writeFile(tmp.path(), "CMakePresets.json", "{}");
    writeFile(tmp.path(), "build/.keep", "");
    writeFile(tmp.path(), "CMakeLists.txt", "project(synth)");
    writeFile(tmp.path(), ".ants/verify.json", R"({
        "build": {"command": "true", "format": "plain"}
    })");

    QString src;
    const auto gates = VerifyEngine::loadGateConfig(tmp.path(), &src);
    ASSERT_EQ(gates.size(), 1)
        << "expected hand-rolled config to return exactly 1 gate";
    EXPECT_EQ(gates.first().name, VerifyEngine::GateName::Build);
    EXPECT_EQ(gates.first().command, QStringLiteral("true"));
    EXPECT_EQ(src, QStringLiteral(".ants/verify.json"));
}

// A pytest.ini alone (no pyproject.toml) selects the pytest gate: the same
// pytest-config rule TestRunners::detect uses.
TEST(VerifyEngine, PytestIniAloneAutoDetectsPytestGate) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    writeFile(tmp.path(), "pytest.ini", "[pytest]\n");

    QString src;
    const auto gates = VerifyEngine::loadGateConfig(tmp.path(), &src);
    ASSERT_EQ(gates.size(), 1);
    EXPECT_EQ(gates.first().name, VerifyEngine::GateName::Tests);
    EXPECT_EQ(gates.first().command, QStringLiteral("pytest -q"));
}

// ---------------------------------------------------------------------------
// INV-3 — log capping (line + byte).
// ---------------------------------------------------------------------------
TEST(VerifyEngine, Inv3LogCappingHonoursLineAndByteCap) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    // 1000 short lines.
    writeFile(tmp.path(), ".ants/verify.json", R"({
        "build": {"command": "for i in $(seq 1 1000); do echo line_$i; done",
                  "format": "plain"}
    })");

    VerifyEngine::VerifyOptions opts;
    opts.maxLogLines = 50;
    opts.timeoutSec  = 30;
    const auto rep = VerifyEngine::runVerify(tmp.path(), opts);

    auto *g = findGate(const_cast<VerifyEngine::VerifyReport &>(rep),
                       VerifyEngine::GateName::Build);
    ASSERT_NE(g, nullptr);
    EXPECT_TRUE(g->ran);
    EXPECT_TRUE(g->passed);
    EXPECT_EQ(g->logTotalLines, 1000);
    EXPECT_TRUE(g->logTruncated);
    // logTail has exactly 50 lines.
    const auto kept = g->logTail.split(QChar('\n'));
    EXPECT_EQ(kept.size(), 50)
        << "expected 50-line log tail; got " << kept.size();
    // First line in tail should be line_951 (1000 - 50 + 1).
    EXPECT_EQ(kept.first(), QStringLiteral("line_951"));
    EXPECT_EQ(kept.last(),  QStringLiteral("line_1000"));
}

TEST(VerifyEngine, Inv3LogCappingByteCapBeatsLineCap) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    // 500 lines × 200 chars each = ~100 KiB. With maxLogLines=500 the
    // line cap doesn't bite, so the byte cap (16 KiB) must. The line is
    // built once: per-line `seq` forked 500 shells (ANTS-1384).
    writeFile(tmp.path(), ".ants/verify.json", R"({
        "build": {"command": "l=$(printf '%.0s.' $(seq 1 200)); for i in $(seq 1 500); do echo $l; done",
                  "format": "plain"}
    })");

    VerifyEngine::VerifyOptions opts;
    opts.maxLogLines = 500;
    opts.timeoutSec  = 30;
    const auto rep = VerifyEngine::runVerify(tmp.path(), opts);

    auto *g = findGate(const_cast<VerifyEngine::VerifyReport &>(rep),
                       VerifyEngine::GateName::Build);
    ASSERT_NE(g, nullptr);
    EXPECT_TRUE(g->ran);
    EXPECT_EQ(g->logTotalLines, 500);
    EXPECT_TRUE(g->logTruncated);
    const auto bytes = g->logTail.toUtf8().size();
    EXPECT_LE(bytes, 16 * 1024)
        << "logTail exceeded 16 KiB byte cap: " << bytes;
    // Cut to the cap, not dropped: nearly full, ending on the last line.
    EXPECT_GT(bytes, 15 * 1024) << "the byte cap threw the tail away";
    EXPECT_TRUE(g->logTail.endsWith(QString(200, QLatin1Char('.'))));
}

// ---------------------------------------------------------------------------
// INV-4 — path-traversal symlink rejection.
// ---------------------------------------------------------------------------
TEST(VerifyEngine, Inv4SymlinkOutsideRootIsRejected) {
    QTemporaryDir tmpRoot;
    QTemporaryDir tmpExternal;
    ASSERT_TRUE(tmpRoot.isValid());
    ASSERT_TRUE(tmpExternal.isValid());

    // External target carrying a bogus config.
    writeFile(tmpExternal.path(), "external.json", R"({
        "build": {"command": "echo poisoned", "format": "plain"}
    })");

    // Project root with a CMakeLists.txt to make auto-detect viable.
    writeFile(tmpRoot.path(), "CMakeLists.txt", "project(synth)");
    writeFile(tmpRoot.path(), "build/.keep", "");

    // Symlink .ants/verify.json -> external.json.
    QDir(tmpRoot.path()).mkpath(QStringLiteral(".ants"));
    const QString linkPath = tmpRoot.path() + QStringLiteral("/.ants/verify.json");
    const QString tgtPath  = tmpExternal.path() + QStringLiteral("/external.json");
    ASSERT_TRUE(QFile::link(tgtPath, linkPath))
        << "failed to create symlink at " << linkPath.toStdString();

    QString src;
    const auto gates = VerifyEngine::loadGateConfig(tmpRoot.path(), &src);
    // Should fall through to auto-detection (CMakeLists+build/ row).
    EXPECT_EQ(src, QStringLiteral("auto-detected"));
    ASSERT_GE(gates.size(), 1);
    EXPECT_EQ(gates.first().command,
              QStringLiteral("cmake --build build"))
        << "expected auto-detect to fire; got: "
        << gates.first().command.toStdString();
}

// ---------------------------------------------------------------------------
// INV-5 — ctest summary regex.
// ---------------------------------------------------------------------------
TEST(VerifyEngine, Inv5CtestParserPopulatesCounts) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    // Synthetic ctest-shaped output: 100% pass case.
    writeFile(tmp.path(), ".ants/verify.json", R"({
        "tests": {"command": "printf 'Test #1: foo .... Passed 0.01 sec\nTest #2: bar .... Passed 0.02 sec\n\n100%% tests passed, 0 tests failed out of 2\nTotal Test time (real) = 0.03 sec\n'",
                  "format": "ctest"}
    })");

    VerifyEngine::VerifyOptions opts;
    opts.timeoutSec = 30;
    const auto rep = VerifyEngine::runVerify(tmp.path(), opts);

    auto *g = findGate(const_cast<VerifyEngine::VerifyReport &>(rep),
                       VerifyEngine::GateName::Tests);
    ASSERT_NE(g, nullptr);
    EXPECT_TRUE(g->ran);
    EXPECT_TRUE(g->passed);
    EXPECT_EQ(g->totalCount,  2);
    EXPECT_EQ(g->passedCount, 2);
    EXPECT_TRUE(g->failingTests.isEmpty());
}

// INV-15 (ANTS-5981) — ctest selecting nothing exits 0 with no summary.
TEST(VerifyEngine, Inv15CtestWithNoTestsDoesNotPass) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    writeFile(tmp.path(), ".ants/verify.json", R"({
        "tests": {"command": "echo 'No tests were found!!!'", "format": "ctest"}
    })");
    VerifyEngine::VerifyOptions opts;
    opts.timeoutSec = 30;
    auto rep = VerifyEngine::runVerify(tmp.path(), opts);
    const auto *g = findGate(rep, VerifyEngine::GateName::Tests);
    ASSERT_NE(g, nullptr);
    EXPECT_TRUE(g->ran);
    EXPECT_FALSE(g->passed);
    EXPECT_EQ(g->skippedReason, QStringLiteral("no tests were found"));
    EXPECT_FALSE(rep.allPassed);
}

// INV-16 (ANTS-5982) — a gate the caller filtered out is not "unconfigured".
TEST(VerifyEngine, Inv16FilteredGateSaysItWasExcluded) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    writeFile(tmp.path(), ".ants/verify.json", R"({
        "build": {"command": "true", "format": "plain"},
        "tests": {"command": "true", "format": "plain"}
    })");
    VerifyEngine::VerifyOptions opts;
    opts.timeoutSec = 30;
    opts.only = {VerifyEngine::GateName::Build};
    auto rep = VerifyEngine::runVerify(tmp.path(), opts);
    const auto *tests = findGate(rep, VerifyEngine::GateName::Tests);
    const auto *lint = findGate(rep, VerifyEngine::GateName::Lint);
    ASSERT_NE(tests, nullptr);
    ASSERT_NE(lint, nullptr);
    EXPECT_EQ(tests->skippedReason, QStringLiteral("excluded by gates filter"));
    EXPECT_EQ(lint->skippedReason, QStringLiteral("no command configured"));
}

// A `ctest` on PATH that selects nothing, as the real one does.
class FakeEmptyCtest {
public:
    explicit FakeEmptyCtest(const QString &dir) : m_path(qgetenv("PATH")) {
        writeFile(dir, "fakebin/ctest",
                  "#!/bin/sh\necho 'No tests were found!!!'\n");
        QFile::setPermissions(dir + "/fakebin/ctest",
                              QFile::ReadOwner | QFile::ExeOwner);
        qputenv("PATH", QFile::encodeName(dir + "/fakebin:") + m_path);
    }
    ~FakeEmptyCtest() { qputenv("PATH", m_path); }

private:
    QByteArray m_path;
};

// INV-17 (ANTS-5981) — an auto-detected gate on a project with no tests
// neither fails the run nor claims a pass.
TEST(VerifyEngine, Inv17AutoDetectedCtestWithNoTestsDidNotRun) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    writeFile(tmp.path(), "CMakeLists.txt", "project(x)\n");
    writeFile(tmp.path(), "build/.keep", "");
    FakeEmptyCtest fake(tmp.path());
    VerifyEngine::VerifyOptions opts;
    opts.timeoutSec = 30;
    opts.only = {VerifyEngine::GateName::Tests};
    auto rep = VerifyEngine::runVerify(tmp.path(), opts);
    const auto *g = findGate(rep, VerifyEngine::GateName::Tests);
    ASSERT_NE(g, nullptr);
    EXPECT_EQ(rep.configSource, QStringLiteral("auto-detected"));
    EXPECT_FALSE(g->ran);
    EXPECT_FALSE(g->passed);
    EXPECT_EQ(g->skippedReason, QStringLiteral("no tests were found"));
    EXPECT_EQ(rep.ranCount, 0);
}

// INV-18 (ANTS-5981) — a ctest command with no format is read as ctest's,
// and a second ctest that selects nothing is seen past the first's summary.
TEST(VerifyEngine, Inv18NoTestsSeenWithoutFormatAndAfterASummary) {
    for (const char *config :
         {R"({"tests": {"command": "ctest -L typo"}})",
          R"({"tests": {"command": "printf '100%% tests passed, 0 tests failed out of 1\n' && ctest -L typo"}})"}) {
        QTemporaryDir tmp;
        ASSERT_TRUE(tmp.isValid());
        writeFile(tmp.path(), ".ants/verify.json", config);
        FakeEmptyCtest fake(tmp.path());
        VerifyEngine::VerifyOptions opts;
        opts.timeoutSec = 30;
        auto rep = VerifyEngine::runVerify(tmp.path(), opts);
        const auto *g = findGate(rep, VerifyEngine::GateName::Tests);
        ASSERT_NE(g, nullptr);
        EXPECT_TRUE(g->ran) << config;
        EXPECT_FALSE(g->passed) << config;
        EXPECT_EQ(g->skippedReason, QStringLiteral("no tests were found")) << config;
    }
}

// ANTS-4996 — ctest's green summary has no "tests failed" clause, and the
// parser required it, so a green run left the counts unset.
TEST(VerifyEngine, Ants4996GreenCtestSummaryWithoutFailedClause) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    writeFile(tmp.path(), ".ants/verify.json", R"({
        "tests": {"command": "printf 'Test #1: foo .... Passed 0.01 sec\nTest #2: bar .... Passed 0.02 sec\n\n100%% tests passed out of 2\nTotal Test time (real) = 0.03 sec\n'",
                  "format": "ctest"}
    })");

    VerifyEngine::VerifyOptions opts;
    opts.timeoutSec = 30;
    const auto rep = VerifyEngine::runVerify(tmp.path(), opts);
    auto *g = findGate(const_cast<VerifyEngine::VerifyReport &>(rep),
                       VerifyEngine::GateName::Tests);
    ASSERT_NE(g, nullptr);
    EXPECT_TRUE(g->ran);
    EXPECT_EQ(g->totalCount,  2);
    EXPECT_EQ(g->passedCount, 2);
}

TEST(VerifyEngine, Inv5CtestParserExtractsFailingTests) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    // 2-failed case with named failures. Use printf escapes so we don't
    // fight quoting. Note %% to escape the percent sign for printf.
    writeFile(tmp.path(), ".ants/verify.json", R"({
        "tests": {"command": "printf 'Test #1: ok .... Passed\nTest #2: bad_one .... Failed\nTest #3: bad_two .... Failed\n\n33%% tests passed, 2 tests failed out of 3\n\nThe following tests FAILED:\n          2 - bad_one (Failed)\n          3 - bad_two (Failed)\n'; exit 8",
                  "format": "ctest"}
    })");

    VerifyEngine::VerifyOptions opts;
    opts.timeoutSec = 30;
    const auto rep = VerifyEngine::runVerify(tmp.path(), opts);

    auto *g = findGate(const_cast<VerifyEngine::VerifyReport &>(rep),
                       VerifyEngine::GateName::Tests);
    ASSERT_NE(g, nullptr);
    EXPECT_TRUE(g->ran);
    EXPECT_FALSE(g->passed);
    EXPECT_EQ(g->totalCount,  3);
    EXPECT_EQ(g->passedCount, 1);
    ASSERT_EQ(g->failingTests.size(), 2);
    EXPECT_EQ(g->failingTests.at(0), QStringLiteral("bad_one"));
    EXPECT_EQ(g->failingTests.at(1), QStringLiteral("bad_two"));
}

// ANTS-6655 — INV-5 parses every line the gate printed, not the kept tail.
// The summary and a 30-name FAILED list do not fit a 10-line window; read
// from the window, the counts stayed unset and 20 names were lost.
TEST(VerifyEngine, Ants6655CtestParsedBeyondLogTail) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    writeFile(tmp.path(), ".ants/verify.json", R"j({
        "tests": {"command": "printf '0%% tests passed, 30 tests failed out of 30\n\nThe following tests FAILED:\n'; for i in $(seq 1 30); do printf '  %s - t%s (Failed)\n' $i $i; done; exit 8",
                  "format": "ctest"}
    })j");

    VerifyEngine::VerifyOptions opts;
    opts.timeoutSec = 30;
    opts.maxLogLines = 10;
    const auto rep = VerifyEngine::runVerify(tmp.path(), opts);

    auto *g = findGate(const_cast<VerifyEngine::VerifyReport &>(rep),
                       VerifyEngine::GateName::Tests);
    ASSERT_NE(g, nullptr);
    EXPECT_TRUE(g->logTruncated) << "setup: the output must overflow the tail";
    EXPECT_EQ(g->totalCount, 30);
    EXPECT_EQ(g->passedCount, 0);
    ASSERT_EQ(g->failingTests.size(), 30);
    EXPECT_EQ(g->failingTests.first(), QStringLiteral("t1"));
    EXPECT_EQ(g->failingTests.last(), QStringLiteral("t30"));
}

// ---------------------------------------------------------------------------
// INV-6 — tests gate skips when prior build failed.
// ---------------------------------------------------------------------------
TEST(VerifyEngine, Inv6TestsSkipWhenBuildFailed) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    writeFile(tmp.path(), ".ants/verify.json", R"({
        "build": {"command": "exit 1", "format": "plain"},
        "tests": {"command": "echo SHOULD_NOT_RUN", "format": "plain"}
    })");

    VerifyEngine::VerifyOptions opts;
    opts.timeoutSec = 30;
    const auto rep = VerifyEngine::runVerify(tmp.path(), opts);

    auto *b = findGate(const_cast<VerifyEngine::VerifyReport &>(rep),
                       VerifyEngine::GateName::Build);
    auto *t = findGate(const_cast<VerifyEngine::VerifyReport &>(rep),
                       VerifyEngine::GateName::Tests);
    ASSERT_NE(b, nullptr);
    ASSERT_NE(t, nullptr);
    EXPECT_TRUE(b->ran);
    EXPECT_FALSE(b->passed);
    EXPECT_FALSE(t->ran);
    EXPECT_EQ(t->skippedReason, QStringLiteral("prior gate failed"));
    EXPECT_EQ(t->logTotalLines, 0);
}

TEST(VerifyEngine, Inv6TestsRunWhenBuildPasses) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    writeFile(tmp.path(), ".ants/verify.json", R"({
        "build": {"command": "true", "format": "plain"},
        "tests": {"command": "echo TESTS_RAN", "format": "plain"}
    })");

    VerifyEngine::VerifyOptions opts;
    opts.timeoutSec = 30;
    const auto rep = VerifyEngine::runVerify(tmp.path(), opts);

    auto *t = findGate(const_cast<VerifyEngine::VerifyReport &>(rep),
                       VerifyEngine::GateName::Tests);
    ASSERT_NE(t, nullptr);
    EXPECT_TRUE(t->ran);
    EXPECT_TRUE(t->passed);
    EXPECT_TRUE(t->logTail.contains(QLatin1String("TESTS_RAN")));
}

// ---------------------------------------------------------------------------
// INV-14 (ANTS-5498) — nothing ran, nothing passed. With no gate run the AND
// over the ran gates is vacuously true, which read as green on a project
// that verified nothing.
// ---------------------------------------------------------------------------
TEST(VerifyEngine, Inv14NoGateRanIsNotAllPassed) {
    QTemporaryDir tmp;   // no .ants/verify.json, no build system
    ASSERT_TRUE(tmp.isValid());
    VerifyEngine::VerifyOptions opts;
    opts.timeoutSec = 30;
    const auto rep = VerifyEngine::runVerify(tmp.path(), opts);
    EXPECT_EQ(rep.ranCount, 0);
    EXPECT_FALSE(rep.allPassed);
}

TEST(VerifyEngine, Inv14OnePassingGateIsAllPassed) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    writeFile(tmp.path(), ".ants/verify.json", R"({
        "build": {"command": "true", "format": "plain"}
    })");
    VerifyEngine::VerifyOptions opts;
    opts.timeoutSec = 30;
    const auto rep = VerifyEngine::runVerify(tmp.path(), opts);
    EXPECT_EQ(rep.ranCount, 1);
    EXPECT_TRUE(rep.allPassed);
}

// ---------------------------------------------------------------------------
// INV-10 (ANTS-3373) — orphaned-source lint. A basename referenced in any
// CMakeLists.txt / *.cmake is not orphaned; one that isn't, is. Build/vendor
// dirs are pruned, so a generated build-tree CMakeLists never masks a real
// orphan.
// ---------------------------------------------------------------------------
TEST(VerifyEngine, Inv10OrphanedSourceLint) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = tmp.path();

    // Top-level list references foo.cpp; a nested *.cmake references baz.cc.
    writeFile(root, "CMakeLists.txt", "add_executable(app foo.cpp)\n");
    writeFile(root, "cmake/extra.cmake", "target_sources(app PRIVATE baz.cc)\n");
    // A pruned build tree references bar.cpp — must NOT count as a reference.
    writeFile(root, "build/CMakeLists.txt", "add_executable(x bar.cpp)\n");

    const QStringList added = {
        QStringLiteral("src/foo.cpp"),   // referenced   → not orphaned
        QStringLiteral("src/bar.cpp"),   // only in build/ (pruned) → orphaned
        QStringLiteral("baz.cc"),        // referenced in .cmake → not orphaned
        QStringLiteral("qux.cpp"),       // nowhere      → orphaned
        QStringLiteral("qux.cpp")};      // duplicates are preserved
    const QStringList orphans =
        VerifyEngine::findUnreferencedSources(root, added);
    EXPECT_EQ(orphans, (QStringList{QStringLiteral("src/bar.cpp"),
                                    QStringLiteral("qux.cpp"),
                                    QStringLiteral("qux.cpp")}));

    // Empty input → empty (fast path, no tree walk).
    EXPECT_TRUE(VerifyEngine::findUnreferencedSources(root, {}).isEmpty());
}

// ANTS-6462 — a directory symlink out of the project is not walked, so CMake
// text outside the project cannot mark a source as referenced.
TEST(VerifyEngine, Ants6462SymlinkedDirOutOfProjectIsNotWalked) {
    QTemporaryDir tmp, outside;
    ASSERT_TRUE(tmp.isValid() && outside.isValid());
    writeFile(tmp.path(), "CMakeLists.txt", "add_executable(app main.cpp)\n");
    writeFile(outside.path(), "CMakeLists.txt", "add_executable(x leak.cpp)\n");
    ASSERT_TRUE(QFile::link(outside.path(), tmp.path() + "/ext"));
    EXPECT_EQ(VerifyEngine::findUnreferencedSources(tmp.path(), {QStringLiteral("leak.cpp")}),
              QStringList{QStringLiteral("leak.cpp")});
}

// ---------------------------------------------------------------------------
// INV-11 (ANTS-5063) — a timed-out gate's backgrounded, still-running child
// does not survive the timeout. runOneGate today kills only the /bin/sh
// leader (the gate shell); a grandchild it backgrounded and detached from
// via `wait` is reparented and keeps running. Locks the reap, whichever
// mechanism provides it (process group, pid tracking, ...). Also holds INV-2's
// timeout report: exit code -1 and a bounded wall clock.
// ---------------------------------------------------------------------------
TEST(VerifyEngine, Inv11TimedOutGateReapsBackgroundedChild) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString pidFile = tmp.path() + QStringLiteral("/child.pid");
    // The gate shell backgrounds `sleep 30`, records its pid, then `wait`s
    // for it — so the recorded pid is a grandchild of QProcess, not the
    // /bin/sh leader itself.
    const QString cmd =
        QStringLiteral("sleep 30 & echo $! > '%1'; wait").arg(pidFile);
    const QString json =
        QStringLiteral(R"({"build": {"command": "%1", "format": "plain"}})")
            .arg(cmd);
    writeFile(tmp.path(), ".ants/verify.json", json.toUtf8());

    VerifyEngine::VerifyOptions opts;
    opts.timeoutSec         = 1;  // 1 / 1 gate = 1 s per gate
    opts.minPerGateSec      = 1;
    opts.minTotalTimeoutSec = 1;
    opts.perGateTimeoutMsForTest = 300;
    const auto rep = VerifyEngine::runVerify(tmp.path(), opts);

    auto *g = findGate(const_cast<VerifyEngine::VerifyReport &>(rep),
                       VerifyEngine::GateName::Build);
    ASSERT_NE(g, nullptr);
    ASSERT_TRUE(g->ran);
    ASSERT_FALSE(g->passed);
    EXPECT_EQ(g->exitCode, -1);
    EXPECT_LE(g->durationSec, 5.0);
    EXPECT_TRUE(g->skippedReason.contains(QLatin1String("timeout")))
        << "skippedReason: " << g->skippedReason.toStdString();

    QFile pf(pidFile);
    ASSERT_TRUE(pf.open(QIODevice::ReadOnly))
        << "child.pid at " << pidFile.toStdString()
        << " was never written — the gate never reached the background+wait "
           "line before being killed, so this test's own setup is broken";
    bool parsedOk = false;
    const qint64 pid = pf.readAll().trimmed().toLongLong(&parsedOk);
    pf.close();
    ASSERT_TRUE(parsedOk && pid > 0) << "unparsable child pid in " << pidFile.toStdString();

    QString state;
    const bool gone = waitForPidGone(pid, 2000, &state);
    EXPECT_TRUE(gone)
        << "backgrounded child pid " << pid
        << " is still alive ~2s after its gate was reported timed out "
           "(last /proc state: " << state.toStdString() << ") — "
           "runOneGate killed only the gate shell, not what it started";

    // Never leave a leaked `sleep 30` running. Only while it still runs: a
    // reaped pid can belong to another process by now.
    if (!gone) ::kill(static_cast<pid_t>(pid), SIGKILL);
}

// ---------------------------------------------------------------------------
// INV-12 (ANTS-5063) — the timeout kill sends SIGTERM before SIGKILL, so a
// tool that traps TERM gets a chance to clean up. The trapping process is a
// DESCENDANT of the gate shell (a nested `sh` it backgrounds), not the gate
// shell itself, so this also exercises reaching into the process tree
// rather than merely signalling the one pid QProcess knows about.
// ---------------------------------------------------------------------------
TEST(VerifyEngine, Inv12TimeoutSendsTermBeforeKillToDescendant) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString scriptPath = tmp.path() + QStringLiteral("/trap_child.sh");
    const QString markerPath = tmp.path() + QStringLiteral("/marker");
    const QString descPidFile = tmp.path() + QStringLiteral("/descendant.pid");

    // The descendant: traps TERM (writes a marker + exits cleanly), and
    // itself backgrounds a further child so it isn't just sitting in a
    // single blocking syscall.
    const QString script = QStringLiteral(
        "#!/bin/sh\n"
        "trap 'sleep 0.3; echo term > \"%1\"; exit 0' TERM\n"
        "sleep 30 &\n"
        "wait\n").arg(markerPath);
    writeFile(tmp.path(), "trap_child.sh", script.toUtf8());

    // Gate shell: backgrounds the trapping descendant via `sh <script>`,
    // records ITS pid (not its own), then waits on it.
    const QString cmd = QStringLiteral("sh '%1' & echo $! > '%2'; wait")
                             .arg(scriptPath, descPidFile);
    const QString json =
        QStringLiteral(R"({"build": {"command": "%1", "format": "plain"}})")
            .arg(cmd);
    writeFile(tmp.path(), ".ants/verify.json", json.toUtf8());

    VerifyEngine::VerifyOptions opts;
    opts.timeoutSec         = 1;
    opts.minPerGateSec      = 1;
    opts.minTotalTimeoutSec = 1;
    opts.perGateTimeoutMsForTest = 300;
    const auto rep = VerifyEngine::runVerify(tmp.path(), opts);

    auto *g = findGate(const_cast<VerifyEngine::VerifyReport &>(rep),
                       VerifyEngine::GateName::Build);
    ASSERT_NE(g, nullptr);
    ASSERT_TRUE(g->ran);
    ASSERT_FALSE(g->passed);
    EXPECT_TRUE(g->skippedReason.contains(QLatin1String("timeout")))
        << "skippedReason: " << g->skippedReason.toStdString();

    QFile pf(descPidFile);
    ASSERT_TRUE(pf.open(QIODevice::ReadOnly))
        << "descendant.pid at " << descPidFile.toStdString()
        << " was never written — this test's own setup is broken";
    bool parsedOk = false;
    const qint64 descPid = pf.readAll().trimmed().toLongLong(&parsedOk);
    pf.close();
    ASSERT_TRUE(parsedOk && descPid > 0)
        << "unparsable descendant pid in " << descPidFile.toStdString();

    bool markerSeen = false;
    for (int i = 0; i < 20 && !markerSeen; ++i) {
        if (QFileInfo::exists(markerPath)) { markerSeen = true; break; }
        QThread::msleep(100);
    }
    EXPECT_TRUE(markerSeen)
        << "marker " << markerPath.toStdString() << " was never written for "
           "descendant pid " << descPid << " (alive: "
        << (::kill(static_cast<pid_t>(descPid), 0) == 0 ? "yes" : "no")
        << ") — the descendant never received SIGTERM, so a build tool "
           "trapping TERM gets no chance to clean up before SIGKILL";

    // Reap a descendant TERM never reached. One that wrote its marker has
    // exited, and its pid may be reused.
    if (!markerSeen) ::kill(static_cast<pid_t>(descPid), SIGKILL);
}

// ---------------------------------------------------------------------------
// INV-13 (ANTS-5063) — guard: a gate that finishes inside its budget still
// reports its real exit code and passed state. Must hold before AND after
// any process-group change to the timeout path — this locks that the
// happy path is untouched by it.
// ---------------------------------------------------------------------------
TEST(VerifyEngine, Inv13GuardFastGateReportsRealExitCode) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    writeFile(tmp.path(), ".ants/verify.json", R"({
        "build": {"command": "exit 7", "format": "plain"}
    })");

    VerifyEngine::VerifyOptions opts;
    opts.timeoutSec         = 30;
    opts.minPerGateSec      = 1;
    opts.minTotalTimeoutSec = 1;
    const auto rep = VerifyEngine::runVerify(tmp.path(), opts);

    auto *g = findGate(const_cast<VerifyEngine::VerifyReport &>(rep),
                       VerifyEngine::GateName::Build);
    ASSERT_NE(g, nullptr);
    EXPECT_TRUE(g->ran);
    EXPECT_FALSE(g->passed);
    EXPECT_EQ(g->exitCode, 7)
        << "expected the real exit code 7 to survive; got " << g->exitCode;
    EXPECT_TRUE(g->skippedReason.isEmpty())
        << "unexpected skippedReason on a completed gate: "
        << g->skippedReason.toStdString();
}

// ---------------------------------------------------------------------------
// Smoke: gateKey() helper maps to the documented strings.
// ---------------------------------------------------------------------------
TEST(VerifyEngine, GateKeyMapsToCanonicalStrings) {
    EXPECT_EQ(VerifyEngine::gateKey(VerifyEngine::GateName::Build),
              QStringLiteral("build"));
    EXPECT_EQ(VerifyEngine::gateKey(VerifyEngine::GateName::Tests),
              QStringLiteral("tests"));
    EXPECT_EQ(VerifyEngine::gateKey(VerifyEngine::GateName::Lint),
              QStringLiteral("lint"));
}

// ANTS-5102 — gate output is decoded with one stateful decoder, so a UTF-8
// character split across two reads survives. It was decoded per read, and
// each half became U+FFFD.
TEST(VerifyEngine, Ants5102Utf8SplitAcrossReadsSurvives) {
    VerifyEngine::LineSplitter splitter;
    EXPECT_TRUE(splitter.feed(QByteArray("\xE2", 1), 1024).isEmpty());
    EXPECT_EQ(splitter.feed(QByteArray("\x82\xAC euro\n"), 1024),
              QStringList{QString::fromUtf8("\xE2\x82\xAC euro")});
    EXPECT_TRUE(splitter.rest().isEmpty());
}
