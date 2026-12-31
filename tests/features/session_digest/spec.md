# Session digest (ANTS-5166 and ANTS-5165)

Both verbs read the same record of a main Claude Code session. All fixtures
in `test_session_digest.cpp` are synthetic.

- **INV-1** — The record gives the session id, known start and end times,
  branch, last real prompt and last assistant text (300 characters each).
  Ignore helper turns, command output, summaries, hooks and notifications.
- **INV-2** — Show up to ten open items of 120 characters each from the
  latest TodoWrite list or TaskCreate and TaskUpdate sequence.
- **INV-3** — List the 15 most recent distinct successful project edits
  relative to the root. Count all distinct edits in `files_edited_total`.
- **INV-4** — Keep the five most recent commands whose last run failed.
  Keep 200 characters of the command, a known exit code and the final
  three output lines within 300 characters. Accept structured shell results.
- **INV-5** — Keep five confirmed git subjects and ten distinct roadmap ids
  from commit messages and roadmap calls. Conversation text supplies no ids.
- **INV-6** — A missing result in the last assistant turn or a user stop
  sets `interrupted`.
- **INV-7** — Scrub secrets before clipping, remove controls and label the
  record as data.
- **INV-8** — Read the last 32 MiB once. Skip partial, malformed, unknown
  and over-256-KiB lines. Omit the start time when the head is outside the window.
- **INV-9** — Above 2,500 compact JSON bytes, mark `trimmed`, drop tails,
  then the reply, then tasks beyond five, then files beyond five. If still
  over, shorten lists from the end until the record fits.
- **INV-10** — Use only the project's own main transcripts. Orientation
  skips files written in the last minute and requires an end within seven
  days. Digest mode reads the newest main session or a named one.
- **INV-11** — Both handlers expose the record and the returns schema
  declares the arguments the handler forwards.
