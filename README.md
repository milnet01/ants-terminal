# Ants Terminal

<p align="center">
  <img src="assets/ants-terminal-128.png" alt="Ants Terminal Icon" width="128" height="128">
</p>

<p align="center">
  <strong>A fast, modern terminal that makes Claude Code cheaper and easier to use.</strong>
</p>

<p align="center">
  <a href="#what-is-this">What is this?</a> &bull;
  <a href="#why-use-it-with-claude-code">Why use it with Claude Code</a> &bull;
  <a href="#install">Install</a> &bull;
  <a href="#getting-started">Getting started</a> &bull;
  <a href="#settings">Settings</a> &bull;
  <a href="#for-developers">For developers</a>
</p>

<p align="center">
  Version <strong>0.7.118</strong> ·
  <a href="CHANGELOG.md">What's new</a> ·
  <a href="ROADMAP.md">What's planned</a>
</p>

<p align="center">
  <img src="docs/screenshots/01-main-terminal.png"
       alt="Ants Terminal with a Claude Code session adding a command to a small project. The bottom bar shows that Claude is editing, which model it uses, and how full its memory is"
       width="900">
</p>

<p align="center">
  <img src="docs/screenshots/ants-terminal-demo.gif"
       alt="Ants Terminal opens with a plain prompt, lists source files, then prints the words colour and Unicode in green, blue and magenta with a tick, a lambda and a sparkle"
       width="900">
  <br><sub>Recorded with <a href="https://github.com/milnet01/demoreel">demoreel</a>
  on a private virtual screen.</sub>
</p>

---

## What is this?

A **terminal** is the window where you type commands to your computer. Ants
Terminal is a fast, good-looking one for Linux — but its real party trick is
that it works hand-in-hand with [Claude Code](https://claude.ai/claude-code),
Anthropic's AI coding assistant, to **save you money** and make sessions
smoother.

It's built from scratch, and the only thing it needs to run is Qt6 (a
graphics toolkit most Linux desktops already have), so it's quick and light.
Its tools for Claude run **on your own machine** and send none of your
files anywhere unless you connect an AI service.

Ants Terminal is an independent project. It is not made by, affiliated with
or endorsed by Anthropic, the maker of Claude Code.

## Why use it with Claude Code

Claude Code charges by the **token** — think of a token as a small chunk of
text it reads or writes. Every time Claude runs a command to look something
up (checking what changed in your code, searching files, reading a long
to-do list), it reads all that output, and you pay for it.

Ants Terminal answers a lot of those questions **itself** and hands Claude a
short, tidy summary instead of a wall of text. Less text read means fewer
tokens spent. Three things make that happen:

- **A built-in toolkit Claude can use.** 93 ready-made tools that answer
  Claude's common questions directly — often saving thousands of tokens per
  question (more below).
- **A cheat-sheet for Claude.** When a Claude session starts in an Ants tab,
  Ants hands Claude a short note pointing it at those tools, so it uses them
  instead of the expensive long-hand commands. (You can turn this off in
  Settings.)
- **A live view of what Claude is doing.** The bar along the bottom shows
  Claude's status (thinking, editing, searching…) at a glance, and you can
  browse and resume past Claude sessions without leaving the terminal.

### The built-in toolkit, in plain terms

Each tool replaces a slow, token-hungry command with one quick answer:

| Instead of Claude… | …it just asks for |
|---|---|
| scrolling back to re-read command output | the recent output, errors, or last command |
| looking through old tabs to see what failed | recent commands in this project and the last lines of each failure (`command_history`) |
| searching your whole project with `grep` | matching lines, a file's outline, where a function is defined/used |
| running several `git` commands | your branch, recent commits, and changes in one go |
| reading a giant to-do / roadmap file | only the items it needs |
| re-running builds and tests to read the logs | the latest build/test results |
| running a pile of code-quality checkers by hand | one combined report |
| reading a whole spec to learn the rules | just that spec's checklist |

