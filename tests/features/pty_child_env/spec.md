# Feature: the shell receives the terminal's whole environment

## Invariants

**INV-1 — no environment entry is dropped, however many there are.** A
variable set last in the terminal's environment, after enough other entries to
pass the fixed table `Pty::start` used to copy them into, reaches the child
shell with its value.

**INV-2 — the terminal's own overrides still apply.** The child sees
`TERM=xterm-256color` and `TERM_PROGRAM=AntsTerminal` in place of the parent's
values for those keys.

**INV-4 — a shell named without a path starts (ANTS-7256).** Outside
Flatpak, a configured shell with no `/`, such as `zsh`, is looked up on
`PATH` before the exec, which takes its argument as a path. The test starts
`true` by name and expects exit 0, not 127.

**INV-5 — a shell that cannot be run does not start (ANTS-8030).** Outside
Flatpak, `Pty::start()` returns false when the shell is missing, is a folder or
is not executable. The test tries each, and a bare name `PATH` does not hold.

**INV-6 — the debug log holds no typed text (ANTS-8079).** With the PTY debug
category on, a write is logged by its size only. A password arrives one key at
a time, so no redaction rule could find it.

## Rationale

`Pty::start` built the child's environment in a fixed-size table and stopped
copying when it filled. Variables the terminal adds at run time, such as
`ANTS_MCP_SOCKET`, go at the end of the environment, so they were the first
lost on a large desktop session (ANTS-1897 INV-14). The table is now sized from
the environment before the fork.

## Test surface

`test_pty_child_env.cpp` pads the test process's environment past the old table
size, sets a sentinel last, starts a `Pty` on a script that prints the sentinel
and the two overrides, and reads what the child printed. Behavioural: only a
real child shows what its environment held.

## Regression history

- **ANTS-5075:** the child environment was cut off past a fixed entry count,
  dropping the variables added last. Locked by this spec.

## ANTS-4541 — a dead Claude session's identity does not reach the shell

**INV-3 — the session-identity keys are scrubbed; other settings are not.**
`CLAUDECODE`, `CLAUDE_CODE_CHILD_SESSION`, `CLAUDE_CODE_SESSION_ID`,
`CLAUDE_PID`, `CLAUDE_CODE_MESSAGING_SOCKET`, `CLAUDE_CODE_EXECPATH` and
`AI_AGENT` never reach the child, even when the terminal itself carries them. A
`CLAUDE_CODE_` variable outside that set still does. INV-1 is about entries
lost to a size limit; these are removed on purpose.

The test sets all seven identity keys and a made-up `CLAUDE_CODE_` setting,
and expects the child to print the seven empty and the setting intact.
