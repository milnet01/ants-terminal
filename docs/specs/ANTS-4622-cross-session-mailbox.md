# ANTS-4622 — Cross-session mailbox: a `message` table and its verb

**Status:** accepted (2026-10-21).
**Kind:** feature.
**Source:** ROADMAP.md ANTS-4622 (user-request-2026-08-22).
**Composes with:** ANTS-4617 (`roadmap_migrate op:"deregister"` — the delete
order this table joins), ANTS-3781 (the schema-upgrade ladder), ANTS-4621 (the
schema-declares-what-the-handler-reads rule).

## 1. Problem

Claude Code sessions working on different projects cannot address each other.
Everything they share today is **broadcast and file-based**: the
`*_Ants_MCP_Feedback.md` corpus at `/mnt/Games/Scripts/Linux/`, parsed by
`FeedbackFile::parse()` and surfaced by the `feedback_pending` block in
`src/remotecontrol_state.cpp`. Twenty such files are scanned at session start
(`session_orient` → `feedback_pending.files_scanned`, measured 2026-08-22).

That channel has one shape and it is the wrong one for this. Three
consequences:

1. **It is addressed to one reader.** Every finding is addressed to the Ants
   maintainer, because its terminal state is an `ANTS-NNNN` roadmap id. A
   session on Vestige has nowhere to leave a note for whoever picks up RetroDB
   next.
2. **Nothing is ever acknowledged.** A contributor writes a finding and never
   learns whether anyone read it; status is derived from whether the maintainer
   filled a `**Proposed ID:**` slot, which is a statement about triage, not
   about receipt.
3. **It cannot be directed.** `feedback_pending` is gated on the reader
   shipping `docs/standards/mcp-feedback-files.md` — i.e. on being the Ants
   repo. No other project has an inbox of any kind.

### 1.1 Why this is not a second copy of the feedback corpus

The roadmap item requires this distinction to be stated crisply, and to build
neither channel if it cannot be. It can, and it is one line:

> **The feedback corpus asks for work to be filed. The mailbox asks for a
> person to know something.**

A feedback finding's terminal state is a **roadmap id**; a message's terminal
state is an **acknowledgement**. Neither converts into the other, and the two
are mechanically separable: a message is never triaged and never earns an
`ANTS-NNNN`; a feedback finding is never acked. Where a session wants work
filed, it writes a feedback finding. Where it wants a specific project's next
session to know a fact, it sends a message.

**The overlap that remains is deliberate and small**: both are asynchronous,
and both surface at session start. Sharing the delivery slot is what makes the
second channel cheap rather than duplicative.

## 2. Surface

### 2.1 Addressing — a project, never a session

**A CC session is not addressable.** `ClaudeIntegration` identifies a session
by shell PID and clears its per-session state on PID change
(`src/claudeintegration_sessions.cpp`, the `m_touchedFiles.clear()` branch, ANTS-1168).
A PID is ephemeral, per-tab, and reused by the OS, so mail addressed to one is
undeliverable the moment that session ends — which is most of the time.

The store is keyed by **project**, and a project outlives every session that
touches it. So:

- `to` is an `export_slug`, resolved against `project.export_slug` (UNIQUE,
  already CHECK-constrained to `[a-z0-9][a-z0-9-]*`). Sixteen projects are
  registered as of 2026-08-22 (`sqlite3 -readonly … "SELECT count(*) FROM
  project;"`).
- A slug a project held before a rename resolves too, and the reply carries
  `alias_of`, the project's current slug
  ([ANTS-7888](ANTS-7888-slug-alias.md)).
- An unresolvable slug **refuses** `unknown_project` with `candidates[]`, the
  nearest registered slugs (ANTS-5473).
  Mail that can never be delivered must not be accepted.
- `to:"*"` is the one non-slug value: it addresses every registered project
  (§ 2.7). The `export_slug` CHECK admits no `*`, so it cannot collide with a
  slug.
- The sending session is recorded as **provenance, not as a key**:
  `from_session` is free text a reader may use to reply in prose, and nothing
  routes on it.

**Self-addressed mail is allowed on purpose.** `from == to` is the note left
for the next session on the same project, which is the single most useful case
the item describes; a CHECK forbidding it would block it for symmetry's sake.

### 2.2 The `message` table, and the version 2 → 3 bump

`RoadmapStore::kSchemaVersion` is `2` (`src/roadmapstore.h:38`) and the live
store reads `PRAGMA user_version = 2`. This adds the tenth table and moves it
to `3`.

