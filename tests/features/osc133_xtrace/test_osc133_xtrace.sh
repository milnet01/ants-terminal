#!/usr/bin/env bash
# Contract: tests/features/osc133_xtrace/spec.md (INV-1, INV-2).
set -uo pipefail

here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
dir="$here/../../../packaging/shell-integration"
fail=0

if ! command -v ants-osc133-sign >/dev/null 2>&1 && ! command -v python3 >/dev/null 2>&1; then
    echo "SKIP: neither ants-osc133-sign nor python3 is on PATH"; exit 77
fi

key=ants7252-test-key-must-not-print
# An empty config dir, so the user's real key file is never read.
export TERM_PROGRAM=ants-terminal ANTS_OSC133_KEY="$key" XDG_CONFIG_HOME=/nonexistent-ants-test

check() {  # <shell-label> <sequence and trace>
    if ! printf '%s' "$2" | grep -q 'ahmac=[0-9a-f]\{64\}'; then
        echo "FAIL $1: no signed OSC 133;A sequence: $2"; fail=1
    elif printf '%s' "$2" | grep -qF "$key"; then
        echo "FAIL $1: the trace printed the key:"
        printf '%s\n' "$2" | grep -F "$key"; fail=1
    elif ! printf '%s' "$2" | grep -q '^XTRACE_STILL_ON$'; then
        echo "FAIL $1: tracing was off after the prompt"; fail=1
    else
        echo "ok   $1"
    fi
}

out="$(bash -c 'set -x; source "$1"; __ants_osc133_emit A; f=$-; { set +x; } 2>/dev/null
[[ $f == *x* ]] && echo XTRACE_STILL_ON' _ "$dir/ants-osc133.bash" 2>&1)"
check bash "$out"

if command -v zsh >/dev/null 2>&1; then
    out="$(zsh -f -c 'setopt xtrace; source "$1"; __ants_osc133_emit A; f=$options[xtrace]; unsetopt xtrace 2>/dev/null
[[ $f == on ]] && echo XTRACE_STILL_ON' _ "$dir/ants-osc133.zsh" 2>&1)"
    check zsh "$out"
else
    echo "skip zsh: not installed"
fi

exit "$fail"
