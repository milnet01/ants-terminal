#!/usr/bin/env bash
# ants-terminal PreToolUse(Read) hook — block full reads of ROADMAP.md.
# Spec: docs/specs/ANTS-1252-token-saving-hook-pack.md § 1.3
# Triggers: tool=Read AND target == project ROADMAP.md AND size > 50 KiB
#           AND no `offset`/`limit` (partial reads are always allowed).
# INV-7: jq -r only. INV-12 has no analogue here (no in-band override).

set -u

# shellcheck source=hooks/_common.sh disable=SC1091
case "$0" in */*) . "${0%/*}/_common.sh" ;; *) . ./_common.sh ;; esac   # ANTS-7380 — no fork

ants_in_project_or_exit

command -v jq >/dev/null 2>&1 || exit 0

# INV-7 — jq -r, never raw-regex. ANTS-7380 — one jq reads stdin: a read
# with an offset or limit (spec § 1.3 escape path) yields no target, so
# partial-slice reads are always allowed.
target="$(jq -r 'if (.tool_input.offset // .tool_input.limit) != null then empty
                 else .tool_input.file_path // empty end' 2>/dev/null)"

[ -z "$target" ] && exit 0

# Resolve target relative to project root. The Read tool is documented
# to receive absolute paths, but we treat the bare filename as a hit
# too in case the contract loosens.
roadmap="$ANTS_PROJECT_ROOT/ROADMAP.md"
case "$target" in
    "$roadmap"|"ROADMAP.md") : ;;
    *) exit 0 ;;
esac

[ -r "$roadmap" ] || exit 0

# Size gate: only veto large ROADMAPs. `wc -c` is portable and
# byte-exact; 51200 = 50 KiB.
size="$(wc -c <"$roadmap" 2>/dev/null || echo 0)"
if [ "${size:-0}" -lt 51200 ]; then
    exit 0
fi

reason='use mcp__ants__roadmap_query (status=active saves ~10x tokens; status=all returns the full set at ~12 K vs ~123 K). Read with offset/limit also bypasses this veto.'
reason="$(printf '%s' "$reason" | LC_ALL=C cut -c1-200)"

jq -nc --arg r "$reason" \
    '{hookSpecificOutput:{hookEventName:"PreToolUse", permissionDecision:"deny", permissionDecisionReason:$r}}'

exit 0
