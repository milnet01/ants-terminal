# Feature: audit results render once per run, without repeated lookups (ANTS-7312)

## Contract

Showing audit results (`AuditDialog::renderResults`) does each piece of
lookup work once per render.

## Invariants

- **INV-1** — a render while blame jobs run starts no second job for a line
  already being blamed. Two renders in a row over more files than
  `kMaxBlameJobs` allows at once start one `git blame` process per file.
  *Test:* `RenderWhileBlameRunsStartsNoSecondJob` — a real `git init`
  fixture; skips when `git` is not on `PATH`.
- **INV-2** — the "Since baseline" filter finds a finding's changed file by
  file name (`indexByFileName`), and answers as the scan of every changed
  file does, including when two changed files suffix-match one finding.
  *Test:* `FileNameIndexAgreesWithTheFullScan`.

## Regression history

- **ANTS-7312 (A-07-M1, full review 2026-12-03):** `enrichFindings` queued
  every uncached line, including lines whose job was still running, so a
  second render started a second `git blame` for those files.
