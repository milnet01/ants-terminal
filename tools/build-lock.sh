#!/usr/bin/env bash
# Run one build holding the machine-wide build lock (ANTS-4906, ADR-0005 D6).
# Two builds at once, from two checkouts or worktrees, can run the machine out
# of memory: JOB_POOLS caps one build, not two. A second build WAITS rather
# than fails, because a gate that fails here trains people to --no-verify.
#
#   tools/build-lock.sh COMMAND ...   wait for the lock, then become COMMAND
#   tools/build-lock.sh --path        print the lock file's path
#
# The lock is an flock that COMMAND and its children hold, so it lasts until
# the last of them exits: killing COMMAND alone cannot free it under a build
# that is still running, and a build that ends blocks nobody. Hold it for a
# build only, never across a test run or a git push, whose gate would then
# wait on it with no timeout.
# ANTS_BUILD_LOCK replaces the path: a container names the host's lock mounted
# inside it, and the tests name a scratch file. Every other acquirer uses the
# default, because two spellings of one lock exclude nothing.
# ANTS_BUILD_LOCK_LABEL names the build to anyone waiting for it; the default
# is the directory and the command.
# Exit: COMMAND's status; 2 usage; 4 the lock could not be opened, and then
# nothing runs, since an unlocked build is what the lock exists to stop.
set -u

lock=${ANTS_BUILD_LOCK:-${XDG_STATE_HOME:-$HOME/.local/state}/ants-terminal/build.lock}
[[ $lock == /* ]] || lock=$PWD/$lock

case "${1:-}" in
    --path) printf '%s\n' "$lock"; exit 0 ;;
    '' | -*) grep '^#   tools/build-lock.sh ' "$0" | sed 's/^#   //' >&2; exit 2 ;;
esac

fail() { echo "build-lock: $*; nothing was built" >&2; exit 4; }
command -v flock >/dev/null 2>&1 || fail "flock is not installed"
mkdir -p "$(dirname "$lock")" 2>/dev/null || fail "cannot create $(dirname "$lock")"
{ exec 9>>"$lock"; } 2>/dev/null || fail "cannot open $lock"
if ! flock -n 9; then
    echo "build-lock: waiting for the build that holds $lock: $(head -c 300 "$lock")" >&2
    flock 9 || fail "cannot take $lock"
fi
# Who holds it, for the next waiter's message.
printf '%s %s\n' "$(date '+%H:%M')" "${ANTS_BUILD_LOCK_LABEL:-$PWD: $*}" > "$lock"
exec "$@"
