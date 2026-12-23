<!-- ants-spec-format: 1 -->
# ANTS-4909 — Open a worker's tab from the orchestrator

**Status:** accepted (2026-12-23); cold-eyes loops 1 and 2 folded.
**Kind:** implement.
**Source:** ROADMAP ANTS-4909 (user-request-2026-09-06, ADR-0005 D3).
**Pairs with:** ANTS-4908 (the queue a worker claims from).

Layman: The coordinating Claude session can open a new terminal tab with a
second Claude session in it, working on its own copy of the code.

## 1. Goal

An orchestrator session can start one worker for one queued task, in that
task's git worktree, without touching the tab the user is typing in.

## 2. Problem

`RemoteControl::cmdLaunch()` already opens a tab in a folder and types a command
into it, but only over the remote-control socket, which is off by default. As an
MCP verb it would be unsafe in three ways:

1. **It runs any command.** An MCP client is a Claude session under the user's
   permission rules, and a tab opened by the terminal is under none. A general
   `launch` would let a session run what its own rules refuse.
2. **It refuses a worktree.** `newTabCwdRefusal()` accepts only folders inside
   the focused project, and its opt-out accepts any folder at all.
3. **It takes the keyboard.** `MainWindow::openShellTab()` switches to the new
   tab, so what the user is typing lands in the worker's shell.

## 3. Scope decisions (agreed with the user)

None new. ADR-0005 D3 settles a fresh session per task, the worktree rule and
the control-character filter. The rest follows from § 2.

## 4. Surface

### 4.1 The verb

`colony_spawn`, a new MCP verb with `CallerCwdContract::Required`.

| Argument | Required | Meaning |
|---|---|---|
| `caller_cwd` | yes | The orchestrator's folder: the project's main checkout |
| `id` | yes | The task, `queued` in the ANTS-4908 queue |
| `cwd` | yes | The root of the task's git worktree, already created |
| `prompt` | yes | What the worker is told, on one line |

It opens a tab in `cwd` whose shell receives one line:

```sh
claude 'Colony task ANTS-1234: <prompt>'
```

The reply is `{ok, id, cwd, index}`. `cwd` is canonical, as the queue stores
`owner`. `index` is the tab's place in the window that answered, and it changes
as tabs move or close, so `cwd` is what names the worker later. The verb does not
claim the task: the worker does, from its worktree. A worker that never starts
therefore leaves the task `queued`.

### 4.2 What reaches the shell

`claude` is fixed. No argument names a program, a flag or a permission mode, so
a worker starts under the user's own settings.

The prompt is one shell word: `singleQuote()` (`src/shellutils.h`) over
`Colony task <id>: <prompt>`. The fixed opening keeps the prompt from being read
as a flag, a subcommand or a slash command. `<id>` is the id as the store holds
it, not as the caller typed it.

That quoting holds only in the shells `ClaudeSessionRequests::refusalCode()`
(`src/claudesessionrequest.cpp`) lists. The list moves to `src/shellutils.h`, so
both read one. Any other tab shell is refused `unsupported_shell`.

The text may hold printable ASCII only, and no backslash. Anything else is
refused `bad_args`:

- A control character edits the line instead of joining it: a line break ends it,
  and DEL erases what was typed before it.
- A byte over 0x7F is an editing key to a shell in a C locale.
- `fish` reads a backslash as an escape inside single quotes, so one can end the
  word and run the rest as commands. The rule holds under every shell, because a
  `bash` or `zsh` startup file may hand over to `fish`.

The rule covers the whole text, the stored id included. An empty `prompt` is
`bad_args` too, and so is a typed line longer than `kLineMaxBytes` (4000). The
line is typed before the shell is ready to read it, and a terminal in that state
keeps only 4095 bytes of a line.
The cap is on the line because each `'` in the prompt is typed as four bytes.
Longer instructions go in a file the prompt names.

### 4.3 Which folder is accepted

`cwd` is made canonical, then accepted when it is the root of a linked worktree
whose `GitRepo::linkedMainCheckout()` is the caller's own main checkout.
Everything else is `not_a_worktree`: a plain folder, another project's worktree,
the main checkout, a folder inside the worktree. A `cwd` with a control character
or a backslash is `bad_cwd`, as on `launch`.

The caller's main checkout is the one holding
`ProjectSettings::repoRootOf(caller_cwd)`, so an outer folder that declares a
`repo_root` can spawn too.

A caller that is itself in a linked worktree is a worker, and is refused
`worktree_write`. So a worker cannot start more workers.

### 4.4 How many

The config key `colony_max_workers` (integer, default 2, 0 to 16) caps the
worktree tabs open at once for one project. At the cap the verb refuses
`worker_limit`, and 0 turns the verb off. The key is read on each call.

