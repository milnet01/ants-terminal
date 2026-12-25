#!/usr/bin/env bash
# ANTS-4131 — runs a ci.yml job in a podman image of CI's, as a unit with ONE
# owner. The default job is qt62-baseline, the Qt 6.2 floor compile described
# below; `--job build-test` runs that job, suite included, on CI's Ubuntu
# 24.04 and Qt 6.4 (see Usage). The `guard_*` names and the `-baseline` image
# suffix serve both jobs.
#
# The project's minimum supported Qt is 6.2 (dependencies.md § 4). This dev box
# runs a much newer Qt, so a newer-than-floor API compiles here, passes the full
# suite here, and passes the pre-push hook here — and breaks only in CI's
# `qt62-baseline` job. That is not hypothetical: ANTS-4108 shipped
# `QRegularExpressionMatch::hasCaptured()` (Qt 6.3+) and broke CI on three
# consecutive pushes. Only a compile against a real Qt 6.2 can see it.
#
# So: compile the whole project — app AND every test TU, exactly as ci.yml's
# qt62-baseline job does — inside a podman ubuntu:22.04 container. No ctest;
# running the suite is build-test's remit. This is a COMPILE guard.
#
# Why this is a script and not a function inside tools/ci-parity.sh: two
# callers need it (that script's --qt62 gate, and tools/local-ci.sh), and
# the image/volume/tag derivation must not exist in two places — a second copy
# is how the parity harness silently stops reproducing CI.
#
# ── What makes it cheap enough to run before a push ──────────────────────────
#
# Measured on this host, 2026-08-12:
#
#     apt layer (the dependency image) ..... 61 s, once
#     compile, empty build tree ............ 617 s
#     compile, warm tree, no change ........   5 s
#     compile, warm tree, one TU touched ...   7 s
#     compile, warm tree, floor violation ..   1 s  (fails, naming the symbol)
#
# The ROADMAP bullet assumed apt was most of the ~25 min and scoped the fix as
# caching it. It is not: apt is one minute of ten, and the compile is the rest.
# Both are cached here — the apt layer as an image, and the build tree as a
# podman volume — and it is the SECOND that turns the leg from unusable into a
# 7-second pre-push check.
#
# ── Keying ───────────────────────────────────────────────────────────────────
#
# The apt package set is EXTRACTED FROM ci.yml at run time, never mirrored
# here. A hand-copied list would be a third copy of one set (ci.yml,
# release.yml, this file) and the copy that drifts is the one nobody runs.
# Extraction makes the lockstep mechanical; if ci.yml stops parsing, this
# script REFUSES rather than guessing, because a guessed package set compiles
# something that is not the baseline and reports it as the baseline.
#
# Image and build volume are both keyed to a digest of that package list, so a
# change to ci.yml yields a fresh image AND a fresh tree — a stale pair can
# never answer for a changed one. The volume is also keyed to the checkout's
# path, so each checkout has its own build tree.
#
# Disk: ~1.2 GB image + ~3.5 GB build volume. Reclaim with --clean.
#
# ── Interruption (ANTS-5124) ─────────────────────────────────────────────────
#
# A killed push must not leave the compile running, nor leave a tree the next
# run trusts. The container is named and runs under --init, and a trap on
# INT, TERM and HUP stops it. `podman run` is started in the background and
# waited on, because bash runs a trap only after a foreground command returns.
# A marker is written as the compile starts and removed only when the job
# returns its own result, so a run killed by a signal no trap sees leaves it
# too, and so does a container that was killed or never started (ANTS-5423). --warm-only skips a
# marked tree; a normal run discards the volume and builds cold.
# A second marker, .unfinished, is written when a run starts on a volume that
# does not exist yet and removed by the first run that passes. Until then the
# tree may be nearly empty, so it does not count as warm (ANTS-8091).
#
# ── Usage ────────────────────────────────────────────────────────────────────
#
#   tools/qt62-guard.sh              # run the guard; build the image if needed
#   tools/qt62-guard.sh --warm-only  # run ONLY if both caches exist; else skip 0,
#                                    # or 3 while another run holds the tree
#   tools/qt62-guard.sh --clean      # drop this job's cached image + volumes
#   tools/qt62-guard.sh --print      # show the resolved image/volume/packages
#
# Every run executes ci.yml's own job steps through tools/ci_workflow.py,
# never a configure or build line of this script's (ANTS-5324), so the guard
# cannot drift from ci.yml. The working tree is mounted read-write, as a
# runner's checkout is. The build volume is mounted at the directory the
# job's Configure step names (`-B`), and the compile cache at .ccache/, the
# job env's CCACHE_DIR; both are volumes, so the host's own trees are never
# touched. Podman leaves the mount point as an empty, gitignored directory
# in the checkout (build-qt62/ for qt62-baseline).
#
# `--job build-test --run-job` runs ci.yml's build-test job whole in its
# image (ubuntu:24.04, GCC 13, mold): build, suite, shellcheck, packaging
# lints. It is the one local run on CI's Qt (6.4; this box has a newer one),
# so a test that passes here and fails there is caught before a push.
# ANTS-5479's button test was that case. `--job build-test` implies
# `--run-job`, because that job runs the suite. `--check-warm` exits 0 when
# the job's caches exist and 3 when they do not.
#
# One run at a time per build tree: a second run is refused while the first
# holds the tree's lock (ANTS-5423).
#
# Exit: 0 pass (or skipped under --warm-only), 1 compile/job failure or
# refusal, 3 not warm (--check-warm) or tree in use (--warm-only), 4 the guard itself could not run
# (podman, the lock, the marker or the cache directory failed), 130
# interrupted.
set -uo pipefail
cd "$(dirname "$(readlink -f "$0")")/.." || {
    echo "qt62-guard: cannot cd to repo root" >&2; exit 1; }

