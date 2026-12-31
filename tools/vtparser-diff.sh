#!/usr/bin/env bash
set -uo pipefail

usage() {
    cat <<'HELP'
Usage: tools/vtparser-diff.sh [--base REF] [--seeds N] [--bytes N] [--seed S]
       tools/vtparser-diff.sh --self-test

Compare every action from the base parser (default HEAD) and the working parser.
Default: 3 consecutive seeds starting at 0, 11 MiB per seed. With --seed alone,
use just that seed. Each input is fed in random pieces and all at once.
--self-test checks that three independent changes in scratch copies are found.
Exit 0 for a match, 1 for a difference, or 2 if the comparison could not run.
HELP
}

fail() { printf 'vtparser-diff: %s\n' "$*" >&2; exit 2; }

base=HEAD
seeds=
seed=
bytes=$((11 * 1024 * 1024))
self_test=0
while (( $# )); do
    case $1 in
        --help|-h) usage; exit 0 ;;
        --self-test) self_test=1; shift ;;
        --base|--seeds|--bytes|--seed)
            [[ -n ${2:-} && $2 != --* ]] || fail "$1 needs a value"
            case $1 in
                --base) base=$2 ;;
                --seeds) seeds=$2 ;;
                --bytes) bytes=$2 ;;
                --seed) seed=$2 ;;
            esac
            shift 2 ;;
        *) fail "unknown option: $1 (see --help)" ;;
    esac
done
seeds=${seeds:-${seed:+1}}
seeds=${seeds:-3}
seed=${seed:-0}
if ! [[ $seeds =~ ^[0-9]{1,2}$ ]] || (( 10#$seeds < 1 || 10#$seeds > 64 )); then
    fail "--seeds must be between 1 and 64"
fi
if ! [[ $bytes =~ ^[0-9]{1,8}$ ]] || (( 10#$bytes < 1 || 10#$bytes > 64 * 1024 * 1024 )); then
    fail "--bytes must be between 1 and 67108864"
fi
if ! [[ $seed =~ ^[0-9]{1,10}$ ]] || (( 10#$seed + 10#$seeds - 1 > 4294967295 )); then
    fail "--seed and the last consecutive seed must fit in 32 bits"
fi
seeds=$((10#$seeds))
seed=$((10#$seed))
bytes=$((10#$bytes))

cd -- "$(dirname -- "$0")/.." || fail "cannot enter the repository"
if (( ! self_test )); then
    command -v git >/dev/null || fail "git is not installed"
    commit=$(git rev-parse --verify --end-of-options "$base^{commit}") ||
        fail "cannot resolve base '$base'"
fi

scratch_root=$(realpath -m -- "${ANTS_SCRATCH:-$PWD/build}") ||
    fail "cannot resolve the scratch directory"
[[ $scratch_root != /tmp && $scratch_root != /tmp/* ]] ||
    fail "set ANTS_SCRATCH to a directory outside /tmp"
mkdir -p -- "$scratch_root" || fail "cannot create scratch directory '$scratch_root'"
scratch=$(mktemp -d "$scratch_root/vtparser-diff.XXXXXXXX") || fail "cannot make scratch folder"
trap 'rm -rf -- "$scratch"' EXIT
trap 'exit 2' HUP INT TERM
export TMPDIR="$scratch"

cxx=${CXX:-c++}
command -v "$cxx" >/dev/null || fail "compiler '$cxx' is not installed"
qt_flags=()
if command -v pkg-config >/dev/null && pkg-config --exists Qt6Core; then
    flags=$(pkg-config --cflags --libs Qt6Core) || fail "cannot read Qt6Core build flags"
    read -r -a qt_flags <<< "$flags"
fi
build() {
    local label=$1 source=$2
    "$cxx" -std=c++20 -O2 -fPIC -I"$source" "$PWD/tools/vtparser-diff.cpp" \
        "$source/vtparser.cpp" -o "$scratch/$label" "${qt_flags[@]}" ||
        fail "cannot build the $label parser"
}

make_dump() {
    "$scratch/base" "$1" "$2" > "$scratch/actions" ||
        fail "cannot dump base actions for seed $1"
}

compare() {
    local status=0
    "$scratch/working" "$1" "$2" "$scratch/actions" || status=$?
    case $status in
        0|1) return "$status" ;;
        *) fail "cannot compare working actions for seed $1 (exit $status)" ;;
    esac
}

if (( self_test )); then
    build base "$PWD/src"
    make_dump 0 4096
    mkdir -- "$scratch/mutant" || fail "cannot make mutant directory"
    cp src/vtparser.h "$scratch/mutant/" || fail "cannot copy parser header"
    plant_fault() {
        local field=$1 edit=$2 expected=$3 changed=$4 output status=0
        sed "$edit" src/vtparser.cpp > "$scratch/mutant/vtparser.cpp" ||
            fail "cannot plant $field fault"
        cmp -s src/vtparser.cpp "$scratch/mutant/vtparser.cpp" &&
            fail "cannot find insertion point for $field fault"
        build working "$scratch/mutant"
        output=$(compare 0 4096 2>&1) || status=$?
        printf '%s\n' "$output"
        [[ $status == 1 ]] || fail "self-test missed $field fault"
        [[ $output == *"Base: "*"$expected"*$'\n'"Working: "*"$changed"* ]] ||
            fail "self-test found a different change while checking $field"
        printf 'Self-test found %s fault\n' "$field"
    }
    plant_fault finalChar '/void VtParser::dispatchEsc(/,/^}/ { /a.intermediate = m_intermediate;/a\    if (a.intermediate == "(") a.finalChar = 0;
}' 'finalChar="B"' 'finalChar="\x00"'
    plant_fault colonSep '/a.colonSep = m_colonSep;/a\    if (m_intermediate == "?" && a.colonSep.size() == 2) a.colonSep[1] = false;' \
        'colonSep=[ 0 1 ]' 'colonSep=[ 0 0 ]'
    plant_fault payload '/a.payload = std::move(buf);/a\    if (a.type == VtAction::ApcEnd && a.payload == "diff-probe") a.payload += "!";' \
        'payload="diff-probe"' 'payload="diff-probe!"'
    exit 0
fi

mkdir -- "$scratch/reference" || fail "cannot make base source directory"
for path in src/vtparser.h src/vtparser.cpp; do
    git show "$commit:$path" > "$scratch/reference/${path##*/}" ||
        fail "cannot read $path from base $commit"
done
build base "$scratch/reference"
build working "$PWD/src"
for (( index=0; index<seeds; ++index )); do
    current=$((seed + index))
    make_dump "$current" "$bytes"
    compare "$current" "$bytes" || exit "$?"
done
printf 'No difference against %s. %s seeds starting at %s, %s input bytes (whole and chunked).\n' \
    "$commit" "$seeds" "$seed" "$((seeds * bytes))"
