#!/usr/bin/env bash
# ANTS-5629 — install the cc-job component into a scratch prefix and run the
# installed copy. No systemd --user is needed: a job starts through a stand-in.
# Args: <build dir>.
set -euo pipefail

build="$1"

prefix="$(mktemp -d "${build}/cc-job-bundle.XXXXXX")"
trap 'rm -rf "$prefix"' EXIT

cmake --install "$build" --component cc-job --prefix "$prefix" >/dev/null

# INV-1 — an executable bin/cc-job under the prefix.
bin="$prefix/bin/cc-job"
[ -x "$bin" ] || { echo "FAIL INV-1: no executable bin/cc-job under $prefix"; exit 1; }

# INV-2 — --help names what it needs.
help="$("$bin" --help)"
for need in "systemd --user" "Konsole"; do
    case "$help" in
        *"$need"*) ;;
        *) echo "FAIL INV-2: --help does not name '$need'"; exit 1 ;;
    esac
done

# INV-3 — with CC_JOB_DIR unset, the log dir is $XDG_STATE_HOME/cc-job.
state="$prefix/state"
out="$(env -u CC_JOB_DIR XDG_STATE_HOME="$state" "$bin" status)"
[ "$out" = "no jobs" ] || { echo "FAIL INV-3: status printed '$out'"; exit 1; }
[ -d "$state/cc-job" ] || { echo "FAIL INV-3: $state/cc-job was not created"; exit 1; }

# INV-4 — watch without Konsole exits 2 with a message naming it. PATH holds
# only mkdir, the one external command the script runs before watch's check.
: >"$state/cc-job/probe.log"
tools="$prefix/tools"
mkdir "$tools"
ln -s "$(command -v mkdir)" "$tools/mkdir"
bash_bin="$(command -v bash)"
set +e
msg="$(env -u CC_JOB_DIR XDG_STATE_HOME="$state" PATH="$tools" \
           "$bash_bin" "$bin" watch probe 2>&1)"
rc=$?
set -e
[ "$rc" -eq 2 ] || { echo "FAIL INV-4: watch without Konsole exited $rc, want 2"; exit 1; }
case "$msg" in
    *Konsole*) ;;
    *) echo "FAIL INV-4: watch without Konsole printed '$msg'"; exit 1 ;;
esac

# INV-5..7 — a job started through a stand-in systemd-run, which gives the job
# an empty environment apart from PATH, as a real unit's is apart from the user
# manager's. The stand-in records its arguments and the variables file's mode.
fake="$prefix/fake"
jobs="$prefix/jobs"
mkdir "$fake" "$jobs"
cat >"$fake/systemctl" <<'EOF'
#!/bin/bash
exit 1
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
    { echo "FAIL INV-5: the job saw '$(cat "$prefix/seen")', want the exported value"; exit 1; }
[ ! -s "$prefix/seen.session" ] ||
    { echo "FAIL INV-6: a session variable reached the job"; exit 1; }
[ "$(cat "$prefix/mode")" = 600 ] ||
    { echo "FAIL INV-7: the variables file had mode $(cat "$prefix/mode"), want 600"; exit 1; }
[ ! -e "$jobs/probe.env" ] ||
    { echo "FAIL INV-7: the variables file outlived the job's start"; exit 1; }
case "$(cat "$prefix/argv")" in
    *notexpanded*) echo "FAIL INV-7: an exported value is on systemd-run's command line"; exit 1 ;;
esac
case "$help" in
    *"xported"*) ;;
    *) echo "FAIL INV-5: --help does not say which variables reach a job"; exit 1 ;;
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
[ ! -s "$calls" ] || { echo "FAIL INV-8: plain status ran is-active $(wc -l <"$calls") times"; exit 1; }
[ "$(sed -n 1p <<<"$out" | cut -d: -f1)" = oldrun ] ||
    { echo "FAIL INV-9: a running job did not come first: $out"; exit 1; }
grep -q 'oldrun: running' <<<"$(sed -n 1p <<<"$out")" ||
    { echo "FAIL INV-9: the running job read as not running: $out"; exit 1; }
[ "$(sed -n 2p <<<"$out" | cut -d: -f1)" = job25 ] ||
    { echo "FAIL INV-9: the newest finished job did not follow it: $out"; exit 1; }