mode="run"
job="qt62-baseline"
run_job=0
while [[ $# -gt 0 ]]; do
    case "$1" in
        --warm-only)  mode="warm-only" ;;
        --check-warm) mode="check-warm" ;;
        --clean)      mode="clean" ;;
        --print)      mode="print" ;;
        --run-job)    run_job=1 ;;
        --job)        job="${2:-}"; shift ;;
        *) echo "qt62-guard: unknown argument '$1' (see the header for usage)" >&2
           exit 1 ;;
    esac
    shift
done
if [[ "$run_job" == 1 && "$job" != "build-test" ]]; then
    echo "qt62-guard: --run-job needs --job build-test (qt62-baseline has no suite)" >&2
    exit 1
fi

# Per job: the container base, the ci.yml install step the packages come from,
# the name prefix its image and build volume are cached under, and what a
# cold first run costs.
case "$job" in
    qt62-baseline)
        guard_base="docker.io/library/ubuntu:22.04"
        guard_step="Install Qt6 + build deps (release baseline)"
        guard_prefix="ants-qt62"
        guard_what="the Qt 6.2 floor"
        guard_cold_cost="~11 min (61 s image + ~10 min first compile)"
        guard_cmd="tools/qt62-guard.sh" ;;
    build-test)
        guard_base="docker.io/library/ubuntu:24.04"
        guard_step="Install Qt6 + build + packaging deps (cached)"
        guard_prefix="ants-ubuntu24"
        # The job runs the suite, so it is always run whole (ANTS-5324).
        run_job=1
        guard_what="ci.yml's build-test job in CI's image (ubuntu 24.04)"
        guard_cold_cost="about 20 min"
        guard_cmd="tools/qt62-guard.sh --job build-test --run-job" ;;
    *) echo "qt62-guard: unknown --job '$job' (qt62-baseline or build-test)" >&2
       exit 1 ;;
esac

# `git` + `ca-certificates` are NOT in ci.yml's list and are NOT a divergence
# from it: the GitHub ubuntu-22.04 runner ships them pre-installed, but the
# bare ubuntu:22.04 image does not — and the tests' GTest fallback
# (CMakeLists.txt, FetchContent GIT_REPOSITORY googletest) git-clones over
# HTTPS when no system GTest is found. The runner has none either, so CI takes
# the same FetchContent path. These reproduce the runner ENV.
guard_extra_pkgs="git ca-certificates"
# python3-yaml runs tools/ci_workflow.py, which reads ci.yml. The runner
# ships Python and PyYAML; the bare image has neither (python3-yaml pulls in
# python3). build-test's ci.yml list already names it, so its tag is unchanged.
guard_extra_pkgs="$guard_extra_pkgs python3-yaml"

# What --run-job changes, besides how the result is reported at the end.
# It runs the SUITE, which needs Qt's SQLite driver: the roadmap store and
# session_message tests open a QSQLITE database. libqt6sql6-sqlite is a
# Recommends of libqt6sql6t64, which this image installs without; GitHub's
# runner has it, because those tests pass there. Measured 2026-09-27: without
# it, 475 tests failed here with "QSQLITE driver not loaded". The compile
# guard needs no driver, so its image and tag are unchanged. Its compile cache
# (ANTS-5192, below) is kept apart from the compile guard's.
guard_ccache_suffix=""
if [[ "$run_job" == 1 ]]; then
    guard_extra_pkgs="$guard_extra_pkgs libqt6sql6-sqlite"
    guard_ccache_suffix="-job"
