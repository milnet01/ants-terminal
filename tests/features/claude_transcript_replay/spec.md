# Feature: Claude state reading is checked against real sessions

## Contract (ANTS-6324)

`tools/replay-claude-sessions.sh [days]` runs the terminal's own readers,
`ClaudeIntegration::parseTranscriptTail` and `ClaudeBgTaskTracker`, over the
Claude Code transcripts on this machine and reports what looks wrong. Nothing
in the terminal changes, and it prints file names, record types and counts,
never what a session said.

- **INV-1** — a turn that ended reads Idle. `turnEnds()` gives, for each record
  that ends a turn, the point just before the next turn record; the transcript
  cut there must read Idle, whatever other records follow the end.
- **INV-2** — a record type not in `knownTypes()` is named, with its count.
  Claude Code adding one is how earlier wrong states began.
- **INV-3** — a session quiet for an hour that does not read Idle is listed by
  how it ended, and a background task still open in one by its kind. Either can
  be right: a session closed mid-turn never wrote an end.

## Test

`test_claude_transcript_replay.cpp`: INV-1 and INV-2 on made-up transcripts,
and the run over real ones as `DISABLED_RealSessions`, which the script starts.
