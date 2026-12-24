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
