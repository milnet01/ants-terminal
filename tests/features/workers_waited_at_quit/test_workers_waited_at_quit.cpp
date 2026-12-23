// See spec.md.
#include "../../_support/srcgrep.h"
#include "workerthread.h"

#include <QCoreApplication>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFile>
#include <QProcess>
#include <QRegularExpression>
#include <QTemporaryDir>

#include <gtest/gtest.h>

namespace {
constexpr auto kMarkerEnv = "ANTS_TEST_WORKER_MARKER";
constexpr int kEndlessWorkers = 3;

// Runs one of the DISABLED_ tests below as a whole program, exit included.
// Returns its exit code, or -1 when it did not end normally within timeoutMs.
int runChild(const QString &test, const QString &marker, int timeoutMs) {
    QProcess child;
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert(QString::fromLatin1(kMarkerEnv), marker);
    child.setProcessEnvironment(env);
    child.start(QCoreApplication::applicationFilePath(),
                {QStringLiteral("--gtest_also_run_disabled_tests"),
                 QStringLiteral("--gtest_filter=WorkersWaitedAtQuitChild.") + test});
    if (!child.waitForFinished(timeoutMs) || child.exitStatus() != QProcess::NormalExit)
        return -1;
    return child.exitCode();
}
}  // namespace

// Each child returns while its worker still runs.
TEST(WorkersWaitedAtQuitChild, DISABLED_SlowWorker) {
    const QString marker = qEnvironmentVariable(kMarkerEnv);
    if (marker.isEmpty()) GTEST_SKIP() << "only runs as a child of the tests below";
    startWaitedForAtQuit(QThread::create([marker] {
        QThread::msleep(500);
        QFile f(marker);
        if (f.open(QIODevice::WriteOnly))
            f.write(QCoreApplication::instance() ? "app alive" : "app gone");
    }));
}

TEST(WorkersWaitedAtQuitChild, DISABLED_EndlessWorkers) {
    if (qEnvironmentVariable(kMarkerEnv).isEmpty())
        GTEST_SKIP() << "only runs as a child of the tests below";
    for (int i = 0; i < kEndlessWorkers; ++i) {
        startWaitedForAtQuit(QThread::create([] {
            for (;;) QThread::sleep(60);
        }));
    }
}

TEST(WorkersWaitedAtQuit, Inv1WorkerFinishesBeforeExit) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString marker = dir.filePath(QStringLiteral("marker"));
    EXPECT_EQ(runChild(QStringLiteral("DISABLED_SlowWorker"), marker, 30000), 0);
    QFile written(marker);
    ASSERT_TRUE(written.open(QIODevice::ReadOnly))
        << "the program exited before its worker ended";
    EXPECT_EQ(written.readAll().toStdString(), "app alive");
}

TEST(WorkersWaitedAtQuit, Inv2WaitIsBounded) {
    QElapsedTimer timer;
    timer.start();
    EXPECT_EQ(runChild(QStringLiteral("DISABLED_EndlessWorkers"), QStringLiteral("unused"),
                       kQuitWaitMs + 30000), 0);
    EXPECT_GE(timer.elapsed(), kQuitWaitMs);
    EXPECT_LT(timer.elapsed(), kEndlessWorkers * kQuitWaitMs)
        << "each worker got its own wait";
}

TEST(WorkersWaitedAtQuit, Inv3EveryWorkerIsWaitedFor) {
    // `name = QThread::create(` or `startWaitedForAtQuit(QThread::create(`.
    static const QRegularExpression creates(
        QStringLiteral("(\\w+)\\s*(?:=|\\()\\s*QThread::create\\("));
    const QString createCall = QStringLiteral("QThread::create(");
    int workers = 0;
    QDirIterator it(QStringLiteral(ANTS_SRC_DIR), {"*.cpp", "*.h"}, QDir::Files,
                    QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const std::string path = it.next().toStdString();
        const QString text =
            QString::fromStdString(ants_test::stripComments(ants_test::slurpFile(path)));
        int seen = 0;
        for (auto m = creates.globalMatch(text); m.hasNext(); ++seen) {
            const auto match = m.next();
            const QString name = match.captured(1);
            if (name == QLatin1String("startWaitedForAtQuit")) continue;
            // Up to the end of the function or the next worker, so a wait for
            // some other thread never counts.
            const qsizetype from = match.capturedEnd();
            const QString rest = text.mid(from, text.indexOf(QLatin1String("\n}"), from) - from);
            const QString body = rest.left(rest.indexOf(createCall));
            EXPECT_TRUE(body.contains(QStringLiteral("startWaitedForAtQuit(%1)").arg(name))
                        || body.contains(name + QStringLiteral("->wait(")))
                << path << ": '" << name.toStdString()
                << "' can still be running when the program exits; start it with "
                << "startWaitedForAtQuit (src/workerthread.h)";
        }
        EXPECT_EQ(seen, text.count(createCall))
            << path << ": give each QThread::create a name, or pass it straight to "
            << "startWaitedForAtQuit, so this test can follow it";
        workers += seen;
    }
    EXPECT_GT(workers, 0) << "no worker was found";
}
