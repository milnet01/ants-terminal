#!/usr/bin/env bash
# ants-terminal UserPromptSubmit hook — keeps a copy of how the project's files
# look before Claude's next step (ANTS-5171), so Go Back can undo that step,
# files deleted by a command included.
#
# Claude waits for this hook, so no command of the step runs before the copy is
# made. ants-mcpd reads the payload, the switch and the project, and gives up
# after 4 s. Its output would reach Claude, and exit 2 would stop the prompt:
# so this prints nothing and exits 0 whatever happens.
#
# Not gated on `.ants-project`: it runs in every git project.

set -u

# shellcheck source=hooks/_common.sh disable=SC1091
. "${0%/*}/_common.sh"

mcpd="$(ants_mcpd)"
[ -n "$mcpd" ] && "$mcpd" --snapshot-turn >/dev/null 2>&1
exit 0
