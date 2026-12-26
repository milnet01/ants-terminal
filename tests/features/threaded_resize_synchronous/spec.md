# Threaded resize

**Status:** locked in 0.7.0; reworked by ANTS-1781.

## Contract

The parse worker owns the PTY, so the GUI thread asks it to set the PTY's
window size. The grid takes its new size on the GUI thread first.

1. **An ordinary resize does not wait.** `recalcGridSize` queues the call, so
   a worker busy with heavy output cannot freeze the window.
2. **`forceRecalcSize` waits.** When it returns, the PTY has the grid's size,
   also where an ordinary resize was still queued. `cmdResizeWindow` replies
   only after it (ANTS-6864).
3. **The first size is set before the first paint.** `startShell` calls
   `start` with `Qt::BlockingQueuedConnection`.
4. `VtStream::resize` and `write` are public slots, because `invokeMethod`
   finds them by name.

Queuing does not make the shell learn its size later: the worker reaches the
call after the same work either way. Keys typed after a resize still reach
the PTY after it, because both go through the worker's event queue in order.

## Test

- `test_threaded_resize_live.cpp` (`test_chrome`): statements 1 and 2, with a
  real shell and the worker held busy.
- `test_threaded_resize_synchronous.cpp` (`test_core`): statements 3 and 4, a
  source check.
