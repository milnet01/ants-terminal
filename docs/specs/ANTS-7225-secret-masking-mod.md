<!-- ants-spec-format: 1 -->
# ANTS-7225 — hide secret values from Claude, and put them back when a command needs them

**Status:** accepted, cold-eyes loops 1 + 2 folded (2026-12-30).
**Kind:** feature.
**Source:** ROADMAP ANTS-7225 (claude-code-mods secret-box review, user
2026-12-02; the idea is that project's, no code is copied).
**Pairs with:** ANTS-7208 (what a mod can do; its measurements are in
`know_how` `claude-code-mod-capabilities`), ANTS-7223 (`request_secret`, which
writes the `.env` file), ANTS-7224 (`hooks/ants-env-guard.sh`, which refuses to
print one).

**Layman:** If a key shows up in a command's output, Claude sees a placeholder
instead. When Claude uses the placeholder in a command, the real key is used.

## 1. Problem

`ants-env-guard.sh` stops Claude opening a `.env` file. It cannot stop a value
that arrives another way: a program that prints its settings, an error that
quotes a token, a key in another file, a key the user pastes. Such a value is
then in the conversation, in the transcript on disk, and in every later request.

**After this ships:** in a Claude Code session started in an Ants tab, a value
that Ants recognises as a secret is replaced by a stand-in before Claude reads it
and before the transcript is written. A stand-in in a shell command, or in an edit
to a file that already holds the value, becomes the real value again.

It guards against accidents. It does not stop a session that sets out to get a
value (§ 7).

## 2. Surface

### 2.1 The parts

| Part | Where |
|---|---|
| The mod | `packaging/claude-mod/`: `.claude-plugin/plugin.json` (name `ants-terminal`), `hooks/hooks.json`, `hooks/register.js` |
| Answering the hooks: `.env` files, §§ 2.4 and 2.5 | `packaging/claude-mod/hooks/masking.js` |
| Reading the switch, § 2.6 | `packaging/claude-mod/hooks/settings.js` |
| Finding and swapping, free of Claude Code's API | `packaging/claude-mod/hooks/secrets.js` |
| Key shapes and word lists, data only | `packaging/claude-mod/hooks/rules.js` |
| Installing it | `ClaudeUpdateWrapper::installForTabs()` writes it to `<data>/ants-terminal/claude-mod/`, from the program's built-in copy |
| Loading it | `packaging/claude-wrapper/claude` adds `--plugin-dir <that folder>` when it starts a session (`is_session`) and the folder holds `hooks/hooks.json` |
| The switch | `claude.mask_secrets` in `config.json`, default `true`; a box in Settings → General |

The mod is for other Ants features too (ANTS-7209, ANTS-7212), so
`register.js` only wires; each feature keeps its own files.

### 2.2 The stand-in

`{{ants-secret:LABEL}}`, where `LABEL` matches `[A-Za-z0-9_-]{1,140}`:

- a value from a `.env` file: the variable's name, `{{ants-secret:STRIPE_KEY}}`;
- any other: the kind and six hex digits of a hash of the value,
  `{{ants-secret:github_pat-3fa91c}}`.

One value has one label for the life of the mod's module, and one label means one
value. Where two `.env` values have one name, each label is the name and such a
hash (`DB_PASSWORD-3fa91c`): plain names would swap when a resume reads the files in
another order. A value Claude was already given keeps its label. A label otherwise
taken gets `-2`, then `-3`. The hash need not be cryptographic: it only makes the
label the same after a resume.

### 2.3 What counts as a secret

**A. Values in `.env` files.** The files are those `is_secret()` in
`ants-env-guard.sh` protects by name, in the working folder, the nearest folder up
from it that holds `.git`, and the folders between them. They are read again when their
modification time or size changes. Lines are `[export ]NAME=value`; quotes
around the value, and a comment after an unquoted one, are not part of it. A
value counts when it has 8 characters or more, is not in `rules.js`'s list of
ordinary words (`production`, `localhost`, `postgres`, `changeme` and such), and one of:

- `NAME` has a secret word in it (`KEY`, `TOKEN`, `SECRET`, `PASS`, `PWD`,
  `CREDENTIAL`, `AUTH`, `PRIVATE`, `SALT`, `DSN`, `WEBHOOK`, `COOKIE`), has neither
  `PUBLIC` nor the word `AUTHOR` in it, and the value is not all digits, a file
  path, or a URL that carries no password (a `WEBHOOK` URL does count). A value of
  plain words (`myproject`, `key-cloak`) counts only where `NAME` holds `PASS`,
  `PWD` or `SECRET`: `REDIS_KEY_PREFIX=myproject` would hide the project's name in
  every path;
- B matches the whole value;
- the value passes C's random-text test and is not a file path, and `NAME` has no
  `PUBLIC` in it.

A URL whose password B finds (`postgres://user:pw@host/db`) counts as a whole, and
that password alone counts too.

**B. Known key shapes**: every kind `SecretRedact::detail::rules()` lists in
`src/secretredact.h` but `generic_secret`, whose place C takes, written for
JavaScript. Of a `Bearer` or `Basic` header, and of a URL's `user:password@`, only
the key is replaced, and only one of 8 characters or more that is not an ordinary
word; a header's must also have a digit or an `=` in it.

**C. Random text beside a secret word**: `word = value`, `"word": "value"`, and the
same with `:=`, `=>` or quotes written `\"`, wherever the pair stands
(`12:API_KEY=…`, `--env=API_KEY=…`). The word is one of A's. The value runs to a
space, a quote, a bracket, or one of `,;&|\`; `12|…` is one value. It is not a file path
or a called function's name, and up to its first other mark it passes the
**random-text test**: 16 or more of `A-Za-z0-9+/_-`, then `=` as padding, with a
letter, at least two digits, and 3.5 bits or more of entropy a character.

Random text on its own is not a secret here. Commit ids, checksums and lock-file
hashes look the same, and hiding them would break ordinary work.

An assignment wholly inside one shape uses the shape's label. If an assignment
or another shape extends an overlapping range, the full union is hidden as one
value with a `secret-<hash>` label. Ranges that only touch stay separate.

A value found once is hidden wherever it appears later in the session, within the
limits of §§ 6 and 11. All the text of one row, or of one tool's answer, is searched
before any of it is changed: the last part can name a secret the first one holds.
Where JSON, a URL or the `.env` file itself writes a value differently, that form is
a value of its own, labelled `LABEL-json`, `LABEL-url` or `LABEL-file`, so putting it
back gives what was there. Longer values are replaced first. A match that touches a stand-in already in the text is
dropped: a tool result is searched twice, by `tool.call` and by `session.append`.

### 2.4 Hiding

| Hook | Does |
|---|---|
| `session.append`, every `door` but `response` | hides in the row's text blocks, tool results and `data`, in the main conversation and in helper agents |
| `prompt.attachment` | hides in the text; a file sent with a picture keeps its text there |
| `tool.call`, after the tool ran without error | hides in the tool's own record, which the transcript keeps beside the text |

What the user sees on screen is the hidden form too, but for a prompt just typed.

- The first time a loop (the main conversation, or one helper agent) is given a
  stand-in by a tool, the call's `context` tells Claude once: what it is, that it
  works in a shell command, and not to ask the user for the value.
- The first time a label is used, `$.ui.log` shows the user one line, *Ants hid
  STRIPE_KEY from Claude.*

### 2.5 Putting back

In `tool.call`, before the tool runs. A call with no stand-in passes untouched.

| Tool | Rule |
|---|---|
| `Bash`, `Monitor`, `PowerShell`: `command` | the value goes in when it holds only `A-Z a-z 0-9 _ . / : @ % + = , -` (in `PowerShell`, not `@` or `,` either). Otherwise the call is refused: the shell would read the value's own characters. The reason gives a `sed` command that reads the value from its `.env` line into a variable. Where that cannot give the exact value (PowerShell, an escape in quotes, a repeated name), or the value came from elsewhere, it says to have the program read the file. It never says to load the file in the shell, which would run the value's own characters |
| the same, where the command names `git` and, anywhere after it, the word `commit`, `tag` or `notes`; or `gh` and `issue`, `pr`, `release`, `gist` or `api` (`rules.js`) | the stand-in stays as written: these publish text. Taking in too many commands costs Claude a second one |
| `Edit`, `Write`, `NotebookEdit` | a value goes in only where the target file already holds it, or is a file § 2.3 A names, in one of the folders it names. Elsewhere the stand-in stays as written |
| any other tool | the stand-in stays as written |

A stand-in this session does not know stays as written: it is met after a
resume or a reload of the mod, until the value is seen again. In every *stays as
written* case the call's `context` says so, with the label, so Claude does not take the text for the value.

### 2.6 The switch while running

The mod reads `claude.mask_secrets` from `config.json` when the file's
modification time or size has changed, looking at most once a second. Off: nothing
more is hidden, and known stand-ins are still put back, so a conversation that
holds them goes on working.

## 3. Invariants

`secrets` is `tests/features/secret_masking/test_secrets.mjs`, which runs
`secrets.js` and `rules.js` under Node; `mod` is `test_mod.mjs` beside it, which
runs `register.js` against a stand-in `$` and `on`. Every key in them is made up.

- **INV-1** — A row that reaches `next` in `session.append` holds no known secret,
  whatever its door but `response`. *Test:* `mod`: for each door in the type
  declarations, a text block, a nested `tool_result` and `data` with a `.env` value, also
  in JSON's and a URL's form, reach `next` with the stand-in and are otherwise
  equal; with `agentId` set too. *Breaks when:* only string content is searched,
  or a door is left out of a list.
- **INV-2** — The tool's own record is hidden too. *Test:* `mod`: a Bash result
  whose `stdout` holds the value resolves to the same object but for that text; a
  result without one is returned as the very object `next` gave. *Breaks when:*
  only `text` is changed, or every result is rebuilt and loses its `ref`. The
  answer's own `text` is hidden with it (INV-9).
- **INV-3** — Every shape of § 2.3 B is found and nothing is taken for one in
  ordinary text. *Test:* `secrets`: one made-up sample for each kind in
  `SecretRedact::detail::rules()` (`generic_secret`'s is found by C), the list of
  kinds read from `src/secretredact.h` so a new rule there fails the test until it
  has a sample; and a text of commit ids, UUIDs, npm lock hashes, *basic
  responsibilities*, `postgres://postgres:postgres@localhost`,
  `token = aaaaaaaaaaaaaa11`, `token = parser.nextToken()` and `password: string`
  comes back unchanged. *Breaks when:* C drops its secret
  word or its entropy test.
- **INV-4** — Ordinary settings in a `.env` stay readable. *Test:* `secrets`:
  `NODE_ENV=production`, `PORT=8080`, `SESSION_KEY_TTL=86400000`,
  `SSL_KEY_FILE=/etc/ssl/a.pem`, `AUTH_URL=https://a.example/login`,
  `API_URL=https://api2.example.com/v10`, `CACHE_DIR=/var/cache2/build10/objects`,
  `GIT_AUTHOR_NAME=Jane Example` and `PUBLIC_KEY=pk_live_1234567890` give no value;
  `DB_PASSWORD='p#ss w0rd'` and `export API_KEY=abcd1234 # note` give exactly
  `p#ss w0rd` and `abcd1234`.
  *Breaks when:* every `.env` value counts, or a comment is taken into one.
- **INV-5** — Hiding and putting back are exact opposites, one label for one
  value. *Test:* `secrets`: for texts holding several values, one inside another,
  one in its JSON form, and two values under one variable name in two files,
  putting back what was hidden gives the first text; hiding hidden text again,
  `Bearer {{ants-secret:X}}` included, changes nothing; labels differ; a second run,
  and one that reads the files in the other order, give the same labels.
  *Breaks when:* the shorter value is replaced first, or two values share a label.
- **INV-6** — A value put into a shell command cannot end a quote or start another
  command. *Test:* `mod`: a value with a space, `'`, `"`, `$`, `;` or a line break
  gives `{ deny }`, `next` is not called, and the reason holds the label and not
  the value; the command a reason gives, run in `sh`, yields the very value; a plain
  value goes in. *Breaks when:* the value is pasted unchecked.
- **INV-7** — A value never goes into a file that does not hold it, or into a
  command that publishes text. *Test:* `mod`: `Write` to `README.md`, or to a
  `.env` in another project's folder, keeps the stand-in; `Edit` of a file that
  holds the value, and `Write` to `.env.local`, get the value; `git commit -m`, also
  after `cd x &&` and with `git -C x` or `git -c user.name="A B"`, `gh pr create` and `gh pr comment` keep the
  stand-in; each kept one adds `context`. *Breaks when:*
  putting back runs over every string of every call.
- **INV-8** — A failure hides too much rather than too little, but for the user's own
  words. *Test:* `mod`: with `secrets.js`'s hiding made to throw, a row reaches
  `next` with its text replaced by a line saying Ants could not check it and naming
  the switch, but a `prompt` or `queue` row whose `origin.kind` is `composer` or
  `bridge` passes, with a line to the user; a tool
  that ran resolves to `{ deny }`, which withholds its record; and a call whose
  putting back throws is refused without running. *Breaks when:* a hook has no
  `.catch`, which makes Claude Code skip it.
- **INV-9** — The value is in nothing the mod writes: a log line, a reason, a
  `context`. *Test:* `mod`: over every case above, no argument given to `$.ui.log`,
  no `deny` and no `context` holds a value. *Breaks when:* an error message quotes
  the text it failed on.
- **INV-10** — The switch works in a running session. *Test:* `mod`: with
  `claude.mask_secrets` changed to `false` in the file and a second gone by, the
  next row passes unchanged and a known stand-in is still put back; changed to
  `true`, hiding resumes. *Breaks when:* the setting is read once at start.
- **INV-11** — Only a session started in an Ants tab loads the mod, and never at
  the cost of the session. *Test:* `tests/features/claude_update_wrapper/`: the
  fake `claude` gets `--plugin-dir <folder>` for a session, and does not for
  `-p`, a subcommand, or a missing folder. Installing writes the mod's files byte
  for byte and leaves equal ones untouched. *Breaks when:* the argument is added
  to a subcommand, which then fails.

**Trust boundary.** Tool output and files are not trusted: text can hold a
stand-in to get a value put somewhere. The defence is § 2.5's table (INV-6,
INV-7). What a command then does with the value is the permission check's to
judge, as for a command that loads the `.env` itself.

