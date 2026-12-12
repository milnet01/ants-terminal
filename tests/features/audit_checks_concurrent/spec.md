# Feature: audit checks run side by side, and stopping one never waits (ANTS-7313)

## Contract

`AuditDialog` runs each selected check on a process of its own. A light
check (`AuditCheck::light`: grep, find or in-process) runs beside other
light checks, up to `AuditDialog::kMaxLightChecks` at a time. Any other
check runs alone. Stopping a check, on Cancel or at its timeout, never
waits on the GUI thread.

## Invariants

- **INV-1** — Cancel returns without waiting for checks whose processes
  ignore SIGTERM, and each check it cut short gets a warning row.
  *Test:* `CancelDoesNotWaitForAProcessIgnoringTerm`.
- **INV-2** — a check that times out is stopped without holding up the
  event loop. *Test:* `TimeoutDoesNotHoldTheEventLoop`.
- **INV-3** — light checks run side by side, never more than
  `kMaxLightChecks` at once. *Test:* `LightChecksRunSideBySide`.
- **INV-4** — a check that is not light runs alone. *Test:*
  `AHeavyCheckRunsAlone`.
- **INV-5** — the results keep the catalogue's order, whichever check
  finishes first. *Test:* `ResultsKeepCatalogueOrder`.

## Tests

`test_audit_checks_concurrent.cpp`, in the `test_dialogs` bundle, drives
a real `AuditDialog` through `runChecksForTest` over `/bin/bash -c`
checks in a temporary project. Before ANTS-7313, Cancel blocked for
500 ms on a process ignoring SIGTERM, and a timeout held the event loop
as long; the 400 ms limits sit between that and the new code, with room
for a loaded machine. INV-1 and INV-2 end by waiting for each stopped
process to free itself after the dialog closes: one still waiting when the
binary exits is a leak to LeakSanitizer.
