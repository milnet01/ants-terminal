# Feature: one menu entry reconnects Ants MCP in every session (ANTS-6727)

Each Claude Code session runs its own `ants-mcpd` until it reconnects, so a rebuilt
one reaches nobody by itself. **Tools → Claude Code → Reconnect Ants MCP in Every
Session** asks every session at once, in every window.

Nothing is typed into a terminal. Ants adds the line `reconnect` to
`<data>/ants-terminal/session-requests`, and the add-on each session loads runs
`/mcp reconnect ants` there.

## Invariants

- **INV-1** — A session runs that command when it is asked, and at no other line.
  Requests that arrive together count as one. Claude Code holds it until the reply in progress ends.
- **INV-2** — The menu entry writes one line, readable by the user only, and says how many
  sessions were asked. With none to ask it writes nothing and says to type `/mcp` in each.
- **INV-3** — Where some can be asked, it also counts the Claude sessions of this window that
  cannot, such as one started before the add-on, and says to type `/mcp` there.

## Limits

- A Claude started outside Ants, or by a Flatpak Ants, has no add-on, and is not
  counted.
- A session where the server has another name than `ants` says it found none.

## Reload

A relaunch brings the menu entry, and the add-on file with it; a session started
after that hears. The listener is the one the Compact button uses. It ends with its
session, so it has no stop or start control of its own.

`test_requests.mjs` in `claude_compact_button` covers INV-1 but for the waiting, which is
Claude Code's own and was tried in a live session on 2026-12-30.
`test_claude_mcp_reconnect.cpp` covers the rest.
