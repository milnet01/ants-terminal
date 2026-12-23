<!-- ants-spec-format: 1 -->
# ANTS-4908 — A work queue with leases for Colony

**Status:** accepted (2026-12-23); cold-eyes loops 1 and 2 folded.
**Kind:** implement.
**Source:** ROADMAP.md ANTS-4908 (user-request-2026-09-06, ADR-0005 D4).
**Blocker for:** ANTS-4910, ANTS-4911, ANTS-4912.
**Pairs with:** ANTS-4907.

**Layman:** A shared to-do list that several Claude sessions can safely take work from, one item each.

## 1. Problem

Colony ([ADR-0005](../decisions/0005-colony-multi-session-orchestration.md))
runs one orchestrator and several workers, each worker in its own git
worktree. Nothing records which worker holds which task:

1. Two workers can start one item. The roadmap's `in-progress` status names
   no holder, and a worker cannot set it: a `roadmap_log` write from a
   worktree is refused (`worktree_write`, ANTS-4907).
2. A worker that dies leaves nothing that says so.
3. A worker has nowhere to report. `session_message` addresses a project, and
   every worktree resolves to the same one (ANTS-4887).

ADR-0005 D4 settles where the answer lives: a reserved `colony` key in the
`item` table's `extras` column, with no `kSchemaVersion` bump. That column is
also read and written by others, which § 2.2 handles.

## 2. Surface

### 2.1 The record

One JSON object per queued item, at `extras.colony`:

```json
{
  "state": "claimed",
  "lane": ["src/foo.cpp", "tests/features/foo/"],
  "queued_at": "2026-12-23T01:00:00Z",
  "attempts": 1,
  "failure": "post-merge suite red: FooTest.Bar",
  "owner": "/path/to/project-colony/ANTS-1234",
  "heartbeat_at": "2026-12-23T01:05:00Z",
  "report": {
    "outcome": "done",
    "summary": "…",
    "commit": "0123abc",
    "changes": [
      {"kind": "name", "old": "a.b", "new": "a.c", "language": "lua"},
      {"kind": "behaviour", "sites": ["src/x.cpp"], "reader": "<a named person>", "language": null}
    ]
  }
}
```

| Key | Present | Meaning |
|---|---|---|
| `state` | always | `queued`, `claimed` or `reported` |
| `lane` | always | Project-relative paths the task may change; a trailing `/` covers a folder |
| `queued_at` | always | Set by every `queue` and `release`; the claim order |
| `attempts` | always | Raised by each new claim |
| `failure` | after a release with a `reason` | What the next worker must know |
| `owner` | `claimed`, `reported` | The worker's canonical worktree root |
| `heartbeat_at` | `claimed`, `reported` | The last sign of life |
| `report` | `reported` | The outcome. `changes` takes the two shapes of `~/.claude/standards/unchecked-changes.md` § 6 |

Times are UTC, `yyyy-MM-ddTHH:mm:ssZ`. The expiry is derived, not stored: a
claim is **stale** when `heartbeat_at` is more than `kStaleAfterSec` (900)
old. The owner is the worktree path because it outlives a process (ADR-0005
D4). A requeued task's next worker can get the same path, so the queue cannot
tell the two apart; § 2.3's fence before `release` does.

### 2.2 The store keeps the key to itself

Only two new members of `RoadmapStore` see the key:

```cpp
struct ColonyRow { qint64 itemPk; QString id, status, headline; QJsonObject record; };
// Every item of the project that carries a record; one row when `id` is given.
std::optional<QVector<ColonyRow>> colonyRows(qint64 projectId, const QString &id = {},
                                             QString *error = nullptr) const;
// Replaces the record; an empty object removes the key.
bool setColonyRecord(qint64 itemPk, const QJsonObject &record, QString *error = nullptr);
```

Every other path is made blind to it at these points:

- The row reader behind `readItem()` and `readItems()` drops `colony` from
  `ItemWrite::extras`. The migration's comparison, history rows and every
  reply built from an `ItemWrite` then never meet it.
- `setItemField(…, "extras", …)` and `setColonyRecord()` each re-read the
  column inside their own transaction and change only their own half. So a
  writer holding an older copy of `extras` cannot erase a claim.
- `RoadmapExport` drops it, on export and on rebuild. A claim is a fact about
  running sessions on one machine, and a rebuild elsewhere must not inherit it.
- `contentDigest()` hashes `extras` without it. The publish stamp compares that
  digest, so a claim would otherwise read as a roadmap change.

The column stays canonical JSON (ANTS-3756 INV-21), so the write is a
read, change and `canonicalJson()` under `BEGIN IMMEDIATE`. ADR-0005 names
`json_set`, which appends a key where the canonical form sorts it.

`setColonyRecord()` touches no other column, writes no history row and renders
nothing.

### 2.3 The `colony` verb

A new MCP verb, registered with the project-scoped verbs so `ants-mcpd`
serves it. `caller_cwd` is required. The project is the main checkout's row;
the caller is a **worker** when `GitRepo::linkedMainCheckout()` answers for
its repository root, and the **orchestrator** otherwise. The owner is always
that root and never an argument, so a worker cannot name another's.

