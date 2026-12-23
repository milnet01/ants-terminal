# ANTS-7912 — Ship an Ants-owned copy of the Intelligent UI add-on with a "Resume in new session" button

**Status:** accepted (2026-12-10).
**Kind:** implement.
**Source:** ROADMAP.md ANTS-7912 (user-request-2026-12-10).
**Pairs with:** ANTS-7913 (a Plugins page in Ants that lists what this repo publishes).
**Layman:** Claude's answers keep drawing as neat formatted pages, now from Ants' own copy of the add-on, and each resume prompt gets a button that opens a new Claude tab with that block as its first message.

## 1. Problem

The Intelligent UI add-on (`cc-intelligent-ui` 0.3.5, MIT, by razorback16) draws each Claude answer as rendered pages inside Claude Code. The user wants a "Resume in new session" button left of each code block's Copy button, as Hearth's HRTH-0174 has (Hearth `src/ui/Markdown.tsx` `PlainCode`).

1. **The add-on has no place for another program's button.** Its code-block header is fixed in `render/md.typ` (`#show raw.where(block: true)`: language label, then Copy), and its click targets are a closed set in `hooks/lib/targets.ts` (`Target`: `web`, `file`, `command`, `code`).
2. **A local patch would not last.** The add-on updates from its author's marketplace and would overwrite it.
3. **Ants cannot draw the pages itself.** The add-on knows which screen cells hold which answer because it runs inside Claude Code's renderer (its `ui.render` hook on `AssistantMessage`). Ants sees only the cells Claude Code prints and redraws, so it has no stable place to paint a page over. Placing a picture is already solved: Ants draws the add-on's kitty Unicode-placeholder pictures (`TerminalGrid::handleApc`, `src/kittyplaceholder.h`, ANTS-7203).
4. **Nothing in Ants can start a Claude session on request from a plugin.** `MainWindow::newTabForRemote` opens a tab with a cwd and a command, but its only outside callers are the remote-control commands `launch` and `new-tab` (`RemoteControl::cmdLaunch`, `RemoteControl::cmdNewTab`). Remote control is off by default (`Config::remoteControlEnabled`, key `remote_control_enabled`), is read once per run (the function-static `remoteControlGate` in `src/mainwindow.cpp`), and grants far more than this button needs.

## 2. Decisions (agreed with the user, 2026-12-10)

