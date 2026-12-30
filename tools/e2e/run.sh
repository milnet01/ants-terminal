# shellcheck shell=bash
# ANTS-2049 — e2e harness driver, sourced by smoke.sh and cases.sh (not
# executed directly).
#
# ANTS-4518 — the directive above, not a shebang: this file is SOURCED and has
# no business being executable. It is what SC2148 asks for on a library, and it
# lets the gate check the file instead of skipping it.
#
# launch_e2e / call_e2e / teardown_e2e drive a throwaway `--e2e` Ants instance
# over its own RemoteControl socket, with an isolated profile (all three XDG
# dirs) so it never touches the user's socket, config, session, or caches
# (INV-3). Teardown reaps every spawned instance + temp dir via an EXIT trap
# (INV-6). NO `cmake --build` anywhere — the harness runs an already-built
# binary (INV-7).
#
# The binary defaults to build-fast/ants-terminal (INV-7 — never build/, so a
# harness run can't relink the tree the user's instance was built from);
# override with ANTS_E2E_BIN (the ctest wiring points it at the built target).

ANTS_E2E_BIN="${ANTS_E2E_BIN:-build-fast/ants-terminal}"

# Both waits poll every 0.25 s.
E2E_READY_S=10      # launch_e2e: until the socket answers
E2E_TEXT_WAIT_S=15  # wait_text: until the needle appears
E2E_MIN_COLS=40     # launch_e2e: a grid narrower than this is still pre-layout

# Assertions. The sourcing script reports $fails at the end.
fails=0
pass() { echo "PASS  $*"; }
fail() { echo "FAIL  $*"; fails=$((fails + 1)); }
# has HAYSTACK NEEDLE — plain-substring match (needle is not a regex).
has()  { grep -qF "$2" <<<"$1"; }

# Per-tag state: a tag names one isolated instance (default "main"); each
# further tag is another instance with its own socket and profile.
declare -A _E2E_SOCK _E2E_DIR _E2E_ART _E2E_PID
_E2E_TAGS=()

# launch_e2e [tag] [--no-e2e] [--no-artifact-dir]
#   Spawns an isolated instance and blocks until its socket answers tab-list
#   (or E2E_READY_S). --no-e2e launches without --e2e, so the instance refuses
#   the inject verbs; --no-artifact-dir leaves ANTS_E2E_ARTIFACT_DIR unset, so
#   grab-image has nowhere to write.
launch_e2e() {
    local tag="main" e2eflag=(--e2e) set_art=1 a
    for a in "$@"; do
        case "$a" in
            --no-e2e)          e2eflag=() ;;
            --no-artifact-dir) set_art=0 ;;
            --*)               echo "launch_e2e: unknown flag $a" >&2; return 2 ;;
            *)                 tag="$a" ;;
        esac
    done

    local d; d="$(mktemp -d "${TMPDIR:-/tmp}/ants-e2e-${tag}.XXXXXX")" || return 1
    mkdir -p "$d/cfg/ants-terminal" "$d/data" "$d/cache" "$d/art"
    _E2E_SOCK[$tag]="$d/e2e.sock"
    _E2E_DIR[$tag]="$d"
    e2e_write_config "$tag"
    _E2E_ART[$tag]="$d/art"
    _E2E_TAGS+=("$tag")

    local art_env=()
    [[ "$set_art" == 1 ]] && art_env=(ANTS_E2E_ARTIFACT_DIR="$d/art")

    env ANTS_REMOTE_SOCKET="$d/e2e.sock" \
        XDG_CONFIG_HOME="$d/cfg" \
        XDG_DATA_HOME="$d/data" \
        XDG_CACHE_HOME="$d/cache" \
        "${art_env[@]}" \
        "$ANTS_E2E_BIN" "${e2eflag[@]}" >/dev/null 2>&1 &
    _E2E_PID[$tag]=$!

    # Readiness: the socket file existing is not enough — the server must
    # accept and answer. Poll tab-list (socket-dispatchable) until ok, or
    # E2E_READY_S pass.
    # `_` rather than a named variable: the body counts iterations and never
    # reads the counter, and the conventional throwaway says so without a
    # suppression directive to keep true (ANTS-4518).
    for _ in $(seq 1 $((E2E_READY_S * 4))); do
        if call_e2e '{"cmd":"tab-list"}' "$tag" 2>/dev/null | grep -q '"ok":true'; then
            e2e_wait_layout "$tag"
            return
        fi
        kill -0 "${_E2E_PID[$tag]}" 2>/dev/null \
            || { echo "launch_e2e[$tag]: instance exited before ready" >&2; return 1; }
        sleep 0.25
    done
    echo "launch_e2e[$tag]: socket not ready after ${E2E_READY_S}s" >&2
    return 1
}

