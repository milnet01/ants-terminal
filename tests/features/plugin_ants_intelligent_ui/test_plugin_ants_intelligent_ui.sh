#!/bin/bash
# ANTS-7912 — the plugin_ants_intelligent_ui ctest. INV-10 (the licence is
# upstream's, byte for byte) always runs. INV-7 (tests/code-sh-test.sh) and
# INV-8 (tests/resume.test.ts) with ANTS-7925's live drawing
# (tests/stream.test.ts), both run by claude plugin test from a copy of the
# plugin holding only those tests, need typst and claude; without them the
# test reports a skip (77). The rest of the copied suite is a manual check:
# claude-plugins/ants-intelligent-ui/UPSTREAM.md.
set -u
root=$(cd "$(dirname "$0")/../../.." && pwd)
plugin="$root/claude-plugins/ants-intelligent-ui"

want=$(grep -oE '[0-9a-f]{64}' "$plugin/UPSTREAM.md" | head -1)
have=$(sha256sum "$plugin/LICENSE" | cut -d' ' -f1)
if [ -z "$want" ] || [ "$want" != "$have" ]; then
    echo "FAIL INV-10: LICENSE sha256 $have, UPSTREAM.md records '$want'"
    exit 1
fi
echo "ok INV-10: LICENSE matches UPSTREAM.md"

for tool in typst claude; do
    if ! command -v "$tool" >/dev/null; then
        echo "SKIP: $tool not installed; INV-7 and INV-8 not run"
        exit 77
    fi
done

work=$(mktemp -d "${TMPDIR:-/tmp}/ants-iui-test.XXXXXX") || exit 1
trap 'rm -rf "$work"' EXIT

(cd "$plugin" && TMPDIR="$work" sh tests/code-sh-test.sh) || { echo "FAIL INV-7"; exit 1; }

cp -R "$plugin" "$work/plugin"
find "$work/plugin/tests" -name '*.test.ts' ! -name resume.test.ts ! -name stream.test.ts -delete
out=$(cd "$work" && claude plugin test "$work/plugin" 2>&1); rc=$?
printf '%s\n' "$out" | grep -E '^\((pass|fail)\)| pass$| fail$|^Ran '
if [ $rc -ne 0 ] || ! printf '%s\n' "$out" | grep -qE '^ *[1-9][0-9]* pass$' \
        || printf '%s\n' "$out" | grep -qE '^ *[1-9][0-9]* fail$'; then
    echo "FAIL INV-8 or ANTS-7925: claude plugin test exit $rc"
    exit 1
fi
echo "ok INV-7, INV-8, ANTS-7925"