fi

# Host-side, beside nothing else: the markers must outlive a killed run.
guard_state_dir="${XDG_CACHE_HOME:-$HOME/.cache}/ants-terminal/qt62-guard"

need_podman() {
    command -v podman >/dev/null 2>&1
}

# A --warm-only run exits 0 when it skips, so it names the skip to the push
# gate, which then writes no record of a full pass.
declare_warm_skip() {
    [[ "$mode" != "warm-only" || -z "${ANTS_GATE_SKIPPED:-}" ]] \
        || echo "$job guard ($1)" >> "$ANTS_GATE_SKIPPED"
}

# --- clean ------------------------------------------------------------------
if [[ "$mode" == "clean" ]]; then
    if ! need_podman; then
        echo "qt62-guard: podman not installed — nothing to clear."
        exit 0
    fi
    echo "qt62-guard: removing cached images + build volumes"
    # xargs runs the real podman, which is what is wanted: this branch exits
    # before the lock's `podman` wrapper further down is defined.
    # shellcheck disable=SC2033
    podman image ls --format '{{.Repository}}:{{.Tag}}' \
        | grep "^localhost/$guard_prefix-baseline:" | xargs -r podman image rm -f
    # A volume goes under the lock a run holds on it, because `rm -f` would
    # stop that run's container. Its markers go only once it is gone: they say
    # its build tree cannot be trusted. This job's volumes and markers only.
    clean_volume() {
        local vol="$1"
        (
            if command -v flock >/dev/null 2>&1; then
                { exec 9>"$guard_state_dir/$vol.lock"; } 2>/dev/null && flock -n 9 || {
                    echo "qt62-guard: $vol is in use by a running guard; left as it is" >&2
                    exit 1; }
            fi
            if podman volume exists "$vol"; then
                podman volume rm -f "$vol" || exit 1
            fi
            rm -f "$guard_state_dir/$vol".{interrupted,unfinished}
        )
    }
    mkdir -p "$guard_state_dir"
    clean_rc=0
    while IFS= read -r vol; do
        clean_volume "$vol" || clean_rc=4
    done < <({ podman volume ls --format '{{.Name}}'
               find "$guard_state_dir" -maxdepth 1 -type f \
                   \( -name '*.interrupted' -o -name '*.unfinished' \) -printf '%f\n' \
                   | sed -E 's/\.(interrupted|unfinished)$//'; } \
             | grep -E "^$guard_prefix-(build|job)-" | sort -u)
    if (( clean_rc != 0 )); then
        echo "qt62-guard: not everything could be removed; see above." >&2
        exit "$clean_rc"
    fi
    echo "qt62-guard: cache cleared."
    exit 0
fi

# --- extract ci.yml's package set -------------------------------------------
# Prints one package per line; non-zero (with a diagnosis) if ci.yml no longer
# parses. Refusing is deliberate — see the header.
guard_ci_packages() {
    local pkgs
    # qt62-baseline installs with `apt-get install` in a run: block; build-test
    # passes a `packages: >-` list to cache-apt-pkgs-action. Both parse here.
    pkgs="$(awk -v step="      - name: $guard_step" '
        $0 == step { inblk=1; next }
        inblk && /^      - name:/ { exit }
        inblk { print }
    ' .github/workflows/ci.yml \
      | sed -e 's/#.*$//' \
            -e '/apt-get update/d' \
            -e 's/.*--no-install-recommends//' \
            -e '/run: |/d' \
            -e '/uses:/d' -e '/with:/d' -e '/version:/d' \
            -e 's/packages: >-//' \
            -e 's/\\[[:space:]]*$//' \
      | tr -s '[:space:]' '\n' | sed '/^$/d' | sort -u)"

    # The sentinel package must be present and the set plausibly whole.
    if ! grep -qx 'qt6-base-dev' <<<"$pkgs" || (( $(wc -l <<<"$pkgs") < 10 )); then
        echo "qt62-guard: cannot parse ci.yml's $job install step." >&2
        echo "            Expected the '$guard_step'" >&2
        echo "            step to be a package list; got:" >&2
        while IFS= read -r l; do echo "              $l" >&2; done <<<"$pkgs"
        echo "            Update guard_ci_packages() in tools/qt62-guard.sh." >&2
        return 1
    fi
    printf '%s\n' "$pkgs"
}

