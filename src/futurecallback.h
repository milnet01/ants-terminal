// Runs work on a background thread and calls back with the result.

#pragma once

#include <QFuture>
#include <QFutureWatcher>
#include <QObject>
#include <QPromise>
#include <QThreadPool>

#include <memory>
#include <type_traits>
#include <utility>

// Runs `work` on the global thread pool, whose threads ~QCoreApplication
// waits for, and returns its result as a future.
template <typename Work>
QFuture<std::invoke_result_t<Work>> runOnGlobalPool(Work work) {
    auto promise = std::make_shared<QPromise<std::invoke_result_t<Work>>>();
    promise->start();
    QThreadPool::globalInstance()->start([promise, work = std::move(work)]() mutable {
        promise->addResult(work());
        promise->finish();
    });
    return promise->future();
}

// Calls `fn(future)` on `context`'s thread once `future` finishes. Never
// calls it when `context` is destroyed first or the future is cancelled, and
// always calls it after this function returns, even when `future` has already
// finished. Call it on `context`'s thread.
//
// Use this, not QFuture::then(context, fn): Qt 6.4 asserts in the worker when
// the context is already gone (ANTS-8007), and newer Qt does not.
template <typename T, typename Fn>
void onFutureFinished(const QFuture<T> &future, QObject *context, Fn fn) {
    auto *watcher = new QFutureWatcher<T>(context);
    QObject::connect(watcher, &QFutureWatcherBase::finished, context,
                     [watcher, fn = std::move(fn)]() mutable {
        const QFuture<T> done = watcher->future();
        watcher->deleteLater();
        if (!done.isCanceled()) fn(done);
    });
    // After the connect: setFuture on a finished future posts finished().
    watcher->setFuture(future);
}
