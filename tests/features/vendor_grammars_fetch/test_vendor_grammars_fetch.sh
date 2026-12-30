#!/bin/bash
# ANTS-6631 — tools/vendor-grammars.sh keeps the vendored runtime when its
# download fails. See spec.md.
#
# Runs a copy of the real script in a throwaway tree, with curl stubbed on
# PATH, so nothing is fetched and the repo's third_party/ is never touched.

set -uo pipefail

SCRIPT="$(cd "$(dirname "$0")/../../.." && pwd)/tools/vendor-grammars.sh"
for tool in jq sha256sum tar; do
    command -v "$tool" >/dev/null 2>&1 || { echo "SKIP: $tool not available"; exit 77; }
done

failures=0
check() {  # check <description> <condition-result>
    if [[ "$2" == "0" ]]; then
        :
    else
        echo "  FAIL — $1"
        failures=$((failures + 1))
    fi
}

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

# The stub curl copies STUB_TARBALL to its -o file, or fails as a 404 does
# when STUB_TARBALL is unset.
mkdir -p "$tmp/bin"
cat > "$tmp/bin/curl" <<'EOF'
#!/bin/bash
[[ -n "${STUB_URL_LOG:-}" ]] && echo "$*" >> "$STUB_URL_LOG"
# INV-5: with STUB_CURL_DIR set, each download takes half a second and
# records whether another was running at the same time.
if [[ -n "${STUB_CURL_DIR:-}" ]]; then
    touch "$STUB_CURL_DIR/run.$$"
    sleep 0.5
    (( $(find "$STUB_CURL_DIR" -name 'run.*' | wc -l) > 1 )) && touch "$STUB_CURL_DIR/overlap"
    rm -f "$STUB_CURL_DIR/run.$$"
fi
[[ -n "${STUB_TARBALL:-}" ]] || exit 22
while [[ $# -gt 0 ]]; do
    [[ "$1" == -o ]] && { cp "$STUB_TARBALL" "$2"; exit 0; }
    shift
done
exit 2
EOF
chmod +x "$tmp/bin/curl"

tree="$tmp/tree"
manifest="$tree/third_party/tree-sitter-grammars/MANIFEST.json"
setup() {  # a fresh tree: the script, an unpinned runtime entry, an old runtime
    rm -rf "$tree"
    mkdir -p "$tree/tools" "$tree/third_party/tree-sitter-grammars" \
             "$tree/third_party/tree-sitter"
    cp "$SCRIPT" "$tree/tools/"
    echo '{"runtime": {"repo": "https://github.com/x/tree-sitter", "commit": "abc",
           "sha256": ""}, "grammars": []}' > "$manifest"
    echo old > "$tree/third_party/tree-sitter/kept.txt"
}
run() {  # sets $out and $rc
    out=$(PATH="$tmp/bin:$PATH" TMPDIR="$tmp" \
          bash "$tree/tools/vendor-grammars.sh" --pin tree-sitter 2>&1)
    rc=$?
}

echo "a failed download under --pin leaves the vendored runtime alone"
setup
run
check "exit non-zero (got $rc)" "$([[ $rc -ne 0 ]] && echo 0 || echo 1)"
check "the old runtime is still there" \
      "$([[ -f "$tree/third_party/tree-sitter/kept.txt" ]] && echo 0 || echo 1)"
check "nothing was added to the runtime" \
      "$([[ ! -e "$tree/third_party/tree-sitter/lib" ]] && echo 0 || echo 1)"
check "no hash was pinned" \
      "$([[ "$(jq -r .runtime.sha256 "$manifest")" == "" ]] && echo 0 || echo 1)"

echo "control: a good download replaces the runtime and pins its hash"
mkdir -p "$tmp/src/ts-abc/lib/src" "$tmp/src/ts-abc/lib/include"
echo new > "$tmp/src/ts-abc/lib/src/lib.c"
echo lic > "$tmp/src/ts-abc/LICENSE"
tar -czf "$tmp/ts.tar.gz" -C "$tmp/src" ts-abc
setup
STUB_TARBALL="$tmp/ts.tar.gz" run
check "exit 0 (got $rc)" "$([[ $rc -eq 0 ]] && echo 0 || echo 1)"
check "the new runtime is in place" \
      "$([[ -f "$tree/third_party/tree-sitter/lib/src/lib.c" ]] && echo 0 || echo 1)"
