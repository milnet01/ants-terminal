#!/usr/bin/env bash
# THE CI GATE. One list of steps, run in two places.
#
# The pre-push hook runs this file. A CI workflow, where the project has one,
# CALLS it too and restates none of it. That is the whole point
# (`local-gate.md` § 3): two lists of steps drift the first time someone edits
# one of them, and the drift surfaces as a red build on a push — which is
# exactly what running locally was meant to prevent. A hand-written mirror is
# correct on the day it is written and wrong after.
#
# So: to change what CI does, change THIS FILE. Never add a step to the
# workflow.
#
# Usage:
#   ./scripts/local-ci.sh           the full gate
#   ./scripts/local-ci.sh --docs    the checks that do not need a build
#   ./scripts/local-ci.sh --docs-glob   print what counts as documentation
#   ./scripts/local-ci.sh --step NAME   run the step named NAME and no other
#   ./scripts/local-ci.sh [--step NAME] --at REV
#                                   run over the commit REV, in a throwaway
#                                   worktree, using THIS script's steps
#
# --step and --at exist to prove a fix red-first: run the one check against the
# commit before the fix and watch it fail. --at copies this script into the old
# checkout, because the old commit's own copy may not know these options. Only a
# command run through run() or need() is held back by --step; anything else in
# the script runs every time.
#
# WHY --docs EXISTS, AND WHY IT IS NOT A SKIP. Rebuilding and re-testing to fix
# a prose typo is how a person learns to reach for --no-verify. So --docs omits
# only the legs that need a compiler or a full environment, and NOTHING ELSE:
# every check that can run without one runs in both modes. A mode cheaper than
# the pipeline is fine; a mode that checks LESS of what the pipeline checks is
# a green that lies. The pre-push hook selects it on a documentation-only push.
set -Eeuo pipefail
cd "$(dirname "$0")/.."

# The one definition of what counts as documentation. setup-hooks.sh copies it
# into git config (`ants.gate.docsGlob`), and the pre-push hook reads that
# copy. After editing it, re-run ./scripts/setup-hooks.sh in every clone.
DOCS_GLOB='docs/*|*.md|LICENSE'

# Tool versions, or names where the runner supplies the version, are pinned
# HERE, and a CI workflow installs them from here. A
# version pinned only in the workflow is a second copy: this script would take
# whatever happened to be on PATH, so the same commit could pass locally and
# fail on GitHub. Measured case: ruff's default rule set changed between
# releases, so an unpinned run enforces a different set on each machine.
# RUFF_VERSION='0.16.8'
# [[ ${1:-} == --ruff-version ]] && { printf '%s\n' "$RUFF_VERSION"; exit 0; }

if [[ ${1:-} == --docs-glob ]]; then printf '%s\n' "$DOCS_GLOB"; exit 0; fi

DOCS_ONLY=0 ONLY='' AT=''
while (( $# )); do
    case $1 in
        --docs) DOCS_ONLY=1 ;;
        --step) ONLY=${2:-}; [[ -n $ONLY ]] || { echo 'local-ci: --step needs a step name' >&2; exit 2; }; shift ;;
        --at)   AT=${2:-};   [[ -n $AT ]]   || { echo 'local-ci: --at needs a revision' >&2; exit 2; }; shift ;;
        *) printf 'local-ci: unknown option %s\n' "$1" >&2; exit 2 ;;
    esac
    shift
done
if (( DOCS_ONLY )) && [[ -n $ONLY ]]; then
    echo 'local-ci: --docs and --step do not combine; --step already picks the checks' >&2
    exit 2
fi

# --at: check REV out somewhere else and run this script there (local-gate.md
# § 5.1 for why not /tmp, and why the cleanup is a function).
if [[ -n $AT ]]; then
    rev=$(git rev-parse --verify --quiet "$AT^{commit}") ||
        { printf 'local-ci: --at %s is not a commit\n' "$AT" >&2; exit 2; }
    cache=${XDG_CACHE_HOME:-$HOME/.cache}/local-ci-at
    mkdir -p "$cache"
    tree=$(mktemp -d "$cache/tmp.XXXXXX")
    # shellcheck disable=SC2329  # called by the trap below
    cleanup() { git worktree remove --force "$tree" 2>/dev/null || rm -rf -- "$tree"; git worktree prune 2>/dev/null; return 0; }
    trap cleanup EXIT
    git worktree add --detach --quiet "$tree" "$rev"
    self="scripts/${0##*/}"
    mkdir -p "$tree/scripts"
    cp -- "$self" "$tree/$self"
    args=()
    [[ -n $ONLY ]] && args=(--step "$ONLY")
    (( DOCS_ONLY )) && args=(--docs)
    printf 'local-ci: running over %s (%s)\n' "$AT" "${rev:0:12}" >&2
    rc=0
    ( cd "$tree" && "./$self" "${args[@]}" ) || rc=$?   # a RELATIVE path, so it stays there
    exit "$rc"
fi

# ── Have you filled anything in yet? ────────────────────────────────────────
# SET THIS TO 1 once the steps below run at least one real check. Until then
# this script reports honestly that it verified nothing.
#
# Why it exists: as shipped, every step below is a commented example, so the
# script ran nothing and printed "all checks passed". A gate that cannot fail
# is worse than no gate — it spends the attention that would have caught the
# defect, and the machine-wide pre-push hook reports its exit 0 as a pass.
# Measured 2026-09-26 on a fresh scaffold.
CONFIGURED=0

