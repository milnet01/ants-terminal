#!/bin/bash
# ANTS-1005 — throw random terminal output at VtParser and TerminalGrid.
#
#   tools/fuzz-terminal.sh [seconds] [libFuzzer option...]
#
# Default 60 seconds. Needs clang with libFuzzer, and Qt 6's Core and Gui
# development files. Builds into build-fuzz/, which also keeps the inputs a run
# learned. Exits non-zero on a finding and prints the command that shrinks it:
# save the small input in tests/fuzz/corpus/ and the normal suite replays it.
set -euo pipefail
cd "$(dirname "$0")/.."
secs=60
if [[ ${1:-} =~ ^[0-9]+$ ]]; then secs=$1; shift; fi
out=build-fuzz
mkdir -p "$out/corpus" "$out/found"
cxx=${CXX:-clang++}
# shellcheck disable=SC2207  # flags hold no spaces
cflags=($(pkg-config --cflags Qt6Gui Qt6Core)) libs=($(pkg-config --libs Qt6Gui Qt6Core))
san=address,undefined
objs=()
for src in src/vtparser.cpp src/terminalgrid.cpp src/terminalgrid_images.cpp \
           src/programstatus.cpp src/inlineimagedecode.cpp tests/fuzz/fuzz_terminal.cpp; do
    obj="$out/$(basename "$src").o"
    objs+=("$obj")
    "$cxx" -std=c++20 -O1 -g -fPIC -fsanitize=fuzzer-no-link,$san -fno-sanitize-recover=all \
        -Isrc "${cflags[@]}" -c "$src" -o "$obj"
done
"$cxx" -fsanitize=fuzzer,$san "${objs[@]}" -o "$out/fuzz_terminal" "${libs[@]}"

rc=0
"$out/fuzz_terminal" -dict=tests/fuzz/terminal.dict -max_len=1024 -timeout=10 \
    -rss_limit_mb=2048 -max_total_time="$secs" -print_final_stats=1 \
    -artifact_prefix="$out/found/" "$@" "$out/corpus" tests/fuzz/corpus || rc=$?
if ((rc)); then
    echo "Found an input that breaks the terminal, in $out/found/. To shrink it:"
    echo "  $out/fuzz_terminal -minimize_crash=1 -max_total_time=60 -exact_artifact_path=small <file>"
fi
exit "$rc"