check "the old runtime is gone" \
      "$([[ ! -e "$tree/third_party/tree-sitter/kept.txt" ]] && echo 0 || echo 1)"
check "the tarball's hash is pinned" \
      "$([[ "$(jq -r .runtime.sha256 "$manifest")" == "$(sha256sum "$tmp/ts.tar.gz" | cut -d' ' -f1)" ]] \
         && echo 0 || echo 1)"

echo "a failed manifest rewrite under --pin stops the fetch (ANTS-6987)"
# The stub jq fails only the rewrite that pins a hash; every read is real.
real_jq=$(command -v jq)
cat > "$tmp/bin/jq" <<EOF
#!/bin/bash
[[ "\$*" == *".sha256 = "* ]] && exit 5
exec "$real_jq" "\$@"
EOF
chmod +x "$tmp/bin/jq"
setup
STUB_TARBALL="$tmp/ts.tar.gz" run
rm -f "$tmp/bin/jq"
check "exit non-zero (got $rc)" "$([[ $rc -ne 0 ]] && echo 0 || echo 1)"
check "the old runtime is still there" \
      "$([[ -f "$tree/third_party/tree-sitter/kept.txt" ]] && echo 0 || echo 1)"
check "nothing was added to the runtime" \
      "$([[ ! -e "$tree/third_party/tree-sitter/lib" ]] && echo 0 || echo 1)"
check "the failure is named" \
      "$(grep -q 'not written to the manifest' <<<"$out" && echo 0 || echo 1)"

echo "an entry with no sha256 key asks for --pin (ANTS-7051)"
setup
jq 'del(.runtime.sha256)' "$manifest" > "$tmp/m.json" && cp "$tmp/m.json" "$manifest"
out=$(PATH="$tmp/bin:$PATH" TMPDIR="$tmp" STUB_TARBALL="$tmp/ts.tar.gz" \
      bash "$tree/tools/vendor-grammars.sh" tree-sitter 2>&1)
rc=$?
check "exit non-zero (got $rc)" "$([[ $rc -ne 0 ]] && echo 0 || echo 1)"
check "it says the entry has no sha256" \
      "$(grep -q 'has no sha256; rerun with --pin' <<<"$out" && echo 0 || echo 1)"
check "the old runtime is still there" \
      "$([[ -f "$tree/third_party/tree-sitter/kept.txt" ]] && echo 0 || echo 1)"
check "nothing was added to the runtime" \
      "$([[ ! -e "$tree/third_party/tree-sitter/lib" ]] && echo 0 || echo 1)"

echo "the runtime and a grammar download at the same time (ANTS-7326)"
mkdir -p "$tmp/src/ts-abc/src/tree_sitter"
echo 'int x;' > "$tmp/src/ts-abc/src/parser.c"
echo '/* h */' > "$tmp/src/ts-abc/src/tree_sitter/parser.h"
tar -czf "$tmp/both.tar.gz" -C "$tmp/src" ts-abc
setup
jq '.grammars = [{"lang": "g", "repo": "https://github.com/x/g", "commit": "def", "sha256": ""}]' \
    "$manifest" > "$tmp/m.json" && cp "$tmp/m.json" "$manifest"
mkdir -p "$tmp/curl-runs"
out=$(PATH="$tmp/bin:$PATH" TMPDIR="$tmp" STUB_TARBALL="$tmp/both.tar.gz" \
      STUB_CURL_DIR="$tmp/curl-runs" bash "$tree/tools/vendor-grammars.sh" --pin 2>&1)