## 4. Tests

The two Node files, label `features;fast`, run through one CTest entry that fails,
naming Node, where `node` is missing and the tests are on. INV-1 to INV-10 are
theirs; INV-11 is `test_claude_update_wrapper.cpp`'s. Each is seen failing against
a deliberate break before it lands.

By hand, before release, in a real session in an Ants tab and with a made-up key:
a command that prints it, one that fails, a file read, an `@file`, a pasted key, a
helper agent, an edit; then search the transcript for the key. A prototype passed
each on Claude Code 2.1.358 (2026-12-30).

## 5. Reload

**How it reaches a running terminal:** the mod is files, and Claude Code loads a
`--plugin-dir` mod again when they change (seen in a live session, 2026-12-30). A
new Ants writes them at start, so sessions already using the mod get the update. A
session started without the mod needs starting again; the terminal does not. The
Settings box itself first shows after a terminal relaunch, as every new box does.
**Where it runs:** in Claude Code's process, the only place that sees the text
before Claude does. **Stop control:** the switch, at once (§ 2.6).

## 6. Failure modes

- **Claude Code cannot load the mod** (an old version, a changed API, mods turned
  off): the session runs unprotected, and the status bar says "Keys not hidden"
  (`tests/features/claude_keys_chip`).
- **Auto mode refuses a call the mod changed.** Claude Code's documentation says it
  can; the prototype did not meet it. Claude is told to send the call again, and
  if that fails too the user runs the command or turns the switch off.
