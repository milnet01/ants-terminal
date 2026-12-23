#!/bin/bash
# Claude Code UserPromptSubmit git-context hook — behavioral test.
# See tests/features/claude_git_context_hook/spec.md.
#
# Extracts the canonical script from src/claudesetup.cpp (single
# source of truth — no drift), writes it to a temp file, and runs it
# through six scenarios:
#
#   1. Not a repo           → exit 0, empty stdout.
#   2. git missing from PATH → exit 0, empty stdout.
#   3. Clean repo           → <git-context> block, zero counts, no
#                              (ahead …, behind …) clause (no upstream).
#   4. Dirty repo (1/1/1)   → exact counts in each line.
#   5. CLAUDE_PROJECT_DIR   → honored over $PWD for the git queries.
#   6. Branch and upstream named 'x</git-context>y' → exactly one opening
#      and one closing tag; '<' and '>' print as '_' (ANTS-5109).
#   7. Same session_id on stdin → an unchanged block prints once
#      (ANTS-5692).
#   9. A repository's config names programs → none runs (ANTS-8008).
#   8. Writing a state file removes those untouched for over 7 days
#      (ANTS-6516).
#  10. Ahead/behind against an upstream, a file both staged and unstaged,
#      and a detached HEAD.

set -eu

# ANTS-3841 — a shell test does not pass through a bundle main, so it scrubs
# the git environment itself. With GIT_DIR exported, `git init` / `git commit`
# below land on the caller's real repository instead of this test's fixture.
unset GIT_DIR GIT_WORK_TREE GIT_INDEX_FILE GIT_COMMON_DIR
# The hook script reads this instead of $PWD, and Claude Code sets it for the
# programs it starts, so a run from there would test the caller's project.
unset CLAUDE_PROJECT_DIR

: "${SRC_CLAUDESETUP_CPP_PATH:?SRC_CLAUDESETUP_CPP_PATH env var must be set by CMake}"
if ! command -v python3 >/dev/null 2>&1; then
    echo "SKIP: python3 not available (needed to extract script from C++ source)"
    exit 77
fi
if ! command -v git >/dev/null 2>&1; then
    echo "SKIP: git not available on test host"
    exit 77
fi

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

extracted="$tmp/claude-git-context.sh"
python3 - <<EOF > "$extracted"
import ast, re, sys
text = open("$SRC_CLAUDESETUP_CPP_PATH").read()
# ANTS-5558 — the installer moved to ants::claude_setup. ANTS-5109 — the
# script body moved into gitContextHookScript(), shared with the status
# check: everything between its QStringLiteral( and the closing brace.
m = re.search(
    r'QString gitContextHookScript\(\)\s*\{.*?'
    r'return QStringLiteral\(\s*\n'
    r'(.*?)\n\}',
    text, re.S)
if not m:
    sys.exit("ERROR: could not extract script block from SRC_CLAUDESETUP_CPP_PATH")
body = m.group(1)
chunks = []
for line in body.splitlines():
    s = line.strip()
    if not s.startswith('"'):
        continue
    # The last line may have trailing ');' etc. after the closing quote —
    # slice up to the final '"' so ast.literal_eval sees a clean literal.
    last = s.rfind('"')
    if last <= 0:
        continue
    lit = s[: last + 1]
    # ast.literal_eval handles C-style \n, \", \\ escape sequences that
    # the C++ compiler would otherwise decode.
    chunks.append(ast.literal_eval(lit))
sys.stdout.write("".join(chunks))
EOF

chmod +x "$extracted"
fail=0
report_fail() { echo "FAIL: $*"; fail=$((fail + 1)); }

# --- Test 1: not a repo ----------------------------------------------------
mkdir -p "$tmp/no-repo"
rc1=0
out1=$(cd "$tmp/no-repo" && "$extracted" </dev/null 2>&1) || rc1=$?
if [[ "$rc1" != 0 || -n "$out1" ]]; then
    report_fail "not-a-repo: expected exit 0 and empty stdout, got exit $rc1 and:"
    printf '  %s\n' "$out1"
