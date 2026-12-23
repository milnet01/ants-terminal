#!/usr/bin/env bash
# Contract: tests/features/osc133_prompt_rebuild/spec.md (INV-1 to INV-3).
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

# INV-1 — the theme rebuilds PS1, showing $?, on every prompt. Its trailing ;
# is legal bash that a "; "-joined PROMPT_COMMAND would break.
cat >"$tmp/bashrc" <<'EOF'
PROMPT_COMMAND='PS1="rc=\$? \\$ ";'
EOF
printf 'source %q\n' "$dir/ants-osc133.bash" >>"$tmp/bashrc"
out="$(printf 'false\nexit\n' | HOME="$tmp" timeout 20 bash --rcfile "$tmp/bashrc" -i 2>&1)"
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
    echo "ok   bash INV-1 ($b B markers, rc=1 shown)"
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
    out="$(printf 'false\nexit\n' | HOME="$tmp" ZDOTDIR="$tmp/z" timeout 20 zsh -i 2>&1)"
    if grep -q $'\e]133;D;1;' <<<"$out"; then
        echo "ok   zsh INV-2 (D carries 1)"
    else
        echo "FAIL zsh INV-2: no D with exit code 1"; fail=1
    fi

    # INV-3 — B ends the prompt, once each, and never comes after Enter. Only
    # a terminal shows the difference, so python3 lends the shell one. The
    # second shell's theme is registered after the hook and rebuilds PROMPT.
    # Its first prompt has no B: the hook moves itself behind the theme then.
    command -v python3 >/dev/null 2>&1 || { echo "skip zsh INV-3: no python3"; exit "$fail"; }
    cat >"$tmp/term.py" <<'EOF'
import os, pty, select, sys, time
pid, fd = pty.fork()
if pid == 0:
    os.execvp("zsh", ["zsh", "-i"])
out = b""
def read_until(done, limit):
    global out
    end = time.time() + limit
    while time.time() < end and not done():
        if select.select([fd], [], [], 0.1)[0]:
            try:
                out += os.read(fd, 65536)
            except OSError:   # the shell has gone
                return
for n, line in enumerate([b"false", b"false", b"false", b"exit"], 1):
    read_until(lambda: out.count(b"\x1b]133;A;") >= n, 10)
    read_until(lambda: False, 0.3)   # let the line editor start
    os.write(fd, line + b"\r")
read_until(lambda: False, 1)
sys.stdout.buffer.write(out)
EOF
    for theme in '' '__theme() { PROMPT="T> "; }; add-zsh-hook precmd __theme'; do
        printf '%s\n' 'autoload -Uz add-zsh-hook' 'PROMPT="T> "' \
            "source \"$dir/ants-osc133.zsh\"" "$theme" >"$tmp/z/.zshrc"
        out="$(HOME="$tmp" ZDOTDIR="$tmp/z" TERM=xterm timeout 40 \
            python3 "$tmp/term.py" 2>&1 | tr -d '\0')"
        a=$(grep -o $'\e]133;A;' <<<"$out" | wc -l)
        b=$(grep -o $'\e]133;B;' <<<"$out" | wc -l)
        ended=$(grep -oE $'T> \e]133;B;[^\a]*\a' <<<"$out" | wc -l)
        want=$a; [ -n "$theme" ] && want=$((a - 1))
        if [ "$a" -ge 3 ] && [ "$b" -eq "$want" ] && [ "$ended" -eq "$want" ]; then
            echo "ok   zsh INV-3 ($b of $a prompts end in B)"
        else
            echo "FAIL zsh INV-3: $a prompts, $b B markers, $ended at a prompt's end"; fail=1
        fi
    done
else
    echo "skip zsh: not installed"
fi

exit "$fail"
