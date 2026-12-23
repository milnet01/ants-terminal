#!/bin/bash
# ANTS-6060 — tools/check-standards-index.sh matches a link's whole target.
# See spec.md.

set -uo pipefail
unset GIT_DIR GIT_WORK_TREE GIT_INDEX_FILE GIT_COMMON_DIR

SCRIPT="$(cd "$(dirname "$0")/../../.." && pwd)/tools/check-standards-index.sh"
command -v git >/dev/null 2>&1 || { echo "SKIP: git not available"; exit 77; }

failures=0
check() {
    if [[ "$2" == 0 ]]; then echo "  ok   — $1"
    else echo "  FAIL — $1"; failures=$((failures + 1)); fi
}

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
git init -q "$tmp/repo"
s="$tmp/repo/docs/standards"
mkdir -p "$s/languages"
printf '[a](mcp-errors.md) [b](languages/python.md#top)\n' > "$s/README.md"
touch "$s/mcp-errors.md" "$s/languages/python.md"

run() { out=$(cd "$tmp/repo" && bash "$SCRIPT" 2>&1); rc=$?; }

run
check "control: linked files pass (got $rc)" "$([[ $rc == 0 ]]; echo $?)"

touch "$s/errors.md" "$s/python.md" "$s/languages/README.md"
run
check "exit 1 (got $rc)" "$([[ $rc == 1 ]]; echo $?)"
for f in errors.md python.md languages/README.md; do
    check "INV-1/2 $f is named as missing" "$(grep -qx "    $f" <<<"$out"; echo $?)"
done

[[ $failures == 0 ]] || { echo "$out"; exit 1; }
echo PASS
