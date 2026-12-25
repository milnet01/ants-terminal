#!/usr/bin/env bash
# ANTS-5629 — install the cc-job component into a scratch prefix and run the
# installed copy. No systemd --user is needed: a job starts through a stand-in.
# Args: <build dir>.
# No -e: a failed check is counted and the rest still run.
set -uo pipefail

failures=0
fail() { echo "FAIL $*"; failures=$((failures + 1)); }

build="$1"

prefix="$(mktemp -d "${build}/cc-job-bundle.XXXXXX")" || exit 1
trap 'rm -rf "$prefix"' EXIT

cmake --install "$build" --component cc-job --prefix "$prefix" >/dev/null || exit 1

# INV-1 — an executable bin/cc-job under the prefix.
bin="$prefix/bin/cc-job"
# Everything below runs this binary, so without it nothing else can be checked.
[ -x "$bin" ] || { fail "INV-1: no executable bin/cc-job under $prefix"; exit 1; }

# INV-2 — --help names what it needs.
help="$("$bin" --help)"
for need in "systemd --user" "Konsole"; do
    case "$help" in
        *"$need"*) ;;
        *) fail "INV-2: --help does not name '$need'" ;;
    esac
done

# INV-3 — with CC_JOB_DIR unset, the log dir is $XDG_STATE_HOME/cc-job.
state="$prefix/state"
out="$(env -u CC_JOB_DIR XDG_STATE_HOME="$state" "$bin" status)"
[ "$out" = "no jobs" ] || { fail "INV-3: status printed '$out'"; }
[ -d "$state/cc-job" ] || { fail "INV-3: $state/cc-job was not created"; }

# INV-4 — watch without Konsole exits 2 with a message naming it. PATH holds
# only mkdir, the one external command the script runs before watch's check.
: >"$state/cc-job/probe.log"
tools="$prefix/tools"
mkdir "$tools"
ln -s "$(command -v mkdir)" "$tools/mkdir"
bash_bin="$(command -v bash)"
rc=0
msg="$(env -u CC_JOB_DIR XDG_STATE_HOME="$state" PATH="$tools" \
           "$bash_bin" "$bin" watch probe 2>&1)" || rc=$?
[ "$rc" -eq 2 ] || { fail "INV-4: watch without Konsole exited $rc, want 2"; }
case "$msg" in
    *Konsole*) ;;
    *) fail "INV-4: watch without Konsole printed '$msg'" ;;
esac

# INV-5..7 — a job started through a stand-in systemd-run, which gives the job
# an empty environment apart from PATH, as a real unit's is apart from the user
# manager's. The stand-in records its arguments and the variables file's mode.
fake="$prefix/fake"
jobs="$prefix/jobs"
mkdir "$fake" "$jobs"
cat >"$fake/systemctl" <<'EOF'
#!/bin/bash
exit 3
EOF
cat >"$fake/systemd-run" <<EOF
#!/bin/bash
printf '%s\n' "\$*" >"$prefix/argv"
stat -c %a "$jobs/probe.env" >"$prefix/mode"
while [[ \$1 == --* ]]; do shift; done
exec env -i PATH="\$PATH" "\$@"
EOF
chmod +x "$fake/systemctl" "$fake/systemd-run"

value=$'two words "quoted" $notexpanded\nsecond line'
env CC_JOB_DIR="$jobs" PATH="$fake:$PATH" PROBE_VALUE="$value" \
    CLAUDE_CODE_SESSION_ID=session-leak ANTS_MCP_SOCKET=session-leak \
    "$bin" start probe -- bash -c \
    'printf "%s" "$PROBE_VALUE" >"$0"; printf "%s" "${CLAUDE_CODE_SESSION_ID:-}${ANTS_MCP_SOCKET:-}" >"$0.session"' \
    "$prefix/seen" >/dev/null

[ "$(cat "$prefix/seen")" = "$value" ] ||
    { fail "INV-5: the job saw '$(cat "$prefix/seen")', want the exported value"; }
[ ! -s "$prefix/seen.session" ] ||
    { fail "INV-6: a session variable reached the job"; }
[ "$(cat "$prefix/mode")" = 600 ] ||
    { fail "INV-7: the variables file had mode $(cat "$prefix/mode"), want 600"; }
[ ! -e "$jobs/probe.env" ] ||
    { fail "INV-7: the variables file outlived the job's start"; }
case "$(cat "$prefix/argv")" in
    *notexpanded*) fail "INV-7: an exported value is on systemd-run's command line" ;;
esac
case "$help" in
    *"xported"*) ;;
    *) fail "INV-5: --help does not say which variables reach a job" ;;
esac

# INV-8..10 — plain status over more jobs than it shows. A stand-in systemctl
# counts is-active calls: 26 jobs must cost none of them.
many="$prefix/many"
mkdir "$many"
for i in $(seq -w 1 25); do
    : >"$many/job$i.log"
    echo 0 >"$many/job$i.exit"
    echo "started=2026-01-$i" >"$many/job$i.info"
    touch -d "2026-01-$i 12:00:00" "$many/job$i.log"
