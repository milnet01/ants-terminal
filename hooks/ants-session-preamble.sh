#!/usr/bin/env bash
# ants-terminal SessionStart hook — compact orientation block.
# Spec: docs/specs/ANTS-1252-token-saving-hook-pack.md § 1.1
# Cap: ≤ 500 bytes total stdout (INV-3).
#
# Cost class: per-session injection (text-size-in-tokens).
# Injection contract: stdout is prepended to the model's first turn,
# so we emit ONLY structured `[ants:*]` lines and nothing else.

set -u

# shellcheck source=hooks/_common.sh disable=SC1091
case "$0" in */*) . "${0%/*}/_common.sh" ;; *) . ./_common.sh ;; esac   # ANTS-7380 — no fork

ants_in_project_or_exit
cd "$ANTS_PROJECT_ROOT" 2>/dev/null || exit 0

# Hard time budget: do not block Claude > 150 ms cold. If `git` /
# `jq` are missing we degrade silently per INV-1.
command -v git >/dev/null 2>&1 || exit 0

branch="$(git symbolic-ref --short HEAD 2>/dev/null || echo '?')"
upstream_state="$(git rev-list --left-right --count "@{u}...HEAD" 2>/dev/null || echo '0	0')"
behind="$(printf '%s' "$upstream_state" | awk '{print $1}')"
ahead="$(printf '%s' "$upstream_state" | awk '{print $2}')"
# ANTS-7899 — text from the repository (a commit subject, the tests
# summary) goes into Claude's context, so each is printed as one quoted
# string: a quote inside it cannot end the value or pose as another field.
# jq escapes it; without jq, quotes, backslashes and control characters go.
ants_quote() {
    if command -v jq >/dev/null 2>&1; then
        jq -Rr '@json' 2>/dev/null | head -n 1
    else
        printf '"%s"\n' "$(tr -d '\000-\037"\\')"
    fi
}
last_log="$(git log -1 --format='%s' 2>/dev/null | head -c 80 | ants_quote)"

# Resume snapshot (set by PreCompact) — read it iff the session is the
# same one. Capped to 240 bytes so the project header always fits in
# the 500 B INV-3 envelope.
resume_line=""
# ANTS-6537 — the id comes from SessionStart's stdin payload, as PreCompact's
# does, so both name the same snapshot; CLAUDE_CODE_SESSION_ID is the fallback.
raw_sid=""
if [ ! -t 0 ] && command -v jq >/dev/null 2>&1; then
    raw_sid="$(jq -r '.session_id // .sessionId // empty' 2>/dev/null)"
fi
[ -z "$raw_sid" ] && raw_sid="${CLAUDE_CODE_SESSION_ID:-}"
sid="$(ants_validate_session_id "$raw_sid")"
if [ -n "$sid" ]; then
    snap="${HOME}/.cache/ants-terminal/precompact_${sid}.json"
    if [ -r "$snap" ] && command -v jq >/dev/null 2>&1; then
        resume_line="$(jq -r '
            if (.todos | type) == "array" then
                "[ants:resume] " + (
                    .todos
                    | map(select(.status == "in_progress" or .status == "pending"))
                    | map(.content)
                    | join("; ")
                    | .[0:200]
                )
            else empty end
        ' "$snap" 2>/dev/null | head -c 240)"
    fi
fi

# Compose under the 500 B cap. `head -c` on the final pipeline is the
# enforcement, but each line is already pre-trimmed.
{
    printf '[ants:project] branch=%s ahead=%s behind=%s last=%s\n' \
        "$branch" "${ahead:-0}" "${behind:-0}" "$last_log"
    # ANTS-5734 § 2.8 — the one-call symbol lookup, named early so the cap
    # never cuts it.
    printf '[ants:verbs] trace: definition, callers, refs, tests in 1 call; include:[docs] for doc lines\n'
    # ANTS-4516 — the installed pack silently drifting from this repo is
    # worth a line: a hook fix here has no effect on the machine until the
    # installer runs, and nothing runs it. Emitted before the softer lines
    # because it is the one that asks for an action, and the block is
    # head -c 500'd (INV-3) from the top.
    ants_hook_drift_line
    if [ -f .ants-tests-summary ]; then
        printf '[ants:tests] %s\n' "$(head -n 1 .ants-tests-summary | head -c 100 | ants_quote)"
    fi
    [ -n "$resume_line" ] && printf '%s\n' "$resume_line"
} | head -c 500

exit 0