# e2e_cols TAG — the grid's width: get-text pads each screen row to it.
e2e_cols() {
    local t
    t=$(call_e2e '{"cmd":"get-text","lines":1}' "$1" 2>/dev/null \
        | sed -n 's/.*"text":"\([^"]*\)".*/\1/p')
    echo "${#t}"
}

# e2e_wait_layout TAG — ANTS-7205: the socket can answer before the window
#   has its real size. Wait until the width is at least E2E_MIN_COLS and
#   unchanged across one poll, which outlasts the terminal's resize settle
#   (kResizeSettleMs), so a case starts at the size it was written for.
e2e_wait_layout() {
    local prev=-1 cols=0
    for _ in $(seq 1 $((E2E_READY_S * 4))); do
        cols=$(e2e_cols "$1")
        (( cols >= E2E_MIN_COLS && cols == prev )) && return 0
        prev=$cols
        sleep 0.25
    done
    echo "launch_e2e[$1]: grid still ${cols} columns wide after ${E2E_READY_S}s" >&2
    return 1
}

# call_e2e '<json>' [tag=main]
#   Sends a raw JSON verb to the tag's socket, echoes the reply. Exit code is
#   runClient's: 0 ok / 2 verb refusal / 1 transport. A refusal is expected
#   (the caller parses ok/code), so this does not treat exit 2 as fatal.
call_e2e() {
    local json="$1" tag="${2:-main}"
    ANTS_REMOTE_SOCKET="${_E2E_SOCK[$tag]}" "$ANTS_E2E_BIN" --remote-json "$json"
}

# e2e_write_config TAG [MEMBERS] — write TAG's profile config.json, plus
#   MEMBERS (JSON object members, such as '"theme": "Nord"').
#   remote_control_enabled opens the socket: it defaults false, so a throwaway
#   profile's socket would never open. It is also what keeps a --no-e2e
#   instance reachable, so the gate test proves the inject gate is --e2e and
#   not the open socket: config opens the socket, only --e2e sets m_e2eMode.
#   ANTS-5558 — the welcome dialog opens on a first launch and would take
#   keyboard focus from the injected keystrokes; mark it already shown. What's
#   New (ANTS-2171) would too, so say a later version has been seen.
e2e_write_config() {
    local f="${_E2E_DIR[$1]}/cfg/ants-terminal/config.json"
    printf '{"remote_control_enabled": true, "ui.welcome_shown": true, "ui.last_seen_version": "9999"%s}\n' "${2:+, $2}" > "$f"
    chmod 600 "$f"
}

# wait_text TAG NEEDLE [LINES] — poll get-text until NEEDLE appears, or
#   E2E_TEXT_WAIT_S pass, and print the last text read. ANTS-5012: one read
#   after a fixed sleep failed under ASan in CI, where the instance can take
#   longer than the sleep.
#   ANTS-7193 — running out of time says on stderr what the terminal did show:
#   an empty reply is a dead socket, a prompt with no output a lost command.
wait_text() {
    local tag="$1" needle="$2" req='{"cmd":"get-text"}' t=""
    [[ -n "${3:-}" ]] && req="{\"cmd\":\"get-text\",\"lines\":$3}"
    for _ in $(seq 1 $((E2E_TEXT_WAIT_S * 4))); do
        t=$(call_e2e "$req" "$tag")
        has "$t" "$needle" && { printf '%s' "$t"; return; }
        sleep 0.25
    done
    echo "wait_text[$tag]: no '$needle' in ${E2E_TEXT_WAIT_S}s; grid $(e2e_cols "$tag") cols;" \
         "reply ends: $(tr -s ' ' <<<"$t" | tail -c 400)" >&2
    printf '%s' "$t"
}

# e2e_art [tag=main] — echo the tag's artifact dir (for building grab paths).
e2e_art() { echo "${_E2E_ART[${1:-main}]}"; }

teardown_e2e() {
    (( ${#_E2E_TAGS[@]} == 0 )) && return 0
    local tag
    for tag in "${_E2E_TAGS[@]}"; do
        [[ -n "${_E2E_PID[$tag]:-}" ]] && kill "${_E2E_PID[$tag]}" 2>/dev/null
    done
    for tag in "${_E2E_TAGS[@]}"; do
        [[ -n "${_E2E_PID[$tag]:-}" ]] && wait "${_E2E_PID[$tag]}" 2>/dev/null
        [[ -n "${_E2E_DIR[$tag]:-}"  ]] && rm -rf "${_E2E_DIR[$tag]}"
    done
    _E2E_TAGS=()
}
trap teardown_e2e EXIT
