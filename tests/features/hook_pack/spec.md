# hook_pack — ANTS-1252 conformance

Source spec: [docs/specs/ANTS-1252-token-saving-hook-pack.md](../../../docs/specs/ANTS-1252-token-saving-hook-pack.md).

Shell-driven harness (no C++ link, no QProcess wrapper) following the
`tests/audit_self_test.sh` pattern. Exits 0 when every assertion
passes, non-zero (with FAIL lines on stderr) otherwise.

## What this test asserts

1. **INV-1 (no-op exit 0).** Every script in `hooks/ants-*.sh`
   exits 0 when fed `printf '{}\n'` on stdin from inside the project
   root.
2. **INV-3 (preamble cap).** `ants-session-preamble.sh` stdout
   ≤ 500 bytes against `{}` stdin.
3. **INV-4 (bash-veto reason cap).** Bash veto's `reason` field
   ≤ 200 bytes for each pattern that triggers a block. The ROADMAP
   reason ends by saying nothing in the command ran (ANTS-5235).
4. **INV-7 (jq-only payload parse).** `ants-bash-veto.sh` and
   `ants-read-roadmap-veto.sh` source contain `jq -r` and do NOT
   contain raw-regex against the JSON input (no `grep -P` / `sed`
   over the unparsed payload).
5. **ANTS-8009 (no resume line).** The preamble prints no `[ants:resume]`
   line, even with a snapshot file planted for the session.
6. **INV-12 (no leakable bypass token).** For each pattern that
   fires a block, the emitted JSON's
   `.hookSpecificOutput.permissionDecisionReason` MUST
   NOT contain the literal `# ants-bypass` token. The token DOES
   appear in `ants-bash-veto.sh` source (inside the `case` glob
   that *enables* the bypass) — INV-12's concern is leakage into
   the model's input, i.e. the reason string. The override
   mechanism is documented in `hooks/README.md` only. The
   soft-warn tips do not name it either (ANTS-7894).
7. **Bash-veto block hits.** One positive case that MUST produce a
   PreToolUse `permissionDecision:"deny"` envelope with no top-level
   `decision` (ANTS-6651): `cat ROADMAP.md | grep`. A full
   read of `ROADMAP.md` gets the same envelope from the read veto.
   One negative: `ls -la` produces no envelope (empty stdout). (ANTS-2141
   moved `grep -r … src/` out of the block class into the soft-warn class —
   see the ANTS-2141 section below.)
8. **Bash-veto bypass.** A trailing `# ants-bypass` on the proposed
   command suppresses the veto (empty stdout).
9. **Read-roadmap veto.** Block fires for full-file reads of the
   project's `ROADMAP.md`; suppressed when `offset` or `limit` is
   present, and for unrelated file paths.
10. **INV-9 silence outside project.** Each hook, run from a
    directory with NO `.ants-project` ancestor, exits 0 with empty
    stdout.
11. **INV-2 sessionId regex.** `_common.sh::ants_validate_session_id`
    accepts `abc123_-`, rejects `../foo`, `a/b`, the empty string,
    a 65-char overflow, and `../../x` + newline + `ok` (ANTS-7251). The
    inbox notice given that id writes no file outside its state folder.
12. **install-hooks.sh round-trip (also covers INV-5).** `--dry-run`
    against a tmp target produces JSON the post-install validator
    parses; live install + uninstall round-trips back to removing
    the sentinel key; a re-run on top of an existing install is
    idempotent (INV-1). Every `hooks/ants-*.sh` the installer copies
    is a hook its dry run registers, so none is copied and never run
    (ANTS-6973).
13. **INV-5 (symlink abort).** `tools/install-hooks.sh` against a
    target that `lstat`s as a symlink exits non-zero with a
    descriptive message — verified inside the install-hooks
    round-trip block.
