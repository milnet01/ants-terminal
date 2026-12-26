#!/usr/bin/env bash
# ants-terminal PreToolUse(Bash) hook — token-saving veto + soft-warn.
# Spec: docs/specs/ANTS-1252-token-saving-hook-pack.md § 1.2; soft-warn: docs/specs/ANTS-2141-soft-warn-grep-find-over.md.
# Two routing classes:
#  - SOFT-WARN (ANTS-2141): a raw source search (grep -r / rg / project find)
#    → non-blocking PreToolUse `additionalContext` nudge toward the MCP index
#    verbs; the command still runs. Tallied always.
#    ANTS-7229: git status / log --oneline → a git_state tip (op:status /
#    op:log); a --stat diff → a git_state op:diff tip. The command runs.
#  - ANTS-8009: each of the four tips (search, read, diff, status/log) shows
#    once per session, then stays silent.
#  - BLOCK: ROADMAP|grep → roadmap_query. Emit a PreToolUse
#    `permissionDecision:"deny"` with a `permissionDecisionReason`.
# INV-4: block reason ≤ 200 B. INV-7: jq -r only. INV-12: bypass token
# never appears in the reason string.

set -u

# shellcheck source=hooks/_common.sh disable=SC1091
case "$0" in */*) . "${0%/*}/_common.sh" ;; *) . ./_common.sh ;; esac   # ANTS-7380 — no fork

ants_in_project_or_exit

command -v jq >/dev/null 2>&1 || exit 0

# INV-7 — parse via jq -r, never regex on raw JSON. ANTS-7380 — one jq for
# both fields: the session id on the first line, the command after it.
input="$(jq -r '((.session_id // "") | tostring | gsub("\n"; " ")), (.tool_input.command // "")' 2>/dev/null)"
case "$input" in
    *$'\n'*) session_id="${input%%$'\n'*}"; cmd="${input#*$'\n'}" ;;
    *) exit 0 ;;                                # no command
esac

# Override: a `# ants-bypass` token ANYWHERE in the command lets it through
# untouched, before any pattern below is tested. The token never appears in
# a reason text (INV-12); readers learn about it from hooks/README.md.
# ANTS-5776 (ANTS-2141 INV-14) — a bypassed search or read is still tallied,
# marked bypassed, so token_usage's raw_side can count the silences.
case "$cmd" in
    *"# ants-bypass"*)
        unbypassed="${cmd//"# ants-bypass"/}"
        if ants_is_source_search "$unbypassed"; then
            ants_grep_nudge_record "${ANTS_NUDGE_TOOL:-grep}" false search true
        elif ants_is_source_read "$unbypassed"; then
            ants_grep_nudge_record "${ANTS_NUDGE_TOOL:-cat}" false read true
        fi
        exit 0 ;;
esac

# ANTS-2141 — soft-warn a raw source search (grep -r / rg / project find).
# NON-blocking: emit a PreToolUse `additionalContext` reminder and let the
# command run. Shown once per session; every eligible match is tallied even
# when the nudge is suppressed. Fail-open (a broken cache never silences the
# warn). See docs/specs/ANTS-2141-soft-warn-grep-find-over.md §2.1-§2.4.
if ants_is_source_search "$cmd"; then
    nudge_tool="${ANTS_NUDGE_TOOL:-grep}"
    if ants_tip_already_shown search "$session_id"; then
        ants_grep_nudge_record "$nudge_tool" false search   # counted, nudge suppressed
        exit 0
    fi
    ants_grep_nudge_record "$nudge_tool" true search
    # shellcheck disable=SC2016  # backticks are literal markdown, not a subshell
    ctx='Ants tip: that was a raw source search. Prefer mcp__ants__workspace_search (project-wide code search) / find_definition (where it is defined) / trace (who calls it) — indexed, far fewer tokens than streaming grep/find output back.'
    jq -nc --arg c "$ctx" \
        '{hookSpecificOutput:{hookEventName:"PreToolUse", additionalContext:$c}}'
    exit 0
fi

# ANTS-2023 — soft-warn a source read-dump (cat/head/tail/bat over a code file).
# Same non-blocking shape and counter as the grep/find nudge above, with its
# own once-per-session stamp, advice text and tally-bucket fallback. Fail-open. See
# docs/specs/ANTS-2023-soft-warn-cat-head-tail.md §2.1-§2.3.
if ants_is_source_read "$cmd"; then
    nudge_tool="${ANTS_NUDGE_TOOL:-cat}"
    if ants_tip_already_shown read "$session_id"; then
        ants_grep_nudge_record "$nudge_tool" false read   # counted, nudge suppressed
        exit 0
    fi
    ants_grep_nudge_record "$nudge_tool" true read
    # shellcheck disable=SC2016  # backticks are literal markdown, not a subshell
    ctx='Ants tip: that dumped a whole source file. Prefer mcp__ants__file_outline (symbols/structure) or mcp__ants__read_region (a line range) — far fewer tokens than cat-ing the entire file back.'
    jq -nc --arg c "$ctx" \
        '{hookSpecificOutput:{hookEventName:"PreToolUse", additionalContext:$c}}'
    exit 0
fi

# CFG-0656 — roadmap_query answers for ONE project, this one. A grep over
# other projects' roadmaps (`grep X */ROADMAP.md`, or a case-folding glob
# like `*/[Rr][Oo][Aa][Dd][Mm][Aa][Pp].md`) has no verb to go to, so
# blocking it is a refusal, not a redirect. Only a word that names THIS
# project's file counts: `ROADMAP.md`, `./ROADMAP.md` or its absolute path.
# `read -ra` splits on whitespace and expands no glob, so a pattern is
# seen as the text it is.
#
# ANTS-2169 — nor is ROADMAP.md read when grep EXCLUDES it (`grep -v
# ROADMAP.md`, `--exclude=ROADMAP.md`): filtering the file out of a list is a
# legitimate use. Inverting excuses only the pattern: `grep -v TODO
# ROADMAP.md` reads the file. The invert flag counts only in an option word,
# alone or in a cluster (`-nv`); a `-v` inside a path (`my-vault/`) is not it.
#
# Both are judged per command, in the segment loop below, as the git check
# is: only a command that starts with grep and names the file reads it, or a
# `cat ROADMAP.md` piped on to a grep. So `git log --grep x -- ROADMAP.md`,
# a commit message naming both, and another program's `-v` do not count. A cat
# into a file that a later command greps is not seen.
roadmap_read=0
roadmap_cat=0

