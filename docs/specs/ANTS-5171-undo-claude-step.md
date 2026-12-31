<!-- ants-spec-format: 1 -->
# ANTS-5171 — go back to before a Claude step, deleted and new files included

**Status:** accepted (2026-12-31).
**Kind:** feature.
**Source:** ROADMAP ANTS-5171 (coder-helper research, user request 2026-09-14).
**Pairs with:** ANTS-5170 (Review Changes by step: `SessionDigest::readSteps`,
`changesteps::group`), ANTS-1252 (the hook pack that starts a snapshot),
ANTS-8008 (`GitSafety`, which every git call here goes through).

**Layman:** Before each of Claude's steps, Ants quietly remembers how your
project's files looked. If a step goes wrong, you pick it from a list and the
files go back, also ones Claude deleted or made with a command.

## 1. Problem

1. Claude Code's own rewind undoes its file edits. It does not undo `rm`, `mv`
   or `cp` run through the shell.
   Source: https://thepromptshelf.dev/blog/claude-code-checkpointing-rewind-guide-2026/
2. Review Changes undoes blocks of a git diff (`diffblocks::undoAll`). It cannot
   bring back a file git never held, and says "New files will not be touched".
3. After a step deletes an untracked file, git shows nothing: the `Review Changes` button is off (`ants::parseReviewPorcelain`
   finds neither dirty nor ahead) and no step is listed.

The roadmap item proposed `git stash create`. Run on git 2.98.0, its commit
holds no untracked file, so it cannot repair case 3. This spec replaces it.

## 2. Surface

### 2.1 The parts

| Part | Where |
|---|---|
| Taking, listing and restoring snapshots | `src/turnsnapshot.{h,cpp}` |
| The private store, its lock and its limits, and how git is run on it | `src/turnstore.{h,cpp}`. Both need only Qt6::Core, `GitWrap`, `GitSafety` and `HostExec` |
| Starting one before a step | `hooks/ants-turn-snapshot.sh` on `UserPromptSubmit`, timeout 10 s, in `kPackHooks` and `tools/install-hooks.sh` |
| The program it runs | `ants-mcpd --snapshot-turn`, read beside `--version` before any server start; hook JSON on stdin. It starts `ants-mcpd --snapshot-prune <root>` once a day (§ 2.7) |
| The window | `src/turnundodialog.{h,cpp}`, opened by **Tools → Claude Code → Go Back to Before a Step…** and by a **Go Back…** button in Review Changes |
| The switch | `claude.turn_snapshots` in `config.json`, default `true`; a box in Settings → General |

The hook finds `ants-mcpd` as `ants-inbox-notice.sh` does. It prints nothing and
exits 0 whatever happens: its output would reach Claude, and exit 2 would stop
the prompt. It runs in every git repository, with or without `.ants-project`.

### 2.2 The private store

```text
<GenericDataLocation>/ants-terminal/turns/<16 hex of SHA-256 of the work tree's canonical root>/
    root          the canonical root, and `sha256` on a second line where the project
                  uses it. Written last; missing or different, the store is made anew
    lock          flock held for every operation below
    slow          how often in a row the budget ran out, and when last (§ 2.3)
    pruned        when the daily prune last ran
    git/          a bare repository, same object format as the project
      objects/info/alternates   the project's common objects folder
      index                     kept between snapshots, so unchanged files are not read again
      refs/turns/<ms>-<session>  one commit per snapshot, <ms> 13 digits, UTC
      refs/undone/<ms>-<of>      the state just before a restore, `<of>` being `step` or `restore`
```

`turns/` and each project's folder in it are 0700, which keeps other users out
whatever modes git gives the files inside. Nothing is written in the project's `.git`: a
ref there would show in `git log --all`, and `git push --mirror` would publish
untracked files.

A snapshot commit has no parent. Its message is one JSON object:

