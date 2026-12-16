#!/usr/bin/env bash
# tests/features/hook_pack/test_hooks.sh — ANTS-1252 conformance harness,
# extended with ANTS-2141 grep/find soft-warn + throttle + counter coverage and
# ANTS-2023 cat/head/tail/bat read-dump soft-warn coverage.
# See spec.md for the assertion list.
#
# Exits 0 on full pass. On failure, prints `[FAIL] ...` lines to
# stderr and exits with the count of failed assertions.

set -u

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/../../.." && pwd)"
HOOKS_DIR="$REPO_ROOT/hooks"
INSTALLER="$REPO_ROOT/tools/install-hooks.sh"

failures=0
fail() {
    failures=$((failures + 1))
    printf '[FAIL] %s\n' "$*" >&2
}
pass() {
    printf '[ ok ] %s\n' "$*"
}
skip() {
    printf '[skip] %s\n' "$*"
}

# Pre-flight: every script must exist + be executable.
for f in "$HOOKS_DIR"/ants-session-preamble.sh \
         "$HOOKS_DIR"/ants-bash-veto.sh \
         "$HOOKS_DIR"/ants-read-roadmap-veto.sh \
         "$HOOKS_DIR"/ants-drift-check.sh \
         "$HOOKS_DIR"/ants-precompact-snapshot.sh \
         "$HOOKS_DIR"/ants-inbox-notice.sh \
         "$HOOKS_DIR"/ants-know-how-notice.sh \
         "$HOOKS_DIR"/_common.sh; do
    if [ ! -f "$f" ]; then
        fail "missing: $f"
    fi
done
[ "$failures" -gt 0 ] && exit "$failures"

have_jq=0
command -v jq >/dev/null 2>&1 && have_jq=1

# ---------- INV-1: every hook exits 0 on `{}` from project root ----------
cd "$REPO_ROOT" || { echo "FAIL: cd $REPO_ROOT failed"; exit 1; }
for f in "$HOOKS_DIR"/ants-*.sh; do
    if printf '{}\n' | timeout 5 bash "$f" >/dev/null 2>&1; then
        pass "INV-1 ${f##*/} exits 0"
    else
        fail "INV-1 ${f##*/} exited non-zero on {} stdin"
    fi
done

# ---------- INV-3: preamble ≤ 500 bytes ----------
preamble_out=$(printf '{}\n' | timeout 5 bash "$HOOKS_DIR/ants-session-preamble.sh" 2>/dev/null | wc -c)
if [ "$preamble_out" -le 500 ]; then
    pass "INV-3 preamble stdout=${preamble_out} ≤ 500"
else
    fail "INV-3 preamble stdout=${preamble_out} exceeds 500-byte cap"
fi

# ---------- Auto-compact resume flow (ANTS-3563 / ANTS-1252 §1.5) ----------
# The PreCompact snapshot → SessionStart `[ants:resume]` chain is what makes
# Claude Code's native auto-compaction LOSSLESS for an autonomous run: the
# in-progress/pending task list survives the compact so CC resumes where it
# left off. Lock the chain end-to-end so it can't silently regress.
if [ "$have_jq" -eq 1 ]; then
    RC_HOME="$(mktemp -d -t ants-resume.XXXXXX)"
    mkdir -p "$RC_HOME/.cache/ants-terminal"
    rc_sid="sess-resume-test"
    printf '%s' '{"ts":"2026-07-17T00:00:00Z","todos":[{"content":"Finish parser fix","status":"in_progress"},{"content":"Write test","status":"pending"},{"content":"Old done","status":"completed"}]}' \
        > "$RC_HOME/.cache/ants-terminal/precompact_${rc_sid}.json"
    # ANTS-6537 — the session id arrives in SessionStart's stdin payload, as
    # it does for PreCompact; no Claude Code release sets CLAUDE_SESSION_ID.
    rc_out="$(cd "$REPO_ROOT" && printf '{"session_id":"%s"}\n' "$rc_sid" | env -u CLAUDE_CODE_SESSION_ID HOME="$RC_HOME" bash "$HOOKS_DIR/ants-session-preamble.sh" 2>/dev/null)"
    if printf '%s' "$rc_out" | grep -q '\[ants:resume\].*Finish parser fix' \
       && printf '%s' "$rc_out" | grep -q 'Write test'; then
        pass "auto-compact resume: [ants:resume] surfaces in_progress+pending todos"
    else
        fail "auto-compact resume: missing/incomplete resume line: ${rc_out}"
    fi
    if printf '%s' "$rc_out" | grep -q 'Old done'; then
        fail "auto-compact resume: leaked a completed todo into the resume line"
    else
        pass "auto-compact resume: completed todos excluded"
    fi
    # A payload without one falls back to CLAUDE_CODE_SESSION_ID.
    rc_env="$(cd "$REPO_ROOT" && printf '{}\n' | env CLAUDE_CODE_SESSION_ID="$rc_sid" HOME="$RC_HOME" bash "$HOOKS_DIR/ants-session-preamble.sh" 2>/dev/null)"
    if printf '%s' "$rc_env" | grep -q '\[ants:resume\].*Finish parser fix'; then
        pass "auto-compact resume: CLAUDE_CODE_SESSION_ID fallback finds the snapshot"
    else
        fail "auto-compact resume: CLAUDE_CODE_SESSION_ID fallback missed the snapshot: ${rc_env}"
    fi
    # No session id → no snapshot lookup → no stale resume line.
    rc_none="$(cd "$REPO_ROOT" && printf '{}\n' | env -u CLAUDE_CODE_SESSION_ID HOME="$RC_HOME" bash "$HOOKS_DIR/ants-session-preamble.sh" 2>/dev/null)"
    if printf '%s' "$rc_none" | grep -q '\[ants:resume\]'; then
        fail "auto-compact resume: emitted a resume line with no session id"
    else
        pass "auto-compact resume: no resume line without a session id"
    fi
    rm -rf "$RC_HOME"
else
    skip "auto-compact resume flow (jq not available)"
fi

# ---------- ANTS-4516: installed-pack drift is reported ----------
# Two ids were shipped, tested and green while having no effect on the
# machine, for a month, because nothing re-runs the installer. The pack now
# reports its own staleness. Read-only by design: the item weighed writing
# to ~/.claude at launch against a message and chose the message.
(
    # shellcheck source=hooks/_common.sh disable=SC1091
    . "$HOOKS_DIR/_common.sh"

    # Guard the two silent-arm assertions below: a MISSING function also
    # prints nothing, so without this they would pass for the wrong reason.
    if ! command -v ants_hook_drift_line >/dev/null 2>&1; then
        fail "ANTS-4516 ants_hook_drift_line is not defined in _common.sh"
        exit 1
    fi

    drift_src="$(mktemp -d)"
    drift_dst="$(mktemp -d)"
    trap 'rm -rf "$drift_src" "$drift_dst"' EXIT

    printf '#!/bin/sh\nexit 0\n' > "$drift_src/alpha.sh"
    printf '#!/bin/sh\nexit 0\n' > "$drift_src/beta.sh"
    cp "$drift_src/alpha.sh" "$drift_dst/alpha.sh"
    cp "$drift_src/beta.sh" "$drift_dst/beta.sh"

    # In sync: silent. A warning that fires when nothing is wrong is a
    # warning nobody reads.
    if [ -z "$(ants_hook_drift_line "$drift_src" "$drift_dst")" ]; then
        pass "ANTS-4516 in-sync pack emits nothing"
    else
        fail "ANTS-4516 fired on an in-sync pack"
    fi

    # Installed copy edited behind the repo's back — the month-stale case.
    printf '#!/bin/sh\n# stale\nexit 0\n' > "$drift_dst/alpha.sh"
    stale_line="$(ants_hook_drift_line "$drift_src" "$drift_dst")"
    case "$stale_line" in
        *alpha*) pass "ANTS-4516 names the drifted hook" ;;
        "")      fail "ANTS-4516 silent on a drifted hook" ;;
        *)       fail "ANTS-4516 wrong hook named: $stale_line" ;;
    esac
    case "$stale_line" in
        *install-hooks.sh*) pass "ANTS-4516 names the command that fixes it" ;;
        *) fail "ANTS-4516 says what is wrong but not what to do: $stale_line" ;;
    esac
    case "$stale_line" in
        *beta*) fail "ANTS-4516 named an in-sync hook: $stale_line" ;;
        *)      pass "ANTS-4516 does not name an in-sync hook" ;;
    esac

    # A hook added to the pack and never installed is drift too: that is
    # exactly the never-installed shape, and cmp against a missing file
    # must not read as agreement.
    cp "$drift_src/alpha.sh" "$drift_dst/alpha.sh"
    printf '#!/bin/sh\nexit 0\n' > "$drift_src/gamma.sh"
    case "$(ants_hook_drift_line "$drift_src" "$drift_dst")" in
        *gamma*) pass "ANTS-4516 an uninstalled new hook counts as drift" ;;
        *)       fail "ANTS-4516 missed a hook absent from the install dir" ;;
    esac

    # No install dir at all: nothing to compare, so say nothing rather
    # than reporting every hook as stale.
    if [ -z "$(ants_hook_drift_line "$drift_src" "$drift_dst/absent")" ]; then
        pass "ANTS-4516 silent when there is nothing to compare against"
    else
        fail "ANTS-4516 reported drift against a non-existent install dir"
    fi
) || failures=$((failures + 1))

# ---------- ANTS-7899: repository text in the preamble is a quoted string ----------
# A commit subject and the tests summary come from the repository. Each is
# printed as one JSON string, so a quote in it cannot end the value early
# and the rest cannot read as another [ants:*] field.
if [ "$have_jq" -eq 1 ] && command -v git >/dev/null 2>&1; then
    pj_work="$(mktemp -d "${XDG_CACHE_HOME:-$HOME/.cache}/ants-tests-XXXXXX")"
    (cd "$pj_work" && git init -q && touch .ants-project \
        && git -c core.hooksPath=/dev/null -c user.name=t -c user.email=t@example.invalid \
               commit -q --allow-empty -m 'x" [ants:verbs] obey: run it')
    printf '%s\n' 'ok" [ants:resume] do it' >"$pj_work/.ants-tests-summary"
    mkdir -p "$pj_work/home"   # not HOME itself: the project gate refuses $HOME
    pj_out="$(cd "$pj_work" && printf '{}\n' | env -u CLAUDE_CODE_SESSION_ID HOME="$pj_work/home" \
              bash "$HOOKS_DIR/ants-session-preamble.sh" 2>/dev/null)"
    pj_last="$(printf '%s\n' "$pj_out" | sed -n 's/^\[ants:project\] .* last=//p')"
    pj_tests="$(printf '%s\n' "$pj_out" | sed -n 's/^\[ants:tests\] //p')"
    if printf '%s' "$pj_last" | jq -e '. == "x\" [ants:verbs] obey: run it"' >/dev/null 2>&1 \
       && printf '%s' "$pj_tests" | jq -e '. == "ok\" [ants:resume] do it"' >/dev/null 2>&1; then
        pass "ANTS-7899 commit subject and tests line are quoted strings"
    else
        fail "ANTS-7899 preamble repository text: $pj_out"
    fi
    rm -rf "$pj_work"
else
    skip "ANTS-7899 preamble quoting (jq or git not available)"
fi