- **The mod's files change while a session loads them**: a load of mixed files can
  fail; the next change loads again. Each file is replaced in one step.
- **A resume, or a reload of the mod, forgets the values found by shape.** Until one
  is found again its stand-in is unknown, and the value on its own is not hidden. A
  `.env` value is known at once.
- **A folder or `.env` file cannot be read**: its values are not known, the user is
  told once, and the rest works.
- **A tool's own record holds a value as a field's name**: it stays there. The text
  Claude reads is hidden.
- **An ordinary value is hidden by mistake**: Claude can still use it in commands,
  and the line shown to the user names it.

## 7. Out of scope

Permanent, each a limit the README states:

- a value changed before it is printed: encoded, reversed, cut in two, or only
  partly shown;
- a value in a picture;
- a `.env` file in another folder, whose values are found by shape alone;
- what a command does with a value, sending it elsewhere included;
- sessions outside an Ants tab, `claude -p`, and Ants under Flatpak, which the
  wrapper does not reach;
- text already in the conversation before a value was known;
- two copies Claude Code keeps on disk (measured on 2.1.358, 2026-12-30): a long tool
  output, saved whole in a file beside the transcript, and a settings hook's raw
  output, in the transcript but not in what Claude reads.

## 8. Decisions

- The stand-in, the three sources and putting back are the roadmap item's.
- The item says *every .env value* and *high-entropy tokens*. § 2.3 narrows both,
  because hiding `production`, `8080` or a commit id would break ordinary work.
