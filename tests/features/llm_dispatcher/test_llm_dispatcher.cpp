// ANTS-1727 — LlmDispatcher scheduling feature test (injected fake runner,
// no network, no event loop).
//
// INV-6  never exceeds maxConcurrent in flight.
// INV-7  every job runs once; allFinished fires once.
// INV-8  dispatcher stores no result (source-grep).
// INV-9  cancelAll clears the queue + drains to allFinished.
//        INV-7 and INV-9 also hold under a synchronous runner (ANTS-5000).
// INV-14 maxConcurrent clamped to [1, 4].
// INV-15 enqueue({}) emits nothing (regression).
// INV-16 a synchronous runner is never re-entered (ANTS-5105).

#include "llmdispatcher.h"

#include "../../_support/srcgrep.h"

#include <gtest/gtest.h>

#include <QList>
#include <QString>
#include <QStringList>

#include <algorithm>
#include <functional>
#include <vector>

namespace {

LlmJob job(const QString &id) {
    LlmJob j;
    j.id = id;
    return j;
}

QList<LlmJob> nJobs(int n) {
    QList<LlmJob> jobs;
    for (int i = 0; i < n; ++i) jobs << job(QString::number(i));
    return jobs;
}

// A runner that reports each job done before it returns.
void runSynchronously(const LlmJob &,
                      const std::function<void(const LlmResult &)> &done) {
    LlmResult r;
    r.ok = true;
    done(r);
}

}  // namespace

// INV-6 / INV-7 — peak concurrency ≤ max; exactly N jobFinished + 1
// allFinished.
TEST(LlmDispatcher, INV6_INV7_ConcurrencyAndCompleteness) {
    LlmDispatcher disp(2);
    int peak = 0;
    std::vector<std::function<void(const LlmResult &)>> pending;
    QStringList ran;
    disp.setRunner([&](const LlmJob &j, std::function<void(const LlmResult &)> done) {
        ran << j.id;
        peak = std::max(peak, disp.inFlight());
        pending.push_back(std::move(done));
    });

    int jobFinished = 0;
    int allFinished = 0;
    QObject::connect(&disp, &LlmDispatcher::jobFinished,
                     [&](const QString &, const LlmResult &) { ++jobFinished; });
    QObject::connect(&disp, &LlmDispatcher::allFinished,
                     [&]() { ++allFinished; });

    disp.enqueue(nJobs(10));
    EXPECT_EQ(disp.inFlight(), 2);
    EXPECT_EQ(disp.pending(), 8);

    // Drain FIFO: firing each completion lets the next queued job start
    // (the runner appends its new completion to `pending`).
    std::size_t idx = 0;
    while (idx < pending.size()) {
        auto done = pending[idx++];
        LlmResult r;
        r.ok = true;
        done(r);
    }

    EXPECT_LE(peak, 2);
    EXPECT_EQ(peak, 2);
    EXPECT_EQ(jobFinished, 10);
    // Each job once: a count alone lets one run twice and another never.
    ran.sort();
    QStringList want;
    for (const LlmJob &j : nJobs(10)) want << j.id;
    want.sort();
    EXPECT_EQ(ran, want);
    EXPECT_EQ(allFinished, 1);
    EXPECT_EQ(disp.inFlight(), 0);
    EXPECT_EQ(disp.pending(), 0);
}

// INV-6 — at maxConcurrent=1 the pool is strictly serial.
TEST(LlmDispatcher, INV6_SerialAtOne) {
    LlmDispatcher disp(1);
    int peak = 0;
    std::vector<std::function<void(const LlmResult &)>> pending;
    disp.setRunner([&](const LlmJob &, std::function<void(const LlmResult &)> done) {
        peak = std::max(peak, disp.inFlight());
        pending.push_back(std::move(done));
    });
    disp.enqueue(nJobs(5));
    std::size_t idx = 0;
    while (idx < pending.size()) {
        auto done = pending[idx++];
        LlmResult r;
        done(r);
    }
    EXPECT_EQ(peak, 1);
}