```json
{"v": 1, "session": "<Claude session id>", "ms": 1798737352848, "head": "<commit id, or empty>",
 "skipped": {"big.iso": "size", "node_modules/": "ignored"}, "modes": {"id_rsa": "600"},
 "usual": {"644": "664"}}
```

- `ms` is when the hook's payload was read.
- `skipped` holds root-relative paths the snapshot does not vouch for, each with
  the reason § 2.3 gives. One ending in `/` stands for everything under it.
- `modes` holds the permission bits of each file whose bits are not the usual ones for
  its git entry, 644 or 755, and of each folder not 755, its path ending in `/`. Git
  keeps only whether a file is executable, and nothing of a folder. `usual` names
  the bits most such files have here, where they are others: under a umask of 002 every
  file would be in `modes`.

A commit under `refs/undone` has a message of the same form, about the files it
holds. It has one parent: a commit of the tree the restore set out to write.

### 2.3 Taking a snapshot

Every git call runs in the project root through `HostExec::start` with
`GIT_INDEX_FILE`, `GIT_OBJECT_DIRECTORY` and `GIT_ALTERNATE_OBJECT_DIRECTORIES` set
to the store's paths after `GitWrap::readOnlyEnvironment()` has removed any
inherited ones. One budget of 4 s covers the whole snapshot, the lock included. After it
ran out three times in a row, a project is tried once an hour until a snapshot succeeds,
and the window says so: otherwise every prompt there would wait 4 s for nothing.

- `commit-tree`, `prune` and every call that names a store ref take `--git-dir` with
  the store instead: under the three variables git looks for refs, and `update-ref`
  writes them, in the project's `.git`.
- `commit-tree` is given a name and an address, since it fails where the user set none.
- Every other call passes `-c core.splitIndex=false`, without which git writes a
  shared index into the project's `.git`; `-c core.safecrlf=false`, without which one
  file with other line endings stops the snapshot; and `-c core.ignoreStat=false`,
  without which git never looks again at a file it added.
- `GIT_NO_REPLACE_OBJECTS` is set, or a `git replace` would bring back other content.

1. No snapshot, silently: the switch is off, no git repository at the payload's
   `cwd`, a bare repository, a sparse checkout, or an `agent_id` in the payload.
2. No `git/index` yet → copy the project's own, which keeps its record of
   unchanged files. It gets the name `index` only at the end of this step, so a copy cut
   short is never used. Keep the copy's modification time: git compares it to find a
   file changed in the same second. Clear the copy's assume-unchanged and
   skip-worktree marks, which hide a changed file from step 3. A leftover
   `index.lock` under our lock is removed.
3. Add the entries of files the project's own index has although git ignores them, where
   ours lacks them: they would pass for ignored files. Then list the paths that differ
   from the index (`ls-files -z --modified --others --exclude-standard`), and each entry
   with a link above it, since git looks through the link. Of these, `skipped` gets:
   - `size`: a file over 20 MiB, and the largest ones while the rest exceed 50 MiB in
     all (190 MiB took 4 to 6 s here, over the budget at every prompt);
   - `unreadable`: a file or folder that cannot be read. Git only warns about a folder;
   - `repository`: a nested repository.

   Whether or not they differ, `skipped` also gets:
   - `repository`: each submodule. Git would bring one back as an empty folder;
   - `filter`: each path on disk whose `filter` attribute is set (`check-attr -z --stdin filter`,
     over the index and the list): a large-file or encryption filter would write to
     the project's `.git`, or store one form and restore another;
   - `ignored`: what git ignores
     (`ls-files -z --others --ignored --exclude-standard --directory`). Otherwise a
     file the step takes out of `.gitignore` looks new, and going back would remove
     it. Git also prints a folder that is not ignored but holds only ignored files,
     and then what is in it: leave that folder out. An index entry still on disk that
     is ignored now joins too, and is dropped from the index, unless the project's own
     index has it (`ls-files -z --cached --ignored --exclude-standard` on each).

   An unmerged index entry of a skipped path is dropped, or `write-tree` fails.
