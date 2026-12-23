# claude_transcript_robustness — feature spec

Two previously-silent failure modes in the Claude Code integration:

1. **Tail-window drops events > 32 KB.** `parseTranscriptForState` read
   the last 32 KB of the JSONL transcript and skipped the first line
   after the seek as "likely truncated". If the final event (usually a
   `tool_result` carrying inline file contents) exceeded 32 KB, the
   whole tail landed inside that one event, the firstLine-skip ate it,
   and the parser returned with zero events. State decisions silently
   fell back to "unchanged".

2. **`decodeProjectPath` mangled paths with embedded hyphens.** Claude
   Code encodes an absolute path by replacing every `/` with `-`. The
   encoding is lossy: `my-project` and `my/project` produce the same
   encoded string. The decoder previously replaced every `-` with `/`
   unconditionally, so `~/my-project/sub-dir` round-tripped as
   `~/my/project/sub/dir`.

A third fix — rendering `thinking` content blocks in
`ClaudeTranscriptDialog::formatEntry` — is a GUI-level presentation
change covered by code review rather than this spec (the dialog is a
`QDialog` and needs a `QApplication`; the fix is 10 lines of HTML
formatting with no branching logic worth automating).

## Invariants asserted here

**INV-1** — Transcript tail grows until it contains a line boundary.
Given a transcript whose final event is a single-line, 40 KB user
`tool_result`, `parseTranscriptForState` must still resolve to the
correct post-event state (the thinking/user event IS the state
determinant in this case).

**INV-2** — Tail-growth is bounded. A pathological transcript (bytes
with no newline anywhere) must return without consuming unbounded
memory. The bound is the `kMaxTailWindow` constant beside `parseTranscriptTail`,
one byte past `kMaxTranscriptRecordBytes` (ANTS-5089).

**INV-3** — Hyphens in leaf directory names survive decoding. Given a
real directory at `<tmp>/my-project`, `decodeProjectPath` must resolve
an encoding of that path back to the original, not to
`<tmp>/my/project`.

**INV-4** — Hyphens in intermediate segments survive decoding.
`<tmp>/my-project/sub` decoded from `-<tmp>-my-project-sub` must
return the original path when `<tmp>/my-project/sub` exists and
`<tmp>/my/project/sub` does not.

**INV-5** — Absence of filesystem hints falls back to legacy behavior.
When neither `withSep` nor `withHyphen` exists on disk, the decoder
defaults to `/` — matching the pre-0.7.14 behavior for absolute paths
without embedded hyphens, so well-formed cases don't regress.

**INV-6** — Legacy case unchanged. `-mnt-Storage-Scripts-Linux-Ants`
where `/mnt/Storage/Scripts/Linux/Ants` exists still decodes to
`/mnt/Storage/Scripts/Linux/Ants`.

**INV-7** — `findClaudeChildPid` still detects a direct child (ANTS-1845).
After the early-out refactor (both the kernel-children fast path and the
`/proc`-scan fallback now check each candidate's binary inline and return
on the first Claude match, instead of building a full child list and
re-looping), a `claude`-named direct child of the calling process must
still be returned by `findClaudeChildPid(getpid())`. This is the live
detection primitive (runs every 2 s per tab); a regression silently
disables every Claude status indicator, so the behaviour is pinned with a
real spawned child rather than source-grep. Skips gracefully when no
`sleep` binary is on PATH.

**INV-8** — `findClaudeChildPid` enumerates children across all parent
threads, then falls back to the `/proc` ppid scan (ANTS-1867). The
kernel's `children` file is per-TID: a child forked by a non-leader thread
appears only under that thread's `/proc/<pid>/task/<tid>/children`, never
the leader's. The function unions over every `task/<tid>/children` as a
fast positive path, and on a miss falls through to the `/proc` (unless the caller passes `scanOrphans=false`, ANTS-5089)
ppid scan (the complete view). `findClaudeChildPid(getpid())` must return
a `claude` child forked from a live non-leader thread (union path). Skips
gracefully when no `sleep` binary is on PATH.

**INV-9** — `findClaudeChildPid` finds a child whose forking thread has
exited (ANTS-1867). `findClaudeChildPid(getpid())` must return a `claude`
child forked from a QThread that has since exited. Whether the kernel lists
such a child under a live thread's `task/<tid>/children` is its own choice
(Linux 7.3 does), so the `/proc` ppid scan behind the union is proven apart:
`procChildren()` lists the child, and a childless process given a map that
names the child finds it with the scan and not without. Skips gracefully when
no `sleep` binary is on PATH.

**INV-11** — A transcript record longer than the old 64 KiB readLine cap is
read whole (ANTS-5089). `loadTranscript` returns all three records of a
transcript whose middle record is 200 KiB, and `sessionSummary` finds a
first user message longer than 64 KiB. INV-19 covers a record over the
16 MiB cap.

