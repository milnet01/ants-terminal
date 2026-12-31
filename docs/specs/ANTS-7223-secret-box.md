<!-- ants-spec-format: 1 -->
# ANTS-7223 — ask the user for a secret without Claude seeing it

**Status:** accepted, cold-eyes loops 1 + 2 folded (2026-12-27).
**Kind:** feature.
**Source:** ROADMAP ANTS-7223 (claude-code-mods secret-box review, user
2026-12-02; the idea is that project's, no code is copied).
**Pairs with:** ANTS-7224 (`hooks/ants-env-guard.sh`, which stops Claude
printing the file this writes), ANTS-4932 (`ants-mcpd`, which serves the verb).

**Layman:** Claude can ask you for an API key. You type it into a hidden box,
Ants stores it in the project, and Claude is told only its name.

## 1. Problem

Today a session that needs a key has two routes. The user pastes it into the
chat, so it is in the conversation, the transcript on disk and every later
request. Or the user edits `.env` by hand, and nothing checks that git ignores
the file. `deny_read()` in `hooks/ants-env-guard.sh` refuses to print a `.env`
and has no way to offer for getting a value in.

**After this ships:** a Claude Code session can call `request_secret`. A window opens that says which
project asks, for what name and why. What the user types there is stored in the
project's `.env` file, which git is made to ignore first. The value reaches
neither the reply, a log, nor any process but the window's own.

## 2. Surface

### 2.1 Three parts, and which process each runs in

| Part | Where | Holds the value |
|---|---|---|
| The verb | `ants-mcpd`: `SecretRequests`, `src/secretrequests.{h,cpp}` | never |
| The window | a new program `ants-secret-box`: `src/secretboxmain.cpp`, `SecretBox` in `src/secretbox.{h,cpp}` | until it is saved |
| The file | `EnvSecret`, `src/envsecret.{h,cpp}`, window-free; the verb uses only its rules on names and places | while it writes |

`ants-mcpd` may link no GUI library (ANTS-4932 INV-1), so the window needs a
process of its own. That also keeps the value out of the long-lived processes.

`ants-mcpd` starts the `ants-secret-box` in its own folder
(`QCoreApplication::applicationDirPath()`), so both come from one build. The
program is installed beside `ants-mcpd`, as `ants-osc133-sign` is.

### 2.2 The verb

Registered in `mcp::registerMcpdOnlyVerbs()` as a `DeferredToolHandler`,
`CallerCwdContract::Required`. The root is `caller_cwd`'s project.

| Argument | Rule |
|---|---|
| `name` | required; `^[A-Za-z_][A-Za-z0-9_]{0,127}$` |
| `reason` | required, 1 to 300 characters after trimming; control, format and line-separator characters become spaces |
| `file` | optional, default `.env`; a path in the project, in a folder that exists |

The last part of `file` is `.env`, or `.env.` and a suffix matching
`[A-Za-z0-9_-][A-Za-z0-9._-]*` that does not end in `example`, `sample`,
`template` or `dist` as a whole dotted part. These are names
`ants-env-guard.sh` protects, so a value never lands in a file Claude may print.

Replies, all with `ok:true`, `name` and `file` (relative to the root):

| `status` | Meaning | Also carries |
|---|---|---|
| `saved` | the file holds the new value | `replaced`, `gitignore_added` (booleans), a `hint` that shows how to load the file and says not to print it |
| `declined` | the user closed the window or pressed *Not now* | `last_error`, the code of the last failed save, if one failed; `gitignore_added`, if that save left the line there; a `hint` to ask in the chat before asking again |
| `waiting` | five minutes passed and the window is still open | a `hint` that the same call waits on, and that other work can go on |

- **One window per root, file and name.** The same call while its window is open
  joins it: both get the answer. The first call's reason stays.
- An answer that reaches no call is kept for ten minutes and given to the next
  same call, once, with a `note` saying that it is an earlier one. After a
  cancelled call only a `saved` answer is kept: a window closed then refuses
  nothing, and the next call opens a new one.
- At most three windows are open for one `ants-mcpd`; the next call refuses.
- The windows close when the client closes `ants-mcpd`'s input, or `ants-mcpd`
  ends. On end of input `src/mcpdmain.cpp` closes them itself and their calls are
  answered; it otherwise waits up to a minute for an open call. A window that is
  saving gets a few seconds to finish: killed, it would leave its temporary file.

Refusals (`ok:false`): `bad_args` and `bad_path` as elsewhere; and

| Code | Cause |
|---|---|
| `file_tracked` (new) | git tracks the file |
| `file_unusable` (new) | it is a symbolic link, not a regular file, another user's, unreadable, over 1 MiB, holds a NUL byte, or § 2.4's line rules refuse it |
| `git_failed` | the file is in a repository and git did not answer |
| `prompt_unavailable` (new) | the window's program is missing, did not start, or ended without an answer |
| `too_many_open` (new) | three windows are open |

### 2.3 The program and its window

`ants-mcpd` writes one JSON line to the program's standard input and keeps it
open. The program checks the file (§ 2.4, step 1) before it shows anything, and
answers one JSON line on standard output:

```json
{"root": "/path", "name": "STRIPE_KEY", "file": ".env", "reason": "to run the payment tests"}
{"status": "saved", "replaced": false, "gitignore_added": true}
{"status": "declined", "last_error": "gitignore_failed"}
{"code": "file_tracked", "error": "git tracks .env"}
```

- End of file on standard input closes the window without saving.
- `ants-mcpd` ignores what the program writes to standard error, and copies only
  the keys above from its answer.

The window (`QDialog`, `DialogChrome`, the user's theme) shows, as plain text:
the project's folder name and path; the reason, introduced as Claude's words;
the name and the file; whether the name is already there and will be replaced;
and that Claude is told the name and not the value, though commands Claude runs
can use it.

- The field is masked, with the input hints of the Settings API-key field
  (`m_aiApiKey`), kept when a *Show* box, off at first, unmasks it.
- **The field does not have the focus when the window opens**, because the user
  may be typing elsewhere. `Qt::WA_ShowWithoutActivating` asks the desktop not to
  hand over the keyboard; KWin on Wayland does so anyway (measured on 6.8.4,
  2026-12-27). So the dialog itself has the focus, and no button is default or
  auto-default: stray letters, Space and Enter do nothing. A click or Tab goes to
  the field, a Tab typed for another window included.
- The window stays on top where the desktop allows that and asks for attention.
- *Save* is off while the value is empty or unusable; the window says why once
  something is typed.
- A failed save is named in the window, which stays open with the value in it.
- The field is cleared once the value is saved.

### 2.4 Storing the value

```cpp
namespace EnvSecret {
struct Result { QString code, error; bool replaced = false, gitignoreAdded = false; };
Result check(const QString &root, const QString &file, const QString &name);
Result store(const QString &root, const QString &file, const QString &name, const QString &value);
// Why `value` cannot be stored, for the window; empty when it can.
QString valueProblem(const QString &value);
}
```

`store()` runs these steps. Steps 2 and 3 each hold an advisory lock (`flock`; no
file is made) on the folder of the file they write, so two windows do not lose
each other's line:

1. **Check**, all of it again, since minutes may have passed: the path is inside
   the project (`PathValidation::validatePath`) and usable (`file_unusable`), and
   git does not track it. Where the file's folder has no `.git` in it or above it,
   every git step is skipped. An empty `.git` folder counts as none, as it does
   to git; one that cannot be read counts as a repository.
   Git runs through `GitWrap::run` from the file's folder, which keeps the
   repository's own programs off. A run that was stopped or crashed is
   `git_failed`, whatever its exit code.
2. **Ignore.** The `.gitignore` used is the root's, or the one at the top of the
   file's own repository where that lies below the root. Where
   `git check-ignore` does not name the file, append its path from there, with a
   leading `/` and git's pattern characters escaped, and ask again. Still not
   ignored → put `.gitignore` back and fail with `gitignore_failed`. A
   `.gitignore` that is a symbolic link is not written: `gitignore_failed` too.
3. **Write.** Read and check the file again, since git took its time, change it,
   and replace it in one step (`QSaveFile`). A new file is mode 0600 before the
   value is written to it; an existing one keeps its mode and group. A failure is
   `write_failed`.

**The line.** `NAME=value`. Every existing assignment of the name takes the new
value, keeping its `export` where it has one, so programs that take the first and
programs that take the last agree. All other bytes stay. A name not there is
appended on a line of its own. The file is `file_unusable` where a quote is
still open at its end, or where the name is there and any line opens a quote it
does not close or ends in a backslash: the new line would fall inside a value, or
a line edit could cut one in two. So is one that sets the name on a line with
another name or another command. A comment after the value stays, and a quote in
one does not count.

**The value** is trimmed at both ends and then written:

| It holds | Written as |
|---|---|
| only `A-Z a-z 0-9 _ . / : @ % + = , -` | bare |
| anything else, no `'` | in `'…'` |
| a `'`, and none of `"`, `\`, `$`, `` ` `` | in `"…"` |
| a `'` and one of those four, two `\` together, or a `\` at the end | refused: programs disagree on how to read it |

Also refused: a control character, and a value at the field's length limit,
which may have been cut.

## 3. Invariants

Tests are `tests/features/secret_box/test_env_secret.cpp` (files and git),
`test_secret_box.cpp` (the window) and `test_secret_requests.cpp` (the verb,
with a stand-in program). Each uses a temporary project.

- **INV-1** — The value leaves the window's process only into the file.
  *Test:* `test_secret_box.cpp`: with every debug category on, type a marker
  value, fail one save, then save; the answer line, standard error and the debug
  log do not hold it. `test_secret_requests.cpp`: a stand-in that adds a
  `value` key and text on standard error; the reply holds neither.
  *Breaks when:* an error message quotes the line it could not write, or the
  verb passes the program's answer through whole.
- **INV-2** — The value is written only once git ignores the file or no
  repository holds it. *Test:* `test_env_secret.cpp`: a fresh repository gets
  `/.env` in `.gitignore` and `git status` lists no `.env`; a tracked `.env`
  refuses `file_tracked` and is unchanged; where the project is no
  repository and the file is in a clone below it, both hold, the line going into
  the clone's `.gitignore`; below an empty `.git` folder it is saved and no
  `.gitignore` is made; with a nested `.gitignore` holding
  `!.env` and `file` in that folder, `store()` fails `gitignore_failed` and
  leaves both files as they were; with a `git` that fails, or is killed when asked what is ignored,
  `git_failed` and no file. *Breaks when:* the write runs before the second `check-ignore`, or a git
  failure reads as "no repository".
- **INV-3** — Every write stays inside the project, and the value goes only into
  a `.env` file. *Test:* `../.env`, an absolute path elsewhere and a folder
  link leading out refuse `bad_path` in `test_env_secret.cpp` and in
  `test_secret_requests.cpp`, where they start no program, nor do `src/main.cpp`,
  `.env.example` and `.env.local.sample`, which refuse `bad_args`.
  `test_env_secret.cpp`: `.env` as a symbolic link refuses `file_unusable`, and
  `.gitignore` as one `gitignore_failed`, each target unchanged, also where `.env`
  becomes a link while git runs. *Breaks when:* the
  save follows a link, or the name rule tests a prefix only.
- **INV-4** — Storing changes only the name's own lines. *Test:*
  `test_env_secret.cpp`: a file another program writes while git runs keeps that
  text; a file with comments (one holding `don't`), CRLF line
  ends, `OTHER=1`, two assignments of the name (one with `export`), `MY_NAME=x`
  and no last line end keeps every other byte; one with the name and an unclosed
  quote, a line that ends in a backslash or a second name on its line, and one
  without it that ends in an open quote, are refused unchanged. *Breaks when:* the file is rebuilt from parsed pairs or from a copy read before
  git ran, or `NAME` matches inside `MY_NAME`.
- **INV-5** — From a file with LF line ends, the shell reads back exactly what was
  typed, trimmed. *Test:*
  `test_env_secret.cpp`: for values with spaces, `#`, `$HOME`, `"`, `'` and
  non-ASCII letters, `set -a; . ./.env` gives the value; the refused forms of
  § 2.4 write nothing. *Breaks when:* a value with `$` is written in double
  quotes, or a `#` is written bare.
- **INV-6** — A new file is readable by its owner only, from its first byte.
  *Test:* `test_env_secret.cpp`: under umask 0022 the new file is 0600, and an
  existing 0640 file stays 0640 and keeps its group. The mode being set before the write is read from
  `store()`'s source. *Breaks when:* `QSaveFile`'s default mode is left in place.
- **INV-7** — Until a click or Tab goes to the field, typing neither reaches it nor
  presses a button, and the window never saves unasked. *Test:*
  `test_secret_box.cpp`: `Qt::WA_ShowWithoutActivating` is set; with the window
  active, letters, Space and Enter sent as soon as it opens leave the field empty,
  *Show* off and the window open; closing, Escape and destroying the window with a
  value typed write nothing, and end of standard input ends the program; *Save* is off for an
  empty value. *Breaks when:* the field or a button has the opening
  focus, or a button is default or auto-default.
- **INV-8** — What Claude supplies is shown as text. *Test:*
  `test_secret_box.cpp`: a reason of `<b>x</b>` with a line break and a
  right-to-left override shows its tags, on one line, without the override.
  *Breaks when:* a label is left on `Qt::AutoText`.
- **INV-9** — Every call gets exactly one reply, or none once the client cancels
  it. *Test:*
  `test_secret_requests.cpp`, with the wait shortened: two same calls start one
  program and both get its answer; a slow one gives `waiting`, and the next same
  call gets the answer, the one after opens a new window; the answer to a
  cancelled call goes to the next same call; a program that is
  missing, dies, or prints something else gives `prompt_unavailable`; a program
  still working when the server ends is let finish; a fourth
  window gives `too_many_open`; closing the windows answers the calls still
  waiting. *Breaks when:* the wait's timer is not stopped
  by the answer, or an answer is kept after it was given.

**Trust boundary.** The caller is not trusted: a page or file Claude has read can
make it ask for a password that has nothing to do with the project. The defence
is what the window says (§ 2.3) and INV-3 and INV-8. The user decides.

## 4. Tests

The three files of § 3, label `features;fast`: `test_env_secret.cpp` holds
INV-2, INV-3, INV-4, INV-5 and INV-6; `test_secret_box.cpp` INV-1, INV-7 and
INV-8; `test_secret_requests.cpp` INV-1, INV-3 and INV-9. Each is seen failing
against a deliberate break before it lands. By hand, once: the real program on a
private display, in a dark and a light theme, and its place among other windows
under KWin.

## 5. Reload

**How it reaches a running terminal:** a client reconnect (`/mcp`). The verb is
in `ants-mcpd` and the window's program starts afresh for each request; the
terminal's code does not change. **Stop control:** closing the window stops its
program, and a stuck one can be killed without touching the session or the
terminal.

## 6. Failure modes

- **No display** (a remote or headless session): the program ends at once →
  `prompt_unavailable`, whose hint says to ask the user to edit the file.
- **The desktop puts the window behind others**: the call waits, and the chat
  shows it running. After five minutes the reply is `waiting`.
- **The client or `ants-mcpd` goes away while the window is open** (`/mcp`, the
  session closing): the window closes and nothing is saved.
- **The user cancels the call, then saves**: the window stays open and the value
  is stored. The next same call within ten minutes is told so.
- **The machine stops during the write**: the old file stays whole. A temporary
  file beside it can hold the value; git does not ignore it.
- **The user saves the file in an editor in the moment between step 3's read and
  its write**: the last writer wins, as with any two editors.

## 7. Decisions

- The verb's name and arguments, the `.env` target, the ignore-first rule, the
  refusal of a tracked file and the hook text are the roadmap item's.
- Every other choice follows from § 1 and § 2.1.

## 8. Alternatives considered (and rejected)

- **The window in the terminal, reached through the forwarder.** The value would
  pass through the terminal's process, a stuck window would sit in it, every
  change would need a relaunch, and the forwarder gives up after 60 seconds.
- **Several values in one window.** One name per window keeps the reply and the
  refusals about one thing. Claude can ask for up to three at once.
- **The desktop's key store.** Programs read `.env` already; none would find the
  value there.
- **`.git/info/exclude` in place of `.gitignore`.** It protects one clone only.

## 9. Out of scope

- Hiding secrets that appear in a command's output — tracked by ANTS-7225.
- Values of more than one line (a private key) — deferred; not yet queued.
- Stopping Claude reading the file on purpose. `ants-env-guard.sh` stops
  accidents; any program running as the user can read the file.
- Wiping the value from memory. The program ends seconds after the save.

## 10. What checks this

| Rule | What catches a breach |
|------|----------------------|
| INV-1 | `test_secret_box.cpp`, `test_secret_requests.cpp` |
| INV-2 | `test_env_secret.cpp` |
| INV-3 | `test_env_secret.cpp`, `test_secret_requests.cpp` |
| INV-4 | `test_env_secret.cpp` |
| INV-5 | `test_env_secret.cpp` |
| INV-6 | Partial: `test_env_secret.cpp` checks the final mode; the order is read from the source |
| INV-7 | `test_secret_box.cpp`; how a desktop places the window is § 4's check by hand |
| INV-8 | `test_secret_box.cpp` |
| INV-9 | `test_secret_requests.cpp` |
| `ants-mcpd` links no GUI library | `tests/features/standalone_mcp_server/` (ANTS-4932 INV-1) |
| The file names accepted are ones the guard protects | `tests/features/hook_pack/test_hooks.sh` for the guard's half; **nothing** compares the two lists |
| Two windows of one project do not lose a line | **nothing** — the race is too short to test |

## 11. Cross-doc impact

- `hooks/ants-env-guard.sh` `deny_read()` names `request_secret`;
  `hooks/README.md`; `tests/features/hook_pack/`.
- `docs/standards/mcp-error-codes.md`: the new codes of § 2.2,
  `gitignore_failed`, and `git_failed`'s and `write_failed`'s new emitter.
- README (the verb count, and a line under its Claude section), CHANGELOG,
  `docs/subsystems.md`, `.indie-review/partition.json`.
- Packaging: the `install(TARGETS …)` line in `CMakeLists.txt` and
  `packaging/opensuse/ants-terminal.spec`, wherever `ants-osc133-sign` is named.

## 12. RAM / build cost

`ants-mcpd` holds up to three open requests and, for ten minutes, the answers
nobody has read, which carry no value. The window's program is a new build
target; it loads Qt Widgets and ends with its window. No new dependency.

## 13. Cold-eyes loop log

Rows live in `../reviews/ANTS-7223-secret-box-loop-log.md`.