| `op` | Caller | Arguments | Effect |
|---|---|---|---|
| `queue` | orchestrator | `id`, `lane` | No record, or `queued` → `queued`, with the lane given |
| `claim` | worker | `id` (optional) | `queued` → `claimed`. Without `id`, the oldest `queued_at`, ties by id |
| `heartbeat` | worker | `id` | Renews the caller's claim |
| `report` | worker | `id`, `outcome`, `summary`, `commit`, `changes` | `claimed` → `reported` |
| `release` | the owner, or the orchestrator | `id`, `reason` | Any state → `queued`. Drops `owner`, `heartbeat_at` and `report`; `reason`, when given, becomes `failure` |
| `remove` | orchestrator | `id` | Drops a `queued` or `reported` record |
| `list` | either | `id` (optional) | Reads; see below |

`outcome` is `done`, `blocked` or `failed`. `summary` is required. `done` also
requires `commit` and `changes`, where `[]` declares nothing. A `changes` entry
outside § 2.1's two shapes is `bad_args`. An owner may `release` only a
`claimed` task: once reported, the orchestrator decides.

**A claim is safe to repeat.** A worker that already holds a claim gets it
back, with `resumed:true`, when it claims with no `id` or the same one. A lost
reply therefore costs nothing.

**An empty queue is `ok:true` with `empty:true`**, the signal a worker exits
on (ADR-0005 D7). It is never the reply to a failed write.

**A stale claim is shown, never taken.** `claim` skips it. The orchestrator
checks the holder is gone, clears its worktree, then calls `release`
(ADR-0005 D4, fence before reap). Until then a holder that wakes up still
holds its task.

**`heartbeat` within `kHeartbeatMinSec` (60) of the last writes nothing** and
replies `renewed:false`. Every store write makes the other processes re-read
their cached roadmap.