[ "$(sed -n 21p <<<"$out" | cut -d: -f1)" = job06 ] ||
    { echo "FAIL INV-9: finished jobs are not the newest 20: $out"; exit 1; }
grep -q '5 older finished jobs not shown.*--all' <<<"$(sed -n 22p <<<"$out")" ||
    { echo "FAIL INV-9: no line counts the rest: $out"; exit 1; }
[ "$(wc -l <<<"$out")" = 22 ] || { echo "FAIL INV-9: $(wc -l <<<"$out") lines, want 22"; exit 1; }
out="$(env CC_JOB_DIR="$many" PATH="$fake:$PATH" "$bin" status --all)"
[ "$(wc -l <<<"$out")" = 26 ] || { echo "FAIL INV-9: --all printed $(wc -l <<<"$out") lines, want 26"; exit 1; }
[ "$(sed -n 1p <<<"$out" | cut -d: -f1)" = job01 ] || { echo "FAIL INV-9: --all is not by name: $out"; exit 1; }
case "$("$bin" --help)" in *"status --all"*) ;; *) echo "FAIL INV-9: --help omits --all"; exit 1 ;; esac
# The state dir may be a symlink to a data drive, as this script's header offers.
ln -s "$many" "$prefix/many-link"
out="$(env CC_JOB_DIR="$prefix/many-link" PATH="$fake:$PATH" "$bin" status)"
[ "$(wc -l <<<"$out")" = 22 ] ||
    { echo "FAIL INV-9: a symlinked state dir listed: $out"; exit 1; }
# INV-10 — with list-units failing, status falls back to asking per job rather
# than calling a running job finished.
rm -f "$listing"
out="$(env CC_JOB_DIR="$many" PATH="$fake:$PATH" "$bin" status)"
grep -q 'oldrun: running' <<<"$(sed -n 1p <<<"$out")" ||
    { echo "FAIL INV-10: a failed list-units hid a running job: $out"; exit 1; }
[ -s "$calls" ] || { echo "FAIL INV-10: no per-job fallback ran"; exit 1; }

# INV-11 — start records the starting session, and status shows it. The probe
# above was started with CLAUDE_CODE_SESSION_ID=session-leak.
grep -qx 'owner=session-leak' "$jobs/probe.info" ||
    { echo "FAIL INV-11: start did not record the owning session"; exit 1; }
# ANTS-6844 — and lists the job under that session, for clean --mine.
grep -qx 'probe' "$jobs/owners/session-leak.list" 2>/dev/null ||
    { echo "FAIL INV-11: start did not list the job under its session"; exit 1; }
out="$(env CC_JOB_DIR="$jobs" PATH="$fake:$PATH" "$bin" status probe)"
case "$out" in
    *"session session-"*) ;;
    *) echo "FAIL INV-11: status does not show the owner: $out"; exit 1 ;;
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
[ "$rc" -eq 2 ] || { echo "FAIL INV-12: clean --mine with no session exited $rc, want 2"; exit 1; }
[ -e "$mine/done-a.log" ] || { echo "FAIL INV-12: clean --mine with no session removed a job"; exit 1; }
out="$(env CLAUDE_CODE_SESSION_ID=A CC_JOB_DIR="$mine" PATH="$fake:$PATH" "$bin" clean --mine 2>&1)"
[ ! -e "$mine/done-a.log" ] || { echo "FAIL INV-12: this session's read job was kept: $out"; exit 1; }
for kept in unread-a oldrun theirs legacy unlisted; do
    [ -e "$mine/$kept.log" ] || { echo "FAIL INV-12: clean --mine removed '$kept': $out"; exit 1; }
done
for kept in unread-a oldrun; do
    grep -q "kept $kept" <<<"$out" ||
        { echo "FAIL INV-12: clean --mine does not name '$kept' as kept: $out"; exit 1; }
