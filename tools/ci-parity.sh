#!/usr/bin/env bash
# ANTS-2134 — reproduce CI locally before a push.
# ANTS-5322 — by EXECUTING .github/workflows/ci.yml, not by copying it.
#
# Until ANTS-5322 this script re-stated ci.yml's steps in shell (ANTS-4392
# recorded it as a hand-maintained parallel implementation), so the two could
# drift and a drifted copy returns green for a pipeline that will fail —
# local-gate.md § 3. Now it only decides WHICH jobs run and WHERE:
#
#   * on this machine, through tools/ci_workflow.py, which runs each job's own
#     `run:` steps with its env, working-directory and if: — build-test,
#     build-asan and cppcheck. They build in build/ and build-asan/, the same
#     trees ci.yml names, so a run starts warm (ANTS-5193).
#   * in a podman container, through tools/qt62-guard.sh, for the two things
#     this openSUSE box cannot be: qt62-baseline's Ubuntu 22.04 / Qt 6.2, and
#     build-test's Ubuntu 24.04 / GCC 13 / mold toolchain. The container's
#     package list is extracted from ci.yml too.
#
# Every job in ci.yml must be claimed below. A job added to ci.yml and not
# here fails the run, rather than leaving a green local run that never saw it.
#
# Usage:
#   tools/ci-parity.sh              # build-test (build, suite, shellcheck, packaging lints)
#   tools/ci-parity.sh --lints      #  + cppcheck
#   tools/ci-parity.sh --asan       #  + build-asan (sanitized build, suite, smoke)
#   tools/ci-parity.sh --fuzz       #  + fuzz-terminal (ten minutes; not in --full,
#                                   #    as it looks for new defects, not this change's)
#   tools/ci-parity.sh --screens    #  + compare-terminals (needs xterm, kitty, vttest and
#                                   #    the programs it runs; not in --full)
#   tools/ci-parity.sh --qt62       #  + qt62-baseline in an ubuntu:22.04 container
#   tools/ci-parity.sh --ubuntu24   #  + build-test run whole in CI's ubuntu:24.04 image (its Qt too)
#   tools/ci-parity.sh --full       #  all of ci.yml but those two
#   tools/ci-parity.sh --distro     # build and test with the openSUSE package flags
#                                   #  (tools/distro-guard.sh). Alone, only that leg;
#                                   #  not part of --full, since no ci.yml job does it
#   tools/ci-parity.sh --qt62-clean # drop the cached container images + volumes
#   tools/ci-parity.sh --stress     # add background CPU load (needs stress-ng)
#   CI_PARITY_LOCALE=... overrides the runner's C.UTF-8 locale.
#
# Jobs accumulate: every requested job runs and all failures are listed at the
# end. A container leg with no podman is SKIPPED loudly, never reported green.
# Exit: 0 every requested job ran and passed; 1 a job failed, or a refusal;
# 2 usage; 3 nothing failed, but a requested job did not run.
set -uo pipefail
cd "$(dirname "$(readlink -f "$0")")/.." || { echo "ci-parity: cannot cd to repo root" >&2; exit 1; }

host_jobs=(build-test build-asan fuzz-terminal compare-terminals cppcheck)   # run in this order
container_jobs=(qt62-baseline)

stress=0 do_lints=0 do_asan=0 do_qt62=0 do_qt62_clean=0 do_ubuntu24=0 do_distro=0 do_fuzz=0 do_screens=0
while [[ $# -gt 0 ]]; do
    case "$1" in
        --stress)     stress=1 ;;
        --lints)      do_lints=1 ;;
        --asan)       do_asan=1 ;;
        --qt62)       do_qt62=1 ;;
        --qt62-clean) do_qt62_clean=1 ;;
        --ubuntu24)   do_ubuntu24=1 ;;
        --distro)     do_distro=1 ;;
        --fuzz)       do_fuzz=1 ;;
        --screens)    do_screens=1 ;;
        --full)       do_lints=1; do_asan=1; do_qt62=1; do_ubuntu24=1 ;;
        *) echo "ci-parity: unknown argument '$1' (see the header for usage)" >&2
           exit 2 ;;
    esac
    shift
done

# --distro on its own runs no ci.yml job.
do_build_test=1
[[ "$do_distro$do_lints$do_asan$do_qt62$do_ubuntu24$do_fuzz$do_screens" == 1000000 ]] && do_build_test=0

# Which flag runs each job. A ci.yml job missing here stops the run below.
declare -A wanted=([build-test]=$do_build_test [cppcheck]=$do_lints [build-asan]=$do_asan
                   [qt62-baseline]=$do_qt62 [fuzz-terminal]=$do_fuzz
                   [compare-terminals]=$do_screens)

# Every ci.yml job is claimed, or the run stops here.
if ! ci_jobs="$(python3 tools/ci_workflow.py jobs)"; then
    echo "ci-parity: cannot read .github/workflows/ci.yml" >&2; exit 1
