# shellcheck shell=bash
# shellcheck disable=SC2034  # ANTS_NUDGE_TOOL is a sourced-lib output read cross-file by ants-bash-veto.sh (${ANTS_NUDGE_TOOL:-…}); shellcheck can't see the consumer (ANTS-2145).
# ants-terminal hook pack — shared helpers (sourced, not executed).
# See docs/specs/ANTS-1252-token-saving-hook-pack.md. Each function's
# comment names the spec it implements.

# ANTS-1252-INV-9 — per-project gate. Walk up from $PWD looking for
# `.ants-project`, bail at $HOME (or `/`). NO `git rev-parse` fork:
# stat-only ascent stays under 1 ms typically. Reject sane-toplevel
# roots belt-and-braces (`/`, `/home`, `/root`, `/tmp`, `$HOME`).
ants_in_project_or_exit() {
    local dir="${PWD}"
    local home="${HOME:-/nonexistent}"
    local hops=0
    while [ -n "$dir" ] && [ "$dir" != "/" ] && [ "$dir" != "$home" ]; do
        case "$dir" in
            /|/home|/root|/tmp) exit 0 ;;
        esac
        if [ -e "$dir/.ants-project" ]; then
            ANTS_PROJECT_ROOT="$dir"
            export ANTS_PROJECT_ROOT
            return 0
        fi
        # Cap ascent; prevents pathological symlink loops.
        hops=$((hops + 1))
        if [ "$hops" -gt 32 ]; then exit 0; fi
        dir="${dir%/*}"   # ANTS-7380 — no dirname fork per hop
    done
    exit 0
}

# ANTS-8008 — a repository's own config can name programs that git runs while
# only reading. Call this before a hook's first git call; settings in the
# environment beat that config. It covers the ref and log reads the pack
# makes. A call that reads working files also needs the filter half of
# src/gitsafety.h.
ants_safe_git() {
    local n="${GIT_CONFIG_COUNT:-0}" pair
    for pair in core.fsmonitor=false core.hooksPath=/dev/null log.showSignature=false; do
        export "GIT_CONFIG_KEY_$n=${pair%%=*}" "GIT_CONFIG_VALUE_$n=${pair#*=}"
        n=$((n + 1))
    done
    export GIT_CONFIG_COUNT="$n" GIT_NO_LAZY_FETCH=1 GIT_ALLOW_PROTOCOL=none
}

# ANTS-1252-INV-2 — sessionId validator. Reject anything outside
# `^[a-zA-Z0-9_-]{1,64}$` BEFORE any filesystem interpolation.
# Prints the id on success and nothing on rejection, so a hostile
# payload cannot steer a file name. Call it as `sid="$(… "$raw")"` and
# test for an empty result: the `exit 0` leaves only that subshell.
ants_validate_session_id() {
    local LC_ALL=C sid="$1"
    # One regex checks the characters and the length, against the whole
    # string: grep would pass an id whose last line is valid (ANTS-7251).
    [[ $sid =~ ^[a-zA-Z0-9_-]{1,64}$ ]] || exit 0
    printf '%s' "$sid"
}

# Prints the path of ants-mcpd: $ANTS_MCPD, then PATH, then the
# `ants-mcpd.path` file install-hooks.sh writes beside the scripts. Prints
# nothing when none of them is a program.
ants_mcpd() {
    local mcpd="${ANTS_MCPD:-}" pathfile="${0%/*}/ants-mcpd.path"
    [ -n "$mcpd" ] || mcpd="$(command -v ants-mcpd 2>/dev/null || true)"
    if [ -z "$mcpd" ] && [ -r "$pathfile" ]; then
        IFS= read -r mcpd < "$pathfile" || true
    fi
    [ -n "$mcpd" ] && [ -x "$mcpd" ] && printf '%s' "$mcpd"
    return 0
}

# Refuses the tool call, giving $1 as the reason, and ends the hook. A top-level
# decision:"block" is deprecated for PreToolUse.
ants_deny() {
    jq -nc --arg r "$1" \
        '{hookSpecificOutput:{hookEventName:"PreToolUse", permissionDecision:"deny", permissionDecisionReason:$r}}'
    exit 0
}