done
env CLAUDE_CODE_SESSION_ID=A CC_JOB_DIR="$mine" PATH="$fake:$PATH" "$bin" clean --mine --force >/dev/null 2>&1
[ ! -e "$mine/unread-a.log" ] || { echo "FAIL INV-12: --force kept an unread job"; exit 1; }
[ -e "$mine/oldrun.log" ] || { echo "FAIL INV-12: --force removed a running job"; exit 1; }
# The running job stays listed, so a later clean --mine still finds it.
[ "$(cat "$mine/owners/A.list")" = oldrun ] ||
    { echo "FAIL INV-12: A's list after --force: $(tr '\n' ' ' <"$mine/owners/A.list")"; exit 1; }
case "$("$bin" --help)" in *"clean --mine"*) ;; *) echo "FAIL INV-12: --help omits clean --mine"; exit 1 ;; esac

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
[ "$rc" -eq 3 ] || { echo "FAIL INV-13: wait --summary exited $rc, want the job's 3"; exit 1; }
[ "$(wc -l <<<"$out")" = 3 ] || { echo "FAIL INV-13: --summary 2 printed: $out"; exit 1; }
grep -q "build: finished, exit 3.*$sum/build.log" <<<"$(sed -n 1p <<<"$out")" ||
    { echo "FAIL INV-13: the first line is not the status with the log path: $out"; exit 1; }
[ "$(sed -n 2,3p <<<"$out")" = $'line 29\nline 30' ] ||
    { echo "FAIL INV-13: --summary 2 did not end with the last two lines: $out"; exit 1; }
[ -e "$sum/build.read" ] || { echo "FAIL INV-13: a summary did not count as reading the log"; exit 1; }
out="$(env CC_JOB_DIR="$sum" PATH="$fake:$PATH" "$bin" wait build --summary)" || true
[ "$(wc -l <<<"$out")" = 6 ] || { echo "FAIL INV-13: a bare --summary printed: $out"; exit 1; }
rc=0
out="$(env CC_JOB_DIR="$sum" PATH="$fake:$PATH" "$bin" wait build --grep '^ERROR')" || rc=$?
[ "$rc" -eq 3 ] || { echo "FAIL INV-13: wait --grep exited $rc, want the job's 3"; exit 1; }
[ "$(sed -n '2,$p' <<<"$out")" = $'ERROR at 7\nERROR at 19' ] ||
    { echo "FAIL INV-13: --grep did not print the matching lines: $out"; exit 1; }
out="$(env CC_JOB_DIR="$sum" PATH="$fake:$PATH" "$bin" wait build --summary 1 --grep '^ERROR')" || true
[ "$(sed -n '2,$p' <<<"$out")" = 'ERROR at 19' ] ||
    { echo "FAIL INV-13: --summary 1 --grep did not keep the last match: $out"; exit 1; }
# A --grep that matched nothing showed nothing, so the log stays unread and
# clean still refuses it (album-builder lost a suite's output this way).
cp "$sum/build.log" "$sum/quiet.log"; cp "$sum/build.exit" "$sum/quiet.exit"
cp "$sum/build.info" "$sum/quiet.info"
env CC_JOB_DIR="$sum" PATH="$fake:$PATH" "$bin" wait quiet --grep '^NO SUCH LINE' >/dev/null || true
[ ! -e "$sum/quiet.read" ] ||
    { echo "FAIL INV-13: a --grep that printed no line counted as reading the log"; exit 1; }
env CC_JOB_DIR="$sum" PATH="$fake:$PATH" "$bin" clean quiet >/dev/null 2>&1 || true
[ -e "$sum/quiet.log" ] ||
    { echo "FAIL INV-13: clean removed a log only an empty --grep had touched"; exit 1; }
out="$(env CC_JOB_DIR="$sum" PATH="$fake:$PATH" "$bin" wait build)" || true
[ "$(wc -l <<<"$out")" = 1 ] || { echo "FAIL INV-13: a plain wait printed more than the status: $out"; exit 1; }
rc=0
env CC_JOB_DIR="$sum" PATH="$fake:$PATH" "$bin" wait build --sumary >/dev/null 2>&1 || rc=$?
[ "$rc" -eq 2 ] || { echo "FAIL INV-13: an unknown wait option exited $rc, want 2"; exit 1; }
case "$("$bin" --help)" in *"--summary"*"--grep"*) ;; *) echo "FAIL INV-13: --help omits --summary or --grep"; exit 1 ;; esac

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
out="$(prune prune 2>&1)" || { echo "FAIL INV-14: prune failed: $out"; exit 1; }
[ ! -e "$old/owners/GONE.list" ] || { echo "FAIL INV-14: prune kept an ended session's list"; exit 1; }
[ -e "$old/owners/LIVE.list" ] && [ -e "$old/owners/RECENT.list" ] ||
    { echo "FAIL INV-14: prune removed a live or recent session's list"; exit 1; }