done
: >"$many/oldrun.log"
touch -d "2020-01-01 12:00:00" "$many/oldrun.log"
calls="$prefix/is-active-calls"
: >"$calls"
listing="$prefix/listing"
cat >"$fake/systemctl" <<EOF
#!/bin/bash
for a in "\$@"; do
    case "\$a" in
        list-units) [ -f "$listing" ] || exit 1
                    echo "cc-job-oldrun.service loaded active running stand-in"; exit 0 ;;
        is-active)  echo x >>"$calls"
                    case "\$*" in *cc-job-oldrun.service*) exit 0 ;; esac; exit 3 ;;
    esac
done
exit 1
EOF
: >"$listing"
out="$(env CC_JOB_DIR="$many" PATH="$fake:$PATH" "$bin" status)"
[ ! -s "$calls" ] || { fail "INV-8: plain status ran is-active $(wc -l <"$calls") times"; }
[ "$(sed -n 1p <<<"$out" | cut -d: -f1)" = oldrun ] ||
    { fail "INV-9: a running job did not come first: $out"; }
grep -q 'oldrun: running' <<<"$(sed -n 1p <<<"$out")" ||
    { fail "INV-9: the running job read as not running: $out"; }
[ "$(sed -n 2p <<<"$out" | cut -d: -f1)" = job25 ] ||
    { fail "INV-9: the newest finished job did not follow it: $out"; }
[ "$(sed -n 21p <<<"$out" | cut -d: -f1)" = job06 ] ||
    { fail "INV-9: finished jobs are not the newest 20: $out"; }
grep -q '5 older finished jobs not shown.*--all' <<<"$(sed -n 22p <<<"$out")" ||
    { fail "INV-9: no line counts the rest: $out"; }
[ "$(wc -l <<<"$out")" = 22 ] || { fail "INV-9: $(wc -l <<<"$out") lines, want 22"; }
out="$(env CC_JOB_DIR="$many" PATH="$fake:$PATH" "$bin" status --all)"
[ "$(wc -l <<<"$out")" = 26 ] || { fail "INV-9: --all printed $(wc -l <<<"$out") lines, want 26"; }
[ "$(sed -n 1p <<<"$out" | cut -d: -f1)" = job01 ] || { fail "INV-9: --all is not by name: $out"; }
case "$("$bin" --help)" in *"status --all"*) ;; *) fail "INV-9: --help omits --all" ;; esac
# The state dir may be a symlink to a data drive, as this script's header offers.
ln -s "$many" "$prefix/many-link"
out="$(env CC_JOB_DIR="$prefix/many-link" PATH="$fake:$PATH" "$bin" status)"
[ "$(wc -l <<<"$out")" = 22 ] ||
    { fail "INV-9: a symlinked state dir listed: $out"; }
out="$(env CC_JOB_DIR="$prefix/many-link" PATH="$fake:$PATH" "$bin" status --all)"
[ "$(wc -l <<<"$out")" = 26 ] ||
    { fail "INV-9: --all through a symlinked state dir listed: $out"; }
# INV-10 — with list-units failing, status falls back to asking per job rather
# than calling a running job finished.
rm -f "$listing"
out="$(env CC_JOB_DIR="$many" PATH="$fake:$PATH" "$bin" status)"
grep -q 'oldrun: running' <<<"$(sed -n 1p <<<"$out")" ||
    { fail "INV-10: a failed list-units hid a running job: $out"; }
[ -s "$calls" ] || { fail "INV-10: no per-job fallback ran"; }

# INV-11 — start records the starting session, and status shows it. The probe
# above was started with CLAUDE_CODE_SESSION_ID=session-leak.
grep -qx 'owner=session-leak' "$jobs/probe.info" ||
    { fail "INV-11: start did not record the owning session"; }
# ANTS-6844 — and lists the job under that session, for clean --mine.
grep -qx 'probe' "$jobs/owners/session-leak.list" 2>/dev/null ||
    { fail "INV-11: start did not list the job under its session"; }
out="$(env CC_JOB_DIR="$jobs" PATH="$fake:$PATH" "$bin" status probe)"
case "$out" in
    *session-leak*) fail "INV-11: status shows more than eight characters of the owner: $out" ;;
    *"session session-"*) ;;
    *) fail "INV-11: status does not show the owner: $out" ;;
esac

# INV-12 — clean --mine removes only this session's finished jobs whose output
# was read; --force drops the read condition, never the running one.
mine="$prefix/mine"
mkdir "$mine"
mkjob() { # <name> <owner, or empty> <read|unread>; listed as start lists it
    echo out >"$mine/$1.log"; echo 0 >"$mine/$1.exit"
    { echo "started=2026-01-01"; if [ -n "$2" ]; then echo "owner=$2"; fi; } >"$mine/$1.info"
    if [ "$3" = read ]; then : >"$mine/$1.read"; fi
    if [ -n "$2" ]; then mkdir -p "$mine/owners"; echo "$1" >>"$mine/owners/$2.list"; fi
}
mkjob done-a A read; mkjob unread-a A unread; mkjob oldrun A read
mkjob theirs B read; mkjob legacy "" read
# ANTS-6844 — clean --mine reads A's list, not every record: a name A listed
# that B has since reused is B's, and a record of A's that no list names (a
# job started before the lists) is left to prune.
echo theirs >>"$mine/owners/A.list"
mkjob unlisted A read
sed -i '/^unlisted$/d' "$mine/owners/A.list"
rm -f "$mine/oldrun.exit"   # oldrun is the job the stand-in systemctl reports running
: >"$listing"
rc=0
env -u CLAUDE_CODE_SESSION_ID CC_JOB_DIR="$mine" PATH="$fake:$PATH" "$bin" clean --mine \
    >/dev/null 2>&1 || rc=$?
