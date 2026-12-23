#pragma once

// SIGTERM and SIGINT, delivered to the event loop (ANTS-5655, ANTS-7308).
//
// A reboot, a logout or Ctrl+C in the launching terminal ends the process by
// signal, which skips the close and exit handlers. Here the signal handler only
// writes a byte to a pipe, and the event loop calls the callback.

#include <QSocketNotifier>

#include <functional>
#include <utility>

#include <csignal>
#include <fcntl.h>
#include <unistd.h>

namespace ants {

// Kills the process by SIGALRM after `seconds`, for a teardown that may hang: a
// worker joined with no time limit would keep it alive for good.
inline void armExitDeadline(unsigned seconds) {
    std::signal(SIGALRM, SIG_DFL);
    alarm(seconds);
}

// Calls `onSignal` on `context`'s thread, once for however many signals are
// waiting. The pipe is read empty first: a byte left in it would call back on
// every event-loop pass (ANTS-8050). Call it once a process.
inline void onQuitSignal(QObject *context, std::function<void()> onSignal) {
    static int pipeFds[2] = {-1, -1};
    if (::pipe2(pipeFds, O_CLOEXEC | O_NONBLOCK) != 0) return;
    struct sigaction sa {};
    sa.sa_handler = [](int) {
        const char c = 1;
        [[maybe_unused]] const ssize_t n = ::write(pipeFds[1], &c, 1);
    };
    sigemptyset(&sa.sa_mask);
    ::sigaction(SIGTERM, &sa, nullptr);
    ::sigaction(SIGINT, &sa, nullptr);
    auto *notifier = new QSocketNotifier(pipeFds[0], QSocketNotifier::Read, context);
    QObject::connect(notifier, &QSocketNotifier::activated, context,
                     [onSignal = std::move(onSignal)] {
        char waiting[64];
        while (::read(pipeFds[0], waiting, sizeof waiting) > 0) {}
        onSignal();
    });
}

}  // namespace ants