A successful `claim` replies with `id`, `headline`, `lane`, `attempts` and,
where present, `failure`. `list` replies with one row per record, oldest
`queued_at` first: `id`, `headline`, `status` (the roadmap's), `state`,
`attempts`, `owner`, `heartbeat_age_sec`, `stale` and `outcome`, each only
where it applies, plus `counts` per state. With `id` it gives the whole
record.

### 2.4 Refusals

| Code | When |
|---|---|
| `worktree_write` | A worker calls `queue` or `remove`. The message leaves it to the orchestrator; it does not say to pass the main checkout |
| `not_a_worktree` (new) | The orchestrator calls `claim`, `heartbeat` or `report` |
| `not_queued` (new) | `id` has no record and `claim_lost` does not apply, or `claim` names a `reported` task |
| `claim_held` (new) | `claim` names a task another worker holds, or a second task while holding one; `queue` or `remove` names a `claimed` task; `queue` names a `reported` one. Carries `held_id` and `owner` |
| `claim_lost` (new) | A worker's `heartbeat`, `report` or `release` names a task that is not `claimed` by it, or has no record. The worker stops |
| `item_closed` (new) | `queue`, or `claim` with an `id`, names a shipped or dropped item |
| `bullet_not_found` | `id` names no item |
| `project_not_registered` | The store holds no row for the project |
| `too_large` | The record would pass `kRecordMaxBytes` (64 KiB), or, for a `queued` one, that less the 8 KiB kept free for the claim's own fields |
| `bad_args`, `missing_field`, `bad_mode` | As every verb |
| `store_failed` | The store could not be read, locked in time or written. Nothing changed; call again |

A `claim` with no `id` skips closed items.

A `lane` holds 1 to 500 paths. An absolute path, an empty one, a `..` or `.`
segment, or a control character is `bad_args`. The verb stores and compares
paths and opens none.

### 2.5 Where the code goes

`src/colonyqueue.{h,cpp}` holds the rules: one function per op, each given a
`RoadmapStore &`, the project id, the owner and the time. Each writing op runs
its read, decision and write between `RoadmapStore::begin()` and `commit()`.
It joins `ants_roadmapstore_lib`, which `ants-mcpd` and `test_core` both link.
`src/remotecontrol_colony.cpp` resolves the caller, reads the clock once and
shapes the reply.

## 3. Invariants

- **INV-1** — One task has at most one owner, however many workers claim at
  once. *Test:* `tests/features/colony_queue`: eight threads, each with its own
  store connection and owner, claim with no `id` over a queue of five; five
  succeed on five different ids and three reply `empty`.
  *Breaks when:* the read and the write are in separate transactions.
- **INV-2** — A write that cannot take the store's lock replies
  `store_failed` and changes nothing; it never replies `empty` or `ok`.
  *Test:* `tests/features/colony_queue`: one connection holds a transaction
  open while another, its deadline shortened, runs each writing op.
  *Breaks when:* a failed `begin()` is read as finding no task.
- **INV-3** — A repeated `claim` by the holder returns the same task and does
  not raise `attempts`. *Test:* `tests/features/colony_queue`.
  *Breaks when:* a retry takes a second task, or is refused.
- **INV-4** — A stale claim is never given to another worker, and its holder's
  `heartbeat` renews it. *Test:* `tests/features/colony_queue`, with the time
  passed in. *Breaks when:* `claim` treats age as release, so two workers run
  one task.
- **INV-5** — After a `release`, the former holder's `heartbeat`, `report` and
  `release` reply `claim_lost` and change nothing, also when a worker in
  another worktree now holds the task. *Test:* `tests/features/colony_queue`.
  *Breaks when:* an op checks the state without the owner.
- **INV-6** — Each op refuses the caller § 2.3 does not name for it, and the
  owner stored is the calling worktree's root, from any folder inside it.
  *Test:* `tests/features/colony_verb`. *Breaks when:* the owner is an argument
  or the caller's own subfolder.
- **INV-7** — A claim survives every other writer: an `extras` write made from
  a copy read before the claim, and a re-run of `roadmap_migrate`, which also
  reports no change or conflict on `extras`. *Test:*
  `tests/features/colony_queue`, one leg each, on an item that also carries
  another `extras` key, one the migration's source yields; that key survives
  `setColonyRecord()` too. *Breaks when:* a writer replaces the whole column, or
  the row reader passes the key through.
- **INV-8** — A claim is published nowhere. The rendered roadmap, the export and
  `contentDigest()` are the same bytes before and after `queue`, `claim` and
  `report`, and the item's `last_modified`, `provenance` and history are
  unchanged. A rebuild from an export that carries the key stores none. *Test:*
  `tests/features/colony_queue`. *Breaks when:* the export, the rebuild or the
  digest passes the key through, or the write goes through `writeItemColumn()`.
- **INV-9** — The stored column stays canonical JSON after every op. *Test:*
  `tests/features/colony_queue`, by raw SQL against `canonicalJson()` of the
  parsed value, on an item whose other key sorts after `colony`.
  *Breaks when:* the write is an appending `json_set`.
- **INV-10** — A `heartbeat` within 60 seconds of the last leaves the store's
  `total_changes()` unmoved. *Test:* `tests/features/colony_queue`.
  *Breaks when:* every call writes.
- **INV-11** — The lane rules of § 2.4 hold, and a record over 64 KiB is
  refused with the old record kept. *Test:* `tests/features/colony_queue`.
  A task queued or released at the size limit can still be claimed.
  *Breaks when:* a `..` lane or an unbounded `summary` is stored, or a queued
  record leaves no room to claim it, which stops every worker behind it.

## 4. RAM / build cost

One record per queued item, capped at 64 KiB, in rows that already exist. The
orchestrator removes a record after its merge, so the count follows the queue
and not the roadmap. Nothing is cached. No new library or target.

## 5. Tests

- `tests/features/colony_queue/` in `test_core`: the store members and the
  rules (INV-1 to INV-5, INV-7 to INV-11).
- `tests/features/colony_verb/` in `test_claude`: the caller split, the
  refusal codes and the reply shapes (INV-6).

Label `features;fast`. The code is new, so each test is seen to fail by
breaking the rule it names, as its *Breaks when* says.

## 6. Reload

`ants-mcpd` serves the verb from its own process, so a rebuilt server reaches
a client on its next reconnect and no terminal restarts. The feature has no
running state and so no stop control: with no orchestrator or worker calling
it, nothing runs.

An `ants-mcpd` or terminal built before this feature reads the same store
without § 2.2's guards. Its writes can erase a claim and its export can carry
the key. Neither loses roadmap text. Rebuild and reconnect before a Colony run.

## 7. Alternatives considered (and rejected)

- **A new table.** A cleaner home, but it needs a `kSchemaVersion` bump, which
  locks every older build out of every project (ADR-0005 D4).
- **A separate database file.** No bump and no guards, but a claim could then
  outlive its item, and the claim and the item's status could not be read
  together.
- **An expired claim is taken by the next `claim`.** Fewer steps, but the old
  worktree still exists and its session may only be slow, so two workers would
  run one task (ADR-0005 D4, fence before reap).
- **One verb per op.** Six more names in every session's tool list for one
  record.

## 8. Out of scope

- Opening a worker's tab — ANTS-4909.
- When a worker heartbeats and what it reports — ANTS-4910.
- Choosing lanes, merging, clearing worktrees, and flipping the item's roadmap
  status — ANTS-4911.
- Refusing a task whose lane overlaps one in flight. ADR-0005 D9 makes that a
  preference of the orchestrator, not a rule of the queue.

## 9. Cross-doc impact

- `docs/standards/roadmap-data-model.md` § 4.3: the reserved `colony` key.
- `docs/standards/mcp-error-codes.md`: the five new codes, and the remedy
  `worktree_write` has here.
- `docs/standards/mcp-behavioural-notes.md`: a section for the verb.
- `docs/decisions/0005-colony-multi-session-orchestration.md` D4: the write is
  a canonical rewrite, not `json_set`, and the expiry is derived.
- README's verb count, `.indie-review/partition.json`, CHANGELOG.

## Cold-eyes loop log

Rows live in `../reviews/ANTS-4908-colony-work-queue-loop-log.md`.
