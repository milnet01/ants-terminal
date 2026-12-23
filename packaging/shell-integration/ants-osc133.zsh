# Ants Terminal — OSC 133 HMAC-signed shell integration (zsh)
#
# Source this file from ~/.zshrc:
#
#     [ -f /usr/share/ants-terminal/shell-integration/ants-osc133.zsh ] && \
#         source /usr/share/ants-terminal/shell-integration/ants-osc133.zsh
#
# Then put a per-user secret in the key file, readable only by you
# (the welcome dialog's shell-integration button does this for you):
#
#     mkdir -p ~/.config/ants-terminal
#     (umask 077; openssl rand -hex 32 > ~/.config/ants-terminal/osc133.key)
#
# Generate the key ONCE per machine and keep it secret. Anyone who knows the
# key can forge OSC 133 markers in your Ants Terminal session. The terminal
# reads the file for each new tab, and this hook when it is sourced
# (ANTS-6441). An exported $ANTS_OSC133_KEY still works where there is no
# key file; this hook un-exports it, so programs the shell runs do not
# inherit it. The key stops forged markers in printed output (cat, remote
# output); a program you run as yourself can read the key file.
#
# This hook does nothing (preserves vanilla shell behaviour) when:
#   - there is no key (no key file and no $ANTS_OSC133_KEY), OR
#   - the parent terminal isn't Ants (TERM_PROGRAM != "AntsTerminal"), OR
#   - neither ants-osc133-sign nor python3 is on PATH (silently degrades)
#
# Signing goes through ants-osc133-sign, which reads the key from stdin, so
# the key never appears in a process's argv (ANTS-5428). Where the helper is
# not installed (Flatpak, AppImage) it falls back to python3, which also
# reads the key from stdin (ANTS-6445).
#
# Twin: ants-osc133.bash signs the same markers the same way, and the HMAC
# verifier is in terminalgrid.cpp. Change the signed message, a marker or the
# key rule in all three.
#
# D and A are printed by precmd, before the prompt. B stands at the end of
# PS1, so the terminal knows where the typed command starts. C is printed by
# preexec, after Enter. B must not move there: the terminal would then read
# the command's output as the command, and "Re-run" would run it (ANTS-6107).

# ANTS-6441 — the key: the key file's first line, else $ANTS_OSC133_KEY. The
# terminal applies the same rule (src/osc133keyfile.h); change them together.
# Neither variable stays exported, so no program this shell runs inherits it.
# Tracing is off while the key is read, so a file sourced under xtrace
# does not print it (ANTS-7803); localoptions restores it on return.
# Succeeds only when there is a key.
__ants_osc133_load_key() {
    setopt localoptions noxtrace
    local keyfile="${XDG_CONFIG_HOME:-${HOME:-}/.config}/ants-terminal/osc133.key"
    typeset -g __ants_osc133_key=""
    [ -r "$keyfile" ] && { read -r __ants_osc133_key < "$keyfile" || true; }
    [ -z "$__ants_osc133_key" ] && __ants_osc133_key="${ANTS_OSC133_KEY:-}"
    typeset -g +x __ants_osc133_key
    [[ -n ${ANTS_OSC133_KEY+x} ]] && typeset -g +x ANTS_OSC133_KEY
    [ -n "$__ants_osc133_key" ]
}

# Bail early if the verifier wouldn't run anyway.
__ants_osc133_load_key || return 0
# The name src/ptyhandler.cpp gives each tab's shell; change them together.
[ "${TERM_PROGRAM:-}" != "AntsTerminal" ] && return 0
if command -v ants-osc133-sign >/dev/null 2>&1; then
    __ants_osc133_signer=helper
elif command -v python3 >/dev/null 2>&1; then
    __ants_osc133_signer=python
else
    return 0
fi

typeset -g __ants_osc133_py='import hmac, hashlib, os, sys
key = sys.stdin.buffer.read().strip()
for m in sys.argv[1:]:
    print(hmac.new(key, os.fsencode(m), hashlib.sha256).hexdigest())'

# Audit TL-28 — kept across a re-source, or the open block's D is skipped.
typeset -g __ants_osc133_promptid="${__ants_osc133_promptid:-}"