14. **INV-13 (the user's hooks survive install and uninstall).**
    Installing into a settings.json that already has groups under an
    event the pack uses keeps those groups and adds the pack's. An
    uninstall removes the pack's own hook entries only — a user hook
    sharing a group with one survives — and deletes only the scripts
    the pack ships, never another `ants-*.sh` in the hooks dir. It
    matches a hook by its full path, so a user's same-named script in
    another folder survives (ANTS-6974).
15. **INV-15 (hooks dir escaped).** A `--hooks-dir` holding `"`, `\`, `'`
    or a space installs, and each command read by a shell is that one path
    (ANTS-6974, ANTS-7113). An install replaces the pack's unquoted entry,
    naming it where the user had edited it, and
    an uninstall removes the quoted ones. Every hook script is executable.
    `claudesetup.cpp`'s install writes the same commands
    (`HookPackInstall.Ants7113SpaceInHomeIsQuoted`).

16. **ANTS-6094 (registrations).** A re-run over an install whose pack
    registrations differ from `hook_entries` (one missing, a matcher changed)
    writes them again, naming each one it replaced. A user's own hook does
    not force a re-install.
17. **ANTS-6098 (backup first).** When the backup copy fails, uninstall exits
    non-zero and leaves settings.json as it was.

## ANTS-2141 — grep/find soft-warn (appended; existing 1-13 unchanged)

Source spec: [docs/specs/ANTS-2141-soft-warn-grep-find-over.md](../../../docs/specs/ANTS-2141-soft-warn-grep-find-over.md).
These run only when `jq` is present (skipped with a `[skip]` line otherwise).

- **Warn class (INV-1/3/5/12).** `grep -rn … src/`, pathless `grep -rn`, `rg`,
  `git grep`, and `find src -name x | xargs grep foo` each emit a
  PreToolUse `additionalContext` envelope with **no** `permissionDecision` and
  **no** top-level `decision`; the field is ≤ 400 B (measured 237 B).
- **No-warn class (INV-4/5).** Empty stdout for: piped grep
  (`cmake … | grep`), single-file `grep foo file.txt`, exempt `/var/log` /
  `app.log` / `--help` / `# ants-bypass`, and non-eligible `find build -name x`
  / `find . -name x -delete`, and a name-only listing `find src -name x` or
  `find src tests -name '*.py' | sort` (ANTS-5520), and
  `grep -rn x src/ | head` (ANTS-7907).
- **Predicate (INV-6).** `_common.sh::ants_is_source_search` is sourced and
  table-tested in-process (it `return`s, never `exit`s).
- **Regression (ANTS-6651).** `grep -nr` and `grep -irn` over `src/` warn, and
  `grep -n` over one file does not. A project path containing `/proc` or `/sys`
  (`src/processgroup.h`, `src/sysinfo.cpp`) is not exempt for either
  predicate; `/proc` and `"/usr/…"` as paths still are.
- **Once per session (INV-7).** With a fixed `ANTS_GREP_NUDGE_KEY`: first fire
  warns, a second is suppressed (empty), and one after the stamp is backdated a
  day is still suppressed.
- **Counter (INV-8).** Every eligible match appends one `count.jsonl` line
  (incl. `warned:false` for the suppressed fire); seeding 600 lines then firing
  truncates to exactly 251. Forty records racing a trim of 500 rows are all
  kept, the file stays valid JSON lines, and no temp file is left; the test
  runs five rounds (ANTS-7896).
- **Fail-open (INV-9).** With the cache path forced unwritable (a regular file
  where the dir should be), the hook still emits the warn and exits 0.
- **Outside project (INV-11).** Run from a non-ants dir, no `count.jsonl` /
  stamp is created.
- **Row fields (INV-13, ANTS-5776).** A search row and a read row each carry
  `kind`, `bypassed:false` and a numeric `ppid`.
- **Bypass tally (INV-14, ANTS-5776).** `grep -rn foo src/ # ants-bypass`
  prints nothing and appends one `bypassed:true` row; `ls src # ants-bypass`
  appends none.

## ANTS-2023 — cat/head/tail/bat read-dump soft-warn (appended; 1-13 + ANTS-2141 unchanged)

Source spec: [docs/specs/ANTS-2023-soft-warn-cat-head-tail.md](../../../docs/specs/ANTS-2023-soft-warn-cat-head-tail.md).
These run only when `jq` is present (skipped with a `[skip]` line otherwise).

- **Warn class (INV-1/3).** `cat src/…`, `cat include/…`, `head -50 …cpp`,
  `tail -100 tests/…cpp`, and `bat src/…lua` each emit a PreToolUse
  `additionalContext` envelope with **no** `permissionDecision` and **no**
  top-level `decision`; the field is ≤ 400 B (measured 225 B).
- **No-warn class (INV-4).** Empty stdout for EXEMPT (`build-fast/…`, `/etc/…`,
  `.log`-suffix, `--help`, `# ants-bypass`) and non-eligible (markdown
  `README.md`, `notes.txt`, redirect `> bar`, heredoc `<< EOF`, piped
  `… | grep`, separated option-arg `head -n 50 …` — blind spot d).
- **Predicate + disjointness (INV-5).** `_common.sh::ants_is_source_read` is
  sourced and table-tested in-process (it `return`s, never `exit`s); a
  cross-check asserts no command is classified by **both**
  `ants_is_source_read` and `ants_is_source_search`.
- **Separate stamps (INV-6).** A `grep` warn does not silence a `cat src/…`
  warn; a second read is silent. `count.jsonl` holds exactly 3 lines (one
  `warned:false`), proving the read branch records on both paths.

### Not covered (deliberately)

- **INV-6** (sentinel-key fence) — partially exercised by the
  install + uninstall round-trip in assertion 12 (the sentinel key
  is set on install, removed on uninstall). A dedicated assert that
  rejects text-fence comments is omitted as the install path never
  emits comments.
- **INV-8** (jq-validate-before-rename) — would need a fixture that
  forces tmpfile corruption before rename; defer to manual smoke
  test until a regression motivates it.

## ANTS-2169 Part 2 — git veto routes a diff to the verb that can answer it

Four assertions, appended; everything above is unchanged.

| # | Asserts |
|---|---------|
| G1 | A `--stat` diff runs, and its tip names `git_state op:"diff"` (ANTS-7229; it blocked before). |
| G2 | That tip does NOT name `get_git_status`. |
| G3 | Withdrawn by ANTS-7229: the diff has no block reason to size. |
| G4 | `git status` runs, and its tip routes to `git_state` without naming `get_git_status`, which ANTS-5485 retires. |

G2 is the one with teeth. G1 alone passes if a future edit adds
`git_state` to the old shared string while leaving the wrong verb in
front of it, which is the shape the original defect had: the resolution
note for ANTS-2169 Part 2 correctly identified `git_state op:diff` and
the message still sent people to `get_git_status`. Naming the right verb
somewhere is not the same as routing to it.

G4 exists because the fix SPLIT one case branch into two, and a plain
`git status` must still name a verb that answers it — a regression
the diff-side assertions cannot see.

**Run red before trusting these.** Verified 2026-08-19 against the
pre-fix hook: G1 and G2 failed with the wrong reason quoted, while G4
passed on both versions — which is what proves the red run was measuring
the routing rather than a broken harness.

**Would break this:** asserting only that the diff gets a message (a
wrong verb gives one too); matching the message on `diff` rather than
on the verb name (the wrong string contains the word); dropping G4 after
the split looks settled.

## ANTS-6672 — git status and log are vetoed at any command position

The status/log veto tests each pipeline or compound segment, as the diff veto
does (ANTS-4517). `cd src && git status`, `true; git log --oneline -5` and
`make || git status --short` each block; `echo "then run git status"` is text
and passes. Red on the pre-fix hook: the three later-stage commands passed.

## ANTS-7069 — a quoted separator starts no segment

The segment scan splits only outside quotes, and a new line inside quotes is
text too. `git commit -m "x; git status ok"`, a single-quoted `&&` before
`git diff --stat`, and a quoted message whose second line starts
`git log --oneline` each get no tip. Red on the pre-fix hook: all three did.

## ANTS-6310 — the know-how store is announced

`ants-know-how-notice.sh` runs on SessionStart. With the store file present it
prints exactly its one `[ants:know-how]` line, under `XDG_DATA_HOME` set and
unset, and nothing with the file absent, in a directory with no
`.ants-project`. `install-hooks.sh` registers it, and uninstall removes it. Its
source names neither `ants-mcpd` nor `sqlite3`.

## ANTS-5171 — a copy of the files before each prompt

`ants-turn-snapshot.sh` runs on UserPromptSubmit. It hands its payload to
`ants-mcpd --snapshot-turn`, prints nothing and exits 0, also when the program is
missing or fails with output. `install-hooks.sh` registers it once, with a time
limit of 10 seconds.

## ANTS-7309 — a retired hook leaves on install and uninstall

`ants-drift-check.sh` and `ants-precompact-snapshot.sh` left the pack. From an
install that still has one's script and an entry for it (`Stop`,
`PreCompact`), beside a user's own hook on that event,
`tools/install-hooks.sh` and `--uninstall` each delete the script and the
entry and keep the user's hook.

