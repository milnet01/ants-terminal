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

**INV-4 — one severity colour table.** `severityColor` holds the severity
colours; the filter pills, summary line, trend line and HTML export read it.

**INV-5 — one confidence band.** `kConfidenceHigh` and `kConfidenceMedium`
set the confidence colour bands for the finding pip and the HTML export.

**INV-6 — one has-a-line test (ANTS-5855).** `findingHasLine` says a
finding names a line: line 0 and the -1 default name none, so no renderer
prints `file:0`. Only the HTML export's script tests `line > 0` itself.

Apart from INV-6, behaviour is unchanged; the plaintext-warning and triage
tests lock it.

## Test

`test_auditdialog_shared_helpers.cpp` scrapes the audit-dialog sources with
comments stripped, in `test_claude`.
