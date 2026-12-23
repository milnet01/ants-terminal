# Feature: quitting waits for a running worker

A worker still running while the program exits uses what the exit is
destroying. The About window's version check did that and corrupted the heap.
`startWaitedForAtQuit` (`src/workerthread.h`) starts such a worker.

## Invariants

**INV-1 — a worker finishes before the application object goes.** A child
process starts a worker that sleeps, then writes a file saying whether the
application still exists, and returns at once. The child exits with 0 and the
file says it does.

**INV-2 — the wait is bounded, for all workers together.** A child process
starts three workers that never end. The child exits after one `kQuitWaitMs`,
not one for each worker.

**INV-3 — every worker is waited for.** Scrape of every `.cpp` and `.h` under
`src/`, comments removed: a thread made by `QThread::create` is started by
`startWaitedForAtQuit`, or the function that made it calls `wait` on it. One
gap is accepted: `LuaEngine` stops waiting for a `project_query` snippet stuck
past its deadline, and that thread can still be running at quit.

Test: `test_workers_waited_at_quit.cpp`, suite `WorkersWaitedAtQuit`, in the
`test_vt` bundle.
