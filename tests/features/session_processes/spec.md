# processes — what a session left running (ANTS-5172)

`processes` lists what runs in the caller's tab, the TCP ports it listens on
and the project's cc-job jobs. It stops a process the caller's Claude started,
with everything below it. `ants-mcpd` alone serves it, so a new build arrives on a reconnect and no
terminal restart is needed. It keeps no state, so it has nothing to stop or
start of its own.

The seam is `sessionprocs::serve` in `src/sessionprocesses.cpp`. Tests hand it
a made-up `/proc`; the stop cases run short sleeps of their own.

## Invariants

- **INV-1 — the caller's group.** Its root is the child of the nearest
  `ants-terminal` above the server, reported as `root:"shell"`. With no
  terminal above, it is the nearest Claude Code above, `root:"claude"`. Every
  process below the root is listed; the server itself and ended processes are
  not. `all_tabs` adds each other tab's shell. A direct child of a Claude that
  lacks its `CLAUDE_PID` mark was not started by a command, so it carries
  `helper:true`: one of Claude's own servers.
- **INV-2 — a process that let go of its parent is still found.** It joins the
  group of the Claude its `CLAUDE_PID` names, unless it is older than that
  Claude, else of the tab its `ANTS_OSC133_TAB` names. With neither of its
  own, the nearest mark above it counts. What another live Claude started
  never joins by the tab's mark. The topmost such process carries
  `detached:true`.
- **INV-3 — ports.** A row lists the TCP ports, IPv4 and IPv6, its process
  listens on. A connection that is not listening is no port. `port` finds the
  holder anywhere, and `in_use` is true when the holder cannot be read.
- **INV-4 — no secret in a reply.** The value of a password, token, secret or
  API-key option is masked, however short, and so is everything
  `CommandLedger::redacted` knows. Folders and log tails go through it too. A
  log line whose start was cut off is left out.
- **INV-5 — jobs.** Those started in or below the project are listed; a job is
  `running` while a process is in its unit, else `finished` with its exit code,
  else `stopped`. Running jobs come first, then the newest ended ones, ten at
  most out of the newest 300 records; `jobs_truncated` says older ones may be
  left out. A unit with no record is no job. `tail_lines` bounds the log lines.
- **INV-6 — stop refuses, and signals nothing.** `not_found` when `start` is not
  the process's own. `process_protected` for a process outside the caller's
  group, for one that neither the caller's Claude nor one that has ended
  started, and for a tree holding the caller, a Claude, an Ants terminal or a
  process in another terminal window than the caller's. What runs below an Ants
  terminal with no Claude between is the user's, also when a Claude started
  that terminal. A Claude that lives but is not recognised counts as another
  one. A row `stop` would refuse carries `protected:true`.
- **INV-7 — stop ends the whole tree.** SIGTERM first; what is left after
  `grace_ms` gets SIGKILL and is in `killed`. One that cannot be signalled is
  in `not_permitted` or `still_running`. The session's other processes live
  on.
- **INV-8 — bad arguments** refuse `bad_args`: a `port`, `pid`, `start`,
  `tail_lines` or `grace_ms` that is no whole number in range, and a stop
  without `pid` or `start`.

A process started after the stop has looked, by one that then ends on SIGTERM,
is not ended. It runs on, and `list` still shows it.

## Test

`test_session_processes.cpp`, in `test_core`.
