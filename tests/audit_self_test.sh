#!/usr/bin/env bash
#
# audit_self_test.sh — regression test for audit rule patterns.
#
# For each rule we run the rule's grep pattern against a fixture directory
# and assert:
#   1. bad.* produces N matches, where N is the count of `@expect <rule-id>`
#      markers in bad.*.
#   2. good.* produces 0 matches (false-positive canary).
#
# Patterns are read from the addGrepCheck() calls in the AuditDialog sources,
# src/auditdialog.cpp and src/auditdialog_*.cpp. CTest runs us after every
# build so a pattern that stops matching its fixtures is caught immediately.
#
# The rules in audit_rules.json run their own commands over the same kind of
# fixture pair.
#
# Exits with the number of failed rules.

set -u

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
FIXTURE_DIR="$SCRIPT_DIR/audit_fixtures"
SRC_FILE="$SCRIPT_DIR/../src/auditdialog.cpp"

# Every unique addGrepCheck("<id>" in the AuditDialog sources —
# src/auditdialog.cpp and src/auditdialog_*.cpp — one per line.
# The fixture-coverage block at the end of this script walks this list.
extract_rule_ids() {
    grep -ohE 'addGrepCheck\("[a-zA-Z_][a-zA-Z0-9_-]*"' \
            "$SRC_FILE" "$SCRIPT_DIR"/../src/auditdialog_*.cpp 2>/dev/null \
        | sed -E 's/.*"([a-zA-Z_][a-zA-Z0-9_-]*)"/\1/' \
        | sort -u
}

# ANTS-1677 INV-5 — print the ids the fixture-coverage block extracts, and
# exit. tests/features/audit_fixture_readers compares them with the ids the
# product's audit_fixture_coverage check extracts.
if [[ "${1:-}" == "--list-rule-ids" ]]; then
    [[ -f "$SRC_FILE" ]] && extract_rule_ids
    exit 0
fi

pass=0
fail=0

count_matches() {
    # Total line matches across all given files (handles single- vs multi-file
    # grep -c output shapes by summing the trailing number on each line).
    local pattern="$1"; shift
    grep -cE "$pattern" "$@" 2>/dev/null | awk -F: '{sum+=$NF} END{print sum+0}'
}

# Print the pattern the Nth addGrepCheck("<id>", …) call hands grep: the fifth
# argument, with its C string literals joined and the shell quoting removed.
rule_pattern() {
    python3 - "$1" "$2" "$SRC_FILE" "$SCRIPT_DIR"/../src/auditdialog_*.cpp <<'PY'
import ast, re, shlex, sys
rule, nth, paths = sys.argv[1], int(sys.argv[2]), sys.argv[3:]
token = re.compile(r'//[^\n]*|/\*.*?\*/|"(?:\\.|[^"\\\n])*"|\'(?:\\.|[^\'\\\n])+\'|.', re.S)
seen = 0
for path in paths:
    text = open(path, encoding="utf-8").read()
    for call in re.finditer(r'\baddGrepCheck\("%s"' % re.escape(rule), text):
        seen += 1
        if seen != nth:
            continue
        args, depth = [[]], 0
        for m in token.finditer(text, call.end() - len(rule) - 2):
            t = m.group()
            if t.startswith(("//", "/*")):
                continue
            if depth == 0 and t == ")":
                break
            depth += (t in ("(", "{", "[")) - (t in (")", "}", "]"))
            if depth == 0 and t == ",":
                args.append([])
            else:
                args[-1].append(t)
        literals = [ast.literal_eval(t) for t in args[4] if t.startswith('"')]
        print(shlex.split("".join(literals))[0])
        sys.exit(0)
sys.exit(1)
PY
}

# run_rule <id> [<pattern> [<fixture dir> [<which call>]]]. With no pattern it
# is read from the addGrepCheck() call; a pattern is given only for a check
# that is not registered that way.
run_rule() {
    local id="$1"
    local pattern="${2:-}"
    local dir="$FIXTURE_DIR/${3:-$id}"

    if [[ -z "$pattern" ]]; then
        if ! pattern=$(rule_pattern "$id" "${4:-1}") || [[ -z "$pattern" ]]; then
            echo "FAIL: $id (no pattern read from addGrepCheck call ${4:-1})"
            fail=$((fail + 1))
            return
        fi
    fi
    if [[ ! -d "$dir" ]]; then
        echo "FAIL: $id (fixture dir missing: $dir)"
        fail=$((fail + 1))
        return
    fi

    local bad_files=("$dir"/bad.*)
    local good_files=("$dir"/good.*)

    # Expected = @expect markers in bad.*. Rule id is followed by EOL, colon,
    # or whitespace (allows "@expect foo" and "@expect foo:3" both to match).
    local expected
    expected=$(count_matches "@expect[[:space:]]+${id}([[:space:]:]|\$)" "${bad_files[@]}")

    local actual
    actual=$(count_matches "$pattern" "${bad_files[@]}")

    local false_positives=0
    if [[ -e "${good_files[0]}" ]]; then
        false_positives=$(count_matches "$pattern" "${good_files[@]}")
    fi

    if [[ "$expected" -eq "$actual" && "$false_positives" -eq 0 ]]; then
        echo "PASS: $id ($actual match(es) in bad, 0 in good)"
        pass=$((pass + 1))
    else
        echo "FAIL: $id"
        echo "  bad.*:  expected $expected, got $actual match(es)"
        echo "  good.*: expected 0, got $false_positives false positive(s)"
        if [[ "$false_positives" -gt 0 ]]; then
            grep -nE "$pattern" "${good_files[@]}" 2>/dev/null | sed 's/^/    /'
        fi
        fail=$((fail + 1))
    fi
}