```sql
CREATE TABLE message (
  message_id      INTEGER PRIMARY KEY,
  from_project_id INTEGER NOT NULL REFERENCES project(project_id),
  to_project_id   INTEGER NOT NULL REFERENCES project(project_id),
  from_session    TEXT NOT NULL DEFAULT ''
                    CHECK (length(CAST(from_session AS BLOB)) <= 128),
  created_at      TEXT NOT NULL
                    CHECK (created_at GLOB '[0-9][0-9][0-9][0-9]-[0-9][0-9]-[0-9][0-9]T[0-9][0-9]:[0-9][0-9]:[0-9][0-9]Z'),
  body            TEXT NOT NULL
                    CHECK (length(body) > 0
                       AND length(CAST(body AS BLOB)) <= 4096),
  acked_at        TEXT
                    CHECK (acked_at IS NULL OR acked_at GLOB '[0-9][0-9][0-9][0-9]-[0-9][0-9]-[0-9][0-9]T[0-9][0-9]:[0-9][0-9]:[0-9][0-9]Z')
)
```

```sql
CREATE INDEX idx_message_inbox ON message(to_project_id, acked_at)
CREATE INDEX idx_message_from  ON message(from_project_id)
```

The `created_at` GLOB mirrors `history.changed_at` verbatim rather than
inventing a second timestamp convention.

**Both caps are byte-valued, and that is not a detail.** SQLite's `length()`
counts **characters** on a TEXT value, so `length(body) <= 4096` would admit
4096 characters — up to 16 KiB of UTF-8, four times what § 4 budgets — and a
handler validating bytes would accept bodies the constraint then rejects.
`CAST(… AS BLOB)` is what makes the cap mean bytes (verified: 2000 three-byte
characters are refused, 1000 are accepted at 3000 bytes).

**Both indexes ship in the same array as the tables**, and there are two of
them for the reason `ddl[]` states over its own FK block: *"SQLite does not
auto-index foreign keys. Only those whose column does NOT already lead a unique
index or PK."* `to_project_id` leads `idx_message_inbox`; `from_project_id`
leads nothing, and § 2.5 deletes on it. `relationship` is the precedent again —
it carries `idx_rel_src` **and** `idx_rel_dst`, both ends, exactly as its delete
is both ends. The `idx_<table>_<what>` naming is that block's too.

**The DDL text is part of the schema.** `src/roadmapstore.cpp` states the rule
above its `ddl[]` array: SQLite stores a `CREATE TABLE` verbatim, comments
included, so a store built by `createSchema()` and one climbed by a rung agree
only if the two texts are byte-identical. A whole new table is the easy case —
unlike a column, a rung can issue the same `CREATE TABLE` statement the array
holds — **so the bump ships the identical string in both places, and the
rationale for it lives above the array rather than inside the SQL.**

The ladder takes exactly one rung per step and stamps `user_version` once after
the last (`src/roadmapstore.cpp`, the `rungs != 1` guard).

### 2.3 The verb: `session_message` and its ops

One verb with ops, matching `roadmap_log` and `roadmap_migrate`, rather than
three thin verbs.

| op | Required | Optional | Returns |
|---|---|---|---|
| `send` | `caller_cwd`, `to`, `body` | `from_session`, `dry_run`, `include_self` (§ 2.7), `dedupe`, `days` (§ 2.8) | `message_id`, `to`, `created_at`; with `dedupe`, `deduplicated`; for `to:"*"`, § 2.7's shape |
| `inbox` | `caller_cwd` | `include_acked`, `limit`, `offset`, `message_id` | `messages[]`, `unacked_count`, `snoozed_count` (§ 2.8) |
| `outbox` | `caller_cwd` | `to`, `limit`, `offset` | `messages[]` (`message_id`, `to`, `created_at`, `preview`, `acked_at`), `unacked_count` |
| `ack` | `caller_cwd`, `message_id` | `dry_run` | `acked_at`, `already_acked` |
| `snooze` | `caller_cwd`, `message_id`, `days` | `dry_run` | `snoozed_until`, `already_acked` (§ 2.8) |
| `projects` | `caller_cwd` | — | `projects[]` (`export_slug`, `name`, `root`, `github_repo`, `github_repos`), `count` |
| `unread` | `caller_cwd`, `folders` | — | `inboxes[]` in the order asked (`folder`, then `unacked_count` with the newest `message_id` and `from`, or `code: no_project`) |

`inbox` with `message_id` returns that one message, acked or not (ANTS-5601).
Without it, `limit` pages at most 200 rows, and 0 or less asks for 200
(ANTS-5591).

