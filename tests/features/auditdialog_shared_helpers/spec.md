# Feature: the audit dialog keeps one copy of each shared step

## Problem

The audit dialog repeated the same checks, wording and values in several
places, and the copies had drifted. `AuditDialog::lineIsCode` had no caller.

## Contract

**INV-1 — no dead classifier.** No audit-dialog source or `auditdialog.h`
names `lineIsCode`.

**INV-2 — one AI gate and default model.** The triage request paths ask
`aiConfigured(cfg)` and name their model through `aiModelOrDefault(cfg)`.
`aiConfigured` is the only reader of `cfg.aiEnabled()`, and the default
model is written once.

**INV-3 — one send confirmation.** `requestAiTriage`,
`onBatchTriageClicked` and `onDebtTriageClicked` ask through
`confirmAiSend`, which appends the plain-http warning, and none calls
`QMessageBox::question` itself.

Behaviour is unchanged; the plaintext-warning and triage tests lock it.

## Test

`test_auditdialog_shared_helpers.cpp` scrapes the audit-dialog sources with
comments stripped, in `test_claude`.
