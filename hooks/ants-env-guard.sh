#!/usr/bin/env bash
# ants-terminal PreToolUse(Bash, Read, Grep) hook — ANTS-7224. Refuses a call
# that would print a .env file into the conversation, or put one into git.
# What it covers and how to override it: hooks/README.md.
#
# It runs in every project, not only Ants repositories. It stops an accident
# and is no security boundary: text inside quotes is not looked into
# ("$(cat .env)", bash -c '...', ssh host '...'), nor is a program that opens
# the file itself. It fails open.

set -u
export LC_ALL=C   # bytes, not characters: far quicker on a long command

# Most calls name none of these, so they leave before jq starts. This test on
# the raw payload only ever decides to leave; every verdict below uses jq's
# decoded fields (ANTS-1252 INV-7).
payload="$(cat)"
case "$payload" in
    *.env*|*git*add*|*git*stage*|*git*commit*) ;;
    *) exit 0 ;;
esac
command -v jq >/dev/null 2>&1 || exit 0

# shellcheck source=hooks/_common.sh disable=SC1091
case "$0" in */*) . "${0%/*}/_common.sh" ;; *) . ./_common.sh ;; esac

{
    IFS= read -r -d '' tool
    IFS= read -r -d '' cwd
    IFS= read -r -d '' path
    IFS= read -r -d '' glob
    IFS= read -r -d '' mode
    IFS= read -r -d '' cmd
} < <(jq -j '[.tool_name, .cwd, (.tool_input | .file_path // .path, .glob, .output_mode, .command)]
             | .[] | (. // "" | tostring), ([0] | implode)' 2>/dev/null <<<"$payload")

# True when a path, or a glob in its last part, names a file of secrets.
is_secret() {
    case "${1##*/}" in
        *.example|*.sample|*.template|*.dist) return 1 ;;
        .env|.env.*|'.env*'*|'.env?'*|'.env['*|'.env{'*) return 0 ;;
    esac
    return 1
}

# The file's name goes into text Claude reads, so only plain characters stay.
shown_name() {
    local name="${1##*/}"
    name="${name//[^A-Za-z0-9._*?-]/_}"
    printf '%s' "${name:0:60}"
}

deny_read() {
    ants_deny "Nothing ran: this would print the secret values in $(shown_name "$1") into the conversation. To see the names only: cut -d= -f1 FILE. To use the values, load them in the command that needs them (set -a; . ./FILE; set +a) or read the variable in code. To change one, append to the file or use sed -i. For a value the user has to give, the Ants tool request_secret asks them for it and saves it, without showing it to you."
}

deny_git() {
    ants_deny "Nothing ran: this would put $(shown_name "$1") into git, where its secret values stay in the history. Add it to .gitignore and git add the other files by name; if it is already staged, run git restore --staged on it, or git rm --cached if git tracks it. Commit a .env.example holding names without values. If the user wants this file committed, ask them to run the command."
}

case "$tool" in
    Read) is_secret "$path" && deny_read "$path"; exit 0 ;;
    Grep)
        # The other modes print file names or counts.
        [ "$mode" = content ] || exit 0
        is_secret "$path" && deny_read "$path"
        is_secret "$glob" && deny_read "$glob"
        exit 0 ;;
esac
case "$cmd" in ''|*"# ants-bypass"*) exit 0 ;; esac

# --- One simple command, split into words ------------------------------------

unquote() {   # $1 = a word as written, $2 = the variable to set
    local plain="${1//[\"\'\\]/}"
    printf -v "$2" '%s' "${plain//$'\001'/ }"
}

