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
ants_safe_git

branch="$(git symbolic-ref --short HEAD 2>/dev/null || echo '?')"
# No upstream, or git failing, is not "in sync": say so instead of counting.
if upstream_state="$(git rev-list --left-right --count "@{u}...HEAD" 2>/dev/null)"; then
    read -r behind ahead <<<"$upstream_state"
    sync="ahead=$ahead behind=$behind"
else
    sync="upstream=none"
fi
# ANTS-7899 — text from the repository (the commit subject) goes into
# Claude's context, so it is printed as one quoted string: a quote inside it
# cannot end the value or pose as another field.
# jq escapes it; without jq, quotes, backslashes and control characters go.
ants_quote() {
    if command -v jq >/dev/null 2>&1; then
        jq -Rr '@json' 2>/dev/null | head -n 1
    else
        printf '"%s"\n' "$(tr -d '\000-\037"\\')"
    fi
}
last_log="$(git log -1 --format='%s' 2>/dev/null | head -c 80 | ants_quote)"

# Compose under the 500 B cap. `head -c` on the final pipeline is the
# enforcement, but each line is already pre-trimmed.
{
    if jq -e '.source == "compact"' >/dev/null 2>&1; then
        printf '[ants:verbs] session_returns mode "digest" shows what you were doing before compaction.\n'
    fi
    printf '[ants:project] branch=%s %s last=%s\n' "$branch" "$sync" "$last_log"
    # ANTS-5734 § 2.8 — the one-call symbol lookup, named early so the cap
    # never cuts it. ANTS-5739 — two verbs sessions hand-wrote scripts for.
    printf '[ants:verbs] trace: definition, callers, refs, tests in 1 call; include:[docs] for doc lines. apply_edits: replacements across files. file_outline paths:[...]: headings of many docs\n'
    # ANTS-4516 — the installed pack silently drifting from this repo is
    # worth a line: a hook fix here has no effect on the machine until the
    # installer runs, and nothing runs it. Emitted before the softer lines
    # because it is the one that asks for an action, and the block is
    # head -c 500'd (INV-3) from the top.
    ants_hook_drift_line
} | head -c 500

exit 0