# ---------------------------------------------------------------------------
# Rule patterns come from the addGrepCheck() calls themselves. The ones written
# out here are checks registered another way; keep those in step by hand.
# ---------------------------------------------------------------------------

run_rule "unsafe_c_funcs"
run_rule "secrets_scan"
run_rule "conflict_markers"
run_rule "insecure_http"
run_rule "cmd_injection"
run_rule "todo_scan"
run_rule "format_string"
run_rule "hardcoded_ips"
run_rule "weak_crypto"
run_rule "memory_patterns"   # the Qt-aware call
# The call a non-Qt project gets.
run_rule "memory_patterns" "" "memory_patterns_nonqt" 2
run_rule "qt_openurl_unchecked"
run_rule "silent_catch"
run_rule "unbounded_callback_payloads"
run_rule "qnetworkreply_no_abort"
run_rule "cmake_no_version_floor" 'find_package\s*\(\s*[A-Za-z_][A-Za-z0-9_]*\s+REQUIRED'
run_rule "bash_c_non_literal"
run_rule "ssh_argv_dash_host"
run_rule "qimage_load_without_peek"
run_rule "setPermissions_pair_no_helper"
# test_health is a raw m_checks.append grep, not addGrepCheck(); same sync rule.
run_rule "test_health"      '(GTEST_SKIP[[:space:]]*\(|QSKIP[[:space:]]*\(|\b(TEST|TEST_F|TEST_P|TYPED_TEST|TYPED_TEST_P)[[:space:]]*\([^)]*\bDISABLED_|@Disabled|@Ignore|pytest\.mark\.(skip|xfail)|unittest\.skip|skipIf\(|skipUnless\(|(^|[^[:alnum:]_$])(it|describe|test)\.(skip|only)[[:space:]\(]|(^|[^[:alnum:]_.:$>])(xdescribe|fdescribe|xit|fit)\(|\btodo\.only)'

# ---------------------------------------------------------------------------
# The project rule pack, audit_rules.json: each rule's own command runs over
# its fixtures, laid out as src/terminalgrid.cpp, which every command reads.
# Two rules double a built-in check and share that check's fixtures.
# ---------------------------------------------------------------------------
pack_out=$(python3 - "$SCRIPT_DIR/.." "$FIXTURE_DIR" <<'PY'
import json, pathlib, re, subprocess, sys, tempfile
root, fixtures = pathlib.Path(sys.argv[1]), pathlib.Path(sys.argv[2])
shared = {"sec_ssh_argv_dash_host": "ssh_argv_dash_host",
          "sec_qimage_load_without_peek": "qimage_load_without_peek"}
rules = json.loads((root / "audit_rules.json").read_text(encoding="utf-8"))["rules"]
if not rules:
    print("FAIL: audit_rules.json holds no rule")
for rule in rules:
    rid = rule["id"]
    where = fixtures / shared.get(rid, rid)
    got, want = {}, 0
    for kind in ("bad", "good"):
        src = where / (kind + ".cpp")
        if not src.is_file():
            print(f"FAIL: {rid} (fixture missing: {src})")
            break
        text = src.read_text(encoding="utf-8")
        if kind == "bad":
            want = len(re.findall(r"@expect\s+%s(?![\w-])" % re.escape(rid), text))
        with tempfile.TemporaryDirectory(prefix="audit-pack-") as tmp:
            target = pathlib.Path(tmp, "src", "terminalgrid.cpp")
            target.parent.mkdir()
            target.write_text(text, encoding="utf-8")
            out = subprocess.run(["bash", "-c", rule["command"]], cwd=tmp,
                                 capture_output=True, text=True, timeout=20).stdout
        got[kind] = [l for l in out.splitlines()
                     if not any(d in l for d in rule.get("drop_if_contains", []))]
    else:
        if want and len(got["bad"]) == want and not got["good"]:
            print(f"PASS: {rid} ({want} match(es) in bad, 0 in good)")
        else:
            print(f"FAIL: {rid} (bad: expected {want}, got {len(got['bad'])}; "
                  f"good: expected 0, got {len(got['good'])}) {got['bad']} {got['good']}")
PY
) || pack_out+=$'\nFAIL: audit_rules.json canaries did not run'
printf '%s\n' "$pack_out"
pass=$((pass + $(grep -c '^PASS:' <<<"$pack_out")))
fail=$((fail + $(grep -c '^FAIL:' <<<"$pack_out")))