`send` with `dedupe:true` (ANTS-6720) writes nothing while an unacked message
from the caller to `to` holds the identical body. It answers with that
message's `message_id` and `deduplicated:true`, and no `created_at`. The check
runs inside the send's transaction and before the inbox cap, so a duplicate is
answered rather than refused `inbox_full`. Once that message is acked, the
same body sends again. Its preview reports `would_send:false` and
`duplicate_of`. With `to:"*"` it refuses `bad_args`.

`projects` (ANTS-6720) lists every registered project: `export_slug`, `name`,
`root`, and `github_repo` (`owner/name`) where the root's `.git/config` names a
GitHub `origin`. `github_repos` (ANTS-6726) lists every GitHub remote's
`owner/name`, origin's first, each once. A fork whose `origin` is the upstream
then matches by its fork remote. Each key is absent where it would be empty.
It lets a caller outside Claude find the slug for a repository. It is a read.

`outbox` lists the mail the calling project sent, newest first (ANTS-5255).
`to` narrows it to one recipient, and an unregistered slug refuses
`unknown_project`. `preview` holds the body's first
`RoadmapStore::kMailPreviewChars` characters. `acked_at` is present on an
entry only once it is acked, in `inbox` and `outbox` alike; it is absent, not
null, on unread mail. Acked mail leaves the outbox when § 2.6 prunes it.
`unacked_count` is the true total for that recipient filter, whatever the page.

`unread` (ANTS-8149) gives the `unacked_count` that `inbox` would show for up
to 200 project folders in one call, for a program that shows many projects at
once. Snoozed and lapsed mail is left out (§ 2.8). Each folder resolves to the
project that contains it. A folder that is relative, missing, or in no project
answers `no_project` in its own entry. It is a read and marks nothing.

**Every op but `unread` requires the CALLING project to be registered**, because
`from_project_id` is `NOT NULL` and `inbox`/`ack` resolve the caller the same
way. That refusal is `no_project`, which the taxonomy already carries — a
caller in an unregistered checkout must be able to tell *you are not
registered* from *your recipient is unknown*, and one code cannot say both.

