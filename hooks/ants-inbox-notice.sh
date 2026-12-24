#!/usr/bin/env bash
# ants-terminal SessionStart + UserPromptSubmit + PostToolUse hook —
# unread-mail notice.
# ANTS-5553: a session_message sits unread until the session asks for its
# inbox, and nothing prompts it to. This announces mail when it waits:
#   [ants:inbox] 2 unread messages from other sessions — read with ...
# and prints nothing otherwise, so it costs no tokens on a quiet inbox.
#
# ANTS-5619: the plain line reached only Claude's context, so the user never
# saw it, and mail arriving mid-session waited for the user's next prompt.
# When the payload names its event the hook now answers in JSON: a
# `systemMessage` the user sees, plus `additionalContext` telling Claude to
# read the mail before anything else. On PostToolUse and (ANTS-5716)
# UserPromptSubmit it speaks only when the count has RISEN, or a newer message
# has arrived, since this session was last told; PostToolUse also asks ants-mcpd at most once per
# ANTS_INBOX_INTERVAL seconds (default 30). A payload with no event gets the
# plain line, as before. Without jq the event is unknown, except that a
# PostToolUse payload is recognised and left alone: it has no session id to
# throttle by.
#
# Unlike the rest of the pack it is NOT gated on `.ants-project`: the store
# mailbox serves every registered project. ants-mcpd decides which project the
# cwd belongs to, and an unregistered one refuses, which prints nothing.
#
# ants-mcpd is found via $ANTS_MCPD, then PATH, then the `ants-mcpd.path` file
# install-hooks.sh writes beside this script. Fail-open: no binary, a failed
# call or an unparseable reply all print nothing and exit 0.

set -u

# For ants_validate_session_id only; the project gate is not called.
# shellcheck source=hooks/_common.sh disable=SC1091
. "${0%/*}/_common.sh"

