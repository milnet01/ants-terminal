#!/usr/bin/env bash
# ANTS-4906 — the machine-wide build lock. Contract: tests/features/build_lock/spec.md
set -uo pipefail

ROOT=$(cd "$(dirname "$0")/../../.." && pwd)
LOCK="$ROOT/tools/build-lock.sh"
command -v flock >/dev/null 2>&1 || { echo "SKIP: flock is not installed"; exit 77; }

T=$(mktemp -d)
trap 'chmod -R u+w "$T"; rm -rf "$T"' EXIT
fails=0
check() {  # check <description> <command...>
    local what=$1; shift
    if "$@"; then echo "ok   - $what"; else echo "FAIL - $what"; fails=$((fails + 1)); fi
}
export ANTS_BUILD_LOCK="$T/state/ants-terminal/build.lock"

# INV-1
got=$(env -u ANTS_BUILD_LOCK HOME="$T/h" XDG_STATE_HOME= "$LOCK" --path)
check "INV-1 the default path is under ~/.local/state ($got)" \
    test "$got" = "$T/h/.local/state/ants-terminal/build.lock"
got=$(env -u ANTS_BUILD_LOCK XDG_STATE_HOME="$T/x" "$LOCK" --path)
check "INV-1 XDG_STATE_HOME moves it ($got)" test "$got" = "$T/x/ants-terminal/build.lock"
got=$("$LOCK" --path)
check "INV-1 ANTS_BUILD_LOCK replaces it ($got)" test "$got" = "$ANTS_BUILD_LOCK"
"$LOCK" true
check "INV-1 a run creates the directory and the file" test -f "$ANTS_BUILD_LOCK"

# INV-2 — hold the lock, start a build, watch it wait, release.
mkdir -p "$(dirname "$ANTS_BUILD_LOCK")"
: > "$T/go"
ANTS_BUILD_LOCK_LABEL=first-build "$LOCK" sh -c "touch '$T/held'; while [ -e '$T/go' ]; do sleep 0.05; done" &
holder=$!
for _ in $(seq 200); do [ -e "$T/held" ] && break; sleep 0.05; done
"$LOCK" touch "$T/ran" 2> "$T/wait.err" &
waiter=$!
sleep 1
check "INV-2 the second build has not run while the lock is held" test ! -e "$T/ran"
check "INV-2 it says it is waiting" grep -q waiting "$T/wait.err"
check "INV-2 and names the build it waits for" grep -q first-build "$T/wait.err"
rm -f "$T/go"
wait "$holder"; wait "$waiter"; rc=$?
check "INV-2 it runs once the lock is released (exit $rc)" test -e "$T/ran" -a "$rc" -eq 0

# INV-3
"$LOCK" sh -c 'exit 7'; rc=$?
check "INV-3 the command's exit 7 is the script's (got $rc)" test "$rc" -eq 7

# INV-4 — a root user writes anywhere, so the check needs a normal one.
if [ "$(id -u)" -ne 0 ]; then
    mkdir -p "$T/ro"; chmod 555 "$T/ro"
    ANTS_BUILD_LOCK="$T/ro/sub/build.lock" "$LOCK" touch "$T/unlocked" 2>/dev/null; rc=$?
    check "INV-4 an uncreatable lock exits 4 (got $rc)" test "$rc" -eq 4
    check "INV-4 and builds nothing" test ! -e "$T/unlocked"
    : > "$T/ro.lock"; chmod 444 "$T/ro.lock"
    ANTS_BUILD_LOCK="$T/ro.lock" "$LOCK" touch "$T/unlocked" 2>/dev/null; rc=$?
    check "INV-4 an unwritable lock file exits 4 (got $rc)" test "$rc" -eq 4 -a ! -e "$T/unlocked"
fi

# INV-4 (ANTS-8094) — flock itself failing after the wait is no lock either.
mkdir -p "$T/noflock"
printf '#!/bin/sh\nexit 1\n' > "$T/noflock/flock"; chmod +x "$T/noflock/flock"
PATH="$T/noflock:$PATH" "$LOCK" touch "$T/unlocked" 2>/dev/null; rc=$?
check "INV-4 a lock that cannot be taken exits 4 (got $rc)" test "$rc" -eq 4 -a ! -e "$T/unlocked"