[ "$rc" -eq 2 ] || { fail "INV-12: clean --mine with no session exited $rc, want 2"; }
[ -e "$mine/done-a.log" ] || { fail "INV-12: clean --mine with no session removed a job"; }
out="$(env CLAUDE_CODE_SESSION_ID=A CC_JOB_DIR="$mine" PATH="$fake:$PATH" "$bin" clean --mine 2>&1)"
[ ! -e "$mine/done-a.log" ] || { fail "INV-12: this session's read job was kept: $out"; }
for kept in unread-a oldrun theirs legacy unlisted; do
    [ -e "$mine/$kept.log" ] || { fail "INV-12: clean --mine removed '$kept': $out"; }
done
for kept in unread-a oldrun; do
    grep -q "kept $kept" <<<"$out" ||
        { fail "INV-12: clean --mine does not name '$kept' as kept: $out"; }
done
env CLAUDE_CODE_SESSION_ID=A CC_JOB_DIR="$mine" PATH="$fake:$PATH" "$bin" clean --mine --force >/dev/null 2>&1
[ ! -e "$mine/unread-a.log" ] || { fail "INV-12: --force kept an unread job"; }
[ -e "$mine/oldrun.log" ] || { fail "INV-12: --force removed a running job"; }
# The running job stays listed, so a later clean --mine still finds it.
[ "$(cat "$mine/owners/A.list")" = oldrun ] ||
    { fail "INV-12: A's list after --force: $(tr '\n' ' ' <"$mine/owners/A.list")"; }
case "$("$bin" --help)" in *"clean --mine"*) ;; *) fail "INV-12: --help omits clean --mine" ;; esac

# INV-12 — an interrupted clean --mine keeps the list. The stand-in kills the
# cleaner's process group as it closes the second job's watch window.
cut="$prefix/cut"
mkdir -p "$cut/owners" "$prefix/killbin"
for j in cut1 cut2; do
    echo out >"$cut/$j.log"; echo 0 >"$cut/$j.exit"; : >"$cut/$j.read"
    printf 'started=2026-01-01\nowner=K\n' >"$cut/$j.info"
    echo "$j" >>"$cut/owners/K.list"
done
cat >"$prefix/killbin/systemctl" <<EOF
#!/bin/bash
case "\$*" in
    *cc-job-watch-*) echo x >>"$prefix/watched"
        [ "\$(wc -l <"$prefix/watched")" -lt 2 ] || kill -9 0 ;;
    *list-units*) ;;
    *) exit 3 ;;
esac
EOF
chmod +x "$prefix/killbin/systemctl"
setsid -w env CLAUDE_CODE_SESSION_ID=K CC_JOB_DIR="$cut" PATH="$prefix/killbin:$PATH" \
    "$bin" clean --mine >/dev/null 2>&1 || true
[ -e "$cut/cut2.log" ] || { fail "INV-12: the interrupting stand-in did not interrupt"; }
env CLAUDE_CODE_SESSION_ID=K CC_JOB_DIR="$cut" PATH="$fake:$PATH" "$bin" clean --mine >/dev/null 2>&1
[ ! -e "$cut/cut2.log" ] || { fail "INV-12: an interrupted clean --mine forgot the remaining job"; }

# INV-13 — wait --summary prints the status line and the last N lines; --grep
# prints the matching lines instead. Both exit with the job's code and count as
# reading the log. The stand-in systemctl reports this job as not running.
sum="$prefix/sum"
mkdir "$sum"
{ for i in $(seq 1 30); do echo "line $i"; if [ "$i" = 7 ] || [ "$i" = 19 ]; then echo "ERROR at $i"; fi; done; } \
    >"$sum/build.log"
echo 3 >"$sum/build.exit"
echo "started=2026-01-01" >"$sum/build.info"
rc=0
out="$(env CC_JOB_DIR="$sum" PATH="$fake:$PATH" "$bin" wait build --summary 2)" || rc=$?
[ "$rc" -eq 3 ] || { fail "INV-13: wait --summary exited $rc, want the job's 3"; }
[ "$(wc -l <<<"$out")" = 3 ] || { fail "INV-13: --summary 2 printed: $out"; }
grep -q "build: finished, exit 3.*$sum/build.log" <<<"$(sed -n 1p <<<"$out")" ||
    { fail "INV-13: the first line is not the status with the log path: $out"; }
[ "$(sed -n 2,3p <<<"$out")" = $'line 29\nline 30' ] ||
    { fail "INV-13: --summary 2 did not end with the last two lines: $out"; }
