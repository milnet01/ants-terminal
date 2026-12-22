# Feature: a finished worker never calls into a destroyed object

ANTS-8007. `QFuture::then(context, fn)` asserts on Qt 6.4 when the worker
finishes after `context` was destroyed. A tab closed while its shell history
was still loading aborted a debug build. `onFutureFinished`
(`src/futurecallback.h`) replaces it.

## Invariants

**INV-1 — a destroyed context drops the call.** The context is destroyed, then
the future finishes: the process survives and the callback never runs. With
`then(context, fn)` this aborts on Qt 6.4 and passes on newer Qt.

**INV-2 — a finished future calls back once, later.** The callback runs on the
context's thread with the result, after `onFutureFinished` has returned, also
when the future had already finished.

**INV-3 — a cancelled future does not call back.**

**INV-4 — no source uses `then` with a context.** Scrape of every `.cpp` and
`.h` under `src/`: none calls `.then(this`.

Test: `test_future_context_callback.cpp`, suite `FutureContextCallback`, in the
`test_vt` bundle.