4. Of the other listed paths, first drop (`update-index -z --force-remove --stdin`)
   each one that is no longer a file or a link there: gone, now a folder, or reached
   through a link. Then add the rest (`update-index -z --add --stdin`). In one call
   git stops at a file that became a folder, or the reverse. A path git refuses to
   add joins `skipped` as `refused`, and the adding runs again without it.
5. `write-tree`, `commit-tree`, `update-ref`. If `write-tree` reports a missing
   object, drop the index and start once more at step 2. It looks only at folders
   that changed since the last time; § 2.5 step 2 catches the rest.

`skipped` is worked out anew for each snapshot. A skipped path's index entry, if any,
is older than its file, so the path is listed as different again.

**Not covered**, and the window says so: files git ignores, empty folders, files
outside this work tree, the staging area, commits and branches.

### 2.4 Which snapshot belongs to a step

For step *i* of `SessionDigest::readSteps`, the newest snapshot of the same
session whose `ms` is

- not before `startedMs` − 0.5 s,
- not after the step's first call, or, if it has none, before the next step's
  `startedMs`, and
- after the last call of the earlier steps.

These calls are every tool call in the transcript, by its start time. `Step::calls`
leaves some out, such as an edit whose file is gone, so `SessionDigest::Step` gains
`firstCallMs` and `lastCallMs`, 0 when it made none.

No such snapshot: the step is listed, greyed, with "No copy was kept before this
step". A neighbour's snapshot is never used instead.

Measured 2026-12-31 over the hook records in this project's chats: a
`UserPromptSubmit` hook started 0.1 s before to 0.4 s after a typed prompt's
timestamp, and up to 19 s after that of a prompt queued while Claude worked. It
also ran for a background task's notice, which is no step.

### 2.5 Restoring

```cpp
namespace turnsnapshot {
struct Snapshot { QString id; QString session; qint64 ms = 0;  // before a restore: its <of>
                  QString head; QMap<QString, QString> skipped; };  // set by plan; path, reason
enum class Change { ComesBack, ChangesBack, IsRemoved };
struct Row { QString path; Change change = Change::ChangesBack;
             QString why; };                                // empty: can be restored
struct Plan { Snapshot from; QString root; QString head;     // where paths start; HEAD now
              QString seen; QList<Row> rows;
              QSet<QString> restored;                       // see below
              QString error; };
struct Outcome { QString undone; QString error; };
struct Kept { QList<Snapshot> steps, restores; bool paused; QString error; };

Kept kept(const QString &root, qint64 nowMs);               // newest first
Plan plan(const QString &root, const Snapshot &from);        // reads the files as they are now
Outcome restore(const QString &root, const Plan &plan, const QStringList &paths);
}
```

These wait for git and run on a worker. `kept` reads no messages: each names every
ignored file, and 200 of them with 20,000 files took 540 MB.

`plan` takes the tree of the files as they are now (`seen`) and compares it with `from`,
renames shown as a removal and a return. `from` may also be a state before a restore: a
restore is taken back, whole or in part, the same way it was made. `restored` then holds
the paths that restore changed and that are still as it left them, or gone.

A row is not covered when either side skipped its path or a folder above it. What only one
side skipped may be in neither tree, so it gets a row of its own, unless git ignores it:
a file the snapshot skipped that is gone, and one that is skipped only now. `why` is
the reason, or `name` where the file's name is not valid UTF-8.

`restore`:

1. Take the current tree again. A chosen path that differs from `seen` → refuse:
   "These files changed since you looked", naming them.
2. Check that every object of the chosen paths is present, both as they are now and
   as in the snapshot → else refuse. Without the first, git writes the old version
   and nothing can be put back.
3. **Nothing may be in the way that is not kept or not chosen.** A path about to be
   written must be absent, or in the current tree under that very name, or a folder
   holding nothing but files in the current tree that are chosen for removal; an empty one
   holds nothing to lose. Each
   folder above it must be absent, or a real folder, or a file or link in the current
   tree that is chosen for removal. A link to a folder is a link. Otherwise refuse,
   naming what is in the way. Git itself replaces an ignored file, folder or link here
   without a word (run on 2.98.0), so this is checked again right before step 6 writes.