# ANTS-7324 — PostToolUse runs this on every tool call, so the path to the
# throttle starts as few programs as it can: one jq reads all four fields
# (NUL-separated, so any path survives) and bash builtins do the rest.
event=""
agent=""
cwd=""
sid=""
if command -v jq >/dev/null 2>&1; then
    {
        IFS= read -r -d '' event
        IFS= read -r -d '' agent
        IFS= read -r -d '' cwd
        IFS= read -r -d '' sid
    } < <(jq -j '[.hook_event_name, .agent_id, .cwd, .session_id]
                 | map((. // "") | tostring | . + "\u0000") | add' 2>/dev/null)
else
    IFS= read -r -d '' payload
    [[ $payload =~ \"hook_event_name\"[[:space:]]*:[[:space:]]*\"PostToolUse\" ]] && exit 0
fi
# A session id names a state file, so only a valid one is used.
sid="$(ants_validate_session_id "$sid")"

# The per-session record of the count this session was last told about.
state=""
if [ -n "$sid" ]; then
    state_dir="${XDG_RUNTIME_DIR:-$HOME/.cache}/ants-inbox"
    state="$state_dir/$sid"
fi

# PostToolUse fires on every tool call: throttle before spawning anything
# else (flock is the one program this path starts after jq).
# ANTS-7895 — a subagent's call carries its parent's session id, so it would
# be told about the mail and record the count, and the parent never would.
# agent_id marks a subagent; agent_type alone also marks a main session
# started with --agent, which must still be told.
if [ "$event" = "PostToolUse" ]; then
    [ -n "$agent" ] && exit 0
    [ -n "$state" ] || exit 0
    # ANTS-7897 — parallel tool calls each passed the check below and each
    # announced the same mail. One checks at a time; the others skip, and the
    # lock is released when this script exits. No flock: unguarded, as before.
    [ -d "$state_dir" ] || mkdir -p "$state_dir" 2>/dev/null || exit 0
    if command -v flock >/dev/null 2>&1; then
        exec {lock_fd}>>"$state.lock" 2>/dev/null || exit 0
        flock -n "$lock_fd" 2>/dev/null || exit 0
    fi
    # ANTS-7324 — the last check's time is the file's content, read and
    # written by builtins; an empty or old-style file counts as never.
    interval="${ANTS_INBOX_INTERVAL:-30}"
    last=0
    [ -r "$state.checked" ] && read -r last < "$state.checked"
    case "$last" in ''|*[!0-9]*) last=0 ;; esac
    # A negative age means the clock went back: check again.
    age=$((EPOCHSECONDS - last))
    [ "$age" -ge 0 ] && [ "$age" -lt "$interval" ] && exit 0
    printf '%s\n' "$EPOCHSECONDS" > "$state.checked" 2>/dev/null
    : > "$state.lock" 2>/dev/null   # in use: SessionStart's prune keeps it
fi

# ANTS-7898 — one set of state files per session; at SessionStart, drop
# those idle a week, as the grep-nudge stamps are (_common.sh, ANTS-6519).
if [ "$event" = "SessionStart" ] && [ -n "$state" ]; then
    find "$state_dir" -maxdepth 1 -type f -mtime +7 -delete 2>/dev/null || true
fi

mcpd="${ANTS_MCPD:-}"
if [ -z "$mcpd" ]; then
    mcpd="$(command -v ants-mcpd 2>/dev/null || true)"
fi
if [ -z "$mcpd" ]; then
    pathfile="$(dirname "$0")/ants-mcpd.path"
    [ -r "$pathfile" ] && mcpd="$(head -n 1 "$pathfile")"
fi
[ -n "$mcpd" ] && [ -x "$mcpd" ] || exit 0

# The session's own cwd from the hook payload, else ours.
[ -n "$cwd" ] || cwd="$PWD"
# The store keys a project by its root and refuses a subdirectory, so ask
# about the enclosing repository's top level when there is one. A cwd holding
# its own .git is that top level already (ANTS-7324: no git per prompt).
if [ ! -e "$cwd/.git" ] && command -v git >/dev/null 2>&1; then
    top="$(git -C "$cwd" rev-parse --show-toplevel 2>/dev/null || true)"
    [ -n "$top" ] && cwd="$top"
fi

# ANTS-7897 — jq escapes every character a path can carry, control
# characters included. Without jq, only the two that break a string most
# often are escaped.
if command -v jq >/dev/null 2>&1; then
    request="$(jq -nc --arg c "$cwd" '{caller_cwd: $c, op: "inbox", limit: 1}')"
else
    esc="${cwd//\\/\\\\}"
    esc="${esc//\"/\\\"}"
    request="{\"caller_cwd\":\"$esc\",\"op\":\"inbox\",\"limit\":1}"
fi

reply="$(timeout 2 "$mcpd" --call session_message "$request" 2>/dev/null || true)"

# ANTS-7324 — a bash regex, not grep | head | cut.
[[ $reply =~ \"unacked_count\":([0-9]+) ]] || exit 0
count="${BASH_REMATCH[1]}"
# The one message asked for is the newest. Its id tells new mail apart when an
# ack and an arrival leave the count unchanged.
newest=0
[[ $reply =~ \"message_id\":([0-9]+) ]] && newest="${BASH_REMATCH[1]}"

told=0
told_id=0
if [ -n "$state" ] && [ -r "$state" ]; then
    { read -r told; read -r told_id; } < "$state"
    case "$told" in ''|*[!0-9]*) told=0 ;; esac
    case "$told_id" in ''|*[!0-9]*) told_id=0 ;; esac
fi
remember() {
    [ -n "$state" ] || return 0
    { [ -d "$state_dir" ] || mkdir -p "$state_dir" 2>/dev/null; } && printf '%s\n' "$1" "$newest" > "$state" 2>/dev/null
}

if [ "$count" = 0 ]; then
    remember 0
    exit 0
fi
# Mid-session, speak only about mail that arrived since this session was told.
# ANTS-5716: UserPromptSubmit too; only SessionStart repeats a known count.
if { [ "$event" = "PostToolUse" ] || [ "$event" = "UserPromptSubmit" ]; } \
    && [ "$count" -le "$told" ] \
    && { [ "$told_id" -eq 0 ] || [ "$newest" -le "$told_id" ]; }; then
    remember "$count"
    exit 0
fi
remember "$count"

if [ "$count" = "1" ]; then
    noun="message"
else
    noun="messages"
fi

if [ -z "$event" ]; then
    printf '[ants:inbox] %s unread %s from other sessions — read with session_message (op:"inbox", caller_cwd:"%s"), then ack each.\n' \
        "$count" "$noun" "$cwd"
    exit 0
fi

if [ "$event" = "PostToolUse" ]; then
    seen="New mail arrived while you were working: $count unread $noun"
else
    seen="$count unread $noun"
fi
visible="[ants:inbox] $seen from other sessions."
context="[ants:inbox] $seen from other sessions are waiting in this project's inbox. Read them now, before continuing other work: call session_message with op:\"inbox\" and caller_cwd:\"$cwd\", act on or answer each, then ack each with op:\"ack\" and the same caller_cwd. Tell the user what they asked for."
# An event name came from jq, so jq is present here.
jq -cn --arg ev "$event" --arg vis "$visible" --arg ctx "$context" \
    '{systemMessage: $vis, hookSpecificOutput: {hookEventName: $ev, additionalContext: $ctx}}'
exit 0
