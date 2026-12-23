# Feature: refreshing a mirrored standard reports a failed write

Test contract for ANTS-6062. `tools/check-standard-mirrors.sh --write` copies
each owner back into its mirror.

## Invariants under test

- **INV-1** — a mirror that cannot be rewritten makes the run exit 1 and is
  named; it is not reported in sync.

## Test plan

`test_standard_mirrors.sh` runs the real script in a throwaway git repo, with
a `mv` on PATH that fails.

Label: `features;fast`.
