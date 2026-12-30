#!/usr/bin/env bash
# ANTS-7225 — runs the add-on's tests under Node. See spec.md.
set -u
here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
if ! command -v node >/dev/null 2>&1; then
    echo "FAIL: node is not on PATH. This test runs packaging/claude-mod under Node.js 18 or later; install it (nodejs)." >&2
    exit 1
fi
failed=0
for t in test_secrets.mjs test_mod.mjs; do
    node "$here/$t" || failed=1
done
exit "$failed"
