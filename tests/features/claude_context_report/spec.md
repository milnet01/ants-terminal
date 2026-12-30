# ANTS-5174 — what fills a Claude chat, and a warning before it is full

A click on the status bar's Context meter opens its window
(`src/statusinfowindow.h`). Below the size, the window now says what fills the
chat.

**INV-1 — Claude Code answers.** At each click Ants asks the focused chat,
through the add-on (`packaging/claude-mod/hooks/context.js`), and only that
session writes an answer, in a file of its own. It holds Claude Code's own
figures, as its `/context` command shows them: counts and tool names, no text
of the chat.

**INV-2 — an answer to another question is not shown**, nor one that is
part-written. After fifteen seconds without one the window says so. Where the
session cannot hear Ants, the window says to start Claude again, and in the
Flatpak, which installs no add-on, to type `/context`. Another chat drops the
answer. The table names the time it was counted, since the chat grows on under
it.

**INV-3 — the table** names in plain words what is in use, the largest first,
with each one's tokens and share of the window, then what Claude Code holds
back for shrinking the chat, then what is free. The tool
calls are followed by the five tools that took most. The rows about the
conversation add up to Claude Code's figure for it: its own count of
attachments repeats text that other rows hold, so that row is what the others
leave. A category Claude Code adds later is counted as "Other". Text from the
answer is shown as text, never as markup.

**INV-4 — a warning.** A chat that reaches `claude.context_warn_percent`
(default 80, 0 for never; Settings, "Warn when a chat is:") is told once, also
where it took another chat's place in the tab: on
the status bar for the tab in view, by a desktop notice for another. It is told
again only after it fell five percentage points below the level. The percentage
is the meter's (`../claude_context_meter/spec.md` INV-2).

**INV-5 — the window is Claude Code's own.** The add-on writes the size a chat
is measured against, in a file named by the session, at the end of each turn and
at each question. Before a chat's first reply Claude Code does not know it. The
meter and the warning use it, and the setting where there is none, so during a
chat's first turn. A settings reload keeps it. Ants deletes files of either kind
older than 30 days when it starts.

**INV-6 — Claude Code can load the add-on.** It refuses all of it, secret
masking included, over a function that takes `$` and is written as an
expression and reached through an import. No file holds one.

**Reaches a running terminal:** the add-on's new file reaches open sessions
when a new Ants writes it. The meter's window and the warning need that new
build. They run in the terminal's process; the warning's switch is its setting,
and the table is only fetched on a click.

## Method

`test_claude_context_report.cpp`; the add-on's half in
`../claude_compact_button/test_requests.mjs`. The fifteen-second message and
the Flatpak's have no test.
