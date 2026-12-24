# Feature test — secrets hidden from the terminal-reading MCP verbs (ANTS-5169)

Five MCP verbs hand terminal text to Claude: `get_scrollback`, `get_text`,
`recent_errors`, `last_selection` and `get_last_command`. A key or password shown in the
terminal used to reach Claude's context as is. These verbs now pass the
text through `SecretRedact::scrub` (the scrubber the AI request path
already uses; its patterns are `tests/features/ai_context_redaction/spec.md`'s
contract, not this one's) before it leaves the process.

Ants also warns in the status bar when Claude reads a file whose name
marks it as a secrets file.

## Invariants

- **INV-1** — `RemoteControl::redactForClaude(text, enabled)` returns the
  text with every secret `SecretRedact::scrub` matches replaced by its
  `[REDACTED:<kind>]` marker, and the number replaced. With `enabled`
  false it returns the text unchanged and zero.
- **INV-2** — The switch is the config key `claude.mcp_redact_secrets`,
  default **on**. `get_text`, `recent_errors` and `last_selection` read
  it per call through a fresh `Config()`. `get_scrollback` and
  `get_last_command` read the window's config, which reloads when
  `config.json` changes on disk (ANTS-7332). Either way an edit takes effect
  on the next call with no relaunch.
- **INV-3** — Each of the five verbs calls `redactForClaude` with that
  switch. `get_last_command` does so before building either of its modes. `get_text` and `get_scrollback` redact **before**
  `trimScrollbackForGetText`, so the byte cap still bounds what is sent
  and a secret is never cut in half by the trim.
- **INV-3a** (ANTS-8051) — All five read the terminal with each soft-wrapped
  row joined to the next, so a secret wider than the space left on its row is
  redacted whole. A capped selection that starts inside a word drops that word.
  Copying a selection still gives one line per row.
- **INV-4** — A reply that hid anything says so: `get_text`,
  `last_selection`, `recent_errors` and `get_scrollback`'s `since_cursor`
  envelope carry `redacted: <n>` when n > 0, as does `get_last_command`. `get_scrollback`'s plain-text
  reply starts with a `<redacted N secrets>` line instead. A private key cut by
  the top of the window, so that only its later lines and its END line show, is
  hidden too (ANTS-8064).
- **INV-5** — `ClaudeIntegration::isSecretFileName(path)` is true when the
  file name starts with `.env`, ends with `.pem`, or starts with `id_`;
  false otherwise. It looks at the name only, never the directory.
- **INV-6** — On every `Read` of such a file that a `PostToolUse` hook
  reports, `ClaudeIntegration` emits `sensitiveFileRead(path)`, so a second
  read warns again. A transcript re-parse never emits it: it sees the same
  `tool_use` again on every write (ANTS-6626).
  `claudestatuswidgets.cpp` turns it into a status-bar message naming the
  file.

## What this does not cover

- A secret shape `SecretRedact::scrub` does not know is not hidden.
- A secrets file read through `Bash` (`cat .env`) raises no warning: the
  hook cannot reliably pull a path out of a shell command. Its output is
  still redacted if Claude later reads it back through one of the five
  verbs.