for gone in old-gone old-none; do
    [ ! -e "$old/$gone.log" ] && [ ! -e "$old/$gone.info" ] && [ ! -e "$old/$gone.exit" ] ||
        { echo "FAIL INV-14: prune kept '$gone': $out"; exit 1; }
done
for kept in old-live young-gone oldrun; do
    [ -e "$old/$kept.log" ] || { echo "FAIL INV-14: prune removed '$kept': $out"; exit 1; }
done
case "$out" in *"removed 2 "*"30 days"*) ;; *) echo "FAIL INV-14: prune reported: $out"; exit 1 ;; esac
out="$(prune prune --older-than 5 2>&1)"
[ ! -e "$old/young-gone.log" ] || { echo "FAIL INV-14: --older-than 5 kept a 10-day job: $out"; exit 1; }
[ -e "$old/old-live.log" ] || { echo "FAIL INV-14: --older-than removed a live session's job"; exit 1; }
[ -e "$old/oldrun.log" ] || { echo "FAIL INV-14: --older-than removed a running job"; exit 1; }
rc=0
prune prune --older-than soon >/dev/null 2>&1 || rc=$?
[ "$rc" -eq 2 ] || { echo "FAIL INV-14: a non-numeric limit exited $rc, want 2"; exit 1; }
# start prunes, then not again that day, then again once the stamp is a day old.
mkold auto-1 GONE 40
prune start fresh -- true >/dev/null
[ ! -e "$old/auto-1.log" ] || { echo "FAIL INV-14: start did not prune an old job"; exit 1; }
[ -e "$old/fresh.log" ] || { echo "FAIL INV-14: start's prune removed the job it started"; exit 1; }
mkold auto-2 GONE 40
prune start fresh -- true >/dev/null
[ -e "$old/auto-2.log" ] || { echo "FAIL INV-14: start pruned twice in one day"; exit 1; }
touch -d "2 days ago" "$old/.pruned"
prune start fresh -- true >/dev/null
[ ! -e "$old/auto-2.log" ] || { echo "FAIL INV-14: start did not prune a day later"; exit 1; }
case "$("$bin" --help)" in *"prune"*"--older-than"*) ;; *) echo "FAIL INV-14: --help omits prune"; exit 1 ;; esac

# INV-15 — start under a reused name keeps an unread log as <name>.prev and
# says so; a read log is cleared. clean and prune remove the .prev with the job.
re="$prefix/reuse"
mkdir "$re"
: >"$re/.pruned"   # keep start's daily prune out of this check
rerun() { env CC_JOB_DIR="$re" PATH="$fake:$PATH" "$bin" "$@"; }
echo "first output" >"$re/again.log"; echo 0 >"$re/again.exit"
out="$(rerun start again -- true)"
[ "$(cat "$re/again.prev" 2>/dev/null)" = "first output" ] ||
    { echo "FAIL INV-15: start dropped an unread log: $out"; exit 1; }
case "$out" in *"$re/again.prev"*) ;; *) echo "FAIL INV-15: start did not name the kept log: $out"; exit 1 ;; esac
echo "second output" >"$re/again.log"
out="$(rerun start again -- true)"
[ "$(cat "$re/again.prev")" = "second output" ] ||
    { echo "FAIL INV-15: a second unread log did not replace the older .prev"; exit 1; }
echo "read output" >"$re/again.log"; : >"$re/again.read"
out="$(rerun start again -- true)"
[ "$(cat "$re/again.prev")" = "second output" ] ||
    { echo "FAIL INV-15: start moved a log that tail had shown"; exit 1; }
case "$out" in *".prev"*) echo "FAIL INV-15: start named a .prev for a read log: $out"; exit 1 ;; esac
[ "$(rerun status --all | wc -l)" = 1 ] ||
    { echo "FAIL INV-15: status --all listed the .prev as a job: $(rerun status --all)"; exit 1; }