# ANTS-7224 — the simple commands in the shell command $1, one per line, for a
# hook that must know what sits at a command position. A space inside quotes is
# written as \001, so a quoted phrase stays one word. Three marks each stand on
# a line of their own: \002 where a pipeline ends, \004 and \005 where a
# parenthesis opens and closes.
#
# ANTS-7069 — a separator or new line inside quotes is text, so it starts no
# segment: `git commit -m "x; git status"` is one commit. A backslash escapes
# the next character, except inside single quotes.
#
# ANTS-7302 — a heredoc's body is text too: its lines become empty segments
# up to the closing delimiter (tab-stripped for `<<-`). Only a delimiter
# that is a plain word counts, so `$((1<<2))` opens no heredoc.
ants_command_segments() {
    printf '%s\n' "$1" | LC_ALL=C awk -v sq="'" '
function heredoc(s,   strip, w) {
    strip = 0
    if (substr(s, 1, 1) == "-") { strip = 1; s = substr(s, 2) }
    sub(/^[ \t]+/, "", s)
    match(s, /^[^ \t|;&()<>]+/)
    w = substr(s, 1, RLENGTH)
    gsub("[\"" sq "\\\\]", "", w)
    if (w !~ /^[A-Za-z_][A-Za-z0-9_]*$/) return
    nhd++; hd[nhd] = w; hstrip[nhd] = strip
}
{
    if (nhd) {
        line = $0
        if (hstrip[1]) sub(/^\t+/, "", line)
        if (line == hd[1]) {
            for (k = 1; k < nhd; k++) { hd[k] = hd[k + 1]; hstrip[k] = hstrip[k + 1] }
            nhd--
        }
        printf "\n"
        next
    }
    piped = 0
    # Inside (( )), << is a shift. Counted per line.
    arith = 0
    for (i = 1; i <= length($0); i++) {
        c = substr($0, i, 1)
        nx = substr($0, i + 1, 1)
        pv = substr($0, i - 1, 1)
        if (c != " " && c != "\t") piped = 0
        if (esc) { esc = 0; if (c == " " || c == "\t") c = "\001" }
        else if (c == "\\" && q != sq) esc = 1
        else if (q != "") { if (c == q) q = ""; else if (c == " " || c == "\t") c = "\001" }
        else if (c == "\"" || c == sq) q = c
        else if (substr($0, i, 2) == "((") { arith++; c = "\n\n"; i++ }
        else if (arith && substr($0, i, 2) == "))") { arith--; c = "\n\n"; i++ }
        else if (!arith && substr($0, i, 3) ~ /^<<[^<]/ && pv != "<") heredoc(substr($0, i + 2))
        else if (c == "|" && nx == "|") { c = "\n\002\n"; i++ }
        else if (c == "|") { c = "\n"; piped = 1; if (nx == "&") i++ }
        else if (c == "&" && (pv == ">" || pv == "<" || nx == ">")) { }
        else if (c == ";" || c == "&") c = "\n\002\n"
        else if (c == "(") c = "\n\004\n"
        else if (c == ")") c = "\n\005\n"
        printf "%s", c
    }
    if (q != "") printf "\001"
    else if (esc) printf " "
    else if (piped) printf "\n"
    else printf "\n\002\n"
    esc = 0
}'
}

# ANTS-2141 — soft-warn search-routing helpers. All filesystem ops are
# best-effort / guarded so the veto stays FAIL-OPEN: a broken cache must never
# silence the nudge or change the exit code (the veto runs `set -u` only).
# See docs/specs/ANTS-2141-soft-warn-grep-find-over.md §2.2-§2.5.

# Cache dir for the once-per-session stamps + tally. Derives from $HOME so tests
# redirect everything via HOME=$tmp.
#
# The search nudge (ants_is_source_search) and the read-dump nudge
# (ants_is_source_read, ANTS-2023 §2.3) share one tally, whose `tool` and
# `kind` fields tell them apart. Each has its own stamp, as each git tip
# does, so one tip never silences another.
ants_grep_nudge_dir() {
    printf '%s' "${HOME:-/tmp}/.cache/ants-terminal/grep-nudge"
}

