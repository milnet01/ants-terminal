#!/usr/bin/env bash
# ANTS-5133 — run every perf benchmark and report it against a saved baseline.
#
# Usage:
#   tools/perf-report.sh                 # run, compare against the baseline
#   tools/perf-report.sh --save-baseline # run, then record these numbers
#   tools/perf-report.sh --json          # machine-readable, for a later tool
#   tools/perf-report.sh -R <regex>      # only benchmarks matching
#
# Options:
#   --build-dir DIR   tree to run from (default: build)
#   --threshold PCT   regression threshold, percent (default: 5)
#   --repeat N        run each benchmark N times, keep the best (default: 1,
#                     or 3 with --save-baseline)
#   --baseline FILE   baseline path (default: tests/perf/baseline.tsv)
#
# The baseline's header dates its rows. A save that keeps some old rows (-R, or
# a benchmark not built or failing) keeps the header's date and commit, and
# each row it measured carries its own in two more columns.
#
# --save-baseline warns when the 1-minute load average is above
# ANTS_PERF_MAX_LOAD (default 4).
#
# Exit codes: 0 all within threshold; 1 a regression or a benchmark that exited
# non-zero; 2 a setup problem.
#
# HOW IT FINDS WORK. Benchmarks are discovered from the tests/perf/bench_*.cpp
# sources, and their numbers are read from the uniform ANTSPERF lines
# tests/perf/perf_metric.h emits. Neither the list of benchmarks nor the list of metrics is written down
# here. That is deliberate: a runner carrying its own copy of either is a
# hand-maintained parallel description of the suite, and ANTS-4392 records what
# that costs — the two drift, and the drift is invisible precisely when
# something that should have been measured was not.

set -uo pipefail

cd "$(dirname "${BASH_SOURCE[0]}")/.." || exit 2
ROOT="$PWD"

BUILD_DIR="build"
BASELINE="tests/perf/baseline.tsv"
THRESHOLD=5
REPEAT=""
SAVE=0
JSON=0
FILTER=""

while [[ $# -gt 0 ]]; do
    case "$1" in
        --build-dir|--baseline|--threshold|--repeat|-R|--filter)
            [[ $# -ge 2 ]] || { echo "perf-report: $1 needs a value" >&2; exit 2; } ;;
    esac
    case "$1" in
        --save-baseline) SAVE=1; shift ;;
        --json)          JSON=1; shift ;;
        --build-dir)     BUILD_DIR="$2"; shift 2 ;;
        --baseline)      BASELINE="$2"; shift 2 ;;
        --threshold)     THRESHOLD="$2"; shift 2 ;;
        --repeat)        REPEAT="$2"; shift 2 ;;
        -R|--filter)     FILTER="$2"; shift 2 ;;
        -h|--help)       sed -n '2,/^$/p' "$0"; exit 0 ;;  # the header comment
        *) echo "perf-report: unknown argument $1" >&2; exit 2 ;;
    esac
done

# ANTS-5134 — a saved baseline is the reference every later run is judged
# against, so one noisy sample poisons all of them. Measured 2026-09-12: a
# single-run save at load average about 5 recorded audit.drift.spec_drift at
# 3480 ms; best of 3 under the same load gave 565 ms, the true figure.
if [[ -z "$REPEAT" ]]; then
    if [[ "$SAVE" == 1 ]]; then REPEAT=3; else REPEAT=1; fi
fi
if [[ "$SAVE" == 1 ]]; then
    load=$(awk '{print $1}' /proc/loadavg 2>/dev/null)
    max_load="${ANTS_PERF_MAX_LOAD:-4}"
    if [[ -n "$load" ]] && awk -v l="$load" -v m="$max_load" 'BEGIN{exit !(l > m)}'; then
        echo "perf-report: WARNING — load average $load is above $max_load;" \
             "this baseline may record outliers. Re-run when the machine is quiet." >&2
    fi
fi

[[ -d "$BUILD_DIR" ]] || { echo "perf-report: no build dir '$BUILD_DIR'" >&2; exit 2; }