rerun clean again --force >/dev/null
[ ! -e "$re/again.prev" ] || { echo "FAIL INV-15: clean left the .prev behind"; exit 1; }
echo "old" >"$re/stale.log"; echo 0 >"$re/stale.exit"; echo kept >"$re/stale.prev"
touch -d "40 days ago" "$re/stale.log"
rerun prune >/dev/null
[ ! -e "$re/stale.prev" ] || { echo "FAIL INV-15: prune left the .prev behind"; exit 1; }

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
[ "$rc" -eq 2 ] || { echo "FAIL INV-17: waiting on another project's job exited $rc, want 2: $out"; exit 1; }
case "$out" in *"$prefix/theirs"*"--foreign"*) ;; *) echo "FAIL INV-17: the refusal names neither the job's folder nor --foreign: $out"; exit 1 ;; esac
[ ! -e "$fj/gate.read" ] || { echo "FAIL INV-17: a refused wait counted as reading the log"; exit 1; }
fwait "$prefix/mine" sess-a gate --foreign >/dev/null || { echo "FAIL INV-17: --foreign did not wait"; exit 1; }
fwait "$prefix/mine" sess-b gate >/dev/null || { echo "FAIL INV-17: the owner was refused from another folder"; exit 1; }
fwait "$prefix/theirs" sess-a gate >/dev/null || { echo "FAIL INV-17: a restarted session was refused in the job's own folder"; exit 1; }
fwait "$prefix/mine" "" gate >/dev/null || { echo "FAIL INV-17: a caller with no session id was refused"; exit 1; }
printf 'cwd=%s\nowner=sess-b\n' "$prefix/mine" >"$fj/gate.info"
fwait "$prefix/mine/sub" sess-a gate >/dev/null || { echo "FAIL INV-17: a subfolder of the job's folder was refused"; exit 1; }
printf 'cwd=%s\nowner=sess-b\n' "$prefix/min" >"$fj/gate.info"
rc=0; fwait "$prefix/mine" sess-a gate >/dev/null || rc=$?
[ "$rc" -eq 2 ] || { echo "FAIL INV-17: a folder that only shares a name prefix passed as the job's own"; exit 1; }
printf 'cwd=%s\n' "$prefix/theirs" >"$fj/gate.info"
fwait "$prefix/mine" sess-a gate >/dev/null || { echo "FAIL INV-17: a record with no owner was refused"; exit 1; }
case "$("$bin" --help)" in *"--foreign"*) ;; *) echo "FAIL INV-17: --help omits --foreign"; exit 1 ;; esac

# INV-18 — tail takes its count bare or after -n, and refuses anything else.
tailj() { env CC_JOB_DIR="$sum" PATH="$fake:$PATH" "$bin" tail build "$@"; }
want=$'line 29\nline 30'
[ "$(tailj 2)" = "$want" ] || { echo "FAIL INV-18: tail build 2 printed: $(tailj 2)"; exit 1; }
[ "$(tailj -n 2 2>&1)" = "$want" ] || { echo "FAIL INV-18: tail build -n 2 printed: $(tailj -n 2 2>&1)"; exit 1; }
[ "$(tailj | wc -l)" = 32 ] || { echo "FAIL INV-18: a bare tail did not print the whole short log"; exit 1; }
for bad in "-n" "-n x" "two" "2 3"; do
    rm -f "$sum/build.read"; rc=0
    # shellcheck disable=SC2086 # split on purpose: each case is an argument list
    tailj $bad >/dev/null 2>&1 || rc=$?
    [ "$rc" -eq 2 ] || { echo "FAIL INV-18: tail build $bad exited $rc, want 2"; exit 1; }
    [ ! -e "$sum/build.read" ] || { echo "FAIL INV-18: a refused tail counted as reading the log"; exit 1; }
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
    { echo "FAIL INV-16: clean a stopped: $(tr '\n' ' ' <"$stopped")"; exit 1; }

echo "PASS: $bin installs, names its needs, logs under XDG_STATE_HOME, refuses watch without Konsole, forwards exported variables, lists status cheaply, records and cleans by owner, summarises a finished job, prunes old jobs, keeps an unread log on a reused name, closes only its own job's watch window, refuses to wait on another project's job, takes tail -n"
