#!/usr/bin/env bash
# ANTS-3647 — does a staged spec or standard add a `path:line` citation?
#
#   tools/check-line-citations.sh    # exit 1 on a new citation; pre-commit runs it
#
# WHY. A line number is stale two commits later and nothing announces it
# (docs/standards/documentation.md § 1.7). Older specs still hold such
# citations; each moves to a symbol reference (`path::symbol`) when its spec
# is next edited. This check stops new ones landing in the meantime.
#
# A citation is new when the committed copy of the file does not already hold
# the same text, so an old one that merely moves to another line passes.
# Passages between doc-examples or MIRROR markers are skipped: the first are
# illustrations, the second are copied verbatim from ~/.claude.
#
# Bypass for one commit: git commit --no-verify.
set -uo pipefail

repo_root="$(git rev-parse --show-toplevel 2>/dev/null)" || {
    echo "check-line-citations: not a git checkout" >&2; exit 2; }
cd "$repo_root" || exit 2

# path.ext:N or path.ext:N-M
cite_re='[A-Za-z0-9_./-]*[A-Za-z0-9_-]\.(c|cc|cpp|cxx|h|hh|hpp|sh|bash|py|lua|cmake|txt|json|ya?ml|qml|js|ts|rs|go|md|toml|in):[0-9]+(-[0-9]+)?'

# Blank every line inside a doc-examples or MIRROR region, keeping line numbers.
strip_regions() {
    awk '
        /^[ ]*<!-- doc-examples: begin -->/ { ex = 1;  print ""; next }
        /^[ ]*<!-- doc-examples: end -->/   { ex = 0;  print ""; next }
        /^<!-- MIRROR BEGIN/                { mir = 1; print ""; next }
        /^<!-- MIRROR END/                  { mir = 0; print ""; next }
        { print ((ex || mir) ? "" : $0) }
    '
}

new_cites=()
checked=0
# name-status lines: "M<TAB>path", "A<TAB>path", "R100<TAB>old<TAB>new".
while IFS=$'\t' read -r status old new; do
    [ -n "$status" ] || continue
    case "$status" in R*|C*) path="$new" ;; *) path="$old" ;; esac
    checked=$((checked + 1))
    before="$(git show "HEAD:$old" 2>/dev/null | strip_regions |
              grep -oE "$cite_re" | sort -u)"
    while IFS=: read -r lineno cite; do
        [ -n "$cite" ] || continue
        grep -qxF -- "$cite" <<<"$before" ||
            new_cites+=("$path:$lineno: $cite")
    done < <(git show ":$path" | strip_regions | grep -noE "$cite_re")
done < <(git diff --cached --name-status -M --diff-filter=ACMR -- \
             'docs/specs/*.md' 'docs/standards/*.md')

if [ ${#new_cites[@]} -eq 0 ]; then
    echo "check-line-citations: $checked staged spec(s) or standard(s), no new line-number citation"
    exit 0
fi

echo "check-line-citations: new line-number citations:" >&2
printf '    %s\n' "${new_cites[@]}" >&2
cat >&2 <<'EOF'

A line number goes stale with the next edit to the file it points at. Cite
the symbol instead, as `src/file.cpp::functionName()`
(docs/standards/documentation.md § 1.7). A passage that only illustrates the
form goes between <!-- doc-examples: begin --> and <!-- doc-examples: end -->.
Bypass for one commit: git commit --no-verify.
EOF
exit 1