# Sign each message argument in one signer run: one hex HMAC-SHA256 per line,
# in order (ANTS-7325).
__ants_osc133_sign() {
    # A user's xtrace would print the key; localoptions restores it on
    # return (ANTS-7252).
    setopt localoptions noxtrace
    if [ "$__ants_osc133_signer" = helper ]; then
        # printf is a builtin: the key reaches no argv.
        printf '%s' "$__ants_osc133_key" | ants-osc133-sign "$@" 2>/dev/null
        return
    fi
    # Fallback: python3 reads the key from stdin too. -I stops it importing
    # a planted hmac.py from the current directory.
    printf '%s' "$__ants_osc133_key" | python3 -I -c "$__ants_osc133_py" "$@" 2>/dev/null
}

__ants_osc133_hmac() {
    local marker="$1"
    local extra="${2:-}"
    if [[ "$marker" == "D" && -n "$extra" ]]; then
        __ants_osc133_sign "${marker}|${__ants_osc133_promptid}|${extra}"
    else
        __ants_osc133_sign "${marker}|${__ants_osc133_promptid}"
    fi
}

__ants_osc133_print() {  # <marker> <extra> <id> <hmac>
    [ -z "$4" ] && return 0
    if [[ "$1" == "D" && -n "$2" ]]; then
        printf '\033]133;%s;%s;aid=%s;ahmac=%s\007' "$1" "$2" "$3" "$4"
    else
        printf '\033]133;%s;aid=%s;ahmac=%s\007' "$1" "$3" "$4"
    fi
}

# B and C use the signatures precmd made for this prompt id, and sign on
# demand only when it made none.
__ants_osc133_emit() {
    local marker="$1"
    local extra="${2:-}"
    local hmac=""
    if [[ "${__ants_osc133_signed_id:-}" == "$__ants_osc133_promptid" ]]; then
        case "$marker" in
            B) hmac="${__ants_osc133_hmac_b:-}" ;;
            C) hmac="${__ants_osc133_hmac_c:-}" ;;
        esac
    fi
    [ -z "$hmac" ] && hmac="$(__ants_osc133_hmac "$marker" "$extra")"
    __ants_osc133_print "$marker" "$extra" "$__ants_osc133_promptid" "$hmac"
}

__ants_osc133_newid() {
    if [ -r /proc/sys/kernel/random/uuid ]; then
        __ants_osc133_promptid="$(<"/proc/sys/kernel/random/uuid")"
    else
        __ants_osc133_promptid="${RANDOM}${RANDOM}${RANDOM}${RANDOM}"
    fi
}

# One signer run signs D under the old id and A, B and C under the new
# (ANTS-7325).
__ants_osc133_precmd() {
    local last_exit=$?
    local old="$__ants_osc133_promptid"
    __ants_osc133_newid
    local new="$__ants_osc133_promptid"
    local -a msgs macs
    msgs=("A|$new" "B|$new" "C|$new")
    [ -n "$old" ] && msgs+=("D|$old|$last_exit")
    macs=("${(@f)$(__ants_osc133_sign "${msgs[@]}")}")
    [ -n "$old" ] && __ants_osc133_print D "$last_exit" "$old" "${macs[4]:-}"
    __ants_osc133_print A "" "$new" "${macs[1]:-}"
    typeset -g __ants_osc133_hmac_b="${macs[2]:-}"
    typeset -g __ants_osc133_hmac_c="${macs[3]:-}"
    typeset -g __ants_osc133_signed_id="$new"
    # This prompt's B, as PS1 text of no width.
    typeset -g __ants_osc133_new_b="%{$(__ants_osc133_emit B)%}"
    return $last_exit
}

# Put this prompt's B at the end of PS1, in place of the last prompt's. It is
# kept last in precmd_functions, so a prompt theme that rebuilds PS1 on every
# prompt has done so by then.
__ants_osc133_place_b() {
    local last_exit=$?
    emulate -L zsh   # the user's options must not change what // matches
    [ -n "${__ants_osc133_shown_b:-}" ] && PS1="${PS1//$__ants_osc133_shown_b/}"
    PS1="${PS1}${__ants_osc133_new_b}"
    typeset -g __ants_osc133_shown_b="$__ants_osc133_new_b"
    precmd_functions=(${precmd_functions:#__ants_osc133_place_b} __ants_osc133_place_b)
    return $last_exit
}

__ants_osc133_preexec() {
    __ants_osc133_emit C
}

# autoload + add-zsh-hook is the idiomatic way to chain into precmd /
# preexec without clobbering existing user hooks.
autoload -Uz add-zsh-hook
add-zsh-hook precmd  __ants_osc133_precmd
add-zsh-hook precmd  __ants_osc133_place_b
add-zsh-hook preexec __ants_osc133_preexec
