<!-- ants-spec-format: 1 -->
# ANTS-7888 — a renamed project's old slug still receives its mail

**Status:** accepted, cold-eyes loops 1 + 2 folded (2026-12-08).
**Kind:** feature.
**Source:** ROADMAP ANTS-7888 (sculta-2b session request 2026-12-08; route
decided by the user 2026-12-08: build on a branch, go live at the next
terminal relaunch).
**Pairs with:** ANTS-7886 (`roadmap_migrate op:"rename"`, which writes the
alias), ANTS-4622 (the mailbox whose recipient lookup this widens),
ANTS-3781 (the upgrade ladder this adds rung 6 to).

**Layman:** When a project is renamed, notes sent to its old name still reach
it, and the sender is told the new name.

## 1. Problem

*Present tense describes the code before this change.*

`RoadmapMigrateVerb::rename()` changes a project's `export_slug` through
`RoadmapStore::setProjectIdentity()`, a single `UPDATE project`. Nothing
remembers the old slug.

1. **Mail to the old slug is refused.** `session_message op:"send"` resolves
   `to` with `RoadmapStore::projectIdForSlug()` (the dry-run path,
   `sendPreview()`) and the anonymous `resolveRecipient()` in
   `src/roadmapstore.cpp` (`sendMessage()`, `sendToMany()`). Both read
   `project.export_slug` only, so `to:"forma"` refuses `unknown_project`
   after the 2026-12-08 rename of forma to sculta. Every session that learned
   the old name, and every note that quotes it, now fails.
2. **The old slug is free for a stranger.** Nothing stops a new project
   registering `forma`, after which mail meant for sculta reaches it.

The fix needs a stored fact (which slugs a project used to have), so it needs
a table, and a table means `kSchemaVersion` 5 → 6. The value cannot be
derived: no existing row records a past slug (`message` keys on
`project_id`; `relationship.dst_project` holds slugs but none name
`forma` — `sqlite3 -readonly ~/.local/share/ants-terminal/roadmap.sqlite
"select count(*) from relationship where dst_project='forma'"` → 0).

## 2. Surface

### 2.1 The table and rung 6

```sql
CREATE TABLE project_alias (
  alias       TEXT PRIMARY KEY
              CHECK (alias GLOB '[a-z0-9]*'
                 AND alias NOT GLOB '*[^a-z0-9-]*'),
  project_id  INTEGER NOT NULL REFERENCES project(project_id)
)
CREATE INDEX idx_alias_project ON project_alias (project_id)
```

- The `CHECK` is `project.export_slug`'s, so an alias is always a slug a
  project could hold.
- The index follows ANTS-3756 § 4's rule that every foreign-key column is
  indexed.
- Both statements are constants in `src/roadmapstore.cpp`'s anonymous
  namespace (`kProjectAliasDdl`, `kProjectAliasIdxDdl`), appended to
  `freshSchemaDdl()` and issued verbatim by the rung to version 6 in
  `RoadmapStore::upgradeLadder()`: the `kMessageTableDdl` shape, so
  ANTS-3781 INV-8 holds by construction.
- `RoadmapStore::kSchemaVersion` becomes 6, and its comment gains the
  "5 → 6 by ANTS-7888" line.

### 2.2 One namespace

**A slug names at most one project, whether as its `export_slug` or as an
alias.** SQLite cannot put a `UNIQUE` across two tables, so the three
writers of a slug enforce it, inside their transaction:

- `RoadmapStore::registerProject()` refuses a slug that is any project's
  alias.
- `RoadmapStore::setProjectIdentity()` refuses a slug that is **another**
  project's alias (§ 2.3 covers its own).
- `RoadmapExport::rebuildProject()`, on its `INSERT INTO project` branch,
  refuses a slug that is any project's alias. Its revive branch keeps the
  row's own slug and needs no check.

`rg -n "INSERT INTO project \\(|UPDATE project SET export_slug" src` → three
hits, one in each of those functions.

