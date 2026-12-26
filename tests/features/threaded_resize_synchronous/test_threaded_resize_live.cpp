// ANTS-1781 — a resize while the parse worker is busy. Contract: spec.md.

#include "terminalgrid.h"
#include "terminalwidget.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QSemaphore>
#include <QSize>
#include <QThread>

#include <gtest/gtest.h>

#include <atomic>
#include <functional>

#include <fcntl.h>
#include <sys/ioctl.h>
#include <unistd.h>

namespace {

void spin(int ms) {
    QElapsedTimer t;
    t.start();
    while (t.elapsed() < ms) QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
}

struct Shell {
    TerminalWidget w;
    QThread *worker = nullptr;
    QObject *onWorker = nullptr;

    bool start() {
        w.resize(1000, 600);
        w.show();
        spin(3 * TerminalWidget::kResizeSettleMs);
        if (!w.startShell(QDir::tempPath(), QStringLiteral("/bin/sh"))) return false;
        spin(3 * TerminalWidget::kResizeSettleMs);
        worker = w.findChild<QThread *>(QStringLiteral("ants-vt-parse"));
        if (!worker) return false;
        onWorker = new QObject;
        onWorker->moveToThread(worker);
        return true;
    }
    ~Shell() {
        if (!onWorker) return;
        // Nothing posted by the test may outlive what it captured.
        QMetaObject::invokeMethod(onWorker, [] {}, Qt::BlockingQueuedConnection);
        onWorker->deleteLater();
    }

    // Returns once the worker is inside `busy`.
    void occupy(const std::function<void()> &busy) const {
        QSemaphore entered;
        QMetaObject::invokeMethod(onWorker, [&entered, busy] {
            entered.release();
            busy();
        }, Qt::QueuedConnection);
        entered.acquire();
    }

    QSize gridSize() { return {w.grid()->cols(), w.grid()->rows()}; }
    // The size the shell's own terminal reports.
    QSize ptySize() const {
        const QByteArray path = "/proc/" + QByteArray::number(w.shellPid()) + "/fd/0";
        const int fd = ::open(path.constData(), O_RDONLY | O_NOCTTY | O_CLOEXEC);
        struct winsize ws {};
        const bool ok = fd >= 0 && ::ioctl(fd, TIOCGWINSZ, &ws) == 0;
        if (fd >= 0) ::close(fd);
        return ok ? QSize(ws.ws_col, ws.ws_row) : QSize();
    }
};

}  // namespace

TEST(ThreadedResizeLive, AnOrdinaryResizeDoesNotWaitForTheWorker) {
    QSemaphore letGo;
    std::atomic<bool> timedOut{false};
    Shell s;
    ASSERT_TRUE(s.start());
    ASSERT_EQ(s.ptySize(), s.gridSize());
    const QSize before = s.gridSize();

    s.occupy([&] { timedOut = !letGo.tryAcquire(1, 3000); });
    s.w.resize(600, 400);
    letGo.release();
    EXPECT_NE(s.gridSize(), before) << "the resize did not reach the grid";

    QElapsedTimer t;
    t.start();
    while (s.ptySize() != s.gridSize() && t.elapsed() < 5000) spin(10);
    EXPECT_EQ(s.ptySize(), s.gridSize()) << "the shell never got the new size";
    EXPECT_FALSE(timedOut) << "the window waited for the busy worker";
}

TEST(ThreadedResizeLive, ForceRecalcSizeWaitsForAQueuedResize) {
    Shell s;
    ASSERT_TRUE(s.start());
    const QSize before = s.gridSize();
    s.occupy([] { QThread::msleep(300); });
    s.w.resize(600, 400);
    s.w.forceRecalcSize();
    EXPECT_NE(s.gridSize(), before);
    EXPECT_EQ(s.ptySize(), s.gridSize());
}