# ── machine fingerprint ──────────────────────────────────────────────────────
# Recorded with the baseline and checked against it. These are wall-clock
# measurements on a shared desktop: a percentage computed across two different
# machines is not a comparison, and printing one anyway is worse than printing
# nothing, so a mismatch downgrades the run to "recorded, not compared".
machine_id() {
    local cpu cores mem
    cpu=$(awk -F': ' '/^model name/{print $2; exit}' /proc/cpuinfo 2>/dev/null)
    cores=$(nproc 2>/dev/null)
    mem=$(awk '/^MemTotal/{printf "%.0fGiB", $2/1048576}' /proc/meminfo 2>/dev/null)
    printf '%s | %s cores | %s' "${cpu:-unknown}" "${cores:-?}" "${mem:-?}"
}
MACHINE="$(machine_id)"

# ── discover the benchmarks ──────────────────────────────────────────────────
# From the SOURCE tree, not from ctest and not from a list kept here. The
# sources are what exists; a list in this file would drift from them, and ctest
# -N triggers GoogleTest discovery, which runs every test binary in the tree
# just to enumerate names.
#
# A source with no built executable is REPORTED, not skipped quietly: "you did
# not build it" and "it emitted nothing" are different problems with different
# fixes, and a silent skip is how a metric goes missing unnoticed.
mapfile -t TESTS < <(find tests/perf -maxdepth 1 -name 'bench_*.cpp' -printf '%f\n' \
                     | sed 's/^bench_//; s/\.cpp$//' | sort)