## ANTS-6519 — grep-nudge stamps are pruned

Each tip stamp write deletes `*.stamp` files in the grep-nudge folder
last modified over seven days ago. The test plants a 10-day-old stamp and a
fresh one; after one warned grep the old one is gone and the others remain.

## ANTS-5553 — unread session_message mail is announced

`ants-inbox-notice.sh` runs on SessionStart and UserPromptSubmit. A stub
`ants-mcpd` (via `ANTS_MCPD`) stands in for the server.

- With an unread count of 2 it prints one line beginning
  `[ants:inbox] 2 unread messages from other sessions`; with 1, the
  singular `1 unread message from`. The line names the `caller_cwd` to
  pass, which `session_message` requires (ANTS-7856).
- It prints nothing with a count of 0, on a refusal, when `ants-mcpd`
  fails, or when no `ants-mcpd` is found — and exits 0 each time.
- It asks about the `cwd` from the hook payload, and from a subdirectory
  of a git repository it asks about the repository root, because the
  store refuses a subdirectory.
- `install-hooks.sh` registers it on SessionStart, UserPromptSubmit and
  PostToolUse.

## ANTS-5619 — the notice reaches the user, and mid-session mail

When the payload names its event, the hook answers in JSON instead of the
plain line: `systemMessage` (shown to the user) beginning
`[ants:inbox] 2 unread messages`, and `hookSpecificOutput` with that
`hookEventName` and an `additionalContext` telling Claude to read the
inbox (`op:"inbox"`, with the `caller_cwd` to pass) before other work.