`RoadmapMigrateVerb::run()` (registering) and `RoadmapMigrateVerb::rename()`
refuse a slug that is another project's alias as they refuse a held one,
with `slug_collision`, and add `alias_of`, the holder's current
`export_slug`.
`RoadmapExport::runImportCommand()` has no refusal code: it refuses an
alias-held slug as it refuses a held one, exit 1 with a message, and the
message names the holder's current `export_slug`.

### 2.3 Rename writes the alias

`setProjectIdentity(projectId, newSlug, name)` runs in one `ImmediateTx`:

```
1. DELETE FROM project_alias WHERE alias = newSlug AND project_id = projectId
2. UPDATE project SET export_slug = newSlug, name = name WHERE project_id = projectId
3. if oldSlug != newSlug:
     INSERT INTO project_alias (alias, project_id) VALUES (oldSlug, projectId)
```

- Step 1 lets a project take back a name it used before (a → b → a).
- Aliases key on `project_id`, so a chain needs no walking: after
  a → b → c, both `a` and `b` resolve to the project now called `c`.
- Any failure rolls the whole call back; the slug never changes without its
  alias.
- A name-only rename writes no alias.

### 2.4 Resolving mail

```cpp
// ANTS-7888 — resolve a mail recipient: the project whose export_slug is
// `slug`, else the project holding `slug` as an alias. nullopt with an empty
// error = no such slug; nullopt with an error = the read failed.
struct SlugTarget {
    qint64  projectId = 0;
    QString exportSlug;      // the project's CURRENT slug
    bool    viaAlias = false;
};
std::optional<SlugTarget> resolveSlugOrAlias(const QString &slug,
                                             QString *error = nullptr) const;
```

- A deregistered project's row is returned, as `projectIdForSlug()`
  returns it (ANTS-5366 § 2.2): its mailbox stays reachable by every name it
  had.
- `resolveRecipient()` and `sendPreview()` call it instead of
  `projectIdForSlug()`. **`projectIdForSlug()` and `readProjectBySlug()`
  stay exact**: the roadmap verbs, the migration load
  (`markUnresolvedLinks()`), the export and `opOutbox()`'s `to` filter
  address a project by its current slug only.
- `BroadcastOutcome` gains `QString aliasOf`. `sendMessage()` and
  `sendMessageDeduped()` gain a trailing `QString *aliasOf = nullptr`, set
  inside the send's transaction when `toSlug` resolved through an alias;
  `opSend()` reads it for the reply.

### 2.5 What the caller sees

When `to` resolved through an alias, the reply, the dry-run reply and a
refusal carry
`alias_of: "<current export_slug>"`. When one entry of a `to` list did, that
entry's object in `sent`, `refused` or `would_refuse` carries it;
`would_send_to` entries stay strings. Otherwise the field is absent, as
`duplicate_of` is. `to` still echoes what the caller sent. `unknown_project`
and its `candidates[]` are unchanged; `slugCandidates()` offers current
slugs only.

## 3. Invariants

All tests open a `RoadmapStore` in a `QTemporaryDir` and register projects
A (slug `a`) and B (slug `b`).

- **INV-1** — Mail to an alias reaches the renamed project. *Test:*
  `tests/features/roadmap_slug_alias`: rename A to `a2`; `sendMessage(to:"a")`
  succeeds; `inboxFor(A)` lists it; the `session_message` handler's reply
  carries `alias_of:"a2"`; a dry run returns `would_send:true`,
  `alias_of:"a2"` and writes no row. *Breaks when:* `resolveRecipient()` or
  `sendPreview()` still reads `project.export_slug` alone.
- **INV-2** — A rename keeps every earlier name. *Test:* same directory: rename
  A a → a2 → a3; `resolveSlugOrAlias` of `a` and of `a2` both return A with
  `exportSlug == "a3"` and `viaAlias`. *Breaks when:* an alias stores the
  slug it points at rather than the `project_id`, or a rename replaces the
  previous alias row.
