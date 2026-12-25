#!/usr/bin/env bash
# tools/asan-nightly.sh — keep build-asan warm overnight (user ruling
# 2026-10-10).
#
# The push gate's sanitizer leg runs only when build-asan is a few build
# steps behind (ANTS-4118's cost gate in tools/local-ci.sh); otherwise it is
# skipped and nothing sanitizes the push until GitHub's nightly run. Building
# the tree each night keeps that leg cheap enough to run.
#
# Builds only; the sanitized suite stays the push gate's. Shares
# build-asan/.ants-build.lock with that gate, because two ninjas in one tree
# corrupt it: whichever arrives second steps aside. Honours the gate's
# interrupted marker: a marked tree is rebuilt cold and the marker cleared,
# and a build this script loses to a signal leaves the marker behind.
#
#   tools/asan-nightly.sh            build now
#   tools/asan-nightly.sh --install  install a systemd --user timer (03:30; a
#                                    missed run happens after the next boot)
#   tools/asan-nightly.sh --remove   remove that timer
#
# Exit: 0 built, skipped or (un)installed; 1 build failed; 4 the build lock
# could not be opened; 143 interrupted.
set -uo pipefail
repo_root="$(cd "$(dirname "$(readlink -f "$0")")/.." && pwd)"
asan_dir="${ANTS_ASAN_DIR:-$repo_root/build-asan}"
asan_marker="$asan_dir/.ants-prepush-interrupted"
unit_dir="${XDG_CONFIG_HOME:-$HOME/.config}/systemd/user"
unit=ants-asan-nightly

case "${1:-}" in
    --install)
        mkdir -p "$unit_dir" || exit 1
        # Quoted, because systemd splits ExecStart on spaces and reads % as the
        # start of a specifier.
        exec_path=$repo_root/tools/asan-nightly.sh
        exec_path=${exec_path//\\/\\\\}
        exec_path=${exec_path//\"/\\\"}
        exec_path=${exec_path//%/%%}
        cat > "$unit_dir/$unit.service" <<EOF
[Unit]
Description=Ants Terminal: keep build-asan warm for the push gate

[Service]
Type=oneshot
ExecStart="$exec_path"
Nice=19
IOSchedulingClass=idle
EOF
        cat > "$unit_dir/$unit.timer" <<EOF
[Unit]
Description=Ants Terminal: nightly build-asan catch-up

[Timer]
OnCalendar=*-*-* 03:30
Persistent=true

[Install]
WantedBy=timers.target
EOF
        systemctl --user daemon-reload && systemctl --user enable --now "$unit.timer"
        exit $? ;;
    --remove)
        systemctl --user disable --now "$unit.timer" 2>/dev/null
        rm -f "$unit_dir/$unit.service" "$unit_dir/$unit.timer"
        systemctl --user daemon-reload
        exit 0 ;;
    "") ;;
    *) echo "asan-nightly: unknown argument '$1' (--install, --remove or nothing)" >&2
       exit 2 ;;
esac

if [[ ! -f "$asan_dir/CMakeCache.txt" ]]; then
    echo "asan-nightly: no build tree at $asan_dir — nothing to warm."
    exit 0
fi

# Wait for the machine-wide build lock (ANTS-4906) first, holding it from
# here on: a queued nightly then neither holds the tree from the push gate
# (ANTS-7933) nor leaves it marked if it is stopped while it waits
# (ANTS-7932). build-lock.sh holds the lock on fd 9, so the tree uses fd 8.
if [[ -z "${ANTS_ASAN_NIGHTLY_LOCKED:-}" ]]; then
    ANTS_ASAN_NIGHTLY_LOCKED=1 exec "$repo_root/tools/build-lock.sh" "$0"
fi

exec 8>"$asan_dir/.ants-build.lock"
if ! flock -n 8; then
    echo "asan-nightly: $asan_dir is being built by something else — skipped."
    exit 0
fi

clean=()
if [[ -f "$asan_marker" ]]; then
    echo "asan-nightly: $asan_dir was interrupted mid-build — rebuilding it cold."
    clean=(--clean-first)
fi

# shellcheck source=tools/build-marker-lib.sh
. "$repo_root/tools/build-marker-lib.sh"
if ! marked_build "$asan_marker" asan-nightly cmake --build "$asan_dir" "${clean[@]}"; then
    echo "asan-nightly: the build failed; the push gate will report it." >&2
    exit 1
fi
echo "asan-nightly: $asan_dir is warm."