// INV-9 — cancelAll clears the queue, drains in-flight to allFinished, and
// emits no jobFinished for cancelled jobs.
TEST(LlmDispatcher, INV9_CancelAll) {
    LlmDispatcher disp(2);
    std::vector<std::function<void(const LlmResult &)>> pending;
    disp.setRunner([&](const LlmJob &, std::function<void(const LlmResult &)> done) {
        pending.push_back(std::move(done));
    });

    int jobFinished = 0;
    int allFinished = 0;
    QObject::connect(&disp, &LlmDispatcher::jobFinished,
                     [&](const QString &, const LlmResult &) { ++jobFinished; });
    QObject::connect(&disp, &LlmDispatcher::allFinished,
                     [&]() { ++allFinished; });

    disp.enqueue(nJobs(10));
    EXPECT_EQ(disp.inFlight(), 2);
    EXPECT_EQ(disp.pending(), 8);

    disp.cancelAll();
    EXPECT_EQ(disp.pending(), 0);   // queue cleared
    EXPECT_EQ(allFinished, 0);      // still 2 in flight

    // Fire the 2 in-flight completions; guarded → no jobFinished, drains.
    for (auto &done : pending) {
        LlmResult r;
        done(r);
    }
    EXPECT_EQ(jobFinished, 0);
    EXPECT_EQ(allFinished, 1);
    EXPECT_EQ(disp.inFlight(), 0);
}

// INV-7 (regression, ANTS-5000) — a synchronous runner re-enters pump()
// from the done callback. Pre-fix, every unwinding frame saw the batch
// drained and emitted allFinished again. A second batch must still get
// its own single allFinished.
TEST(LlmDispatcher, INV7_SynchronousRunnerFinishesOncePerBatch) {
    for (int max : {1, 2}) {
        LlmDispatcher disp(max);
        disp.setRunner(runSynchronously);
        int jobFinished = 0;
        int allFinished = 0;
        QObject::connect(&disp, &LlmDispatcher::jobFinished,
                         [&](const QString &, const LlmResult &) { ++jobFinished; });
        QObject::connect(&disp, &LlmDispatcher::allFinished,
                         [&]() { ++allFinished; });

        disp.enqueue(nJobs(3));
        EXPECT_EQ(jobFinished, 3) << "maxConcurrent " << max;
        EXPECT_EQ(allFinished, 1) << "maxConcurrent " << max;

        disp.enqueue(nJobs(2));
        EXPECT_EQ(jobFinished, 5) << "maxConcurrent " << max;
        EXPECT_EQ(allFinished, 2) << "maxConcurrent " << max;
        EXPECT_EQ(disp.inFlight(), 0);
    }
}

// INV-9 (regression, ANTS-5000) — cancelAll() from a jobFinished handler
// under a synchronous runner ends the batch with one allFinished.
TEST(LlmDispatcher, INV9_CancelDuringSynchronousCompletionFinishesOnce) {
    LlmDispatcher disp(1);
    disp.setRunner(runSynchronously);
    int jobFinished = 0;
    int allFinished = 0;
    QObject::connect(&disp, &LlmDispatcher::jobFinished,
                     [&](const QString &, const LlmResult &) {
                         ++jobFinished;
                         disp.cancelAll();
                     });
    QObject::connect(&disp, &LlmDispatcher::allFinished,
                     [&]() { ++allFinished; });

    disp.enqueue(nJobs(3));

    EXPECT_EQ(jobFinished, 1);
    EXPECT_EQ(allFinished, 1);
    EXPECT_EQ(disp.pending(), 0);
    EXPECT_EQ(disp.inFlight(), 0);
}

// INV-14 (clamp) — maxConcurrent clamped to [1, 4].
TEST(LlmDispatcher, INV14_ClampMaxConcurrent) {
    EXPECT_EQ(LlmDispatcher(0).maxConcurrent(), 1);
    EXPECT_EQ(LlmDispatcher(-5).maxConcurrent(), 1);
    EXPECT_EQ(LlmDispatcher(2).maxConcurrent(), 2);
    EXPECT_EQ(LlmDispatcher(4).maxConcurrent(), 4);
    EXPECT_EQ(LlmDispatcher(99).maxConcurrent(), 4);
}

