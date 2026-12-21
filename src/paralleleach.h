#pragma once

// ANTS-7953 — one worker-thread loop for the callers that fan a list out
// over a few threads: debtsweepengine's blames, findsources' scoring and
// roadmapsource's record builds.

#include <atomic>
#include <cstddef>
#include <system_error>
#include <thread>
#include <vector>

// Calls fn(i) once for every i in [0, count), on up to maxThreads threads,
// the calling thread included; each takes the next index. A thread that
// cannot start leaves its share to the others. Returns once every call has.
// fn must be safe to run on several threads at once: write only slot i.
template <typename Fn>
void parallelEach(std::size_t count, unsigned maxThreads, Fn &&fn) {
    std::atomic<std::size_t> next{0};
    const auto work = [&] {
        for (std::size_t i; (i = next++) < count;) fn(i);
    };
    std::vector<std::thread> workers;
    for (unsigned t = 1; t < maxThreads && t < count; ++t) {
        try {
            workers.emplace_back(work);
        } catch (const std::system_error &) {
            break;   // no thread to be had: the threads already running take the rest
        }
    }
    work();
    for (std::thread &w : workers) w.join();
}
