# Feature: old session logs delete themselves

Contract for ANTS-5636. `src/sessionlogs.h`; the 1 GB cap on each log is
`tests/features/session_log_cap/spec.md`.

The user decided on 2026-10-10: the log folder stays where it is, and an age
limit alone stops it growing.

- **INV-1** — `SessionLogs::removeOlderThan(days)` deletes each
  `session_*.log` in the log folder last written more than `days` ago, and
  nothing else: not a newer log, another file, or a link. 0 deletes nothing.
- **INV-2** — A log a tab is still writing stays, however long ago its last
  write was. It goes on a later sweep, once logging stops.
  A copy of Ants from before this feature, still running, does not mark its logs.
- **INV-3** — The `session_log_keep_days` setting is 30 unless set, held to 0
  to 3650. Settings → General shows it, 0 as "Forever", and saves it.
- **INV-4** — A window sweeps when it opens and once a day, with the setting
  as it is then, so a change needs no restart.
- **INV-5** — Where the settings file or this value cannot be read, nothing is
  deleted: the user may have chosen "Forever".

Tests: `test_session_log_age.cpp`. INV-4's test fires the daily timer itself.
