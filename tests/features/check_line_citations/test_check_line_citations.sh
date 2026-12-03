#!/bin/bash
# ANTS-3647 — tools/check-line-citations.sh refuses a new path:line citation
# in docs/specs/ or docs/standards/. See spec.md.
#
# Runs the real script inside a throwaway git repository. The backticks in
# its fixtures are literal markdown.
# shellcheck disable=SC2016

set -uo pipefail

SCRIPT="$(cd "$(dirname "$0")/../../.." && pwd)/tools/check-line-citations.sh"
command -v git >/dev/null 2>&1 || { echo "SKIP: git not available"; exit 77; }

failures=0
check() {  # check <description> <condition-result>
    if [[ "$2" == "0" ]]; then
        echo "  ok   — $1"
    else
        echo "  FAIL — $1"
        failures=$((failures + 1))
    fi
}

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
cd "$tmp" || exit 2
git init -q .
git config user.email t@example.invalid
git config user.name t
mkdir -p docs/specs docs/standards docs/reviews
printf 'Intro.\n\nSee `src/old.cpp:10` for the loop.\n' > docs/specs/a.md
git add -A && git commit -qm base

run() {  # stage the working tree, run the script; sets $out and $rc
    git add -A
    out=$(timeout 10 bash "$SCRIPT" 2>&1)
    rc=$?
}
reset_tree() {  # git clean drops the empty folders, so remake them
    git reset -q --hard HEAD; git clean -qfd
    mkdir -p docs/specs docs/standards docs/reviews
}

echo "INV-1 — a new citation in a spec fails"
printf '\nAlso `src/new.cpp:42`.\n' >> docs/specs/a.md
run
check "exit 1" "$([[ $rc -eq 1 ]] && echo 0 || echo 1)"
check "names the file and the citation" \
      "$(grep -qF 'docs/specs/a.md' <<<"$out" && grep -qF 'src/new.cpp:42' <<<"$out" && echo 0 || echo 1)"
reset_tree

echo "INV-2 — an existing citation passes after it moves"
printf 'New first line.\n\nIntro.\n\nSee `src/old.cpp:10` for the loop.\n' > docs/specs/a.md
run
check "exit 0" "$([[ $rc -eq 0 ]] && echo 0 || echo 1)"
reset_tree

echo "INV-3 — a changed line number is new"
sed -i 's/old.cpp:10/old.cpp:11/' docs/specs/a.md
run
check "exit 1" "$([[ $rc -eq 1 ]] && echo 0 || echo 1)"
reset_tree

echo "INV-4 — a symbol citation passes"
printf '\nSee `src/new.cpp::runLoop()`.\n' >> docs/specs/a.md
run
check "exit 0" "$([[ $rc -eq 0 ]] && echo 0 || echo 1)"
reset_tree

echo "INV-5 — doc-examples and MIRROR regions pass"
cat >> docs/standards/b.md <<'EOF'
<!-- doc-examples: begin -->
A grammar row: `src/foo.cpp:12`.
<!-- doc-examples: end -->
<!-- MIRROR BEGIN ~/.claude/standards/b.md -->
Not `src/vault.py:39-49`.
<!-- MIRROR END -->
EOF
run
check "exit 0" "$([[ $rc -eq 0 ]] && echo 0 || echo 1)"
printf 'Outside: `src/bar.cpp:7`.\n' >> docs/standards/b.md
run
check "a citation after the regions still fails" "$([[ $rc -eq 1 ]] && echo 0 || echo 1)"
reset_tree

echo "INV-6 — other folders are not checked"
printf 'Row 1 — `src/x.cpp:5`\n' > docs/reviews/r.md
run
check "exit 0" "$([[ $rc -eq 0 ]] && echo 0 || echo 1)"
reset_tree

echo "INV-7 — a new spec is checked in full"
printf 'See `CMakeLists.txt:20`.\n' > docs/specs/c.md
run
check "exit 1" "$([[ $rc -eq 1 ]] && echo 0 || echo 1)"
check "names the new file" "$(grep -qF 'docs/specs/c.md' <<<"$out" && echo 0 || echo 1)"
reset_tree

if [[ $failures -gt 0 ]]; then
    echo "FAILED: $failures assertion(s)"
    exit 1
fi
echo "PASS"
exit 0