- On by default: a guard nobody knows to turn on protects nobody. The user can
  turn it off in one place, for running sessions too.

## 9. Alternatives considered (and rejected)

- **A `tool.call` hook alone.** It misses attached files, pasted text, hook output
  and failed commands. All of them pass `session.append` (measured).
- **A PostToolUse settings hook.** It starts a program for each call and cannot see
  prompts or attachments.
- **`$.session.redact`**, Claude Code's own mask: it gives nothing to put back, and
  does not know the project's `.env`.
- **Keeping found values in a file** so a resume knows them: a second copy of every
  secret on disk.
- **Reusing `SecretRedact` in a helper process:** a program and a round trip for
  every row. INV-3 keeps the two lists together instead.

## 10. Cross-doc impact

README (the feature and § 7's limits), CHANGELOG, `docs/subsystems.md`,
`.indie-review/partition.json`, `tests/features/claude_update_wrapper/spec.md`
(the new argument; INV-1 and INV-11 there say the arguments pass unchanged),
`docs/standards/mcp-config-keys.md`. Node joins the build packages wherever
`ripgrep` is one for the tests: `ci.yml`, and the Arch, openSUSE and Debian
recipes.

## 11. RAM / build cost

In Claude Code's process: the known values and their labels. Those from `.env` files
all stay, as a file is read again only when it changes. Of the rest at most 500 stay,
the oldest found by shape dropped first; one found by its place (beside a secret
word, in a header or in a URL) is dropped last, as on its own it is not found again.
None is dropped while a text is being hidden. A row
is searched once for each value and shape, in time linear in its length. No new
library. Node is needed to run the tests, not to build or use Ants.

## 12. Cold-eyes loop log

Rows live in `../reviews/ANTS-7225-secret-masking-mod-loop-log.md`.