- **INV-3** — Taking back an old name leaves no alias for it. *Test:* rename A
  a → a2 → a, once by `setProjectIdentity` and once by `roadmap_migrate
  op:"rename"` from A's root; `SELECT alias FROM project_alias WHERE project_id = A` returns
  exactly `a2`, and `resolveSlugOrAlias("a")` has `viaAlias == false`.
  *Breaks when:* step 1 of § 2.3 is missing (the rename refuses, or a stale
  `a` row stays beside the export_slug `a`), or the verb refuses a project's
  own alias.
- **INV-4** — One namespace. *Test:* after renaming A to `a2`:
  `registerProject` of a new root with slug `a` fails and writes no row;
  `setProjectIdentity(B, "a")` fails and B keeps `b`;
  `roadmap_migrate` registering a new root, and `op:"rename"` from B's root,
  each asking for `a`, refuse `slug_collision` with `alias_of:"a2"`; `rebuildProject` of an
  export whose slug is `a` fails and leaves no project row. *Breaks when:*
  one writer lacks the check, or only the verbs check (the store-level and
  rebuild legs go red).
- **INV-5** — Exact lookups do not see aliases. *Test:* after renaming A to
  `a2`, `projectIdForSlug("a")` and `readProjectBySlug("a")` return nullopt.
  *Breaks when:* the alias read is folded into `projectIdForSlug()`, which
  would make the migration load and the roadmap verbs answer to old names.
- **INV-6** — An alias is atomic with its rename. *Test:* create a
  `project_alias` row `a` for B by raw SQL, so the step-3 insert must fail
  on the primary key; `setProjectIdentity(A, "a2")` returns false and A's
  `export_slug` is still `a`. *Breaks when:* the three steps run outside one
  transaction.
- **INV-7** — A deregistered project keeps its aliases. *Test:* rename A to
  `a2`, deregister A; `sendMessage(to:"a")` still delivers to A.
  *Breaks when:* `deregisterProject()` deletes `project_alias` rows.
- **INV-8** — The upgrade is complete and shape-equal. *Test:*
  `tests/features/roadmap_store_upgrade`'s existing ANTS-3781 INV-4 (a rung
  per version) and INV-8 (DDL-built and climbed stores compare equal) pass at
  version 6, and a version-5 store holding a project climbs with that project
  intact and an empty `project_alias`. *Breaks when:* rung 6 issues
  different text from `freshSchemaDdl()`, or is missing.

## 4. Tests

- New `tests/features/roadmap_slug_alias/` (`spec.md`, the test source),
  label `features;fast`, covering INV-1 to INV-7. Its bundle comes from
  `build_target_for`. INV-1's handler leg calls the `session_message`
  handler the way `tests/features/session_message` does.
- `tests/features/roadmap_store_upgrade` gains the version-5 climb leg of
  INV-8; its existing legs need no edit, since they derive the version range.
- Each new leg except INV-5's is seen red before its code lands: the test is
  written first against the unchanged store, where `project_alias` does not
  exist, then the code is added. INV-5 already holds today; it is seen red
  once by folding the alias read into `projectIdForSlug()`, then that change
  is reverted.

## 5. Failure modes

- **An old binary meets the version-6 store.** `createSchema()` refuses a
  newer store (ANTS-3756 § 2.3). Every process still running a build older
  than this change — the terminal, and each session's `ants-mcpd` until it
  reconnects — loses the store until it is restarted. This is why the merge
  waits for a relaunch (§ 8).
- **A rename races a send.** Both hold `BEGIN IMMEDIATE`, so the send
  resolves either before the rename (by `export_slug`) or after it (by
  alias). Either way it is delivered.
- **A `to` list names one project twice by different names**
  (`["forma","sculta"]`). `sendToMany()` de-duplicates by the string given,
  so both entries deliver and the project gets the note twice. Kept: the
  outcome list answers each distinct string the caller sent.
- **The alias insert fails.** The rename rolls back whole (INV-6) and the verb
  refuses `store_failed`.

## 6. Alternatives considered (and rejected)