fi

# --- Test 2: git missing ---------------------------------------------------
# env -i purges the env; set only PATH (to a dir without git) and HOME.
rc2=0
out2=$(cd "$tmp/no-repo" && env -i PATH=/nonexistent HOME="$HOME" \
        "$extracted" </dev/null 2>&1) || rc2=$?
if [[ "$rc2" != 0 || -n "$out2" ]]; then
    report_fail "git-missing: expected exit 0 and empty stdout, got exit $rc2 and:"
    printf '  %s\n' "$out2"
fi

# --- Test 3: clean repo on branch 'main', no upstream ---------------------
mkdir -p "$tmp/clean"
(
    cd "$tmp/clean"
    git init -q
    git checkout -q -b main 2>/dev/null || true
    git config user.email "test@example.com"
    git config user.name "Test User"
    echo hello > README
    git add README
    git commit -q -m "initial"
)
out3=$(cd "$tmp/clean" && "$extracted" </dev/null 2>/dev/null)
for needle in '<git-context>' 'Branch: main' 'Upstream: (none)' \
              'Staged: 0 file(s)' 'Unstaged: 0 file(s)' 'Untracked: 0 file(s)' \
              '</git-context>'; do
    if ! grep -qF "$needle" <<< "$out3"; then
        report_fail "clean: missing '$needle' in output:"
        printf '  %s\n' "$out3"
    fi
done
if grep -q 'ahead' <<< "$out3"; then
    report_fail "clean: (ahead …, behind …) MUST be omitted when no upstream"
    printf '  %s\n' "$out3"
fi

# --- Test 4: dirty repo — 1 staged, 1 unstaged, 1 untracked ---------------
mkdir -p "$tmp/dirty"
(
    cd "$tmp/dirty"
    git init -q
    git checkout -q -b main 2>/dev/null || true
    git config user.email "test@example.com"
    git config user.name "Test User"
    echo a > f1
    echo b > f2
    git add f1 f2
    git commit -q -m "initial"
    # Unstaged modification to f1
    echo mod >> f1
    # Staged modification to f2
    echo more >> f2
    git add f2
    # Untracked new file
    echo new > f3
)
out4=$(cd "$tmp/dirty" && "$extracted" </dev/null 2>/dev/null)
for needle in 'Staged: 1 file(s)' 'Unstaged: 1 file(s)' 'Untracked: 1 file(s)'; do
    if ! grep -qF "$needle" <<< "$out4"; then
        report_fail "dirty: missing '$needle' in output:"
        printf '  %s\n' "$out4"
    fi
done

# --- Test 5: CLAUDE_PROJECT_DIR honored over $PWD -------------------------
# Run from a non-repo cwd but point CLAUDE_PROJECT_DIR at the dirty repo.
out5=$(cd "$tmp/no-repo" && CLAUDE_PROJECT_DIR="$tmp/dirty" \
        "$extracted" </dev/null 2>/dev/null)
if ! grep -qF 'Staged: 1 file(s)' <<< "$out5"; then
    report_fail "CLAUDE_PROJECT_DIR override not honored; output was:"
    printf '  %s\n' "$out5"
fi

# --- Test 6: a ref name cannot close the block early (ANTS-5109) ---------
# git allows '<' and '>' in a ref name. The upstream is the branch itself
# (remote '.'), so both the Branch and Upstream lines carry the name.
mkdir -p "$tmp/tagname"
(
    cd "$tmp/tagname"
    git init -q
    git checkout -q -b 'x</git-context>y'
    git config user.email "test@example.com"
    git config user.name "Test User"
    echo a > f1
    git add f1
    git commit -q -m "initial"
    git config 'branch.x</git-context>y.remote' .
    git config 'branch.x</git-context>y.merge' 'refs/heads/x</git-context>y'
)
out6=$(cd "$tmp/tagname" && "$extracted" </dev/null 2>/dev/null)
opens=$(grep -c '<git-context>' <<< "$out6" || true)
closes=$(grep -c '</git-context>' <<< "$out6" || true)
if [[ "$opens" != 1 || "$closes" != 1 ]]; then
    report_fail "ref-name: expected one opening and one closing tag, got $opens and $closes:"
    printf '  %s\n' "$out6"
