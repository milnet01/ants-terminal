# Claude permission history

ANTS-7215. **Claude Permission History** in a tab's right-click menu, and
Tools → Claude Code → Permission History, open a window that lists every
permission check in that tab's Claude chat: when, the outcome, the tool, what
for, what decided it and who asked.

Claude Code writes a `permissionDecision` object on the transcript record that
holds a tool's result. `claudepermissions::read` pairs it with the call of the
same id. A call whose tool has not finished has no such record yet, so it is not
listed. No refusal by the user has been seen in a real transcript; the reader
takes one to name the user as its source, as an answer that allows does.

## Invariants

- **INV-1** — the outcome tells a check put to the user apart from one a mode,
  a rule, a hook or the automatic check settled. A rule the user saved earlier
  counts as a rule, though Claude Code names the user as its source. What decided
  it is said in plain words; a word Ants does not know is shown as it is.
- **INV-2** — helper agents' checks are listed too, under the task the agent was
  given. The whole list runs newest first, by the time Claude asked.
- **INV-3** — a target is one line, cut after 300 characters. A call with no
  command, file or address shows its whole input. A result with no
  `permissionDecision` is not a check, nor is a question Claude put to the user,
  though Claude Code records the answer as one.
- **INV-4** — the window filters by outcome and by text in any column, and its
  summary counts every check whatever the filter. A chat with none says so.
- **INV-5** — the tab menu opens the history of the tab it was opened on, and
  offers it only where that tab has a chat.
