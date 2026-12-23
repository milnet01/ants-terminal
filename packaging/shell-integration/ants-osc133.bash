# Ants Terminal — OSC 133 HMAC-signed shell integration (bash)
#
# Source this file from ~/.bashrc (typically the last line):
#
#     [ -f /usr/share/ants-terminal/shell-integration/ants-osc133.bash ] && \
#         source /usr/share/ants-terminal/shell-integration/ants-osc133.bash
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
# Without this hook installed, Ants's command-block UI still works — but
# any process inside the terminal can spoof OSC 133 markers and pollute it.
# The HMAC verifier (terminalgrid.cpp) drops unsigned markers when the
# terminal has a key.
#
# Twin: ants-osc133.zsh signs the same markers the same way. Change the
# signed message, a marker or the key rule in both, and in the verifier.
# One difference: this hook sends B at the end of the prompt, the zsh one
# after Enter, with the command's text in its C marker (ANTS-6107).

# ANTS-6441 — the key: the key file's first line, else $ANTS_OSC133_KEY. The
# terminal applies the same rule (src/osc133keyfile.h); change them together.
# Neither variable stays exported, so no program this shell runs inherits it.
# Tracing is off while the key is read, so a file sourced under set -x
# does not print it (ANTS-7803); local - restores it on return.
# Succeeds only when there is a key.
__ants_osc133_load_key() {
    local -
    set +x
    local keyfile="${XDG_CONFIG_HOME:-${HOME:-}/.config}/ants-terminal/osc133.key"
    __ants_osc133_key=""
    [ -r "$keyfile" ] && { read -r __ants_osc133_key < "$keyfile" || true; }
    [ -z "$__ants_osc133_key" ] && __ants_osc133_key="${ANTS_OSC133_KEY:-}"
    export -n __ants_osc133_key ANTS_OSC133_KEY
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

# Per-prompt id. Bumped at each PS1 firing so a captured HMAC for prompt N
# can't be replayed against prompt N+1 (different message → different HMAC).
# Audit TL-28 — kept across a re-source, or the open block's D is skipped.
__ants_osc133_promptid="${__ants_osc133_promptid:-}"

__ants_osc133_py='import hmac, hashlib, os, sys
key = sys.stdin.buffer.read().strip()
for m in sys.argv[1:]:
    print(hmac.new(key, os.fsencode(m), hashlib.sha256).hexdigest())'

# Sign each message argument in one signer run: one hex HMAC-SHA256 per line,
# in order (ANTS-7325).
__ants_osc133_sign() {
    # A user's set -x would print the key; local - restores it on return
    # (ANTS-7252).
    local -
    set +x
    if [ "$__ants_osc133_signer" = helper ]; then
        # printf is a builtin: the key reaches no argv.
        printf '%s' "$__ants_osc133_key" | ants-osc133-sign "$@" 2>/dev/null
        return
    fi
    # Fallback: python3 reads the key from stdin too. -I stops it importing
    # a planted hmac.py from the current directory.
    printf '%s' "$__ants_osc133_key" | python3 -I -c "$__ants_osc133_py" "$@" 2>/dev/null
}

# The signed message for <marker> [<exit-code-for-D>] under the current id.
__ants_osc133_msg() {
    if [ "$1" = "D" ] && [ -n "${2:-}" ]; then
        printf '%s' "$1|${__ants_osc133_promptid}|$2"
    else
        printf '%s' "$1|${__ants_osc133_promptid}"
    fi
}

# HMAC helper. Args: <marker> [<exit-code-for-D>]
# Echoes the canonical message's hex HMAC-SHA256.
__ants_osc133_hmac() {
    __ants_osc133_sign "$(__ants_osc133_msg "$1" "${2:-}")"
}

# Write OSC 133 ; <marker> [ ; <extra> ] ; aid=<id> ; ahmac=<hex>  ST(=BEL)
__ants_osc133_print() {  # <marker> <extra> <id> <hmac>
    [ -z "$4" ] && return 0
    if [ "$1" = "D" ] && [ -n "$2" ]; then
        printf '\033]133;%s;%s;aid=%s;ahmac=%s\007' "$1" "$2" "$3" "$4"
    else
        printf '\033]133;%s;aid=%s;ahmac=%s\007' "$1" "$3" "$4"
    fi
}

# Emit a marker. B and C use the signatures precmd made for this prompt id,
# and sign on demand only when it made none.
__ants_osc133_emit() {
    local marker="$1"
    local extra="${2:-}"
    local hmac=""
    if [ "${__ants_osc133_signed_id:-}" = "$__ants_osc133_promptid" ]; then
        case "$marker" in
            B) hmac="${__ants_osc133_hmac_b:-}" ;;
            C) hmac="${__ants_osc133_hmac_c:-}" ;;
        esac
    fi
    [ -z "$hmac" ] && hmac="$(__ants_osc133_hmac "$marker" "$extra")"
    __ants_osc133_print "$marker" "$extra" "$__ants_osc133_promptid" "$hmac"
}