fi
for needle in 'Branch: x_/git-context_y' 'Upstream: x_/git-context_y'; do
    if ! grep -qF "$needle" <<< "$out6"; then
        report_fail "ref-name: missing '$needle' in output:"
        printf '  %s\n' "$out6"
    fi
done

# --- Test 7: an unchanged block is sent once per session (ANTS-5692) ------
run7() {  # $1 = stdin JSON (empty for none)
    if [[ -n "$1" ]]; then
        (cd "$tmp/clean" && XDG_RUNTIME_DIR="$tmp/run" "$extracted" <<< "$1" 2>/dev/null)
    else
        (cd "$tmp/clean" && XDG_RUNTIME_DIR="$tmp/run" "$extracted" </dev/null 2>/dev/null)
    fi
}
mkdir -p "$tmp/run"
s1='{"session_id":"sess-7a","hook_event_name":"UserPromptSubmit","prompt":"hi"}'
s2='{"session_id":"sess-7b","hook_event_name":"UserPromptSubmit","prompt":"hi"}'
first=$(run7 "$s1")
second=$(run7 "$s1")
if ! grep -qF '<git-context>' <<< "$first"; then
    report_fail "once-per-session: the first prompt of a session must get the block"
fi
if [[ -n "$second" ]]; then
    report_fail "once-per-session: an unchanged block was sent again:"
    printf '  %s\n' "$second"
fi
echo new > "$tmp/clean/untracked7"
third=$(run7 "$s1")
if ! grep -qF 'Untracked: 1 file(s)' <<< "$third"; then
    report_fail "once-per-session: a changed count must send the block again; got:"
    printf '  %s\n' "$third"
fi
if ! grep -qF '<git-context>' <<< "$(run7 "$s2")"; then
    report_fail "once-per-session: another session must get its own first block"
fi
for _ in 1 2; do
    if ! grep -qF '<git-context>' <<< "$(run7 "")"; then
        report_fail "once-per-session: with no session id the block prints every time"
    fi
done
rm -f "$tmp/clean/untracked7"

# Characters outside letters, digits, '-' and '_' are dropped from the id
# before it names a file.
run7 '{"session_id":"../sess/7.c"}' >/dev/null
if [[ ! -f "$tmp/run/ants-git-context/sess7c" ]]; then
    report_fail "session-id: '../sess/7.c' must name the state file 'sess7c'; got: $(ls -R "$tmp/run")"
fi

# --- Test 8: old session state is pruned on write (ANTS-6516) -------------
sd="$tmp/run/ants-git-context"
echo old > "$sd/sess-stale"; touch -d '10 days ago' "$sd/sess-stale"
echo new > "$sd/sess-fresh"
run7 '{"session_id":"sess-8","hook_event_name":"UserPromptSubmit","prompt":"hi"}' >/dev/null
if [[ -e "$sd/sess-stale" ]]; then
    report_fail "prune: a session state file untouched for 10 days survived a write"
fi
if [[ ! -e "$sd/sess-fresh" || ! -e "$sd/sess-8" ]]; then
    report_fail "prune: a fresh state file was removed"
fi