**INV-12** — `findClaudeChildPid(pid, scanOrphans=false)` skips the `/proc`
ppid scan (ANTS-5089). A child forked from a live worker thread is still
found (INV-8's fixture). INV-9's map-only lookup shows the
skip; `claude_tab_status_indicator`'s `checkOrphanScanCadence` source-grep
pins it too, along with the periodic callers, `pollClaudeProcess` and
`ClaudeTabTracker::detectClaudeChild`, asking for the scan while a Claude
child is tracked or once every `kOrphanScanEveryPolls` polls.

**INV-13** — `loadTranscriptTail(path, maxEntries, maxBytes, &total)` returns only the
last `maxEntries` records and counts every non-empty record in `total`
(ANTS-5089). For a ten-record transcript and a cap of four it returns
records 7–10 with a total of 10; with a cap above the count it returns all
ten. The transcript dialog uses it so it no longer JSON-parses a whole
transcript it renders only the end of.

**INV-14** — A final record larger than the old 4 MiB tail window still
determines state (ANTS-5089). `parseTranscriptTail` on a transcript whose
last record is a 5 MiB `assistant` `tool_use` of `Write` returns
`stateDetermined`, `ToolUse` and tool `Write`. Before the fix the window
stopped at 4 MiB, held only a fragment of that record, and returned no
event, so the status froze.

**INV-15** — `loadTranscriptTail` also keeps no more than `maxBytes` of
records, dropping the oldest first, and always keeps the newest record
(ANTS-5092). For nine equal-width records and a budget of three and a half
records it returns records 7–9 with a total of 9; with a budget of one
byte it returns record 9 alone. The transcript dialog passes a byte cap so
a few huge records cannot make its parse and HTML unbounded.

**INV-16** — Record types the parser does not know never hide the turn's
state (ANTS-5779). Only `assistant`, `user` and `human` records decide
state; every other type is skipped, `attachment` included (ANTS-6323). When none is in the
first window, the window widens until one is. A pending `AskUserQuestion`
followed by a 100 KiB `api-request-blob`, then `last-prompt`, `ai-title`,
`mode` and `atis-latch`, returns `stateDetermined`, `ToolUse` and tool
`AskUserQuestion`. Before the fix it returned no state, so the tab kept
showing "idle".

**INV-17** — A local command's records never decide state (ANTS-6306). A
command such as `/mcp` runs inside Claude Code and starts no turn. It
writes three `user` records sharing one `promptId`: `<local-command-caveat>`,
`<command-name>`, and `<local-command-stdout>` (or `-stderr`). The state
walk skips every record sharing a `promptId` with a local-command output
record. A finished reply followed by `/mcp`'s three records returns `Idle`;
a pending tool call followed by them returns `ToolUse`. A skill's
`<command-name>` record with no output record still returns `Thinking`.
Claude Code v2.1.332 writes a second shape (ANTS-6917): no `promptId`, and
the output is a `system` record of subtype `local_command` whose
`parentUuid` is the `<command-name>` record. The walk skips that record
too, with the same three results. A transcript holding only a local
command's records, as `/clear` opens, returns `Idle`.
Before the fix the first case returned `Thinking`, so an idle tab showed
"Claude: thinking".

**INV-18** — A compact's records never decide state (ANTS-6323). An idle
session compacts itself: a `compact_boundary`, a `user` record with
`isCompactSummary`, then attachments, and no reply until the user types. The
record before them decides. After `end_turn` the state is `Idle`, with a
100 KiB attachment past the first window too; after a pending `tool_use` it is
`ToolUse`. A prompt written after the compact gives `Thinking`.

**INV-19** — A record over the 16 MiB cap is skipped as one unit (ANTS-6368).
`loadTranscript` and `loadTranscriptTail` both return the three small records
around a 17 MiB one, the last of which has no newline, and the tail loader
counts three in total.

**INV-20** — When the state search widens past the first window, the
`/compact`, `/audit` and plan-mode walks read the widened window (ANTS-6626).
A `permission-mode` of `plan` and a `/compact` command followed by about
300 KB of attachments return `Compacting` with plan mode on. Before the fix
they returned `Thinking` with plan mode off.

**INV-21** — A turn running a long foreground Bash call reads busy until
its result lands (ANTS-5648). After a finished turn, a new prompt followed
by `last-prompt`, `ai-title`, `mode`, `session-owner` and `atis-latch`
returns `Thinking`. A Bash `tool_use` followed by the types seen while a
command ran on 2026-12-04 returns `ToolUse` and tool `Bash`: those five,
plus `data-flow-records`, `tools-used`, `queue-operation`,
`file-history-snapshot`, `permission-mode` and `attachment`. With the
pre-ANTS-5779 walk both readings were undetermined, so the tab kept the
last turn's "idle".

**INV-22** — A `data-flow-records` record never changes the state
(ANTS-7842). Claude Code writes a Code Mode question's record only once the
question is answered (measured 2026-12-04), so an `AskUserQuestion` entry
with `inner_call_index` after a tool result still reads `Thinking`. The
open question is read from the hooks and Claude Code's own status instead
(`claude_question_prompt_dot` INV-10 and INV-11).

**INV-23** — A project folder name decodes to the directory on disk that
encodes to it (ANTS-4457). Claude Code folds every character that is not a
letter or digit to `-`, so underscores, dots, spaces, hidden directories and
names with several hyphens all resolve. INV-5's fallback applies only when no
such directory exists. *Test:*
`ClaudeTranscriptRobustness.Inv23FoldedNamesDecodeToTheDirectoryOnDisk`.

## Out of scope

- Rendering/presentation of `thinking` blocks in the transcript
  dialog (manual verification; format-only change).
- Ambiguity resolution when BOTH `/a/b` and `/a-b` exist as directories
  — the greedy preference (separator wins) is documented in
  `decodeProjectPath`'s comment and accepted as best-effort. Users who
  need exact round-trips should rely on `extractCwdFromTranscript`.