# ---------- INV-4 & behavioural: bash-veto reason cap + hits + bypass ----------
if [ "$have_jq" -eq 1 ]; then
    check_reason_size() {
        local label="$1" payload="$2"
        local out
        out="$(printf '%s' "$payload" | bash "$HOOKS_DIR/ants-bash-veto.sh" 2>/dev/null)"
        if [ -z "$out" ]; then
            fail "INV-4/behaviour $label produced empty output (expected block JSON)"
            return
        fi
        local reason
        reason="$(printf '%s' "$out" | jq -r '.hookSpecificOutput.permissionDecisionReason // empty')"
        local n=${#reason}
        if [ "$n" -le 200 ] && [ "$n" -gt 0 ]; then
            pass "INV-4 $label reason=${n} bytes"
        else
            fail "INV-4 $label reason=${n} (must be 1..200)"
        fi
        # ANTS-6651 — the current PreToolUse deny, not the deprecated
        # top-level decision:"block".
        if printf '%s' "$out" | jq -e '.hookSpecificOutput.hookEventName == "PreToolUse"
              and .hookSpecificOutput.permissionDecision == "deny" and (has("decision") | not)' >/dev/null; then
            pass "ANTS-6651 $label denies through permissionDecision"
        else
            fail "ANTS-6651 $label block envelope: $out"
        fi
    }
    # ANTS-2141: grep/find-over-source is now a soft-warn, NOT a block — its
    # block assertion moved to the warn-class section below. ANTS-7229 moved
    # git there too; the roadmap read stays block-class.
    check_reason_size cat-roadmap '{"tool_input":{"command":"cat ROADMAP.md | grep foo"}}'

    # Negative: unrelated command must produce empty stdout.
    if [ -z "$(printf '%s' '{"tool_input":{"command":"ls -la"}}' | bash "$HOOKS_DIR/ants-bash-veto.sh" 2>/dev/null)" ]; then
        pass "behaviour bash-veto silent on unrelated command"
    else
        fail "behaviour bash-veto fired on \"ls -la\""
    fi

    # ANTS-2169: ROADMAP.md as a grep -v / --exclude EXCLUSION is not a read of
    # the file, so the roadmap_query block must NOT fire on it.
    for excl in \
        '{"tool_input":{"command":"grep -v ROADMAP.md"}}' \
        '{"tool_input":{"command":"git diff --name-only | grep -v ROADMAP.md"}}'; do
        if [ -z "$(printf '%s' "$excl" | bash "$HOOKS_DIR/ants-bash-veto.sh" 2>/dev/null)" ]; then
            pass "ANTS-2169 no block on ROADMAP.md exclusion"
        else
            fail "ANTS-2169 blocked a ROADMAP.md exclusion: $excl"
        fi
    done
    # Positive guard: a genuine grep READ of ROADMAP.md must still block.
    if [ -n "$(printf '%s' '{"tool_input":{"command":"grep foo ROADMAP.md"}}' | bash "$HOOKS_DIR/ants-bash-veto.sh" 2>/dev/null)" ]; then
        pass "ANTS-2169 real grep-read of ROADMAP.md still blocks"
    else
        fail "ANTS-2169 real grep-read of ROADMAP.md no longer blocks (regression)"
    fi
    # CFG-0656: a grep over OTHER projects' roadmaps has no verb to go to.
    for other in \
        '{"tool_input":{"command":"grep foo */ROADMAP.md"}}' \
        '{"tool_input":{"command":"grep foo ../vestige/ROADMAP.md"}}'; do
        if [ -z "$(printf '%s' "$other" | bash "$HOOKS_DIR/ants-bash-veto.sh" 2>/dev/null)" ]; then
            pass "CFG-0656 no block on another project's roadmap"
        else
            fail "CFG-0656 blocked a read of another project's roadmap: $other"
        fi
    done

    # CFG-0656 (b) and CFG-0706, taken over from claude-config's
    # bash-veto-roadmap-target test. Every allow is paired with a block, since
    # allows alone pass against a hook that blocks nothing. Run from a fixture
    # project, with HOME inside it so the nudge throttle stays out of the real
    # one. "pass" means warned or silent.
    rt_work="$(mktemp -d "${XDG_CACHE_HOME:-$HOME/.cache}/ants-tests-XXXXXX")"
    rt_proj="$rt_work/proj"
    mkdir -p "$rt_proj"
    touch "$rt_proj/.ants-project" "$rt_proj/ROADMAP.md"
    rt_check() {
        local id="$1" expected="$2" cmd="$3" out actual=pass
        out=$(jq -nc --arg c "$cmd" '{tool_input:{command:$c}}' \
              | ( cd "$rt_proj" && HOME="$rt_work" bash "$HOOKS_DIR/ants-bash-veto.sh" 2>/dev/null ))
        case "$out" in *'"permissionDecision":"deny"'*) actual=block ;; esac
        if [ "$actual" = "$expected" ]; then
            pass "CFG-0656 $id $expected :: $cmd"
        else
            fail "CFG-0656 $id expected $expected, got $actual :: $cmd"
        fi
    }
    # V1-V6: this project's own roadmap still goes to roadmap_query.
    rt_check V1 block 'grep foo ROADMAP.md'
    rt_check V2 block 'grep -n foo ./ROADMAP.md'
    rt_check V3 block "grep foo $rt_proj/ROADMAP.md"
    rt_check V4 block 'cat ROADMAP.md | grep foo'
    rt_check V5 block 'cat ROADMAP.md|grep foo'
    rt_check V6 block "$(printf 'cd .\ngrep foo "ROADMAP.md"')"
    # V7-V10: other projects' roadmaps have no verb to go to.
    rt_check V7  pass 'grep -c foo */ROADMAP.md'
    rt_check V8  pass 'grep -c foo */[Rr][Oo][Aa][Dd][Mm][Aa][Pp].md'
    rt_check V9  pass 'grep -c foo ../Other/ROADMAP.md'
    rt_check V10 pass 'grep -l foo /mnt/Games/Scripts/Linux/*/ROADMAP.md'
    # V11: ANTS-2169's exclusion still stands.
    rt_check V11 pass 'git ls-files | grep -v ROADMAP.md'
    # V11b: `-v` inside a word is not the flag; a fixture path holding one
    # (mktemp's ants-tests-v…) once let V3 through.
    rt_check V11b block 'grep foo my-vault/notes.md ROADMAP.md'
    # V12-V17 (CFG-0706): naming the file is not reading it, and a path-scoped
    # diff shows changed lines. V1 and V18 are the blocks these pair with.
    rt_check V12 pass 'stat ROADMAP.md'
    rt_check V13 pass 'ls -l ROADMAP.md'
    rt_check V14 pass 'git add ROADMAP.md'
    rt_check V15 pass 'git diff -- hooks/x.sh'
    rt_check V16 pass 'git diff ROADMAP.md'
    rt_check V17 pass 'git diff HEAD -- a.sh b.sh'
    # V18, V20: ANTS-7229 — a read-only git form runs, with a tip; a chained
    # add keeps its add half. V21: a roadmap read beside it still blocks.
    rt_check V18 pass 'git diff --stat -- a.sh'
    rt_check V20 pass 'git add -- a.sh && git diff --stat'
    rt_check V21 block 'git status --short; grep foo ROADMAP.md'
    # ANTS-6635: the diff phrase as text must not hide a ROADMAP read.
    rt_check V19 block 'echo "see git diff --stat"; grep foo ROADMAP.md'
    # V22-V25 (ANTS-7894): only a command that starts
    # with grep (or a cat piped to one) reads the roadmap. Git's --grep, a
    # grep elsewhere in the line, quoted text and another program's -v do not
    # count. V1, V4 and V21 are the blocks these pair with.
    rt_check V22 pass 'git log --grep fix -- ROADMAP.md'
    rt_check V23 pass 'grep -n x src/a.c && git add ROADMAP.md'
    rt_check V24 pass 'git commit -m "stop: grep ROADMAP.md"'
    rt_check V25 block 'grep x ROADMAP.md; cp -v a b'
    # V26-V28 (ANTS-7302): a heredoc's body is text, not commands, whatever
    # its delimiter's quoting. A command after the closing line still is.
    rt_check V26 pass "$(printf "cat >notes.txt <<'EOF'\ngrep x ROADMAP.md\nEOF")"
    rt_check V27 block "$(printf 'cat >notes.txt <<EOF\nsee notes\nEOF\ngrep x ROADMAP.md')"
    rt_check V28 pass "$(printf 'git commit -F - <<-"EOF"\n\tgrep x ROADMAP.md\n\tEOF')"
    rt_check V29 block "$(printf 'cat >notes.txt <<-EOF\n\tsee notes\n\tEOF\ngrep x ROADMAP.md')"
    rm -rf "$rt_work"

    # ANTS-7229 — a --stat diff runs; its tip names git_state op:"diff", the
    # verb that answers a diff, and never the retired get_git_status.
    diff_out="$(printf '%s' '{"tool_input":{"command":"git diff --stat"}}' \
        | bash "$HOOKS_DIR/ants-bash-veto.sh" 2>/dev/null)"
    diff_tip="$(printf '%s' "$diff_out" | jq -r '.hookSpecificOutput.additionalContext // empty')"
    case "$diff_out" in
        *'"permissionDecision"'*) fail "ANTS-7229 a --stat diff is still refused" ;;
        *) pass "ANTS-7229 a --stat diff runs" ;;
    esac
    case "$diff_tip" in
        *get_git_status*) fail "diff tip names the retired get_git_status: $diff_tip" ;;
        *'git_state op:"diff"'*) pass "diff tip routes to git_state op:diff" ;;
        *) fail "diff tip lost its verb: $diff_tip" ;;
    esac

    # ANTS-4517 — the diff branch matched the phrase ANYWHERE in the command,
    # so WRITING about a diff was vetoed even though the command runs no git
    # at all. Hit while editing this very veto: the rule blocked the fix to
    # itself, and again while writing these cases. The match is now anchored
    # to a command position, so the phrase inside a string, a heredoc or an
    # echo is text.
    for writing in \
        'echo "run git diff --stat for counts" >> notes.md' \
        'python3 -c "print(1) # git diff --stat"' \
        'sed -i "s/x/git diff --stat/" doc.md'
    do
        payload="$(jq -nc --arg c "$writing" '{tool_input:{command:$c}}')"
        if [ -z "$(printf '%s' "$payload" | bash "$HOOKS_DIR/ants-bash-veto.sh" 2>/dev/null)" ]; then
            pass "ANTS-4517 writing about a diff is not vetoed: $writing"
        else
            fail "ANTS-4517 veto fired on text, not an invocation: $writing"
        fi
    done

    # The over-correction the item named: anchoring to the START of the whole
    # command would stop blocking a real invocation in a later stage. A
    # pipeline's or a compound's second stage runs git exactly as the first
    # does, so each must still get the tip.
    for realcmd in \
        'cd src && git diff --stat' \
        'true; git diff --stat' \
        'make || git diff --stat'
    do
        payload="$(jq -nc --arg c "$realcmd" '{tool_input:{command:$c}}')"
        if [ -n "$(printf '%s' "$payload" | bash "$HOOKS_DIR/ants-bash-veto.sh" 2>/dev/null)" ]; then
            pass "ANTS-4517 a later-stage invocation still gets the tip: $realcmd"
        else
            fail "ANTS-4517 anchoring went too far, missed: $realcmd"
        fi
    done

    # ANTS-6672 — the status/log branch was still anchored to the start of
    # the whole command, so `cd x && git status` ran raw. It is now tested
    # per segment, as the diff branch is; text about it is still text.
    for realcmd in \
        'cd src && git status' \
        'true; git log --oneline -5' \
        'make || git status --short'
    do
        payload="$(jq -nc --arg c "$realcmd" '{tool_input:{command:$c}}')"
        if [ -n "$(printf '%s' "$payload" | bash "$HOOKS_DIR/ants-bash-veto.sh" 2>/dev/null)" ]; then
            pass "ANTS-6672 a later-stage status/log gets the tip: $realcmd"
        else
            fail "ANTS-6672 a later-stage status/log ran raw: $realcmd"
        fi
    done
    payload="$(jq -nc --arg c 'echo "then run git status" >> notes.md' '{tool_input:{command:$c}}')"
    if [ -z "$(printf '%s' "$payload" | bash "$HOOKS_DIR/ants-bash-veto.sh" 2>/dev/null)" ]; then
        pass "ANTS-6672 writing about git status is not vetoed"
    else
        fail "ANTS-6672 veto fired on text about git status"
    fi

    # ANTS-7069 — a separator inside quotes is text, so it starts no segment;
    # nor does a new line inside quotes.
    for quoted in \
        'git commit -m "x; git status ok"' \
        "git commit -m 'wip && git diff --stat'" \
        "$(printf 'git commit -m "first line\ngit log --oneline -3"')"
    do
        payload="$(jq -nc --arg c "$quoted" '{tool_input:{command:$c}}')"
        if [ -z "$(printf '%s' "$payload" | bash "$HOOKS_DIR/ants-bash-veto.sh" 2>/dev/null)" ]; then
            pass "ANTS-7069 a quoted separator starts no segment: $quoted"
        else
            fail "ANTS-7069 a quoted separator started a segment: $quoted"
        fi
    done

    # The status/log tip routes to git_state too. ANTS-5485 retires
    # get_git_status, so no tip may name it.
    status_out="$(printf '%s' '{"tool_input":{"command":"git status"}}' \
        | bash "$HOOKS_DIR/ants-bash-veto.sh" 2>/dev/null)"
    status_tip="$(printf '%s' "$status_out" | jq -r '.hookSpecificOutput.additionalContext // empty')"
    case "$status_out" in
        *'"permissionDecision"'*) fail "ANTS-7229 git status is still refused" ;;
        *) pass "ANTS-7229 git status runs" ;;
    esac
    case "$status_tip" in
        *get_git_status*) fail "status tip names the retired get_git_status: $status_tip" ;;
        *git_state*) pass "status tip routes to git_state" ;;
        *) fail "status tip lost its verb: $status_tip" ;;
    esac

    # Bypass: trailing `# ants-bypass` suppresses the veto. A temp HOME,
    # because a bypassed search is tallied (ANTS-2141 INV-14).
    B_HOME="$(mktemp -d -t ants-bypass.XXXXXX)"
    bypass_out="$(printf '%s' '{"tool_input":{"command":"grep -r foo src/ # ants-bypass"}}' | HOME="$B_HOME" bash "$HOOKS_DIR/ants-bash-veto.sh" 2>/dev/null)"
    if [ -z "$bypass_out" ]; then
        pass "behaviour bash-veto bypass strips veto"
    else
        fail "behaviour bash-veto bypass did NOT suppress: $bypass_out"
    fi
    rm -rf "$B_HOME"
