#!/bin/bash
# ANTS-6324 — check the status bar's Claude state reading against real sessions.
#
#   tools/replay-claude-sessions.sh [days]
#
# Reads the transcripts of the last 3 days, or `days`; allow minutes a day. Prints file names,
# record types and counts, never what a session said. Exits non-zero when an
# ended turn does not read Idle or a record type is new. Contract:
# tests/features/claude_transcript_replay/spec.md.
set -euo pipefail
cd "$(dirname "$0")/.."
bundle=${ANTS_REPLAY_BUNDLE:-build/test_claude}
[[ -x $bundle ]] || { echo "build it first: cmake --build build --target test_claude" >&2; exit 2; }
ANTS_REPLAY_DAYS=${1:-3} \
ANTS_REPLAY_DIR=${ANTS_REPLAY_DIR:-${CLAUDE_CONFIG_DIR:-$HOME/.claude}/projects} \
QT_QPA_PLATFORM=offscreen \
    "$bundle" --gtest_also_run_disabled_tests --gtest_brief=1 \
              --gtest_filter=ClaudeTranscriptReplay.DISABLED_RealSessions