[ -e "$sum/build.read" ] || { fail "INV-13: a summary did not count as reading the log"; }
out="$(env CC_JOB_DIR="$sum" PATH="$fake:$PATH" "$bin" wait build --summary)" || true
[ "$(wc -l <<<"$out")" = 6 ] || { fail "INV-13: a bare --summary printed: $out"; }
rc=0
out="$(env CC_JOB_DIR="$sum" PATH="$fake:$PATH" "$bin" wait build --grep '^ERROR')" || rc=$?
[ "$rc" -eq 3 ] || { fail "INV-13: wait --grep exited $rc, want the job's 3"; }
[ "$(sed -n '2,$p' <<<"$out")" = $'ERROR at 7\nERROR at 19' ] ||
    { fail "INV-13: --grep did not print the matching lines: $out"; }
out="$(env CC_JOB_DIR="$sum" PATH="$fake:$PATH" "$bin" wait build --summary 1 --grep '^ERROR')" || true
[ "$(sed -n '2,$p' <<<"$out")" = 'ERROR at 19' ] ||
    { fail "INV-13: --summary 1 --grep did not keep the last match: $out"; }
# A --grep that matched nothing showed nothing, so the log stays unread and
# clean still refuses it (album-builder lost a suite's output this way).
cp "$sum/build.log" "$sum/quiet.log"; cp "$sum/build.exit" "$sum/quiet.exit"
cp "$sum/build.info" "$sum/quiet.info"
env CC_JOB_DIR="$sum" PATH="$fake:$PATH" "$bin" wait quiet --grep '^NO SUCH LINE' >/dev/null || true
[ ! -e "$sum/quiet.read" ] ||
    { fail "INV-13: a --grep that printed no line counted as reading the log"; }
env CC_JOB_DIR="$sum" PATH="$fake:$PATH" "$bin" clean quiet >/dev/null 2>&1 || true
[ -e "$sum/quiet.log" ] ||
    { fail "INV-13: clean removed a log only an empty --grep had touched"; }
out="$(env CC_JOB_DIR="$sum" PATH="$fake:$PATH" "$bin" wait build)" || true
[ "$(wc -l <<<"$out")" = 1 ] || { fail "INV-13: a plain wait printed more than the status: $out"; }
rc=0
env CC_JOB_DIR="$sum" PATH="$fake:$PATH" "$bin" wait build --sumary >/dev/null 2>&1 || rc=$?
[ "$rc" -eq 2 ] || { fail "INV-13: an unknown wait option exited $rc, want 2"; }
case "$("$bin" --help)" in *"--summary"*"--grep"*) ;; *) fail "INV-13: --help omits --summary or --grep" ;; esac

# INV-20 — summary names what passed and failed, for each runner it reads. The
# stand-in systemctl reports every job here as not running.
sm="$prefix/summary"
proj="$prefix/proj"
mkdir -p "$sm" "$proj/sub" "$proj/.ants" "$proj-two"
git init -q "$proj"
result() { cat >"$sm/$1.log"; echo "$2" >"$sm/$1.exit"; echo "cwd=$proj/sub" >"$sm/$1.info"; }
summary() { env CC_JOB_DIR="$sm" PATH="$fake:$PATH" "$bin" summary "$@"; }
# want <job> <lines after the status line>
want() {
    local got; got="$(summary "$1" | sed 1d)"
    [ "$got" = "$2" ] || fail "INV-20: summary $1 printed: $got"
}
result ct 8 <<'EOF'
[  FAILED  ] 1 test, listed below:
[  FAILED  ] Inner.Case

67% tests passed, 1 tests failed out of 3

The following tests did not run:
	  3 - Baz (Skipped)

The following tests FAILED:
	  2 - Foo.Bar (Failed)
Errors while running CTest
EOF
want ct $'ctest: 2 passed, 1 failed\nfailed: Foo.Bar (Failed)'
printf '\033[31mFAILED\033[0m tests/a.py::t - boom\n=== 1 failed, 10 passed, 2 skipped in 1.20s ===\n' | result py 1
want py $'pytest: 10 passed, 1 failed\nfailed: tests/a.py::t'
result ca 101 <<'EOF'
test a::b ... ok
test a::c ... FAILED
test result: FAILED. 1 passed; 1 failed; 0 ignored; 0 measured
test result: ok. 4 passed; 0 failed; 0 ignored; 0 measured
EOF
want ca $'cargo test: 5 passed, 1 failed\nfailed: a::c'
result gt 1 <<'EOF'
[       OK ] X.Y (0 ms)
[  FAILED  ] X.Z/0, where GetParam() = 3 (1 ms)
[  PASSED  ] 1 test.
[  FAILED  ] 1 test, listed below:
[  FAILED  ] X.Z/0, where GetParam() = 3
EOF
want gt $'GoogleTest: 1 passed, 1 failed\nfailed: X.Z/0'
echo '100% tests passed, 0 tests failed out of 12' | result good 0
want good 'ctest: 12 passed, 0 failed'
# No runner in the log: the lines that look like errors, less the known noise.
echo 'harmless' >"$proj/.ants/job-noise"
result bd 1 <<'EOF'
[1/2] Building CXX object error.cpp.o
g++ -Werror -c foo.cpp
foo.cpp:3: error: bad
error: a harmless one
EOF
want bd 'foo.cpp:3: error: bad'
# Tests passed and the job still failed: the error lines say why.
printf '100%% tests passed, 0 tests failed out of 12\nfatal: no space left\n' | result late 1
want late $'ctest: 12 passed, 0 failed\nfatal: no space left'
for i in 1 2 3; do echo "error: $i"; done | result many 1
[ "$(summary many 2 | sed 1d)" = $'error: 1\nerror: 2\n... 1 more; the log has them' ] ||
    { fail "INV-20: summary many 2 printed: $(summary many 2)"; }
