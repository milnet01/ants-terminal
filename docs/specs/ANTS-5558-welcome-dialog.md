# ANTS-5558 — A welcome dialog with one-click setup

**Status:** shipped in 0.7.112 (2026-09-30); review-contract loops 1 + 2 folded, cap reached.
**Kind:** feature.
**Source:** ROADMAP.md ANTS-5558 (user-request-2026-09-29; decisions recorded in the item's body and its 2026-09-29 note).
**Amended by:** ANTS-5744 (install Claude Code from the dialog: § 2.8, INV-11 to INV-14); ANTS-6708 (the hook pack: § 2.4 row 5, INV-16, INV-17).
**Composes with:** `tests/features/help_about_menu/spec.md` (the Help and Donate menus), `docs/standards/dialogs.md` (D1 to D6), ANTS-4932 (`ants-mcpd`), `packaging/shell-integration/README.md` (the OSC 133 hook).

**Layman:** The first time Ants Terminal opens, a window thanks the user, says briefly what the terminal can do, sets up the Claude Code extras and shell integration in one click each, and invites a donation.

## 1. Problem

Nothing greets a new user. Every setup step is buried: the two Claude Code hook installers sit on Settings → General (`SettingsDialog::installClaudeHooks`, `SettingsDialog::installClaudeGitContextHook`), registering `ants-mcpd` with Claude Code is a command the user types from the README, shell integration is three hand edits described in `packaging/shell-integration/README.md`, and no screen asks for support beyond the Donate menu.

## 2. Surface

### 2.1 When it appears

- **Automatically, once.** After the main window is first shown, `MainWindow` calls `welcome::maybeAutoShow(Config &, show)`: if the config key `ui.welcome_shown` is false or absent, it calls `show` and sets the key to true. An upgrading user whose config lacks the key sees it once too.
- **On demand.** Help gains `Show &Welcome...`, placed after `About &Qt...`. It opens a fresh dialog whether or not the key is set.
- The dialog is non-modal, heap-allocated with `WA_DeleteOnClose`, and shown with `show()`, `raise()` and `activateWindow()`; it never calls `exec()` or `setModal(true)`. That is `help_about_menu` Invariant 7's shape, adopted here for its Wayland reason.
- A second request while one is open raises the open one rather than making another.

### 2.2 Layout

One window, `WelcomeDialog`, built through `DialogChrome::install(this, themeName, true, "WelcomeDialog")` into `contentArea`, with its body in a `QScrollArea` (D1 to D6). Top to bottom:

1. **Thanks.** A heading welcoming the user and thanking them for using Ants Terminal.
2. **What it does.** A short grouped list of features: the terminal itself (tabs and splits, ligatures and images, search, command palette, themes, session restore, Lua plugins, the project audit) and, for Claude Code users, the live status bar, session and permission tools, Review Changes, and the Ants MCP toolkit.
3. **Set up with Claude Code** (§ 2.4). Shown only when Claude Code is detected; otherwise the install offer of § 2.8 takes its place.
4. **Shell integration** (§ 2.6).
5. **Support Ants Terminal.** A sentence saying donations keep the project improving, and three buttons: GitHub Sponsors (`https://github.com/sponsors/milnet01`), Patreon (`https://www.patreon.com/c/AntsProjectsHub`) and PayBru (`https://paybru.co.za/tip/ants-projects-hub`), each opened with `QDesktopServices::openUrl`.
6. A Close button (a plain `QPushButton`, as the About dialog uses).

Each setup row shows its current state beside its button: installed, partly installed, or not installed. The button reads "Install" or "Reinstall" to match. States are read when the dialog opens and again after each action.

**Previews.** A row that asks before writing shows a non-modal preview dialog owned by the welcome dialog. The module's writer is called only from the preview's accept handler.

The text is compiled in. The Donate menu gains a third item, `Tip via &PayBru...`, after the Patreon one, opening the same URL.

### 2.3 Where the setup code lives

A new module `src/claudesetup.{h,cpp}`, namespace `ants::claude_setup`, holds every setup action and its state read, as free functions with no widget or dialog in them:

```cpp
enum class State { Installed, Partial, Missing, Unavailable };
struct Status  { State state; QString detail; };
struct Outcome { bool ok; QString message; };
```

`SettingsDialog::installClaudeHooks`, `installClaudeGitContextHook` and their two `refresh...Status` functions become callers of this module: they keep their buttons, labels and message boxes, and the file work moves. Behaviour is unchanged, including the corrupt-file refusal (`rotateCorruptFileAside`), the `ConfigWriteLock` and the owner-only permissions. `WelcomeDialog` calls the same functions, so the two surfaces cannot drift. The source-scrape tests that anchor on those `SettingsDialog` bodies are re-pointed at `src/claudesetup.cpp` (§ 5).

### 2.4 The Claude Code actions

**Detection** (amended by ANTS-5744)**.** `cs::claudeProgram()`, new with ANTS-5744, returns `QStandardPaths::findExecutable("claude")`, else `$HOME/.local/bin/claude` when that file is executable, else empty. The second place is where § 2.8's installer puts it, and it may not be on the `PATH` Ants started with. Claude Code is present when `claudeProgram()` is not empty or `~/.claude.json` exists; only Claude Code writes that file, so a program Ants cannot find on its `PATH` still counts once it has run. `~/.claude` does not count: Ants' SessionStart hook creates it at startup, and § 2.8's installer creates it before downloading. Read on each open.

Five rows:

1. **Status-bar hooks.** `installStatusHooks()` / `statusHooksStatus()`: the moved `installClaudeHooks` work.
   - This row's script and row 3's go in the folder `config.json` is in, so both follow `XDG_CONFIG_HOME` (ANTS-6022). An entry whose whole command is either script in another `ants-terminal/hooks` folder keeps working: the row reads `Installed` and names that folder, and the start-up refresh updates that copy of the forwarder. A command with anything more is the user's own. Install points the entry at the current folder and leaves the old file, which running Claude Code sessions still call. *Test:* the `ClaudeSetup.Ants6022*` tests.
2. **Connect Ants MCP to Claude Code.** `registerMcp()` / `mcpStatus()`.
   - The command registered is `$APPIMAGE --mcpd` when the environment names an AppImage: the AppImage bundles `usr/bin/ants-mcpd`, and its `AppRun` routes `--mcpd` to it. Otherwise it is the `ants-mcpd` beside the running binary, else on `PATH`, found with `mcpd::locateBinary(QString(), appDir)`, which skips the registered-command step. None found: the row's state is `Unavailable` with the reason, and its button is disabled.
   - It runs `claude mcp add --scope user ants -- <command...>` through `QProcess` with an argv list, never a shell. `--scope user` is required: the default scope is per project, and Ants reads the user scope's `mcpServers.ants.command` in `~/.claude.json`.
   - Registered with the command and arguments this build would register: `Installed`. Registered with anything else, including a command that no longer exists: `Partial`, and the button moves the registration to this build. Re-registering runs `claude mcp remove --scope user ants` first, because `add` refuses an existing name.
   - A per-project registration named `ants` (`projects.<dir>.mcpServers.ants` in `~/.claude.json`, which the README's old command created) wins over the user one in its project. The row's detail says how many exist; the dialog does not remove them.
   - The commands run in turn without blocking the dialog; the button is disabled until they finish, and each gets 30 s. A non-zero exit shows the command's stderr and runs no later command. Success says the toolkit reaches Claude Code sessions started from then on, and running ones after `/mcp` reconnects.
   - `mcpd`'s file-local `registeredCommand` becomes a declared function in `mcpdversion.h` returning the command and its `args`. A new `mcpd::locateLaunch(claudeJsonPath, appDir)` returns a program and its args: the registration's args when the registered command is the program chosen, none when a fallback is. The About dialog's version query runs `<program> <args...> --version`, so an AppImage registration is asked `$APPIMAGE --mcpd --version` rather than starting the terminal.
   - The `claude` this row runs is `cs::claudeProgram()` (ANTS-5744: `claudeCodeDetected`, `mcpStatus` and `registerMcp` change from `findExecutable` to it). Claude Code detected but `claudeProgram()` empty: this row is `Unavailable`, "the claude program was not found".
3. **Git-context hook.** `installGitContextHook()` / `gitContextStatus()`: the moved `installClaudeGitContextHook` work.
4. **Ants notes in CLAUDE.md** (optional). `installClaudeMdNote()` / `claudeMdNoteStatus()` / `removeClaudeMdNote()`.
   - The button first shows the exact text to be written and the file path, and writes nothing unless the user confirms.
   - The note sits between the lines `<!-- ants-terminal:begin -->` and `<!-- ants-terminal:end -->` in `~/.claude/CLAUDE.md`, created if absent. A second install replaces the block in place. Remove deletes the block and every Ants marker, a stray one included; every other byte is kept. A marker without its partner reads as partly installed.
   - The note is a few lines: that Ants Terminal's MCP tools are available as `mcp__ants__*`, that they are usually cheaper than raw file reads and searches, and that `session_orient` is the first call. The automatic SessionStart orientation hook (`ants::mcp_orientation::install`) stays the default route and is untouched.
5. **The Ants hook pack** (ANTS-6708). `installHookPack()` / `hookPackStatus()`, also a Settings button.
   - The pack is `hooks/` in the source tree. Every package and the AppImage install it under `share/ants-terminal/claude-hooks/`. `defaultHookPackDirs()` searches there beside the binary, then under `/usr/local` and `/usr`.
   - Install copies each `ants-*.sh` and `_common.sh` into `~/.claude/hooks/`. It merges into `settings.json` what `tools/install-hooks.sh` merges: the `ants_hooks_pack_v1` key, and each pack hook not already on its event. The user's other hooks and keys are kept.
   - The status names every `settings.json` hook whose script file is missing, whoever installed it. With no pack in this install and nothing missing, it is `Unavailable`.

### 2.5 Reload

The dialog is built on every open, so every state it shows is read fresh. Its text ships with the build. It adds no call into `MainWindow` from the MCP verb layer.

### 2.6 Shell integration

`installShellIntegration()` / `shellIntegrationStatus()`, in the same module.

- **Shell.** The basename of `$SHELL`: `bash` or `zsh`. Anything else is `Unavailable`, "supported for bash and zsh".
- **Script.** The first existing of `<appDir>/../share/ants-terminal/shell-integration/ants-osc133.<shell>`, then `/usr/local/share/...` and `/usr/share/...`. None found is `Unavailable`, "the shell-integration scripts are not in this install". The search list is a parameter of `shellIntegrationStatus` and `installShellIntegration`, defaulting to that order, so a test can point it at a fixture directory. Under an AppImage the found script is inside a mount whose path changes each launch, so it is copied to `~/.local/share/ants-terminal/shell-integration/` and the copy is sourced; a reinstall refreshes the copy.
- **What it writes,** after the user confirms a preview naming each file (amended by ANTS-6441, `docs/specs/ANTS-6441-osc133-key-file.md` § 4.5):
  - The key file, `osc133KeyFilePath()`, at mode 0600: 64 hex digits. The key is the key file's, else an old `~/.profile` / `~/.zshenv` block's, else new from `QRandomGenerator::system()`, so a reinstall never changes a working key. The preview names the file, not the key.
  - To `~/.bashrc` or `~/.zshrc`: `[ -f <script> ] && source <script>`, inside `# >>> ants-terminal shell integration >>>` and `# <<< ants-terminal shell integration <<<` lines. A block already present is replaced, and every byte outside the block is kept.
  - An old key block in `~/.profile` / `~/.zshenv` is removed, keeping every byte outside it.
- **Status.** The key file holds a key, the rc block is present, the sourced script exists and no old profile block remains: `Installed`. Any of those present otherwise: `Partial`. None: `Missing`.
- Success says new tabs pick up the key and the source line takes effect in a new shell.

### 2.7 Alternatives

- **Welcome text in a data file the dialog re-reads.** Rejected: the app has no lookup for shipped data files yet, and the text changes only with a release, which replaces the binary anyway.
- **Calling the `SettingsDialog` installers from the welcome dialog.** Rejected: they are private, report through their own message boxes, and write status into that dialog's labels.
- **Writing `~/.claude.json` directly instead of running `claude mcp add`.** Rejected: that file belongs to Claude Code, which rewrites it while running; its own command is the supported writer.
- **Installing Claude Code through the system package manager** (Anthropic's signed zypper, apt and dnf repositories). Rejected by the user, 2026-10-16: it asks for a password, does not update itself, and covers only some distributions.
- **Running the installer in a hidden `QProcess`.** Rejected: the user would not see its progress or the sign-in, and under Flatpak it would need its own host routing. A tab gives both.

### 2.8 Installing Claude Code (ANTS-5744)

When Claude Code is not detected, an **Install Claude Code** button (`welcomeInstallClaudeButton`) stands where the setup section would be, with a note (`welcomeClaudePlanNote`): "Claude Code needs a paid Claude plan, such as Pro, Max or Enterprise, or an Anthropic API account. It does not work with the free plan."

- **The command** is `ants::claude_setup::claudeInstallCommand()`, one line valid in bash, zsh and fish:

```sh
curl -fsSL https://claude.ai/install.sh | bash && ~/.local/bin/claude
```

  Anthropic's installer puts `claude` in `~/.local/bin` without a password, and Claude Code then updates itself. The second half starts Claude Code for its one-time sign-in.
- **Preview first.** The button opens a § 2.2 preview showing the URL and the whole command, worded for a command that runs rather than a file write: "This is what will run in a new tab:", with an **Install** button. Accepting it is the only path that runs anything. Choosing installer and sign-in tab were the user's decisions, 2026-10-16.
- **It runs in a new tab.** On accept the dialog calls `Options::openInstallTab(command)`. `MainWindow::showWelcome` binds that to `newTabForRemote(QString(), command + "\n")`, which opens a tab and types the line into the user's shell. Ants does not download or run the script itself. Under Flatpak the tab's shell already runs on the host (`src/ptyhandler.cpp`), so Claude Code lands on the host. Seeing and running that host install from inside the sandbox is ANTS-5745's; until it ships, a Flatpak dialog may keep offering the install after it has succeeded.
- **The dialog notices the install.** `Options` replaces `bool claudeDetected` with `std::function<bool()> detectClaude`, and gains `std::function<void(const QString &)> openInstallTab`. `WelcomeDialog::detect()` binds `detectClaude` to `cs::claudeCodeDetected`; tests inject their own. The dialog calls it at construction and on each `QEvent::WindowActivate`. When it turns true, the install button and note hide, the setup section shows, and every setup row re-reads its state. An empty `detectClaude` counts as not detected; an empty `openInstallTab` disables the install button.
- **Trust boundary.** The script comes over HTTPS from the URL Anthropic publishes. Defence: nothing runs until the user accepts a preview naming that URL and the full command, and it runs unprivileged in a tab the user can watch.

## 3. Invariants

- **INV-1** — The dialog opens automatically once: with `ui.welcome_shown` false or absent, `welcome::maybeAutoShow` calls its `show` callback and the key becomes true; with it true it does not. `MainWindow` calls it from its first show. Broken by showing it on every launch, or never. *Test:* `WelcomeFirstRun.AutoShowOnceThenLatched` calls `maybeAutoShow` twice against a temporary config with a counting callback: one call counted, and the key reads true; a source check asserts `MainWindow`'s first-show path calls it.
- **INV-2** — Help carries `Show &Welcome...` after `About &Qt...`, and it opens the dialog however the key is set. Donate stays the last menu. Broken by a Help block missing the action, or a Donate menu added before Help. *Test:* `WelcomeDialog.HelpMenuActionOpensIt` extends the `help_about_menu` source checks: the action string inside the Help block, after the About Qt one, and `addMenu(tr("&Donate"))` still after `addMenu("&Help")`.
- **INV-3** — The dialog is built by `DialogChrome::install` with `resizable` true and size key `"WelcomeDialog"`, its body is in a `QScrollArea`, and it is opened without `exec()` or `setModal(true)`. Broken by a fixed-size or modal dialog. *Test:* `WelcomeDialog.ChromeAndNonModal` constructs it offscreen and asserts the `QScrollArea` child and `isModal()` false; a source check asserts the `DialogChrome::install` call with that key and no `exec(` in `welcomedialog.cpp`.
- **INV-4** — *Amended by ANTS-5744: the hint line is now § 2.8's install button and note.* The Claude Code section is shown only when Claude Code is detected. Broken by detection ignored in either direction. *Test:* `WelcomeDialog.ClaudeSectionFollowsDetection` constructs the dialog with detection injected false, then true, and asserts the section's visibility and `welcomeInstallClaudeButton`'s.
- **INV-5** — The moved hook installers behave as before: under a temporary `HOME`, `installStatusHooks()` writes all seven events and a second run adds no duplicate; a `settings.json` that does not parse is copied aside by `rotateCorruptFileAside` and left unwritten; `installGitContextHook()` adds one `UserPromptSubmit` entry, once. Broken by the move changing what is written. *Test:* `ClaudeSetup.HookInstallersIdempotentAndRefuseCorrupt`.
- **INV-6** — `registerMcp` runs `claude mcp add --scope user ants -- <command...>` as an argv list, with `<command...>` `$APPIMAGE --mcpd` when `APPIMAGE` is set, else the located `ants-mcpd`; it runs `claude mcp remove --scope user ants` first when a registration exists. `mcpd::locateLaunch` carries the registration's args only when the registered command is the program it returns, and the About query runs `<program> <args...> --version`. Broken by a shell string, a missing `--scope user`, the wrong command under an AppImage, or an About query that drops `--mcpd`. *Test:* `ClaudeSetup.McpRegistrationArgv` calls the argv builder with each case, and `locateLaunch` with an executable `$APPIMAGE --mcpd` registration (args kept) and with a registration whose command is missing (the sibling binary, no args).
- **INV-7** — The CLAUDE.md note lives between its markers: installing twice leaves one block, remove leaves no marker, a stray one included, and every other byte outside the block is unchanged in both. Broken by appending a second block or rewriting the user's text. *Test:* `ClaudeSetup.ClaudeMdNoteBlockIsReplacedNotAppended` works on a temporary file holding user text above and below; `ClaudeSetup.Ants7117StrayMarkerIsPartialAndRemoveClearsIt` removes a pair and a stray marker and checks the status reads Partial before and Missing after.
- **INV-8** — Shell integration writes the key file at 0600 and its rc block idempotently, and keeps an existing key (ANTS-6441): a reinstall leaves one rc block and the same key; an old profile block's key moves into the key file and the block goes; bytes outside the blocks are unchanged; an unsupported shell or a missing script yields `Unavailable` and writes nothing. A key file that cannot be written whole keeps the old key (`ClaudeSetup.Ants8082AFailedKeyWriteKeepsTheKey`). Broken by appending on every click, regenerating the key, or writing when unavailable. *Test:* `ClaudeSetup.ShellIntegrationBlocksAndKey` under a temporary `HOME`, with the search list pointed at a fixture directory, with `SHELL` set to bash, then to `fish`; with `APPIMAGE` set, the sourced path is the per-user copy.
- **INV-9** — Nothing is written by the CLAUDE.md or shell-integration buttons until the user accepts the preview. Broken by writing on click. *Test:* `WelcomeDialog.ConfirmBeforeWriting` clicks each button under a temporary `HOME`, the shell search list pointed at a fixture directory: the target files are unchanged while the preview is open, and written after it is accepted.
- **INV-10** — The dialog and the Donate menu each offer all three donation links, and the Donate menu keeps `Sponsor on &GitHub...` first. Broken by a missing link. *Test:* `WelcomeDialog.DonationLinks` asserts the three URLs in the dialog's buttons and in `setupDonateMenu()`, with the GitHub action before the other two.

- **INV-11** — With Claude Code not detected, the install button and the plan note show; the note names a paid plan and says the free plan does not work. With it detected, neither shows. Broken by a missing note, or the offer shown to someone who has Claude Code. *Test:* `WelcomeDialog.InstallOfferAndPlanNote` constructs the dialog with detection false, then true, and reads `welcomeInstallClaudeButton` and `welcomeClaudePlanNote`: visible with text containing "paid" and "free plan", then both hidden.
- **INV-12** — The install command reaches `openInstallTab` only after the preview is accepted, once, and equal to `claudeInstallCommand()`, which is the § 2.8 line. Broken by running on click, running twice, or a different command. *Test:* `WelcomeDialog.InstallRunsOnlyAfterPreview` clicks the button with a recording `openInstallTab`: nothing recorded while the preview is open; one entry, equal to the § 2.8 line, after accept.
- **INV-13** — Activating the dialog re-reads detection and swaps the install offer for the setup section once Claude Code is found. Broken by reading detection only at construction. *Test:* `WelcomeDialog.ReDetectsOnActivate` gives `detectClaude` a flag that starts false, sets it true, sends `QEvent::WindowActivate`, and expects the setup section visible and the install button hidden.
- **INV-14** — `MainWindow::showWelcome` binds `openInstallTab` to `newTabForRemote` with the command and a trailing newline. Broken by binding nothing, which leaves the button doing nothing. *Test:* `WelcomeDialog.MainWindowOpensInstallTab`, a source check on `showWelcome` in `src/mainwindow.cpp`.
- **INV-15** — A `~/.claude` that Claude Code did not create does not count as Claude Code. Broken by detection that reads the folder, which hides the install offer on every fresh machine. *Test:* `ClaudeSetup.DetectionIgnoresAFolderClaudeCodeDidNotCreate` runs under an empty `PATH` and temporary HOME: not detected after `mcp_orientation::installAt` and after `~/.claude/downloads` appears; detected with `~/.claude.json`, and with an executable `~/.local/bin/claude`.
- **INV-16** — `installHookPack` copies every pack script, executable, and writes the same `hooks` object `tools/install-hooks.sh` writes from the same starting file. A second run leaves `settings.json` byte-identical. A pack registration whose matcher or hook settings differ is written again; the outcome names it, and `settings.json.ants-backup` keeps the old file. A user's hook on a shared event, and other keys, are kept. An unreadable pack script or a failed backup stops the install with the old file intact, and an AppImage install removes `ants-mcpd.path` (`HookPackInstall.Ants8082FailuresKeepTheOldFiles`). A `settings.json` that does not parse is left unwritten. The pack is in `CMakeLists.txt`'s install rules and the openSUSE file list, and the welcome dialog and Settings both offer it. Broken by a table that drifts from the script, a dropped user hook, or a package without the pack. *Test:* `HookPackInstall.Inv16CopiesPackAndMatchesInstallScript`, `HookPackInstall.Inv16RefusesCorruptSettings`, `HookPackInstall.Inv16PackShipsAndBothSurfacesOfferIt`, `HookPackInstall.Ants6094ChangedRegistrationIsRewritten`.
- **INV-17** — `hookPackStatus` is `Missing` before an install and `Installed` after. A changed pack registration is not `Installed`. It is `Partial` naming a deleted pack script, or any other hook whose script is gone. It is `Unavailable` with no pack and nothing missing. Broken by a status that reads `settings.json` alone, which reports a reinstalled machine as set up. *Test:* `HookPackInstall.Inv17StatusFlagsMissingScripts`.
- **INV-18** — Registering runs `claude` in the background: the click returns at once, the button stays disabled until the commands finish, `remove` runs before `add`, and a failure shows its stderr and stops the chain. Broken by waiting on the process from the click handler, which freezes the dialog for up to 30 s per command. *Test:* `WelcomeDialog.Ants7387McpRegistrationDoesNotBlock` clicks the row with a stub `claude` that sleeps 1 s, then with one that fails.

A status also reports a moved hook copy running beside the installed one. A
registration that fails after its `remove` puts the old one back. An
AppImage's script copy that differs from the bundled one is `Partial`. zsh's
`.zshrc` is the one under `ZDOTDIR` when that is set (ANTS-8073).

## 4. RAM / build cost

The dialog exists only while open. One new translation unit for the dialog and one for the setup module, both in the main application's sources.

## 5. Tests

`tests/features/welcome_dialog/` holds this spec's tests in an existing GUI bundle.

| INV | Covered by |
|---|---|
| INV-1 | `WelcomeFirstRun.AutoShowOnceThenLatched` |
| INV-2 | `WelcomeDialog.HelpMenuActionOpensIt` |
| INV-3 | `WelcomeDialog.ChromeAndNonModal` |
| INV-4 | `WelcomeDialog.ClaudeSectionFollowsDetection` |
| INV-5 | `ClaudeSetup.HookInstallersIdempotentAndRefuseCorrupt` |
| INV-6 | `ClaudeSetup.McpRegistrationArgv` |
| INV-7 | `ClaudeSetup.ClaudeMdNoteBlockIsReplacedNotAppended` |
| INV-8 | `ClaudeSetup.ShellIntegrationBlocksAndKey` |
| INV-9 | `WelcomeDialog.ConfirmBeforeWriting` |
| INV-10 | `WelcomeDialog.DonationLinks` |
| INV-11 | `WelcomeDialog.InstallOfferAndPlanNote` |
| INV-12 | `WelcomeDialog.InstallRunsOnlyAfterPreview` |
| INV-13 | `WelcomeDialog.ReDetectsOnActivate` |
| INV-14 | `WelcomeDialog.MainWindowOpensInstallTab` |
| INV-15 | `ClaudeSetup.DetectionIgnoresAFolderClaudeCodeDidNotCreate` |
| INV-16 | The three `HookPackInstall.Inv16*` tests and `HookPackInstall.Ants6094ChangedRegistrationIsRewritten` in `tests/features/hook_pack_install/` |
| INV-17 | `HookPackInstall.Inv17StatusFlagsMissingScripts` |
| INV-18 | `WelcomeDialog.Ants7387McpRegistrationDoesNotBlock` |

The source-scrape tests anchored on the moved `SettingsDialog` bodies keep what each protects, and each check follows the text it reads: file work to `src/claudesetup.cpp`, button wiring and message boxes staying in `settingsdialog.cpp`. Where the move changes the text's form, the pattern changes with it — `settings_parse_failure_mirror`'s "`return;` after the rotation" becomes the module's early return of a failed `Outcome`. The tests: `hook_events_wired`, `claude_git_context_hook` (`test_installer_grep.cpp`, `test_script.sh`), `git_optional_locks`, `concurrent_writer_lock`, `persistence_post_rename_chmod`, `settings_parse_failure_mirror` and `secureio_configbackup_split`.

## 6. Cross-doc impact

- `README.md` "Getting started" says the MCP helper is not in a released package. The release workflow installs the whole tree into the AppImage (`cmake --install`), so it ships `ants-mcpd` and the shell-integration scripts. The README section gains the welcome dialog as the way to connect, the stale claim is corrected, and its command gains `--scope user`.
- `tests/features/help_about_menu/spec.md` gains the Help item and the third Donate item.
- ANTS-5744: `README.md` "Getting started" says the welcome dialog can install Claude Code, and that it needs a paid plan.
- The About dialog's Ants MCP line reads the registration's args as § 2.4 says, which changes how it queries an AppImage registration.
- `docs/subsystems.md` and `.indie-review/partition.json` list `src/welcomedialog.{h,cpp}` and `src/claudesetup.{h,cpp}`.

## Cold-eyes loop log

The rows are in [`../reviews/ANTS-5558-welcome-dialog-loop-log.md`](../reviews/ANTS-5558-welcome-dialog-loop-log.md).