On PostToolUse it keeps the count it last announced per `session_id`
(under `$XDG_RUNTIME_DIR/ants-inbox/`). It speaks only when the count has
risen past that, once, saying new mail arrived. It calls `ants-mcpd` at
most once per `ANTS_INBOX_INTERVAL` seconds (default 30), and calls
nothing inside that window. With no `session_id` it stays silent.
A subagent's PostToolUse (its payload carries `agent_id`) says nothing and
records nothing, so the main session is still told; a main session started
with `--agent` carries only `agent_type` and is told (ANTS-7895).
The request to `ants-mcpd` is valid JSON for a path holding a tab, and ten
PostToolUse calls at once give one notice: one checks at a time and the
others skip. The second test runs five rounds (ANTS-7897).
At SessionStart it deletes state files idle over a week and keeps a recent
session's (ANTS-7898).
Inside that window a PostToolUse call starts at most one `jq`, and none of
`cat`, `dirname`, `stat`, `date`, `touch`, `mkdir` or `git`; PATH
shims count each start (ANTS-7324).

## ANTS-7899 — repository text in the preamble is a quoted string

In a fixture project whose last commit subject holds `"` followed by a fake
`[ants:*]` field, the preamble prints `last=` as a JSON string that decodes
to that text exactly. A `.ants-tests-summary` file in the same fixture prints
no `[ants:tests]` line (ANTS-7309).

ANTS-6156: the `session_id` passes `ants_validate_session_id` (INV-2), the
same check the other hooks use. An id with an underscore is announced and
keeps its state file; a 65-character id is treated as no id.

## ANTS-7380 — the vetoes start one jq

With PATH shims logging each start, the bash veto on `make -j4` run from
a project subfolder starts one `jq` and nothing else, and the read veto
on a Read of `/etc/hosts` does the same.

## ANTS-8009 — each tip shows once per session

For each of the four tips (raw source search, source read-dump, `git diff
--stat`, `git status`): shown once for a `session_id`, silent on repeat and a
day later, shown again for another. In one session all four show. After the
diff tip, a command with both git forms gives the status tip. With no
`session_id` the key is the parent process. A `session_id` that fails the
validator names no file.

## ANTS-8082 — the preamble and the mail check under odd states

With a long branch name, a long subject and stale hooks, the preamble still
prints the `tools/install-hooks.sh` remedy. A branch with no upstream reads
`upstream=none`, never `ahead=0`. A last-check time ahead of the clock does
not silence the mid-session mail check. In the bash veto, `<<` inside
`(( ))` opens no heredoc (case V43).

## ANTS-7224 — the `.env` guard

`ants-env-guard.sh`, run from folders holding no `.ants-project`. What it
refuses and allows: `hooks/README.md`. Each refused command is paired with an
allowed one of the same shape, since refusals alone pass against a hook that
refuses everything.

- **Printing.** Refused by name, with no such file present. Allowed: names or
  counts only, writes, `source`, a search for the text `.env`, quoted text and
  heredoc bodies, and `# ants-bypass`.