# INV-5 — kill the command; its child, still building, keeps the lock.
"$LOCK" sh -c "sleep 30 & echo \$! > '$T/child'; wait" &
cmd=$!
for _ in $(seq 200); do [ -s "$T/child" ] && break; sleep 0.05; done
kill -9 "$cmd"; wait "$cmd" 2>/dev/null
check "INV-5 a killed command's running child keeps the lock" \
    bash -c '! flock -n "$ANTS_BUILD_LOCK" true'
kill "$(cat "$T/child")"
for _ in $(seq 200); do flock -n "$ANTS_BUILD_LOCK" true && break; sleep 0.05; done
check "INV-5 the lock is free once the last of them exits" flock -n "$ANTS_BUILD_LOCK" true

python3 -c 'import yaml' 2>/dev/null || {
    echo "SKIP: INV-6 and INV-7 need python3 + PyYAML"
    [ "$fails" -eq 0 ] || exit 1
    exit 77
}

# INV-6 — stub cmake and ctest record whether the lock was free when they ran.
mkdir -p "$T/bin"
for tool in cmake ctest; do
    # shellcheck disable=SC2016  # $ANTS_BUILD_LOCK expands in the stub, not here
    printf '#!/bin/sh\nif flock -n "$ANTS_BUILD_LOCK" true; then echo %s free; else echo %s held; fi >> "%s/calls"\n' \
        "$tool" "$tool" "$T" > "$T/bin/$tool"
    chmod +x "$T/bin/$tool"
done
cat > "$T/ci.yml" <<'EOF'
on: push
jobs:
  build-test:
    runs-on: ubuntu-24.04
    steps:
      - name: Build
        run: timeout 25m cmake --build build --parallel
      - name: Run tests
        run: ctest -j4
EOF
PATH="$T/bin:$PATH" CI_WORKFLOW_FILE="$T/ci.yml" python3 "$ROOT/tools/ci_workflow.py" run build-test > "$T/run.out" 2>&1
check "INV-6 the build step ran with the lock held" grep -qx 'cmake held' "$T/calls"
check "INV-6 the test step ran with the lock free" grep -qx 'ctest free' "$T/calls"
plan=$(CI_WORKFLOW_FILE="$T/ci.yml" python3 "$ROOT/tools/ci_workflow.py" plan build-test)
check "INV-6 plan marks one step as taking the lock" test "$(grep -c '^  lock:' <<<"$plan")" -eq 1
check "INV-6 and it is the build step" \
    test "$(grep -B4 '^  lock:' <<<"$plan" | grep -c '^\[run\] Build')" -eq 1

# INV-7 — a stub podman answers "cached and idle" and records a run's argv.
cat > "$T/bin/podman" <<EOF
#!/usr/bin/env bash
case "\$1 \$2" in "container inspect") echo false; exit 0 ;; esac
[[ "\$1" == run ]] && printf '%s\n' "\$@" > "$T/podman.args"
exit 0
EOF
chmod +x "$T/bin/podman"
(cd "$ROOT" && PATH="$T/bin:$PATH" XDG_CACHE_HOME="$T/cache" \
    GIT_CONFIG_COUNT=1 GIT_CONFIG_KEY_0=ants.qt62CcacheDir GIT_CONFIG_VALUE_0="$T/ccache" \
    tools/qt62-guard.sh > "$T/guard.out" 2>&1)
check "INV-7 the guard reached its container" test -s "$T/podman.args"
check "INV-7 it mounts the lock's directory" \
    grep -qx "$T/state/ants-terminal:/ants-build-lock" "$T/podman.args"
check "INV-7 it names the lock inside the mount" \
    grep -qx "ANTS_BUILD_LOCK=/ants-build-lock/build.lock" "$T/podman.args"

[ "$fails" -eq 0 ] || { echo "$fails failure(s)"; tail -20 "$T/run.out" "$T/guard.out" 2>/dev/null; exit 1; }
echo "all checks passed"