rc=$?
check "exit 0 (got $rc)" "$([[ $rc -eq 0 ]] && echo 0 || echo 1)"
check "the two downloads overlapped" \
      "$([[ -e "$tmp/curl-runs/overlap" ]] && echo 0 || echo 1)"
check "the grammar was copied" \
      "$([[ -f "$tree/third_party/tree-sitter-grammars/g/src/parser.c" ]] && echo 0 || echo 1)"
check "both hashes are pinned" \
      "$([[ -n "$(jq -r .runtime.sha256 "$manifest")" && -n "$(jq -r '.grammars[0].sha256' "$manifest")" ]] \
         && echo 0 || echo 1)"

echo "keep_layout keeps a grammar's shared header inside its own folder (ANTS-5751)"
mkdir -p "$tmp/src/ts-abc/sub/src/tree_sitter" "$tmp/src/ts-abc/common"
echo 'int y;' > "$tmp/src/ts-abc/sub/src/parser.c"
echo '#include "../../common/scanner.h"' > "$tmp/src/ts-abc/sub/src/scanner.c"
echo '/* h */' > "$tmp/src/ts-abc/sub/src/tree_sitter/parser.h"
echo '/* its own */' > "$tmp/src/ts-abc/common/scanner.h"
tar -czf "$tmp/kept.tar.gz" -C "$tmp/src" ts-abc
setup
jq '.grammars = [{"lang": "k", "repo": "https://github.com/x/k", "commit": "def", "sha256": "",
                  "subdir": "sub", "extra": ["common/scanner.h"], "keep_layout": true}]' \
    "$manifest" > "$tmp/m.json" && cp "$tmp/m.json" "$manifest"
g="$tree/third_party/tree-sitter-grammars"
mkdir -p "$g/common" && echo '/* another grammar */' > "$g/common/scanner.h"
out=$(PATH="$tmp/bin:$PATH" TMPDIR="$tmp" STUB_TARBALL="$tmp/kept.tar.gz" \
      bash "$tree/tools/vendor-grammars.sh" --pin k 2>&1)
rc=$?
check "exit 0 (got $rc)" "$([[ $rc -eq 0 ]] && echo 0 || echo 1)"
check "the grammar sits at its repository path" \
      "$([[ -f "$g/k/sub/src/parser.c" && -f "$g/k/LICENSE" ]] && echo 0 || echo 1)"
check "the header its scanner includes is its own" \
      "$(grep -qs 'its own' "$g/k/sub/src/../../common/scanner.h" && echo 0 || echo 1)"
check "the shared header beside the grammars is untouched" \
      "$(grep -q 'another grammar' "$g/common/scanner.h" && echo 0 || echo 1)"

echo "an asset entry takes its release's own archive (ANTS-5794)"
# The archive has no top directory, as tree-sitter-perl's has none.
tar -czf "$tmp/asset.tar.gz" -C "$tmp/src/ts-abc" LICENSE src
setup
jq '.grammars = [{"lang": "a", "repo": "https://github.com/x/a", "tag": "v1.2", "commit": "def",
                  "sha256": "", "asset": "a-src.tar.gz"}]' \
    "$manifest" > "$tmp/m.json" && cp "$tmp/m.json" "$manifest"
out=$(PATH="$tmp/bin:$PATH" TMPDIR="$tmp" STUB_TARBALL="$tmp/asset.tar.gz" STUB_URL_LOG="$tmp/urls" \
      bash "$tree/tools/vendor-grammars.sh" --pin a 2>&1)
rc=$?
check "exit 0 (got $rc)" "$([[ $rc -eq 0 ]] && echo 0 || echo 1)"
check "it asked the release for the file" \
      "$(grep -qs 'https://github.com/x/a/releases/download/v1.2/a-src.tar.gz' "$tmp/urls" && echo 0 || echo 1)"
check "the grammar was copied" \
      "$([[ -f "$g/a/src/parser.c" && -f "$g/a/LICENSE" ]] && echo 0 || echo 1)"

if [[ $failures -gt 0 ]]; then
    echo "FAILED: $failures assertion(s)"
    echo "$out"
    exit 1
fi
exit 0
