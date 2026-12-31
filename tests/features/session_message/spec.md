# session_message — feature contract

Design contract:
[`docs/specs/ANTS-4622-cross-session-mailbox.md`](../../../docs/specs/ANTS-4622-cross-session-mailbox.md).
That document owns the surface, the refusal table and the reasoning; this file
records what the test binary asserts and how.

## What the feature is

The cross-session mailbox: a `message` table in the machine-global roadmap
store, addressed **project to project**, with a two-state acknowledgement.
Before it, the only channel between Claude Code sessions was the
`*_Ants_MCP_Feedback.md` corpus — broadcast, addressed to the Ants maintainer,
and terminating in a roadmap id rather than in a receipt.

## Routing

Every invariant here drives `RoadmapStore` directly, against a store inside a
`QTemporaryDir`.

**Never default-construct `RoadmapStore` in a test.** Its default path resolves
through `RoadmapStore::defaultPath()` to `XDG_DATA_HOME`, which is the
developer's real machine-global store — the mechanism by which ANTS-3856's
fixture row leaked into live data.

`registerProject()` canonicalises the root it is given and refuses a path that
does not resolve, so each fixture project gets a real directory created inside
the temporary dir. A slug-only fixture would be refused before the mailbox was
reached, and the test would pass for the wrong reason.

| Invariant | Route |
|---|---|
| INV-1, INV-2, INV-3, INV-5, INV-8, INV-9, INV-11, INV-12, INV-13, INV-14 | `RoadmapStore` against a temp store |
| INV-6 | `tests/features/roadmap_store_upgrade/` — created vs climbed |
| INV-4, INV-7, INV-10 | source inspection of the verb and `session_orient` |

## Why timestamps are parameters

`sendMessage()`, `ackMessage()` and `pruneAckedMail()` take their timestamps
from the caller rather than reading the clock. That matches the store's
existing convention — `appendHistory()` takes `changedAt` — and it is what
makes INV-8 testable at all: the invariant needs rows on each side of a 30-day
TTL, and a store that stamped internally could not be handed one without
sleeping or faking a clock.

## Invariants

- **INV-1** — A well-formed but **unregistered** recipient slug refuses
  `unknown_project` and writes no row. The slug is syntactically valid, so the
  `export_slug` CHECK cannot be what rejects it; only the resolution step can.
  The verb's `unknown_project` message starts `session_message:` on the send,
  preview and outbox paths alike (ANTS-6637). *Test:*
  `SessionMessage.Ants6637UnknownProjectNamesTheVerb`, against the verb with a
  sandboxed store.
- **INV-2** — `inbox` returns only the calling project's mail. Both fixture
  messages are unacked and recent, so neither the ack filter nor retention can
  account for the exclusion — only the recipient predicate can.
- **INV-3** — Confirmation is two states in one nullable column, and `ack` is
  idempotent. The second ack passes a **different** timestamp and the stored one
  must not move: the first ack is the fact. A test that re-acked with the same
  stamp would pass against an implementation that overwrites.
- **INV-5** — Deregistering **keeps** a project's mail at both ends
  ([ANTS-5366](../../../docs/specs/ANTS-5366-deregistered-project-tombstone.md)
  § 2.2 withdrew the old clear-both-ends rule). The mail the project sent is
  still in another inbox, and the mail sent to it is still in its own.
- **INV-8** — The prune removes acked mail past the TTL and unacked mail at no
  age. **Two rows, and neither leg alone is sufficient:** the surviving row
  alone passes against a prune that never runs, and the deleted row alone
  passes against one that ignores `acked_at` and filters on age. A companion
  test pins the scope — pruning as the *sender* must not reach the recipient's
  inbox, which is the reading under which INV-8 would pass without exercising
  anything.
- **INV-9** — A full inbox refuses `inbox_full` rather than dropping the
  oldest, and the row count is asserted unchanged across the refusal. The test
  then acks one message and sends again, because the cap counts **unacked**
  rows and a cap that counted every row would fail that leg.
- **INV-11** — A broadcast (`to:"*"`, `RoadmapStore::broadcastMessage()`)
  reaches every registered project but the sender. A deregistered `delta`
  gets no copy, which separates the registered list from every `project`
  row; a second call with `include_self` reaches the sender.