# The build directory the job's Configure step names with `-B`, read from
# ci.yml through the runner's own plan. The volume is mounted there, because a
# CMake cache cannot move between binary dirs. Refuses unless exactly one.
guard_ci_build_dir() {
    local dirs
    dirs="$(python3 tools/ci_workflow.py plan "$job" \
            | sed -nE 's/^  \| *cmake .*-B +([^ ]+).*/\1/p' | sort -u)"
    if [[ -z "$dirs" || "$dirs" == *$'\n'* ]]; then
        echo "qt62-guard: cannot read one cmake -B directory from ci.yml's $job job" >&2
        echo "            (found: ${dirs:-none}). Update guard_ci_build_dir()." >&2
        return 1
    fi
    printf '%s\n' "$dirs"
}

guard_pkgs=""; guard_tag=""; guard_image=""; guard_volume=""; guard_build_dir=""
guard_container=""; guard_interrupted_marker=""; guard_unfinished_marker=""
guard_resolve() {
    local list
    list="$(guard_ci_packages)" || return 1
    guard_build_dir="$(guard_ci_build_dir)" || return 1
    guard_pkgs="$(printf '%s\n%s\n' "$list" "$(tr ' ' '\n' <<<"$guard_extra_pkgs")" | sort -u)"
    guard_tag="$(printf '%s\n%s\n' "$guard_base" "$guard_pkgs" | sha256sum | cut -c1-12)"
    guard_image="localhost/$guard_prefix-baseline:$guard_tag"
    # `-job-`, not the `-build-` the compile-only guard used: that tree was
    # configured at /build and cannot be reused at the job's own directory.
    # Named per checkout as well: ninja compares times only, so another
    # checkout's objects could pass for this one's.
    local tree
    tree="$(printf '%s' "$PWD" | sha256sum | cut -c1-8)"
    guard_volume="$guard_prefix-job-$guard_tag-$tree"
    guard_container="$guard_volume"
    guard_interrupted_marker="$guard_state_dir/$guard_volume.interrupted"
    guard_unfinished_marker="$guard_state_dir/$guard_volume.unfinished"
}

guard_resolve || exit 1

if [[ "$mode" == "print" ]]; then
    echo "base:    $guard_base"
    echo "tag:     $guard_tag"
    echo "image:   $guard_image"
    echo "volume:  $guard_volume (at /src/$guard_build_dir)"
    echo "packages ($(wc -l <<<"$guard_pkgs"), extracted from ci.yml):"
    while IFS= read -r l; do echo "  $l"; done <<<"$guard_pkgs"
    exit 0
fi

if [[ "$mode" == "check-warm" ]]; then
    need_podman && podman image exists "$guard_image" \
        && podman volume exists "$guard_volume" \
        && [[ ! -e "$guard_interrupted_marker" && ! -e "$guard_unfinished_marker" ]] \
        && exit 0
    exit 3
fi

if ! need_podman; then
    echo "qt62-guard: ⊘ podman not installed — the guard for $guard_what did NOT run."
    echo "            CI's $job job still covers this. Install podman to"
    echo "            cover it locally."
    [[ "$mode" == "warm-only" ]] && exit 0
    exit 1
fi

# --- one run per build tree (ANTS-5423) ---------------------------------------
# A lock, not a probe of podman: a second run started before the first's
# container exists would see nothing running. The lock is held until this
# script and the container run it started have both ended. podman itself is
# called without the descriptor, so a helper process it leaves behind cannot
# keep the lock.
if command -v flock >/dev/null 2>&1; then
    mkdir -p "$guard_state_dir" && exec 9>"$guard_state_dir/$guard_volume.lock" || {
        echo "qt62-guard: cannot open the lock in $guard_state_dir" >&2; exit 4; }
    if ! flock -n 9; then
        echo "qt62-guard: ⊘ another $job run is still running on this build tree."
        echo "            Wait for it to finish, then run this again."
        declare_warm_skip "another run holds the build tree"
        [[ "$mode" == "warm-only" ]] && exit 3
        exit 1
    fi
    podman() { command podman "$@" 9>&-; }
fi