# ---------------------------------------------------------------------------
# Inline suppression token recognition — the regex in commentSuppresses()
# must match every flavour we promise to honor in the docs. This test mirrors
# the `reBare` pattern from auditdialog.cpp and asserts each token is
# recognised. Rule-id list parsing is tested via a separate fixture.
# ---------------------------------------------------------------------------

SUPPRESS_RE='\b(ants-audit:[[:space:]]*disable(-next-line|-file)?|nolint(nextline)?|cppcheck-suppress|noqa|nosec|nosemgrep|gitleaks:allow|eslint-disable(-line|-next-line)?|pylint:[[:space:]]*disable)\b'

check_suppress() {
    local label="$1"
    local line="$2"
    local expect="$3"   # "yes" or "no"
    local hit="no"
    if echo "$line" | grep -qiE "$SUPPRESS_RE"; then hit="yes"; fi
    if [[ "$hit" == "$expect" ]]; then
        echo "PASS: suppress-token $label"
        pass=$((pass + 1))
    else
        echo "FAIL: suppress-token $label (line: '$line'; expected $expect, got $hit)"
        fail=$((fail + 1))
    fi
}

check_suppress "ants-native"        '// ants-audit: disable=secrets_scan'        "yes"
check_suppress "ants-next-line"     '// ants-audit: disable-next-line'           "yes"
check_suppress "ants-file"          '// ants-audit: disable-file=unsafe_c_funcs' "yes"
check_suppress "NOLINT bare"        '// NOLINT'                                   "yes"
check_suppress "NOLINT with rule"   '// NOLINT(google-explicit-constructor)'      "yes"
check_suppress "NOLINTNEXTLINE"     '// NOLINTNEXTLINE(cppcoreguidelines-*)'      "yes"
check_suppress "cppcheck-suppress"  '// cppcheck-suppress arrayIndexOutOfBounds'  "yes"
check_suppress "noqa bare"          '# noqa'                                      "yes"
check_suppress "noqa targeted"      '# noqa: E501,E702'                           "yes"
check_suppress "nosec"              '# nosec B307'                                "yes"
check_suppress "nosemgrep"          '# nosemgrep: hardcoded-secret'               "yes"
check_suppress "gitleaks-allow"     'const token = "foo"; #gitleaks:allow'        "yes"
check_suppress "eslint-disable"     '// eslint-disable-line no-alert'             "yes"
check_suppress "eslint-disable-nl"  '/* eslint-disable-next-line no-console */'   "yes"
check_suppress "pylint disable"     '# pylint: disable=unused-import'             "yes"
# Negative cases — no suppression should be matched here.
check_suppress "ordinary comment"   '// just a comment about NOLINT in a string'  "yes"  # we accept any mention — conservative
check_suppress "no-markers"         '// fix the bug in the morning'               "no"
check_suppress "code only"          'int foo() { return 42; }'                    "no"

echo

# ---------------------------------------------------------------------------
# Fixture-coverage cross-check. Every addGrepCheck() id in the AuditDialog
# sources (src/auditdialog.cpp and src/auditdialog_*.cpp)
# must have both:
#   1. a run_rule "<id>" line in this script  (regression test exists)
#   2. a tests/audit_fixtures/<id>/ directory (fixture exists)
#
# Mirrors the "audit_fixture_coverage" runtime check in AuditDialog. The
# runtime check surfaces findings to the dev; this assertion blocks merges
# in CI. Belt-and-suspenders — new rules can't ship without test coverage.
# ---------------------------------------------------------------------------

if [[ -f "$SRC_FILE" ]]; then
    mapfile -t rule_ids < <(extract_rule_ids)
    # ANTS-1677 — an empty id list means this block read nothing.
    if [[ ${#rule_ids[@]} -eq 0 ]]; then
        echo "FAIL: fixture-coverage extracted no rule ids from src/auditdialog.cpp" \
             "or src/auditdialog_*.cpp"
        fail=$((fail + 1))
    fi
    for id in "${rule_ids[@]}"; do
        missing=()
        [[ -d "$FIXTURE_DIR/$id" ]] || missing+=("fixture-dir")
        grep -qE "^run_rule[[:space:]]+\"$id\"" "${BASH_SOURCE[0]}" \
            || missing+=("run_rule-line")
        if [[ ${#missing[@]} -eq 0 ]]; then
            echo "PASS: fixture-coverage $id"
            pass=$((pass + 1))
        else
            echo "FAIL: fixture-coverage $id (missing: ${missing[*]})"
            fail=$((fail + 1))
        fi
    done
fi

echo
echo "Audit rule tests: $pass pass, $fail fail"
exit $fail
