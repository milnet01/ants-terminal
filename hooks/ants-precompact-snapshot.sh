#!/usr/bin/env bash
# ants-terminal PreCompact hook — todo snapshot for next-session resume.
# Spec: docs/specs/ANTS-1252-token-saving-hook-pack.md § 1.5
# Side-effect-only (INV-10 → zero stdout). Exits 0 always.
#
# Reads the transcript named by the stdin payload's `transcript_path`,
# extracts the most recent TodoWrite list, and writes it to
# ~/.cache/ants-terminal/precompact_<sessionId>.json.
#
# INV-2 — sessionId regex-validated BEFORE any filesystem
# interpolation. INV-9 — only fires inside a recognised project.

set -u

# shellcheck source=hooks/_common.sh disable=SC1091
case "$0" in */*) . "${0%/*}/_common.sh" ;; *) . ./_common.sh ;; esac   # ANTS-7380 — no fork

ants_in_project_or_exit

command -v jq >/dev/null 2>&1 || exit 0

# Stdin carries the hook envelope; we want sessionId + transcript_path.
payload="$(cat 2>/dev/null || true)"
[ -z "$payload" ] && exit 0

raw_sid="$(printf '%s' "$payload" | jq -r '.session_id // .sessionId // empty' 2>/dev/null)"
sid="$(ants_validate_session_id "$raw_sid")"
[ -z "$sid" ] && exit 0

transcript="$(printf '%s' "$payload" | jq -r '.transcript_path // empty' 2>/dev/null)"
[ -z "$transcript" ] && exit 0
[ -r "$transcript" ] || exit 0

cache_dir="${HOME}/.cache/ants-terminal"
mkdir -p "$cache_dir" 2>/dev/null || exit 0
# ANTS-7898 — one snapshot per session; drop those idle a week, as the
# grep-nudge stamps are (_common.sh, ANTS-6519).
find "$cache_dir" -maxdepth 1 -type f -name 'precompact_*.json' -mtime +7 -delete 2>/dev/null || true

# `sid` already matches `^[a-zA-Z0-9_-]{1,64}$` (INV-2) so it's safe
# to interpolate into the path.
out="$cache_dir/precompact_${sid}.json"
tmp="$out.tmp"

# Walk the JSONL transcript; remember the last TodoWrite payload. Audit TL-11 —
# each content element is read on its own, so a message holding a TodoWrite
# block AND another block no longer emits a trailing `null` that `tail -n 1`
# then wrote over a good snapshot.
# ANTS-7380 — bounded by bytes, so a transcript of long lines can't make
# this hook block compaction (budget: 30 ms; 1 MiB measured 13 ms). Past
# the bound the first line is cut, so it is dropped.
max_bytes=1048576
todos_of='.message.content[]? | objects | .input.todos? // empty'
size="$(stat -c %s "$transcript" 2>/dev/null || echo 0)"
if [ "${size:-0}" -gt "$max_bytes" ]; then
    last_todos="$(tail -c "$max_bytes" "$transcript" 2>/dev/null | sed 1d \
        | jq -c "$todos_of" 2>/dev/null | tail -n 1)"
else
    last_todos="$(jq -c "$todos_of" "$transcript" 2>/dev/null | tail -n 1)"
fi

[ -z "$last_todos" ] && exit 0

jq -nc --argjson todos "$last_todos" \
    '{ts: now | todate, todos: $todos}' > "$tmp" 2>/dev/null || exit 0
mv -f "$tmp" "$out" 2>/dev/null || rm -f "$tmp" 2>/dev/null

exit 0
