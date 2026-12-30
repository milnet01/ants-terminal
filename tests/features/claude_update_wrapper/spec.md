# Feature: Claude Code updates before each session started in an Ants tab

ANTS-7844, user request 2026-12-05. Claude Code's own updater finds a new
version once a session is working, and the update cannot be applied while
it works. So Ants updates Claude Code just before a session starts, however
it is started: `claude` typed in a tab, with flags or variables in front
(`claude --chrome`, `CLAUDE_CODE_EXPERIMENTAL_CODE_MODE=1 claude`), or
Ants's own launches (`MainWindow::claudeLaunch`), which type `claude`
into the tab.

The wrapper is `packaging/claude-wrapper/claude`. Ants writes it into
`<data>/ants-terminal/claude-wrapper/` at start and exports the folder as
`ANTS_CLAUDE_WRAPPER_DIR`.

## Invariants

**INV-1 — a session launch updates first.** On a terminal, `claude` with no
arguments, with options only, or with a prompt runs `claude update`, then
the real claude with the same arguments, after INV-9's name and INV-14's
add-on.

**INV-2 — other uses do not update.** A subcommand (`mcp`, `update`,
`doctor` and the rest of `claude --help`'s list), `-p`/`--print`,
`-v`/`--version` or `-h`/`--help` anywhere in the arguments, or a stdin or stdout that is not a
terminal runs the real claude straight away. `remote-control` is one of the
subcommands (ANTS-8071).

**INV-3 — the switch.** `"claude.update_before_session": false` in
`config.json` turns updating off. The wrapper reads it at each launch.

**INV-4 — the session starts anyway.** A failed update, or one still running
after `ANTS_CLAUDE_UPDATE_TIMEOUT` seconds (default 30), still starts the
real claude.

**INV-5 — variables pass through.** `X=1 claude` gives the real claude
`X=1`.

**INV-6 — the wrapper finds the real claude.** It skips every copy of
itself on PATH, so it runs neither itself nor the one of another Ants, whose tab
this Ants was started in.

**INV-7 — every tab reaches the wrapper.** While `ANTS_CLAUDE_WRAPPER_DIR`
is set, a tab's shell starts with that folder first on PATH and an exported
bash function `claude` that runs the wrapper. A startup file that puts
Claude Code's own folder first on PATH (a common `~/.bashrc` line) therefore
does not bypass it in bash; other shells rely on the PATH entry.

**INV-8 — install.** Installing writes the wrapper executable, byte for
byte the built-in copy, and leaves an identical copy untouched. Only a
terminal that opens a window installs it: a command-line call, such as
`--remote-json`, does not (`ClaudeSessionRequest.Inv6ClientExitCodes`).

**INV-9 — a session is named after its project (ANTS-7877).** A session
launch (INV-1's cases) with no `-n`, `--name` or `--name=…` in its
arguments runs the real claude as `claude -n <slug> …`. The slug is the
`export_slug` of the registered project in the roadmap store whose root is
the working folder or its nearest parent. A deregistered project is skipped.
Peers can then message the session by the same name after a restart.

**INV-10 — a second session gets a suffix.** When a live Claude Code
session already answers to the slug, the next one is `<slug>-2`, then
`-3`. A session is live when its record in Claude Code's `sessions/`
folder names it and its pid is running.

**INV-11 — no project, no name.** With no store, no matching project, or no
`sqlite3` command, the real claude gets no name, and
Claude Code names the session itself.

**INV-12 — one update serves every tab for 10 minutes (ANTS-7876).** A
launch within 10 minutes of a finished update, in any tab, starts at once
with no update. A failed or cut-short update does not count, nor does a
record dated in the future.

**INV-13 — tabs opened together update once (ANTS-7876).** While one tab
updates, another waits for it, for at most `ANTS_CLAUDE_UPDATE_TIMEOUT`
seconds, and then starts without an update of its own. The lock and the
record of the last update are `.update.lock` and `.updated` beside the
wrapper. Without the `flock` command every tab updates for itself.

**INV-14 — a session loads Ants's add-on (ANTS-7225).** A session launch
(INV-1's cases) adds `--plugin-dir <folder>`, the folder `claude-mod` beside
the wrapper's own, when that holds `hooks/hooks.json`. Its contract is
[`docs/specs/ANTS-7225-secret-masking-mod.md`](../../../docs/specs/ANTS-7225-secret-masking-mod.md)
INV-11.

**INV-15 — a choice for every project reaches each session (ANTS-6838).**
While `claude.override_until` in `config.json` is 0 or still to come, a
session launch (INV-1's cases) adds `--model` with `claude.override_model` and
`--effort` with `claude.override_effort`, each only where it is set. They go in
front of the user's own arguments, and Claude Code takes the last one given. A
value holding anything but letters, digits and `][._:@/-` adds nothing.

## Test surface

`test_claude_update_wrapper.cpp` installs the wrapper into a temporary
folder and puts a fake `claude` in another. The fake logs each call. Each
case starts a real `Pty`, so the wrapper sees a terminal, on a bash script
that runs `claude` the way a user would. INV-7's bash case puts the fake's
folder first on PATH, as `~/.bashrc` does, then types `claude`. INV-6's
case puts the fake's folder last and runs `command claude`, which skips the
function. The non-terminal case of INV-2 runs the wrapper through
QProcess. The INV-9 and INV-10 cases write a store with the `sqlite3`
command, and session records into a temporary `CLAUDE_CONFIG_DIR`. Without
`sqlite3` they print that they did not run. INV-13's cases hold the lock
from the test, and do the same without `flock`. Every other case runs with an
empty `XDG_DATA_HOME`, which is INV-11's no-store case.

## Not covered

Ants under Flatpak: the host shell does not get the terminal's environment,
so the wrapper is not installed there.

A session started outside an Ants tab gets no name from Ants. Two sessions
started in one project at the same moment can both take the bare slug.
INV-11's missing-`sqlite3` case has no test: PATH cannot hide `sqlite3`
from the wrapper without hiding the tools it needs, which share its folder.
