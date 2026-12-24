#!/usr/bin/env bash
# Contract: tests/features/launch_script/spec.md (INV-1).
set -uo pipefail

here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT

# A stand-in binary where the launcher runs from; the copy of launch.sh has no
# build folder beside it, so nothing is promoted over the stand-in.
cp "$here/../../../launch.sh" "$tmp/launch.sh"
mkdir -p "$tmp/data/ants-terminal/bin"
printf '#!/bin/sh\necho stub-ran\n' > "$tmp/data/ants-terminal/bin/ants-terminal"
chmod +x "$tmp/data/ants-terminal/bin/ants-terminal"

# INV-1 — a log that cannot be written. A directory in the log's place refuses
# the write for root too.
mkdir -p "$tmp/run/ants-terminal-$(id -u).log"
out="$(XDG_RUNTIME_DIR="$tmp/run" XDG_DATA_HOME="$tmp/data" timeout 20 bash "$tmp/launch.sh" 2>/dev/null)"
if [ "$out" = stub-ran ]; then
    echo "ok   INV-1 (the terminal starts without a log)"
else
    echo "FAIL INV-1: an unwritable log stopped the launcher: '$out'"
    exit 1
fi

# INV-2 — only a tree launch.sh installs from refreshes the ants-mcpd copy.
if ! command -v cmake >/dev/null 2>&1; then
    echo "skip INV-2 (cmake is not installed)"
    exit 0
fi
script="$here/../../../cmake/RefreshRunCopy.cmake"
copy="$tmp/data/ants-terminal/bin/ants-mcpd"
refreshed() { # refreshed <checkout> <build folder> <sanitizers>
    mkdir -p "$1/$2"
    echo new > "$1/$2/ants-mcpd"
    echo old > "$copy"
    XDG_DATA_HOME="$tmp/data" cmake -DSRC="$1/$2/ants-mcpd" -DSOURCE_DIR="$1" \
        -DBINARY_DIR="$1/$2" -DSANITIZERS="$3" -P "$script" >/dev/null 2>&1
    [ "$(cat "$copy")" = new ]
}
mkdir -p "$tmp/main/.git" "$tmp/linked"
echo "gitdir: elsewhere" > "$tmp/linked/.git"
fail=0
for tree in build build-fast; do
    refreshed "$tmp/main" "$tree" OFF || { echo "FAIL INV-2: $tree did not refresh"; fail=1; }
done
refreshed "$tmp/main" build ON && { echo "FAIL INV-2: a sanitizer tree refreshed"; fail=1; }
refreshed "$tmp/main" build-asan OFF && { echo "FAIL INV-2: build-asan refreshed"; fail=1; }
refreshed "$tmp/linked" build OFF && { echo "FAIL INV-2: a linked worktree refreshed"; fail=1; }
[ "$fail" -eq 0 ] && echo "ok   INV-2 (only launch.sh's trees refresh ants-mcpd)"
exit "$fail"