The count is the linked worktrees of the caller's main checkout that hold a
shell, at the root or below it, a repository inside it included. Every pane of
every tab in every window is read. A tab restored at start-up has no shell until it is first shown, so its saved
folder is read instead. A new shell starts in the terminal's own folder and
moves to its own a moment later, so a tab this verb opened counts by `cwd` until
its line is typed. No list of workers is kept, so the count survives a restart of
the terminal. A worktree tab the user opened counts too: it uses the same
machine. Two terminals running at once each count their own tabs.

When `cwd` already holds such a shell, the verb refuses `worktree_busy`. Two
workers in one worktree would be one owner to the queue. This is decided before
the cap, except that a cap of 0 always answers `worker_limit`.

### 4.5 The tab

`MainWindow::openShellTab()` and `newTabForRemote()` gain a `background`
argument, default false. A background tab is added and its shell started, but the
current tab, the keyboard focus and `ClaudeIntegration`'s current shell stay as
they are. Every existing caller is unchanged.

### 4.6 Refusals

| Code | When |
|---|---|
| `worktree_write` | The caller is in a linked worktree |
| `not_a_worktree` | `cwd` is not the root of a linked worktree of the caller's main checkout |
| `bad_cwd` | `cwd` holds a control character or a backslash |
| `worktree_busy` (new) | A shell already sits in `cwd` (§ 4.4) |
| `unsupported_shell` (new) | The tab shell is not one § 4.2 accepts |
| `worker_limit` (new) | The cap is reached, or is 0. Carries `limit` and `open` |
| `not_queued` | The task has no record, or is not `queued` |
| `item_closed` | The item is shipped or dropped |
| `bullet_not_found`, `project_not_registered`, `store_failed` | As on `colony` |
| `shell_failed` | The tab opened and its shell did not start. Carries `index` |
| `no_terminal`, `terminal_timeout` | From `ants-mcpd`: it reached no terminal, or got no reply in time. After a timeout the tab may be open |
| `bad_args`, `missing_field` | As every verb |

Every refusal but `shell_failed` opens nothing.

### 4.7 Where the code goes

The verb opens a tab, so it is terminal-scoped: registered in
`src/mainwindow_mcp.cpp` and named in `mcp::terminalScopedVerbNames()`, which
gives `ants-mcpd` its forwarder. It is registered as a lambda, which runs on the
terminal's own thread, where a tab may be opened. `rcDelegate` would run it on
the dispatch worker (`mcp-tools.md` step 2a).

`src/colonyspawn.{h,cpp}` holds every decision as one function over plain
values, in `ants_roadmapstore_lib` beside `colonyqueue`:

```cpp
namespace ColonySpawn {
struct Request { QString id, cwd, prompt; };
struct Facts {
    QString mainRoot;      // the caller's main checkout, canonical
    QStringList shellCwds; // every folder § 4.4 reads
    QString shell;         // the tab shell, from Pty::resolveShell()
    int maxWorkers = 0;
};
struct Plan {
    QJsonObject refusal;   // empty when the tab may be opened
    QString id, cwd, command;
};
Plan plan(RoadmapStore &store, qint64 projectId, const Request &request, const Facts &facts);
}
```

`RemoteControl::cmdColonySpawn()` in `src/remotecontrol_terminal.cpp` resolves
the caller, gathers the facts from every `MainWindow`, calls `plan()` and opens
the tab. Resolving a caller to its project and role is the code
`RemoteControl::cmdColony()` already has, moved to one shared function.

## 5. Invariants

- **INV-1** — A tab opens only in the root of a linked worktree of the caller's
  own main checkout. *Test:* `tests/features/colony_spawn`: the worktree root is
  accepted; the main checkout, a folder inside the worktree, another project's
  worktree and a folder whose `.git` file only claims to be one are refused.
  *Breaks when:* the check is "outside the project is allowed".
- **INV-2** — The line typed is `claude` and one quoted word that begins with
  `Colony task`. *Test:* `tests/features/colony_spawn`: prompts holding a quote,
  `$(…)`, a backtick, `;`, a leading `--dangerously-skip-permissions` and the
  bare word `update` are each run through `sh -c` with a stand-in `claude` that
  prints its arguments; it prints one argument, the whole text. A backslash is
  refused under `bash` and `fish`, and `tcsh` is refused outright.
  *Breaks when:* the prompt is typed unquoted, or alone.
- **INV-3** — A prompt that is empty, over the cap or not plain printable ASCII
  is refused, not cleaned. *Test:* `tests/features/colony_spawn`, with a line
  break, a DEL, an accented letter, a stored id holding a DEL, and a short prompt
  of quotes whose line passes the cap.
  *Breaks when:* a line break splits the command in two.