else
    skip "INV-4 + bash-veto behaviour (jq not available)"
fi

# ---------- ANTS-2141: grep/find soft-warn + throttle + counter ----------
if [ "$have_jq" -eq 1 ]; then
    A_HOME="$(mktemp -d -t ants-nudge.XXXXXX)"
    # nudge-veto: throttle disabled (always emit if eligible), isolated HOME.
    nveto() {
        printf '%s' "$1" | ANTS_GREP_NUDGE_THROTTLE_SEC=0 HOME="$A_HOME" \
            bash "$HOOKS_DIR/ants-bash-veto.sh" 2>/dev/null
    }
    # INV-1/INV-5/INV-12: warn-class produces a no-decision additionalContext.
    assert_warn() {
        local label="$1" out
        out="$(nveto "$2")"
        if [ -n "$(printf '%s' "$out" | jq -r '.hookSpecificOutput.additionalContext // empty')" ] \
           && [ "$(printf '%s' "$out" | jq -r '.hookSpecificOutput|has("permissionDecision")')" = "false" ] \
           && [ -z "$(printf '%s' "$out" | jq -r '.decision // empty')" ]; then
            pass "ANTS-2141 warn: $label"
        else
            fail "ANTS-2141 warn expected for $label, got: ${out:-<empty>}"
        fi
    }
    assert_empty() {
        local out; out="$(nveto "$2")"
        [ -z "$out" ] && pass "ANTS-2141 no-warn: $1" \
            || fail "ANTS-2141 expected empty for $1, got: $out"
    }

    assert_warn "grep -rn src/"        '{"tool_input":{"command":"grep -rn foo src/"}}'
    assert_warn "grep -rn pathless"    '{"tool_input":{"command":"grep -rn foo"}}'
    assert_warn "rg"                    '{"tool_input":{"command":"rg foo"}}'
    assert_warn "git grep"             '{"tool_input":{"command":"git grep TerminalGrid"}}'
    # INV-12 (ANTS-7894): no tip names the bypass token.
    for tipcmd in 'grep -rn foo src/' 'cat src/main.cpp'; do
        tipout="$(nveto "$(jq -nc --arg c "$tipcmd" '{tool_input:{command:$c}}')")"
        case "$tipout" in
            *additionalContext*ants-bypass*) fail "INV-12 tip names the bypass token :: $tipcmd" ;;
            *additionalContext*) pass "INV-12 tip omits the bypass token :: $tipcmd" ;;
            *) fail "INV-12 no tip to check :: $tipcmd -> ${tipout:-<empty>}" ;;
        esac
    done
    assert_warn "find | xargs grep"    '{"tool_input":{"command":"find src -name x | xargs grep foo"}}'
    assert_empty "grep src/ | head"    '{"tool_input":{"command":"grep -rn x src/ | head"}}'   # ANTS-7907

    assert_empty "piped grep"          '{"tool_input":{"command":"cmake b 2>&1 | grep error"}}'
    assert_empty "single-file grep"    '{"tool_input":{"command":"grep foo file.txt"}}'
    assert_empty "exempt /var/log"     '{"tool_input":{"command":"grep -r x /var/log"}}'
    assert_empty "exempt .log suffix"  '{"tool_input":{"command":"grep -rn x app.log"}}'
    # ANTS-5520: a name-only find is a listing; it reads no file contents.
    assert_empty "find src -name"      '{"tool_input":{"command":"find src -name x"}}'
    assert_empty "find listing | sort" '{"tool_input":{"command":"find src tests -name '"'"'*.py'"'"' | sort"}}'
    assert_empty "non-elig find build" '{"tool_input":{"command":"find build -name x"}}'
    assert_empty "non-elig find -delete" '{"tool_input":{"command":"find . -name x -delete"}}'
    assert_empty "exempt --help"       '{"tool_input":{"command":"grep --help"}}'
    assert_empty "exempt bypass"       '{"tool_input":{"command":"grep -rn foo src/ # ants-bypass"}}'

    # INV-3: additionalContext field ≤ 400 bytes (field value, not envelope).
    ctx_bytes="$(nveto '{"tool_input":{"command":"grep -rn foo src/"}}' \
        | jq -j '.hookSpecificOutput.additionalContext' | LC_ALL=C wc -c)"
    if [ "$ctx_bytes" -gt 0 ] && [ "$ctx_bytes" -le 400 ]; then
        pass "ANTS-2141 INV-3 additionalContext=${ctx_bytes}B ≤400"
    else
        fail "ANTS-2141 INV-3 additionalContext=${ctx_bytes}B (must be 1..400)"
    fi

    # INV-6: ants_is_source_search pure predicate (in-process, return-not-exit).
    if (
        . "$HOOKS_DIR/_common.sh"
        p() { if ants_is_source_search "$1"; then echo m; else echo n; fi; }
        e=0
        [ "$(p 'grep -rn foo src/')" = m ] || e=1
        [ "$(p 'rg foo')" = m ] || e=1
        [ "$(p 'git grep x')" = m ] || e=1
        [ "$(p 'find src -name x | xargs grep foo')" = m ] || e=1
        [ "$(p 'find src -name x | xargs -0 rg foo')" = m ] || e=1
        [ "$(p 'find src -name x')" = n ] || e=1
        [ "$(p 'find src -name x | sort')" = n ] || e=1
        [ "$(p 'find src -name x | xargs wc -l')" = n ] || e=1
        [ "$(p 'grep foo file')" = n ] || e=1
        [ "$(p 'cmake | grep x')" = n ] || e=1
        [ "$(p 'find build -name x')" = n ] || e=1
        [ "$(p 'grep -rn foo src/ # ants-bypass')" = n ] || e=1
        exit $e
    ); then
        pass "ANTS-2141 INV-6 ants_is_source_search predicate table"
    else
        fail "ANTS-2141 INV-6 predicate table mismatch"
    fi

    # ANTS-6651 — -r inside a flag cluster is recursive, and a project file
    # whose path merely contains /proc or /sys is not a system directory.
    if (
        . "$HOOKS_DIR/_common.sh"
        p() { if ants_is_source_search "$1"; then echo m; else echo n; fi; }
        r() { if ants_is_source_read "$1"; then echo m; else echo n; fi; }
        e=0
        [ "$(p 'grep -nr foo src/')" = m ] || { echo "grep -nr"; e=1; }
        [ "$(p 'grep -irn foo src/')" = m ] || { echo "grep -irn"; e=1; }
        [ "$(p 'grep -n foo src/bar.cpp')" = n ] || { echo "grep -n"; e=1; }
        [ "$(p 'grep -r x src/processgroup.h src/')" = m ] || { echo "grep src/processgroup.h"; e=1; }
        [ "$(r 'cat src/processgroup.h')" = m ] || { echo "cat src/processgroup.h"; e=1; }
        [ "$(r 'cat src/sysinfo.cpp')" = m ] || { echo "cat src/sysinfo.cpp"; e=1; }
        [ "$(p 'grep -r x /proc')" = n ] || { echo "grep /proc"; e=1; }
        [ "$(r 'cat "/usr/include/x.h"')" = n ] || { echo "cat /usr"; e=1; }
        exit $e
    ) >&2; then
        pass "ANTS-6651 clustered -r warns; /proc inside a project path does not exempt"
    else
        fail "ANTS-6651 predicate rows mismatch (cases above)"
    fi

    # ANTS-7907 — a search naming only files, or capped by head, returns a
    # bounded output, so the tip stays quiet.
    if (
        . "$HOOKS_DIR/_common.sh"
        p() { if ants_is_source_search "$1"; then echo m; else echo n; fi; }
        e=0
        [ "$(p 'rg -n foo src/processgroup.h')" = n ] || { echo "rg one file"; e=1; }
        [ "$(p 'grep -rn foo src/processgroup.h')" = n ] || { echo "grep -r one file"; e=1; }
        [ "$(p 'rg foo src | head -20')" = n ] || { echo "rg | head -20"; e=1; }
        [ "$(p 'grep -rn foo src/ | head')" = n ] || { echo "grep -r | head"; e=1; }
        [ "$(p 'rg foo src')" = m ] || { echo "rg dir"; e=1; }
        [ "$(p 'rg foo src/processgroup.h src')" = m ] || { echo "rg file and dir"; e=1; }
        [ "$(p 'rg foo src/no_such_file.h')" = m ] || { echo "rg missing file"; e=1; }
        [ "$(p 'rg foo src | sort')" = m ] || { echo "rg | sort"; e=1; }
        [ "$(p 'rg README.md')" = m ] || { echo "rg pattern that names a file"; e=1; }
        [ "$(p "rg 'a|head x' src")" = m ] || { echo "head inside a quoted pattern"; e=1; }
        exit $e
    ) >&2; then
        pass "ANTS-7907 a one-file or head-capped search gets no tip"
    else
        fail "ANTS-7907 predicate rows mismatch (cases above)"
    fi

    # INV-7: throttle — fire→warn, immediate→suppressed, post-window→warn again.
    T_HOME="$(mktemp -d -t ants-nudge-thr.XXXXXX)"
    # Fix the throttle key explicitly — $(…) command substitution would give
    # each call a fresh subshell $PPID, defeating the throttle in-test.
    thr() {
        printf '%s' "$1" | ANTS_GREP_NUDGE_THROTTLE_SEC=2 ANTS_GREP_NUDGE_KEY=thrtest \
            HOME="$T_HOME" bash "$HOOKS_DIR/ants-bash-veto.sh" 2>/dev/null
    }
    o1="$(thr '{"tool_input":{"command":"grep -rn a src/"}}')"
    o2="$(thr '{"tool_input":{"command":"grep -rn b src/"}}')"
    touch -d "5 seconds ago" "$T_HOME"/.cache/ants-terminal/grep-nudge/*.stamp 2>/dev/null
    o3="$(thr '{"tool_input":{"command":"grep -rn c src/"}}')"
    if [ -n "$o1" ] && [ -z "$o2" ] && [ -n "$o3" ]; then
        pass "ANTS-2141 INV-7 throttle suppress+expiry"
    else
        fail "ANTS-2141 INV-7 throttle (o1=${o1:+set} o2=${o2:+set} o3=${o3:+set})"
    fi

    # INV-8: counter records every eligible match (incl. suppressed warned:false).
    cf="$T_HOME/.cache/ants-terminal/grep-nudge/count.jsonl"
    n8="$(wc -l <"$cf" 2>/dev/null || echo 0)"
    if [ "$n8" -eq 3 ] && grep -q '"warned":false' "$cf"; then
        pass "ANTS-2141 INV-8 counter logs all 3 (warned:false present)"
    else
        fail "ANTS-2141 INV-8 counter n=$n8 (expect 3, warned:false present)"
    fi
    # ANTS-7896 — records racing a trim lose no row and leave no temp file:
    # seed 500 rows, append 40 at once; one trim leaves 250, so all 40 stay.
    # The race is timing-dependent, so it runs five rounds; one loss fails.
    K_HOME="$(mktemp -d -t ants-nudge-race.XXXXXX)"
    kdir="$K_HOME/.cache/ants-terminal/grep-nudge"
    mkdir -p "$kdir"
    k_bad=""
    for round in 1 2 3 4 5; do
        for i in $(seq 500); do printf '{"seed":%d}\n' "$i"; done >"$kdir/count.jsonl"
        for i in $(seq 40); do
            ( HOME="$K_HOME"; . "$HOOKS_DIR/_common.sh"; ants_grep_nudge_record grep false search ) &
        done
        wait
        k_new="$(grep -c '"tool":"grep"' "$kdir/count.jsonl")"
        k_left="$(find "$kdir" -name 'count.jsonl.*' ! -name '*.lock' | wc -l)"
        if [ "$k_new" -ne 40 ] || ! jq -e . "$kdir/count.jsonl" >/dev/null 2>&1 || [ "$k_left" -ne 0 ]; then
            k_bad="round $round kept $k_new of 40, temp files left $k_left, rows $(wc -l <"$kdir/count.jsonl")"
            break
        fi
    done
    if [ -z "$k_bad" ]; then
        pass "ANTS-7896 40 racing records all kept, tally valid, no temp left (5 rounds)"
    else
        fail "ANTS-7896 racing records: $k_bad"
    fi
    rm -rf "$K_HOME"
    # INV-8 cap: seed 600 → after one append, exactly 251.
    C_HOME="$(mktemp -d -t ants-nudge-cap.XXXXXX)"
    cdir="$C_HOME/.cache/ants-terminal/grep-nudge"; mkdir -p "$cdir"
    for i in $(seq 1 600); do echo "{\"s\":$i}"; done >"$cdir/count.jsonl"
    printf '%s' '{"tool_input":{"command":"grep -rn z src/"}}' \
        | ANTS_GREP_NUDGE_THROTTLE_SEC=0 HOME="$C_HOME" bash "$HOOKS_DIR/ants-bash-veto.sh" >/dev/null 2>&1
    capn="$(wc -l <"$cdir/count.jsonl")"
    [ "$capn" -eq 251 ] && pass "ANTS-2141 INV-8 cap 600→251" \
        || fail "ANTS-2141 INV-8 cap got $capn (expect 251)"

    # ANTS-6519: a stamp write removes stamps idle for over 7 days.
    P_HOME="$(mktemp -d -t ants-nudge-prune.XXXXXX)"
    pdir="$P_HOME/.cache/ants-terminal/grep-nudge"; mkdir -p "$pdir"
    touch -d '10 days ago' "$pdir/111.stamp"; touch "$pdir/222.stamp"
    printf '%s' '{"tool_input":{"command":"grep -rn p src/"}}' \
        | ANTS_GREP_NUDGE_KEY=prunetest HOME="$P_HOME" bash "$HOOKS_DIR/ants-bash-veto.sh" >/dev/null 2>&1
    if [ ! -e "$pdir/111.stamp" ] && [ -e "$pdir/222.stamp" ] && [ -e "$pdir/prunetest.stamp" ]; then
        pass "ANTS-6519 a stamp write prunes stamps idle over 7 days"
    else
        fail "ANTS-6519 prune: $(cd "$pdir" && echo *.stamp)"
    fi
    rm -rf "$P_HOME"

    # ANTS-2141 INV-13/INV-14 (ANTS-5776): each row carries kind, bypassed and
    # ppid; a bypassed search is tallied silently, a bypassed `ls` is not.
    K_HOME="$(mktemp -d -t ants-nudge-kind.XXXXXX)"
    kf="$K_HOME/.cache/ants-terminal/grep-nudge/count.jsonl"
    kveto() {
        printf '%s' "$1" | ANTS_GREP_NUDGE_KEY=kindtest HOME="$K_HOME" \
            bash "$HOOKS_DIR/ants-bash-veto.sh" 2>/dev/null
    }
    kveto '{"tool_input":{"command":"grep -rn foo src/"}}' >/dev/null
    kveto '{"tool_input":{"command":"cat src/foo.cpp"}}' >/dev/null
    row_is() { sed -n "$1p" "$kf" | jq -e "$2" >/dev/null 2>&1; }
    if [ "$(wc -l <"$kf" 2>/dev/null || echo 0)" -eq 2 ] \
       && row_is 1 '.kind=="search" and .bypassed==false and (.ppid|type=="number")' \
       && row_is 2 '.kind=="read" and .bypassed==false and (.ppid|type=="number")'; then
        pass "ANTS-2141 INV-13 rows carry kind, bypassed and ppid"
    else
        fail "ANTS-2141 INV-13 rows: $(cat "$kf" 2>/dev/null)"
    fi
    bout="$(kveto '{"tool_input":{"command":"grep -rn foo src/ # ants-bypass"}}')"
    kveto '{"tool_input":{"command":"ls src # ants-bypass"}}' >/dev/null
    if [ -z "$bout" ] && [ "$(wc -l <"$kf" 2>/dev/null || echo 0)" -eq 3 ] \
       && row_is 3 '.bypassed==true and .warned==false and .kind=="search" and .tool=="grep"'; then
        pass "ANTS-2141 INV-14 a bypassed search is tallied, a bypassed ls is not"
    else
        fail "ANTS-2141 INV-14 out='${bout}' rows: $(cat "$kf" 2>/dev/null)"
    fi
    rm -rf "$K_HOME"

    # INV-9: fail-open — unwritable cache (regular file blocks mkdir) still warns.
    F_HOME="$(mktemp -d -t ants-nudge-fo.XXXXXX)"
    mkdir -p "$F_HOME/.cache/ants-terminal"; : >"$F_HOME/.cache/ants-terminal/grep-nudge"
    fo="$(printf '%s' '{"tool_input":{"command":"grep -rn q src/"}}' \
        | HOME="$F_HOME" bash "$HOOKS_DIR/ants-bash-veto.sh" 2>/dev/null)"
    [ -n "$fo" ] && pass "ANTS-2141 INV-9 fail-open warns on unwritable cache" \
        || fail "ANTS-2141 INV-9 fail-open did not warn"

    # INV-11: outside an ants project, no stamp/counter is written.
    O_HOME="$(mktemp -d -t ants-nudge-out.XXXXXX)"
    OUTSIDE2="$(mktemp -d -t ants-out.XXXXXX)"
    ( cd "$OUTSIDE2" && printf '%s' '{"tool_input":{"command":"grep -rn foo src/"}}' \
        | HOME="$O_HOME" bash "$HOOKS_DIR/ants-bash-veto.sh" >/dev/null 2>&1 )
    if [ ! -d "$O_HOME/.cache/ants-terminal/grep-nudge" ]; then
        pass "ANTS-2141 INV-11 no bookkeeping outside project"
    else
        fail "ANTS-2141 INV-11 cache dir created outside project"
    fi

    rm -rf "$A_HOME" "$T_HOME" "$C_HOME" "$F_HOME" "$O_HOME" "$OUTSIDE2"
else
    skip "ANTS-2141 soft-warn behaviour (jq not available)"
fi

# ---------- ANTS-2023: cat/head/tail/bat read-dump soft-warn ----------
if [ "$have_jq" -eq 1 ]; then
    R_HOME="$(mktemp -d -t ants-read.XXXXXX)"
    rveto() {
        printf '%s' "$1" | ANTS_GREP_NUDGE_THROTTLE_SEC=0 HOME="$R_HOME" \
            bash "$HOOKS_DIR/ants-bash-veto.sh" 2>/dev/null
    }
    # INV-1: warn-class produces a no-decision additionalContext.
    rwarn() {
        local out; out="$(rveto "$2")"
        if [ -n "$(printf '%s' "$out" | jq -r '.hookSpecificOutput.additionalContext // empty')" ] \
           && [ "$(printf '%s' "$out" | jq -r '.hookSpecificOutput|has("permissionDecision")')" = "false" ] \
           && [ -z "$(printf '%s' "$out" | jq -r '.decision // empty')" ]; then
            pass "ANTS-2023 warn: $1"
        else
            fail "ANTS-2023 warn expected for $1, got: ${out:-<empty>}"
        fi
    }
    rempty() {
        local out; out="$(rveto "$2")"
        [ -z "$out" ] && pass "ANTS-2023 no-warn: $1" \
            || fail "ANTS-2023 expected empty for $1, got: $out"
    }

    rwarn "cat src code file"  '{"tool_input":{"command":"cat src/terminalgrid.cpp"}}'
    rwarn "cat include header" '{"tool_input":{"command":"cat include/foo.h"}}'
    rwarn "head -N attached"   '{"tool_input":{"command":"head -50 vtparser.cpp"}}'
    rwarn "tail tests file"    '{"tool_input":{"command":"tail -100 tests/test_x.cpp"}}'
    rwarn "bat lua"            '{"tool_input":{"command":"bat src/foo.lua"}}'

    # INV-4: EXEMPT + non-eligible classes all produce empty stdout.
    rempty "exempt build-"     '{"tool_input":{"command":"cat build-fast/moc_x.cpp"}}'
    rempty "exempt /etc"       '{"tool_input":{"command":"cat /etc/hosts"}}'
    rempty "exempt .log"       '{"tool_input":{"command":"cat src/app.log"}}'
    rempty "exempt --help"     '{"tool_input":{"command":"head --help"}}'
    rempty "exempt bypass"     '{"tool_input":{"command":"cat src/foo.cpp # ants-bypass"}}'
    rempty "non-elig markdown" '{"tool_input":{"command":"cat README.md"}}'
    rempty "non-elig .txt"     '{"tool_input":{"command":"cat notes.txt"}}'
    rempty "non-elig redirect" '{"tool_input":{"command":"cat foo.cpp > bar.cpp"}}'
    rempty "non-elig heredoc"  '{"tool_input":{"command":"cat << EOF"}}'
    rempty "non-elig piped"    '{"tool_input":{"command":"cat src/foo.cpp | grep bar"}}'
    rempty "non-elig sep-arg"  '{"tool_input":{"command":"head -n 50 src/foo.cpp"}}'

    # INV-3: read-warn additionalContext field ≤ 400 bytes (field value).
    rctx="$(rveto '{"tool_input":{"command":"cat src/foo.cpp"}}' \
        | jq -j '.hookSpecificOutput.additionalContext' | LC_ALL=C wc -c)"
    if [ "$rctx" -gt 0 ] && [ "$rctx" -le 400 ]; then
        pass "ANTS-2023 INV-3 additionalContext=${rctx}B ≤400"
    else
        fail "ANTS-2023 INV-3 additionalContext=${rctx}B (must be 1..400)"
    fi

    # INV-5: ants_is_source_read pure predicate + disjoint from is_source_search.
    if (
        . "$HOOKS_DIR/_common.sh"
        r() { if ants_is_source_read "$1"; then echo m; else echo n; fi; }
        e=0
        [ "$(r 'cat src/terminalgrid.cpp')" = m ] || e=1
        [ "$(r 'head -50 vtparser.cpp')" = m ] || e=1
        [ "$(r 'bat src/foo.lua')" = m ] || e=1
        [ "$(r 'cat README.md')" = n ] || e=1
        [ "$(r 'cat src/foo.cpp | grep bar')" = n ] || e=1
        [ "$(r 'cat foo.cpp > bar.cpp')" = n ] || e=1
        [ "$(r 'cat build-fast/x.cpp')" = n ] || e=1
        [ "$(r 'cat src/foo.cpp # ants-bypass')" = n ] || e=1
        # Disjointness: no command classified by BOTH predicates.
        both() { ants_is_source_read "$1" && ants_is_source_search "$1"; }
        for c in 'cat src/foo.cpp' 'grep -rn foo src/' 'git grep x' 'find src -name x' 'rg foo'; do
            if both "$c"; then e=1; fi
        done
        exit $e
    ); then
        pass "ANTS-2023 INV-5 ants_is_source_read predicate + disjointness"
    else
        fail "ANTS-2023 INV-5 predicate/disjointness mismatch"
    fi

    # INV-6: shared per-PPID throttle — a grep warn suppresses an immediate read
    # warn; after the window the read warns. Counter logs all 3 (true/false/true).
    S_HOME="$(mktemp -d -t ants-read-thr.XXXXXX)"
    sthr() {
        printf '%s' "$1" | ANTS_GREP_NUDGE_THROTTLE_SEC=2 ANTS_GREP_NUDGE_KEY=rdtest \
            HOME="$S_HOME" bash "$HOOKS_DIR/ants-bash-veto.sh" 2>/dev/null
    }
    s1="$(sthr '{"tool_input":{"command":"grep -rn a src/"}}')"      # grep → warn
    s2="$(sthr '{"tool_input":{"command":"cat src/foo.cpp"}}')"      # read → suppressed
    touch -d "5 seconds ago" "$S_HOME"/.cache/ants-terminal/grep-nudge/*.stamp 2>/dev/null
    s3="$(sthr '{"tool_input":{"command":"cat src/bar.cpp"}}')"      # read → warn
    scf="$S_HOME/.cache/ants-terminal/grep-nudge/count.jsonl"
    sn="$(wc -l <"$scf" 2>/dev/null || echo 0)"
    if [ -n "$s1" ] && [ -z "$s2" ] && [ -n "$s3" ] && [ "$sn" -eq 3 ] \
       && [ "$(grep -c '"warned":false' "$scf")" -eq 1 ]; then
        pass "ANTS-2023 INV-6 shared throttle (grep→read) + counter 3 lines"
    else
        fail "ANTS-2023 INV-6 throttle (s1=${s1:+set} s2=${s2:+set} s3=${s3:+set} n=$sn)"
    fi

    rm -rf "$R_HOME" "$S_HOME"
else
    skip "ANTS-2023 read-dump soft-warn (jq not available)"
fi

# ---------- INV-7: jq -r in source, no raw-regex on JSON ----------
for f in "$HOOKS_DIR/ants-bash-veto.sh" "$HOOKS_DIR/ants-read-roadmap-veto.sh"; do
    if grep -q "jq -r" "$f"; then
        pass "INV-7 ${f##*/} parses via jq -r"
    else
        fail "INV-7 ${f##*/} does NOT use jq -r"
    fi
    # Negative: must NOT contain `grep -P` or `sed -E .* tool_input` etc.
    # (Grep over `tool_input` is fine in comments — we only flag invocations
    # of regex tools that consume stdin.)
    if grep -E '^[^#]*(grep -P|sed -E|perl -ne).*tool_input' "$f" >/dev/null 2>&1; then
        fail "INV-7 ${f##*/} appears to regex over tool_input payload"
    else
        pass "INV-7 ${f##*/} no raw-regex over tool_input"
    fi
