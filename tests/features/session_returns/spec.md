# Feature: session_returns — helper-agent returns from the transcript (ANTS-4746)

A helper agent's return leaves the context at a compaction. The session's
transcript keeps it. `session_returns` lists those returns and reads one back.

The test is `test_session_returns.cpp`, against a temporary projects folder.

## Invariants

- **INV-1** — Without `index` the reply lists each return as `index` (from 0,
  oldest first), `label`, `bytes` and `first_line`. A return is a
  `<task-notification>` block with a `<result>` (in a `queue-operation`
  record, a queued-command attachment or a user turn), or the result of an
  agent the session waited for. A notice without a `<result>`, and a
  background launch's own result, are not returns.
- **INV-2** — A notice the transcript repeats is one return. A second return
  from a resumed agent is another.
- **INV-3** — A `queue-operation` record with no `content` is skipped.
- **INV-4** — `index` returns that return's `text`, with `&lt;`, `&gt;` and
  `&amp;` turned back into the characters they stand for.
- **INV-5** — `text` holds at most `max_bytes` bytes and never splits a
  character. A cut reply says `truncated` and gives `next_offset`; reading from
  there gives the rest.
- **INV-6** — The transcript is the newest session under `caller_cwd`'s folder,
  or the one `session_id` names there. A `session_id` that is not an id is
  refused `bad_args`; a folder or transcript that is not there, `not_found`;
  an `index` past the end, `bad_args`.
- **INV-7** — The verb is registered, classified `Required`, described in
  `tools/list`, and offload-eligible.

## ANTS-5165 amendment

- **INV-8** — `{"mode":"digest"}` returns `ok`, `session_inferred` and
  `digest` following the [session record contract](../session_digest/spec.md).
  The shared MCP connection cannot identify a session. With no id the
  newest main transcript stands in for the caller and `other_active_sessions`
  gives the number of other recently written sessions.
- **INV-9** — `session` or `session_id` selects a main session in this
  project's own transcript folder. A path, both selectors together, an
  unknown mode or paging arguments with digest mode give `bad_args`.
  An unavailable transcript gives `not_found`. Omitting the mode keeps
  the existing helper-return list and paging behavior.
