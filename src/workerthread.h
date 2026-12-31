// Background threads that quitting waits for, up to a limit.

#pragma once

#include <QCoreApplication>
#include <QDeadlineTimer>
#include <QList>
#include <QPointer>
#include <QThread>

#include <utility>

// How long quitting waits, in all, for workers still running.
inline constexpr int kQuitWaitMs = 5000;

// Workers started by startWaitedForAtQuit. GUI thread only.
inline QList<QPointer<QThread>> &workersWaitedForAtQuit() {
    static QList<QPointer<QThread>> workers;
    return workers;
}

// Starts a worker that frees itself when it ends, and makes quitting wait up
// to kQuitWaitMs for it. A worker still running while the program exits uses
// what the exit is destroying, and crashes. The wait is bounded because an
// audit or a review can take minutes.
//
// Call it on the GUI thread. A worker the caller itself waits for does not
// need it.
inline void startWaitedForAtQuit(QThread *worker) {
    auto &workers = workersWaitedForAtQuit();
    workers.removeIf([](const QPointer<QThread> &w) { return w.isNull(); });
    workers.append(worker);
    QObject::connect(worker, &QThread::finished, worker, &QObject::deleteLater);

    // ~QCoreApplication runs each routine once and forgets it, so the routine
    // clears the flag for a later application object in the same process.
    static bool hooked = false;
    if (!hooked) {
        hooked = true;
        qAddPostRoutine([] {
            const QDeadlineTimer deadline(kQuitWaitMs);
            for (const QPointer<QThread> &w : std::as_const(workersWaitedForAtQuit())) {
                // Its own deleteLater can no longer be delivered.
                if (w && w->wait(deadline)) delete w.data();
            }
            workersWaitedForAtQuit().clear();
            hooked = false;
        });
    }
    worker->start();
}