if [[ ${#TESTS[@]} -eq 0 ]]; then
    echo "perf-report: no tests/perf/bench_*.cpp sources found." >&2
    exit 2
fi

# Progress for `quiet-machine queue`; does nothing outside a queued run or
# without that tool.
tasks() { ! command -v quiet-machine >/dev/null 2>&1 || quiet-machine tasks "$@" || true; }

if [[ -n "$FILTER" ]]; then
    run_count=0
    for t in "${TESTS[@]}"; do [[ "$t" =~ $FILTER ]] && ((run_count++)); done
else
    run_count=${#TESTS[@]}
fi
(( run_count == 0 )) || tasks "$run_count"

declare -A VALUE UNIT DIR
ran=0 metric_count=0 skipped_count=0 crashed_count=0
skipped=() crashed=()

for t in "${TESTS[@]}"; do
    [[ -n "$FILTER" && ! "$t" =~ $FILTER ]] && continue
    exe="$BUILD_DIR/bench_$t"
    if [[ ! -x "$exe" ]]; then
        skipped+=("bench_$t — not built (cmake --build $BUILD_DIR --target bench_$t)")
        ((skipped_count++))
        tasks +1
        continue
    fi
    for ((i = 0; i < REPEAT; i++)); do
        # Audit TL-24 — the exit status was ignored, so a benchmark that
        # crashed part-way counted as run and its missing metrics went unsaid.
        if ! out="$(QT_QPA_PLATFORM=offscreen "$exe" 2>/dev/null)"; then
            crashed+=("bench_$t — exited non-zero (run $((i + 1)) of $REPEAT)")
            ((crashed_count++))
        fi
        while IFS=$'\t' read -r tag name val unit dir; do
            [[ "$tag" == "ANTSPERF" ]] || continue
            # Keep the best of REPEAT runs. A benchmark's worst runs are the
            # ones the desktop interfered with, and the best is the closest
            # reading of the code's own cost.
            if [[ -n "${VALUE[$name]:-}" ]]; then
                if [[ "$dir" == "lower_is_better" ]]; then
                    better=$(awk -v a="$val" -v b="${VALUE[$name]}" 'BEGIN{print (a<b)?1:0}')
                else
                    better=$(awk -v a="$val" -v b="${VALUE[$name]}" 'BEGIN{print (a>b)?1:0}')
                fi
                [[ "$better" == "1" ]] || continue
            fi
            [[ -n "${VALUE[$name]:-}" ]] || ((metric_count++))
            VALUE[$name]="$val"; UNIT[$name]="$unit"; DIR[$name]="$dir"
        done <<< "$out"
    done
    ((ran++))
    tasks +1
done

if [[ "$metric_count" -eq 0 ]]; then
    echo "perf-report: ran $ran benchmark(s) and none emitted a metric line." >&2
    echo "  A benchmark reports through AntsPerf::report*Better (tests/perf/perf_metric.h)." >&2
    exit 2
fi

# ── save ─────────────────────────────────────────────────────────────────────
if [[ "$SAVE" == 1 ]]; then
    # ANTS-5137 — under -R only the matching benchmarks ran, so VALUE[] holds
    # only their metrics. Keep every other metric's saved row, or recording one
    # benchmark would delete the rest of the baseline.
    # Audit TL-25 — likewise when a benchmark was not built or exited
    # non-zero: its saved rows are kept rather than deleted.
    declare -A KEEP=()
    if [[ ( -n "$FILTER" || "$skipped_count" -gt 0 || "$crashed_count" -gt 0 ) \
          && -f "$BASELINE" ]]; then
        while IFS= read -r line; do
            [[ "$line" == \#* || -z "$line" ]] && continue
            n="${line%%$'\t'*}"
            [[ -n "${VALUE[$n]:-}" ]] || KEEP[$n]="$line"
        done < "$BASELINE"
    fi
    # The header names one machine for every row, so rows measured on another
    # one cannot be kept under it.
    if [[ ${#KEEP[@]} -gt 0 ]]; then
        base_machine="$(awk -F'\t' '$1=="# machine"{print $2}' "$BASELINE")"
        if [[ "$base_machine" != "$MACHINE" ]]; then
            echo "perf-report: baseline NOT saved. It would keep ${#KEEP[@]} row(s) measured on" >&2
            echo "  another machine: ${base_machine:-unknown}" >&2
            echo "  Save a whole baseline here: no -R, with every benchmark built and passing." >&2
            exit 2
        fi
    fi
    now="$(date -u +%Y-%m-%dT%H:%M:%SZ)"
    head_now="$(git -C "$ROOT" rev-parse --short HEAD 2>/dev/null || echo unknown)"
    head_date="$now" head_commit="$head_now" row_stamp=""
    # ANTS-7806 — kept rows are older than this run, so the header still dates
    # them. Read before the redirect below empties the file.
    if [[ ${#KEEP[@]} -gt 0 ]]; then
        head_date="$(awk -F'\t' '$1=="# date"{print $2}' "$BASELINE")"
        head_commit="$(awk -F'\t' '$1=="# commit"{print $2}' "$BASELINE")"
        row_stamp=$'\t'"$now"$'\t'"$head_now"
    fi
    {
        # printf, not echo: echo does not interpret \t, and these header lines
        # are read back as tab-separated fields.
        echo "# ANTS-5133 perf baseline — regenerate with tools/perf-report.sh --save-baseline"
        printf '# date\t%s\n'    "$head_date"
        printf '# machine\t%s\n' "$MACHINE"
        printf '# commit\t%s\n'  "$head_commit"
        for n in $(printf '%s\n' "${!VALUE[@]}" "${!KEEP[@]}" | sort -u); do
            if [[ -n "${VALUE[$n]:-}" ]]; then
                printf '%s\t%s\t%s\t%s%s\n' "$n" "${VALUE[$n]}" "${UNIT[$n]}" "${DIR[$n]}" "$row_stamp"
            else
                printf '%s\n' "${KEEP[$n]}"
            fi
        done
    } > "$BASELINE"
    echo "perf-report: baseline written to $BASELINE ($metric_count metrics, ${#KEEP[@]} kept from the previous baseline)"
fi

# ── load the baseline ────────────────────────────────────────────────────────
declare -A BASE
base_count=0
BASE_MACHINE="" BASE_DATE="" BASE_COMMIT=""
if [[ -f "$BASELINE" ]]; then
    while IFS=$'\t' read -r a b _c _d; do
        case "$a" in
            "# machine") BASE_MACHINE="$b"; continue ;;
            "# date")    BASE_DATE="$b";    continue ;;
            "# commit")  BASE_COMMIT="$b";  continue ;;
            \#*|"")      continue ;;
        esac
        BASE[$a]="$b"; ((base_count++))
    done < "$BASELINE"
fi

# Whether this run is compared: ok, none (no baseline) or other_machine.
BASELINE_STATE=ok
if [[ "$base_count" -eq 0 ]]; then
    BASELINE_STATE=none
elif [[ -n "$BASE_MACHINE" && "$BASE_MACHINE" != "$MACHINE" ]]; then
    BASELINE_STATE=other_machine
fi

# ── compare ──────────────────────────────────────────────────────────────────
declare -A DELTA VERDICT
regressions=0 improvements=0
if [[ "$BASELINE_STATE" == ok ]]; then
    for n in "${!VALUE[@]}"; do
        if [[ -z "${BASE[$n]:-}" ]]; then DELTA[$n]="new"; continue; fi
        read -r pct verdict < <(awk -v new="${VALUE[$n]}" -v old="${BASE[$n]}" -v dir="${DIR[$n]}" \
                                    -v th="$THRESHOLD" 'BEGIN{
            if (old == 0) { print "0.0 same"; exit }
            pct = (new - old) / old * 100.0;
            better = (dir == "lower_is_better") ? -pct : pct;
            v = (better < -th) ? "worse" : ((better > th) ? "better" : "same");
            printf "%+.1f %s", pct, v;
        }')
        DELTA[$n]="${pct}%" VERDICT[$n]="$verdict"
        case "$verdict" in
            worse)  ((regressions++)) ;;
            better) ((improvements++)) ;;
        esac
    done
fi

# ── JSON ─────────────────────────────────────────────────────────────────────
if [[ "$JSON" == 1 ]]; then
    # "comparable" keeps its numeric codes for whatever reads the JSON.
    declare -A STATE_CODE=([none]=0 [ok]=1 [other_machine]=2)
    printf '{\n  "machine": "%s",\n  "comparable": %s,\n  "metrics": {\n' \
           "$MACHINE" "${STATE_CODE[$BASELINE_STATE]}"
    first=1
    for n in $(printf '%s\n' "${!VALUE[@]}" | sort); do
        [[ $first == 1 ]] || printf ',\n'; first=0
        printf '    "%s": {"value": %s, "unit": "%s", "direction": "%s", "baseline": %s}' \
               "$n" "${VALUE[$n]}" "${UNIT[$n]}" "${DIR[$n]}" "${BASE[$n]:-null}"
    done
    printf '\n  },\n  "skipped": ['
    sep=""
    for s in "${skipped[@]}"; do printf '%s"%s"' "$sep" "${s%% *}"; sep=", "; done
    printf ']\n}\n'
    [[ "$regressions" -gt 0 || "$crashed_count" -gt 0 ]] && exit 1
    exit 0
fi

# ── report ───────────────────────────────────────────────────────────────────
echo
echo "Ants perf report — $(date -u +%Y-%m-%dT%H:%M:%SZ)"
echo "machine: $MACHINE"
[[ "$REPEAT" -gt 1 ]] && echo "repeat:  $REPEAT runs per benchmark, best kept"
case "$BASELINE_STATE" in
  none) echo "baseline: none at $BASELINE — run with --save-baseline to record one" ;;
  other_machine)
     echo "baseline: $BASE_DATE ($BASE_COMMIT)"
     echo "          NOT COMPARED — recorded on a different machine:"
     echo "            baseline: $BASE_MACHINE"
     echo "            this run: $MACHINE" ;;
  ok) echo "baseline: $BASE_DATE ($BASE_COMMIT), threshold ±${THRESHOLD}%" ;;
esac
[[ "$skipped_count" -gt 0 ]] && { echo; echo "not run:"; printf '  %s\n' "${skipped[@]}"; }
[[ "$crashed_count" -gt 0 ]] && { echo; echo "FAILED:"; printf '  %s\n' "${crashed[@]}"; }
# Audit TL-24 — on a full run, a baseline metric nobody reported is named.
if [[ -z "$FILTER" && "$BASELINE_STATE" == ok ]]; then
    missing=()
    for n in "${!BASE[@]}"; do [[ -n "${VALUE[$n]:-}" ]] || missing+=("$n"); done
    [[ ${#missing[@]} -gt 0 ]] && { echo; echo "in the baseline, not reported this run:"; printf '  %s\n' "${missing[@]}" | sort; }
fi
echo

printf '%-42s %12s %-9s %10s\n' "metric" "value" "unit" "vs base"
printf '%s\n' "------------------------------------------------------------------------------"

for n in $(printf '%s\n' "${!VALUE[@]}" | sort); do
    mark=""
    case "${VERDICT[$n]:-}" in
        worse)  mark="  REGRESSION" ;;
        better) mark="  improved" ;;
    esac
    printf '%-42s %12s %-9s %10s%s\n' "$n" "${VALUE[$n]}" "${UNIT[$n]}" "${DELTA[$n]:-}" "$mark"
done

echo
if [[ "$BASELINE_STATE" == ok ]]; then
    echo "$metric_count metrics — $regressions regression(s), $improvements improvement(s), threshold ±${THRESHOLD}%"
    [[ "$regressions" -gt 0 ]] && exit 1
else
    echo "$metric_count metrics recorded (not compared)"
fi
[[ "$crashed_count" -gt 0 ]] && exit 1
exit 0
