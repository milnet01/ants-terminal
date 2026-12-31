# Build loops, presets and the local CI gate

## Faster loops

- `cmake --build build --target ants-terminal` skips the test binaries.
- `-DANTS_CCACHE=ON` (default). Keep the cache large: `ccache -M 20G` once;
  `ccache -s` to check.
- `-DANTS_USE_MOLD=ON` (default when `mold` is on PATH).
- `-DANTS_UNITY_BUILD=ON`: cold full builds only.
- `cmake --preset=fast`: isolated `build-fast/`, parallel test-bundle linking.

## CMake presets

Each: `cmake --preset=X && cmake --build --preset=X && ctest --preset=X`.

| Preset | Use |
|---|---|
| `default` | Release + Ninja in `build/`. |
| `workstation` | Release in `build-workstation/`, capped `-j3`. |
| `debug` | Debug + ASan/UBSan in `build-asan/`, serial tests. |
| `fast` | Release in `build-fast/` for hot iteration. |

## Backstop: `tools/safe-build.sh`

Wraps `cmake --build` in a memory-capped systemd scope. Use it after kernel
or Qt-major updates. **Cppcheck:** pass `--library=qt`, on Qt projects only.

## Fuzzing the terminal

`tools/fuzz-terminal.sh [seconds]` throws random output at `VtParser` and
`TerminalGrid` under ASan and UBSan. CI runs it nightly. Save an input it finds
in `tests/fuzz/corpus/` and the normal suite replays it. Contract:
`tests/features/terminal_fuzz_corpus/spec.md`.

Run `tools/vtparser-diff.sh` after tidying the parser to check that it still emits the same actions as HEAD.

## Screens against other terminals

`tools/compare-terminals.sh [case...]` runs vttest, vim, htop, tmux, neovim,
less and short byte streams on Ants' own screen, gives xterm and kitty the same
bytes, and compares the text row by row. CI runs it nightly. Nothing opens on
your desktop.

- A screen that matches neither terminal fails. One that matches either passes,
  since the two then disagree with each other; it is printed as a note.
- The cases are `tests/screens/cases.json`, one screen per line of `keys`. A
  screen that should differ goes in `tests/screens/known-differences.json` with
  its reason, and fails once it matches again.
- Colours and text styles are not compared.

## One build at a time

Every build the gate runs waits for one machine-wide lock, so two checkouts
or worktrees never compile at once (ADR-0005 D6). `tools/ci_workflow.py`
takes it for each `ci.yml` step that runs `cmake --build`, in the podman
containers too. `tools/safe-build.sh`, `tools/build-and-stage.sh` and
`tools/asan-nightly.sh` take it as well. Run a build by hand under it with
`tools/build-lock.sh cmake --build build`. A build that finds the lock held
says who holds it, and waits. Contract: `tests/features/build_lock/spec.md`.

## Local CI and the pre-push hook

- **`tools/ci-parity.sh --full` is this project's local CI.** It executes
  `.github/workflows/ci.yml`'s jobs through `tools/ci_workflow.py`. There is
  no second script. `--stress` adds CPU load.
- Hunt a flaky test with `ctest --test-dir build --repeat until-fail:5 -R <test>`.
- **Run `tools/setup-git-hooks.sh` once per clone.** It sets
  `core.hooksPath=tools/hooks`. How the push hook runs the gate is committed
  in `.ants/gate.conf`.
- `tools/hooks/pre-push` hands off to the machine-wide hook
  (`~/.claude/githooks/pre-push`). That hook runs the secret scan, works out
  what the push changes, and runs `tools/local-ci.sh` in the real checkout.
  It refuses a push from a tree with uncommitted or untracked files, or of a
  commit that is not HEAD.
  Where that hook is missing, the shim runs `tools/local-ci.sh` in full
  instead, without the secret scan or the clean-tree check.
- `tools/local-ci.sh` runs `ci.yml`'s `build-test` job in CI's own image
  (ubuntu:24.04: its GCC, mold and Qt 6.4) through
  `tools/qt62-guard.sh --job build-test --run-job`. A cold or stale image
  blocks the push: run that command (about 20 min, through `cc-job`), then
  push again. With no podman the job runs on this machine and the image leg is
  declared skipped. It also runs
  `build-asan` when `build-asan/` is warm, unless the last green sanitized
  run already covers the tree (`tests/features/prepush_asan_gate/spec.md`,
  INV-13); `rm build-asan/.ants-asan-passed` forces it. It runs the Qt 6.2 compile guard
  `tools/qt62-guard.sh --warm-only` beside the build-test job. On a push with compilable source or a changed
  `ci.yml`, a cold Qt 6.2 cache blocks the push: run `tools/qt62-guard.sh` (about
  11 min, through `cc-job`), then push again. A guard already running on this
  checkout blocks it too: wait for that run.
- `tools/ci-parity.sh` exits 3 when nothing failed but a requested job did not
  run (no podman).
- `tools/asan-nightly.sh` builds `build-asan/` each night, so its push leg
  stays warm enough to run. Install the 03:30 timer once per machine with
  `tools/asan-nightly.sh --install`; `--remove` takes it out. A night the
  machine was off, it runs after the next boot, at the lowest priority. It
  builds only, and steps aside while the push gate holds the tree.
- `quiet-machine queue` shows how many steps of a run are done. The gate,
  `ci-parity.sh`, `qt62-guard.sh`, `distro-guard.sh`, `perf-report.sh` and
  `packaging/release.sh` report them through their `tasks` function: a step
  added to one of them adds to its total and its `tasks +1`. The gate counts
  `ci.yml`'s steps itself.
- This box's newer Qt can pass a test CI's Qt fails (ANTS-5479's button
  test). Reproduce a CI-only failure with the `--run-job` command above.
- A push that `ci.yml`'s `paths-ignore` treats as docs-only runs
  `tools/local-ci.sh --docs`: no build, no suite. It runs the document checks
  for what the push touches: the README claim check, `check-roadmap.sh`, the
  standards checks, and the tests that read `CLAUDE.md`'s text, against the
  existing `build/`.
- `tools/ci-parity.sh --full` runs every job, including those the hook
  leaves to GitHub.
- `tools/ci-parity.sh --distro` builds and tests in `build-distro/` with the
  openSUSE package flags and LTO (`tools/distro-guard.sh`).
  `packaging/release.sh` runs it; the push hook and `--full` do not.
- A tool the GitHub runner lacks cannot be caught locally.
  `tests/features/ci_workflow_deps` checks the recipes statically. **A new
  carrier that runs `ctest` must be added to that test.**
- Escape hatches: `SKIP_LOCAL_CI=1` (skips the gate, keeps the secret
  scan) and `git push --no-verify` both need the user (`commits.md` § 2.3).
  So does each switch that drops one leg: `ANTS_PREPUSH_NO_ASAN=1`,
  `ANTS_PREPUSH_NO_QT62=1`, `ANTS_PREPUSH_NO_UBUNTU24=1` (runs the job on
  this machine, with no ubuntu:24.04 leg at all). The ASan leg's
  contract: `tests/features/prepush_asan_gate/spec.md`.