# Notes one redirect: $1 = descriptor, $2 = operator, $3 = target.
note_redirect() {
    local target
    unquote "$3" target
    case "$2" in
        '<') case "$1" in ''|0) input="$target" ;; esac ;;
        '>'|'>>'|'>&')
            case "$1" in ''|1|'&') ;; *) return ;; esac
            case "$target" in
                /dev/stdout|/dev/stderr|/dev/tty|/dev/fd/*) ;;
                -|[0-9]) [ "$2" = '>&' ] || prints=0 ;;
                *) prints=0 output="$target" ;;
            esac ;;
    esac
}

# Sets words[], bare[] (1 = written with no quote or backslash), input (the
# file on standard input), prints (0 = standard output goes to a file) and
# output (that file).
parse_words() {
    local raw w pre op target fd wait_fd="" wait_op=""
    words=() bare=() input="" prints=1 output=""
    read -r -a raw <<<"$1"
    for w in "${raw[@]}"; do
        if [ -n "$wait_op" ]; then
            note_redirect "$wait_fd" "$wait_op" "$w"
            wait_op=""
            continue
        fi
        case "$w" in
            '#'*) break ;;
            [\<\>]*|[0-9\&][\<\>]*) ;;
            *[\"\'\\]*)
                unquote "$w" w
                words+=("$w") bare+=(0)
                continue ;;
        esac
        while [[ $w == *[\<\>]* ]]; do
            pre="${w%%[<>]*}"; w="${w#"$pre"}"
            op="${w%%[!<>&]*}"; w="${w#"$op"}"
            target="${w%%[<>]*}"; w="${w#"$target"}"
            fd="$pre"
            case "$pre" in ''|[0-9]|'&') ;; *) words+=("$pre") bare+=(1); fd="" ;; esac
            if [ -n "$target" ]; then
                note_redirect "$fd" "$op" "$target"
            else
                wait_fd="$fd" wait_op="$op"
            fi
        done
        case "$w" in
            '') continue ;;
            \~|\~/*) w="$HOME${w#\~}" ;;
        esac
        words+=("$w") bare+=(1)
    done
}

# Sets first to the index of the command name: past assignments, shell
# keywords and programs that run the command after them.
find_command() {
    local named=0   # 1 = the last program takes a name after -u, -g or -p
    first=0
    while [ "$first" -lt "${#words[@]}" ]; do
        case "${words[first]}" in
            sudo|doas|env) named=1 ;;
            command|builtin|exec|nohup|time|nice|timeout) named=0 ;;
            if|elif|while|until|then|else|do|'!'|'{') ;;
            -[ugp]) first=$((first + named)) ;;
            -*|[A-Za-z_]*=*) ;;
            *) [[ ${words[first]} =~ ^[0-9.]+[smhd]?$ ]] || return ;;
        esac
        first=$((first + 1))
    done
}

# --- Printing a file ----------------------------------------------------------

# True when this command prints variable names, a count or nothing. $1 = command.
names_only() {
    local all a
    all=" ${*:2} "
    case "$1" in
        wc) return 0 ;;
        cut) [[ $all =~ \ -f\ ?1\  && $all =~ \ -d\ ?=\  ]] ;;
        sed) [[ $all == *'s/=.*/'* || $all =~ \ (-i|--in-place) || $all =~ \ -[nErsz]+i ]] ;;
        awk|gawk|mawk) [[ $all =~ \ -F\ ?=\  && $all =~ \{\ ?print\ [$]1\ ?\} ]] ;;
        diff) [[ $all =~ \ (-q|--brief)\  ]] ;;
        grep|egrep|fgrep|rg|ag|ack)
            # -o with a pattern for the start of the line up to the = sign.
            local names='\^\(?\[(A|a|_|0|\^=)[A-Za-z0-9_-]*\][+*]\)?=?'
            [[ $all =~ \ (-[A-Za-z]*o[A-Za-z]*|--only-matching)\  && $all =~ \ $names\  ]] && return 0
            for a in "${@:2}"; do
                case "$a" in
                    --quiet|--silent|--count|--files-with-matches|--files-without-match) return 0 ;;
                    --*) ;;
                    -*[qclL]*) return 0 ;;
                esac
            done
            return 1 ;;
        *) return 1 ;;
    esac
}