grep -q '^ct: finished, exit 8' <<<"$(summary ct)" ||
    { fail "INV-20: the first line is not the status: $(summary ct)"; }
[ -e "$sm/ct.read" ] || { fail "INV-20: a summary did not count as reading the log"; }
echo 'all fine' | result quiet 0
summary quiet >/dev/null
[ ! -e "$sm/quiet.read" ] || { fail "INV-20: a summary that found nothing counted as reading the log"; }
rc=0; summary ct none >/dev/null 2>&1 || rc=$?
[ "$rc" -eq 2 ] || { fail "INV-20: a bad line count exited $rc, want 2"; }
case "$("$bin" --help)" in *"cc-job summary"*) ;; *) fail "INV-20: --help omits summary" ;; esac

# INV-21 — status --here lists only the jobs started in this project, and each
# line names the folder.
hr="$prefix/here"
mkdir "$hr"
git init -q "$prefix/empty"
for pair in "inside $proj/sub" "root $proj" "beside $proj-two"; do
    read -r name dir <<<"$pair"
    : >"$hr/$name.log"; echo 0 >"$hr/$name.exit"; echo "cwd=$dir" >"$hr/$name.info"
done
here() { (cd "$1" && shift && env CC_JOB_DIR="$hr" PATH="$fake:$PATH" "$bin" status "$@"); }
for args in "--here" "--all --here"; do
    # shellcheck disable=SC2086 # split on purpose: each case is an argument list
    out="$(here "$proj/sub" $args)"
    [ "$(cut -d: -f1 <<<"$out" | sort | tr '\n' ' ')" = "inside root " ] ||
        { fail "INV-21: status $args in the project listed: $out"; }
done
grep -q " — in $proj/sub — log: " <<<"$out" || { fail "INV-21: no folder on the line: $out"; }
[ "$(here "$proj" --all | wc -l)" = 3 ] || { fail "INV-21: status --all left a job out"; }
[ "$(here "$prefix/empty" --here)" = "no jobs started in $prefix/empty" ] ||
    { fail "INV-21: a project with no jobs printed: $(here "$prefix/empty" --here)"; }
rc=0; here "$proj" root --here >/dev/null 2>&1 || rc=$?
[ "$rc" -eq 2 ] || { fail "INV-21: a name with --here exited $rc, want 2"; }
case "$("$bin" --help)" in *"--here"*) ;; *) fail "INV-21: --help omits --here" ;; esac

# INV-14 — prune removes finished jobs older than the limit whose session has
# ended, read or not; start runs it at most once a day. The stand-in systemctl
# reports oldrun as running.
old="$prefix/old"
cfg="$prefix/claude"
mkdir -p "$old" "$cfg/sessions"
echo '{"pid":1,"sessionId":"LIVE","cwd":"/"}' >"$cfg/sessions/1.json"
mkold() { # <name> <owner, or empty> <age in days>
    echo out >"$old/$1.log"; echo 0 >"$old/$1.exit"
    { echo "started=2026-01-01"; if [ -n "$2" ]; then echo "owner=$2"; fi; } >"$old/$1.info"
    touch -d "$3 days ago" "$old/$1.log"
}
prune() { env CC_JOB_DIR="$old" CLAUDE_CONFIG_DIR="$cfg" PATH="$fake:$PATH" "$bin" "$@"; }
mkold old-gone GONE 40; mkold old-none "" 40; mkold old-live LIVE 40
mkold young-gone GONE 10; mkold oldrun GONE 40
rm -f "$old/oldrun.exit"
# ANTS-6844 — an ended session's owner list goes once it is as old; a live
# session's, or a recent one, stays.
mkdir -p "$old/owners"
for s in GONE LIVE RECENT; do echo x >"$old/owners/$s.list"; done
touch -d "40 days ago" "$old/owners/GONE.list" "$old/owners/LIVE.list"
: >"$listing"
out="$(prune prune 2>&1)" || { fail "INV-14: prune failed: $out"; }
[ ! -e "$old/owners/GONE.list" ] || { fail "INV-14: prune kept an ended session's list"; }
[ -e "$old/owners/LIVE.list" ] && [ -e "$old/owners/RECENT.list" ] ||
    { fail "INV-14: prune removed a live or recent session's list"; }
for gone in old-gone old-none; do
    [ ! -e "$old/$gone.log" ] && [ ! -e "$old/$gone.info" ] && [ ! -e "$old/$gone.exit" ] ||
        { fail "INV-14: prune kept '$gone': $out"; }
done
for kept in old-live young-gone oldrun; do
    [ -e "$old/$kept.log" ] || { fail "INV-14: prune removed '$kept': $out"; }
