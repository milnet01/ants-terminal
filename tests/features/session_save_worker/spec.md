# Feature: a changed tab's session is compressed, hashed and written off the GUI thread

## Invariants

**INV-1 — an async save round-trips.** `SessionManager::saveSessionAsync`
followed by `waitForPendingSaves` leaves a blob that `loadSession` restores
to the same scrollback, cwd and pinned title.

**INV-2 — saves of one tab land in call order.** A synchronous
`saveSession` issued straight after an async save of the same tab wins:
the synchronous save waits for the async one first.

**INV-3 — a removed session stays removed.** `removeSession` waits for an
async save in flight, so that save cannot put the file back.

**INV-4 — an overshoot writes nothing and is reported once.** When the
compressed blob is over its file cap and scrollback was kept, the async
save leaves the prior blob in place. `takeOvershoot` returns true for that
tab once, then false. An async save whose write fails is reported the same
way (ANTS-7323).

**INV-5 — the blob is private without touching the umask.** The written
blob is mode 0600, and the process umask is unchanged by a save.

**INV-6 — the durability order is unchanged.** `SessionManager::writeBlob`
calls `writeFileAtomicOwnerOnly` (`src/secureio.h`). Source-scrape of that
function: `fsync` of the temp file, then `std::rename`,
then the post-rename `setOwnerOnlyPerms(path)`, then `fsyncParentDir`.
`saveSessionAsync` writes through `writeBlob` and `seal`, and never calls
`umask`.

**INV-7 — the forced save stays synchronous.** Source-scrape of
`MainWindow::saveAllSessions`: a forced save, and a tab whose async save
overshot, go through `SessionManager::saveSession`.

**INV-8 — the stream keeps the field-by-field layout.** The uncompressed
stream inside a `SessionManager::serialize` blob equals the same grid
written one field at a time with `QDataStream` (Qt 6.0 format), in stream
V4: each line is its cell count, its soft-wrap flag, its cells and its
combining marks, and a screen row holds only its used cells. Restoring that blob and
serializing again gives the same blob.

**INV-9 — the forced save skips an unchanged tab.** Source-scrape of
`MainWindow::saveAllSessions`: a forced save first waits for the queued
saves, then skips a tab whose save key matches and that `takeOvershoot`
does not report (ANTS-7323).

**INV-10 — a busy worker puts the timer save off.** `saveInFlight` is false
once `waitForPendingSaves` returns. Source-scrape of
`MainWindow::saveAllSessions`: after the synchronous branch, a tab whose
save would queue behind a busy worker is left unsaved, and one retry is
queued with `QTimer::singleShot`. Memory stays at two streams, and the GUI
thread does not wait (ANTS-7323).

## Rationale

ANTS-5131. Measured on `tests/perf/bench_session_save`, compression was
about half of a changed tab's save, all of it on the GUI thread. The grid
walk still runs on the GUI thread, because it reads the live grid.
The overshoot fallback and the synchronous close were decided by the user
on 2026-09-14.

## Test surface

`test_session_save_worker.cpp`: behavioural against `SessionManager` and
`TerminalGrid` under `XdgGuard`, plus source-scrapes of
`src/sessionmanager.cpp` and `src/mainwindow.cpp`.

## Regression history

- **ANTS-5131:** the save compressed, hashed and wrote on the GUI thread.
- **ANTS-7323:** the grid walk wrote each cell with four stream calls; a
  line's cells now go out as one block (INV-8 holds the bytes).