You don't have to memorise any of this — Claude picks the right tool on its
own once Ants Terminal is connected (see [Getting started](#getting-started)).
A small counter in the bottom bar keeps
a running total of what the tools have saved you this session.

### Living alongside Claude

- **See its status** — the bottom bar shows what Claude is up to right now,
  plus how full its memory ("context") is getting. Click that meter to see
  what fills it. Ants warns you when a chat is nearly full, and when Claude
  does the same thing over and over and gets nowhere.
- **See which model it's using** — a small badge shows the Claude model
  and how hard it's set to think, for the tab you're looking at.
- **Choose the model for new chats** — click that badge to pick a model and
  effort for this project, or for every project until a time you choose.
- **Know when it needs you** — each Claude tab carries a coloured dot. Red
  means Claude is waiting for your answer. View → Tab List Panel shows your
  tabs as a list down the side, coloured the same way.
- **Watch its helpers** — View → Claude Panel shows a card for each helper
  agent Claude is running in the background, with what it is doing right now.
- **Look back at its drawings** — while the panel is on, its Drawings page keeps
  the diagrams Claude draws in the tab until you close it. This needs a plugin
  that draws Claude's diagrams as pictures, such as cc-intelligent-ui.
- **Allow or refuse from the desktop** — when Claude asks for permission in a
  tab you aren't looking at, the desktop notice shows what it wants to run,
  with Allow, Deny and Open Tab. Allow is there only for a shell command that the
  notice can show in full. (Needs the Claude Code hooks from Settings. Not in the
  Flatpak version.)
- **See who is waiting for you** — the panel's Waiting page lists every tab
  in the window whose Claude is waiting on you, and what for. Click one to go
  there, or click an answer such as **Yes** or **As you recommend** to reply
  without leaving your tab.
- **Keep notes for Claude** — on the panel's Notes page, write what Claude should
  always do in this project. Claude reads it with your next message, in every
  chat you start in an Ants tab, and again when you change it. (Not in the
  Flatpak version.)
- **See what it was allowed to do** — right-click a tab and choose Claude
  Permission History for every permission Claude asked for, and the answer.
- **Run two Claude sessions on one project** — File → New Claude Session on Its Own Branch gives the second session a separate folder. Merge the work or keep it separate when you finish.
- **Start each session up to date** — a session you start in an Ants tab is
  named after its project, and Claude Code updates itself first. (You can
  turn the update off in Settings.)
- **Browse & resume sessions** (Ctrl+Shift+J) — every Claude project and
  session, in one window. **Resume** picks up the session you choose,
  **Continue** picks up the latest one, and **Fork** starts a copy of it, so
  the original stays as it was.
- **Choose what Claude may run without asking** (Ctrl+Shift+L) — edit the
  project's allowlist in a window instead of a settings file.
- **See what changed before you keep it** — when your project uses git, a
  **Review Changes** button in the bottom bar shows what's changed in its
  files, in one coloured view. Right-click a changed line to write what is
  wrong with it, then give all your comments to Claude in one message.
  Click **Keep** or **Undo** beside each block, or undo everything you
  haven't kept. Ants saves a copy first. **Put It Back** restores what you
  just undid.
- **Notice a failed check** — for a project on GitHub, the bottom bar says how
  the branch's latest automatic checks went, in red when they failed. Click it
  to see why. This uses GitHub's `gh` command-line tool.
- **Paste a screenshot** (Ctrl+Shift+V) — it's saved automatically and the
  file path is dropped into the prompt, so you can paste-and-send an image
  to Claude in one move.
- **Give Claude a password or key it never sees** — Claude can ask for one. A
  small window opens, you type it there, and Ants saves it in the project's
  `.env` file and tells git to leave that file out. Claude is told only its
  name.
- **Keep passwords and keys out of Claude's sight** — if one shows up in a
  command's output, a file or your message, Claude sees a placeholder instead.
  When Claude uses the placeholder in a command, the command gets the real
  value. Ants knows the values in your project's `.env` files and the usual
  kinds of key. It guards against accidents, so some things get past it: a
  value in a picture, one split up or encoded, a `.env` file in another folder,
  a session started outside Ants or with `claude -p`, and Ants under Flatpak. A
  very long output is also kept in full in a file on your computer. You can
  turn it off in Settings → Preferences → General.
- **Follow the plan** — when a project has a to-do list in a file named
  `ROADMAP.md` ([the format](docs/standards/roadmap-format.md)), a **Roadmap**
  button in the bottom bar opens it in a searchable window. Items line up in tidy
  columns, you can filter by status and kind of work, and it remembers which
  sections you had open in each project.
- **See what Claude left running** — a **Background Tasks** button in the
  bottom bar lists the commands Claude started in the background.
- **Read Claude's answers as pages** — turn on *Draw Claude's answers as
  pages* in Settings → Preferences → General. Claude's answers then show as formatted
  pages, with tables, maths and drawings. Each code block gets a **Resume in
  new session** button that opens a new tab with a fresh Claude working on
  that block. The drawing is Ants' copy of
  [Intelligent UI](https://github.com/razorback16/cc-intelligent-ui) by
  razorback16; see [its folder](claude-plugins/ants-intelligent-ui/).
- **Add a ready-made way of working** — turn on
  *Add the Claude Code workflow pack* in Settings → Preferences → General. It gives Claude
  Code skills that write, test, document and check code with a check at each
  step, plus standards and a starter layout for new projects. It makes tasks
  use noticeably more tokens: Ants warns you before it installs anything, and
  the [pack's README](share/ants-terminal/claude-workflow/plugins/ants-workflow/README.md)
  lists each skill's cost.

> Power users: the tools are [Model Context Protocol](https://modelcontextprotocol.io)
> tools in the `mcp__ants__*` namespace. An optional set of Claude Code hooks
> (small scripts Claude Code runs at set moments) reminds Claude to use them.
> Install it from the welcome window or Settings → Preferences; it needs `jq`. Most of
> it acts only in folders that contain an empty file named `.ants-project`.
> [hooks/README.md](hooks/README.md) says what each script does.

## It's also a great terminal

Even with Claude out of the picture, it's a fast, capable terminal:

- Opens your normal shell (bash, zsh, …) with full colour and Unicode, and
  handles full-screen programs like `vim`, `htop`, and `less`.
- **Programming-font ligatures** — pairs like `!=` and `=>` drawn as one
  neat symbol — plus italics, fancy underlines, and emoji.
- **Inline images** — show pictures and charts right in the terminal.
- **Find things fast** — search everything on screen and in the
  scrollback, the earlier output you can scroll up to (Ctrl+Shift+F). A
  command palette runs any action (Ctrl+Shift+P), and a "hint mode" opens any
  link or file path on screen with a keypress (Ctrl+Shift+G).
- **Click links and file paths** to open them.
- **Split a tab into panes** (Split menu), and type into every pane of that
  tab at once with Broadcast Input (Ctrl+Shift+I).
- **Work with past commands** — jump between prompts (Ctrl+Shift+Up and
  Down), copy the last command's output (Ctrl+Alt+O), or run it again
  (Ctrl+Alt+R). This needs shell integration, which the welcome window sets
  up for bash or zsh. Jumping also finds what you asked Claude Code, which
  needs no setup.
- **Remember commands across tabs** — with shell integration, Ants saves
  commands and the last few lines of failed commands on this computer.
  Start a command with a space to leave it out. Settings → Terminal lets you
  turn this off or forget the saved commands.
- **Give a command's output to Claude** — right-click a finished command in a tab
  and choose Give Output to Claude. Your chat gets one short line naming a file
  with the output, so long output is not pasted in. Add your question and send.
- **See what a program is doing** — a program can put a dot on its tab: blue
  while it works, red when it needs you, green when it is done. It must send the
  code for that ([OSC 7501](docs/escape-sequences.md)), and your own scripts can.
- **Tell tabs apart** — View → Give Each Tab a Different Colour, or
  right-click a tab to rename it, pick its colour or close it.
- **Save your SSH connections** — File → SSH Manager.
- **Keep a record** — record a session (Ctrl+Shift+R), log each tab to its
  own file, or export the scrollback as text or HTML (Settings menu).
- **Handy editors** — a pop-out box for writing long multi-line commands,
  and a saved-snippets library for ones you reuse.
- **Remembers your session** — your tabs and what was in them come back
  next time you open it.
- **Looks the way you like** — 11 built-in colour themes,
  [save, try and share your own themes](docs/themes.md), adjustable see-through background,
  and optional automatic dark/light switching.
- **Plugins** — extend it with small Lua scripts ([PLUGINS.md](PLUGINS.md)).
- **Start a project from a template** — File → New Project copies a starter
  project, or a folder of your own, fills in the name and makes the first
  commit. Claude is not used.
- **Run a project's everyday steps** — Tools → Workflow builds and tests the
  project, adds to its roadmap and changelog, changes its version number and
  runs its release script. Claude is not used.
- **Built-in code checker** — Tools → Project Audit checks your project and
  shows the results in one place. Some checks are built in; others use tools
  such as `cppcheck` or `ruff` when they are installed, and say so when they
  are not. Tools → Review adds a documentation review, a test-suite audit and
  an independent code review, run through the AI service you connect in
  Settings, not through Claude Code.

(Full keyboard shortcuts are in the command palette, Ctrl+Shift+P. The
list of supported terminal codes is in
[docs/escape-sequences.md](docs/escape-sequences.md).)

## Install

### From your package manager

If you're on one of these, this is the best option — you get updates
automatically, like any other program on your system. Add the repository once,
then install:

```bash
# openSUSE Tumbleweed
sudo zypper ar https://download.opensuse.org/repositories/home:/milnet:/ants-terminal/openSUSE_Tumbleweed/ ants-terminal
sudo zypper in ants-terminal

# openSUSE Leap 16.0
sudo zypper ar https://download.opensuse.org/repositories/home:/milnet:/ants-terminal/openSUSE_Leap_16.0/ ants-terminal
sudo zypper in ants-terminal

# Fedora 44
sudo dnf config-manager addrepo --from-repofile=https://download.opensuse.org/repositories/home:milnet:ants-terminal/Fedora_44/home:milnet:ants-terminal.repo
sudo dnf install ants-terminal

# Mageia 10
sudo urpmi.addmedia ants-terminal https://download.opensuse.org/repositories/home:/milnet:/ants-terminal/Mageia_10/
sudo urpmi ants-terminal
```

The packages are built on openSUSE's own build servers. (Yes, Fedora and Mageia
too — that service builds for more than openSUSE.)

### The easy way (any Linux on a 64-bit Intel or AMD PC)

Not on one of the above? Grab the ready-to-run **AppImage** — one file, no
installer. This link always gives you the newest version:

**[Download Ants Terminal (AppImage, x86_64 Linux)](https://github.com/milnet01/ants-terminal/releases/latest/download/Ants_Terminal-x86_64.AppImage)**

Then open a terminal in the folder you saved it to (often `Downloads`), make
it executable and run it:

```bash
chmod +x Ants_Terminal-x86_64.AppImage
./Ants_Terminal-x86_64.AppImage
```

Or do the whole thing in one line:

```bash
curl -L -o Ants_Terminal-x86_64.AppImage \
  https://github.com/milnet01/ants-terminal/releases/latest/download/Ants_Terminal-x86_64.AppImage
chmod +x Ants_Terminal-x86_64.AppImage && ./Ants_Terminal-x86_64.AppImage
```

There is no ARM build. On an ARM machine, build it yourself (below).

Prefer a specific version? Every release on the
[Releases page](https://github.com/milnet01/ants-terminal/releases) also carries
the same build under its version number.

The AppImage keeps itself up to date. When a new version is out, Ants shows
it on the menu bar. One click downloads it, checks it really came from this
project, and swaps it in. Then restart now, or keep working and get the new
version next time you open Ants. You can turn the startup check off in
Settings → Preferences → General.

On first launch the AppImage adds itself to your app menu, so its icon shows
in the panel and task manager. The menu entry points at the file where you
saved it. If you move the file, run it once from its new place to update the
entry.

It works on most recent Linux distributions and bundles everything it needs.
Your settings live in `~/.config/ants-terminal/`.

The AppImage needs FUSE, which most desktop systems already have. If it will
not start and says "Cannot mount AppImage", install your distribution's
FUSE package (usually `fuse3`). Or start it without FUSE:
`./Ants_Terminal-x86_64.AppImage --appimage-extract-and-run`.

### Remove it

- **A package:** `sudo zypper rm ants-terminal` (openSUSE),
  `sudo dnf remove ants-terminal` (Fedora) or
  `sudo urpme ants-terminal` (Mageia).
- **The AppImage:** delete the file, then its menu entry:
  `rm ~/.local/share/applications/za.co.antsprojectshub.AntsTerminal.desktop`.
- **Built from source:** see the end of the next section.

Your settings stay in `~/.config/ants-terminal/`, and your saved tabs and
roadmaps in `~/.local/share/ants-terminal/`. Delete those folders too only if
you want nothing kept.

### Build it yourself

You'll need git, a C++20 compiler, Qt 6.2 or newer, CMake 3.20 or newer,
Ninja, and (optionally) Lua 5.4 or 5.5:

```bash
# openSUSE:  sudo zypper install git qt6-base-devel cmake ninja gcc-c++ lua54-devel
# Ubuntu:    sudo apt install git qt6-base-dev libqt6opengl6-dev cmake ninja-build g++ liblua5.4-dev
# Fedora:    sudo dnf install git qt6-qtbase-devel cmake ninja-build gcc-c++ lua-devel
# Arch:      sudo pacman -S git qt6-base cmake ninja gcc lua

git clone https://github.com/milnet01/ants-terminal.git
cd ants-terminal
cmake -G Ninja -B build && cmake --build build
./build/ants-terminal
```

Use **Ninja** (as above), not plain `make` — it keeps the build from using
too much memory. To install system-wide: `sudo cmake --install build`. That
puts `ants-terminal` and `ants-mcpd` in `/usr/local/bin`. CMake has no
uninstall command: to remove it, run
`sudo xargs rm < build/install_manifest.txt` from the same folder.
More build options are in [CONTRIBUTING.md](CONTRIBUTING.md).

## Getting started

1. **Open Ants Terminal.** It works like any terminal straight away. The
   first time, a welcome window explains the features and offers one-click
   setup. Anything that would edit your own files shows the exact change
   first. If Claude Code is not installed, the window offers to install it
   in a new tab. Claude Code needs a paid Claude plan or an Anthropic API
   account; the free plan does not work.
2. **Connect Claude Code to it — once per computer.** Claude Code talks to
   Ants through a small helper program, `ants-mcpd`. The welcome window that
   opens on first launch has a button that connects it; reopen that window
   any time from **Help → Show Welcome**. To connect by hand, run the line
   that matches how you installed Ants:

   ```bash
   # From a package (zypper, dnf or urpmi):
   claude mcp add --scope user ants -- /usr/bin/ants-mcpd
   # Built from source and installed with sudo cmake --install build:
   claude mcp add --scope user ants -- /usr/local/bin/ants-mcpd
   # Built from source, not installed (run it in the source folder):
   claude mcp add --scope user ants -- "$PWD/build/ants-mcpd"
   # The AppImage (give the full path of the file you saved):
   claude mcp add --scope user ants -- /full/path/to/Ants_Terminal-x86_64.AppImage --mcpd
   ```

   When Ants updates (a new package, the AppImage updating itself, or a
   rebuild), type `/mcp` inside your running Claude Code session and
   reconnect `ants` to pick up the new helper. Ants itself keeps running,
   and so do your other sessions.

   The older connector, `tools/mcp-bridge.py`, is gone from 0.7.115. To see
   what Claude Code runs, type `claude mcp get ants` in a terminal. If it
   names `mcp-bridge.py`, run `claude mcp remove --scope user ants`, then
   the matching line above: `claude mcp add` refuses a name already in use.
3. **Start Claude Code in an Ants tab** by typing `claude`. At the top of
   the session you should see a note that starts "Ants MCP is connected."
4. **Watch the savings.** Once Claude has used a few of the tools, a
   "↓ … saved" counter appears in the bottom bar. Hover over it for month,
   year and all-time totals.

If the tools don't show up, check that **Settings → Preferences → General → Enable Ants
MCP integration** is ticked, then close and reopen Ants.

**Found a problem, or have an idea?** Choose **Help → Report an Issue**. It
opens GitHub's issue form in your browser with your version and system
details filled in. You send it from your own GitHub account.

## Settings

Open **Settings → Preferences...** from the menu bar, or edit `~/.config/ants-terminal/config.json`
directly (it's saved so only you can read it). Common things to change:

| Setting | What it does |
|---|---|
| Theme | Pick from 11 colour schemes (View → Themes) |
| Font size | 4–48 points |
| Opacity | How see-through the background is |
| Scrollback | How much history to keep (up to 1,000,000 lines) |
| AI assistant | Connect an AI service for the built-in chat (Ctrl+Shift+A) and the reviews. Any service with an OpenAI-style chat address works: Ollama on your own computer, or a cloud service, which may charge you |

### Claude Session Manager

Open **Tools → Claude Code → Session Manager** to see how much memory each
chat and its programs use. Park ends an idle Claude session. Resume brings
the conversation back in the same tab. After restarting Ants or turning
the manager off, use **Projects & Sessions** to resume a chat.

Change these settings in **Settings → Preferences → General** or in `config.json`.
They take effect without restarting Ants.

| Key | Default | What it does |
|---|---|---|
| `session_manager_enabled` | true | Track sessions and warn about low memory |
| `session_manager_warn_mb` | 4096 | Below this much available memory in MB, suggest chats to park |
| `session_manager_critical_mb` | 2560 | Below this much available memory in MB, memory is critical |
| `session_manager_auto_park` | true | When critical, park one idle chat every ten seconds, longest idle first, leaving the selected tab alone |
| `session_manager_auto_park_min_idle_min` | 10 | Minutes idle before automatic parking |
| `session_manager_busy_cpu_ms` | 1000 | Keep a chat running if its programs used at least this many milliseconds of CPU time in the last minute |

## Privacy & security

- Your settings file, which holds any AI service key you save, is readable only
  by you.
- The built-in tools for Claude work on your computer. Two of them read GitHub
  when Claude calls them: one fetches a file, one the history of your checks.
- **When it opens, Ants asks GitHub whether a newer version exists** (you
  can also check any time from Help → Check for Updates). If GitHub's `gh`
  command-line tool is installed and your project lives on GitHub, Ants also
  asks GitHub, every two minutes, whether that project is public or private,
  how many pull requests and issues are open and how your branch's latest
  automatic checks went, to show them in the bottom bar.
- **When you start Claude Code in an Ants tab, Ants first runs Claude Code's own
  updater.** You can turn this off in Settings, like the check for a newer Ants.
- Nothing else goes online unless you set it up or ask for it: the optional
  AI features once you connect an AI service, SSH connections you open,
  updates you click, and links you follow.
- The local socket Claude Code's helper, `ants-mcpd`, uses to reach Ants can
  only be opened by your own user account.
- Plugins run in a locked-down sandbox and can't freeze the terminal.
- Full details in [SECURITY.md](SECURITY.md).

## For developers

Ants Terminal is a from-scratch VT100/xterm terminal in C++/Qt6 with no
terminal-library dependencies. The per-subsystem map is
[docs/subsystems.md](docs/subsystems.md), building is covered in
[docs/build-and-ci.md](docs/build-and-ci.md), and the coding rules are in
[docs/standards/](docs/standards/). Specs are in [docs/specs/](docs/specs/),
decision records in [docs/decisions/](docs/decisions/).
[CLAUDE.md](CLAUDE.md) holds instructions for AI coding sessions, and some of
it applies only to the maintainer's machine.

Before contributing, read [CONTRIBUTING.md](CONTRIBUTING.md) and
[CODE_OF_CONDUCT.md](CODE_OF_CONDUCT.md); report security issues via
[SECURITY.md](SECURITY.md).

```bash
cmake -G Ninja -B build && cmake --build build && ctest --test-dir build --output-on-failure
```

## License

[MIT License](LICENSE) — Copyright (c) 2026 Ants Terminal Contributors
