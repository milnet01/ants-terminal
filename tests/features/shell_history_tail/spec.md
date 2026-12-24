# Feature: autocomplete reads shell history off the GUI thread, from the file's tail

ANTS-5685. Autocomplete suggests from the shell's history file. A tab used
to read that whole file, then parse it, on the GUI thread, on its first
output.

## Invariants

**INV-1 — only the tail is read.** `shellhistory::readTail(path, maxBytes)`
returns at most `maxBytes` bytes from the end of the file. When it cuts the
file, it drops the partial line at the cut. A file within the cap comes back
whole. A file that cannot be opened gives an empty result.

**INV-2 — parsing is unchanged.** `shellhistory::parse` returns each command
once, newest first. It strips zsh's extended prefix (`: <time>:0;`), drops a
zsh line with no `;`, and strips fish's `- cmd: `.

**INV-3 — zsh, then bash, then fish.** `shellhistory::load(home)` uses the
first of `.zsh_history`, `.bash_history` and `.local/share/fish/fish_history`
under `home` that yields a command.

**INV-4 — the widget does not read the file itself.** Source-scrape of
`TerminalWidget::loadHistory`: it hands `shellhistory::load` to
`runOnGlobalPool()`, whose threads `~QCoreApplication` joins,
and calls neither `readAll` nor `QFile`.

**INV-5 — a fish file yields only its commands** (ANTS-6654).
`shellhistory::parseFish` keeps the `- cmd: ` lines and drops fish's
`when:` and `paths:` metadata, and `load` reads the fish file through it.

**INV-6 — a repeated command ranks by its latest use** (ANTS-6815).
`shellhistory::parse` keeps each command at the position of its most recent
occurrence, so history `a, b, a` yields `a` before `b`.

**INV-7 — a zsh file's own coding is undone** (ANTS-8078). zsh writes some
bytes of accented text as `0x83` and a changed byte; `shellhistory::parseZsh`
restores them. It leaves out a command of several lines, since a suggestion is
one line, and `load` reads the zsh file through it.

Test: `test_shell_history_tail.cpp`, suite `ShellHistoryTail`, in the
`test_vt` bundle.
