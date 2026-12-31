#!/usr/bin/env bash
# tools/install-hooks.sh — install the ants-terminal hook pack into
# ~/.claude/settings.json. See docs/specs/ANTS-1252-token-saving-hook-pack.md § 2.
#
# Hardening (loop 2 cold-eyes):
#  - INV-5: lstat ~/.claude/settings.json; abort if it's a symlink.
#  - INV-6: sentinel-key fence (`ants_hooks_pack_v1`) — NOT text-fence
#    comments (jq strips JSON comments).
#  - INV-8: refuse a settings.json that is not a JSON object; write
#    tmpfile, check it holds one, ONLY then rename.
#  - cp --no-dereference for the backup (don't follow malicious link).
#  - Idempotent: a re-run with the sentinel set, identical scripts and the
#    pack's registrations as hook_entries writes them is a no-op.
#
# Flags:
#   --dry-run         List planned changes without touching disk.
#   --uninstall       Remove the sentinel key + ants-* hook entries.
#   --target <path>   Override settings.json target (default
#                     ~/.claude/settings.json). Test-only.
#   --hooks-dir <path> Override install dir for hook scripts (default
#                     ~/.claude/hooks/). Test-only.
#   -h | --help       Print usage.

set -euo pipefail

usage() {
    cat <<'EOF'
tools/install-hooks.sh — install ants-terminal Claude Code hook pack.

Usage: tools/install-hooks.sh [--dry-run] [--uninstall]
                              [--target <settings.json>]
                              [--hooks-dir <dir>]
EOF
}

dry_run=0
uninstall=0
target="${HOME}/.claude/settings.json"
hooks_dir="${HOME}/.claude/hooks"
src_dir="$(cd "$(dirname "$0")/.." && pwd)/hooks"

while [ $# -gt 0 ]; do
    case "$1" in
        --dry-run) dry_run=1; shift ;;
        --uninstall) uninstall=1; shift ;;
        --target) target="$2"; shift 2 ;;
        --hooks-dir) hooks_dir="$2"; shift 2 ;;
        -h|--help) usage; exit 0 ;;
        *) echo "unknown flag: $1" >&2; usage >&2; exit 2 ;;
    esac
done

command -v jq >/dev/null 2>&1 || { echo "jq required" >&2; exit 1; }

# ANTS-1252-INV-5 — lstat target. Symlinks abort hard.
if [ -L "$target" ]; then
    echo "settings.json is a symlink — resolve manually before installing" >&2
    echo "  target: $target" >&2
    exit 1
fi

# ANTS-6488 — checked here, in the main shell: the splices read the file
# inside $( ), where set -e does not reach, so a failed parse there yields
# empty text rather than stopping the script.
if [ -f "$target" ] && ! jq -e 'type == "object"' "$target" >/dev/null 2>&1; then
    echo "settings.json is not a JSON object — fix or remove it, then re-run" >&2
    echo "  target: $target" >&2
    exit 1
fi

if [ "$dry_run" -eq 0 ]; then
    mkdir -p "$(dirname "$target")"
    mkdir -p "$hooks_dir"
fi

# Claude Code runs a command through a shell, so a path holding a space or a
# shell character is single-quoted. claudesetup.cpp's shellWord() matches.
# shellcheck disable=SC2016  # jq's program, not the shell's
word_def='def word: if test("^[\\p{L}\\p{N}_./@%+=:,-]+$") then . else @sh end;'

# Build the hook entries we want to splice in. Schema mirrors the
# Claude Code hook config docs (event → matcher → command). Each command
# is a script name; jq prefixes $hooks_dir and quotes the result.
hook_entries() {
    jq --arg d "$hooks_dir" "$word_def"'.hooks[][].hooks[].command |= ($d + "/" + . | word)' <<'EOF'
{
  "ants_hooks_pack_v1": true,
  "hooks": {
    "SessionStart": [
      {"matcher": "*", "hooks": [{"type": "command", "command": "ants-session-preamble.sh"}]},
      {"matcher": "*", "hooks": [{"type": "command", "command": "ants-inbox-notice.sh"}]},
      {"matcher": "*", "hooks": [{"type": "command", "command": "ants-know-how-notice.sh"}]}
    ],
    "UserPromptSubmit": [
      {"hooks": [{"type": "command", "command": "ants-inbox-notice.sh", "timeout": 5}]},
      {"hooks": [{"type": "command", "command": "ants-turn-snapshot.sh", "timeout": 10}]}
    ],
    "PreToolUse": [
      {"matcher": "Bash", "hooks": [{"type": "command", "command": "ants-bash-veto.sh"}]},
      {"matcher": "Bash|Read|Grep", "hooks": [{"type": "command", "command": "ants-env-guard.sh", "timeout": 10}]},
      {"matcher": "Read", "hooks": [{"type": "command", "command": "ants-read-roadmap-veto.sh"}]}
    ],
    "PostToolUse": [
      {"matcher": "*", "hooks": [{"type": "command", "command": "ants-inbox-notice.sh", "timeout": 5}]}
    ]
  }
}
EOF
}