# Sets found to a secret file this command reads. A search's pattern is not a
# file: grep -r '\.env' src searches for the text. $1 = command.
find_secret_operand() {
    local a skip="" pattern_next=0 search
    case "$1" in grep|egrep|fgrep|rg|ag|ack) pattern_next=1 ;; esac
    search=$pattern_next
    found=""
    if is_secret "$input"; then found="$input"; return 0; fi
    for a in "${@:2}"; do
        if [ -n "$skip" ]; then
            [ "$skip" = glob ] && is_secret "$a" && found="$a"
            skip=""
            continue
        fi
        case "$search$a" in
            1--regexp|1--file|1-[!-]|1-[!-]*e)
                case "$a" in
                    *e|-f|--regexp) pattern_next=0 skip=pattern ;;
                    -g) skip=glob ;;
                    -[ABCmtTjM]) skip=other ;;
                esac
                continue ;;
            1-e*|1--regexp=*|1--file=*) pattern_next=0; continue ;;
            1--include=*|1--glob=*) is_secret "${a#*=}" && found="$a"; continue ;;
            1--include|1--glob) skip=glob; continue ;;
            1--exclude|1--exclude-dir|1--max-count|1--context|1--after-context|1--before-context|1--type|1--type-not|1--threads|1--sort)
                skip=other; continue ;;
            1--color) [ "$1" = rg ] && skip=other; continue ;;   # grep's takes =
            [01]-*) continue ;;
        esac
        if [ "$pattern_next" -eq 1 ]; then
            pattern_next=0
        elif is_secret "$a"; then
            found="$a"
        fi
    done
    [ -n "$found" ]
}

# --- Putting a file into git --------------------------------------------------

# These read file names and one named file, never a working file through the
# repository's content filters, so ants_safe_git is enough. Each check takes
# pathspecs and uses git_at, git's -C options.

# True when a filter converts this file on its way into git, as git-crypt does.
# What git stores is then not what the file holds. $2 on = git's -C options.
is_converted() {
    case "$(git "${@:2}" check-attr filter -- "$1" 2>/dev/null)" in
        ''|*': filter: unspecified'|*': filter: unset') return 1 ;;
    esac
}

# Refuses on the first secret path in the NUL-separated list on stdin. $1 on =
# the -C options of the folder the paths start from.
deny_listed() {
    local path
    while IFS= read -r -d '' path; do
        is_secret "$path" && ! is_converted "$path" "$@" && deny_git "$path"
    done
}

deny_untracked() {   # $1 = 1 to include ignored files
    local ignore=(--exclude-standard)
    [ "$1" -eq 1 ] && ignore=()
    shift
    deny_listed "${git_at[@]}" < <(git "${git_at[@]}" ls-files -z -o "${ignore[@]}" -- "$@" \
        2>/dev/null | grep -z '\.env')
}

deny_tracked_change() {
    local row path oid now
    while IFS= read -r -d '' row; do
        path="${row#*$'\t'}"
        is_secret "$path" || continue
        read -r _ oid _ <<<"$row"
        now="$(git "${git_at[@]}" hash-object --no-filters -- "$path" 2>/dev/null)"
        [ -n "$now" ] && [ "$now" != "$oid" ] || continue   # empty: deleted
        # After git rm, an add puts it back only if it is not ignored.
        if [ "$removed_now" -eq 1 ]; then
            [ "$ignored_now" -eq 1 ] && continue
            git "${git_at[@]}" check-ignore -q --no-index -- "$path" 2>/dev/null && continue
        fi
        is_converted "$path" "${git_at[@]}" || deny_git "$path"
    done < <(git "${git_at[@]}" ls-files -z -s -- "$@" 2>/dev/null | grep -z '\.env')
}