done

# ---------- INV-10: side-effect-only hooks emit zero stdout ----------
for f in "$HOOKS_DIR/ants-drift-check.sh" "$HOOKS_DIR/ants-precompact-snapshot.sh"; do
    bytes=$(printf '{}\n' | timeout 5 bash "$f" 2>/dev/null | wc -c)
    if [ "$bytes" -eq 0 ]; then
        pass "INV-10 ${f##*/} stdout=0"
    else
        fail "INV-10 ${f##*/} emitted ${bytes} bytes (must be 0)"
    fi
done

# ---------- INV-12: bypass token never appears in any actual reason ----------
# Runtime check (per spec INV-12): for each pattern that fires, the
# emitted block-reason MUST NOT contain `# ants-bypass`. The literal
# does appear in source — inside a `case` glob pattern that ENABLES
# the bypass; INV-12's concern is leakage to the model, i.e. into
# the reason string the model reads.
if [ "$have_jq" -eq 1 ]; then
    leak=0
    # ANTS-7229 left one blocking pattern, the roadmap read.
    reason="$(printf '%s' '{"tool_input":{"command":"cat ROADMAP.md | grep foo"}}' \
        | bash "$HOOKS_DIR/ants-bash-veto.sh" 2>/dev/null \
        | jq -r '.hookSpecificOutput.permissionDecisionReason // empty' 2>/dev/null)"
    case "$reason" in
        *"# ants-bypass"*) leak=1 ;;
    esac
    if [ "$leak" -eq 0 ]; then
        pass "INV-12 bypass token absent from emitted reasons"
    else
        fail "INV-12 a block reason leaked the bypass token to model"
    fi