- **Resolve aliases inside `projectIdForSlug()`.** Smaller, but every caller
  would then answer to old names, including `markUnresolvedLinks()`, which
  decides whether a cross-project link resolves. Mail is the one consumer
  asked for.
- **SQLite triggers to enforce § 2.2.** They would also stop a raw-SQL writer,
  but there is none (§ 2.2's `rg`), the store has no trigger today, and a
  trigger's `RAISE` text is harder to turn into `slug_collision` than a
  check the method already makes.
- **Carry aliases in the JSONL export.** It would bump
  `RoadmapExport::kExportSchemaVersion`. Aliases exist only to route mail,
  and ANTS-4622 already accepted that an export round-trip loses mail; the
  `.backup` copy (ANTS-3794) keeps them.
- **Keep the old slug as a second project row.** Mail would land in that row's
  inbox, not the renamed project's.

## 7. Out of scope

- **Listing aliases** in `session_message op:"projects"` or offering them in
  `candidates[]`: excluded. A sender using an old name already learns the new
  one from `alias_of`.
- **Removing an alias by hand**: excluded; no request for it. A project frees
  one only by taking the name back (§ 2.3).
- **Other slug readers** (roadmap verbs, the export): excluded by § 6's
  first row. `relationship.dst_project` is no longer one: ANTS-7889 moves
  links naming any earlier slug to the new one, in the rename's transaction.
- **The export losing aliases**: an accepted cost, § 6.

## 8. Migration / compatibility

The user decided on 2026-12-08 that this goes live only at their next terminal
relaunch. Order:

1. Build and test on a branch in a worktree with its own build directory. The
   live `build/` and its `ants-mcpd` are never rebuilt from the branch.
2. At the relaunch: back up the store with sqlite3 `.backup`, merge to
   `main`, rebuild `build/`, and relaunch. The first open climbs the store to
   6.
3. Backfill the one alias this item was filed for, by hand, after the climb:
   `INSERT INTO project_alias (alias, project_id) SELECT 'forma', project_id
   FROM project WHERE export_slug = 'sculta'`. A one-off: no code carries it,
   since it is data about this machine's store.
4. Tell running sessions to reconnect (`/mcp`); until they do, their store
   verbs refuse with the newer-schema error.

## 9. Reload

The alias data lives in the store, which every call re-reads, so a new alias
works on the next call. The code runs in `ants-mcpd` (`session_message`,
`roadmap_migrate`) and in the terminal (which opens the store). A new
`ants-mcpd` reaches a session at its next `/mcp` reconnect. **The terminal
needs a restart, and that is unavoidable**: a schema bump locks every older
build out of the store (§ 5). No running state, so no stop/start control.

## 10. RAM / build cost

One row per slug-changing rename, two short columns; renames are rare and
manual, so no cap. No new build target outside the test bundle; no new
dependency.

## 11. What checks this

| Rule | What catches a breach |
|------|----------------------|
| INV-1 … INV-7 | `tests/features/roadmap_slug_alias` |
| INV-8 | `tests/features/roadmap_store_upgrade` |
| § 8's backfill | **nothing** — a one-off on the live store; checked by sending to `forma` after it |

## 12. Cross-doc impact

- `docs/specs/ANTS-4622-cross-session-mailbox.md` § 2 ("`to` is an
  `export_slug`, resolved against `project.export_slug`"): amended to say an
  alias also resolves, citing this spec.
- `docs/specs/ANTS-3756-roadmap-store-schema.md`: an amendment note, as
  ANTS-4622's — the table and the 5 → 6 bump.
- `.claude/rules/roadmap-store.md`: deregistering keeps `project_alias`
  rows.
- `docs/standards/mcp-behavioural-notes.md` (`session_message`): `alias_of`.
- CHANGELOG `[Unreleased]`.

## 13. Cold-eyes loop log

Rows live in [`../reviews/ANTS-7888-slug-alias-loop-log.md`](../reviews/ANTS-7888-slug-alias-loop-log.md).
