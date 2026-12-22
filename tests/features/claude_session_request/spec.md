# ANTS-7912 — the session socket and the reply-pages switch

The contract is [`docs/specs/ANTS-7912-claude-reply-pages-plugin.md`](../../../docs/specs/ANTS-7912-claude-reply-pages-plugin.md).
This test locks its INV-1 to INV-6 and INV-9. INV-7, INV-8 and INV-10 are the
plugin's own tests (`claude-plugins/ants-intelligent-ui/tests/`).

## How it runs

Bare `ClaudeSessionRequests` instances listen in a throwaway
`XDG_RUNTIME_DIR` whose name holds a `'`. Real clients connect over the
socket. A fake window counts tabs and keeps the line each would type. A test
clock drives the busy check and the 600 s expiry. INV-6 runs the built
`ants-terminal`. INV-9 puts a fake `claude` first on `PATH`; it logs its
arguments and fails on demand.

## Tests

- `Inv1SocketFollowsTheKey` — two windows follow `claude.reply_pages_enabled`.
  The socket appears when the key turns on. It stays while either window holds
  it, and goes when both let go. It comes back on again.
- `Inv2EachCheckRefusesWithItsCodeAndOpensNoTab` — one request per refusal
  code, the first failing check winning; the cap itself is accepted; `busy`
  under 1,000 ms and at 8 pending files; `shell_failed` deletes its file.
- `Inv3OnlyClaudeSessionIsACommand` — remote control's command names and near
  misses refuse `unknown_cmd` and open no tab.
- `Inv4OnlyTheFixedLineIsTyped` — a message holding `'`, `"`, `$(…)`, a
  backtick, a tab and a newline. The typed line is the fixed shape, with the
  folder's `'` escaped. The file matches the message. A real `bash` runs
  the line: the message reaches `claude` as one argument, and nothing in it
  runs.
- `NewClockForgetsTheLastAccept` (ANTS-7969) — a clock set for a test starts
  with no accepted request behind it, so tests sharing a process stay apart.
- `Inv5MessageFileIsPrivateAndDeleted` — mode 0600; deleted by Claude seen in
  its own tab (not another), at 600 s (not 1 ms before), and at exit.
- `Inv6ClientExitCodes` — 3 with no listener; 2 for a 102,401-byte file with
  no listener; 0 for a tab opened; 2 for a refusal.
- `Inv9SwitchOrderAndKeys` — the log order of the `claude` calls and both
  config keys, for on, off, each failing step, and a known marketplace.
- `TabShellGetsAntsTerminalBin` — a tab shell started by `Pty` sees
  `ANTS_TERMINAL_BIN` set to the running binary (§ 3.3).
