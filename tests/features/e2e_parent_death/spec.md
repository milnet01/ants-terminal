# Feature spec: an --e2e instance stops with its launcher (ANTS-7890)

`tools/e2e/run.sh` reaps the `--e2e` instances it starts in an EXIT trap.
A SIGKILL of the run skips that trap, and the instances ran on, each holding
a PTY. An `--e2e` instance now asks the kernel for SIGTERM when its parent
dies (`ants::dieWithParent`, `src/diewithparent.h`).

## Invariants

- **INV-1 / the instance stops when its launcher is killed.** A process that
  called `ants::dieWithParent()` receives SIGTERM when its parent is killed
  with SIGKILL.
- **INV-2 / only --e2e asks.** `main.cpp` calls `dieWithParent` only when
  `--e2e` is set: a normal terminal outlives the shell that started it.