// INV-8 — dispatcher stores no LlmResult; forwards by const-ref.
TEST(LlmDispatcher, INV8_NoResultRetention) {
    const std::string h = ants_test::slurpFile(SRC_LLMDISPATCHER_H_PATH);
    ASSERT_FALSE(h.empty());
    // jobFinished forwards a const-ref result.
    EXPECT_NE(h.find("void jobFinished(const QString &id, const LlmResult &result)"),
              std::string::npos);
    // No container/member retaining results.
    EXPECT_EQ(h.find("QList<LlmResult>"), std::string::npos);
    EXPECT_EQ(h.find("QHash<QString, LlmResult>"), std::string::npos);
    EXPECT_EQ(h.find("QVector<LlmResult>"), std::string::npos);
    EXPECT_EQ(h.find("LlmResult m_"), std::string::npos);

    const std::string cpp = ants_test::slurpFile(SRC_LLMDISPATCHER_CPP_PATH);
    ASSERT_FALSE(cpp.empty());
    // Completion forwards `r` straight to the jobFinished signal.
    EXPECT_NE(cpp.find("emit jobFinished(id, r)"), std::string::npos);
}

// INV-15 (regression) — enqueue({}) must not run (or "finish") a batch
// that was never queued. Pre-fix, enqueue() called pump()
// unconditionally; pump() found m_inFlight==0 and m_queue empty and
// emitted allFinished for a caller that enqueued nothing.
TEST(LlmDispatcher, INV15_EnqueueEmptyListEmitsNothing) {
    LlmDispatcher disp;
    int allFinished = 0;
    QObject::connect(&disp, &LlmDispatcher::allFinished,
                     [&]() { ++allFinished; });

    disp.enqueue({});

    EXPECT_EQ(allFinished, 0);
    EXPECT_EQ(disp.inFlight(), 0);
    EXPECT_EQ(disp.pending(), 0);
}

// ANTS-5105 — a completion from a cancelled batch is not forwarded into the
// next one. enqueue() cleared the cancelled flag, so the old batch's late
// results arrived as jobFinished for the new round.
TEST(LlmDispatcher, Ants5105CancelledBatchResultsDoNotLeakIntoTheNext) {
    LlmDispatcher disp(4);
    std::vector<std::function<void(const LlmResult &)>> pending;
    disp.setRunner([&](const LlmJob &, std::function<void(const LlmResult &)> done) {
        pending.push_back(std::move(done));
    });
    QStringList forwarded;
    QObject::connect(&disp, &LlmDispatcher::jobFinished,
                     [&](const QString &id, const LlmResult &) { forwarded << id; });

    disp.enqueue(nJobs(2));        // old batch: 2 in flight
    disp.cancelAll();
    LlmJob fresh;
    fresh.id = QStringLiteral("fresh");
    disp.enqueue({fresh});         // new batch: 1 in flight
    ASSERT_EQ(pending.size(), 3u);

    LlmResult r;
    pending[0](r);                 // late results of the cancelled batch
    pending[1](r);
    EXPECT_TRUE(forwarded.isEmpty())
        << "a cancelled batch's result reached the next round";
    pending[2](r);
    EXPECT_EQ(forwarded, QStringList{QStringLiteral("fresh")});
}

// INV-16 (ANTS-5105) — a runner that calls done before returning is never
// re-entered, and allFinished is sent with no runner call on the stack.
// Pre-fix each completion re-entered pump(), so runner calls nested one
// level per queued job and allFinished fired from the innermost frame.
TEST(LlmDispatcher, Ants5105SynchronousRunnerIsNeverReentered) {
    LlmDispatcher disp(1);
    int depth = 0;
    int maxDepth = 0;
    disp.setRunner([&](const LlmJob &j, const std::function<void(const LlmResult &)> &done) {
        ++depth;
        maxDepth = std::max(maxDepth, depth);
        runSynchronously(j, done);
        --depth;
    });
    int jobFinished = 0;
    int allFinished = 0;
    int depthAtAllFinished = -1;
    QObject::connect(&disp, &LlmDispatcher::jobFinished,
                     [&](const QString &, const LlmResult &) { ++jobFinished; });
    QObject::connect(&disp, &LlmDispatcher::allFinished, [&]() {
        ++allFinished;
        depthAtAllFinished = depth;
    });

    disp.enqueue(nJobs(50));

    EXPECT_EQ(maxDepth, 1) << "runner calls nested";
    EXPECT_EQ(depthAtAllFinished, 0) << "allFinished fired inside a runner call";
    EXPECT_EQ(jobFinished, 50);
    EXPECT_EQ(allFinished, 1);
}