4. Build the target: the current tree with the chosen paths as in the snapshot.
5. Commit the current tree as `refs/undone/<ms>-<of>`, its parent a commit of the target.
   No commit, no restore. Then `syncfs` the store: git leaves new objects in memory, and
   a file's only copy must be on the disk before the file is overwritten.
6. `update-index -q --refresh`, or git refuses a file written again with the same content.
   Then `git read-tree -m -u <current> <target>` on the store's index, under a umask of 077, so
   no other user can open a private file before its bits are set. Git writes the
   files and links, removes emptied folders, and refuses before writing
   anything if one of the files has changed since step 1. Then each file written and each
   folder made gets the bits its source has in `modes`, else in `usual`, else exactly 644
   or 755.

   The new ref is dropped, and `undone` is empty, only when nothing was written: git refused
   to start, or step 3 stopped it. When git stopped later, the store's index is given the
   target's entries for the chosen paths. A file git did write then counts as unchanged;
   otherwise one over 20 MiB would be skipped as too big and could not be put back.

The project's own index, `HEAD` and branches are never written.

### 2.6 The window

Left, one chat's steps, newest first: time and the first line of the prompt,
scrubbed as Review Changes does. Between them stands a line "Before files went back" for
each kept state before a restore. The chat is the tab's own; where Claude has ended there, the one with
the newest copy. A box above the list offers the other chats that have copies here.

Right, the files that differ from the chosen line's state, each with a box and one of
"comes back", "changes back", "is removed".

- The list covers every change since that step, whoever made it. A box starts
  ticked when this chat's steps from that one on account for the file
  (`changesteps::group`), or when the file is gone now, since bringing it back
  overwrites nothing. Any other starts unticked, marked "not changed by this chat".
  `group` gets each file's own path, not a link's target, and as `modifiedMs` the
  later of its write time and its status-change time: `mv` keeps the write time. A moved
  folder leaves both as they were on the files in it, so for a new file older than the
  snapshot the folders above it count too.
- For a state before a restore, the files in `restored` start ticked instead.
- Rows that are not covered have no box and say why: "stays" or "cannot come back".
- **Go Back** asks first: "Put back 3 files and remove 2 new ones? A copy of how
  they are now is kept for 7 days."
- Afterwards a line says what was done, with **Put It Back**: it chooses the line of the
  state before that restore and asks, as Go Back does. A window opened later offers it
  too, when the newest restore was one of a step.
- The window cannot be closed while files are written. One comparison runs at a time:
  each holds the lock the hook waits for.
- Where `HEAD` is no longer the snapshot's `head`, a line says "Commits stay as they are
  now. The files that go back will show as changes."
- The window names the project, what is not covered, and, where no copies exist, why: the
  switch is off, this is no git project, copying was too slow, or the hooks are not
  installed or find no `ants-mcpd`.

The text follows `docs/standards/dialogs.md`.

### 2.7 Keeping it small

At most 200 snapshots per project, none older than 7 days, the same for
`refs/undone`. A snapshot drops the refs over the limit. Once a day it also
starts `git prune --expire=now` in the store, under the lock and detached from the
hook. While the store's own objects exceed 1 GiB after that and more than one snapshot
is left, the older half goes and it prunes again. When the project lost a folder's tree
object, git stops pruning at the commit that names it: each ref whose tree, or whose
parent's, `git ls-tree -r` cannot read is dropped, and it prunes again. Ants deletes, at start and off the GUI thread,
every store whose newest ref is over 7 days old, giving it another name first. Turning the switch off deletes
nothing: those copies age out.

## 3. Invariants

