# Feature: onVtBatch runs its work as named phases in a stated order

## Problem

`TerminalWidget::onVtBatch` was one long function. The DEC 2026 snapshot
it captures before the actions and releases after scroll anchoring sat far
apart, and nothing stated that the order matters.

## Contract

**INV-1 — the phases run in order.** `onVtBatch` calls `beginBatch`,
`applyBatchActions`, `anchorScrollToBatch`, `releaseSyncOutput`,
`recordBatchOutput` and `noteBatchOutput` in that order, and acknowledges
the batch to the worker (`drainAck`) after all of them.

**INV-2 — each phase owns its step.** Only `applyBatchActions` calls
`processAction`, only `beginBatch` calls `captureScreenSnapshot`, and only
`releaseSyncOutput` calls `harvestOutputDamage`.

Behaviour is unchanged; the sync-output, session-log, plugin-output,
pointer-shape and output-damage tests lock it.

## Test

`test_vtbatch_phases.cpp` scrapes `terminalwidget.cpp` with comments
stripped, one test per invariant.