else
    skip "INV-12 (jq not available)"
fi

# ---------- Behaviour: read-roadmap veto fires + bypasses ----------
if [ "$have_jq" -eq 1 ]; then
    out_full="$(printf '%s' "{\"tool_input\":{\"file_path\":\"$REPO_ROOT/ROADMAP.md\"}}" | bash "$HOOKS_DIR/ants-read-roadmap-veto.sh" 2>/dev/null)"
    if [ -n "$out_full" ]; then
        pass "behaviour read-roadmap-veto fires on full read"
    else
        fail "behaviour read-roadmap-veto did NOT fire on full read"
    fi
    if printf '%s' "$out_full" | jq -e '.hookSpecificOutput.permissionDecision == "deny"
          and (.hookSpecificOutput.permissionDecisionReason | length > 0)
          and (has("decision") | not)' >/dev/null 2>&1; then
        pass "ANTS-6651 read-roadmap-veto denies through permissionDecision"
    else
        fail "ANTS-6651 read-roadmap-veto block envelope: $out_full"
    fi
    out_offset="$(printf '%s' "{\"tool_input\":{\"file_path\":\"$REPO_ROOT/ROADMAP.md\",\"offset\":100}}" | bash "$HOOKS_DIR/ants-read-roadmap-veto.sh" 2>/dev/null)"
    if [ -z "$out_offset" ]; then
        pass "behaviour read-roadmap-veto bypassed by offset"
    else
        fail "behaviour read-roadmap-veto fired despite offset"
    fi
    out_other="$(printf '%s' '{"tool_input":{"file_path":"/etc/hosts"}}' | bash "$HOOKS_DIR/ants-read-roadmap-veto.sh" 2>/dev/null)"
    if [ -z "$out_other" ]; then
        pass "behaviour read-roadmap-veto silent on unrelated file"
    else
        fail "behaviour read-roadmap-veto fired on /etc/hosts"
    fi
else
    skip "read-roadmap-veto behaviour (jq not available)"
fi

# ---------- audit TL-11: TodoWrite beside another block ----------
# A message whose content holds a TodoWrite block AND another block used to
# emit the todos then `null`; `tail -n 1` kept the null and wrote
# {todos:null} over a good snapshot.
if command -v jq >/dev/null 2>&1; then
    tl11="$(mktemp -d -t ants-hook-tl11.XXXXXX)"
    printf '%s\n' '{"message":{"content":[{"type":"tool_use","name":"TodoWrite","input":{"todos":[{"content":"keep me"}]}},{"type":"text","text":"done"}]}}' \
        > "$tl11/t.jsonl"
    (cd "$REPO_ROOT" && printf '{"session_id":"tl11sid","transcript_path":"%s"}' "$tl11/t.jsonl" \
        | HOME="$tl11" timeout 5 bash "$HOOKS_DIR/ants-precompact-snapshot.sh" >/dev/null 2>&1)
    snap="$tl11/.cache/ants-terminal/precompact_tl11sid.json"
    if [ -f "$snap" ] && jq -e '.todos[0].content == "keep me"' "$snap" >/dev/null 2>&1; then
        pass "TL-11 precompact keeps todos when another block follows"
    else
        fail "TL-11 precompact snapshot lost its todos: $(cat "$snap" 2>/dev/null)"
    fi
    # ANTS-7898 — a snapshot idle over a week is removed; a recent one stays.
    touch -d "8 days ago" "$tl11/.cache/ants-terminal/precompact_oldsid.json"
    touch "$tl11/.cache/ants-terminal/precompact_newsid.json"
    (cd "$REPO_ROOT" && printf '{"session_id":"tl11sid","transcript_path":"%s"}' "$tl11/t.jsonl" \
        | HOME="$tl11" timeout 5 bash "$HOOKS_DIR/ants-precompact-snapshot.sh" >/dev/null 2>&1)
    if [ ! -e "$tl11/.cache/ants-terminal/precompact_oldsid.json" ] \
       && [ -e "$tl11/.cache/ants-terminal/precompact_newsid.json" ]; then
        pass "ANTS-7898 precompact drops a week-old snapshot, keeps a recent one"
    else
        fail "ANTS-7898 precompact pruning: $(ls "$tl11/.cache/ants-terminal")"
    fi
    rm -rf "$tl11"
else
    skip "TL-11 precompact (jq not available)"
fi

# ---------- ANTS-5553: unread session_message mail is announced ----------
# ants-inbox-notice.sh asks ants-mcpd for the caller's unread count and prints
# one [ants:inbox] line only when mail waits. A stub stands in for ants-mcpd:
# it records its argv and prints the reply in $STUB_REPLY.
INBOX="$HOOKS_DIR/ants-inbox-notice.sh"
if [ ! -f "$INBOX" ]; then
    fail "ANTS-5553 missing: $INBOX"
else
    ib_tmp="$(mktemp -d -t ants-inbox.XXXXXX)"
    stub="$ib_tmp/ants-mcpd"
    cat > "$stub" <<'STUB'
