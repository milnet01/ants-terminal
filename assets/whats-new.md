# What's new in Ants Terminal

<!-- Help → What's New, and the window that opens once after an update
(ANTS-2171). For someone who is not a programmer: what they can now do and
where to find it, one line each, no jargon, the best first, about ten lines at
most. Leave out tools only Claude uses. Write under "Unreleased" as work lands;
packaging/release.sh gives that heading the version and refuses a release with
nothing under it. -->

## Unreleased

- **Free memory without losing your chat.** In Tools → Claude Code → Session Manager, park idle chats and bring them back in the same tab. Ants warns when memory is low and parks idle chats when it gets critical.
- **Go back to before a Claude step.** Ants keeps a copy of your files before each thing you ask Claude. Tools → Claude Code → Go Back to Before a Step brings back what a step changed or deleted, and you can change your mind afterwards. Turn it off in Settings → General.
- **Work on one project with two Claude sessions.** File → New Claude Session on Its Own Branch gives the second session its own folder so they don't overwrite each other's files.
- **Make your own colour theme.** Save a copy in View → Themes, or try someone else's colours in Import Theme before adding them.
- **Claude gets a stand-in for your passwords and keys.** Ants swaps the ones in your project's `.env` files, and the usual kinds of key, out of what Claude reads in an Ants tab. The status bar tells you when a Claude runs without that. Turn it off in Settings → General.
- **Claude can ask you for a password without seeing it.** A small window opens, you type it there, and Ants saves it for the project.
- **Start a new project without Claude.** File → New Project copies a ready-made template, fills in the name and saves a first version.
- **Run a project's everyday steps without Claude.** Tools → Workflow builds and tests the project, adds to its roadmap and changelog, changes its version number and makes its release.
- **A Claude panel at the side.** View → Claude Panel shows what Claude's helpers are doing, and which tabs are waiting for you. It also keeps the diagrams Claude drew, if you have an add-on that draws them.
- **Answer Claude with one click.** On the panel's Waiting page, a question with simple answers gets a button for each. When Claude asks to run something in a tab you are not looking at, the desktop notice has Allow and Deny.
- **Choose which changes to keep.** In Review Changes, comment on a line and give all your comments to Claude together. Keep or undo each block, or undo everything you haven't kept; Ants saves a copy first. You can also group the files by what you asked Claude for. “Worth a closer look” points out removed tests and big deletions.
- **See every permission Claude asked for.** Right-click a tab, or use Tools → Claude Code → Permission History.
- **A one-line summary after each reply.** The bottom bar shows how long it took, how many files changed and what it would cost.
- **See what every new chat starts with.** Click the memory meter in the bottom bar. It lists the instruction files Claude reads first, the biggest at the top, and points out broken links, repeats and files cut short.
- **See whether your latest checks on GitHub passed.** The bottom bar shows it, and a click opens the one that failed. It needs GitHub's `gh` tool.
- **Safer copy and paste.** A program in another tab can no longer replace what you copied.
- **Ask Claude what failed recently in this project.** Ants remembers commands from tabs with shell integration. Turn this off or forget them all in Settings → Terminal.

## 0.7.118

- **A map of your project.** Tools → Project File Map lists every file and folder, how big each one is and what it is for.
- **See how long Claude remembers the chat cheaply.** The bottom bar counts down. After that, the next message costs more.
- **Open pull requests and issues are counted.** The bottom bar shows how many are open on GitHub, and a click opens the list.
- **Start fresh with the words you selected.** Right-click a prompt in a Claude tab to clear the chat and send only that text.
- **Easier to read.** Colours are readable in every built-in theme, and text and pictures stay in place when the window changes size.

## 0.7.117

- **Claude sessions are named after their project.** They also update themselves before they start.
- **Pictures show in the terminal.** Diagrams and images that Claude Code and its add-ons draw now appear in the tab.
- **Report a problem more easily.** Help → Report an Issue fills in your system details for you.

## 0.7.116

- **Long tabs use far less memory.** The window also resizes faster.
- **Choose the window's size in columns and rows.** The tab list can sit on the right as well.