# --- an earlier compile still running (ANTS-5124) ----------------------------
# Its run died without stopping it. Two compiles must not share one tree.
if [[ "$(podman container inspect -f '{{.State.Running}}' "$guard_container" \
         2>/dev/null)" == "true" ]]; then
    echo "qt62-guard: ⊘ an earlier $job compile is still running ($guard_container)."
    echo "            Wait for it (podman wait $guard_container), or stop it"
    echo "            (podman stop $guard_container); the next run then builds cold."
    declare_warm_skip "an earlier compile is still running"
    [[ "$mode" == "warm-only" ]] && exit 3
    exit 1
fi

# --- warm-only precondition -------------------------------------------------
# The hook must never pay a 10-minute cold build: that is how a hook gets
# bypassed, and a caller timeout killing it mid-ninja leaves a tree this
# project treats as untrustworthy. Warm means both caches are present and a run
# has passed on this tree: a first run that failed leaves the tree part-built.
if [[ "$mode" == "warm-only" ]]; then
    missing=""
    podman image exists "$guard_image"   || missing="image"
    podman volume exists "$guard_volume" && [[ ! -e "$guard_unfinished_marker" ]] \
        || missing="${missing:+$missing and }finished build tree"
    if [[ -n "$missing" ]]; then
        echo "qt62-guard: ⊘ $job guard SKIPPED — no cached $missing for the"
        echo "            current ci.yml package set. Building it is a one-off"
        echo "            $guard_cold_cost, too long to sit inside a push. Warm it once:"
        echo "              $guard_cmd"
        echo "            CI's $job job still covers this push."
        declare_warm_skip "no cached $missing"
        exit 0
    fi
    # ANTS-5124 — an incremental result over a killed compile is a false pass.
    if [[ -e "$guard_interrupted_marker" ]]; then
        echo "qt62-guard: ⊘ $job guard SKIPPED — the cached build tree was"
        echo "            interrupted mid-compile, so it cannot be trusted. Rebuild"
        echo "            it once, cold:"
        echo "              $guard_cmd"
        echo "            CI's $job job still covers this push."
        declare_warm_skip "the build tree is marked interrupted"
        exit 0
    fi
fi

# --- build the dependency image on first use --------------------------------
guard_ensure_image() {
    if podman image exists "$guard_image"; then return 0; fi
    echo "qt62-guard: building $guard_image (one-off)…"
    local ctx rc
    ctx="$(mktemp -d)" || return 1
    {
        echo "FROM $guard_base"
        echo "ENV DEBIAN_FRONTEND=noninteractive"
        echo "RUN apt-get update -qq \\"
        echo " && apt-get install -y --no-install-recommends \\"
        # Deliberate word-splitting: one package per continuation line.
        # shellcheck disable=SC2086
        printf '      %s \\\n' $guard_pkgs
        echo " && rm -rf /var/lib/apt/lists/*"
    } > "$ctx/Containerfile"
    podman build --security-opt label=disable -t "$guard_image" "$ctx"
    rc=$?
    rm -rf "$ctx"
    return $rc
}

# Progress for `quiet-machine queue`; does nothing outside a queued run or
# without that tool.
tasks() { ! command -v quiet-machine >/dev/null 2>&1 || quiet-machine tasks "$@" || true; }

# The image, then the run in it.
tasks 2
guard_ensure_image || {
    echo "qt62-guard: image build failed" >&2; exit 4; }
tasks +1

# --- the job run --------------------------------------------------------------
# The build tree lives in the named volume, which is what makes a re-run
# incremental.
if [[ -e "$guard_interrupted_marker" ]]; then
    echo "qt62-guard: the cached build tree was interrupted mid-compile;"
    echo "            discarding it and building cold."
    if podman volume exists "$guard_volume"; then
        podman volume rm -f "$guard_volume" >/dev/null || {
            echo "qt62-guard: cannot remove $guard_volume" >&2; exit 4; }
    fi
    rm -f "$guard_interrupted_marker"
fi

trap 'echo "qt62-guard: interrupted — stopping $guard_container; the build tree stays marked interrupted." >&2
      podman stop -t 5 "$guard_container" >/dev/null 2>&1
      exit 130' INT TERM HUP
mkdir -p "$guard_state_dir" && : > "$guard_interrupted_marker" || {
    echo "qt62-guard: cannot write $guard_interrupted_marker" >&2; exit 4; }