done
case "$out" in *"removed 2 "*"30 days"*) ;; *) fail "INV-14: prune reported: $out" ;; esac
out="$(prune prune --older-than 5 2>&1)"
[ ! -e "$old/young-gone.log" ] || { fail "INV-14: --older-than 5 kept a 10-day job: $out"; }
[ -e "$old/old-live.log" ] || { fail "INV-14: --older-than removed a live session's job"; }
[ -e "$old/oldrun.log" ] || { fail "INV-14: --older-than removed a running job"; }
rc=0
prune prune --older-than soon >/dev/null 2>&1 || rc=$?
[ "$rc" -eq 2 ] || { fail "INV-14: a non-numeric limit exited $rc, want 2"; }
# start prunes, then not again that day, then again once the stamp is a day old.
mkold auto-1 GONE 40
prune start fresh -- true >/dev/null
[ ! -e "$old/auto-1.log" ] || { fail "INV-14: start did not prune an old job"; }
[ -e "$old/fresh.log" ] || { fail "INV-14: start's prune removed the job it started"; }
mkold auto-2 GONE 40
prune start fresh -- true >/dev/null
[ -e "$old/auto-2.log" ] || { fail "INV-14: start pruned twice in one day"; }
touch -d "2 days ago" "$old/.pruned"
prune start fresh -- true >/dev/null
[ ! -e "$old/auto-2.log" ] || { fail "INV-14: start did not prune a day later"; }
case "$("$bin" --help)" in *"prune"*"--older-than"*) ;; *) fail "INV-14: --help omits prune" ;; esac

# INV-15 — start under a reused name keeps an unread log as <name>.prev and
# says so; a read log is cleared. clean and prune remove the .prev with the job.
re="$prefix/reuse"
mkdir "$re"
: >"$re/.pruned"   # keep start's daily prune out of this check
rerun() { env CC_JOB_DIR="$re" PATH="$fake:$PATH" "$bin" "$@"; }
echo "first output" >"$re/again.log"; echo 0 >"$re/again.exit"
out="$(rerun start again -- true)"
[ "$(cat "$re/again.prev" 2>/dev/null)" = "first output" ] ||
    { fail "INV-15: start dropped an unread log: $out"; }
case "$out" in *"$re/again.prev"*) ;; *) fail "INV-15: start did not name the kept log: $out" ;; esac
echo "second output" >"$re/again.log"
out="$(rerun start again -- true)"
[ "$(cat "$re/again.prev")" = "second output" ] ||
    { fail "INV-15: a second unread log did not replace the older .prev"; }
echo "read output" >"$re/again.log"; : >"$re/again.read"
out="$(rerun start again -- true)"
[ "$(cat "$re/again.prev")" = "second output" ] ||
    { fail "INV-15: start moved a log that tail had shown"; }
case "$out" in *".prev"*) fail "INV-15: start named a .prev for a read log: $out" ;; esac
[ "$(rerun status --all | wc -l)" = 1 ] ||
    { fail "INV-15: status --all listed the .prev as a job: $(rerun status --all)"; }
rerun clean again --force >/dev/null
[ ! -e "$re/again.prev" ] || { fail "INV-15: clean left the .prev behind"; }
echo "old" >"$re/stale.log"; echo 0 >"$re/stale.exit"; echo kept >"$re/stale.prev"
touch -d "40 days ago" "$re/stale.log"
rerun prune >/dev/null
[ ! -e "$re/stale.prev" ] || { fail "INV-15: prune left the .prev behind"; }

# INV-17 — wait refuses a job another session started from another folder; the
# same session, the same folder (or one inside it), --foreign, a record with no
# owner and a caller with no session id all still wait.
fj="$prefix/foreign"
mkdir -p "$fj" "$prefix/mine/sub" "$prefix/theirs"
echo "all green" >"$fj/gate.log"; echo 0 >"$fj/gate.exit"
printf 'cwd=%s\nowner=sess-b\n' "$prefix/theirs" >"$fj/gate.info"
fwait() { # <caller's folder> <caller's session, or empty> <wait args...>
    local dir=$1 me=$2; shift 2
    (cd "$dir" && env CC_JOB_DIR="$fj" CLAUDE_CODE_SESSION_ID="$me" PATH="$fake:$PATH" "$bin" wait "$@" 2>&1)
}
rc=0; out="$(fwait "$prefix/mine" sess-a gate --summary)" || rc=$?
[ "$rc" -eq 2 ] || { fail "INV-17: waiting on another project's job exited $rc, want 2: $out"; }
case "$out" in *"$prefix/theirs"*"--foreign"*) ;; *) fail "INV-17: the refusal names neither the job's folder nor --foreign: $out" ;; esac
[ ! -e "$fj/gate.read" ] || { fail "INV-17: a refused wait counted as reading the log"; }
fwait "$prefix/mine" sess-a gate --foreign >/dev/null || { fail "INV-17: --foreign did not wait"; }
fwait "$prefix/mine" sess-b gate >/dev/null || { fail "INV-17: the owner was refused from another folder"; }
fwait "$prefix/theirs" sess-a gate >/dev/null || { fail "INV-17: a restarted session was refused in the job's own folder"; }
fwait "$prefix/mine" "" gate >/dev/null || { fail "INV-17: a caller with no session id was refused"; }
printf 'cwd=%s\nowner=sess-b\n' "$prefix/mine" >"$fj/gate.info"
fwait "$prefix/mine/sub" sess-a gate >/dev/null || { fail "INV-17: a subfolder of the job's folder was refused"; }
printf 'cwd=%s\nowner=sess-b\n' "$prefix/min" >"$fj/gate.info"
rc=0; fwait "$prefix/mine" sess-a gate >/dev/null || rc=$?
[ "$rc" -eq 2 ] || { fail "INV-17: a folder that only shares a name prefix passed as the job's own"; }
printf 'cwd=%s\n' "$prefix/theirs" >"$fj/gate.info"
fwait "$prefix/mine" sess-a gate >/dev/null || { fail "INV-17: a record with no owner was refused"; }
case "$("$bin" --help)" in *"--foreign"*) ;; *) fail "INV-17: --help omits --foreign" ;; esac

