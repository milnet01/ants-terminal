#!/usr/bin/env bash
# ANTS-5570 — refresh the bundled Claude Code workflow pack
# (share/ants-terminal/claude-workflow/) from the claude-config build
# (~/.claude/tools/build-pack writes ~/.claude/dist/ants-workflow). Refuses a
# pack that still names this machine's folders, since the pack ships to users.
#   tools/sync-workflow-pack.sh [source-dir]
set -euo pipefail

src="${1:-$HOME/.claude/dist/ants-workflow}"
root="$(git rev-parse --show-toplevel)"
dest="$root/share/ants-terminal/claude-workflow"

[ -f "$src/.claude-plugin/marketplace.json" ] || {
    echo "sync-workflow-pack: $src holds no .claude-plugin/marketplace.json" >&2; exit 2; }
if grep -rlE '/home/[a-z]|/mnt/[A-Z]' "$src"; then
    echo "sync-workflow-pack: the files above name machine folders; not copied" >&2
    exit 1
fi
rm -rf "$dest"
mkdir -p "$dest"
cp -a "$src/." "$dest/"
echo "sync-workflow-pack: copied $(find "$dest" -type f | wc -l) files to $dest"