- **INV-1** — A step that edits, deletes, moves and creates files through the
  shell, tracked and untracked, is undone to the same bytes, modes and link targets,
  § 9 aside. Among them: an executable file, one of mode 600, a link, a file replaced
  by a folder, and a folder replaced by a link. *Test:* `tests/features/turn_snapshot`.
  *Breaks when:* snapshots leave out untracked files, as `git stash create` does, or
  step 4 of § 2.3 is one call.
- **INV-2** — Taking, listing and restoring leave the project's
  `.git` byte for byte as it was. *Test:* `tests/features/turn_snapshot`, a hash of
  every file under `.git` around each call, once with `core.splitIndex` on. *Breaks
  when:* a call runs without what § 2.3 gives it.
- **INV-3** — A restore writes no file when a chosen file changed after the plan,
  or between step 1 and step 6. One deleted between those steps is written all the
  same: nothing is overwritten. *Test:* `tests/features/turn_snapshot`, once with
  a change after `plan` and once through a test hook before step 6. *Breaks when:*
  the write-back overwrites without comparing.
- **INV-4** — An ignored file or link, or a folder holding one, in the way of a
  returning file stops the restore and is left as it was, also when it appears between
  step 1 and step 6. *Test:*
  `tests/features/turn_snapshot`. *Breaks when:* step 3 of § 2.5 is left out: git
  overwrites it and reports success.
- **INV-5** — After any restore, one that git stopped halfway included, restoring from its
  `undone` returns the chosen paths to exactly what they were before it, § 9 aside.
  *Test:* `tests/features/turn_snapshot`, also with a file over 20 MiB written before git
  stopped, and with an object of a file's present version deleted from the project: that
  restore refuses. *Breaks when:* the undone commit is made after the write or leaves out
  untracked files, its ref is dropped after a write, or step 2 of § 2.5 checks the
  snapshot's side only.
- **INV-6** — `restore` does not touch paths that were not chosen.
  *Test:* `tests/features/turn_snapshot`, which compares their inode and
  modification time. *Breaks when:* the whole snapshot tree is checked out.
- **INV-7** — A skipped file is never offered and never written, also when an older
  copy of it is in the index. *Test:* `tests/features/turn_snapshot`: a 1 KiB file is
  snapshotted, grows past the limit, is snapshotted again and deleted. *Breaks
  when:* `skipped` is not recorded, so its old content is restored as if it were new.
- **INV-8** — The hook prints nothing and exits 0 with no `ants-mcpd`, an old one
  without the option, a full disk, a held lock and a broken repository.
  *Test:* `tests/features/hook_pack`, with a program that prints and fails, and
  `tests/features/turn_undo_dialog`, which runs the real one on a store it cannot write. *Breaks when:* an error reaches stdout or the
  exit code.
- **INV-9** — No program named by the repository's own config runs during any
  operation. *Test:* `tests/features/git_config_safety`, extended with this verb.
  *Breaks when:* git is started other than through `HostExec::start`.
- **INV-10** — A step with no snapshot of its own offers no undo. *Test:*
  `tests/features/turn_snapshot`, with the middle of three snapshots missing.
  *Breaks when:* the nearest earlier snapshot is used, which would undo more than asked.
- **INV-11** — After more than 200 snapshots, or 7 days, the store holds no ref over
  the limit, and after the daily prune no object that neither a ref nor its index names.
  *Test:* `tests/features/turn_snapshot` with a supplied clock. *Breaks when:* refs
  are dropped but objects never are.
- **INV-12** — Under a umask of 022, `turns/` and each project's folder in it are 0700.
  *Test:* `tests/features/turn_snapshot`. *Breaks when:* they are created under the
  caller's umask.
- **INV-13** — Nothing that was there before the step is offered for removal: a file
  the step took out of `.gitignore`, the files of a nested repository whose `.git` it
  deleted, and those of a folder it made readable. *Test:*
  `tests/features/turn_snapshot`. *Breaks when:* one of them is left out of `skipped`,
  or a folder in `skipped` is compared as a plain path.