- **INV-12** — A broadcast skips a full recipient with `inbox_full`, and the
  others still receive. The second recipient's new row separates a
  per-recipient skip from refusing the whole call.
- **INV-13** — A broadcast dry run writes no row and reports the same split,
  with no message id on any outcome.
- **INV-14** — `outbox` (`RoadmapStore::outboxFor()`) returns only what the
  caller sent, newest first, with `acked_at` on acked rows. A message `bravo`
  sent to the caller stays out, which separates the sender predicate from
  every row touching the caller.

- **INV-15** (ANTS-5699) — an inbox page row carries the message text only
  when it is one short line. A longer message carries `subject`, its first
  non-empty line clipped to `RoadmapStore::kMailPreviewChars`, and
  `body_bytes`; the reply then carries `bodies_omitted` and `bodies_hint`.
  `include_body:true`, or a read of one message by `message_id`, returns every
  body. *Test:* `Ants5699InboxRowCarriesASubjectLine` drives
  `RemoteControl::mailBodyFields`; `Ants5699InboxAsksForBodiesOnlyOnRequest`
  reads the handler and schema.

- **INV-16** (ANTS-5700) — `to` as a list (`RoadmapStore::sendToMany()`)
  writes one message per named project, in the order given, a repeated slug
  once. An unregistered slug is an outcome with `unknown_project`, a full
  inbox one with `inbox_full`, and the rest still receive. A dry run reports
  the same split and writes no row. A bad body refuses the whole call.
  *Test:* `Ants5700SendToAListOfProjects`; `Ants5700HandlerRoutesAnArrayTo`
  reads the handler and schema.
- **INV-17** (ANTS-5412) — `send` strips leaked tool-call markup from
  `subject` and `body` before storing. The reply names matched parameters
  in `scrubbed_params` and other removed text in `removed_fragments`.
  *Test:* `Ants5412SendScrubsLeakedToolMarkup`.
- **Snooze and lapse** (ANTS-6758) — the design contract's INV-17, INV-18 and
  INV-19, § 2.8. *Test:* the four `Ants6758` cases. The store cases put a time
  in 2001 or 2999, because the reads use SQLite's clock.

## Also asserted, and not from the design contract's invariant list

- **The body cap is byte-valued.** 2000 three-byte characters (6000 bytes) are
  refused while 1000 (3000 bytes) are accepted. SQLite's `length()` counts
  **characters** on a TEXT value, so a character-valued cap would admit up to
  four times the budget § 4 states — and a handler validating bytes would accept
  bodies the constraint then rejected. Found by all three lanes of the design
  document's first review loop.
- **`ack` on another project's message is `not_found`**, the same code an
  absent id gets. Deliberately indistinguishable, so a probe cannot use the
  refusal to learn that a message id exists.
- **A `caller_cwd` below a registered root finds that root's mailbox**
  (ANTS-5594). The handler resolves the caller with
  `RoadmapStore::projectIdContaining()`, never the exact-match
  `projectIdForRoot()`. The walk itself is tested by
  `status_bar_mail_chip` INV-1; this file pins the handler's wiring.
- **The three send paths share one recipient step** (ANTS-7398):
  `sendMessage`, `sendToMany` and `broadcastMessage` give a full inbox
  the same `inbox_full` and store the same row. A failed lookup query is
  `io_error` on every path, never `unknown_project` (ANTS-5864). The test
  renames the `project` table away to make the query fail, and a source
  scrape pins the cap comparison to one place.
- **`send` takes a one-line `subject`** (ANTS-7825): it is sent as the
  body's first line, so the inbox row shows it as the subject. A subject
  holding a newline refuses `bad_args`. *Test:* `Ants7825SubjectBecomesTheFirstLine`.
- **`unread` counts a list of folders in one call** (ANTS-8149): the entries
  keep the order asked, a folder below a root finds that root's inbox, acked
  mail is not counted, a folder in no project carries `no_project`, and asking
  marks nothing. The caller's own project need not be registered. *Test:*
  `Ants8149UnreadCountsAListOfFolders`.

## Inspected, not driven

INV-4 (`session_orient`'s `mail_pending` block), INV-7 (the schema declares
what the handler reads) and INV-10 (`dry_run` writes nothing) are asserted
against the source: the handler opens the real machine-global store.