deny_staged() {
    local top   # the listed paths start there
    top="$(git "${git_at[@]}" rev-parse --show-toplevel 2>/dev/null)" || return
    deny_listed -C "$top" < <(git "${git_at[@]}" diff --cached --name-only -z --no-renames \
        --no-relative --no-ext-diff --diff-filter=d -- "$@" 2>/dev/null | grep -z '\.env')
}

# git add from words[$1] on.
check_add() {
    local i a options=1 whole=0 tracked_only=0 force=0 match paths=()
    for ((i = $1; i < ${#words[@]}; i++)); do
        a="${words[i]}"
        if [ "$options" -eq 1 ]; then
            case "$a" in
                --) options=0; continue ;;
                --dry-run|--pathspec-from-file*) return ;;
                --all|--no-ignore-removal) whole=1; continue ;;
                --update) whole=1 tracked_only=1; continue ;;
                --force) force=1; continue ;;
                --*) continue ;;
                -*)
                    case "$a" in *n*) return ;; esac
                    case "$a" in *A*) whole=1 ;; esac
                    case "$a" in *u*) whole=1 tracked_only=1 ;; esac
                    case "$a" in *f*) force=1 ;; esac
                    continue ;;
            esac
        fi
        case "$a" in *[$\`]*) continue ;; esac   # its value is not known here
        # The shell expands a bare glob, and its * skips dot files; git's does not.
        if [ "${bare[i]}" -eq 1 ] && [[ $a == *[*?[]* ]]; then
            mapfile -t match < <(compgen -G "$a")
            if [ "${#match[@]}" -gt 0 ]; then paths+=("${match[@]}"); continue; fi
        fi
        paths+=("$a")
    done
    if [ "${#paths[@]}" -eq 0 ]; then
        [ "$whole" -eq 1 ] || return
        paths=(:/)
    fi
    deny_tracked_change "${paths[@]}"
    [ "$tracked_only" -eq 1 ] || [ "$ignored_now" -eq 1 ] || deny_untracked "$force" "${paths[@]}"
}

# git commit from words[$1] on.
check_commit() {
    local i a flags options=1 all=0 skip=0 paths=()
    for ((i = $1; i < ${#words[@]}; i++)); do
        a="${words[i]}"
        if [ "$skip" -eq 1 ]; then skip=0; continue; fi
        if [ "$options" -eq 1 ]; then
            case "$a" in
                --) options=0; continue ;;
                --dry-run) return ;;
                --all) all=1; continue ;;
                --message|--file|--author|--date|--template|--reuse-message|--reedit-message|--fixup|--squash|--cleanup|--trailer)
                    skip=1; continue ;;
                --*) continue ;;
                -*)
                    flags="${a#-}"
                    while [ -n "$flags" ]; do
                        case "$flags" in
                            a*) all=1 ;;
                            [mFCct]) skip=1 ;;
                            [mFCctuS]*) break ;;   # the rest is its argument
                        esac
                        flags="${flags#?}"
                    done
                    continue ;;
            esac
        fi
        case "$a" in *[$\`]*) continue ;; esac
        paths+=("$a")
    done
    [ "$unstaged_now" -eq 1 ] || deny_staged "${paths[@]}"
    [ "$removed_now" -eq 1 ] && return
    [ "$all" -eq 1 ] && paths=(:/)
    [ "${#paths[@]}" -eq 0 ] || deny_tracked_change "${paths[@]}"
}

# A command that takes the file back out of the index, before a later commit.
note_unstage() {   # $1 = subcommand, rest = its arguments
    local a named=0
    case "$*" in
        restore*' --staged'*|restore*' -S'*|rm*|reset*) ;;
        *) return ;;   # a plain restore leaves the index alone
    esac
    for a in "${@:2}"; do
        case "$a" in
            -*) ;;
            .) unstaged_now=1 ;;
            *) named=1; is_secret "$a" && unstaged_now=1 ;;
        esac
    done
    [ "$1" = reset ] && [ "$named" -eq 0 ] && unstaged_now=1
    [ "$1" = rm ] && removed_now=$unstaged_now
}

check_git() {   # words[$1] is the first word after git
    local i=$1
    git_at=()
    while :; do
        case "${words[i]:-}" in
            -C)
                git_at+=(-C "${words[i + 1]:-}")
                case "${words[i + 1]:-}" in /*) ;; *) [ "$cwd_known" -eq 1 ] || return ;; esac
                i=$((i + 2)) ;;
            -c|--namespace|--config-env) i=$((i + 2)) ;;
            --git-dir*|--work-tree*) return ;;
            -*) i=$((i + 1)) ;;
            *) break ;;
        esac
    done
    case "${words[i]:-}" in rm|reset|restore) note_unstage "${words[@]:i}"; return ;; esac
    [ "$cwd_known" -eq 1 ] || [ "${#git_at[@]}" -gt 0 ] || return
    case "${words[i]:-}" in
        add|stage) check_add $((i + 1)) ;;
        commit) check_commit $((i + 1)) ;;
    esac
}

# --- The command, one segment at a time ---------------------------------------

unset CDPATH
cwd_known=1
[ -z "$cwd" ] || cd -- "$cwd" 2>/dev/null || cwd_known=0
ants_safe_git
printing=""       # the secret file this pipeline prints, so far
captured=0        # 1 inside NAME=$(...), whose output goes into the variable
outer=()          # captured, cwd_known and the folder, for each open parenthesis
previous=""
ignored_now=0     # an earlier segment wrote .env into .gitignore
unstaged_now=0    # an earlier segment took it out of the index
removed_now=0     # and did so with git rm, so git no longer tracks it
into_variable='^[[:space:]]*((export|local|declare|readonly|typeset)[[:space:]].*|([A-Za-z_][A-Za-z0-9_]*=[^[:space:]]*[[:space:]]+)*[A-Za-z_][A-Za-z0-9_]*=[^[:space:]]*)[$]$'
segments="$(ants_command_segments "$cmd")"
while IFS= read -r segment; do
    [ -n "$segment" ] || continue
    case "$segment" in
        $'\002')
            [ -n "$printing" ] && deny_read "$printing"
            continue ;;
        $'\004')
            outer+=("$captured$cwd_known$PWD")
            [[ $previous =~ $into_variable ]] && captured=1
            continue ;;
        $'\005')
            [ "${#outer[@]}" -gt 0 ] || continue
            state="${outer[-1]}"
            unset 'outer[-1]'
            captured=${state:0:1} cwd_known=${state:1:1}
            cd -- "${state:2}" 2>/dev/null || cwd_known=0
            continue ;;
    esac
    previous="$segment"
    parse_words "$segment"
    find_command
    [ "$first" -lt "${#words[@]}" ] || continue
    name="${words[first]##*/}"
    case "${output##*/}$segment" in .gitignore*.env*) ignored_now=1 ;; esac
    case "$name" in
        cd|pushd)
            target="${words[first + 1]:-$HOME}"
            case "$target" in /*) cwd_known=1 ;; esac
            [ "$cwd_known" -eq 0 ] || cd -- "$target" >/dev/null 2>&1 || cwd_known=0
            continue ;;
        git) check_git $((first + 1)); continue ;;
    esac
    if [ "$captured" -eq 1 ] || [ "$prints" -eq 0 ] || names_only "$name" "${words[@]:first + 1}"; then
        printing=""   # what an earlier stage printed ends here
        continue
    fi
    case "$name" in
        cat|tac|head|tail|less|more|bat|batcat|nl|strings|xxd|od|hexdump|base64|sort|uniq|cut|tr|paste|column|diff|sed|awk|gawk|mawk|grep|egrep|fgrep|rg|ag|ack)
            find_secret_operand "$name" "${words[@]:first + 1}" && printing="$found" ;;
    esac
done <<<"$segments"
[ -n "$printing" ] && deny_read "$printing"
exit 0
