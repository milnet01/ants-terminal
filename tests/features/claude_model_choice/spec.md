# ANTS-6838 — the model and effort new Claude Code sessions use

Tools → Claude Code → Model and Effort for New Chats opens a window with two
choices (user, 2026-11-19): one for the focused tab's project, and one for
every project for as long as the user picks. Neither changes a session that is
already running.

**INV-1 — a project's choice is Claude Code's own setting.** OK writes the
project's choice as `model` and `effortLevel` in its
`.claude/settings.local.json`, which Claude Code puts before the user's global
settings. The project is the top folder of the git repository the tab is in, or
a worktree's main checkout, whose file Claude Code puts first; outside git it is
the tab's folder. "Not set here" removes the key. Every other key stays. A file that is not
JSON is left as it is, and the window stays open and says so. An unchanged
choice writes no file.

**INV-2 — the window shows what is set**, a model or an effort it does not list
included, and OK keeps that value.

**INV-3 — the choice for every project** is kept in Ants's `config.json` as
`claude.override_model`, `claude.override_effort` and `claude.override_until`
(Unix seconds, 0 for no end). With neither a model nor an effort chosen, OK is
off. OK writes this choice only where the user changed it in the window, and
refuses one whose end has passed or that Ants cannot save. Where the tabs have
no starter script (Flatpak), it cannot be chosen. Clearing the box ends the choice at OK. Opening the window while the choice
is on and pressing OK keeps its end. Its effect on a session is
`../claude_update_wrapper/spec.md` INV-15.

**INV-4 — the status bar says it is on.** While the choice for every project
lasts, a pill names the model, the effort and the end; once it ends the pill is
gone. Where the bar has no room for that, the pill names only the model (or
the effort, where no model is chosen) and its tooltip holds the rest. A click on it, on the model pill or on the thinking pill opens the window
for the focused tab's folder.

**Reaches a running terminal:** the starter script Ants installs reads the
choice at each start of `claude`, so tabs already open follow it. The new
window and pill need the new build. It runs in the terminal's own process: it is
one window and two settings, with no running state to stop. The box in the
window turns the choice off.

## Method

`test_claude_model_choice.cpp` drives the window and the status bar on real
widgets, in a folder of its own.
