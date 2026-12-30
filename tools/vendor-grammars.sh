#!/usr/bin/env bash
# ANTS-5734 — refresh the vendored tree-sitter runtime and grammars from the
# pins in third_party/tree-sitter-grammars/MANIFEST.json.
# Contract: docs/specs/ANTS-5734-trace-verb.md § 2.3.
#
# Usage: tools/vendor-grammars.sh [--pin] [name...]
#   name    "tree-sitter" for the runtime, or a grammar's lang id; default all.
#   --pin   record the tarball hash where the manifest's sha256 is empty.
#           Without it an empty or mismatched hash refuses.
#
# Each pinned commit's tarball is fetched into a fresh temporary directory,
# all of them at once, then each in turn has its sha256 checked and only the
# files the build needs copied. An entry with "asset" takes that file of its
# "tag"'s release instead, for a repository that commits no parser.c:
#   runtime  lib/src, lib/include, LICENSE  -> third_party/tree-sitter/
#   grammar  [subdir/]src/parser.c, src/scanner.c where present, any other
#            src/*.h, src/tree_sitter/*.h, LICENSE (or "license_file")
#            -> third_party/tree-sitter-grammars/<lang>/
#   extra    each "extra" path, from the tarball root to the same relative
#            path under third_party/tree-sitter-grammars/
#   keep_layout  true: the grammar's files and its "extra" keep their
#            repository paths under third_party/tree-sitter-grammars/<lang>/,
#            so a scanner's ../../common/scanner.h is its own repository's
#   patches  each "patches" file, applied with patch -p1 from
#            third_party/tree-sitter-grammars/ after the copy; one that does
#            not apply stops the script
# The build itself never fetches anything.

set -euo pipefail

root=$(cd "$(dirname "$0")/.." && pwd)
manifest="$root/third_party/tree-sitter-grammars/MANIFEST.json"
grammars_dir="$root/third_party/tree-sitter-grammars"
runtime_dir="$root/third_party/tree-sitter"

pin=0
names=()
for a in "$@"; do
    case "$a" in
        --pin) pin=1 ;;
        -h|--help) sed -n '2,/^$/p' "$0"; exit 0 ;;  # the header comment
        *) names+=("$a") ;;
    esac
done

for tool in curl jq sha256sum tar; do
    command -v "$tool" >/dev/null || { echo "vendor-grammars: $tool not found" >&2; exit 2; }
done

work=$(mktemp -d "${TMPDIR:-/tmp}/vendor-grammars.XXXXXX")
trap 'rm -rf "$work"' EXIT