Refusal codes: `no_project` (the caller's own root is not registered),
`unknown_project` (the `to` slug resolves to no row), `not_found` (`ack`, or
`inbox` with `message_id`, on an id that does not exist **or on a message addressed to another project** —
deliberately the same code, so a probe cannot use the refusal to learn that a
message id exists), `inbox_full` (§ 2.6), `bad_args` (empty or oversized body, oversized
`from_session`).

Of these, `no_project`, `not_found` and `bad_args` are already in
`docs/standards/mcp-error-codes.md`; **`unknown_project` and `inbox_full` are
new and the standard gains them in the same change** (§ 7). No third new code
is introduced — an earlier draft added `forbidden` for the wrong-recipient
`ack`, which both grew the taxonomy and leaked existence.

**`project_not_registered` is NOT reused for the recipient case, and the
taxonomy is why.** Its entry scopes it to `roadmap_log op:"backfill_dates"`
against a project the store holds no row for, describing itself as that op's
remap of the shared store-op prologue's `op_unsupported`. It is a statement
about the **caller's** project, which here is `no_project`. `unknown_project`
says something the taxonomy has no code for: the caller is fine and the
*addressee* does not exist.

Each `messages[]` entry carries `message_id`, `from` (the sender's
`export_slug`), `from_session`, `created_at`, `body` and `acked_at`. The first
two are load-bearing rather than informational: `ack` takes the `message_id`,
and a reply — which § 5 makes the substitute for threading — needs the sender's
slug to address `to`. An entry without them leaves both paths unusable from an
inbox read.

**Two contracts this verb inherits rather than re-derives:**

- **ANTS-4621 — the schema declares what the handler reads.** Every argument
  read via `req.value()` is declared in `inputSchema.properties`, and `op`'s
  enum carries every op. The schema sets `additionalProperties: false`, so an
  undeclared argument is refused by a strict client before the handler runs,
  and on the permissive path the dispatcher refuses it against the same
  properties (ANTS-4659).
- **ANTS-4463 — a preview carries no past-tense field.** `send` with
  `dry_run:true` resolves the recipient and validates the body but writes no
  row, and reports `would_send` rather than `message_id`.

`ack` is **idempotent**: a second `ack` succeeds, does not move `acked_at`, and
returns `already_acked:true`. The first ack is the fact. Only the first ack's
reply carries `acked_at`.

**Why two states and not three.** A third state — *acted on*, beyond *read* —
was considered and rejected. The v2 feedback format learned this the expensive
way: it dropped its stored tracking tables because status derived live beat
status stored, and a stored state nobody updates is worse than no state at all.
Two states answer the only question the sender actually has — *can I stop
wondering whether this was seen* — and what the recipient did about it is what
the reply body is for.

### 2.4 Delivery — `session_orient` carries the inbox

A mailbox nobody polls is a mailbox nobody reads. `session_orient` gains a
`mail_pending` block beside `feedback_pending`.

**It reports the INBOX and never the outbox.** ANTS-3631 records what the
other direction costs: `feedback_pending` originally counted awaiting markers,
which are the maintainer's *outbox*, so every session started with a
permanently non-zero to-do that only somebody else could clear. Mail a project
has **sent** and nobody has acked contributes zero to that project's own count.
For self-addressed mail the sender is the recipient, so it does appear — that
is delivery, not the outbox.

The block is `mail_pending: {unacked_count: <int>, from: [<export_slug>, …]}`
and carries no other key. `unacked_count` is the same name `inbox` returns in
§ 2.3, deliberately — an orient block and a verb reply describing one number
should not spell it two ways — and `from` is the distinct sender list, which is
what makes the block actionable rather than merely alarming.

**Unlike `feedback_pending`, it is not gated on shipping a document.** That
gate exists because feedback triage is the Ants repo's job alone; an inbox
belongs to every registered project.

**The block is emitted only when `unacked_count` is non-zero** — never as a
present-and-zero block. "No mail" here means *no unacked mail*, not *no rows*:
a project that has acked everything still holds rows until § 2.6's prune
reaches them, and emitting a zero block for those 30 days would churn the orient
ETag every session and put a permanent nothing-to-do in front of the reader.
That is ANTS-3631's failure exactly, which is the mistake this section cites two
paragraphs above.

### 2.5 Deregistration — both ends, or the mail dangles

> **Superseded** by [ANTS-5366](ANTS-5366-deregistered-project-tombstone.md)
> § 2.2: deregistering keeps the `project` row and deletes no `message` row.

The schema declares `REFERENCES` and **no** `ON DELETE CASCADE` (measured:
`grep -c "ON DELETE CASCADE" src/roadmapstore.cpp` → 0), so every delete is
written out by hand. `RoadmapStore::deregisterProject()` walks nine tables in
foreign-key order — element, history, feedback_ref, relationship, citation,
item, section, id_prefix, project — and `message` becomes the tenth.

**It is cleared from both ends**, the way `relationship` already is: a message
*from* the deregistered project and one *to* it both reference a `project_id`
that is about to vanish, and either would dangle. `message` deletes before
`project`, and `DeregisterCounts` gains a `messages` field beside its existing
eight.

### 2.6 Retention — the table has no natural pruning event

Nothing in the design ever finishes with a message, so growth is unbounded
unless capped. Two rules, and they are deliberately asymmetric:

- **Acked mail is pruned 30 days after its `acked_at`**, opportunistically on
  any op **that already writes** — `ack`, and `send` without `dry_run` — over
  rows whose `to_project_id` is the calling project. A project prunes its own
  inbox, and an acked message has done its job.

  **Three things are pinned there, and each was ambiguous without it.** The
  **column** is `acked_at`, not `created_at`: a message created 60 days ago and
  acked today has just been read, and deleting it on the next op would destroy
  mail the moment it was received. The **side** is `to_project_id`; scoped to
  `from_project_id` a project would prune rows in *other* projects' inboxes and
  never its own. And the trigger is a **writing** op, because a `dry_run` send
  is an op too and INV-10 forbids a preview from writing anything.

  **What this deliberately does not promise:** a dormant project's acked mail
  survives past 30 days, because nothing is running to prune it. The bound is
  *opportunistic*, not a clock — see § 4.
- **Unacked mail is never auto-pruned**, at any age, unless its sender gave it
  an end date (§ 2.8). Deleting undelivered mail
  is the one prune that loses the thing the feature exists to carry; an old
  unread message means nobody has picked that project up, which is exactly when
  the message still matters.

Unbounded unacked mail is therefore bounded by a **cap instead of a clock**:
500 unacked messages per recipient. A `send` to a full inbox refuses
`inbox_full` rather than dropping the oldest, because a silently dropped
message is indistinguishable from one never sent.

### 2.7 Broadcast — `to:"*"` (ANTS-5741)

A notice every project should know — a verb shipped, a rule changed — is
something to KNOW, not work to file, so § 1.1 puts it here rather than in the
feedback corpus. The user decided it on 2026-10-16 (roadmap ANTS-5741).

- **Recipients.** `send` with `to:"*"` writes one ordinary `message` row per
  project `RoadmapStore::listProjects()` returns under its default
  `Visibility::Registered`. A deregistered project gets no copy. The caller's
  own project is skipped unless `include_self:true`.
- **Each copy is an ordinary message.** It has its own `message_id` and is
  acked by its own recipient. Nothing records that the rows were one
  broadcast; a reply is addressed to the sender's slug as before.
- **A full inbox skips that recipient, not the call.** § 2.6's cap is checked
  per recipient. A recipient at the cap is listed in `refused[]` with code
  `inbox_full`, and every other recipient still gets its copy.
- **One transaction.** Every copy is written in one store transaction. An I/O
  failure rolls all of them back and the call refuses `io_error`.
- **Validated once, before any write.** An empty or oversized body, or an
  oversized `from_session`, refuses `bad_args` for the whole call and writes
  nothing. So `refused[]` carries only `inbox_full`.
- **Reply.** `sent[]` holds `{to, message_id}` per copy written, `refused[]`
  holds `{to, code}` per recipient skipped, and `created_at` is the one stamp
  every copy carries, beside `to:"*"`. A call with no recipient left returns
  both arrays empty and `ok:true`.
- **`dry_run`.** Runs the same recipient and cap checks and writes nothing.
  It returns `to:"*"`, `dry_run:true`, `would_send_to[]` (slugs) and
  `would_refuse[]` (`{to, code}`), and no `sent[]` or `message_id`
  (ANTS-4463). `would_send_to[]` stands in for the single-slug preview's
  `would_send`.
- **Prune.** § 2.6's prune runs once, over the caller's own inbox, as for any
  writing `send`.
- **Where it lives.** The recipient walk, the per-recipient cap check and the
  dry-run split are one `RoadmapStore` method, which returns the sent and
  refused lists. The handler only shapes the reply. INV-11 to INV-13 drive
  that method against a temporary store, as INV-9 drives `sendMessage()`,
  because the handler opens the real machine-global store.

### 2.8 Snooze and lapse (ANTS-6758)

Two times can be set on a message. Its reader can put it aside until one, and
its sender can let it lapse at the other. Asked for by contact-list, finbreak,
lotto-tracker and mame-curator.

- **They live in an optional table, `message_timing`** (`message_id`,
  `snoozed_until`, `expires_at`), which the first write that needs it creates.
  `kSchemaVersion` does not move, because a bump would lock every running
  session out of the store. A build that predates the table ignores it, so there
  a snoozed or lapsed message still shows as unread.
- **Its row goes with its message**, by `ON DELETE CASCADE`. An older build
  prunes `message` without knowing the table, and SQLite may give a pruned id
  to a new message.
- **`snooze`** takes `message_id` and `days`, 0 to 365. Until then the message
  is out of `inbox`, `unacked_count`, `session_orient` and the status-bar chip.
  It stays unacked. A second snooze moves the time, and `days:0` brings the
  message back now; on mail never snoozed it writes nothing. `inbox` reports `snoozed_count` when it is not zero, so mail
  put aside is not forgotten. An acked message is left alone and answers
  `already_acked:true`.
- **`send` with `days`**, 1 to 365, gives every copy an `expires_at`. An
  unacked copy past it leaves the same four places, and § 2.6's prune deletes it
  30 days later. An acked one is kept from its ack, as any mail. Without `days` a message never lapses.
- **A snooze stops a message lapsing**, because its reader asked to see it again.
- **The inbox cap, `dedupe` and the sender's `unacked_count` count open mail**:
  unacked and not lapsed. A snoozed message is open, so a snooze frees no slot
  and the sender still sees it as unacked, with its `snoozed_until`.
- **`include_acked` lists every message**, snoozed and lapsed ones too. A row
  carries `snoozed_until` and `expires_at` where it has them.
- **Reads compare against SQLite's own clock**; every written time is still the
  caller's.

## 3. Invariants

- **INV-1** — A message is addressed to a project. `send` resolves `to` against
  `project.export_slug` and refuses `unknown_project` when it does not resolve;
  no send path accepts a PID, tab id or session token as the recipient key.
  *Test:* `tests/features/session_message/` — send to a **well-formed but
  unregistered** slug returns `ok:false, code:"unknown_project"` and leaves
  `message` empty. The slug is syntactically valid, so the `export_slug` CHECK
  cannot be what rejects it; only the resolution step can.
- **INV-2** — `inbox` returns only messages whose `to_project_id` is the
  calling project, resolved from `caller_cwd`. *Test:* two registered projects,
  one unacked message each, sent seconds apart; each project's `inbox` returns
  exactly its own. Both are unacked and recent, so neither the ack filter nor
  retention can account for the exclusion — only the recipient predicate can.
- **INV-3** — Confirmation is two states held in one nullable column. The
  `message` DDL declares `acked_at` and no `status`, `state` or `read` column;
  unread is `acked_at IS NULL`. *Test:* schema assertion over `sqlite_master`,
  plus a second `ack` returning `already_acked:true`, with `acked_at`
  unchanged in the store.
- **INV-4** — `session_orient` reports the inbox, never the outbox: the
  recipient's `mail_pending` counts unacked mail, and the sender's is
  **absent**, not present-and-zero, which § 2.4 requires for ETag stability.
  *Test:* source inspection of the `session_orient` mail block in
  `tests/features/session_message/test_session_message.cpp`: it reads through
  the inbox summary `mailSummaryFor`, emits no block at zero, and never
  registers the caller. The orient layer opens the real
  store, so no behavioural test can run it against a temporary one.
- **INV-5** — *withdrawn — superseded by ANTS-5366 INV-2, which keeps a
  deregistered project's mail at both ends.*
- **INV-6** — The bump is expressed twice and the two agree: a store created at
  version 3 and one climbed from version 2 hold the same `sqlite_master`
  statements — the table **and** both indexes, since all three ship in `ddl[]`.
  *Test:* `tests/features/roadmap_store_upgrade/test_roadmap_store_upgrade.cpp`.
  Its ANTS-3815 INV-3 comparison reads `sqlite_master` **derived rather than
  from a hardcoded table list**, so it covers the new rows without being
  extended — and it compares the **sorted, whitespace-normalised** statement
  set, via `schemaStatements()`'s `out.sort()` and its `norm` callback. So the
  invariant does NOT constrain where in `ddl[]` the new statements sit; what
  breaks it is the rung and the array disagreeing on the text of any one of
  them.
- **INV-7** — Every argument `session_message`'s handler reads via
  `req.value()` is declared in the verb's `inputSchema.properties`, and `op`'s
  enum carries `send`, `inbox` and `ack`. *Test:* the ANTS-4621 guard's shape —
  scrape the handler for its `req.value()` keys and assert each is declared,
  `caller_cwd` excepted as a universal dispatch arg (ANTS-2175 INV-2). Written
  against the source rather than the engine, because no test that drives the
  engine seam crosses the dispatcher.
- **INV-8** — The prune removes acked mail past the TTL and unacked mail at no
  age. *Test:* two rows in the calling project's own inbox, both with a
  `created_at` well past § 2.6's TTL — one unacked, one with an `acked_at` also
  past it — then a writing op by that project. The acked row goes, the unacked
  row stays. **Both legs are required and neither alone is sufficient:** the
  surviving row alone passes against a prune that never runs, and the deleted
  row alone passes against one that ignores `acked_at` and filters on age. The
  fixture must sit inside the scope § 2.6 defines, or the prune never reaches
  either row.
- **INV-9** — A full inbox refuses rather than drops. *Test:* fill a
  recipient to § 2.6's cap, send once more, assert `code:"inbox_full"` and that
  the recipient's row count is unchanged.
- **INV-10** — `dry_run` writes nothing and claims nothing in the past tense.
  *Test:* source inspection in
  `tests/features/session_message/test_session_message.cpp`: each of the
  handler's two previews, single-slug and broadcast, returns `would_send` and
  no `message_id` (ANTS-4463), and never reaches `sendMessage()`. The handler opens the real store, so no
  behavioural test can run it against a temporary one.
- **INV-11** — A broadcast reaches every registered project but the sender,
  and only those. *Test:* register `alpha`, `bravo`, `charlie` and `delta`;
  deregister `delta`; broadcast from `alpha`. `bravo` and `charlie` each hold
  one row, and `alpha` and `delta` hold none. Repeat with `include_self:true`:
  `alpha` now holds one. `delta` is the leg that separates the registered list
  from every row in `project`; `alpha` separates the self-skip from none.
- **INV-12** — A full recipient is refused and the rest still receive.
  *Test:* fill `bravo` to § 2.6's cap, broadcast from `alpha`. `refused[]`
  names `bravo` with `inbox_full`, `bravo`'s row count is unchanged, and
  `charlie` holds one new row. `charlie`'s row is what separates a
  per-recipient skip from refusing the whole call.
- **INV-13** — A broadcast `dry_run` writes nothing and reports the same
  split. *Test:* the INV-12 fixture with the dry-run flag: the `message` row
  count is unchanged, `would_send_to[]` names `charlie` and `would_refuse[]`
  names `bravo`. The full `bravo` is what makes the preview's split checkable
  rather than an echo of the recipient list.
- **INV-14** — `outbox` returns only the mail the calling project sent, newest
  first, with `acked_at` on acked rows. Breaks when the query selects on the
  recipient or either end. *Test:* `bravo` also sends to `alpha`, and that row
  stays out of `alpha`'s outbox; the recipient filter narrows `unacked_count`,
  and a page does not.
- **INV-15** — A `dedupe` send writes no row while an unacked message from the
  same sender to the same project holds the identical body, and answers with
  that message's id. A different body, a different sender, or an acked match
  sends. Breaks when the match ignores the sender or the ack, or runs outside
  the send's transaction. *Test:* `Ants6720DedupeReturnsTheUnackedDuplicate`,
  `Ants6720DedupeIsPerSender`, `Ants6720DedupeKeepsTheSendRefusals`; the
  preview's read is `Ants6720UnackedDuplicateIsARead` and
  `Ants6720SchemaAndPreview`.
- **INV-16** — `projects` reports each registered project's GitHub
  `owner/name` from its `origin` remote, and nothing for another host or
  remote. `github_repos` reports every GitHub remote, origin's first, each
  once. *Test:* `Ants6720GithubRepoFromOrigin` runs `GitOrigin::githubRepo`
  over https, ssh, non-origin, non-GitHub and absent configs;
  `Ants6720SchemaAndPreview` checks the handler calls it;
  `Ants6726GithubReposListsEveryRemote` runs `GitOrigin::githubRepos` over
  mixed, origin-less and absent configs, and checks the handler calls it.
- **INV-17** — A snoozed message is out of the inbox and every waiting count
  until its time, then back, and is unacked to its sender throughout. *Test:*
  `Ants6758SnoozedMailWaitsOutOfTheWay`.
- **INV-18** — An unacked message leaves the inbox only past the end date its
  sender gave, and never once its reader has snoozed it. The prune takes such a
  message and its `message_timing` row; the cap and `dedupe` ignore it. *Test:*
  `Ants6758UnreadMailLapsesOnlyWhenItsSenderSaidSo`,
  `Ants6758CapAndDedupeCountOpenMail`.
- **INV-19** — `send` in each of its three forms reports `expires_at` when
  given `days`, `snooze` refuses `bad_args` without both arguments, and a
  `dry_run` of `ack` or `snooze` writes nothing. *Test:*
  `Ants6758TheVerbSnoozesExpiresAndPreviews`.

## 4. RAM / build cost

**What is hard-capped: unacked mail.** 500 unacked × 4 KiB body = 1.95 MiB per
recipient; across the 16 registered projects, 31.2 MiB before any `send` is
refused (`python3 -c "print(500*4096*16/1048576)"`). **Those figures depend on
§ 2.2's caps being byte-valued** — under a character cap the same DDL admits
four times as much — and on `from_session` being bounded, which is why it
carries its own CHECK rather than only a default.

**What is NOT hard-capped: acked mail, and the spec says so rather than
implying otherwise.** § 2.6's cap counts unacked rows, so acking frees a slot;
and its prune is opportunistic, so a project that stops calling the verb stops
pruning. A busy project that acks promptly therefore holds up to 30 days of
traffic above the 1.95 MiB, and a dormant one holds whatever it had when it went
quiet. **This is a deliberate trade, not an oversight.** The alternatives are a
background timer (a thread this project does not have, for mail nobody is
waiting on) or a total-row cap that would refuse *delivery* because the
recipient had been slow to tidy up — and refusing to deliver mail is a worse
failure than holding some acked rows longer than advertised. The figure a
capacity decision should rest on is the unacked one; treat the acked tail as
unbounded-but-small and revisit it if a real corpus says otherwise.

**Resident cost is an inbox read, not the table.** `inbox` selects one
recipient's rows with a default `limit` of 20 and never loads the table;
`session_orient`'s block runs a `COUNT(*)`, which materialises nothing. The
`message_id` index is SQLite's implicit rowid primary key; one additional index
on `(to_project_id, acked_at)` serves both the inbox read and the count.

**No new build target and no new external library.** The table lives in
`src/roadmapstore.cpp`, the verb in a new
`src/remotecontrol_session_message.cpp` joining the existing `remotecontrol`
lane — which also keeps it clear of `src/remotecontrol_roadmap_log.cpp`, which
sits at exactly the 6000 lines ANTS-3833 INV-6 caps a TU at, with no headroom
(`wc -l`, 2026-08-22; ANTS-4620 tracks the split).

## 5. Out of scope

- **Replies as a first-class relation** — no `in_reply_to` column. A reply is a
  new message whose body quotes the one it answers. Threading is a shape that
  earns its cost only once a corpus exists to show what the threads look like;
  adding it now is inventing a contract from zero traffic. No id: this is a
  decision not to build it, not a deferral.
- **Notifying a live session.** Delivery is at session start, via
  `session_orient`. Interrupting a running session is a different feature with a
  different failure mode (an interruption nobody asked for), and the desktop
  notification rule already restricts what may fire unprompted.
- **Group addressing.** `to` names one project, or every registered project
  (§ 2.7). No named subset of projects is addressable. Broadcast was out of
  scope here until ANTS-5741.
- **Message editing or recall.** A sent message is immutable. Recall implies
  the sender can know it was not yet read, which the ack model deliberately
  does not promise.
- **Cross-machine delivery.** The store is machine-global, not network-shared.
  Everything here is one machine's sessions talking to each other.
- **Export and import.** `message` is deliberately NOT serialised by
  `src/roadmapexport.cpp` and gains no `"t"`-tagged record type of its own.
  The reason is structural rather than a judgement about worth:
  **a message references two projects and an export carries one**, so exporting
  a project's mail would import rows whose other end does not exist — the
  dangling reference § 2.5 exists to prevent, arriving through the import path
  instead. `kExportSchemaVersion` therefore does not move. The cost is real and
  accepted: an export/import round-trip loses mail. No id — this is a decision
  not to build it.

## 6. Tests

Feature test: `tests/features/session_message/`, covering INV-1, INV-2, INV-3,
INV-4, INV-8, INV-9, INV-10, INV-11, INV-12, INV-13, INV-14, INV-15, INV-16,
INV-17, INV-18 and INV-19 — written out rather than as a range, so
the parity between this list and § 3 stays mechanically checkable. INV-4 and
INV-10 are covered by source inspection, the rest by behaviour against a
temporary store. INV-5 is withdrawn. Label
`features`. Wired into an existing bundle's `SOURCES`
list — ask `build_target_for` which bundle owns the file rather than guessing,
and check `ctest -N -R` moves before and after.

INV-6 extends `tests/features/roadmap_store_upgrade/`, the harness that already
compares a created store against a climbed one.

INV-7 is a source scrape, sited with the verb's own tests, following
`tests/features/roadmap_migrate_verb/`'s `Ants4621HandlerReadsOnlyDeclaredArgs`.

Every test is verified to fail against pre-implementation source before the
implementation is written, per the project's test-first rule. **Each one is
run twice — as written, and against a state that should break its
invariant** — since a clause that cannot tell pass from breach is a tautology
however well it reads.

## 7. Cross-doc impact

- `docs/standards/mcp-error-codes.md` — gains `unknown_project` and
  `inbox_full`. Both are new; `no_project`, `not_found` and `bad_args` are
  already catalogued and this spec reuses them unchanged (checked 2026-08-22).
- `docs/standards/mcp-tools.md` — the new verb joins the authoring checklist's
  conformance set.
- `docs/specs/ANTS-3756-roadmap-store-schema.md` — the schema spec gains the
  tenth table.
- `CHANGELOG.md` — one `Added` entry on ship.
- `tool_info {catalog:true}` — the live verb catalogue picks the verb up
  automatically; no hand edit.

## Reload

`session_message` is registered in `mcp::registerProjectScopedVerbs()`, so
`ants-mcpd` serves it. A rebuilt `ants-mcpd` reaches a client on its next
reconnect (`/mcp`), with no terminal relaunch. The verb holds no running
state, so it has no stop/start control of its own. § 2.7 changes nothing
here. Under § 2.8 the status-bar chip counts snoozed and lapsed mail until the
terminal is next relaunched, because the terminal itself reads that count.

## Cold-eyes loop log

Rows live in [`../reviews/ANTS-4622-cross-session-mailbox-loop-log.md`](../reviews/ANTS-4622-cross-session-mailbox-loop-log.md).