# The part both nudge predicates share. Takes the command's first pipeline
# stage, strips leading VAR=val assignments and one leading `cd … &&`, and
# leaves the result in ANTS_NUDGE_PRE. Returns 1 when the command is exempt
# from both nudges: the bypass token anywhere (ANTS-1252 INV-12), a
# help/version flag, or a path outside the project's sources.
ants_nudge_command_head() {
    local cmd="$1"
    ANTS_NUDGE_PRE=""
    case "$cmd" in *"# ants-bypass"*) return 1 ;; esac

    local pre="${cmd%%|*}"
    pre="${pre#"${pre%%[![:space:]]*}"}"                 # ltrim
    while [[ "$pre" =~ ^[A-Za-z_][A-Za-z0-9_]*=[^[:space:]]*[[:space:]]+ ]]; do
        pre="${pre#*[[:space:]]}"
        pre="${pre#"${pre%%[![:space:]]*}"}"
    done
    if [[ "$pre" =~ ^cd[[:space:]] ]] && [[ "$pre" == *"&&"* ]]; then
        pre="${pre#*&&}"
        pre="${pre#"${pre%%[![:space:]]*}"}"
    fi

    # Substring tests on pre.
    case " $pre " in
        *" --help"*|*" --version"*|*" -h "*|*" -V "*) return 1 ;;
    esac
    # A system directory counts only where a word starts with it, so
    # src/processgroup.h is not /proc.
    local sys_root="(^|[[:space:]\"'=])/(tmp|var|etc|usr|proc|sys)"
    [[ "$pre" =~ $sys_root ]] && return 1
    case "$pre" in
        *build/*|*build-*|*.git/*|*node_modules*|*.log*)
            return 1 ;;
    esac
    ANTS_NUDGE_PRE="$pre"
    return 0
}

# ANTS-7907 — return 0 when a search's output is bounded, so the tip would
# save nothing: it is piped into head, or after its pattern the last word
# names an existing file and no word names a directory. `pre` is the first
# pipeline stage after any leading `cd … &&`, so paths are tested from the
# hook's own directory; a missing file still counts as a tree search.
ants_search_output_bounded() {
    local cmd="$1" pre="$2"
    local unquoted="$cmd" quoted="(.*)('[^']*'|\"[^\"]*\")(.*)"
    while [[ "$unquoted" =~ $quoted ]]; do      # a | head inside a pattern
        unquoted="${BASH_REMATCH[1]}${BASH_REMATCH[3]}"
    done
    local capped='\|[[:space:]]*head([[:space:]]|$)'
    [[ "$unquoted" =~ $capped ]] && return 0
    local words operands=() w
    read -r -a words <<<"${pre//[\"\']/}"
    for w in "${words[@]:1}"; do
        [[ "$w" == -* ]] || operands+=("$w")
    done
    [ "${#operands[@]}" -ge 2 ] || return 1    # a pattern and a path
    [ -f "${operands[-1]}" ] || return 1
    for w in "${operands[@]}"; do
        [ -d "$w" ] && return 1
    done
    return 0
}

# ANTS-2141-INV-6 — pure-ish predicate: return 0 = warn-eligible raw source
# search, 1 = not. MUST `return`, never `exit`, so the harness can call it
# in-process. On a match it also sets ANTS_NUDGE_TOOL (the §2.4 tally bucket)
# as a side output. Operates on the jq-decoded command string, never raw JSON
# (ANTS-1252 INV-7). See §2.2.
ants_is_source_search() {
    local cmd="$1"
    ANTS_NUDGE_TOOL=""
    # pre is the first pipeline stage, so "X | grep" is not a search.
    ants_nudge_command_head "$cmd" || return 1
    local pre="$ANTS_NUDGE_PRE"
    local first second
    read -r first second _ <<<"$pre"
    # Only a search command goes on: the bounded test below strips quoted text
    # one match at a time, which takes seconds on a long heredoc command.
    case "$first" in
        rg|ag|ack|ack-grep|grep|egrep|fgrep|git|find) ;;
        *) return 1 ;;
    esac
    ants_search_output_bounded "$cmd" "$pre" && return 1

    # Eligibility — inspect the leading command token(s).
    case "$first" in
        rg)            ANTS_NUDGE_TOOL=rg;       return 0 ;;
        ag)            ANTS_NUDGE_TOOL=ag;       return 0 ;;
        ack|ack-grep)  ANTS_NUDGE_TOOL=ack;      return 0 ;;
        grep|egrep|fgrep)
            # -r or -R alone or in a cluster such as -nr, or --recursive.
            local rflag='(^|[[:space:]])-[A-Za-z]*[rR]'
            if [[ "$pre" =~ $rflag ]] || [[ " $pre " == *" --recursive"* ]]; then
                ANTS_NUDGE_TOOL="grep"; return 0
            fi
            ;;
        git)
            if [ "$second" = "grep" ]; then ANTS_NUDGE_TOOL=git-grep; return 0; fi
            ;;
        find)
            # First path operand must be a project SOURCE location.
            local op="${second#./}"
            case "$op" in
                ""|.|src|src/*|tests|tests/*|include|include/*) : ;;
                *) return 1 ;;
            esac
            # Need a name/path primary, and no mutating/exec primary.
            case " $pre " in
                *" -name "*|*" -iname "*|*" -path "*|*" -ipath "*) : ;;
                *) return 1 ;;
            esac
            # Mutating/exec primary → not a search we route (spec §2.2). The
            # shorter globs subsume the longer ones (" -execdir"/" -okdir"/
            # " -fprintf" each begin with " -exec"/" -ok"/" -fprint"), so listing
            # both would be shellcheck SC2221/SC2222 dead patterns (ANTS-2143).
            case " $pre " in
                *" -delete"*|*" -exec"*|*" -ok"*|*" -fprint"*|*" -fls"*)
                    return 1 ;;
            esac
            # ANTS-5520: a find alone only lists names, and the tip's verbs
            # search contents. It is a search only when piped into an
            # `xargs` that runs a content searcher.
            local xargs_search='\|[[:space:]]*xargs[[:space:]]([^|]*[[:space:]])?(e|f)?(grep|rg|ag|ack)([[:space:]]|$)'
            [[ "$cmd" =~ $xargs_search ]] || return 1
            ANTS_NUDGE_TOOL="find"
            return 0
            ;;
    esac
    return 1
}

# ANTS-2023-INV-5 — pure-ish predicate: return 0 = a code-file read-dump worth
# nudging toward file_outline/read_region, 1 = not. MUST `return`, never `exit`
# (in-process testable, like ants_is_source_search). On a match it sets
# ANTS_NUDGE_TOOL (the §2.3 tally bucket) to the matched leading token. Operates
# on the jq-decoded command string, never raw JSON (ANTS-1252 INV-7). The two
# predicates' leading-token sets ({cat,head,tail,bat} vs the search tools) are
# disjoint, so no command matches both. See docs/specs/ANTS-2023-soft-warn-cat-head-tail.md §2.2.
ants_is_source_read() {
    local cmd="$1"
    ANTS_NUDGE_TOOL=""

    # A redirect / heredoc / PIPE anywhere means this is not a pure read-dump
    # (writing, feeding input, or processing — not dumping a file to be read).
    # Scanned $cmd-wide — only ever narrows to no-warn (ANTS-2023 §2.2). Unlike
    # the grep class (where a leading grep with a trailing pipe still warns), a
    # piped cat is a processing pipeline, so any '|' disqualifies.
    case "$cmd" in *">"*|*"<<"*|*"|"*) return 1 ;; esac

    ants_nudge_command_head "$cmd" || return 1
    local pre="$ANTS_NUDGE_PRE"

    # Split pre into words WITHOUT glob expansion (read -a splits on IFS only;
    # `for tok in $pre` would expand a literal *.cpp). Element 0 is the command.
    local parts
    read -r -a parts <<<"$pre"
    case "${parts[0]:-}" in
        cat|head|tail|bat) : ;;
        *) return 1 ;;
    esac

    # The first operand not beginning with '-' must be a code source file:
    # under src/|tests/|include/ (with or without ./) OR a code extension.
    # New logic vs ants_is_source_search (which only reads first/second). A
    # separated option-argument (e.g. `-n 50`) is mis-read as the operand — an
    # accepted blind spot (ANTS-2023 §2.2 (d)).
    local i op=""
    for ((i = 1; i < ${#parts[@]}; i++)); do
        case "${parts[i]}" in
            -*) continue ;;          # skip flags
            *) op="${parts[i]}"; break ;;
        esac
    done
    [ -z "$op" ] && return 1
    op="${op#./}"
    case "$op" in
        src/*|tests/*|include/*|*.cpp|*.cc|*.cxx|*.c|*.h|*.hpp|*.hh|*.lua)
            ANTS_NUDGE_TOOL="${parts[0]}"
            return 0 ;;
    esac
    return 1
}

# ANTS-2141-INV-8 — best-effort tally append + cap (≤500 lines, kept-last-250).
# Never fails the caller. Usage: <tool> <warned> <kind> [<bypassed>]; warned
# and bypassed are the literals "true"/"false", kind is "search" or "read".
# ANTS-5776 (INV-13) — the row's ppid is the Claude process, which ants-mcpd
# matches against its own parent to count one session. See §2.4.
ants_grep_nudge_record() {
    local tool="$1" warned="$2" kind="$3" bypassed="${4:-false}"
    local dir; dir="$(ants_grep_nudge_dir)"
    local f="$dir/count.jsonl"
    mkdir -p "$dir" 2>/dev/null || return 0
    # ANTS-7896 — one writer at a time: a row appended while another hook
    # trims was lost, and two trims shared one temp name. No flock, or no
    # lock within 2 s, still records (best effort, as before).
    local lock_fd=""
    if command -v flock >/dev/null 2>&1 && exec {lock_fd}>>"$f.lock" 2>/dev/null; then
        flock -w 2 "$lock_fd" 2>/dev/null || :
    fi
    local n=0 tmp
    [ -f "$f" ] && n="$(wc -l <"$f" 2>/dev/null || echo 0)"
    if [ "${n:-0}" -ge 500 ] 2>/dev/null && tmp="$(mktemp "$f.XXXXXX" 2>/dev/null)"; then
        if tail -n 250 "$f" 2>/dev/null >"$tmp"; then
            mv -f "$tmp" "$f" 2>/dev/null || rm -f "$tmp" 2>/dev/null
        else
            rm -f "$tmp" 2>/dev/null
        fi
    fi
    local ts
    ts="$(date -u +%Y-%m-%dT%H:%M:%SZ 2>/dev/null || echo '')"
    printf '{"ts":"%s","tool":"%s","kind":"%s","warned":%s,"bypassed":%s,"ppid":%s}\n' \
        "$ts" "$tool" "$kind" "$warned" "$bypassed" "${PPID:-0}" >>"$f" 2>/dev/null || true
    [ -n "$lock_fd" ] && exec {lock_fd}>&-
    return 0
}

# ANTS-2141-INV-7/INV-9, ANTS-8009 — each tip shows once per session. Usage:
# <tip> [<session_id>], tip one of search|read|diff|status. return 0 = already
# shown (=> SUPPRESS); 1 = first time / I/O error / no key (=> EMIT, and
# stamp). FAIL-OPEN: any failure returns 1. See §2.3.
ants_tip_already_shown() {
    local tip="$1" key="${ANTS_GREP_NUDGE_KEY:-}"
    # Key: the session_id if it passes the pack's validator, else $PPID (one
    # per Claude process). ANTS_GREP_NUDGE_KEY overrides both, for tests.
    [ -n "$key" ] || key="$(ants_validate_session_id "${2:-}")"
    [ -n "$key" ] || key="${PPID:-}"
    key="${key//[^a-zA-Z0-9_-]/}"
    case "$key" in ''|0) return 1 ;; esac
    local dir; dir="$(ants_grep_nudge_dir)"
    local stamp="$dir/$key.$tip.stamp"
    mkdir -p "$dir" 2>/dev/null || return 1
    [ -f "$stamp" ] && return 0
    touch "$stamp" 2>/dev/null || true
    # ANTS-6519 — one stamp per session and tip; drop those over a week old.
    find "$dir" -maxdepth 1 -type f -name '*.stamp' -mtime +7 -delete 2>/dev/null || true
    return 1
}

# ANTS-4516 — report the installed pack's drift from the repo. Two ids were
# shipped, tested and green while having no effect on the machine for a
# month: the installed hooks are a COPY, nothing re-runs
# tools/install-hooks.sh, and the only route was somebody remembering.
#
# Reports; it does not install. The item weighed running the installer at
# launch against emitting a message and chose the message — writing into
# ~/.claude on every session start is a much larger blast radius than a
# line of text, and the fix is one command the reader can run deliberately.
#
# Fires only where the pack is AUTHORED, the only place a hook is edited and
# so the only session that can act on it: `hooks/` holds _common.sh and
# tools/install-hooks.sh sits beside it. Only the files the installer copies
# are compared.
#
# Silent when the install dir is absent: that is "never installed", which
# this cannot distinguish from "installed elsewhere", and reporting every
# hook as stale would be a worse answer than none.
ants_hook_drift_line() {
    local src="${1:-${ANTS_PROJECT_ROOT:-}/hooks}"
    local dst="${2:-${HOME:-/nonexistent}/.claude/hooks}"
    [ -d "$src" ] && [ -d "$dst" ] || return 0
    [ -f "$src/_common.sh" ] && [ -f "$src/../tools/install-hooks.sh" ] || return 0
    command -v cmp >/dev/null 2>&1 || return 0

    local drifted="" f base
    for f in "$src"/ants-*.sh "$src"/_common.sh; do
        [ -f "$f" ] || continue
        base="${f##*/}"
        # cmp against a missing file is a difference, which is right: a hook
        # added to the pack and never installed is drift of the same kind.
        cmp -s "$f" "$dst/$base" && continue
        drifted="${drifted}${drifted:+,}${base%.sh}"
    done
    [ -n "$drifted" ] || return 0

    # Trimmed: this shares the preamble's 500 B envelope (ANTS-1252 INV-3),
    # and the names matter less than the fact and the remedy.
    # The remedy comes first, so that the cap can only cut names.
    printf '[ants:hooks] run tools/install-hooks.sh — stale vs repo: %s\n' \
        "${drifted:0:100}"
}