// INV-16 (ANTS-5105) — an allFinished slot may delete the dispatcher.
// Pre-fix the outer pump() frames then ran on freed memory, which the
// ASan build reports.
TEST(LlmDispatcher, Ants5105AllFinishedSlotMayDeleteTheDispatcher) {
    auto *disp = new LlmDispatcher(1);
    disp->setRunner(runSynchronously);
    int allFinished = 0;
    QObject::connect(disp, &LlmDispatcher::allFinished, [&]() {
        ++allFinished;
        delete disp;
    });

    disp->enqueue(nJobs(5));

    EXPECT_EQ(allFinished, 1);
}

// INV-17 (ANTS-7395) — a 429 starts nothing more from the batch. The queued
// jobs are reported as not sent, with the status, the in-flight one still
// finishes, and allFinished fires once.
TEST(LlmDispatcher, Ants7395RateLimitStopsStartingJobs) {
    LlmDispatcher disp(2);
    int started = 0;
    std::vector<std::function<void(const LlmResult &)>> pending;
    disp.setRunner([&](const LlmJob &, std::function<void(const LlmResult &)> done) {
        ++started;
        pending.push_back(std::move(done));
    });
    QStringList finishedIds;
    QList<LlmResult> refused;
    int allFinished = 0;
    QObject::connect(&disp, &LlmDispatcher::jobFinished,
                     [&](const QString &id, const LlmResult &r) {
                         finishedIds << id;
                         if (id != QLatin1String("0") && id != QLatin1String("1"))
                             refused << r;
                     });
    QObject::connect(&disp, &LlmDispatcher::allFinished, [&]() { ++allFinished; });

    disp.enqueue(nJobs(6));
    ASSERT_EQ(started, 2);
    LlmResult limited;
    limited.httpStatus = 429;
    limited.error = QStringLiteral("rate limit");
    pending.at(0)(limited);
    EXPECT_EQ(started, 2) << "a job was started after the provider answered 429";
    EXPECT_EQ(disp.pending(), 0);
    ASSERT_EQ(refused.size(), 4) << "every queued job is reported, not dropped";
    for (const LlmResult &r : std::as_const(refused)) {
        EXPECT_FALSE(r.ok);
        EXPECT_EQ(r.httpStatus, 429);
        EXPECT_TRUE(r.error.contains(QStringLiteral("429")))
            << r.error.toStdString();
    }
    EXPECT_EQ(allFinished, 0) << "job 1 is still in flight";

    LlmResult ok;
    ok.ok = true;
    pending.at(1)(ok);
    EXPECT_EQ(started, 2);
    EXPECT_EQ(finishedIds.size(), 6);
    EXPECT_EQ(allFinished, 1);

    // The next batch runs normally.
    disp.enqueue(nJobs(1));
    EXPECT_EQ(started, 3);
}

// INV-17 (ANTS-7395) — the refusal happens before the 429 result is
// reported, so a jobFinished slot that enqueues new work cannot start a job
// of the refused batch, and the job it enqueued runs.
TEST(LlmDispatcher, Ants7395SlotEnqueueAfter429StartsOnlyNewWork) {
    LlmDispatcher disp(2);
    QStringList startedIds;
    std::vector<std::function<void(const LlmResult &)>> pending;
    disp.setRunner([&](const LlmJob &j, std::function<void(const LlmResult &)> done) {
        startedIds << j.id;
        pending.push_back(std::move(done));
    });
    QStringList refusedIds;
    QObject::connect(&disp, &LlmDispatcher::jobFinished,
                     [&](const QString &id, const LlmResult &r) {
                         if (id == QLatin1String("0"))
                             disp.enqueue({job(QStringLiteral("x"))});
                         else if (r.httpStatus == 429)
                             refusedIds << id;
                     });
    disp.enqueue(nJobs(6));
    LlmResult limited;
    limited.httpStatus = 429;
    pending.at(0)(limited);
    EXPECT_EQ(startedIds, (QStringList{QStringLiteral("0"), QStringLiteral("1"),
                                       QStringLiteral("x")}));
    EXPECT_EQ(refusedIds, (QStringList{QStringLiteral("2"), QStringLiteral("3"),
                                       QStringLiteral("4"), QStringLiteral("5")}));
}