# Generate a new prompt id. /proc/sys/kernel/random/uuid is fast and
# universally available on Linux; read is a builtin (ANTS-7325). Fallback to
# $RANDOM × 4 (60-bit entropy) on any platform where it isn't readable.
__ants_osc133_newid() {
    if [ -r /proc/sys/kernel/random/uuid ]; then
        read -r __ants_osc133_promptid < /proc/sys/kernel/random/uuid
    else
        __ants_osc133_promptid="${RANDOM}${RANDOM}${RANDOM}${RANDOM}"
    fi
}

# precmd: fires before PS1 renders. Capture last-command's exit code, emit
# D (closing the previous block), then A (opening the next one). One signer
# run signs D under the old id and A, B and C under the new (ANTS-7325).
__ants_osc133_precmd() {
    local last_exit=$?
    local old="$__ants_osc133_promptid"
    __ants_osc133_newid
    local new="$__ants_osc133_promptid"
    local -a msgs=("A|$new" "B|$new" "C|$new") macs=()
    [ -n "$old" ] && msgs+=("D|$old|$last_exit")
    mapfile -t macs < <(__ants_osc133_sign "${msgs[@]}")
    [ -n "$old" ] && __ants_osc133_print D "$last_exit" "$old" "${macs[3]:-}"
    __ants_osc133_print A "" "$new" "${macs[0]:-}"
    __ants_osc133_hmac_b="${macs[1]:-}"
    __ants_osc133_hmac_c="${macs[2]:-}"
    __ants_osc133_signed_id="$new"
    return $last_exit
}

# Audit TL-27 — every expansion of a variable that may be unset uses a default,
# so a shell running under `set -u` sources this without errors.
# Bash uses PROMPT_COMMAND for the precmd analogue. We chain in front so we
# don't clobber the user's existing PROMPT_COMMAND. PS1 is decorated with
# the B marker, which closes the prompt; C, which opens the command-output
# region, goes in PS0 below.
case "${PROMPT_COMMAND:-}" in
    *__ants_osc133_precmd*) ;;
    *) PROMPT_COMMAND="__ants_osc133_precmd${PROMPT_COMMAND:+; $PROMPT_COMMAND}" ;;
esac
# ANTS-7310 — a prompt theme that rebuilds PS1 from PROMPT_COMMAND on every
# prompt (starship does) drops PS1's B, so __ants_osc133_keep_b (below) runs
# last and puts it back. A newline joins it, since a value ending in ; or &
# would make "; " a syntax error.
case "${PROMPT_COMMAND:-}" in
    *__ants_osc133_keep_b*) ;;
    *) PROMPT_COMMAND="${PROMPT_COMMAND}"$'\n'"__ants_osc133_keep_b" ;;
esac

# Inject B (end-of-prompt) before the cursor and C (start-of-output) right
# after Enter is read. PS1 holds B; PS0 (bash 4.4+) holds C.
__ants_osc133_b='\[$(__ants_osc133_emit B)\]'
__ants_osc133_c='$(__ants_osc133_emit C)'
# Bash restores the user's $? after PROMPT_COMMAND, so this need not keep it.
__ants_osc133_keep_b() {
    case "${PS1:-}" in
        *__ants_osc133_emit*) ;;
        *) PS1="${PS1:-}${__ants_osc133_b}" ;;
    esac
}
__ants_osc133_keep_b
case "${PS0:-}" in
    *__ants_osc133_emit*) ;;
    *) PS0="${PS0:-}${__ants_osc133_c}" ;;
esac
