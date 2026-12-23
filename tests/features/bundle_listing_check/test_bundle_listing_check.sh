#!/usr/bin/env bash
# tests/bundle_listing_check.cmake refuses a cut-short test list (spec.md,
# ANTS-6286). Usage: test_bundle_listing_check.sh <cmake> <generated check>
set -uo pipefail

cmake="${1:?usage: $0 <cmake> <generated check>}"
wired="${2:?usage: $0 <cmake> <generated check>}"
check="$(cd "$(dirname "$0")/../.." && pwd)/bundle_listing_check.cmake"
tmp="$(mktemp -d)" || exit 1
trap 'rm -rf "$tmp"' EXIT

fails=0
fail() { echo "FAIL: $*"; fails=$((fails + 1)); }

# run LIST_LINES — load a list for the bundle test_x as ctest does, then check.
run() {
    printf '%s\n' 'set(ANTS_TEST_BUNDLES "test_x")' \
        "set(ANTS_TEST_BUNDLE_DIR \"$tmp\")" "$1" "include(\"$check\")" > "$tmp/run.cmake"
    out="$("$cmake" -P "$tmp/run.cmake" 2>&1)"
}

touch "$tmp/test_x"

# INV-1. The message is matched, since cmake also fails on a missing file.
run ''
rc=$?
(( rc != 0 )) || fail "INV-1: a list with no closing line passed"
grep -q 'test_x: its saved test list is cut short' <<<"$out" \
    || fail "INV-1: the refusal does not name the bundle; got: $out"

# INV-2
run 'set(test_x_TESTS [==[A.a]==] [==[A.b]==])' \
    || fail "INV-2: a complete list was refused: $out"

# INV-3
rm "$tmp/test_x"
run '' || fail "INV-3: a bundle that is not built was refused: $out"

# INV-4. Under ctest at least one bundle is built.
setting() { sed -n "s/^set($1 \"\(.*\)\")\$/\\1/p" "$wired"; }
dir="$(setting ANTS_TEST_BUNDLE_DIR)"
found=0
for bundle in $(setting ANTS_TEST_BUNDLES | tr ';' ' '); do
    [ -e "$dir/$bundle" ] && found=1
done
(( found )) || fail "INV-4: $wired names no bundle that exists in its folder"

(( fails == 0 )) && echo "bundle_listing_check: all invariants hold"
exit $(( fails > 0 ))
