# Whether a terminal may hold text not yet sent

ANTS-7222. Ants types a line into a tab for the user in two places: an answer to
Claude (`tests/features/claude_waiting/spec.md`) and a fresh Claude session. A
line typed behind a draft would be sent as the end of it.

- **INV-1** — `TerminalWidget::mayHoldDraft()` is true once the user has typed or
  pasted since their last Enter or Ctrl+C, whenever that was. Escape,
  Shift+Tab and a lone modifier key change nothing.
- **INV-2** — a paste sent with its own Enter leaves no draft, and neither does
  what Ants types itself.
- **INV-3** — a key pressed while Claude shows a prompt goes to the prompt, so it
  neither makes a draft nor sends one.