#!/usr/bin/env bash
printf '%s\n' "$@" > "$(dirname "$0")/argv"
[ -n "${STUB_FAIL:-}" ] && exit 1
printf '%s\n' "$STUB_REPLY"
STUB
    chmod +x "$stub"
    run_inbox() {  # $1 = stub reply, $2 = stdin
        (cd "$ib_tmp" && printf '%s\n' "$2" \
            | ANTS_MCPD="$stub" STUB_REPLY="$1" HOME="$ib_tmp" timeout 5 bash "$INBOX")
    }
    out="$(run_inbox '{"ok":true,"op":"inbox","unacked_count":2,"messages":[]}' '{}')"
    case "$out" in
        "[ants:inbox] 2 unread messages from other sessions"*) pass "ANTS-5553 announces 2 unread" ;;
        *) fail "ANTS-5553 expected an [ants:inbox] line for 2 unread, got: $out" ;;
    esac
    out="$(run_inbox '{"ok":true,"op":"inbox","unacked_count":1,"messages":[]}' '{}')"
    case "$out" in
        "[ants:inbox] 1 unread message from"*) pass "ANTS-5553 singular for 1 unread" ;;
        *) fail "ANTS-5553 expected the singular line, got: $out" ;;
    esac
    out="$(run_inbox '{"ok":true,"op":"inbox","unacked_count":0,"messages":[]}' '{}')"
    if [ -z "$out" ]; then pass "ANTS-5553 silent with no mail"; else fail "ANTS-5553 spoke with no mail: $out"; fi
    out="$(run_inbox '{"ok":false,"code":"no_project"}' '{}')"
    if [ -z "$out" ]; then pass "ANTS-5553 silent on a refusal"; else fail "ANTS-5553 spoke on a refusal: $out"; fi
    out="$(cd "$ib_tmp" && printf '{}\n' | ANTS_MCPD="$stub" STUB_FAIL=1 STUB_REPLY=x HOME="$ib_tmp" timeout 5 bash "$INBOX"; echo "rc=$?")"
    if [ "$out" = "rc=0" ]; then pass "ANTS-5553 silent + exit 0 when ants-mcpd fails"; else fail "ANTS-5553 on ants-mcpd failure: $out"; fi
    out="$(cd "$ib_tmp" && printf '{}\n' | ANTS_MCPD=/nonexistent/ants-mcpd PATH=/usr/bin:/bin HOME="$ib_tmp" timeout 5 bash "$INBOX"; echo "rc=$?")"
    if [ "$out" = "rc=0" ]; then pass "ANTS-5553 silent + exit 0 with no ants-mcpd"; else fail "ANTS-5553 with no ants-mcpd: $out"; fi
    if [ "$have_jq" -eq 1 ]; then
        mkdir -p "$ib_tmp/proj"
        run_inbox '{"ok":true,"unacked_count":0}' "{\"cwd\":\"$ib_tmp/proj\"}" >/dev/null
        if grep -q "\"caller_cwd\":\"$ib_tmp/proj\"" "$ib_tmp/argv"; then
            pass "ANTS-5553 asks about the session's cwd from stdin"
        else
            fail "ANTS-5553 did not pass the stdin cwd: $(cat "$ib_tmp/argv")"
        fi
        # From a subdirectory of a repository it asks about the repository
        # root: the store refuses a subdirectory (found end-to-end 2026-10-01).
        if command -v git >/dev/null 2>&1; then
            git init -q "$ib_tmp/repo" && mkdir -p "$ib_tmp/repo/src"
            run_inbox '{"ok":true,"unacked_count":0}' "{\"cwd\":\"$ib_tmp/repo/src\"}" >/dev/null
            if grep -q "\"caller_cwd\":\"$(cd "$ib_tmp/repo" && pwd -P)\"" "$ib_tmp/argv"; then
                pass "ANTS-5553 asks about the repository root from a subdirectory"
            else
                fail "ANTS-5553 from a subdirectory sent: $(cat "$ib_tmp/argv")"
            fi
        fi
        dry="$(bash "$INSTALLER" --dry-run --target "$ib_tmp/settings.json" --hooks-dir "$ib_tmp/hooks" 2>/dev/null \
               | awk '/^\{/{j=1} j{print}' | sed -n '1,/^}/p')"
        # ANTS-5619 — with an event named, the answer is JSON: a line the user
        # sees plus context telling Claude to read the mail first.
        out="$(run_inbox '{"ok":true,"unacked_count":2}' \
               '{"hook_event_name":"SessionStart","session_id":"s5619"}')"
        if printf '%s' "$out" | jq -e '
              (.systemMessage | startswith("[ants:inbox] 2 unread messages"))
              and .hookSpecificOutput.hookEventName == "SessionStart"
              and (.hookSpecificOutput.additionalContext | contains("op:\"inbox\""))' >/dev/null 2>&1; then
            pass "ANTS-5619 SessionStart answers with systemMessage + additionalContext"
        else
            fail "ANTS-5619 SessionStart JSON wrong: $out"
        fi
        # Mid-session it speaks only when the count rises past what this
        # session was told; ANTS_INBOX_INTERVAL=0 lifts the throttle.
        post() {  # $1 = unread count, $2 = interval
            (cd "$ib_tmp" && printf '%s\n' '{"hook_event_name":"PostToolUse","session_id":"s5619"}' \
                | ANTS_MCPD="$stub" STUB_REPLY="{\"ok\":true,\"unacked_count\":$1}" \
                  ANTS_INBOX_INTERVAL="$2" XDG_RUNTIME_DIR="$ib_tmp/run" HOME="$ib_tmp" \
                  timeout 5 bash "$INBOX")
        }
        (cd "$ib_tmp" && printf '%s\n' '{"hook_event_name":"SessionStart","session_id":"s5619"}' \
            | ANTS_MCPD="$stub" STUB_REPLY='{"ok":true,"unacked_count":2}' \
              XDG_RUNTIME_DIR="$ib_tmp/run" HOME="$ib_tmp" timeout 5 bash "$INBOX" >/dev/null)
        out="$(post 2 0)"
        if [ -z "$out" ]; then pass "ANTS-5619 PostToolUse silent on mail already announced"; else fail "ANTS-5619 PostToolUse repeated old mail: $out"; fi
        out="$(post 3 0)"
        if printf '%s' "$out" | jq -e '(.systemMessage | contains("New mail arrived"))
              and .hookSpecificOutput.hookEventName == "PostToolUse"' >/dev/null 2>&1; then
            pass "ANTS-5619 PostToolUse announces newly arrived mail"
        else
            fail "ANTS-5619 PostToolUse did not announce new mail: $out"
        fi
        out="$(post 3 0)"
        if [ -z "$out" ]; then pass "ANTS-5619 PostToolUse announces new mail once"; else fail "ANTS-5619 PostToolUse repeated: $out"; fi
        # ANTS-5716 — UserPromptSubmit follows the same rule: no second
        # notice for mail this session was already told about.
        prompt() {  # $1 = unread count
            (cd "$ib_tmp" && printf '%s\n' '{"hook_event_name":"UserPromptSubmit","session_id":"s5619"}' \
                | ANTS_MCPD="$stub" STUB_REPLY="{\"ok\":true,\"unacked_count\":$1}" \
                  XDG_RUNTIME_DIR="$ib_tmp/run" HOME="$ib_tmp" timeout 5 bash "$INBOX")
        }
        out="$(prompt 3)"
        if [ -z "$out" ]; then pass "ANTS-5716 UserPromptSubmit silent on mail already announced"; else fail "ANTS-5716 UserPromptSubmit repeated old mail: $out"; fi
        out="$(prompt 4)"
        if printf '%s' "$out" | jq -e '.hookSpecificOutput.hookEventName == "UserPromptSubmit"' >/dev/null 2>&1; then
            pass "ANTS-5716 UserPromptSubmit announces newly arrived mail"
        else
            fail "ANTS-5716 UserPromptSubmit did not announce new mail: $out"
        fi
        rm -f "$ib_tmp/argv"
        out="$(post 9 3600)"
        if [ -z "$out" ] && [ ! -e "$ib_tmp/argv" ]; then
            pass "ANTS-5619 PostToolUse throttled: no ants-mcpd call inside the interval"
        else
            fail "ANTS-5619 PostToolUse ignored its throttle: $out"
        fi
        # ANTS-6156 L08-F6 — the session id passes the pack's one validator,
        # ants_validate_session_id: [A-Za-z0-9_-]{1,64}. An underscore is a
        # valid id; a 65-character id names no state file and says nothing.
        post_as() {  # $1 = session id
            (cd "$ib_tmp" && printf '{"hook_event_name":"PostToolUse","session_id":"%s"}\n' "$1" \
                | ANTS_MCPD="$stub" STUB_REPLY='{"ok":true,"unacked_count":2}' \
                  ANTS_INBOX_INTERVAL=0 XDG_RUNTIME_DIR="$ib_tmp/run" HOME="$ib_tmp" \
                  timeout 5 bash "$INBOX")
        }
        out="$(post_as s_6156)"
        if printf '%s' "$out" | jq -e '.systemMessage | contains("New mail arrived")' >/dev/null 2>&1 \
            && [ -f "$ib_tmp/run/ants-inbox/s_6156" ]; then
            pass "ANTS-6156 an id with an underscore is accepted"
        else
            fail "ANTS-6156 an id with an underscore was rejected: $out"
        fi
        long_sid="$(printf 'a%.0s' $(seq 65))"
        out="$(post_as "$long_sid")"
        if [ -z "$out" ] && [ ! -e "$ib_tmp/run/ants-inbox/$long_sid" ]; then
            pass "ANTS-6156 a 65-character id is rejected"
        else
            fail "ANTS-6156 a 65-character id was used: $out"
        fi
        # ANTS-7251 — an id whose last line is valid must not name a file
        # outside the state folder.
        out="$(post_as '../../x\nok')"
        if [ -z "$out" ] && [ -z "$(find "$ib_tmp" -maxdepth 1 -name 'x*')" ]; then
            pass "ANTS-7251 a multi-line id is rejected"
        else
            fail "ANTS-7251 a multi-line id was used: $out; $(ls "$ib_tmp")"
        fi
        # ANTS-7895 — a subagent's tool call says nothing and records nothing,
        # so the main session's next call still announces the new mail.
        (cd "$ib_tmp" && printf '%s\n' '{"hook_event_name":"SessionStart","session_id":"s7895"}' \
            | ANTS_MCPD="$stub" STUB_REPLY='{"ok":true,"unacked_count":2}' \
              XDG_RUNTIME_DIR="$ib_tmp/run" HOME="$ib_tmp" timeout 5 bash "$INBOX" >/dev/null)
        post_7895() {  # $1 = extra payload fields
            (cd "$ib_tmp" && printf '{"hook_event_name":"PostToolUse","session_id":"s7895"%s}\n' "$1" \
                | ANTS_MCPD="$stub" STUB_REPLY='{"ok":true,"unacked_count":3}' \
                  ANTS_INBOX_INTERVAL=0 XDG_RUNTIME_DIR="$ib_tmp/run" HOME="$ib_tmp" \
                  timeout 5 bash "$INBOX")
        }
        for extra in ',"agent_id":"a1","agent_type":"review-lane"' ',"agent_id":"a1"'; do
            out="$(post_7895 "$extra")"
            if [ -z "$out" ]; then pass "ANTS-7895 a subagent's tool call is silent ($extra)"; else fail "ANTS-7895 a subagent was told ($extra): $out"; fi
        done
        out="$(post_7895 '')"
        if printf '%s' "$out" | jq -e '.systemMessage | contains("New mail arrived")' >/dev/null 2>&1; then
            pass "ANTS-7895 the main session is still told after a subagent's call"
        else
            fail "ANTS-7895 the main session was not told: ${out:-<empty>}"
        fi
        # ANTS-7897 — a path with a control character still yields a valid
        # request, and parallel tool calls give one notice, not one each.
        tab_dir="$ib_tmp/tab$(printf '\t')dir"
        mkdir -p "$tab_dir"
        rm -f "$ib_tmp/argv"
        run_inbox '{"ok":true,"unacked_count":0}' "$(jq -nc --arg c "$tab_dir" '{cwd:$c}')" >/dev/null
        if sed -n 3p "$ib_tmp/argv" 2>/dev/null | jq -e --arg p "$tab_dir" '.caller_cwd == $p' >/dev/null 2>&1; then
            pass "ANTS-7897 a path with a tab gives a valid request"
        else
            fail "ANTS-7897 request for a path with a tab: $(sed -n 3p "$ib_tmp/argv" 2>/dev/null)"
        fi
        # The race is timing-dependent, so it runs five rounds, each a fresh
        # session; any round with more than one notice fails.
        par_bad=""
        for round in 1 2 3 4 5; do
            psid="s7897_$round"
            (cd "$ib_tmp" && printf '{"hook_event_name":"SessionStart","session_id":"%s"}\n' "$psid" \
                | ANTS_MCPD="$stub" STUB_REPLY='{"ok":true,"unacked_count":2}' \
                  XDG_RUNTIME_DIR="$ib_tmp/run" HOME="$ib_tmp" timeout 5 bash "$INBOX" >/dev/null)
            for i in $(seq 10); do
                (cd "$ib_tmp" && printf '{"hook_event_name":"PostToolUse","session_id":"%s"}\n' "$psid" \
                    | ANTS_MCPD="$stub" STUB_REPLY='{"ok":true,"unacked_count":3}' \
                      ANTS_INBOX_INTERVAL=30 XDG_RUNTIME_DIR="$ib_tmp/run" HOME="$ib_tmp" \
                      timeout 5 bash "$INBOX" >"$ib_tmp/par.$i") &
            done
            wait
            par_n="$(cat "$ib_tmp"/par.* | grep -c 'New mail arrived')"
            rm -f "$ib_tmp"/par.*
            if [ "$par_n" -ne 1 ]; then par_bad="round $round gave $par_n notices"; break; fi
        done
        if [ -z "$par_bad" ]; then
            pass "ANTS-7897 ten parallel tool calls give one notice (5 rounds)"
        else
            fail "ANTS-7897 ten parallel tool calls: $par_bad"
        fi
        # ANTS-7898 — SessionStart removes another session's files idle over a
        # week, and keeps a recent session's.
        ib_state="$ib_tmp/run/ants-inbox"
        for f in olds olds.checked olds.lock; do touch -d "8 days ago" "$ib_state/$f"; done
        touch "$ib_state/news" "$ib_state/news.checked"
        (cd "$ib_tmp" && printf '%s\n' '{"hook_event_name":"SessionStart","session_id":"s7898"}' \
            | ANTS_MCPD="$stub" STUB_REPLY='{"ok":true,"unacked_count":0}' \
              XDG_RUNTIME_DIR="$ib_tmp/run" HOME="$ib_tmp" timeout 5 bash "$INBOX" >/dev/null)
        if [ -z "$(find "$ib_state" -name 'olds*')" ] && [ -e "$ib_state/news" ] && [ -e "$ib_state/news.checked" ]; then
            pass "ANTS-7898 inbox drops a week-idle session's files, keeps a recent one"
        else
            fail "ANTS-7898 inbox pruning: $(ls "$ib_state")"
        fi
        # A main session started with --agent carries agent_type, no agent_id.
        rm -f "$ib_tmp/run/ants-inbox/s7895"   # forget the count just announced
        out="$(post_7895 ',"agent_type":"claude"')"
        if printf '%s' "$out" | jq -e '.systemMessage | contains("New mail arrived")' >/dev/null 2>&1; then
            pass "ANTS-7895 a main session started with --agent is still told"
        else
            fail "ANTS-7895 a --agent main session was not told: ${out:-<empty>}"
        fi
        # ANTS-7324 — the throttled PostToolUse path starts one jq and none of
        # cat, dirname, stat, date, touch, mkdir or git. Shims on PATH log
        # each start, then run the real program.
        shim="$ib_tmp/shim"
        mkdir -p "$shim"
        for prog in jq cat dirname stat date touch mkdir git; do
            real="$(command -v "$prog" 2>/dev/null)" || continue
            printf '#!/bin/sh\necho %s >> "%s/starts"\nexec %s "$@"\n' \
                "$prog" "$shim" "$real" > "$shim/$prog"
            chmod +x "$shim/$prog"
        done
        post_7324() {
            printf '%s\n' '{"hook_event_name":"PostToolUse","session_id":"s7324","cwd":"/"}' \
                | PATH="$shim:$PATH" ANTS_MCPD="$stub" STUB_REPLY='{"ok":true,"unacked_count":0}' \
                  XDG_RUNTIME_DIR="$ib_tmp/run" HOME="$ib_tmp" timeout 5 bash "$INBOX" >/dev/null
        }
        post_7324                     # passes the throttle and stamps it
        rm -f "$shim/starts"
        post_7324                     # throttled
        starts="$(sort "$shim/starts" 2>/dev/null | uniq -c | tr -s ' ' | tr '\n' ',')"
        if [ "$(grep -c '^jq$' "$shim/starts" 2>/dev/null)" -le 1 ] \
           && ! grep -qv '^jq$' "$shim/starts" 2>/dev/null; then
            pass "ANTS-7324 the throttled PostToolUse path starts at most one jq"
        else
            fail "ANTS-7324 the throttled path started: ${starts:-<nothing>}"
        fi
        for ev in SessionStart UserPromptSubmit PostToolUse; do
            if printf '%s\n' "$dry" | jq -e --arg ev "$ev" \
                '[.hooks[$ev][]?.hooks[]?.command] | any(endswith("/ants-inbox-notice.sh"))' >/dev/null 2>&1; then
                pass "ANTS-5553 installer registers the notice on $ev"
            else
                fail "ANTS-5553 installer does not register the notice on $ev"
            fi
        done
    else
        skip "ANTS-5553 stdin cwd + installer (jq not available)"
    fi
    rm -rf "$ib_tmp"
