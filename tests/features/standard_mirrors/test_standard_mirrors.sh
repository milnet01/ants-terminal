#!/bin/bash
# ANTS-6062 — tools/check-standard-mirrors.sh --write fails when it cannot
# rewrite a mirror. See spec.md.

set -uo pipefail
unset GIT_DIR GIT_WORK_TREE GIT_INDEX_FILE GIT_COMMON_DIR

SCRIPT="$(cd "$(dirname "$0")/../../.." && pwd)/tools/check-standard-mirrors.sh"
command -v git >/dev/null 2>&1 || { echo "SKIP: git not available"; exit 77; }

failures=0
check() {
    if [[ "$2" == 0 ]]; then echo "  ok   — $1"
    else echo "  FAIL — $1"; failures=$((failures + 1)); fi
}

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
git init -q "$tmp/repo"
mkdir -p "$tmp/repo/docs/standards" "$tmp/bin"
mirror="$tmp/repo/docs/standards/a.md"
echo "new text" > "$tmp/owner.md"
printf '<!-- MIRROR BEGIN %s -->\nold text\n<!-- MIRROR END -->\n' "$tmp/owner.md" > "$mirror"
printf '#!/bin/sh\nexit 1\n' > "$tmp/bin/mv"
chmod +x "$tmp/bin/mv"

out=$(cd "$tmp/repo" && PATH="$tmp/bin:$PATH" bash "$SCRIPT" --write 2>&1); rc=$?
check "INV-1 exit 1 (got $rc)" "$([[ $rc == 1 ]]; echo $?)"
check "INV-1 the mirror is named" "$(grep -q 'a.md: could not be rewritten' <<<"$out"; echo $?)"
check "no temp file is left" "$([[ -z "$(find "$tmp/repo" -name '*.mirror.*')" ]]; echo $?)"

out=$(cd "$tmp/repo" && bash "$SCRIPT" --write 2>&1); rc=$?
check "control: a working write passes (got $rc)" "$([[ $rc == 0 ]]; echo $?)"
check "control: the mirror is refreshed" "$(grep -qx 'new text' "$mirror"; echo $?)"

[[ $failures == 0 ]] || { echo "$out"; exit 1; }
echo PASS