# INV-18 — tail takes its count bare or after -n, and refuses anything else.
tailj() { env CC_JOB_DIR="$sum" PATH="$fake:$PATH" "$bin" tail build "$@"; }
want=$'line 29\nline 30'
[ "$(tailj 2)" = "$want" ] || { fail "INV-18: tail build 2 printed: $(tailj 2)"; }
[ "$(tailj -n 2 2>&1)" = "$want" ] || { fail "INV-18: tail build -n 2 printed: $(tailj -n 2 2>&1)"; }
[ "$(tailj | wc -l)" = 32 ] || { fail "INV-18: a bare tail did not print the whole short log"; }
for bad in "-n" "-n x" "two" "2 3"; do
    rm -f "$sum/build.read"; rc=0
    # shellcheck disable=SC2086 # split on purpose: each case is an argument list
    tailj $bad >/dev/null 2>&1 || rc=$?
    [ "$rc" -eq 2 ] || { fail "INV-18: tail build $bad exited $rc, want 2"; }
    [ ! -e "$sum/build.read" ] || { fail "INV-18: a refused tail counted as reading the log"; }
done

# A running job's log is not read yet: its later output would be lost.
rn="$prefix/running"
mkdir "$rn" "$prefix/runbin"
printf '#!/bin/bash\nexit 0\n' >"$prefix/runbin/systemctl"
chmod +x "$prefix/runbin/systemctl"
echo "1 tests passed, 0 tests failed out of 1" >"$rn/live.log"
for verb in tail summary; do
    env CC_JOB_DIR="$rn" PATH="$prefix/runbin:$PATH" "$bin" "$verb" live >/dev/null 2>&1
    [ ! -e "$rn/live.read" ] || { fail "INV-18: $verb on a running job counted as reading its whole log"; }
    rm -f "$rn/live.read"
done

# INV-16 — clean <name> closes that job's watch window and no other job's.
# The stand-in systemctl lists three watch units and records each unit a stop
# names, matching a pattern as systemd does.
ww="$prefix/watch"
mkdir "$ww"
stopped="$prefix/stopped"
: >"$stopped"
cat >"$fake/systemctl" <<EOF
#!/bin/bash
units="cc-job-watch-a-123.service cc-job-watch-a-b-456.service cc-job-watch-a-2-789.service"
case "\$*" in
    *list-units*) for u in \$units; do echo "\$u loaded active running stand-in"; done; exit 0 ;;
    *is-active*)  exit 3 ;;
    *stop*)       for u in \$units; do [[ \$u == \${@: -1} ]] && echo "\$u" >>"$stopped"; done; exit 0 ;;
esac
exit 1
EOF
chmod +x "$fake/systemctl"
echo 0 >"$ww/a.exit"
env CC_JOB_DIR="$ww" PATH="$fake:$PATH" "$bin" clean a >/dev/null
[ "$(cat "$stopped")" = "cc-job-watch-a-123.service" ] ||
    { fail "INV-16: clean a stopped: $(tr '\n' ' ' <"$stopped")"; }

# INV-19 — systemctl exiting 1 means it could not ask, not that the job ended.
# The stand-in fails its first calls, then reports the job running once, then
# ended; the job's exit code is written with that last answer.
na="$prefix/noanswer"
mkdir "$na"
echo busy >"$na/long.log"
echo "owner=me" >"$na/long.info"
cat >"$fake/systemctl" <<'EOF'
#!/bin/bash
echo "Failed to connect to user scope bus" >&2
exit 1
EOF
nj() { env CC_JOB_DIR="$na" CLAUDE_CODE_SESSION_ID=me PATH="$fake:$PATH" "$bin" "$@" 2>&1; }
case "$(nj status long)" in
    *unknown*) ;;
    *) fail "INV-19: status with no answer said '$(nj status long)'" ;;
esac
mkdir "$na/owners"
for cmd in "clean long --force" "clean --mine --force" "prune --older-than 1" "start long -- true"; do
    echo long >"$na/owners/me.list"
    touch -d "2020-01-01" "$na/long.log"
    # shellcheck disable=SC2086 # split on purpose: each case is an argument list
    nj $cmd >/dev/null
    [ "$(cat "$na/long.log" 2>/dev/null)" = busy ] && [ -e "$na/long.info" ] ||
        { fail "INV-19: '$cmd' removed a job that may be running"; echo busy >"$na/long.log"; echo "owner=me" >"$na/long.info"; }
done
cat >"$fake/systemctl" <<EOF
#!/bin/bash
echo x >>"$prefix/asked"
case "\$(wc -l <"$prefix/asked")" in
    1) exit 1 ;;
    2) exit 0 ;;
