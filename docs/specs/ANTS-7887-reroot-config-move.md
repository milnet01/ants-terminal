<!-- ants-spec-format: 1 -->
# ANTS-7887 — a rerooted project's saved terminal state follows it

**Status:** accepted (2026-12-08).
**Kind:** enhancement.
**Source:** ROADMAP ANTS-7887 (sculta-2b session request 2026-12-08; audit
trust left behind by the user 2026-12-08; the request-file route (§ 6) and
"the moved entry wins" (§ 2.3) are the author's calls, session 413).
**Pairs with:** ANTS-3857 (`roadmap_migrate op:"reroot"`, which this
extends), ANTS-3579 (the per-project token buckets it moves), ANTS-5311 (the
dropped-file shape it copies).

**Layman:** After a project folder moves, the terminal's saved token stats and
Roadmap window layout move with it.

## 1. Problem

*Present tense describes the code before this change.*

`RoadmapMigrateVerb::reroot()` moves a project's store row to a new root
with `RoadmapStore::setProjectRoot()` and nothing else. config.json keeps two
maps keyed by the old path:

1. **`claude.tokens_saved_by_project`** (ANTS-3579), keyed by each call's
   canonical `caller_cwd` (ANTS-3579 § 2.1), usually the project root. The
   status bar's "This project" figures read the focused
   root's bucket, so a moved project shows zero, and its history stays under
   the old key. `pruneProjectBuckets()` evicts by count and age only, so the
   old bucket is never dropped for being dead.
2. **`roadmap_view_state`**, keyed by the canonical path of the ROADMAP file
   `RoadmapDialog` shows. The moved project's dialog opens with default tabs
   and filters. The old entry is dropped by `prunePathKeyedMap()` the next
   time any view state is saved, since its path no longer exists.

The verb runs in `ants-mcpd`, but the running terminal owns config.json: it
holds the file in memory and rewrites it. `Config::save()` merges another
writer's change only per top-level key, so an edit by `ants-mcpd` to either
map would be overwritten by the terminal's next save of that map. The move
has to happen in the terminal.

## 2. Surface

### 2.1 The request file

A real reroot that changed `project.root`, to a root that does not nest
with the old one (§ 2.4), writes one request file to the
**config-move directory**,
`<GenericDataLocation>/ants-terminal/config-moves/` (beside
`TokenUsageEngine::peerSnapshotDir()`), created 0700 with
`ensurePrivateDir()`:

```json
{"format":"ants-config-move/1","from":"<previous_root>","to":"<project_root>"}
```

- Name `<unix_ms>-<pid>.json`, created with `QIODevice::NewOnly` through a
  `.tmp` and a rename, so a reader never sees a partial file. A name that
  exists retries with the next millisecond.
- `from` and `to` are the reply's `previous_root` and `project_root`:
  canonical, as the store holds them and as ANTS-3579 INV-11 derives bucket
  keys.
- `RerootRequest` gains `QString configMoveDir`. The handler in
  `RemoteControl::cmdRoadmapMigrate` sets it to the directory above; empty
  writes nothing (tests that do not exercise it).
- The reply gains `config_move_queued: true`, or `false` with
  `config_move_error` when the write failed. A move whose roots nest
  (§ 2.4) is never written, so it replies `false` with the reason. **A failed write does not fail
  the reroot**: the store change is the verb's contract, and it has already
  committed.
- A dry run, a refusal, an `unchanged` reply, and a row whose previous root
  was empty write nothing and carry neither field.

### 2.2 The terminal applies it

`MainWindow::applyConfigMoves()` runs at startup **after** the
startup `foldDeadPeers()` call (in `setupClaudeServices()`, which the
constructor runs), so a helper that exited before the
start folds under `from` first and then moves, and on every
`directoryChanged` of a watcher on the config-move directory, created as `m_peerUsageWatcher` is:

1. List `*.json` and adopt `*.claimed-<pid>` files whose pid no process holds,
   and those under its own pid that it did not make,
   (ANTS-5311 INV-14's rule). Sort by the `<unix_ms>-<pid>` stem, oldest
   first, so a chain a → b → c applies in order.
2. Claim each by renaming it to `.claimed-<own pid>`. A failed rename means
   another terminal claimed it: skip.
3. Read and check it (§ 2.4). A file that fails is deleted and logged: it can
   never become valid.
4. Apply every claimed move to `m_config` in order with `ConfigMove::apply()`
   (§ 2.3), and re-key the terminal's live per-project counter with a new
   `ClaudeIntegration::moveSessionProject(from, to)`: by the same path rule,
   bytes add to any existing entry and the touch sequence keeps the later
   value.
5. One `m_config.save()` for the batch. Where it wrote, delete the claimed
   files. Where it did not, keep them as `.claimed-<own pid>`: once this
   terminal exits, the next start adopts them (step 1), and a move already
   applied changes nothing (§ 2.3). Renaming them back would wake the
   watcher, and a save that keeps failing would loop (ANTS-5311 § 5).

### 2.3 `ConfigMove::apply()`

`src/configmove.{h,cpp}` holds the merge and the request-file steps, so
both are testable without a `MainWindow`. `applyConfigMoves()` runs § 2.2
steps 1 to 3 through `claim()`, step 4 through `applyToConfig()`, and step
5's file half through `settle()`:

```cpp
namespace ConfigMove {
struct Maps { QJsonObject tokensByProject; QJsonObject roadmapViewState; };
// Moves every entry keyed by `from`, or by a path under `from/`, to the
// same key under `to`. Returns true when either map changed.
bool apply(Maps &maps, const QString &from, const QString &to);

struct Request { QString from, to, claimedPath; };
// § 2.2 steps 1-3 over `dir`, claiming as `ownPid`: the valid requests,
// oldest first. Deletes each file that fails § 2.4.
QList<Request> claim(const QString &dir, qint64 ownPid);
// Deletes the claimed files when `saved`; otherwise touches nothing.
void settle(const QList<Request> &claimed, bool saved);
// apply() over `config`'s two maps, stored without a save or a prune.
bool applyToConfig(Config &config, const QString &from, const QString &to);
}
```

- **Token bucket.** Every `tokensByProject` key equal to `from` or starting
  with `from + "/"` merges into the same key under `to`: `lifetime` summed;
  each `monthly` month summed; `since` the earlier non-empty date; `updated` the later. Then the old key is
  removed. No such key changes nothing.
- **View state.** Every `roadmapViewState` key equal to `from` or starting
  with `from + "/"` moves to `to` plus the same remainder. Where the new key
  is already held, the moved entry wins: it is the moved project's state.
- Because the `from` entries are removed in the same save, applying a move
  twice equals applying it once.

### 2.4 What a valid request is

The directory is the user's and 0700, but its files are input. A request
counts only when: it is a regular file, not a symlink; at most 4 KiB;
JSON with exactly `format`, `from` and `to`; `format` is
`"ants-config-move/1"`; `from` and `to` are absolute, non-empty, free of
NUL, and neither is equal to or under the other, so applying a move twice
equals applying it once (§ 2.3).

### 2.5 What does not move

- `audit_rule_pack_trust`: the user decided on 2026-12-08 that a moved
  project asks for audit trust again at its new root.
- `claude_project_dirs`: a list the user chose, not keyed to a store row.

## 3. Invariants

- **INV-1** — A real reroot queues exactly one move, unless its roots nest. *Test:*
  `tests/features/reroot_config_move`: reroot a temporary project with
  `configMoveDir` set; the directory holds one `.json` whose `from` and
  `to` equal the reply's `previous_root` and `project_root`, and the reply
  carries `config_move_queued:true`; a confirmed reroot into a folder
  under the old root replies `config_move_queued:false` with a
  `config_move_error` and writes nothing. *Breaks when:* the write is
  missing, writes the request's `caller_cwd` rather than the stored root,
  or queues a nested move the terminal would delete.
- **INV-2** — Nothing else queues one. *Test:* same directory: a dry run, an
  `unchanged` reroot and a `confirm_required` refusal leave the directory
  empty and their replies carry no `config_move_queued`. *Breaks when:* the
  write sits before the dry-run return or the guard.
- **INV-3** — A bucket merges, not replaces. *Test:* `ConfigMove::apply` with
  `from` = {lifetime 10, monthly {2026-11: 4, 2026-12: 6}, since
  2026-10-01, updated 2026-12-01T00:00:00} and `to` = {lifetime 5, monthly
  {2026-12: 5}, since 2026-11-15, updated 2026-12-07T00:00:00}: `to` becomes
  lifetime 15, monthly {2026-11: 4, 2026-12: 11}, since 2026-10-01, updated
  2026-12-07T00:00:00, and `from` is gone. *Breaks when:* `to` is
  overwritten (lifetime 10) or months are not summed (2026-12 = 6).
- **INV-4** — Both maps move by path, not by string prefix. *Test:* view-state
  keys `/p/a/ROADMAP.md`, `/p/a/docs/ROADMAP.md` and `/p/a-old/ROADMAP.md`,
  and token buckets `/p/a/sub` and `/p/a-old`, move `/p/a` → `/q/a`: the
  first two keys become `/q/a/ROADMAP.md` and `/q/a/docs/ROADMAP.md`, and
  the bucket `/p/a/sub` becomes `/q/a/sub`; `/p/a-old/ROADMAP.md` and
  `/p/a-old` are unchanged. *Breaks when:*
  the match is `startsWith(from)` without the `/`.
- **INV-5** — Applying twice equals once. *Test:* apply INV-3's move twice; the
  maps after the second call equal those after the first, and it returns
  false. *Breaks when:* `from` is kept, so the second call adds again.
- **INV-6** — One terminal applies a request, once. *Test:* two `ConfigMove::claim`
  calls over one directory with different `ownPid`s: the first returns the
  request and the second returns nothing; a `.claimed-<pid>` of a dead pid
  is adopted; `settle(…, false)` leaves the request as `.claimed-<pid>`. *Breaks when:*
  the claim is a copy rather than a rename, files are deleted before the
  save, or a failed save renames the claim back.
- **INV-7** — Untrusted requests apply nothing. *Test:* one fixture each — a
  symlink, a 5 KiB file, a wrong `format`, a relative `to`, `from` equal to
  `to`, `to` under `from`, an extra field: `ConfigMove::claim` deletes each
  and returns no request. *Breaks
  when:* any § 2.4 check is missing.
- **INV-8** — Moves apply after the startup peer fold, and the live counter
  follows. *Test:* source scrape of `MainWindow::setupClaudeServices()`, where
  the constructor's startup fold runs: the `applyConfigMoves()` call follows
  the startup `foldDeadPeers()` call, not only the watcher's; and a
  `ClaudeIntegration` with 100 bytes under `from` holds them under `to`
  after `moveSessionProject`. *Breaks when:* the move runs first, so a dead helper's
  snapshot under `from` recreates the old bucket, or the live map is left on
  `from`, so the session's own fold recreates the old bucket.
- **INV-9** — Only the two maps change. *Test:* a `Config` holding
  `audit_rule_pack_trust` and `claude_project_dirs` entries for `from` goes
  through `ConfigMove::applyToConfig`; both are byte-equal after. *Breaks when:* the move walks every
  path-keyed map.

## 4. Tests

- New `tests/features/reroot_config_move/` (`spec.md`, the test source),
  label `features;fast`, covering INV-1 to INV-9. Its bundle comes from
  `build_target_for`. INV-1 and INV-2 call `RoadmapMigrateVerb::reroot` on a
  store in a `QTemporaryDir`, as `tests/features/roadmap_migrate_verb` does.
- Each leg is seen red first against a stub: `ConfigMove::apply` returning
  false, `applyConfigMoves` empty, the verb not writing.

## 5. Failure modes

- **No terminal is running.** The request waits in the directory and applies
  at the next start, after the startup peer fold (INV-8).
- **The running terminal predates this change.** It does not watch the
  directory, so requests wait until it is relaunched, then apply.
- **Two terminals run.** The rename claim lets one apply it; the other
  reloads config.json when the first saves (`onConfigFileChanged`).
- **A helper still running at the move, or a terminal that did not claim the
  request, holds tokens under the old root.** The helper's snapshot, or that
  terminal's live counter, folds later under `from`, recreating a small old bucket. Accepted:
  the count is kept, only attributed to the old path, and
  `pruneProjectBuckets()` ages it out.
- **A view state is saved between the folder move and the reroot.**
  `prunePathKeyedMap()` drops the old entry, whose path is gone (§ 1), so the
  move finds nothing and the dialog opens with defaults. Accepted: the
  request applies on the next watcher event after the reroot, so the gap is
  the time between moving the folder and rerooting it.
- **The save fails.** The claim is kept and applies at the next start after
  this terminal exits (§ 2.2 step 5).
- **The request write fails.** The reroot still succeeds; the reply says
  `config_move_queued:false` with the reason, and the stats stay at the old
  path, as today.

## 6. Alternatives considered (and rejected)

- **A JSON-RPC call from `ants-mcpd` to the terminal**, as
  `ants/verifyTrustPrompt` does (ANTS-5464). Immediate, but a move made while
  no terminal runs, or while the running one predates the handler, is lost
  (`-32601`). The file waits for a terminal that can apply it.
- **`ants-mcpd` edits config.json itself** under `Config::save()`'s lock. The
  per-key merge lets the terminal's next save of either map undo the move
  (§ 1).
- **Leave it to pruning.** The view state would be dropped, not moved, and the
  token bucket is never dropped for being dead.

## 7. Out of scope

- Re-keying snapshots of helpers still running, and the live counters of
  terminals that did not claim the request (§ 5).
- Any path-keyed key beyond the two in § 2.3 (§ 2.5).

## 8. Reload

The `ants-mcpd` half (the request write) reaches a session at its next
`/mcp` reconnect. The terminal half needs a terminal restart: the watcher and
`applyConfigMoves()` are terminal code. No request is lost meanwhile: one
written before the restart applies at it (§ 5). The feature has no running
state, so no stop/start control; deleting a request file cancels it.

## 9. RAM / build cost

One file of under 4 KiB per reroot, deleted once applied; reroots are rare and
manual, so no cap. One new source pair and one test bundle; no new dependency.

## 10. What checks this

| Rule | What catches a breach |
|------|----------------------|
| INV-1 … INV-9 | `tests/features/reroot_config_move` |
| § 2.5's user decision | INV-9 |
| § 5's accepted old-root remnant and view-state loss | **nothing** — by design |

## 11. Cross-doc impact

- `docs/standards/mcp-behavioural-notes.md` (`roadmap_migrate`): the reply's
  `config_move_queued` and `config_move_error`.
- `docs/specs/ANTS-3579-scope-tokens-saved-status-bar.md`: a note that a
  reroot merges buckets, citing this spec.
- CHANGELOG `[Unreleased]`.

## 12. Cold-eyes loop log

Rows live in [`../reviews/ANTS-7887-reroot-config-move-loop-log.md`](../reviews/ANTS-7887-reroot-config-move-loop-log.md).
