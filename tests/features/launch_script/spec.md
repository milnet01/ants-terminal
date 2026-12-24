# The launcher starts the terminal

`launch.sh` copies the newest build to the user's data folder and runs it,
adding its standard error to a log file.

## Invariants

- **INV-1** — where the log file cannot be written, the terminal still starts.

## How it is tested

`test_launch_script.sh` runs a copy of the launcher with a stand-in binary,
a temporary data folder, and a folder where the log file should be.

**INV-2 (ANTS-8088)** — building `ants-mcpd` refreshes the installed copy only
from `build/` or `build-fast/` of a checkout that is not a linked worktree, and
never from a sanitizer tree.
