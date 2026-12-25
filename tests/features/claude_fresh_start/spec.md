# Feature: start a fresh Claude Code session with the selected text

ANTS-7883. A tab running Claude Code offers "Start Fresh Claude Session With
Selection" in its context menu when text is selected.

## Contract

The action types `/clear`, waits for Claude Code's own record of a new, idle
session, and only then sends the text and Enter. Claude Code rewrites
`~/.claude/sessions/<pid>.json` on `/clear`.

The menu entry is disabled, and says why, while Claude is busy or when a key
was typed since its last reply: `/clear` typed after a draft would be sent as
part of it. A selection over 20,000 characters is not offered.

The text goes through the normal paste path, so the paste warning still shows
for a text of several lines when that setting is on. Cancelling it leaves the
new session empty; the text stays on screen above it.

## Invariants

**INV-1 — the prompt waits for the new session.** Nothing but `/clear` is
sent while the record still names the old session, or names a new one that is
not idle.

**INV-2 — no new session, no prompt.** When none appears in time, the prompt
is not sent and the failure is reported once.

**INV-3 — an unreadable or busy session is not cleared.**

**INV-4 — the prompt is the selection without its shared margin.** Trailing
blanks go too; the lines' own indentation stays.

**INV-5 — the record is read from the process's own file.** An unknown status
is not idle.

## Not tested

The context-menu entry itself, and a real Claude Code process.