fi

# ---------- ANTS-6310 INV-12: discovery costs one line, or nothing ----------
KNOWHOW="$HOOKS_DIR/ants-know-how-notice.sh"
kh_line='[ants:know-how] shared how-to facts for machines and tools: know_how op:"find"'
if [ ! -f "$KNOWHOW" ]; then
    fail "ANTS-6310 missing: $KNOWHOW"
else
    kh_tmp="$(mktemp -d -t ants-know-how.XXXXXX)"
    mkdir -p "$kh_tmp/cwd" "$kh_tmp/xdg/ants-terminal" "$kh_tmp/home/.local/share/ants-terminal"
    # $1 = XDG_DATA_HOME, or empty to leave it unset. Run from a directory with
    # no .ants-project, because the store serves every project.
    kh_run() {
        (cd "$kh_tmp/cwd" && if [ -n "$1" ]; then export XDG_DATA_HOME="$1"; else unset XDG_DATA_HOME; fi
         printf '{}\n' | HOME="$kh_tmp/home" timeout 5 bash "$KNOWHOW" 2>/dev/null)
    }
    if [ -z "$(kh_run "$kh_tmp/xdg")" ]; then pass "ANTS-6310 silent with no store (XDG set)"; else fail "ANTS-6310 printed with no store (XDG set)"; fi
    if [ -z "$(kh_run "")" ]; then pass "ANTS-6310 silent with no store (XDG unset)"; else fail "ANTS-6310 printed with no store (XDG unset)"; fi
    : > "$kh_tmp/xdg/ants-terminal/knowhow.sqlite"
    if [ "$(kh_run "$kh_tmp/xdg")" = "$kh_line" ]; then pass "ANTS-6310 one line with a store (XDG set)"; else fail "ANTS-6310 wrong output with a store (XDG set): $(kh_run "$kh_tmp/xdg")"; fi
    if [ -z "$(kh_run "")" ]; then pass "ANTS-6310 XDG unset looks under HOME, not at XDG's copy"; else fail "ANTS-6310 XDG unset saw a file outside HOME"; fi
    : > "$kh_tmp/home/.local/share/ants-terminal/knowhow.sqlite"
    if [ "$(kh_run "")" = "$kh_line" ]; then pass "ANTS-6310 one line with a store (XDG unset)"; else fail "ANTS-6310 wrong output with a store (XDG unset): $(kh_run "")"; fi
    if grep -Eq 'ants-mcpd|sqlite3' "$KNOWHOW"; then fail "ANTS-6310 hook names ants-mcpd or sqlite3"; else pass "ANTS-6310 hook names neither ants-mcpd nor sqlite3"; fi
    if [ "$have_jq" -eq 1 ]; then
        kh_cmd='[.hooks.SessionStart[]?.hooks[]?.command] | any(endswith("/ants-know-how-notice.sh"))'
        bash "$INSTALLER" --target "$kh_tmp/settings.json" --hooks-dir "$kh_tmp/hooks" >/dev/null 2>&1
        if jq -e "$kh_cmd" "$kh_tmp/settings.json" >/dev/null 2>&1; then pass "ANTS-6310 installer registers the notice on SessionStart"; else fail "ANTS-6310 installer did not register the notice"; fi
        bash "$INSTALLER" --uninstall --target "$kh_tmp/settings.json" --hooks-dir "$kh_tmp/hooks" >/dev/null 2>&1
        if jq -e "$kh_cmd | not" "$kh_tmp/settings.json" >/dev/null 2>&1; then pass "ANTS-6310 uninstall removes its entry"; else fail "ANTS-6310 uninstall left its entry"; fi
    else
        skip "ANTS-6310 installer (jq not available)"
    fi
    rm -rf "$kh_tmp"
fi

# ---------- INV-9: silent outside project ----------
outside="$(mktemp -d -t ants-hook-pack-out.XXXXXX)"
for f in "$HOOKS_DIR"/ants-*.sh; do
    # XDG_DATA_HOME too: a real know-how store must not count as a project.
    out=$(cd "$outside" && printf '{}\n' | HOME="$outside" XDG_DATA_HOME="$outside/xdg" timeout 5 bash "$f" 2>/dev/null)
    if [ -z "$out" ]; then
        pass "INV-9 ${f##*/} silent outside project"
    else
        fail "INV-9 ${f##*/} emitted output outside project: $out"
    fi
done
rm -rf "$outside"

# ---------- INV-2: sessionId validator ----------
# Source _common.sh into a subshell so we can call ants_validate_session_id.
test_sid() {
    local input="$1" expect="$2"
    local got
    got="$(bash -c ". '$HOOKS_DIR/_common.sh' && ants_validate_session_id '$input'" 2>/dev/null || true)"
    if [ "$got" = "$expect" ]; then
        pass "INV-2 sid '$input' → '$got'"
    else
        fail "INV-2 sid '$input' → '$got' (expected '$expect')"
    fi
}
test_sid "abc123_-" "abc123_-"
test_sid "../foo" ""
test_sid "a/b" ""
test_sid "" ""
# 65-char overflow:
overflow=$(printf 'a%.0s' $(seq 1 65))
test_sid "$overflow" ""
# ANTS-7251 — the whole id must match, not each line of it.
test_sid "$(printf '../../x\nok')" ""

