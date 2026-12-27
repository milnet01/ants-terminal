#!/bin/bash
# The tools/roadmap-*.py scripts read a roadmap as roadmap_migrate does.
# See spec.md.

set -uo pipefail
export PYTHONDONTWRITEBYTECODE=1

TOOLS="$(cd "$(dirname "$0")/../../.." && pwd)/tools"
command -v python3 >/dev/null 2>&1 || { echo "SKIP: python3 not available"; exit 77; }
# openSUSE's base Python leaves sqlite3 out.
python3 -c 'import sqlite3' 2>/dev/null || { echo "SKIP: python3 has no sqlite3 module"; exit 77; }

failures=0
check() {
    if [[ "$2" != 0 ]]; then echo "  FAIL — $1"; failures=$((failures + 1)); fi
}

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

# INV-1 (ANTS-6063)
mkdir -p "$tmp/slugs/one"
printf '## İstanbul\n' > "$tmp/slugs/one/ROADMAP.md"
out=$(python3 "$TOOLS/roadmap-slug-oracle.py" "$tmp/slugs" 2>&1); rc=$?
check "INV-1 the oracle runs (got $rc)" "$([[ $rc == 0 ]]; echo $?)"
check "INV-1 U+0130 is kept as it is" "$(grep -q '"İstanbul"' <<<"$out"; echo $?)"

# INV-2, INV-3, INV-4 (ANTS-6064, ANTS-6065, ANTS-6068)
p="$tmp/proj"
mkdir -p "$p/docs/roadmap"
printf -- '- ✅ [AB-1] **One.**\n  Kind: fix. Source: x\n- ✅ [1A-2] **Two.**\n  Kind: doc.\n' > "$p/ROADMAP.md"
printf -- '- 📋 [AB-3] **Three.**\n  Kind: doc.\n' > "$p/docs/roadmap/0.7.md"
printf -- '- ✅ [AB-4] **Four.**\n  Kind: doc.\n' > "$p/docs/roadmap/P1.md"
printf -- '- 📋 [AB-5] **Example.**\n  Kind: doc.\n' > "$p/docs/roadmap/README.md"
python3 - "$tmp/store.sqlite" <<'EOF'
import sqlite3, sys
db = sqlite3.connect(sys.argv[1])
db.execute("CREATE TABLE project (project_id INTEGER, export_slug TEXT)")
db.execute("CREATE TABLE item (project_id INTEGER, id TEXT, kind TEXT)")
db.execute("INSERT INTO project VALUES (1, 'proj')")
db.executemany("INSERT INTO item VALUES (1, ?, 'chore')",
               [(i,) for i in ("AB-1", "1A-2", "AB-3", "AB-4", "AB-5")])
db.commit()
EOF
out=$(python3 "$TOOLS/roadmap-import-verify.py" "$p" --store "$tmp/store.sqlite" 2>&1); rc=$?
check "exit 1 (got $rc)" "$([[ $rc == 1 ]]; echo $?)"
check "INV-2 a Kind followed by another field is read" "$(grep -q "AB-1: declares 'fix'" <<<"$out"; echo $?)"
check "INV-3 a digit-initial prefix is read" "$(grep -q "1A-2: declares 'doc'" <<<"$out"; echo $?)"
check "INV-4 both archive names are read" "$(grep -q AB-3 <<<"$out" && grep -q AB-4 <<<"$out"; echo $?)"
check "INV-4 another file in docs/roadmap is not" "$(grep -q AB-5 <<<"$out" && echo 1 || echo 0)"
out=$(python3 "$TOOLS/roadmap-conformance.py" "$p" --verbose 2>&1)
check "control: conformance reads the archives" "$(grep -q '0\.7\.md' <<<"$out"; echo $?)"
check "INV-4 conformance skips another file" "$(grep -q 'README\.md' <<<"$out" && echo 1 || echo 0)"

# INV-5 (ANTS-6069)
store() { PYTHONPATH="$TOOLS" python3 -c 'import roadmap_paths as r; print(r.DEFAULT_STORE)'; }
out=$(XDG_DATA_HOME="$tmp/data" store)
check "INV-5 XDG_DATA_HOME moves the store" "$([[ $out == "$tmp/data/ants-terminal/roadmap.sqlite" ]]; echo $?)"
out=$(HOME="$tmp/home" XDG_DATA_HOME='' store)
check "INV-5 unset, it is under HOME" "$([[ $out == "$tmp/home/.local/share/ants-terminal/roadmap.sqlite" ]]; echo $?)"

[[ $failures == 0 ]] || { echo "FAILED: $failures assertion(s)"; exit 1; }
exit 0