# ANTS-4517 — same false-positive shape, on the git branch. The diff pattern
# below once matched the phrase ANYWHERE in the command, so WRITING about a diff —
# an echo, a heredoc, a sed replacement, this file's own comments — was
# vetoed while running no git at all. It blocked the fix to itself twice.
#
# A real invocation sits at a COMMAND POSITION. Anchoring to the start of the
# whole string is the obvious over-correction: a pipeline's or a compound's
# later stage runs git exactly as its first does. So split on the separators
# and test each segment's head. The status/log patterns are tested the same
# way, so `cd x && git status` is vetoed as `git status` is.
#
# ANTS-7069 — a separator or new line inside quotes is text, so it starts no
# segment: `git commit -m "x; git status"` is one commit. A backslash escapes
# the next character, except inside single quotes.
#
# ANTS-7302 — a heredoc's body is text too: its lines become empty segments
# up to the closing delimiter (tab-stripped for `<<-`). Only a delimiter
# that is a plain word counts, so `$((1<<2))` opens no heredoc.
git_diff_stat=0
git_status_log=0
# A space inside quotes is written as \001, so a quoted phrase stays one word.
# Where a pipeline ends, a segment holding only \002 is written.
# ANTS-7380 — every check below needs "git" or "ROADMAP.md" in a segment,
# so a command naming neither skips the scan.
_scan=""
case "$cmd" in *git*|*ROADMAP.md*)
_scan=$(printf '%s\n' "$cmd" | LC_ALL=C awk -v sq="'" '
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
        else if (c == "(" || c == ")") c = "\n"
        printf "%s", c
    }
    if (q != "") printf "\001"
    else if (esc) printf " "
    else if (piped) printf "\n"
    else printf "\n\002\n"
    esc = 0
}') ;;
esac
# A relative ROADMAP.md is this project's own until a `cd` leaves the project.
_rel=ROADMAP.md
while IFS= read -r _seg; do
    _seg=${_seg#"${_seg%%[![:space:]]*}"}
    read -r -a _words <<<"$_seg" || :
    case "${_words[0]:-}" in
        $'\002') roadmap_cat=0 ;;
        cd)
            _to=${_words[1]:-$HOME}
            _to=${_to#[\"\']}; _to=${_to%[\"\']}
            _to=${_to//$'\001'/ }
            case "$_to" in \~|\~/*) _to=$HOME${_to#\~} ;; esac
            case "$_to" in
                "$ANTS_PROJECT_ROOT"|"$ANTS_PROJECT_ROOT"/*) _rel=ROADMAP.md ;;
                /*|..|../*) _rel=$'\003' ;;   # matches no word
            esac ;;
        cat)
            for _w in "${_words[@]:1}"; do
                _w=${_w#[\"\']}; _w=${_w%[\"\']}
                case "$_w" in
                    "$_rel"|"./$_rel"|"$ANTS_PROJECT_ROOT/ROADMAP.md") roadmap_cat=1 ;;
                esac
            done ;;
        grep)
            # _own: ROADMAP.md is a file operand. _pat_own: it is the pattern.
            # _pat: a pattern has been seen. _skip: the next word is an
            # option's argument.
            _own=0; _pat_own=0; _pat=0; _inv=0; _skip=""
            for _w in "${_words[@]:1}"; do
                _w=${_w#[\"\']}; _w=${_w%[\"\']}
                _w=${_w//$'\001'/ }
                _named=0
                case "$_w" in
                    "$_rel"|"./$_rel"|"$ANTS_PROJECT_ROOT/ROADMAP.md") _named=1 ;;
                esac
                if [ -n "$_skip" ]; then
                    [ "$_skip" = pattern ] && [ "$_named" -eq 1 ] && _pat_own=1
                    _skip=""
                    continue
                fi
                case "$_w" in
                    --invert-match) _inv=1 ;;
                    --regexp|--file) _pat=1; _skip=pattern ;;
                    --regexp=*|--file=*) _pat=1 ;;
                    --exclude|--exclude-dir|--exclude-from|--include) _skip=other ;;
                    --*) ;;
                    -?*)
                        _flags=${_w#-}
                        while [ -n "$_flags" ]; do
                            case "$_flags" in
                                v*) _inv=1 ;;
                                [ef]*) _pat=1; [ "${#_flags}" -eq 1 ] && _skip=pattern; break ;;
                                [mABCdD]*) [ "${#_flags}" -eq 1 ] && _skip=other; break ;;
                            esac
                            _flags=${_flags#?}
                        done ;;
                    *)
                        if [ "$_pat" -eq 0 ]; then
                            _pat=1; _pat_own=$_named
                        elif [ "$_named" -eq 1 ]; then
                            _own=1
                        fi ;;
                esac
            done
            if [ "$_own" -eq 1 ] || [ "$roadmap_cat" -eq 1 ] ||
               { [ "$_pat_own" -eq 1 ] && [ "$_inv" -eq 0 ]; }; then
                roadmap_read=1
            fi ;;
    esac
    case "$_seg" in
        "git diff --stat"*) git_diff_stat=1 ;;
        "git status"|"git status "*|"git log --oneline"*|"git log -n"*"--oneline"*)
            git_status_log=1 ;;
    esac
done <<SCAN
$_scan
SCAN

# The block branch: a read of this project's own ROADMAP.md.
reason=""
[ "$roadmap_read" -eq 1 ] && \
    reason='use mcp__ants__roadmap_query (status=active returns ~10x fewer tokens than full ROADMAP); nothing in this command ran'

# ANTS-7229 — a read-only git form runs, with a tip toward git_state. Refused,
# it cost a whole turn 729 times in 45 days (claude-config, 2026-12-02), and a
# chained `git add && git diff --stat` lost its add half. A diff asks for
# CHANGED LINES, so its tip names op:"diff" (ANTS-2169).
if [ -z "$reason" ]; then
    tip=""
    if [ "$git_diff_stat" -eq 1 ] && ! ants_tip_already_shown diff "$session_id"; then
        tip='Ants tip: mcp__ants__git_state op:"diff" gives per-file added/removed counts (hunks:true for @@ headers) in fewer tokens.'
    elif [ "$git_status_log" -eq 1 ] && ! ants_tip_already_shown status "$session_id"; then
        tip='Ants tip: mcp__ants__git_state (op:"status": branch, ahead/behind, files; op:"log") gives the same git facts in fewer tokens.'
    fi
    [ -n "$tip" ] && jq -nc --arg c "$tip" \
        '{hookSpecificOutput:{hookEventName:"PreToolUse", additionalContext:$c}}'
    exit 0
fi

# Cap to 200 B (ANTS-1252 INV-4). printf truncation via `cut -c` is locale-safe.
reason="$(printf '%s' "$reason" | LC_ALL=C cut -c1-200)"

# Emit a deny. Top-level decision:"block" is deprecated for PreToolUse.
# jq -nc keeps the payload compact and escapes the reason properly without
# us hand-rolling JSON.
jq -nc --arg r "$reason" \
    '{hookSpecificOutput:{hookEventName:"PreToolUse", permissionDecision:"deny", permissionDecisionReason:$r}}'

exit 0