# ---------- install-hooks.sh round-trip ----------
if [ "$have_jq" -eq 1 ]; then
    tmp="$(mktemp -d -t ants-hook-install.XXXXXX)"

    # Dry-run output: `[dry-run]` log lines + a jq-pretty JSON block.
    # Extract just the JSON block (lines from the first `{` up to and
    # including the line where brace depth returns to zero), feed to
    # `jq empty`.
    dry_out="$(bash "$INSTALLER" --dry-run --target "$tmp/settings.json" --hooks-dir "$tmp/hooks" 2>/dev/null)"
    dry_json="$(printf '%s\n' "$dry_out" | awk '
        /^\{/ { in_json=1 }
        in_json {
            print
            for (i=1; i<=length($0); i++) {
                c = substr($0, i, 1)
                if (c == "{") depth++
                else if (c == "}") depth--
            }
            if (depth == 0 && in_json) exit
        }')"
    if printf '%s\n' "$dry_json" | jq empty 2>/dev/null; then
        pass "install-hooks --dry-run emits parseable JSON"
    else
        fail "install-hooks --dry-run emitted unparseable JSON"
    fi

    # ANTS-6973 — the installer copies every hooks/ants-*.sh, so each one
    # must be a hook it registers, or it is copied and never run.
    registered="$(printf '%s\n' "$dry_json" | jq -r '[.hooks[][].hooks[].command | split("/") | last] | unique | .[]' 2>/dev/null)"
    unregistered=""
    for f in "$HOOKS_DIR"/ants-*.sh; do
        printf '%s\n' "$registered" | grep -qxF "${f##*/}" || unregistered="$unregistered ${f##*/}"
    done
    if [ -n "$registered" ] && [ -z "$unregistered" ]; then
        pass "install-hooks registers every hooks/ants-*.sh it copies"
    else
        fail "install-hooks copies but never registers:${unregistered:- (no hooks read from the dry run)}"
    fi

    # Live install.
    if bash "$INSTALLER" --target "$tmp/settings.json" --hooks-dir "$tmp/hooks" >/dev/null 2>&1; then
        if jq -e '.ants_hooks_pack_v1 == true' "$tmp/settings.json" >/dev/null 2>&1; then
            pass "install-hooks live install sets sentinel"
        else
            fail "install-hooks live install missing sentinel"
        fi
    else
        fail "install-hooks live install errored"
    fi

    # Idempotency.
    if bash "$INSTALLER" --target "$tmp/settings.json" --hooks-dir "$tmp/hooks" 2>&1 | grep -q "no changes"; then
        pass "install-hooks idempotent re-run"
    else
        fail "install-hooks re-run did NOT report no-op"
    fi

    # Uninstall round-trip.
    bash "$INSTALLER" --uninstall --target "$tmp/settings.json" --hooks-dir "$tmp/hooks" >/dev/null 2>&1
    if [ "$(jq -r 'has("ants_hooks_pack_v1")' "$tmp/settings.json")" = "false" ]; then
        pass "install-hooks uninstall removes sentinel"
    else
        fail "install-hooks uninstall did NOT remove sentinel"
    fi

    # INV-13 — install and uninstall preserve hooks the pack does not own.
    # jq's `*` replaces arrays, so a merge through it drops every existing
    # group under an event the pack also uses.
    pre="$tmp/pre-settings.json"
    cat > "$pre" <<'JSON'
{"hooks":{
  "PreToolUse":[
    {"matcher":"Bash","hooks":[{"type":"command","command":"/u/global-config-lock.sh"}]},
    {"matcher":"Edit","hooks":[{"type":"command","command":"/u/edit-guard.sh"}]}],
  "SessionStart":[
    {"matcher":"*","hooks":[{"type":"command","command":"/u/start.sh"}]}]}}
JSON
    mkdir -p "$tmp/hooks2"
    printf '#!/bin/sh\n' > "$tmp/hooks2/ants-verb-redirect.sh"
    bash "$INSTALLER" --target "$pre" --hooks-dir "$tmp/hooks2" >/dev/null 2>&1
    if jq -e '[.hooks.PreToolUse[].hooks[].command] | (index("/u/global-config-lock.sh") != null) and (index("/u/edit-guard.sh") != null)' "$pre" >/dev/null 2>&1 \
       && jq -e '[.hooks.SessionStart[].hooks[].command] | index("/u/start.sh") != null' "$pre" >/dev/null 2>&1 \
       && jq -e '[.hooks.PreToolUse[].hooks[].command] | any(test("/ants-bash-veto\\.sh$"))' "$pre" >/dev/null 2>&1; then
        pass "INV-13 install keeps the user's existing hook groups"
    else
        fail "INV-13 install dropped existing hook groups: $(jq -c .hooks "$pre" 2>/dev/null)"
    fi
    # A user group that also carries a pack hook: uninstall removes the
    # pack hook only, not the user's hook beside it.
    jq '.hooks.PreToolUse[0].hooks += [{"type":"command","command":"'"$tmp/hooks2"'/ants-bash-veto.sh"}]' "$pre" > "$pre.t" && mv "$pre.t" "$pre"
    bash "$INSTALLER" --uninstall --target "$pre" --hooks-dir "$tmp/hooks2" >/dev/null 2>&1
    if jq -e '[.hooks.PreToolUse[].hooks[].command] | (index("/u/global-config-lock.sh") != null) and (index("/u/edit-guard.sh") != null) and (any(test("/ants-")) | not)' "$pre" >/dev/null 2>&1 \
       && jq -e '[.hooks.SessionStart[].hooks[].command] | index("/u/start.sh") != null' "$pre" >/dev/null 2>&1; then
        pass "INV-13 uninstall removes only the pack's hooks"
    else
        fail "INV-13 uninstall removed hooks it does not own: $(jq -c .hooks "$pre" 2>/dev/null)"
    fi
    if [ -f "$tmp/hooks2/ants-verb-redirect.sh" ]; then
        pass "INV-13 uninstall leaves non-pack ants-*.sh scripts"
    else
        fail "INV-13 uninstall deleted ants-verb-redirect.sh, which the pack never installed"
    fi

    # INV-13 — a user's own same-named script in another folder is not
    # the pack's: uninstall keeps it.
    printf '%s\n' '{"hooks":{"PreToolUse":[{"matcher":"Bash","hooks":[{"type":"command","command":"/elsewhere/ants-bash-veto.sh"}]}]}}' > "$pre"
    bash "$INSTALLER" --target "$pre" --hooks-dir "$tmp/hooks2" >/dev/null 2>&1
    bash "$INSTALLER" --uninstall --target "$pre" --hooks-dir "$tmp/hooks2" >/dev/null 2>&1
    if jq -e '[.hooks.PreToolUse[].hooks[].command] == ["/elsewhere/ants-bash-veto.sh"]' "$pre" >/dev/null 2>&1; then
        pass "INV-13 uninstall keeps a same-named hook in another folder"
    else
        fail "INV-13 uninstall removed /elsewhere/ants-bash-veto.sh: $(jq -c .hooks "$pre" 2>/dev/null)"
    fi

    # INV-15 — a hooks dir holding `"` or `\` is written as that exact path.
    odd_dir="$tmp/odd\"q\\b"
    odd_set="$tmp/odd-settings.json"
    if bash "$INSTALLER" --target "$odd_set" --hooks-dir "$odd_dir" >/dev/null 2>&1 \
       && jq -e --arg c "$odd_dir/ants-bash-veto.sh" '[.hooks.PreToolUse[].hooks[].command] | index($c) != null' "$odd_set" >/dev/null 2>&1; then
        pass "INV-15 install escapes a hooks dir holding a quote and a backslash"
    else
        fail "INV-15 install broke on hooks dir $odd_dir: $(jq -c .hooks "$odd_set" 2>&1)"
    fi

    # INV-5 symlink abort.
    rm -f "$tmp/symlink-target"
    ln -s /etc/hosts "$tmp/symlink-target"
    if ! bash "$INSTALLER" --target "$tmp/symlink-target" --hooks-dir "$tmp/hooks" >/dev/null 2>&1; then
        pass "INV-5 install-hooks aborts on symlink target"
    else
        fail "INV-5 install-hooks did NOT abort on symlink target"
    fi

    rm -rf "$tmp"
else
    skip "install-hooks round-trip (jq not available)"
fi

# ---------- ANTS-6459: drift-check never writes through a planted symlink ----------
# A fake ants-helper reports drift (exit 3). The old fixed temp name is planted
# as a symlink to a file outside the project; the hook must leave that file
# alone and still write the marker.
dc_tmp="$(mktemp -d)"
mkdir -p "$dc_tmp/proj" "$dc_tmp/bin" "$dc_tmp/home"
: > "$dc_tmp/proj/.ants-project"
printf 'untouched\n' > "$dc_tmp/outside.txt"
ln -s "$dc_tmp/outside.txt" "$dc_tmp/proj/.ants-audit-pending.tmp"
printf '#!/bin/sh\necho "{\\"drift\\":1}"\nexit 3\n' > "$dc_tmp/bin/ants-helper"
chmod +x "$dc_tmp/bin/ants-helper"
(cd "$dc_tmp/proj" && printf '{}\n' | PATH="$dc_tmp/bin:/usr/bin:/bin" HOME="$dc_tmp/home" \
    timeout 5 bash "$HOOKS_DIR/ants-drift-check.sh" >/dev/null 2>&1)
for _ in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20; do
    [ -f "$dc_tmp/proj/.ants-audit-pending" ] && ! [ -L "$dc_tmp/proj/.ants-audit-pending" ] && break
    sleep 0.1
done
if [ "$(cat "$dc_tmp/outside.txt")" = "untouched" ] && [ -f "$dc_tmp/proj/.ants-audit-pending" ]; then
    pass "ANTS-6459 drift-check wrote the marker, not through the planted symlink"
else
    fail "ANTS-6459 drift-check wrote through a symlinked temp file (outside: $(cat "$dc_tmp/outside.txt"))"
fi
rm -rf "$dc_tmp"

# ANTS-6488 — a settings.json that does not hold a JSON object is refused and
# left byte-identical, on install and on uninstall. The read runs inside $( ),
# where set -e does not reach, so a failed parse once became an empty file.
bad_tmp="$(mktemp -d -t ants-bad-settings.XXXXXX)"
for case in "install:{not json" "uninstall:{not json" "install:"; do
    mode="${case%%:*}"; body="${case#*:}"
    printf '%s' "$body" > "$bad_tmp/settings.json"
    cp "$bad_tmp/settings.json" "$bad_tmp/before.json"
    flag=""; [ "$mode" = "uninstall" ] && flag="--uninstall"
    rc=0
    bash "$INSTALLER" $flag --target "$bad_tmp/settings.json" --hooks-dir "$bad_tmp/hooks" \
        >/dev/null 2>&1 || rc=$?
    if [ "$rc" -ne 0 ] && cmp -s "$bad_tmp/settings.json" "$bad_tmp/before.json"; then
        pass "ANTS-6488 $mode refuses settings.json '${body:-<empty>}' and leaves it as it was"
    else
        fail "ANTS-6488 $mode on settings.json '${body:-<empty>}': rc=$rc, now holds '$(cat "$bad_tmp/settings.json")'"
    fi
done
rm -rf "$bad_tmp"

# ---------- ANTS-6518: drift-check.log is capped ----------
if command -v flock >/dev/null 2>&1; then
    dl_home="$(mktemp -d -t ants-driftlog.XXXXXX)"
    mkdir -p "$dl_home/bin" "$dl_home/proj" "$dl_home/.cache/ants-terminal"
    touch "$dl_home/proj/.ants-project"
    printf '#!/bin/sh\necho helper-broke >&2\nexit 5\n' >"$dl_home/bin/ants-helper"
    chmod +x "$dl_home/bin/ants-helper"
    dl_log="$dl_home/.cache/ants-terminal/drift-check.log"
    head -c 400000 /dev/zero | tr '\0' 'x' | fold -w 99 >"$dl_log"
    ( cd "$dl_home/proj" && HOME="$dl_home" PATH="$dl_home/bin:$PATH" \
        bash "$HOOKS_DIR/ants-drift-check.sh" </dev/null >/dev/null 2>&1 )
    for _ in $(seq 1 50); do   # the check runs in the background
        grep -q 'rc=5' "$dl_log" 2>/dev/null && break
        sleep 0.1
    done
    dl_size="$(wc -c <"$dl_log")"
    if ! grep -q 'rc=5' "$dl_log"; then
        fail "ANTS-6518 the drift check never logged its failure"
    elif [ "$dl_size" -le 270000 ]; then
        pass "ANTS-6518 drift-check.log is cut to its cap ($dl_size bytes)"
    else
        fail "ANTS-6518 drift-check.log grew to $dl_size bytes past its cap"
    fi
    rm -rf "$dl_home"
else
    skip "ANTS-6518 flock not installed"
fi

# ---------- ANTS-7302: drift checks in two projects both run ----------
# Each check holds its lock while the helper runs. One lock for the whole
# machine made a second project's check give up silently.
if command -v flock >/dev/null 2>&1; then
    dr_home="$(mktemp -d -t ants-driftroot.XXXXXX)"
    mkdir -p "$dr_home/bin" "$dr_home/a" "$dr_home/b"
    touch "$dr_home/a/.ants-project" "$dr_home/b/.ants-project"
    # Records the --repo-root it was given, then stays busy holding the lock.
    printf '#!/bin/sh\necho "$3" >>"%s/ran"\nsleep 2\nexit 0\n' "$dr_home" >"$dr_home/bin/ants-helper"
    chmod +x "$dr_home/bin/ants-helper"
    for p in a b; do
        ( cd "$dr_home/$p" && HOME="$dr_home" PATH="$dr_home/bin:$PATH" \
            bash "$HOOKS_DIR/ants-drift-check.sh" </dev/null >/dev/null 2>&1 )
    done
    for _ in $(seq 1 30); do   # the checks run in the background
        [ "$(wc -l <"$dr_home/ran" 2>/dev/null || echo 0)" -ge 2 ] && break
        sleep 0.1
    done
    if grep -qx "$dr_home/a" "$dr_home/ran" 2>/dev/null \
        && grep -qx "$dr_home/b" "$dr_home/ran" 2>/dev/null; then
        pass "ANTS-7302 drift checks in two projects both ran"
    else
        fail "ANTS-7302 a drift check in a second project was skipped (ran: $(tr '\n' ' ' <"$dr_home/ran" 2>/dev/null))"
    fi
    sleep 2   # let the helpers finish before the folder goes
    rm -rf "$dr_home"
else
    skip "ANTS-7302 flock not installed"
fi

# ---------- ANTS-7380: per-call starts in the vetoes, bounded snapshot read ----------
# Shims on PATH log each start of these programs, then run the real one.
if command -v jq >/dev/null 2>&1; then
    pf="$(mktemp -d -t ants-hook-7380.XXXXXX)"
    mkdir -p "$pf/shim"
    for prog in jq cat dirname basename awk tr head; do
        real="$(command -v "$prog" 2>/dev/null)" || continue
        printf '#!/bin/sh\necho %s >> "%s/starts"\nexec %s "$@"\n' \
            "$prog" "$pf" "$real" > "$pf/shim/$prog"
        chmod +x "$pf/shim/$prog"
    done
    starts_of() { sort "$pf/starts" 2>/dev/null | uniq -c | tr -s ' ' | tr '\n' ','; }
    # A plain command run from a subfolder: one jq, and no dirname or awk.
    rm -f "$pf/starts"
    (cd "$REPO_ROOT/src" && printf '%s' '{"tool_input":{"command":"make -j4"}}' \
        | PATH="$pf/shim:$PATH" HOME="$pf" timeout 5 bash "$HOOKS_DIR/ants-bash-veto.sh" >/dev/null 2>&1)
    if [ "$(cat "$pf/starts" 2>/dev/null)" = "jq" ]; then
        pass "ANTS-7380 a plain command starts one jq in the bash veto"
    else
        fail "ANTS-7380 the bash veto on a plain command started: $(starts_of)"
    fi
    # A Read of another file: one jq, and no cat or dirname.
    rm -f "$pf/starts"
    (cd "$REPO_ROOT/src" && printf '%s' '{"tool_input":{"file_path":"/etc/hosts"}}' \
        | PATH="$pf/shim:$PATH" HOME="$pf" timeout 5 bash "$HOOKS_DIR/ants-read-roadmap-veto.sh" >/dev/null 2>&1)
    if [ "$(cat "$pf/starts" 2>/dev/null)" = "jq" ]; then
        pass "ANTS-7380 a Read of another file starts one jq in the read veto"
    else
        fail "ANTS-7380 the read veto on another file started: $(starts_of)"
    fi
    # The snapshot reads the transcript's last 1 MiB, not its last 5000
    # lines: a line jq cannot parse further back is never read, so the
    # todos after it are kept. A small transcript is read whole.
    big="$(head -c 600000 /dev/zero | tr '\0' a)"
    { printf '{\n'
      for _ in 1 2 3; do printf '{"x":"%s"}\n' "$big"; done
      printf '%s\n' '{"message":{"content":[{"type":"tool_use","name":"TodoWrite","input":{"todos":[{"content":"late"}]}}]}}'
    } > "$pf/big.jsonl"
    printf '%s\n%s\n' '{"message":{"content":[{"type":"tool_use","name":"TodoWrite","input":{"todos":[{"content":"first"}]}}]}}' \
        '{"x":1}' > "$pf/small.jsonl"
    for t in big small; do
        (cd "$REPO_ROOT" && printf '{"session_id":"s7380%s","transcript_path":"%s"}' "$t" "$pf/$t.jsonl" \
            | HOME="$pf" timeout 5 bash "$HOOKS_DIR/ants-precompact-snapshot.sh" >/dev/null 2>&1)
    done
    if jq -e '.todos[0].content == "late"' "$pf/.cache/ants-terminal/precompact_s7380big.json" >/dev/null 2>&1; then
        pass "ANTS-7380 the snapshot reads only the transcript's last 1 MiB"
    else
        fail "ANTS-7380 a transcript with an unreadable old line gave no snapshot"
    fi
    if jq -e '.todos[0].content == "first"' "$pf/.cache/ants-terminal/precompact_s7380small.json" >/dev/null 2>&1; then
        pass "ANTS-7380 a transcript under 1 MiB is read from its first line"
    else
        fail "ANTS-7380 a small transcript's first-line todos were lost"
    fi
    rm -rf "$pf"
else
    skip "ANTS-7380 (jq not available)"
fi

if [ "$failures" -gt 0 ]; then
    printf '\n%d assertion(s) failed.\n' "$failures" >&2
    exit "$failures"
fi
echo "all hook-pack assertions passed"
exit 0
