#!/usr/bin/env bash
# ants-terminal Stop hook — drift-check launcher.
# Spec: docs/specs/ANTS-1252-token-saving-hook-pack.md § 1.4
# Side-effect-only (INV-10 → zero stdout). Exits 0 always.
#
# Architecture:
# - flock on PID-file (INV-11) prevents overlapping runs across the
#   ~2-3 s window the Qt6 ants-helper takes to scan the build.
# - Backgrounds the actual check so the hook returns within 100 ms.
# - Logs failures to ~/.cache/ants-terminal/drift-check.log so silent
#   backgrounding doesn't hide breakage (cold-eyes L8).
# - Writes `.ants-audit-pending` ONLY inside ANTS_PROJECT_ROOT (INV-9).

set -u

# shellcheck source=hooks/_common.sh disable=SC1091
case "$0" in */*) . "${0%/*}/_common.sh" ;; *) . ./_common.sh ;; esac   # ANTS-7380 — no fork

ants_in_project_or_exit

# We require `flock` (util-linux) and the ants-helper binary on PATH.
# Either missing → silent no-op per INV-1.
command -v flock >/dev/null 2>&1 || exit 0
command -v ants-helper >/dev/null 2>&1 || exit 0

cache_dir="${HOME}/.cache/ants-terminal"
mkdir -p "$cache_dir" 2>/dev/null || exit 0

logfile="$cache_dir/drift-check.log"
project_root="$ANTS_PROJECT_ROOT"
# ANTS-7302 — one lock per project root, so a check in a second repository
# or worktree runs beside this one instead of giving up.
lockfile="$cache_dir/drift-check-$(printf '%s' "$project_root" | cksum | cut -d' ' -f1).lock"
marker="$project_root/.ants-audit-pending"

# INV-9 belt-and-braces: refuse a project root of "/", "/home", "/root",
# "/tmp" or $HOME before writing the marker. _common.sh's gate already
# refuses these; this repeats the same rule on the same string, so it
# guards against a change to the gate, not against a symlink moved on disk.
case "$project_root" in
    /|/home|/root|/tmp|"${HOME:-/nonexistent}") exit 0 ;;
esac
[ -d "$project_root" ] || exit 0

# Background the heavy lifting so Stop returns within 100 ms.
(
    # INV-11 — flock with -n: if a drift-check of this project is still
    # running, bail without contention. Lock-fd 9 is the canonical bash idiom.
    exec 9>"$lockfile"
    if ! flock -n 9; then exit 0; fi
    ants_cap_log "$logfile" 262144   # ANTS-6518 — 256 KiB

    # ants-helper writes a JSON object to stdout, exit code 3 = drift.
    if out="$(ants-helper drift-check --repo-root "$project_root" 2>>"$logfile")"; then
        rc=0
    else
        rc=$?
    fi

    if [ "$rc" -eq 3 ]; then
        # ANTS-6459 — mktemp makes a fresh file, so a symlink planted in the
        # working tree is never written through; mv replaces a symlinked
        # marker rather than following it.
        tmp="$(mktemp "$marker.XXXXXX" 2>>"$logfile")" || exit 0
        if printf '%s\n' "$out" > "$tmp" 2>>"$logfile"; then
            mv -f "$tmp" "$marker" 2>>"$logfile" || rm -f "$tmp"
        else
            rm -f "$tmp"
        fi
    elif [ "$rc" -eq 0 ]; then
        # Clean — clear stale marker if any.
        rm -f "$marker" 2>>"$logfile"
    else
        printf '[%s] ants-helper rc=%s out=%s\n' \
            "$(date -Iseconds)" "$rc" "$out" >>"$logfile" 2>/dev/null
    fi
) >/dev/null 2>&1 &

exit 0