podman volume exists "$guard_volume" || : > "$guard_unfinished_marker"
# ANTS-5192 — a compile cache that outlives the build volume, so a cold tree
# (new package set, or a tree discarded after an interruption) still compiles
# from cache. ccache is in both jobs' ci.yml package lists. The root is this
# clone's `git config ants.qt62CcacheDir` when set (a per-machine path, kept
# out of the tracked tree); otherwise .ccache-guard/ in the checkout,
# gitignored.
guard_ccache_root=$(git config --get ants.qt62CcacheDir || true)
[[ -n "$guard_ccache_root" ]] || guard_ccache_root="$PWD/.ccache-guard"
guard_ccache="$guard_ccache_root/$guard_prefix$guard_ccache_suffix"
mkdir -p "$guard_ccache" || {
    echo "qt62-guard: cannot create $guard_ccache" >&2; exit 4; }
# The job's build step takes the machine-wide build lock (ANTS-4906). The
# container sees the host's lock through this mount, so a build in here and
# one on the host still exclude each other.
guard_lock=$(tools/build-lock.sh --path)
guard_lock_dir=$(dirname "$guard_lock")
mkdir -p "$guard_lock_dir" || {
    echo "qt62-guard: cannot create $guard_lock_dir" >&2; exit 4; }
# ci.yml's own steps, through the same runner the host leg uses (ANTS-5324).
# The job env points CCACHE_DIR at the workspace's .ccache, so that path is the
# mount; ANTS_PUSH_GATE passes through so the push gate skips the perf step
# exactly as on the host (ANTS-5375).
# --userns=keep-id runs the job as this user, not root: GitHub's runner is a
# normal user, and root ignores file modes, so the tests that chmod a file
# unreadable and expect a refusal failed here as root (measured 2026-09-27:
# five of them). HOME must then be somewhere writable.
# A linked worktree's .git is a file naming a folder in the main checkout, so
# git in the container needs that folder at the same path. Read-only: from in
# there every other worktree looks deleted, and git prunes those (ANTS-8091).
guard_git_mount=()
if [[ -f .git ]]; then
    guard_git_dir=$(git rev-parse --path-format=absolute --git-common-dir) || {
        echo "qt62-guard: cannot find the git folder of this checkout" >&2; exit 4; }
    guard_git_mount=(-v "$guard_git_dir:$guard_git_dir:ro")
fi
echo "qt62-guard: running $guard_what ($guard_base, tag $guard_tag)…"
podman run --rm --security-opt label=disable --init --name "$guard_container" \
    --userns=keep-id -e HOME=/tmp \
    -v "$PWD:/src" -v "$guard_volume:/src/$guard_build_dir" \
    -v "$guard_ccache:/src/.ccache" "${guard_git_mount[@]}" \
    -v "$guard_lock_dir:/ants-build-lock" -e ANTS_BUILD_LOCK="/ants-build-lock/$(basename "$guard_lock")" \
    -e ANTS_PUSH_GATE="${ANTS_PUSH_GATE:-}" \
    -w /src "$guard_image" \
    python3 tools/ci_workflow.py run "$job" &
wait $!
rc=$?
trap - INT TERM HUP
# ANTS-5423 — 125 and above is not the job's own result: podman could not run
# the container (125 to 127), or a signal ended it (128 + n; 137 is an OOM
# kill). The compile did not finish, so the tree stays marked.
if (( rc >= 125 )); then
    echo >&2
    echo "qt62-guard: ✗ the $job container did not finish (exit $rc): it was" >&2
    echo "            killed, or podman could not run it. The build tree stays" >&2
    echo "            marked interrupted, so the next run builds cold:" >&2
    echo "              $guard_cmd" >&2
    exit 4
fi
rm -f "$guard_interrupted_marker"
(( rc != 0 )) || rm -f "$guard_unfinished_marker"
tasks +1

if [[ "$run_job" == 1 ]]; then
    if (( rc != 0 )); then
        echo >&2
        echo "qt62-guard: ✗ $guard_what FAILED." >&2
        echo "            GitHub runs this same job on the same image, so it would" >&2
        echo "            fail there too. The failing step is above." >&2
        exit 1
    fi
    echo "qt62-guard: ✓ $guard_what passed."
    exit 0
fi
if (( rc != 0 )); then
    echo >&2
    echo "qt62-guard: ✗ FAILED to build for $guard_what." >&2
    echo "            This is the class CI catches as $job and nothing local" >&2
    echo "            can see. Check the error above for the offending symbol:" >&2
    echo "            an API newer than the Qt floor (dependencies.md § 4), or a" >&2
    echo "            target that only links under this box's newer compiler." >&2
    exit 1
fi
echo "qt62-guard: ✓ compiles for $guard_what."
exit 0
