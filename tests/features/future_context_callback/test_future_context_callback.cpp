// ANTS-8007 — see spec.md.
#include "futurecallback.h"

#include <QCoreApplication>
#include <QDirIterator>
#include <QFile>
#include <QPromise>
#include <QRegularExpression>
#include <QSemaphore>
#include <QThread>
#include <QThreadPool>

#include <gtest/gtest.h>

#include <memory>

namespace {
// Delivers what the watcher posted, including its deleteLater.
void drain() {
    for (int i = 0; i < 3; ++i) {
        QCoreApplication::sendPostedEvents();
        QCoreApplication::processEvents();
    }
}
}  // namespace

TEST(FutureContextCallback, Inv1DestroyedContextDropsTheCall) {
    auto promise = std::make_shared<QPromise<int>>();
    auto context = std::make_unique<QObject>();
    int calls = 0;
    onFutureFinished(promise->future(), context.get(), [&](const QFuture<int> &) { ++calls; });
    promise->start();
    QSemaphore contextGone;
    QSemaphore finished;
    QThreadPool::globalInstance()->start([promise, &contextGone, &finished] {
        contextGone.acquire();
        promise->addResult(1);
        promise->finish();
        finished.release();
    });
    context.reset();
    contextGone.release();
    finished.acquire();
    drain();
    EXPECT_EQ(calls, 0);
}

TEST(FutureContextCallback, Inv2FinishedFutureCallsBackOnceLater) {
    QPromise<int> promise;
    promise.start();
    promise.addResult(7);
    promise.finish();
    QObject context;
    int calls = 0;
    int value = 0;
    QThread *thread = nullptr;
    onFutureFinished(promise.future(), &context, [&](const QFuture<int> &f) {
        ++calls;
        value = f.result();
        thread = QThread::currentThread();
    });
    EXPECT_EQ(calls, 0) << "called back before onFutureFinished returned";
    drain();
    EXPECT_EQ(calls, 1);
    EXPECT_EQ(value, 7);
    EXPECT_EQ(thread, context.thread());
}

TEST(FutureContextCallback, Inv3CancelledFutureDoesNotCallBack) {
    QPromise<int> promise;
    QObject context;
    int calls = 0;
    onFutureFinished(promise.future(), &context, [&](const QFuture<int> &) { ++calls; });
    promise.start();
    promise.future().cancel();
    promise.finish();
    drain();
    EXPECT_EQ(calls, 0);
}

TEST(FutureContextCallback, Inv4NoSourceUsesThenWithAContext) {
    static const QRegularExpression then(QStringLiteral("\\.then\\(\\s*this\\b"));
    int scanned = 0;
    QDirIterator it(QStringLiteral(ANTS_SRC_DIR), {"*.cpp", "*.h"}, QDir::Files,
                    QDirIterator::Subdirectories);
    while (it.hasNext()) {
        QFile f(it.next());
        ASSERT_TRUE(f.open(QIODevice::ReadOnly)) << f.fileName().toStdString();
        ++scanned;
        EXPECT_FALSE(QString::fromUtf8(f.readAll()).contains(then))
            << f.fileName().toStdString() << " calls QFuture::then with a context; "
            << "use onFutureFinished (src/futurecallback.h)";
    }
    EXPECT_GT(scanned, 0) << "no source file was scanned";
}
