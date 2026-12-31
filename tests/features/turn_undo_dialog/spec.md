# Turn undo window — feature spec (ANTS-5171)

Contract: [`docs/specs/ANTS-5171-undo-claude-step.md`](../../../docs/specs/ANTS-5171-undo-claude-step.md)
§ 2.6, and the parts of its INV-8 that need the real `ants-mcpd`.

- The newest step with a copy is chosen. A step without one is greyed and says so.
- A box starts ticked for a file this chat's steps account for, by its write or its
  status-change time, and for a file that is gone. Any other says "not changed by
  this chat". A file no copy covers has no box and says why.
- **Go Back** asks first and names how many files come back and how many go. After
  it, **Put It Back** chooses the line "Before files went back" and asks, also in a window
  opened later.
- A chat whose Claude has ended is found by its copies; with several, a box chooses.
- With no copies at all, the window says why.
- It cannot be closed while files are written.
- A line says that commits stay when `HEAD` has moved.
- Tools → Claude Code and Review Changes open the window.
- `ants-mcpd --snapshot-turn` keeps a copy, unless the switch in Settings → General is
  off or the prompt is a helper's. It prints nothing and exits 0 also when the store
  cannot be written, someone holds its lock, or the repository is broken.