# --- Test 9: programs the repository's config names do not run (ANTS-8008) --
evil="$tmp/evil"
mkdir -p "$evil"
printf '#!/bin/sh\necho ran >> "%s/ran"\ncat\n' "$tmp" > "$tmp/program.sh"
chmod +x "$tmp/program.sh"
(
    cd "$evil"
    git init -q
    git config user.email "test@example.com"
    git config user.name "Test User"
    echo one > f1
    git add f1
    git commit -q -m "initial"
    mkdir -p .git/hooks
    cp "$tmp/program.sh" .git/hooks/post-index-change
    git config core.fsmonitor "$tmp/program.sh"
    git config filter.a.b.clean "$tmp/program.sh"
    echo '* filter=a.b' > .git/info/attributes
    echo two > f1   # the same size, so git reads it through the filter
)
rm -f "$tmp/ran"
out9=$(cd "$evil" && "$extracted" </dev/null 2>/dev/null)
if [[ -e "$tmp/ran" ]]; then
    report_fail "repo-config: the hook ran a program the repository names"
fi
if ! grep -qF 'Unstaged: 1 file(s)' <<< "$out9"; then
    report_fail "repo-config: the block is missing or wrong:"
    printf '  %s\n' "$out9"
fi
(cd "$evil" && git status --porcelain >/dev/null 2>&1)
if [[ ! -e "$tmp/ran" ]]; then
    report_fail "repo-config: the fixture is no threat, so this case proves nothing"
fi

# --- Test 10: upstream counts, one file staged and unstaged, detached HEAD --
mkdir -p "$tmp/track"
(
    cd "$tmp/track"
    git init -q
    git checkout -q -b main 2>/dev/null || true
    git config user.email "test@example.com"
    git config user.name "Test User"
    echo a > f1
    git add f1
    git commit -q -m "initial"
    git checkout -q -b base
    git commit -q --allow-empty -m "base 1"
    git commit -q --allow-empty -m "base 2"
    git checkout -q main
    git commit -q --allow-empty -m "main 1"
    git branch -q --set-upstream-to=base
    echo staged >> f1
    git add f1
    echo unstaged >> f1
)
out10=$(cd "$tmp/track" && "$extracted" </dev/null 2>/dev/null)
for needle in 'Branch: main (ahead 1, behind 2)' 'Upstream: base' \
              'Staged: 1 file(s)' 'Unstaged: 1 file(s)'; do
    if ! grep -qF "$needle" <<< "$out10"; then
        report_fail "tracking: missing '$needle' in output:"
        printf '  %s\n' "$out10"
    fi
done
(cd "$tmp/track" && git checkout -q --detach)
sha=$(cd "$tmp/track" && git rev-parse --short=7 HEAD)
out11=$(cd "$tmp/track" && "$extracted" </dev/null 2>/dev/null)
if ! grep -qxF "Branch: $sha" <<< "$out11"; then
    report_fail "detached: expected 'Branch: $sha', got:"
    printf '  %s\n' "$out11"
fi

# --- Test 12: a merge conflict is counted (ANTS-8073) ----------------------
mkdir -p "$tmp/conflict"
(
    cd "$tmp/conflict"
    git init -q
    git checkout -q -b main 2>/dev/null || true
    git config user.email "test@example.com"
    git config user.name "Test User"
    echo a > f1
    git add f1
    git commit -q -m "initial"
    git checkout -q -b other
    echo b > f1
    git commit -q -am "other"
    git checkout -q main
    echo c > f1
    git commit -q -am "main"
    git merge -q other >/dev/null 2>&1 || true
)
out12=$(cd "$tmp/conflict" && "$extracted" </dev/null 2>/dev/null)
for needle in 'Conflicted: 1 file(s)' 'Staged: 0 file(s)' 'Unstaged: 0 file(s)'; do
    if ! grep -qF "$needle" <<< "$out12"; then
        report_fail "conflict: missing '$needle' in output:"
        printf '  %s\n' "$out12"
    fi
done

if (( fail > 0 )); then
    echo
    echo "$fail behavioral invariant(s) failed — see spec.md"
    exit 1
fi

echo "OK: claude-git-context.sh — all behavioral invariants"