- **INV-4** — In one running terminal, no more than `colony_max_workers` worktree
  tabs of one project are open through this verb, never two in one worktree, and
  0 opens none. *Test:* `tests/features/colony_spawn`, with the tab folders passed
  in; another project's tabs do not count, and a busy worktree at the cap answers
  `worktree_busy`. `tests/features/colony_spawn_tab`: the folders gathered
  include a second window's and a restored tab's, and a second spawn straight
  after the first is refused. *Breaks when:* the count is of claimed tasks, which
  a worker that has not claimed yet is missing from.
- **INV-5** — A worker cannot spawn, and only a `queued` task is spawned for.
  *Test:* `tests/features/colony_spawn` for the task, and
  `tests/features/colony_spawn_tab` for the caller. *Breaks when:* a claimed or
  reported task gets a second worker.
- **INV-6** — Opening a worker's tab changes neither the current tab nor the
  keyboard focus. *Test:* `tests/features/colony_spawn_tab`, on an offscreen
  `MainWindow`. *Breaks when:* the background path calls `setCurrentIndex()` or
  `setFocus()`.

## 6. Failure modes

- **`claude` is not on the shell's path.** The shell prints its own error in the
  worker's tab and the task stays `queued`.
- **The worker never claims.** The task stays `queued`; the tab shows why. The
  orchestrator sees no `claimed` row in `colony op:"list"`.
- **Two spawns at once for one worktree.** They run one after the other on the
  terminal's own thread, so the second finds the tab and answers
  `worktree_busy`.
- **Two spawns for one task, in two worktrees.** Both open: the verb does not
  match `id` to `cwd`, which is the orchestrator's choice. The later `claim` of
  that id answers `claim_held`.
- **The worktree is removed as the tab opens.** The shell starts in the home
  folder and `claude` with it. The worker's first `claim` there answers
  `not_a_worktree` or `project_not_registered`, and it stops.
- **The shell is slow to start.** The line waits in the terminal's input buffer,
  which is why § 4.2 caps it.
- **The worktree's folder is not trusted yet.** Claude Code may ask before it
  starts. The tab waits, as any tab waiting for input does.

## 7. Tests

- `tests/features/colony_spawn/` in `test_core`: `ColonySpawn::plan()` against a
  store in a temporary folder (INV-1 to INV-5).
- `tests/features/colony_spawn_tab/` in the bundle that builds a `MainWindow`
  (INV-6), the verb's refusal of a worker caller (INV-5) and the folders it
  gathers (INV-4).

Label `features;fast`.

## 8. Alternatives considered (and rejected)

- **Expose `launch` itself, with a `command` argument.** It is the smallest
  change, and it hands every MCP client a way round its permission rules (§ 2).
- **A `colony` op.** `colony` is served by `ants-mcpd` with no terminal; one op of
  it needing a window would make the whole verb terminal-scoped.
- **Fixed worker instructions in the verb.** They would then change only with a
  terminal restart. The orchestrator passes them instead.
- **Remember which tabs were spawned.** The mark is lost at a restart, and the
  cap with it.

## 9. Out of scope

- What a worker does and says — ANTS-4910.
- Creating and removing worktrees, and closing a finished worker's tab —
  ANTS-4911.
- Choosing a worker's model or effort — deferred; not yet queued.

## 10. What checks this

| Rule | What catches a breach |
|------|----------------------|
| INV-1 to INV-5 | `tests/features/colony_spawn` |
| INV-4's folders, INV-5's caller, INV-6 | `tests/features/colony_spawn_tab` |
| The verb is in both registers | `tests/features/mcp_dispatch_forward_completeness` |
| `claude` accepts the prompt as one argument and starts | **nothing** — a live run, once, before ANTS-4913 |


## 11. Reload

Opening a tab is the terminal's own work, so this reaches a running terminal
only when it is restarted. `colony_max_workers` set to 0 is its stop control,
read on each call. The prompt is an argument, so what workers are told changes
with no restart.

## 12. Cross-doc impact

- `docs/standards/mcp-error-codes.md`: the new codes, and `colony_spawn` on
  `not_a_worktree`, `not_queued`, `item_closed` and `worktree_write`.
- `docs/standards/mcp-behavioural-notes.md` and `mcp-config-keys.md`.
- ADR-0005 D3: the verb does not take a command.
- README's verb count, `docs/subsystems.md`, `.indie-review/partition.json`,
  CHANGELOG.

## 13. Cold-eyes loop log

Rows live in `../reviews/ANTS-4909-colony-spawn-loop-log.md`.