- **INV-14** — A snapshot holds what is on disk for a file marked assume-unchanged or
  skip-worktree, and for one changed without a change of size in the second the
  project's index was written. *Test:* `tests/features/turn_snapshot`. *Breaks when:*
  the index is copied with its marks, or with a new modification time.

## 4. Failure modes

| What fails | What happens |
|---|---|
| The budget runs out, or another snapshot holds the lock | No snapshot for that step; the window says none was kept. The prompt goes on. |
| The project ran `git gc --prune=now` after an amended commit | An object may be gone. A restore that needs it refuses at § 2.5 step 2 and changes nothing. |
| The disk is full during a restore | Git reports it. Some files may already be written; the undone commit exists, and the window offers Put It Back, which covers a half-written file too. One over 20 MiB is "too big" until it is deleted. |
| Ants or the machine stops during a restore | The same, on reopening. A file over 20 MiB that was already written is "too big" until it is deleted. |
| Another session works in the same folder | Its files are listed unticked, bar those it deleted (§ 2.6). A file both changed goes back whole; the box shows it before anything is written. |
| An older `ants-mcpd` gets `--snapshot-turn` | It does not know the option, reads the payload as a request, and ends with its input. No snapshot. |

## 5. Tests

`tests/features/turn_snapshot/` (labels `features;fast`) covers INV-1 to INV-7 and
INV-10 to INV-14 on throwaway repositories with real git.
`tests/features/turn_undo_dialog/` covers § 2.6: default ticks, the question, the
reasons for greyed rows, the choice of chat, Put It Back after reopening, and the switch. INV-8 and INV-9
extend the suites they name. Each test is seen to fail with its *Breaks when* planted.

## 6. Alternatives considered

- **`git stash create` under a private ref** (the roadmap's idea): loses untracked
  files, and its refs live in the project's `.git` (§ 2.2).
- **Taking it in the terminal when the prompt event arrives**: the event is not
  waited for, so Claude's first command could run first. The hook is waited for.
- **Copying files that a command is about to change**: no one can tell from a shell
  command which files it will touch.
- **An MCP verb**: Claude would pay for its description in every session, and could
  undo the user's work itself.
- **Writing files back ourselves**: git already handles links, modes, folders and
  the last-moment check, and does it before the first write.

## 7. Reload

The hook is a script Claude Code reads for each prompt, installed by the hook-pack
installer. It starts a fresh `ants-mcpd` each time, so a rebuilt one is used at
the next prompt, and so is a changed switch. The snapshot code runs in that
process, apart from the terminal, so a stuck one ends at its budget. The window is
terminal code, so a new build of it needs a relaunch: it shares the tab's session
and its steps. The switch is the stop and start control.

## 8. RAM / build cost

No state is held between calls. The window holds one plan's rows, capped at 5,000
with a line saying how many more there are; the capped rest is not restored. Disk
is bounded by § 2.7. `src/turnsnapshot.cpp` and `src/turnstore.cpp` join `ants_mcpcore_lib`, where
`src/gitwrap.cpp` is, and the dialog joins `ants_dialogs_lib`. No new dependency.

## 9. Out of scope

- Undoing commits or moving branches: permanent. A restore changes files only.
- Ignored files: permanent. Build output would swamp the store.
- Line endings, `ident` and `working-tree-encoding`: a changed file comes back as
  `git checkout` would write it, so a file whose endings already disagreed with
  `.gitattributes` gets the declared ones. Permanent, and the same as `git stash`.
- A change of permission bits alone, other than the executable one: permanent. The two
  trees are equal, so no row shows it.

## 10. Cross-doc impact

`CHANGELOG.md`, `assets/whats-new.md`, `docs/subsystems.md`,
`docs/standards/mcp-config-keys.md` (the switch), `docs/specs/ANTS-1252-token-saving-hook-pack.md`
(its list of hooks, and the exceptions of its INV-9),
`docs/specs/ANTS-5506-mcpd-call.md` if it lists the program's options.

## 11. Cold-eyes loop log

Rows live in `../reviews/ANTS-5171-undo-claude-step-loop-log.md`.
