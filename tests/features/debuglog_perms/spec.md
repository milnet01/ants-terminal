# Feature: `debug.log` lands 0600 on first open

## Problem

`DebugLog::setActive()` opens
`$XDG_DATA_HOME/ants-terminal/debug.log` in append mode via
`QFile::open`. The file inherits the process umask — typically 0022
on desktops, so the log lands at 0644 by default.

The log can contain material that should never be world-readable:

- **PTY data** — when the `pty` or `input` categories are enabled,
  keystrokes and command output (including passwords typed under
  no-echo) flow through log lines.
- **Network responses** — the `network` category logs AI-dialog
  request bodies and response bodies. Response bodies routinely
  include bearer tokens echoed back by misbehaving servers.
- **OSC 133 forgery HMAC material** — the `vt` and `signals`
  categories include digest inputs around shell-integration events.
- **Claude transcript tails** — the `claude` category logs the
  transcript-tail parse state, which includes message content.

Any other user on the host can read a 0644 `debug.log` if the
`$XDG_DATA_HOME/ants-terminal/` directory permits traversal.

## External anchors

- [CWE-732 — Incorrect Permission Assignment for Critical Resource](https://cwe.mitre.org/data/definitions/732.html):
  exact shape — intended owner-only access, actual file lands at
  process umask.
- [XDG Base Directory Specification](https://specifications.freedesktop.org/basedir-spec/latest/):
  `$XDG_DATA_HOME` is documented as user-scope but does not mandate
  perms on individual files; callers must enforce.
- Project convention: every other
  `$XDG_DATA_HOME/ants-terminal/` file
  (`sessions/*.bin`, `config.json`, `settings.local.json`,
  `.remotecontrol.sock`) already calls `setOwnerOnlyPerms`.
  This spec originally called the debug log "the last outlier". That
  was not true — `logs/session_*.log` and `recordings/*.cast` had
  never been enumerated, and were fixed under ANTS-4456. Their
  contract is `tests/features/session_capture_perms/spec.md`.

## Contract

### Invariant 1 — open leaves the file at 0600 under umask 0022

After the first `DebugLog::setActive(<any non-zero mask>)` call,
`stat(debug.log).st_mode & 0777 == 0600`, even when the process
umask is 0022 at the moment of open.

### Invariant 2 — clear keeps logging open at 0600

If `DebugLog::clear()` is called while at least one category is
active, it closes the file, removes it, and immediately reopens it
empty. The reopened file lands at 0600. (ANTS-1190 — pre-1190
behaviour was "remove and leave closed", which silently dropped
every subsequent log line until the user toggled a category off
and on. The fix routes `clear()` through the same
`openLogFileLocked()` helper as `setActive()`.)

### Invariant 3 — pre-existing wider perms are narrowed

If a pre-existing `debug.log` from an older build (pre-fix) sits at
0644, the first `setActive` call on the new build narrows it to
0600 rather than appending to the wider file. This is why we call
`setOwnerOnlyPerms` on both the open `QFileDevice` and the path
string — path-level covers the inode state when append reuses the
existing file.

### Invariant 4 — `secureio.h` is the chosen helper

The fix uses the project-wide `setOwnerOnlyPerms` helper from
`src/secureio.h`, not an ad-hoc `QFile::setPermissions` call with a
literal bitmask. This is the audit-rule-enforced pattern
(`setPermissions_pair_no_helper`). Asserted via source-grep.

### Invariant 5 — every message is escaped where it is written

`DebugLog::write` passes each message through `escapeForLog`, so a newline
in any caller's text lands as `\x0a` and cannot start a forged line
(CWE-117). No call site escapes on its own. Test:
`WriteEscapesEveryMessage`.

### Invariant 6 — the `autoswitch` category is wired

`autoswitch` round-trips through the category name table and
`ANTS_DEBUG=autoswitch` parses to that bit alone (ANTS-1976). Test:
`AutoSwitchCategoryRoundTrips`.

### Invariant 7 — secret shapes are redacted before they are written

A message holding a secret shape reaches the file redacted. Test:
`SecretShapesAreRedactedBeforeTheyAreWritten`.

## How this test anchors to reality

The test:

1. Sets umask to 0022 (POSIX default on most distros — the
   worst-case public-readable default).
2. Points `DebugLog::logFilePath` at an isolated per-test directory
   via an `XDG_DATA_HOME` override (TempLocation-based UUID) so
   parallel runs don't collide.
3. Calls `DebugLog::setActive(DebugLog::Events)`.
4. `stat()`s the file and asserts mode == 0600.
5. Calls `DebugLog::clear()` + `setActive()` again and re-asserts
   0600.
6. For I3, creates a pre-existing 0644 file in the target directory
   before `setActive`, then verifies it's 0600 after open.
7. Source-greps `src/debuglog.cpp` for `#include "secureio.h"` and
   the `setOwnerOnlyPerms` call name to lock I4.

## Regression history

- **Introduced:** pre-0.7.0, when DebugLog first landed. The file
  has always been opened with default umask.
- **Flagged:** 2026-04-23 /indie-review cross-cutting theme (Tier 2
  hardening sweep: `debug.log` 0600 perms).
- **Fixed:** 0.7.20 — `setOwnerOnlyPerms` called on both the
  opened QFile and the path string immediately after successful
  open, before the session header is written.
