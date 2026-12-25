# One build at a time, machine-wide (ANTS-4906)

**Why this exists.** Two builds at once, from two checkouts or worktrees of
this project, can run the machine out of memory: `JOB_POOLS` caps one build,
not two. ADR-0005 D6 decides the remedy: an `flock` that every build takes,
at one path every acquirer names. A second build waits rather than fails.
`tools/build-lock.sh` is that lock. `tools/ci_workflow.py` takes it for
every ci.yml build step, so the push gate and `tools/ci-parity.sh` take it,
on the host and in their podman containers.

## Invariants

**INV-1 — one path.** `tools/build-lock.sh --path` prints
`$XDG_STATE_HOME/ants-terminal/build.lock`, or
`$HOME/.local/state/ants-terminal/build.lock` when `XDG_STATE_HOME` is unset
or empty. `ANTS_BUILD_LOCK`, when set, replaces it. A run creates the
directory and the file when they are missing.

**INV-2 — a second build waits.** While another process holds the lock,
`tools/build-lock.sh COMMAND` does not run COMMAND, and says on stderr that
it is waiting, naming the holder's `ANTS_BUILD_LOCK_LABEL`. Once the lock
is released, it runs COMMAND.

**INV-3 — the command's status is the script's.** A command exiting 7 makes
the script exit 7.

**INV-4 — no unlocked build.** When the lock file cannot be created, opened
or locked, the script exits 4 and does not run COMMAND.

**INV-5 — the lock lasts as long as the build.** COMMAND and its children
hold the lock. Killing COMMAND leaves it held while a child still runs, and
it is free once the last of them exits.

**INV-6 — the runner locks build steps only.** On a fixture workflow,
`tools/ci_workflow.py run` runs a step containing `cmake --build` while the
lock is held, and a step without it while the lock is free. `plan` marks the
build step, and only it, as taking the lock.

**INV-7 — the container builds take the host's lock.** `tools/qt62-guard.sh`
mounts the directory of `tools/build-lock.sh --path` into its container and
sets `ANTS_BUILD_LOCK` to the lock file inside that mount.

## Not covered

A build started with plain `cmake --build` takes no lock. Colony's worker builds take it from phase 3
(ADR-0005 D6). The test exits 77 without `flock`, and skips INV-6 and INV-7 without PyYAML.
