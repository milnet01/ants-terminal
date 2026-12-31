#!/usr/bin/env bash
set -euo pipefail

root=$(cd "$(dirname "$0")/../../.." && pwd)
scratch=${ANTS_SCRATCH:-"$root/build"}
mkdir -p "$scratch"
fixture=$(mktemp -d "$scratch/vtparser-diff-test.XXXXXXXX")
trap 'rm -rf -- "$fixture"' EXIT

mkdir "$fixture/src" "$fixture/tools"
cp "$root"/src/vtparser.{h,cpp} "$fixture/src/"
git -C "$fixture" init -q --template=
git -C "$fixture" add src
git -C "$fixture" -c core.hooksPath=/dev/null -c user.name=Fixture -c user.email=fixture@invalid \
    -c commit.gpgSign=false commit -qm 'Parser baseline'
commit=$(git -C "$fixture" rev-parse HEAD)
export ANTS_SCRATCH="$fixture/scratch" QT_QPA_PLATFORM=offscreen
unset ANTS_OSC133_KEY

check() {
    local expected=$1 label=$2 status=0
    shift 2
    output=$("$@" 2>&1) || status=$?
    printf '%s (exit %s)\n%s\n' "$label" "$status" "$output"
    [[ $status == "$expected" ]] || return 1
}
if [[ ! -x $root/tools/vtparser-diff.sh ]]; then
    printf 'FAIL: expected an executable parser comparison tool at %s\n' "$root/tools/vtparser-diff.sh" >&2
    exit 1
fi
cp "$root"/tools/vtparser-diff.{sh,cpp} "$fixture/tools/"
tool="$fixture/tools/vtparser-diff.sh"

check 0 'Planted faults' "$tool" --self-test
for field in finalChar colonSep payload; do
    [[ $output == *"Self-test found $field"* ]] || {
        printf 'FAIL: self-test output is missing the %s fault\n' "$field" >&2
        exit 1
    }
done
git -C "$fixture" diff --exit-code -- src
check 0 'Clean comparison' "$tool" --base HEAD --seed 23 --seeds 2 --bytes 4096
[[ $output == *"$commit"*"2 seeds"*"8192 input bytes"* && $output != *$'\n'* ]] || {
    printf 'FAIL: expected commit %s, 2 seeds and 8192 input bytes\n' "$commit" >&2
    exit 1
}
check 2 'Missing base' "$tool" --base missing-parser-test-ref
[[ $output == *"cannot resolve base"* ]] || {
    printf 'FAIL: missing base diagnostic\n' >&2
    exit 1
}