- **Approach:** Ants ships its own copy of the add-on as a Claude Code plugin, author credited under MIT. It is not an Ants Lua plugin: the drawing must run inside Claude Code (§ 1 item 3).
- **Distribution:** the Ants GitHub repository is a Claude Code plugin marketplace. Ants packages do not carry the plugin.
- **Control:** an Ants Settings switch turns the copy on and off. On, it installs the copy and turns the original add-on off. Off, it reverses both.
- **Button:** a click opens a new Ants tab in the same folder, starts Claude, and sends the block as the first message (Hearth's behaviour).
- **Channel:** a single-purpose request that Ants accepts only while the switch is on. Remote control is not used and not turned on.
- **Preference calls made by the author** (not the user; the review may question them): the plugin name `ants-intelligent-ui`; keeping the `/iui` command name; the 100 KiB message cap (§ 3.4); the button label "Resume in new session".

## 3. Surface

### 3.1 The plugin folder and the marketplace

```
.claude-plugin/marketplace.json          marketplace "ants-terminal", one plugin
claude-plugins/ants-intelligent-ui/
  .claude-plugin/plugin.json             name "ants-intelligent-ui", own version from 1.0.0
  LICENSE                                upstream MIT text, unchanged
  THIRD-PARTY-NOTICES.md                 upstream, plus a line naming this copy
  UPSTREAM.md                            base version 0.3.5, commit 0731fc0b3d563e4ac28f7cba5d4421068f40b73b,
                                         LICENSE sha256, files Ants changed
  README.md                              short: what it is, credit, how to install
  hooks/  render/  skills/  tests/  types/  docs/   copied from upstream
```

- **Not copied:** `outcomes/` (demo media), `site/` (the author's install site) and `.github/`. The README is rewritten, because the upstream one links into `outcomes/`.
- **Renamed in the copy:** each `cc-intelligent-ui` and `razorback16` in the copied `hooks/`, `skills/`, `types/` and `tests/` (`grep -rnE 'cc-intelligent-ui|razorback16'`) becomes `ants-intelligent-ui` and `ants-terminal`. The copy then keeps its own cache folders, stored settings and skill name. The update check in `hooks/lib/updates.ts` reads this repository's `claude-plugins/ants-intelligent-ui/.claude-plugin/plugin.json` on `main`. `UPSTREAM.md` lists these files among those Ants changed.
- **marketplace.json** lists the plugin with `"source": "./claude-plugins/ants-intelligent-ui"`.
- **Install command:** `claude plugin marketplace add milnet01/ants-terminal --sparse .claude-plugin claude-plugins`. `--sparse` checks out only those two folders, not the whole Ants repo.
- **Updates:** Claude Code updates a marketplace plugin only when `plugin.json`'s `version` changes. Every commit that changes the plugin folder bumps it.

### 3.2 The button, inside the plugin

- **Template** (`render/md.typ`): the code-block header becomes language label, then "Resume in new session", then Copy. It takes a template input `resume` (bool). With `resume` false the header is byte-identical to upstream's. The probe marks the new button `mark("t", kind: "resume", …)` with the same `code` and `lang` fields as the copy mark. `resume` joins the page key (`renderKey` in `hooks/lib/draw.tsx`), so pages drawn with and without the button are cached apart. A live drawing (`no-marks`) has no header, and so no button, as today.
- **Which blocks have it** (ANTS-7985): a block whose language is `resume`. `markResumeBlocks` in `hooks/lib/resume.ts` gives that language to each resume prompt before the reply is cut into pages, by Hearth's rule: the paragraph just before the block names a resume prompt, or, for a block of prose, a fresh session or `/clear`. In Ants a system prompt section, `RESUME_PROMPT`, asks Claude for the language.
- **Targets** (`hooks/lib/targets.ts`): `Target` gains `{ kind: 'resume'; text: string; lang?: string }`, built from the new mark as the copy button's `code` target is.
- **Which sessions show it:** `resume` is true only when `TERM_PROGRAM` is `AntsTerminal` (`kTermOverrides` in `src/ptyhandler.cpp`) and an Ants client binary is found (§ 3.3).
- **Click** (`hooks/register.tsx`, beside the copy and open handling):
  1. Write the block text to a new file in the plugin's private cache folder, mode 0600.
  2. Run the client (§ 3.3) with that file and Claude Code's working directory.
  3. Delete the file when the client exits.
  4. Show a toast: "Opened a new Claude tab" or the client's refusal text.
- **One start at a time per block.** While a block's client run is in flight, another click on that block's button sends nothing and shows "Already starting". Hearth disables its button the same way.
- **Where it can be clicked:** only where Copy can, that is with picture select on (fullscreen, Claude Code 2.1.298 or newer, not over ssh).

### 3.3 The client

```
ants-terminal --claude-session <message-file> --remote-cwd <dir>
```

- **Finding the binary:** the plugin sets `resume` true only when `ANTS_TERMINAL_BIN` names an executable file, and runs that file. Ants exports `ANTS_TERMINAL_BIN` (the absolute path of the running executable, or under an AppImage the image named by `$APPIMAGE`, whose `AppRun` sets up the bundled libraries) into each new tab's environment through `buildChildEnvp` in `src/ptyhandler.cpp`. The Flatpak build leaves it out of its `flatpak-spawn --env=` arguments, because that path names a file inside the sandboxed build (§ 6).
- **What it does:** it reads the file (a file over § 3.4's `message_too_large` cap refuses before connecting), connects to the session socket (§ 3.4), sends one request, prints the reply, and exits. It starts no GUI, as `--remote` does. A refusal the client makes itself (a file over the cap, or one it cannot read) prints a line of the reply's refusal shape, `message_too_large` for the cap.
- **Exit codes:** 0 the tab opened; 2 refused, with the reply JSON on stdout; 3 no listener (the switch is off, or Ants is not running); 1 any other failure (the listener runs as another user, or sends no reply within 10 s).

### 3.4 The listener, inside Ants

New files `src/claudesessionrequest.{h,cpp}`, class `ClaudeSessionRequests`, one per `MainWindow`. Each attaches to the socket path through `ants::LocalSocketHub` (ANTS-5144), as `RemoteControl` does: the process has one listener, the hub picks the window that opens the tab, and closing one window leaves the listener to the others. The instances share one pending-file list and one `busy` timestamp, so § 5's bounds hold for the whole process.

- **Socket:** `$XDG_RUNTIME_DIR/ants-terminal-session.sock`, else `/tmp/ants-<uid>/ants-terminal-session.sock`. The parent directory and checks follow remote control's ANTS-1365 rule (0700 directory, `lstat`-checked socket).
- **Protocol:** one JSON line, `{"cmd":"claude-session","cwd":"<abs dir>","message":"<text>"}`. The reply is `{"ok":true,"tab":<index>}`, or `{"ok":false,"code":"<code>","error":"<text>"}`. A new tab whose shell did not start replies `shell_failed`, as remote control's `newTabReply` does.
- **Accepted:** `cmd` exactly `claude-session`. Any other `cmd` refuses `unknown_cmd` and does nothing.
- **Checks, in this order:**
  1. `bad_json`: the line does not parse.
  2. `bad_cwd`: `cwd` is not an absolute path to an existing directory.
  3. `empty_message`: `message` is empty.
  4. `message_too_large`: `message` is over 102,400 UTF-8 bytes. Claude receives the message as one argument, and Linux caps one argument at 128 KiB (`MAX_ARG_STRLEN`).
  5. `unsupported_shell`: the tab shell (`resolveShell` in `src/ptyhandler.cpp`) has a basename other than `bash`, `zsh`, `sh`, `dash`, `ksh`, `mksh` or `fish`; or it is `fish` and the socket path holds a `\`, which fish reads as an escape inside single quotes.
  6. `busy`: a request was accepted under 1,000 ms ago, or 8 message files are still pending.
- **On acceptance:**
  1. Write `message` to a new 0600 file in the socket's directory.
  2. Call `MainWindow::newTabForRemote(cwd, line)`, where `line` is exactly `claude -- "$(cat -- '<path>')"` plus a newline. The `--` keeps a message starting with `-` from reading as an option. `<path>` is single-quoted with each `'` written as `'\''`. The message text never goes through the PTY; only this line does.
- **Deleting the file:** when `ClaudeTabTracker` reports Claude running in that tab (the shell has already read the file by then), or 600 s after acceptance, or at Ants exit, whichever is first.
- **Running:** the listener runs only while `claude.reply_pages_enabled` is true. Turning the switch on or off starts or stops it at once, with no relaunch. Each window attaches or detaches when the key changes: the Settings dialog's window at step 4 of § 3.5's on sequence and at the end of its off sequence, the other windows in `MainWindow::onConfigFileChanged`. `LocalSocketHub::detach` keeps the server today, so the hub gains a release that closes the listener and removes the socket file when the last owner on the path detaches.

### 3.5 The Settings switch

A row in the Claude Code part of `SettingsDialog` (next to "Install Claude Code status-bar hooks"): a check box, "Draw Claude's answers as pages (Ants copy of Intelligent UI)", and a status line. It runs `claudeProgram()` (`src/claudesetup.cpp`) with `QProcess`, never blocking the GUI.

**Turning it on**, in this order:
1. `claude plugin marketplace add … --sparse …` (§ 3.1). If `claude plugin marketplace list --json` already lists `ants-terminal`, run `claude plugin marketplace update ants-terminal` instead.
2. Install `ants-intelligent-ui@ants-terminal`, or enable it if it is installed but disabled.
3. If `cc-intelligent-ui@razorback16` is installed and enabled, disable it and set `claude.reply_pages_disabled_upstream` to true.
4. Set `claude.reply_pages_enabled` to true and start the listener.

If step 1 or 2 fails, nothing after it runs and the switch returns to off. The original add-on is never turned off before the copy is installed, so a failure never leaves the user with neither. If step 3 fails, the status line says that both may draw each answer.

**Turning it off:** disable `ants-intelligent-ui@ants-terminal`. If that fails, stop there: the switch stays on and nothing else changes, because re-enabling the original would make both draw. Re-enable `cc-intelligent-ui@razorback16` only if `claude.reply_pages_disabled_upstream` is true, then clear it. Stop the listener and set `claude.reply_pages_enabled` to false.

**Status line:** the last command's result, plus the reminder "Running Claude sessions change after /reload-plugins or a restart."

### 3.6 Credit and licences

- The plugin folder keeps upstream's `LICENSE` unchanged and `THIRD-PARTY-NOTICES.md` with its vendored package licence files (cmarker MIT, mitex Apache-2.0, cetz and cetz-plot LGPL-3.0-or-later, fletcher MIT, oxifmt MIT OR Apache-2.0 and MIT-0, the VS Code theme values MIT, show-your-work MIT).
- Ants' `README.md` credits razorback16 and links the upstream repository.
- `packaging/debian/copyright` gains stanzas for `claude-plugins/ants-intelligent-ui/`, because a source package carries the folder: one for the folder under upstream's MIT, and one per vendored package or theme folder under the licence the first bullet gives it.

## 4. Invariants

- **INV-1** — The session socket exists only while `claude.reply_pages_enabled` is true, and turning the key on or off creates or removes it in a running Ants. *Test:* `tests/features/claude_session_request` toggles the key and checks the socket path each way. *Breaks when:* the listener starts at launch only (as remote control's does), or is not closed on off.
- **INV-2** — A request failing any § 3.4 check gets that check's code and opens no tab. When several checks fail, the first in § 3.4's order wins. *Test:* `tests/features/claude_session_request` sends one fixture per code, plus one failing both `bad_cwd` and `message_too_large` (expects `bad_cwd`), and counts tabs before and after. *Breaks when:* a check is skipped, reordered, or runs after the tab opens.
- **INV-3** — Any `cmd` other than `claude-session`, including the remote-control names `launch`, `new-tab` and `send-text`, refuses `unknown_cmd` and changes no tab. *Test:* `tests/features/claude_session_request` sends each name with otherwise valid fields. *Breaks when:* the listener reuses `RemoteControl`'s dispatch table.
- **INV-4** — The bytes written to the new tab's PTY are exactly `claude -- "$(cat -- '<path>')"` and a newline. The message's bytes never appear in them, and the file holds the message byte for byte. *Test:* `tests/features/claude_session_request` with a message holding `'`, `"`, `$(touch x)`, a backtick, a tab and a newline, and a socket directory path holding `'`. It checks the PTY bytes against the expected line and `cmp`s the file. *Breaks when:* the message is typed into the shell, or the path is not quote-escaped.
- **INV-5** — A message file is mode 0600, and is deleted on the first of: Claude seen in its tab, 600 s, Ants exit. *Test:* `tests/features/claude_session_request` reads the mode and drives each of the three with a fake clock and a fake tracker signal. *Breaks when:* the file is created with the umask's mode, or a deletion path is missing.
- **INV-6** — The client exits 0, 2 or 3 as § 3.3 states, and refuses a file over 102,400 bytes without connecting. *Test:* `tests/features/claude_session_request` runs the built binary against a live listener, a refusing request, no listener, and a 102,401-byte file with no listener (expects 2, not 3). *Breaks when:* the size check runs after connecting.
- **INV-7** — With `resume` false, `md.typ`'s output for a code block is identical to upstream 0.3.5's. With `resume` true, the same holds for every block but one whose language is `resume`: its header holds the new button left of Copy, and the probe reports a `resume` mark with its copy mark's `code`. `markResumeBlocks` changes no other block's language. *Test:* the plugin's `tests/code-sh-test.sh`, extended: it compiles one fixture both ways, and compiles the same fixture with upstream 0.3.5's `md.typ` (kept as a test fixture) on the same machine; both PNGs equal upstream's byte for byte, as the fixture holds no resume prompt; a second fixture holds one. `tests/resume.test.ts` drives `markResumeBlocks`. *Breaks when:* the header changes for non-Ants sessions, or the marks disagree.
- **INV-8** — A click on a `resume` target runs the client once. A second click on that block before the first run ends runs nothing. *Test:* a plugin test in `claude-plugins/ants-intelligent-ui/tests/` with a stub client that counts its runs. *Breaks when:* the in-flight guard is keyed per page instead of per block, or never cleared.
- **INV-9** — Turning the switch on never disables the original add-on before the copy is installed, and turning it off re-enables the original only when Ants disabled it. *Test:* `tests/features/claude_session_request` with a fake `claude` on `PATH` that logs its arguments and fails on demand at each step. It checks the log order and both config keys. *Breaks when:* step 3 runs before step 2, or off re-enables an add-on the user had turned off.
- **INV-10** — The plugin's `LICENSE` is upstream 0.3.5's, byte for byte: sha256 `d7cd5e8fda14f5d5b160671eeea80eb69efe5f54a644f2b8d588d52bc814458c`, which `UPSTREAM.md` records. *Test:* the `plugin_ants_intelligent_ui` ctest compares `sha256sum claude-plugins/ants-intelligent-ui/LICENSE` with the hash in `UPSTREAM.md` → equal. *Breaks when:* anyone edits the licence text or the copyright line.

## 5. RAM / build cost

- **Pending files:** at most 8 message files of at most 100 KiB each, in `$XDG_RUNTIME_DIR` (RAM-backed), so 800 KiB at most. Each expires within 600 s.
- **Listener state:** the pending-file list and one timestamp. Nothing grows.
- **Build:** two new source files join the main executable. The plugin is TypeScript and Typst that Claude Code runs; Ants builds none of it.
- **Repository size:** the copied folders total about 4.7 MB (`du -sh` of upstream's `render`, `tests`, `hooks`, `docs`, `skills`: 2.7M, 1.1M, 708K, 104K, 148K). No new library.

## 6. Out of scope

- **The button outside fullscreen mode:** excluded. The add-on's pictures take clicks only with picture select, and Copy is unclickable there too.
- **The Flatpak build:** excluded. Claude runs in the host shell, where the sandboxed client binary cannot be run, so `resume` stays false.
- **Shells other than § 3.4's list:** excluded. The line relies on `"$(…)"`, which those shells share (fish from 3.4).
- **A Plugins page listing what the repo publishes:** deferred to ANTS-7913.
- **Following upstream releases automatically:** excluded. Merging upstream fixes is a manual job, and `UPSTREAM.md` records the base version so it can be done.

## 7. Tests

- **Feature test:** `tests/features/claude_session_request/`. Covers INV-1 to INV-6 and INV-9. Label `features;fast`. Each test is first run red against source without the behaviour.
- **Plugin tests** (INV-7, INV-8, INV-10): a ctest entry, `plugin_ants_intelligent_ui` (label `plugin`), runs `sh tests/code-sh-test.sh` (INV-7) and `claude plugin test` on a copy of the plugin holding only `tests/resume.test.ts` (INV-8) and `tests/stream.test.ts` (ANTS-7925's live drawing). It skips them when `claude` or `typst` is missing. Its INV-10 hash check needs neither and always runs. The rest of the copied suite in `claude-plugins/ants-intelligent-ui/tests/` is a manual check after an upstream merge: on Linux some of upstream's own tests fail, so `UPSTREAM.md` records the baseline to compare against.
- **Manual check:**
  1. Turn the switch on and start Claude in an Ants tab in fullscreen.
  2. Ask for an answer with a code block and click "Resume in new session".
  3. A new tab opens in the same folder, and Claude starts with the block as its first message.
  4. Repeat with a block whose first line starts with `/` (a path). Record whether Claude takes it as a message or as a slash command; a slash command is a defect to file.

## 8. Reload

- **The plugin** runs inside each Claude Code session's own process. A change reaches a running session after `/reload-plugins` or a new session. No terminal relaunch.
- **The listener** runs inside the terminal, because opening a tab needs `MainWindow`. Its stop/start control is the Settings switch (`claude.reply_pages_enabled`), which takes effect at once.
- **The new Ants code** (listener, client option, environment variable, Settings row) needs a relaunch, as all code the terminal serves does. Tabs opened before the upgrade lack `ANTS_TERMINAL_BIN`, so they show no button (§ 3.3).

## 9. Cross-doc impact

- `README.md`: the "Why use it with Claude Code" section describes the switch and credits razorback16.
- `CHANGELOG.md`: one entry under `[Unreleased]`.
- `docs/subsystems.md` and `.indie-review/partition.json`: the two new source files and the plugin folder.
- `packaging/debian/copyright`: § 3.6.
- `PLUGINS.md` § Distribution: one line saying that Claude Code plugins come from this repo's marketplace, and that Ants Lua plugins are separate.

## 10. Alternatives considered (and rejected)

- **Ants draws the pages itself, in place:** rejected, because Ants cannot tell which cells hold which answer (§ 1 item 3).
- **An Ants side panel showing formatted answers:** rejected by the user. Answers would be formatted beside the terminal rather than in place.
- **Asking the author for a button extension point:** rejected by the user. Whether and when it lands is outside Ants' control.
- **Using remote control's `launch`:** rejected by the user. Remote control lets any local program type into running sessions, and is read once per run.
- **Typing the message into the new tab's shell:** rejected. Readline acts on a tab character (completion) and the line would be as long as the message. The file plus `cat` keeps the typed line short and fixed in shape.
- **Shipping the plugin inside Ants packages:** rejected by the user in favour of the GitHub marketplace (§ 2).

## 11. Open questions

- **Auto-update.** Claude Code pulls a new plugin version only when the marketplace is refreshed. The switch refreshes it each time it turns on. Whether Ants can turn on automatic refresh for the `ants-terminal` marketplace is not settled: `claude plugin marketplace add --help` lists no such option. Until it is, the user turns it on once in `/plugin`.
- **The `/iui` name.** If a user re-enables the original add-on by hand while the copy is on, both register `/iui`. The switch prevents that case; whether to rename the copy's command anyway is open.

## Cold-eyes loop log

[`docs/reviews/ANTS-7912-claude-reply-pages-plugin-loop-log.md`](../reviews/ANTS-7912-claude-reply-pages-plugin-loop-log.md)
