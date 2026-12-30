#!/bin/bash
# ANTS-1003, ANTS-1004, ANTS-1006 — the same bytes on Ants' screen, xterm's and
# kitty's, compared row by row.
#
#   tools/compare-terminals.sh [case...]
#
# Runs real programs (vim, htop, tmux, neovim, less, vttest) and short byte
# streams; the cases are tests/screens/cases.json. Needs a C++ compiler, Qt 6's
# Core and Gui development files, xterm, xvfb-run and kitty. A program that is
# not installed is skipped by name, or fails with SCREENS_NEED_ALL=1. Nothing
# opens on your desktop. Builds into build-screens/, which keeps each terminal's
# screens for a failure.
set -euo pipefail
cd "$(dirname "$0")/.."
for need in xterm xvfb-run kitty; do
    command -v "$need" >/dev/null || { echo "compare-terminals: $need is not installed" >&2; exit 2; }
done
out=build-screens
mkdir -p "$out"
cxx=${CXX:-g++}
# shellcheck disable=SC2207  # flags hold no spaces
cflags=($(pkg-config --cflags Qt6Gui Qt6Core)) libs=($(pkg-config --libs Qt6Gui Qt6Core))
objs=()
for src in src/vtparser.cpp src/terminalgrid.cpp src/terminalgrid_images.cpp \
           src/programstatus.cpp src/inlineimagedecode.cpp tests/screens/screen_recorder.cpp; do
    obj="$out/$(basename "$src").o"
    objs+=("$obj")
    "$cxx" -std=c++20 -O1 -g -fPIC -Isrc "${cflags[@]}" -c "$src" -o "$obj"
done
"$cxx" "${objs[@]}" -o "$out/screen_recorder" "${libs[@]}" -lutil
exec python3 tests/screens/compare.py "$out/screen_recorder" "$out/runs" "$@"