- **Read and Grep tools.** Refused by path or glob; Grep only in `content` mode.
- **git.** Fixture repositories hold an untracked, an ignored, a tracked, a
  changed, a staged, a deleted and a filtered `.env`, and one has no commit yet.
  The guard follows `cd`, `git -C`, a subshell's end and the payload's `cwd`,
  and runs no filter or file
  monitor the repository names.
- **Reason.** It names `cut -d= -f1`, never the override, and shows a file name
  by plain characters only.
- **Cost.** A command naming neither `.env` nor a staging command starts no
  `jq`. A 450 KB command is judged inside five seconds.

## Why shell, not C++

The hooks are bash scripts; the install path is bash + jq; no
production code links them. A C++ harness would only proxy back to
`bash <hook>` anyway. Shell is the natural surface — same call as
the real Claude Code hook runtime.

## Project-root caveat

INV-9 cases run inside a `(cd "$outside" && …)` subshell so the
parent harness shell stays in `$REPO_ROOT` throughout — there is no
explicit cd-back step, the subshell pattern is what protects later
assertions. The outside fixture is `mktemp -d -t
ants-hook-pack-out.XXXXXX`; the install-hooks round-trip uses a
separate `ants-hook-install.XXXXXX` template. Either prefix means
a stale fixture from a crashed run is isolated from the next.

## CFG-0656 (b) and CFG-0706 — whose roadmap the bash veto routes

Taken over from claude-config's `bash-veto-roadmap-target` test on
2026-10-16. Run from a fixture project carrying `.ants-project`.

| # | Asserts |
|---|---------|
| V1–V6 | A grep or cat of this project's own `ROADMAP.md` blocks, by bare, `./` and absolute path, piped, and after a newline. |
| V7–V10 | A grep of other projects' roadmaps (`*/ROADMAP.md`, a case glob, `../Other/`, an absolute glob) does not block. |
| V11 | `grep -v ROADMAP.md` (ANTS-2169's exclusion) does not block. |
| V11c–V11f | Inverting on another pattern reads the file, so `grep -v TODO ROADMAP.md` blocks, as does the piped form (ANTS-6096). |
| V30–V37 | A quoted phrase is one word, so a pattern naming the file inside one does not block; `cat`'s flags are not read as grep's; a `cat` feeds only the greps of its own pipeline, across `2>&1` and a line ending in a pipe (ANTS-6096). |
| V12–V17 | Naming the file without reading it (`stat`, `ls -l`, `git add`) and a path-scoped `git diff` do not block. |
| V18 | `git diff --stat -- a.sh` runs, with a tip (ANTS-7229). |
| V19 | `git diff --stat` written as text (an echo) does not stop a grep of `ROADMAP.md` in the same command from blocking (ANTS-6635). |
| V20 | `git add -- a.sh && git diff --stat` runs, add half included (ANTS-7229). |
| V21 | `git status --short` beside a grep of `ROADMAP.md` still blocks: the roadmap read wins (ANTS-7229). |
| V22–V25 | Only a command that starts with `grep`, or a `cat` of the file followed by one, reads it: `git log --grep`, a grep elsewhere in the line and a quoted commit message do not block, and another program's `-v` does not lift a real read (ANTS-7894). |
| V26–V29 | A heredoc's body is text: a grep line inside one does not block, whatever the delimiter's quoting or `<<-`, and a grep after the closing line, tab-stripped for `<<-`, still blocks (ANTS-7302). |

| V38–V42 | After a `cd` out of the project a relative `ROADMAP.md` is another file and does not block; the project's absolute path, a `cd` back into it and a `cd` into a subfolder still block (ANTS-8071). |

Every allow is paired with a block: allows alone pass against a hook
that blocks nothing.

## ANTS-8071 — search test and mail notice

- A command that is not a search is not run through the bounded-output test,
  which takes seconds on a long heredoc.
- The notice also speaks when a newer message has arrived at an unchanged
  count.
- Without `jq`, a PostToolUse call asks `ants-mcpd` nothing.

## Skip behaviour

If `jq` is not on PATH, the harness skips: INV-4 + bash-veto
behavioural cases, INV-12, read-roadmap-veto behavioural cases, and
the install-hooks round-trip. INV-1, INV-3, INV-7 (source-grep),
INV-9, INV-10, and INV-2 still run. Every skip is announced with a
`[skip]` line — never silent. CI runners without jq fail the
assertion only if jq's absence would mask a real bug (none
currently).
