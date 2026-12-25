# The local CI run executes ci.yml, not a copy of it (ANTS-5322)

**Why this exists.** `tools/ci-parity.sh` used to re-state
`.github/workflows/ci.yml`'s steps in shell (ANTS-4392). The two could drift,
and a drifted copy returns green for a pipeline that will fail —
`~/.claude/standards/local-gate.md` § 3. Now `tools/ci_workflow.py` runs each
job's own `run:` steps, and `ci-parity.sh` only picks the jobs.

## Invariants

**INV-1 — every `run:` step of a host job is executed as ci.yml writes it.**
For `build-test`, `build-asan` and `cppcheck`, `ci_workflow.py plan <job>`
lists every `run:` step, and every line of each step's script appears in the
plan unchanged. No step is dropped, reordered or rewritten.

**INV-2 — `ci-parity.sh` carries no copy of a step.** No non-comment line of
it invokes `ctest`, `cppcheck`, `cmake --build`, `appstreamcli`,
`desktop-file-validate`, `groff` or `shellcheck`. Every job id
in ci.yml appears in its `host_jobs` or `container_jobs` list, which is what
its own start-up check enforces at run time.

**INV-3 — a step runs with the runner's semantics.** On a fixture workflow:
the workflow's, the job's and the step's `env` apply, `CCACHE_*` included
(ci.yml points them at its own `.ccache/`, so its cap bounds that cache and not
the developer's); `working-directory` sets the cwd; `CI=true` and `LC_ALL=C.UTF-8` are
set and `DISPLAY`, `BASH_ENV` and `ANTS_GATE_SKIPPED` are not; `timeout <duration> cmd` runs `cmd`; after a failing
step a later step runs only if it has `if: always()`; the run exits non-zero.

**INV-4 — what has no local meaning is refused, not guessed.** Each of these
makes `plan` exit 3: an unknown `uses:` action, or a `uses: ./dir` whose `action.yml` is missing, not a plain composite, or called with an input it does not declare; an unknown `${{ }}`
expression; a step `if:` other than `always()` or the ones INV-6 and INV-7 name; a key the runner does not
understand at workflow, job or step level. A job's `permissions` is understood:
it scopes GitHub's token, which no local run holds (`defaults`, `strategy`,
`container`, `continue-on-error` and the rest); and a `run:` that reads a
`GITHUB_*` or `RUNNER_*` variable the runner does not set, which includes
writing `$GITHUB_ENV`, `$GITHUB_PATH` or `$GITHUB_OUTPUT`. A refused job fails
`tools/ci-parity.sh`; it is never skipped. A job-level `if:` other than the
one INV-5 names is refused too.

**INV-5 — a job gated off push still runs locally (ANTS-5343).** A job whose
`if:` is exactly `github.event_name != 'push'` is planned and run, and the
plan names the condition as `not on push`. GitHub skips such a job on a push;
locally the caller chose the job by name (the pre-push hook, `ci-parity.sh`),
so the condition has already been decided.

**INV-6 — a step gated on the push gate skips there (ANTS-5375).** A step
whose `if:` is exactly `env.ANTS_PUSH_GATE != '1'` runs when that variable is
unset and is planned as a skip, naming the push gate, when it is `1`. The
pre-push hook sets it; GitHub never does, so the step always runs there.
`ci.yml`'s serial perf step carries the condition, by the user's ruling
(2026-09-26) that a wall-clock budget on a shared workstation is GitHub's to
enforce. The test clears the variable before planning, so INV-1 holds inside
the hook too.

**INV-7 — a GitHub-only step never runs locally (ANTS-5532).** A step whose
`if:` is exactly `always() && github.token != ''` is planned as a skip naming
GitHub's cache store, and INV-1 does not count it. Its body is not expanded,
so its `${{ github.token }}` is not refused. Every step in ci.yml that runs
`tools/ci-prune-caches.sh` carries the condition: that script deletes entries
from GitHub's cache store, and locally it would reach the real store through
the developer's own `gh` login.

**INV-8 — a step runs with GitHub's bash flags (ANTS-6630).** A step with no
`shell:` key runs as GitHub's `bash -e`, without pipefail, so `false | true`
passes. A step with `shell: bash` runs with `-eo pipefail`, so the same line
fails the step.

**INV-9 — a local composite action is run as its steps (ANTS-7997).** A step
`uses: ./dir` is replaced in the plan by the steps of `dir/action.yml`, each
named `<call name> / <step name>`. The caller's `with:` fills `${{ inputs.X }}`
and the `inputs.X == 'v'` terms of an `if:`; a step whose term is false is
left out. The caller's `if: always()` applies to every step. `ci.yml`'s cache
steps are one such action (`.github/actions/ci-cache`), so INV-7's prune is
read from the action file.

**INV-10 — `--distro` builds with the package flags (ANTS-7965).**
`ci-parity.sh --distro` on its own runs no ci.yml job. It runs
`tools/distro-guard.sh`, which configures `build-distro/` with rpm's
`%{optflags}` and LTO flags, link threads capped at 4, builds it under the build lock and runs the
suite there. No ci.yml job does this, so `--full` leaves it out.

**INV-11 — `--qt62-clean` does not swallow the other flags.** With another job
flag it cleans, then runs that job. Alone, it only cleans.

**INV-12 — a build a signal ended says so (ANTS-8091).** When a `cmake --build`
step is killed, `run` exits 128 plus the signal, so a caller that marks an
interrupted tree keeps the mark. Every other failure exits 1.

**INV-13 — `ci-parity.sh --asan` shares `build-asan/` safely (ANTS-8091).** It
waits for the tree's lock, marks the tree while it builds, and cleans a marked
tree first. `ANTS_ASAN_DIR` names another tree, so the test never touches the
one the push gate may hold.

**INV-14 — a requested job that did not run is not a pass (ANTS-8091).** With no
podman, `ci-parity.sh` lists the container job as skipped and exits 3.

**INV-15 — a path filter means what it means to GitHub (ANTS-8094).** `*` stops
at `/` and `**` does not; `?` and `+` repeat the character or `[set]` before
them. A form with no local meaning refuses.

## Not covered

The podman legs (`tools/qt62-guard.sh`) run their own two-line compile inside
the container; only their package list is taken from ci.yml. That compile's
flags and cache settings are locked to ci.yml by `ci_guard_parity`.

The test exits 77 (skipped) when PyYAML is absent. ci.yml installs
`python3-yaml` in the jobs that run the suite so CI does not skip it.