# Read current settings (or {}). jq treats absent file as a parse
# error so we synthesise the empty object.
read_settings() {
    if [ -f "$target" ]; then
        jq '.' "$target"
    else
        echo '{}'
    fi
}

# Removes the hook ENTRIES whose command is in $cmds, then any group and
# event left empty. A group is not dropped for containing one: a user's hook
# can share the group (INV-13).
# shellcheck disable=SC2016  # jq's $cmds, not the shell's
strip_def='def strip($cmds):
    if .hooks then
        .hooks |= with_entries(
            .value |= (map(.hooks |= map(select((.command // "") as $c | $cmds | index($c) | not)))
                       | map(select((.hooks // []) | length > 0))))
        | .hooks |= with_entries(select(.value | length > 0))
        | if (.hooks | length) == 0 then del(.hooks) else . end
    else . end;'

# ANTS-7309 — hooks that left the pack. An older install still runs them, so
# install and uninstall both delete their scripts and their settings entries.
retired_scripts=(ants-drift-check.sh ants-precompact-snapshot.sh)
retired_commands="$(printf '%s\n' "${retired_scripts[@]}" \
    | jq -R --arg d "$hooks_dir" '$d + "/" + .' | jq -sc '.')"

splice_install() {
    local current drop='[]'
    current="$(read_settings)"
    # A changed registration: take the pack's old entries out, so its groups
    # are appended afresh. Current ones stay where they are.
    registrations_current 2>/dev/null || drop="$pack_commands"
    # Append the pack's groups to whatever each event already holds, skipping
    # a group whose command is already there.
    # Not jq's `*`, which REPLACES arrays and so dropped every existing
    # group under an event the pack also uses (INV-13).
    jq --argjson pack "$(hook_entries)" --argjson drop "$drop" \
       --argjson retired "$retired_commands" --argjson unquoted "$unquoted_commands" "$strip_def"'
        strip($drop + $retired + $unquoted)
        | .ants_hooks_pack_v1 = true
        | .hooks = (reduce ($pack.hooks | to_entries[]) as $e (.hooks // {};
            (.[$e.key] // []) as $have
            | ([$have[].hooks[]?.command]) as $cmds
            | .[$e.key] = $have + [$e.value[] | select((.hooks[0].command) as $c | $cmds | index($c) | not)]))
    ' <<<"$current"
}

# True when the pack's commands are registered exactly as hook_entries
# writes them: same events, matchers and settings.
# shellcheck disable=SC2016  # jq's $cmds, not the shell's
regs_def='def regs: [(.hooks // {}) | to_entries[] | .key as $e | .value[]
                   | .matcher as $m | .hooks[]?
                   | select(.command as $c | $cmds | index($c))
                   | [$e, $m, .]] | sort;'
registrations_current() {
    jq -e --argjson pack "$(hook_entries)" --argjson cmds "$pack_commands" "$regs_def"'
        regs == ($pack | regs)' "$target" >/dev/null
}

# The files this pack ships, and the hook commands it puts in settings.
# Uninstall removes exactly these: a pattern such as ants-*.sh in the
# install dir also matches scripts other tools put there. The commands
# are the exact paths hook_entries writes, so a same-named script in
# another folder is kept, and a new hook goes in hook_entries only.
pack_files=("$src_dir"/ants-*.sh "$src_dir"/_common.sh)
pack_commands="$(hook_entries | jq -c '[.hooks[][].hooks[].command] | unique')"
# The same commands without the quoting, as an earlier install wrote them.
unquoted_commands="$(printf '%s\n' "${pack_files[@]##*/}" \
    | jq -R --arg d "$hooks_dir" "$word_def"'($d + "/" + .) | select(word != .)' | jq -sc '.')"

splice_uninstall() {
    local current
    current="$(read_settings)"
    jq --argjson cmds "$pack_commands" --argjson retired "$retired_commands" \
        --argjson unquoted "$unquoted_commands" \
        "$strip_def"' del(.ants_hooks_pack_v1) | strip($cmds + $unquoted + $retired)' <<<"$current"
}

# True when the sentinel is set, the registrations are current and every pack
# file in the install dir matches the source.
sentinel_and_scripts_current() {
    [ -f "$target" ] || return 1
    local sentinel
    sentinel="$(jq -r '.ants_hooks_pack_v1 // false' "$target")"
    [ "$sentinel" = "true" ] || return 1
    local f
    for f in "${retired_scripts[@]}"; do
        [ -e "$hooks_dir/$f" ] || [ -L "$hooks_dir/$f" ] && return 1
    done
    jq -e --argjson retired "$retired_commands" \
        '[.hooks[]?[]?.hooks[]?.command] | any(. as $c | $retired | index($c))' \
        "$target" >/dev/null && return 1
    registrations_current || return 1
    for f in "${pack_files[@]}"; do
        local base="${f##*/}"
        local installed="$hooks_dir/$base"
        [ -e "$installed" ] || return 1
        if ! cmp -s "$f" "$installed"; then return 1; fi
    done
    return 0
}

# ANTS-1252-INV-8 — atomic-rename: write tmpfile in same dir, check it
# holds a JSON object, only then mv -f.
atomic_write_settings() {
    local content="$1"
    local tmp
    tmp="$(mktemp "${target}.XXXXXX")"
    printf '%s\n' "$content" > "$tmp"
    # `jq empty` alone passes an empty file, so require an object.
    if ! jq -e 'type == "object"' "$tmp" >/dev/null 2>&1; then
        rm -f "$tmp"
        echo "ERROR: would have written something other than a JSON object; aborting" >&2
        return 1
    fi
    chmod 0600 "$tmp"
    mv -f "$tmp" "$target"
}

if [ "$uninstall" -eq 1 ]; then
    new_content="$(splice_uninstall)"
    if [ "$dry_run" -eq 1 ]; then
        echo "[dry-run] would write to: $target"
        echo "[dry-run] removed sentinel + ants-* entries"
        echo "$new_content"
        echo "[dry-run] would unlink from $hooks_dir:"
        for f in "${pack_files[@]}"; do
            echo "  ${f##*/}"
        done
        echo "  ants-mcpd.path"
        exit 0
    fi
    if [ -f "$target" ]; then
        cp --no-dereference -- "$target" "${target}.ants-backup"
    fi
    atomic_write_settings "$new_content"
    for f in "${pack_files[@]}"; do
        rm -f "$hooks_dir/${f##*/}" 2>/dev/null || true
    done
    for f in "${retired_scripts[@]}"; do
        rm -f "$hooks_dir/$f" 2>/dev/null || true
    done
    rm -f "$hooks_dir/ants-mcpd.path" 2>/dev/null || true
    echo "uninstalled ants_hooks_pack_v1 from $target"
    exit 0
fi

# ANTS-5553 — ants-inbox-notice.sh finds ants-mcpd through this file when it
# is not on PATH (a build-tree install). Refreshed on every run, since the
# rest of the install can be a no-op.
mcpd_bin="$(cd "$src_dir/.." && pwd)/build/ants-mcpd"
if [ "$dry_run" -eq 0 ] && [ -x "$mcpd_bin" ]; then
    printf '%s\n' "$mcpd_bin" > "$hooks_dir/ants-mcpd.path"
fi

if sentinel_and_scripts_current; then
    if [ "$dry_run" -eq 1 ]; then
        echo "[dry-run] already installed at $target — no changes"
    else
        echo "ants_hooks_pack_v1 already installed; no changes"
    fi
    exit 0
fi

new_content="$(splice_install)"

# Name each registration of the pack's that differs and is about to be
# replaced: it may be the user's own edit. settings.json.ants-backup keeps it.
if [ -f "$target" ]; then
    verb="replaced"
    [ "$dry_run" -eq 1 ] && verb="would replace"
    # An unquoted command from an older install is compared as if quoted.
    jq -r --argjson pack "$(hook_entries)" --argjson cmds "$pack_commands" \
        --argjson unquoted "$unquoted_commands" --arg verb "$verb" "$word_def$regs_def"'
        (.hooks[]?[]?.hooks[]? | select(.command as $c | $unquoted | index($c)) | .command) |= word
        | (regs - ($pack | regs))[]
        | "\($verb): \(.[0]) [\(.[1] // "no matcher")] \(.[2] | tojson)"' "$target"
fi

if [ "$dry_run" -eq 1 ]; then
    echo "[dry-run] would write to: $target"
    echo "$new_content"
    echo "[dry-run] would copy:"
    for f in "${pack_files[@]}"; do
        echo "  $f → $hooks_dir/${f##*/}"
    done
    exit 0
fi

# Backup with --no-dereference (don't follow link target).
if [ -f "$target" ]; then
    cp --no-dereference -- "$target" "${target}.ants-backup"
fi

# Copy the scripts before the settings name them, so a failed copy never leaves
# Claude Code running a hook that is not there. Skip if target is a symlink
# (don't follow the link to write through it) or contents already match.
for f in "${pack_files[@]}"; do
    base="${f##*/}"
    dst="$hooks_dir/$base"
    if [ -L "$dst" ]; then
        echo "skip $base (target is a symlink)" >&2
        continue
    fi
    if [ -f "$dst" ] && cmp -s "$f" "$dst"; then
        continue
    fi
    cp -f -- "$f" "$dst"
    chmod 0755 "$dst"
done

atomic_write_settings "$new_content"

# Retired scripts go last: until then the old settings still named them.
for f in "${retired_scripts[@]}"; do
    rm -f "$hooks_dir/$f"
done

echo "installed ants_hooks_pack_v1:"
echo "  settings: $target"
echo "  hooks:    $hooks_dir/"