STEP='' STEPS=() MATCHED=0 RAN=0
# selected: is the current step one this run executes? Every step, unless --step.
selected() { [[ -z $ONLY || $STEP == "$ONLY" ]]; }
step() {
    STEP=$1 STEPS+=("$1")
    selected || return 0
    [[ -n $ONLY ]] && MATCHED=1
    printf '\n=== %s ===\n' "$1" >&2
}

# A check whose tool is absent SAYS SO and is never silently dropped: a check
# that did not run must not look like one that passed. `need X && run ...`
# skips that step and the gate goes on; finish() then names every skip, and
# declares it to the pre-push hook or fails (`local-gate.md` § 7.1).
SKIPPED=()
need() {
    selected || return 1
    command -v "$1" >/dev/null 2>&1 && return 0
    printf 'local-ci: %s is not installed — that check did NOT run\n' "$1" >&2
    SKIPPED+=("$STEP ($1 not installed)")
    return 1
}

# The last word of every run. A skip is declared where the hook asked for it
# (ANTS_GATE_SKIPPED), and fails the run where nothing can hear it.
finish() {
    local s
    (( ${#SKIPPED[@]} )) || { [[ -z ${1:-} ]] || printf '%s\n' "$1" >&2; exit 0; }
    printf '\nlocal-ci: these checks did NOT run:\n' >&2
    printf '  %s\n' "${SKIPPED[@]}" >&2
    if [[ -n ${ANTS_GATE_SKIPPED:-} ]]; then
        for s in "${SKIPPED[@]}"; do printf '%s\n' "$s" >>"$ANTS_GATE_SKIPPED"; done
        exit 0
    fi
    exit 1
}

# run NAME CMD... — one line for a green step, the log's tail for a red one.
# The full output goes to .git/local-ci/NAME.log, so nothing is lost; a full
# run's output cost each agent session that pushed (CFG-0776). On CI it
# streams, so the workflow's own log keeps everything. A red step still
# stops the gate.
#
# The log lives in the main .git, so it outlives the pre-push hook's
# throwaway worktree. Each run writes its own file and renames it into place
# at the end, so two gates at once never mix their output.
LOG_DIR="$(git rev-parse --path-format=absolute --git-common-dir 2>/dev/null || echo .)/local-ci"
run() {
    local name=$1 log tmp rc=0
    shift
    selected || return 0
    RAN=1
    if [[ ${CI:-} == true ]]; then "$@"; return; fi
    mkdir -p "$LOG_DIR"
    log="$LOG_DIR/$name.log"
    tmp=$(mktemp "$log.XXXXXX")
    "$@" >"$tmp" 2>&1 || rc=$?
    if (( rc == 0 )); then
        mv -f "$tmp" "$log"
        printf 'ok    %s\n' "$name" >&2
        return 0
    fi
    printf 'FAIL  %s (exit %d) — last 40 lines; full log: %s\n' "$name" "$rc" "$log" >&2
    tail -n 40 "$tmp" >&2
    mv -f "$tmp" "$log"
    return "$rc"
}

# ── Checks that run in BOTH modes ───────────────────────────────────────────
# Anything not needing a compiler or a full environment belongs here.

step 'documentation'
# e.g. need markdownlint && run markdownlint markdownlint .
# e.g. check-doc-facts, link checking, spelling
# SET THIS TO 1 once the documentation step runs a real check. CONFIGURED
# covers the script as a whole, so a project with lint and tests filled in
# still had --docs report a pass that checked nothing (Deedbox, 2026-09-28).
DOCS_CONFIGURED=0

# Every exit below goes through finish(), so a need() skip is declared even
# when the run verified nothing.
unconfigured() {
    printf '\nlocal-ci: NO CHECKS ARE CONFIGURED YET — this run verified nothing.\n' >&2
    printf 'local-ci: fill in the steps above, then set CONFIGURED=1.\n' >&2
    finish
}
if (( DOCS_ONLY )); then
    if (( CONFIGURED && DOCS_CONFIGURED )); then
        finish $'\nlocal-ci: --docs passed; build and test legs skipped by design.'
    elif (( CONFIGURED )); then
        printf '\nlocal-ci: --docs ran NO documentation check (none configured) — nothing was verified.\n' >&2
        printf 'local-ci: fill in the documentation step, then set DOCS_CONFIGURED=1.\n' >&2
        finish
    fi
    unconfigured
fi

# ── Checks that need a build or a full environment ──────────────────────────

step 'lint'
# e.g. need ruff && run lint ruff check .

step 'types'
# e.g. need mypy && run types mypy

step 'build'
# e.g. run build cmake --build build

step 'test'
# e.g. need pytest && run test pytest -q     |     run test ctest --test-dir build --output-on-failure

if [[ -n $ONLY ]] && (( ! MATCHED )); then
    printf 'local-ci: no step named %s; the steps are: %s\n' "$ONLY" "${STEPS[*]}" >&2
    exit 2
fi

if (( CONFIGURED )); then
    if [[ -n $ONLY ]]; then
        # A step with no check filled in must not read as a pass.
        if (( ! RAN && ! ${#SKIPPED[@]} )); then
            printf '\nlocal-ci: step %s has no check run through run() — nothing ran.\n' "$ONLY" >&2
            exit 2
        fi
        finish $'\nlocal-ci: step '"$ONLY"$' passed; no other step ran.'
    fi
    finish $'\nlocal-ci: all checks passed.'
fi
unconfigured
