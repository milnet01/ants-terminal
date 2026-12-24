# cc-job bundle (ANTS-5629)

Ants Terminal ships `cc-job` at `<bindir>/cc-job`. It runs a long command in
its own `systemd --user` unit, so relaunching Ants does not kill it. The
source is `packaging/cc-job/cc-job`.

- **INV-1** — Installing the `cc-job` component puts an executable
  `bin/cc-job` under the prefix.
  *Breaks when:* the install rule is dropped, or installs without the
  execute bit.
- **INV-2** — `cc-job --help` names both needs: `systemd --user`, and
  Konsole for `watch`.
- **INV-3** — With `CC_JOB_DIR` unset, the log dir is
  `$XDG_STATE_HOME/cc-job`, created on first run.
- **INV-4** — `cc-job watch <name>` with no konsole on `PATH` exits `2`
  with a message naming Konsole.

- **INV-5** — A variable exported to `cc-job start` reaches the job with its
  exact value, and `--help` says so.
  *(ANTS-8071)* That holds for names cc-job uses itself, such as `log`,
  `rec`, `vars` and `name`, and none of them redirects the job's files.
  *Breaks when:* a test job silently falls back to its defaults, such as a
  live database.
- **INV-6** — The session's own variables, such as `CLAUDE_CODE_SESSION_ID`
  and `ANTS_MCP_SOCKET`, do not reach the job.
- **INV-7** — Exported values travel in a mode 0600 file that is gone once the
  job has started, and not on `systemd-run`'s command line.
- **INV-8** — Plain `cc-job status` runs no per-job `systemctl is-active`.
  *Breaks when:* its cost grows with the jobs kept, as it did: 188 s for 4,012
  jobs, measured 2026-11-02.
- **INV-9** — Plain `status` lists running jobs, then the newest 20 others by
  log time, then a line counting the rest and naming `--all`. `status --all`
  lists every job by name, and `--help` names it. Both work where the state
  dir is a symlink.
- **INV-10** — If `list-units` fails, `status` asks per job, so a running job
  never reads as finished.
- **INV-11** — `start` records `CLAUDE_CODE_SESSION_ID` as the job's owner,
  and `status` shows its first eight characters. *(ANTS-6844)* It also adds
  the job's name to `owners/<session>.list`.
- **INV-12** — `clean --mine` removes only finished jobs this session owns
  whose output `tail` has shown, and names each job it kept. *(ANTS-6844)* It
  finds them through this session's list, never by reading every record, and
  skips a listed name whose record now names another owner; a record no list
  names is left to `prune`. A kept job stays listed. `--force` drops
  the shown condition, never the finished one. With no session id it exits
  `2` and removes nothing. `--help` names it. An interrupted run forgets no
  listed job.
  *Breaks when:* one session's tidy-up deletes another session's logs, as
  reported 2026-11-04 (ANTS-6370).
- **INV-13** — `wait <name> --summary [N]` prints the status line, which
  carries the exit code and the log path, then the log's last N lines; N
  defaults to 5. `--grep RE` prints the lines matching the extended regex
  instead: all of them, or the last N when `--summary N` is also given. Both
  exit with the job's code and count as showing the log, except a `--grep`
  that printed no line, which leaves it unread. A plain `wait` prints
  the status line only. An unknown option exits `2`. `--help` names both.
  *Breaks when:* a session reads a whole log to learn how a job ended
  (ANTS-5701).
- **INV-14** *(ANTS-6764, user decision 2026-11-13)* — `prune` removes each
  finished job whose log was last written more than 30 days ago, shown or not,
  unless a file under Claude Code's `sessions/` folder names the job's owner
  as a running session. *(ANTS-6844)* It removes an ended session's
  `owners/` list untouched for as long. `--older-than N` sets the limit in days; a
  non-numeric limit exits `2`. A running job is never removed. `start` runs
  the same prune first, at most once a day. `--help` names it.
  *Breaks when:* finished jobs pile up for ever and slow every listing.
- **INV-15** *(ANTS-6538, user decision 2026-11-17)* — `start` under a name
  whose log is non-empty and not yet shown moves that log to `<name>.prev`,
  replacing any older one, and prints a line naming it. A shown or empty log
  is cleared as before. `status --all` lists no job for a `.prev` file.
  `clean` and `prune` remove it with the job.
  *Breaks when:* re-using a job name wipes output nobody has read.
- **INV-16** *(ANTS-6651)* — `clean <name>` stops only the watch units named
  `cc-job-watch-<name>-<digits>.service`, so cleaning job `a` leaves the watch
  windows of jobs `a-b` and `a-2` open.
  *Breaks when:* cleaning one job closes the watch window of another whose
  name begins with it.
- **INV-17** *(claude-config request, 2026-12-22)* — `wait <name>` exits `2`
  and reads nothing when the job's record names another session and a folder
  that is neither the caller's, inside it, nor around it. The message names
  that folder and `--foreign`, which waits anyway. The owning session, a
  restarted session in the job's folder, a record with no owner, and a caller
  with no `CLAUDE_CODE_SESSION_ID` all wait as before. `--help` names it.
  *Breaks when:* two projects use one job name and one reads the other's pass
  as its own.
- **INV-18** *(claude-config request, 2026-12-22)* — `tail <name>` takes its
  line count bare (`tail x 20`) or as `-n 20`. Anything else exits `2` and
  leaves the log unread. So does `tail` or `summary` on a job still running, whose
  later output nobody has seen (ANTS-8063).
- **INV-19** *(claude-config request, 2026-12-23)* — When `systemctl` cannot
  reach systemd, no command reads the job as ended. `wait` asks again, for up
  to five minutes, unless the job has recorded its exit code; `status` says
  unknown; `start` and `clean` refuse, and `clean --mine` and `prune` keep the
  job.
  *Breaks when:* a busy machine refuses one connection and a running job is
  reported as stopped, or its log is deleted.

- **INV-22** *(ANTS-8071)* — Two `start`s of one name at the same moment
  start one job; the other is refused as already running.
- **INV-20** *(ANTS-5737)* — `summary <name> [N]` prints the status line, then
  tests passed and failed from ctest, pytest, cargo test and GoogleTest output,
  then each failing test's name. GoogleTest lines are left out where ctest
  printed a total, since ctest repeats its tests' output. Where the log has no
  totals, or the job failed with no failing test, it prints the lines that look
  like errors, less those matching a line of `.ants/job-noise` in the job's
  project. N, default 20, caps each list, and a last line counts the rest. It
  exits `0` whatever the job's code, and counts as showing the log only when it
  found something. `--help` names it.
  *Breaks when:* a session reads a whole log to learn which tests failed.
  *(ANTS-8071)* An invalid pattern in `.ants/job-noise` is reported and the
  file ignored; a NUL byte in the log, or an exception named like
  `TypeError:`, hides no error line.
- **INV-21** *(ANTS-6774)* — `status --here`, with or without `--all`, lists
  only jobs started under the current git root, or under the current folder
  outside a repository. A folder whose name merely begins the same is another
  project. Every status line names the job's folder. `--here` with a job name
  exits `2`. `--help` names it.
  *(ANTS-8071)* A job started through a symlinked path is listed too.
  *Breaks when:* a session searches every project's jobs to find its own.

The test starts its job through a stand-in `systemd-run`, so it needs no
`systemd --user`.

Test: `test_cc_job_bundle.sh`, ctest name `cc_job_bundle`.
