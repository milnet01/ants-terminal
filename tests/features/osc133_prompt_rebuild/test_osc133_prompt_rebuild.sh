#!/usr/bin/env bash
# Contract: tests/features/osc133_prompt_rebuild/spec.md (INV-1 to INV-4).
set -uo pipefail

here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
dir="$here/../../../packaging/shell-integration"
fail=0

if ! command -v ants-osc133-sign >/dev/null 2>&1 && ! command -v python3 >/dev/null 2>&1; then
    echo "SKIP: neither ants-osc133-sign nor python3 is on PATH"; exit 77
fi

tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT
# An empty config dir, so the user's real key file is never read.
export TERM_PROGRAM=AntsTerminal ANTS_OSC133_KEY=ants7310-test-key XDG_CONFIG_HOME="$tmp/cfg"

# ANTS-8150 — a limit for a hung shell only: on a stalled machine the many
# programs one run starts took over 60 s in all. -k, since an interactive shell
# ignores the first signal.
bounded() {
    local rc=0
    timeout -k 5 60 "$@" || rc=$?
    case "$rc" in 124|137) echo "FAIL $1 did not end within 60 s" >&3 ;; esac
    return "$rc"
}
exec 3>&2

# INV-1 — the theme rebuilds PS1, showing $?, on every prompt. Its trailing ;
# is legal bash that a "; "-joined PROMPT_COMMAND would break.
cat >"$tmp/bashrc" <<'EOF'
PROMPT_COMMAND='PS1="rc=\$? \\$ ";'
EOF
printf 'source %q\n' "$dir/ants-osc133.bash" >>"$tmp/bashrc"
out="$(printf 'false\nexit\n' | HOME="$tmp" bounded bash --rcfile "$tmp/bashrc" -i 2>&1)"
a=$(grep -o $'\e]133;A;' <<<"$out" | wc -l)
b=$(grep -o $'\e]133;B;' <<<"$out" | wc -l)
if [ "$a" -lt 2 ]; then
    echo "FAIL bash: expected 2 prompts, saw $a A markers"; fail=1
elif [ "$b" -ne "$a" ]; then
    echo "FAIL bash INV-1: $a prompts but $b B markers"; fail=1
elif grep -q 'syntax error' <<<"$out"; then
    echo "FAIL bash INV-1: PROMPT_COMMAND is a syntax error"; fail=1
elif ! grep -q 'rc=1 ' <<<"$out"; then
    echo "FAIL bash INV-1: the theme's \$? lost the exit code of false"; fail=1
else
    :
fi

# The end of each C marker in $1, after the signature, joined with |.
c_params() {
    grep -oaE $'\e]133;C;[^\a]*\a' <<<"$1" \
        | sed -E 's/.*ahmac=[0-9a-f]{64}//; s/\a$//' | tr '\n' '|'
}
long="true $(printf 'x%.0s' {1..5000})"

# INV-3 — bash: C carries the command from the history, and nothing for a
# repeat or a leading space, which add no entry.
printf 'HISTCONTROL=ignoreboth\nsource %q\n' "$dir/ants-osc133.bash" >"$tmp/bashrc"
out="$(printf '%s\n' 'true "50%;x" Üœ日' 'true "50%;x" Üœ日' ' true hidden' 'if true' 'then true; fi' \
    "$long" 'shopt -u cmdhist' 'true x' 'exit' | HOME="$tmp" bounded bash --rcfile "$tmp/bashrc" -i 2>&1)"
got="$(c_params "$out")"
want=';cmd=true "50%25%3Bx" Üœ日|||;cmd=if true%3B then true%3B fi||;cmd=shopt -u cmdhist|||'
if [ "$got" = "$want" ]; then
    :
else
    echo "FAIL bash INV-3: got $got"; fail=1
fi

# INV-4 — the user's own background job stays $! after the next prompt.
out="$(printf '%s\n' 'sleep 30 >/dev/null 2>&1 & mine=$!' '[ "$!" = "$mine" ] && echo same-"job"' 'kill "$mine"' 'exit' \
    | HOME="$tmp" bounded bash --rcfile "$tmp/bashrc" -i 2>&1)"
if grep -q 'same-job' <<<"$out"; then
    :
else
    echo "FAIL bash INV-4: the prompt replaced \$!"; fail=1
fi

# INV-5 — bash 5.1+ runs an array PROMPT_COMMAND element by element, so B must
# be put back after the element that rebuilds PS1.
if ((BASH_VERSINFO[0] * 100 + BASH_VERSINFO[1] >= 501)); then
    out="$(bash -c 'PROMPT_COMMAND=(: '\''PS1="x "'\''); source "$1"
        for c in "${PROMPT_COMMAND[@]}"; do eval "$c" >/dev/null; done
        printf "%s" "$PS1"' _ "$dir/ants-osc133.bash" 2>&1)"
    case "$out" in
        *__ants_osc133_emit*) : ;;
        *) echo "FAIL bash INV-5: PS1 lost the B marker: $out"; fail=1 ;;
    esac
else
    echo "skip bash INV-5: needs bash 5.1"
fi

# INV-2 — an earlier precmd hook runs a command that succeeds.
if command -v zsh >/dev/null 2>&1; then
    mkdir -p "$tmp/z"
    cat >"$tmp/z/.zshrc" <<EOF
autoload -Uz add-zsh-hook
__early() { true; }
add-zsh-hook precmd __early
source "$dir/ants-osc133.zsh"
EOF
    out="$(printf 'false\nexit\n' | HOME="$tmp" ZDOTDIR="$tmp/z" bounded zsh -i 2>&1)"
    if grep -q $'\e]133;D;1;' <<<"$out"; then
        :
    else
        echo "FAIL zsh INV-2: no D with exit code 1"; fail=1
    fi

    # INV-3 — C carries the typed command, encoded; nothing when it cannot.
    printf '%s\n' "source \"$dir/ants-osc133.zsh\"" 'RPROMPT=right' >"$tmp/z/.zshrc"
    out="$(printf '%s\n' 'true "50%;x" Üœ日' 'if true' 'then true; fi' \
        $'true \x01' "$long" 'exit' | HOME="$tmp" ZDOTDIR="$tmp/z" bounded zsh -i 2>&1)"
    got="$(c_params "$out")"
    want=';cmd=true "50%25%3Bx" Üœ日|;cmd=if true%0Athen true%3B fi|||;cmd=exit|'
    if [ "$got" = "$want" ]; then
        :
    else
        echo "FAIL zsh INV-3: got $got"; fail=1
    fi
else
    echo "skip zsh: not installed"
fi

exit "$fail"