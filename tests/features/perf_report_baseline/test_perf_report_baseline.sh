#!/usr/bin/env bash
# ANTS-7806 — see spec.md beside this.
set -uo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)"
tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT
fails=0
check() { if [[ "$2" == 0 ]]; then echo "PASS  $1"; else echo "FAIL  $1"; fails=$((fails + 1)); fi; }

# perf-report finds benchmarks by source name and runs the built binary.
printf '#!/bin/sh\nprintf "ANTSPERF\\tfake.ms\\t2\\tms\\tlower_is_better\\n"\n' > "$tmp/bench_startup"
chmod +x "$tmp/bench_startup"
base="$tmp/baseline.tsv"
save() { bash "$root/tools/perf-report.sh" --build-dir "$tmp" --baseline "$base" \
             --repeat 1 --save-baseline -R '^startup$' >/dev/null 2>&1; }

save
grep -qx $'fake.ms\t2\tms\tlower_is_better' "$base"; check "INV-1 a fresh save stamps no row" $?

machine="$(grep '^# machine' "$base")"
old_rows() { printf '# date\t2001-02-03T04:05:06Z\n%s\n# commit\tOLDC\nfake.ms\t9\tms\tlower_is_better\nkept.ms\t7\tms\tlower_is_better\n' "$1" > "$base"; }
old_rows "$machine"
save
grep -qx $'# date\t2001-02-03T04:05:06Z' "$base"; check "INV-2 the header date stays" $?
grep -qx $'# commit\tOLDC' "$base"; check "INV-2 the header commit stays" $?
grep -qx $'kept.ms\t7\tms\tlower_is_better' "$base"; check "INV-2 the kept row is unchanged" $?
grep -qE $'^fake\\.ms\t2\tms\tlower_is_better\t20[0-9-]+T[0-9:]+Z\t[0-9a-z]+$' "$base"
check "INV-2 the measured row carries its own date and commit" $?

# INV-5 — rows measured on another machine are not kept under this one's name.
old_rows $'# machine\tSome other machine'
cp "$base" "$tmp/before.tsv"
save
[[ $? == 2 ]]; check "INV-5 a partial save over another machine's rows is refused" $?
cmp -s "$base" "$tmp/before.tsv"; check "INV-5 and the baseline is untouched" $?
rm -f "$base"

for flag in --build-dir --baseline --threshold --repeat -R; do
    bash "$root/tools/perf-report.sh" "$flag" >/dev/null 2>&1
    [[ $? == 2 ]]; check "INV-3 $flag without a value is a setup problem" $?
done

# A baseline from this machine, so the run is compared.
save
sed -i 's/^fake\.ms\t2\t/fake.ms\t1\t/' "$base"
json="$(bash "$root/tools/perf-report.sh" --build-dir "$tmp" --baseline "$base" --json -R '^(startup|full_paint)$' 2>/dev/null)"
[[ $? == 1 ]]; check "INV-4 --json exits 1 on a regression" $?
printf '%s' "$json" | python3 -c 'import json,sys; sys.exit(0 if json.load(sys.stdin)["skipped"] == ["bench_full_paint"] else 1)'
check "INV-4 --json lists what did not run" $?

[[ $fails == 0 ]] || { cat "$base"; exit 1; }
