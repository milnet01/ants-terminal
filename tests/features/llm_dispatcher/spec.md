# Feature: LlmDispatcher — bounded-concurrency job pool

## Problem

The review-dialog family (ANTS-1721/1722) dispatches a set of per-lane /
per-chunk briefs to the configured LLM endpoint in parallel, but bounded
so a large partition can't open dozens of sockets or blow the RAM budget.
ANTS-1727 § 2.2 adds `LlmDispatcher` — a bounded pool over `LlmClient`
with a `JobRunner` test seam so the scheduling logic is deterministically
testable without a network.

## Invariants under test (ANTS-1727)

- **INV-6** — never more than `maxConcurrent` jobs in flight.
- **INV-7** — every enqueued job runs exactly once; `allFinished` fires
  exactly once after the last completes. This holds for a runner that
  calls `done` before it returns, which re-enters `pump()` (ANTS-5000).
- **INV-8** — the dispatcher retains no `result.text` after emitting
  `jobFinished` (result forwarded by const-ref, never stored).
- **INV-9** — `cancelAll` clears the queue and emits `allFinished` once
  the in-flight set drains; no `jobFinished` for cancelled jobs. A
  `cancelAll` from inside a synchronous completion also ends the batch
  with one `allFinished` (ANTS-5000). A runner owner that aborts a job still
  completes it, or the batch never ends
  (`../review_dialog_base/spec.md` INV-32).
- **INV-14 (clamp)** — `maxConcurrent` is clamped to `[1, 4]`.
- **INV-15** (regression) — `enqueue` ignores an empty job list: it must
  not run `pump()` (and so must not emit `allFinished`) for a batch that
  was never queued. `ReviewDialogBase::startDispatch` relies on this so
  that dispatching with no lanes starts no round (see
  `tests/features/review_dialog_base/spec.md` INV-22).
- **INV-16** (ANTS-5105) — a runner that calls `done` before it returns is
  never re-entered: runner calls do not nest, and `allFinished` is emitted
  with no runner call on the stack, so an `allFinished` slot may delete
  the dispatcher. Tests: `Ants5105SynchronousRunnerIsNeverReentered`,
  `Ants5105AllFinishedSlotMayDeleteTheDispatcher` (the second fails only
  under ASan).
- **INV-17** (ANTS-7395) — once a job's result carries HTTP 429, no job
  queued at that moment starts. Each is reported through `jobFinished` as
  not sent, with `httpStatus` 429 and an error naming it, before the 429
  result itself; jobs in flight finish as usual and `allFinished` fires
  once. A job enqueued afterwards, even from a `jobFinished` slot, runs.
  Tests: `Ants7395RateLimitStopsStartingJobs`,
  `Ants7395SlotEnqueueAfter429StartsOnlyNewWork`.

## Test notes

Injected fake runner stores completion callbacks; the test fires them in
FIFO order to drive scheduling deterministically (no network, no event
loop — direct signal connections). Label `features;fast`.