esac
echo 7 >"$na/long.exit"
exit 3
EOF
rc=0
out="$(nj wait long)" || rc=$?
[ "$rc" -eq 7 ] || { fail "INV-19: wait after one missed answer exited $rc, want 7: $out"; }

# INV-20 — an invalid noise pattern, a NUL byte and a named exception hide no
# error line.
es="$prefix/errs"
mkdir -p "$es" "$prefix/noisy/.ants"
git init -q "$prefix/noisy"   # its own project, not the repo this runs in
printf '#!/bin/bash\nexit 3\n' >"$fake/systemctl"
errsum() { env CC_JOB_DIR="$es" PATH="$fake:$PATH" "$bin" summary "$1" 2>&1; }
errjob() { echo 1 >"$es/$1.exit"; echo "cwd=$prefix/noisy" >"$es/$1.info"; }
echo '(' >"$prefix/noisy/.ants/job-noise"
echo "error: x" >"$es/badnoise.log"; errjob badnoise
out="$(errsum badnoise)"
case "$out" in *"error: x"*) ;; *) fail "INV-20: an invalid noise pattern hid the error: $out" ;; esac
case "$out" in *job-noise*) ;; *) fail "INV-20: the invalid noise file is not named: $out" ;; esac
rm "$prefix/noisy/.ants/job-noise"
printf 'a\0b\nerror: boom\n' >"$es/binary.log"; errjob binary
out="$(errsum binary)"
case "$out" in *"error: boom"*) ;; *) fail "INV-20: a NUL byte hid the error lines: $out" ;; esac
printf 'Traceback (most recent call last):\nTypeError: bad\nAssertionError\n' >"$es/py.log"; errjob py
out="$(errsum py)"
case "$out" in *"TypeError: bad"*AssertionError*) ;; *) fail "INV-20: a named exception was not shown: $out" ;; esac

# INV-21 — a job started through a symlinked path is listed by --here.
mkdir "$prefix/repo"
git init -q "$prefix/repo"
ln -s "$prefix/repo" "$prefix/repo-link"
ln_jobs="$prefix/linkjobs"
mkdir "$ln_jobs"
linked() { (cd "$prefix/repo-link" && env CC_JOB_DIR="$ln_jobs" PATH="$fake:$PATH" "$bin" "$@" 2>&1); }
cat >"$fake/systemd-run" <<'EOF'
#!/bin/bash
while [[ $1 == --* ]]; do shift; done
exec env -i PATH="$PATH" "$@"
EOF
linked start linked -- true >/dev/null
out="$(linked status --here)"
case "$out" in *"linked: finished"*) ;; *) fail "INV-21: --here missed a job started through a symlink: $out" ;; esac

# INV-5 — exported variables named like the runner's own redirect nothing.
echo precious >"$prefix/precious-a"; echo precious >"$prefix/precious-b"
env vars="$prefix/precious-a" rec="$prefix/precious-b" log="$prefix/precious-b" \
    CC_JOB_DIR="$ln_jobs" PATH="$fake:$PATH" "$bin" start shadow -- \
    bash -c 'printf "%s|%s|%s\n" "$vars" "$rec" "$log"' >/dev/null
[ "$(cat "$prefix/precious-a" 2>/dev/null)" = precious ] && [ "$(cat "$prefix/precious-b")" = precious ] ||
    { fail "INV-5: an exported vars, rec or log reached the runner's own files"; }
[ "$(cat "$ln_jobs/shadow.log")" = "$prefix/precious-a|$prefix/precious-b|$prefix/precious-b" ] && [ "$(cat "$ln_jobs/shadow.exit" 2>/dev/null)" = 0 ] ||
    { fail "INV-5: the job lost its log, its exit code or its variable"; }

# INV-22 — two starts of one name at once: one starts, the other is refused.
cat >"$fake/systemctl" <<EOF
#!/bin/bash
case "\$*" in *is-active*) [ -e "$prefix/active" ] && exit 0; exit 3 ;; esac
exit 0
EOF
cat >"$fake/systemd-run" <<EOF
#!/bin/bash
sleep 1
: >"$prefix/active"
EOF
race() { env CC_JOB_DIR="$ln_jobs" PATH="$fake:$PATH" "$bin" start twin -- true >"$prefix/race$1" 2>&1; }
race 1 & first=$!
race 2 & second=$!
rc1=0; rc2=0
wait "$first" || rc1=$?
wait "$second" || rc2=$?
[ $((rc1 + rc2)) -eq 2 ] && grep -q 'already running' "$prefix/race1" "$prefix/race2" ||
    { fail "INV-22: two starts of one name exited $rc1 and $rc2: $(cat "$prefix/race1" "$prefix/race2")"; }

[ "$failures" -eq 0 ] || { echo "$failures check(s) failed"; exit 1; }
echo "PASS: $bin installs, names its needs, logs under XDG_STATE_HOME, refuses watch without Konsole, forwards exported variables, lists status cheaply, records and cleans by owner, summarises a finished job, names failed tests, lists one project's jobs, prunes old jobs, keeps an unread log on a reused name, closes only its own job's watch window, refuses to wait on another project's job, takes tail -n"