wanted() {
    [ ${#names[@]} -eq 0 ] && return 0
    local n
    for n in "${names[@]}"; do [ "$n" = "$1" ] && return 0; done
    return 1
}

# download <jq path of the entry> <name>: fetches the entry's tarball into
# $work, and records curl's exit status beside it for fetch to read. Run in
# the background, every entry at once (ANTS-7326).
download() {
    local repo commit asset url rc=0
    repo=$(jq -r "$1.repo" "$manifest")
    commit=$(jq -r "$1.commit" "$manifest")
    asset=$(jq -r "$1.asset // empty" "$manifest")
    url="https://codeload.github.com/${repo#https://github.com/}/tar.gz/$commit"
    [ -z "$asset" ] || url="$repo/releases/download/$(jq -r "$1.tag" "$manifest")/$asset"
    curl -fsSL "$url" -o "$work/$2.tar.gz" || rc=$?
    echo "$rc" > "$work/$2.rc"
}

# fetch <jq path of the entry> <name>: prints the extracted tree's top directory.
# Under --pin, an entry with no sha256 gets the tarball's hash written into the
# manifest. It runs inside $(...), where set -e is off, so each step that can
# fail returns failure itself.
fetch() {
    local path=$1 name=$2 want got tarball dest tops
    want=$(jq -r "$path.sha256 // empty" "$manifest")   # a missing key is no hash, not "null"
    tarball="$work/$name.tar.gz"
    [ "$(cat "$work/$name.rc" 2>/dev/null)" = 0 ] \
        || { echo "vendor-grammars: $name download failed" >&2; return 1; }
    got=$(sha256sum "$tarball" | cut -d' ' -f1) && [ -n "$got" ] || return 1
    if [ -z "$want" ]; then
        if [ "$pin" -ne 1 ]; then
            echo "vendor-grammars: $name has no sha256; rerun with --pin" >&2
            return 1
        fi
        local tmp="$work/manifest.json"
        { jq "$path.sha256 = \"$got\"" "$manifest" > "$tmp" && cp "$tmp" "$manifest"; } \
            || { echo "vendor-grammars: $name sha256 not written to the manifest" >&2; return 1; }
        echo "vendor-grammars: $name pinned sha256 $got" >&2
    elif [ "$want" != "$got" ]; then
        echo "vendor-grammars: $name sha256 mismatch: manifest $want, fetched $got" >&2
        return 1
    fi
    dest="$work/$name"
    mkdir -p "$dest"
    tar -xzf "$tarball" -C "$dest" || return 1
    # A commit's tarball holds one directory; a release's own archive may not.
    tops=("$dest"/*)
    if [ ${#tops[@]} -eq 1 ] && [ -d "${tops[0]}" ]; then dest=${tops[0]}; fi
    printf '%s\n' "$dest"
}

count=$(jq '.grammars | length' "$manifest")
if wanted tree-sitter; then download '.runtime' tree-sitter & fi
for ((i = 0; i < count; i++)); do
    lang=$(jq -r ".grammars[$i].lang" "$manifest")
    if wanted "$lang"; then download ".grammars[$i]" "$lang" & fi
done
wait

if wanted tree-sitter; then
    src=$(fetch '.runtime' tree-sitter)
    if [ ! -d "$src/lib/src" ]; then
        echo "vendor-grammars: tree-sitter has no lib/src; $runtime_dir left as it was" >&2
        exit 1
    fi
    rm -rf "$runtime_dir"
    mkdir -p "$runtime_dir/lib"
    cp -R "$src/lib/src" "$src/lib/include" "$runtime_dir/lib/"
    cp "$src/LICENSE" "$runtime_dir/LICENSE"
    echo "vendor-grammars: tree-sitter -> third_party/tree-sitter"
fi

for ((i = 0; i < count; i++)); do
    lang=$(jq -r ".grammars[$i].lang" "$manifest")
    wanted "$lang" || continue
    src=$(fetch ".grammars[$i]" "$lang")
    sub=$(jq -r ".grammars[$i].subdir // \"\"" "$manifest")
    gsrc="$src${sub:+/$sub}/src"
    if [ ! -f "$gsrc/parser.c" ]; then
        echo "vendor-grammars: $lang has no committed src/parser.c" >&2
        exit 1
    fi
    home="$grammars_dir/$lang" dest="$grammars_dir/$lang" extra_dir="$grammars_dir"
    if [ "$(jq -r ".grammars[$i].keep_layout // false" "$manifest")" = true ]; then
        dest="$home${sub:+/$sub}" extra_dir="$home"
    fi
    rm -rf "$home"
    mkdir -p "$dest/src/tree_sitter"
    cp "$gsrc/parser.c" "$dest/src/"
    [ -f "$gsrc/scanner.c" ] && cp "$gsrc/scanner.c" "$dest/src/"
    # A scanner may include a header beside it (qmljs: typescript-scanner.h).
    for h in "$gsrc"/*.h; do [ -f "$h" ] && cp "$h" "$dest/src/"; done
    cp "$gsrc"/tree_sitter/*.h "$dest/src/tree_sitter/"
    lic=$(jq -r ".grammars[$i].license_file // \"LICENSE\"" "$manifest")
    cp "$src/$lic" "$home/LICENSE"
    while IFS= read -r extra; do
        [ -n "$extra" ] || continue
        mkdir -p "$extra_dir/$(dirname "$extra")"
        cp "$src/$extra" "$extra_dir/$extra"
    done < <(jq -r ".grammars[$i].extra // [] | .[]" "$manifest")
    # Local fixes upstream has not released: they must survive a refresh.
    while IFS= read -r p; do
        [ -n "$p" ] || continue
        patch -p1 --batch --forward --quiet -d "$grammars_dir" < "$grammars_dir/$p"
        echo "vendor-grammars: $lang patched with $p"
    done < <(jq -r ".grammars[$i].patches // [] | .[]" "$manifest")
    abi=$(sed -n 's/^#define LANGUAGE_VERSION \([0-9]*\).*/\1/p' "$dest/src/parser.c")
    echo "vendor-grammars: $lang -> third_party/tree-sitter-grammars/$lang (ABI $abi)"
done