fi
for j in $ci_jobs; do
    if [[ " ${host_jobs[*]} ${container_jobs[*]} " != *" $j "* || -z "${wanted[$j]+set}" ]]; then
        echo "ci-parity: ci.yml has a job '$j' this script does not run." >&2
        echo "           Add it to host_jobs or container_jobs, and to wanted, in tools/ci-parity.sh." >&2
        exit 1
    fi
done

if [[ "$do_qt62_clean" == 1 ]]; then
    bash tools/qt62-guard.sh --clean
    bash tools/qt62-guard.sh --job build-test --clean
    [[ "$do_qt62$do_ubuntu24$do_lints$do_asan$do_distro$do_fuzz$do_screens$stress" != 00000000 ]] || exit 0
fi

declare -a FAILED=() SKIPPED=()

if [[ "$stress" == 1 ]]; then
    command -v stress-ng >/dev/null 2>&1 || {
        echo "ci-parity: --stress needs stress-ng (zypper install stress-ng)" >&2; exit 1; }
    # Sustained load so timing races surface like they do on a busy runner.
    stress-ng --cpu 2 --timeout 3600 &
    stress_pid=$!
    trap 'kill "$stress_pid" 2>/dev/null || true' EXIT
fi

# Progress for `quiet-machine queue`; does nothing outside a queued run or
# without that tool.
tasks() { ! command -v quiet-machine >/dev/null 2>&1 || quiet-machine tasks "$@" || true; }

host_job() {
    echo "══ ci.yml job: $1 (this machine)"
    python3 tools/ci_workflow.py run "$1" || FAILED+=("$1")
}

# build-asan/ is also built by the push gate and tools/asan-nightly.sh, so this
# takes the same lock and keeps the same interrupted marker (ANTS-8091).
# ANTS_ASAN_DIR moves both, as in the nightly script: the suite runs this script
# while the push gate holds the real tree's lock.
asan_job() {
    local dir="${ANTS_ASAN_DIR:-build-asan}"
    local marker="$dir/.ants-prepush-interrupted"
    mkdir -p "$dir" && exec 9>"$dir/.ants-build.lock" || { FAILED+=(build-asan); return; }
    if ! flock -n 9; then
        echo "ci-parity: waiting for the run that is building $dir"
        flock 9
    fi
    if [[ -f "$marker" && -f "$dir/build.ninja" ]]; then
        echo "ci-parity: $dir was interrupted mid-build — building it cold."
        ninja -C "$dir" -t clean >/dev/null || {
            echo "ci-parity: cannot clean $dir; delete it and run this again" >&2
            FAILED+=(build-asan); return; }
    fi
    echo "══ ci.yml job: build-asan (this machine)"
    marked_build "$marker" ci-parity python3 tools/ci_workflow.py run build-asan \
        || FAILED+=(build-asan)
    exec 9>&-
}

container_leg() {
    local label="$1"; shift
    echo "══ $label (podman)"
    if ! command -v podman >/dev/null 2>&1; then
        echo "   ⊘ SKIPPED — podman not installed (CI still runs this)"
        SKIPPED+=("$label (podman missing)")
    elif ! bash tools/qt62-guard.sh "$@"; then
        FAILED+=("$label")
    fi
}

# shellcheck source=tools/build-marker-lib.sh
. tools/build-marker-lib.sh
tasks "$(( do_build_test + do_asan + do_lints + do_qt62 + do_ubuntu24 + do_distro + do_fuzz + do_screens ))"
for j in "${host_jobs[@]}"; do
    [[ "${wanted[$j]}" == 1 ]] || continue
    if [[ "$j" == build-asan ]]; then asan_job; else host_job "$j"; fi
    tasks +1
done
[[ "${wanted[qt62-baseline]}" == 1 ]] && { container_leg "qt62-baseline: ubuntu:22.04 / Qt 6.2 build"; tasks +1; }
[[ "$do_ubuntu24" == 1 ]] && {
    container_leg "build-test job in CI's image: ubuntu:24.04 (build, suite, lints)" --job build-test --run-job
    tasks +1
}
if [[ "$do_distro" == 1 ]]; then
    echo "══ openSUSE package flags (this machine)"
    bash tools/distro-guard.sh || FAILED+=("openSUSE package flags")
    tasks +1
fi

echo
echo "══ ci-parity summary ══"
if [[ ${#SKIPPED[@]} -gt 0 ]]; then
    echo "SKIPPED (local parity INCOMPLETE for these; CI still runs them):"
    printf '  ⊘ %s\n' "${SKIPPED[@]}"
fi
if [[ ${#FAILED[@]} -gt 0 ]]; then
    echo "FAILED:"
    printf '  ✗ %s\n' "${FAILED[@]}"
    exit 1
fi
if [[ ${#SKIPPED[@]} -gt 0 ]]; then
    echo "ci-parity: the jobs that ran passed; the ones above did not run."
    exit 3
fi
echo "ci-parity: every requested job passed."
