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
- **INV-6** — a check stopped at its timeout keeps the findings of the
  whole lines it had printed, and `CheckResult::incomplete` says it timed
  out. One that prints `kFilesCheckedMarker` lines also says how many files
  it checked and how many are left. With no finding it gives a tool-health
  row instead (ANTS-7978). *Test:* `ATimeoutKeepsWhatWasFound`.
  The tools that read file by file print those lines (cppcheck, clang-tidy,
  clazy, Pylint, ShellCheck, Luacheck; ANTS-8025). *Test:*
  `FileByFileToolsReportEachGroup`.

## Tests

`test_audit_checks_concurrent.cpp`, in the `test_dialogs` bundle, drives
a real `AuditDialog` through `runChecksForTest` over `/bin/bash -c`
checks in a temporary project. Before ANTS-7313, Cancel blocked for
500 ms on a process ignoring SIGTERM, and a timeout held the event loop
as long; the 400 ms limits sit between that and the new code, with room
for a loaded machine. INV-1 and INV-2 end by waiting for each stopped
process to free itself after the dialog closes: one still waiting when the
binary exits is a leak to LeakSanitizer.
