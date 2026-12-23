# Feature: AI `Insert Cmd` sanitization + confirmation

## Problem

The 0.7.12 `/indie-review` sweep flagged `AiDialog::insertCommand` as
OWASP LLM01+LLM02: the AI assistant writes its response verbatim to
the PTY when the user clicks "Insert Cmd". A prompt-injected response
— via poisoned terminal context the user pastes in, or a compromised
endpoint — can inject ESC sequences, NUL bytes, or multi-kilobyte
payloads into the user's shell with a single click.

## External anchors

- [OWASP LLM Top 10](https://genai.owasp.org/llmrisk/) — LLM01 Prompt
  Injection, LLM02 Insecure Output Handling.
- ECMA-48 C0 control classification (same anchor as remote_control_opt_in).
- Principle of least authority: LLM output is untrusted; user intent
  is the trust boundary.

## Contract

### Invariant 1 — extraction prefers fenced code blocks

When the last AI response contains a ```-fenced block, the command is
the contents of the LAST fenced block. The rest of the opening fence's
line is the info string (a language tag such as `bash` or
`powershell`, whatever its length) and is never part of the command.
An empty last fenced block yields an empty command (ANTS-6830). A lone
opening fence opens a block that runs to the end of the response, so a
response ending in one yields an empty command (ANTS-7180). With no
fenced block, falls back to the last non-empty line.

### Invariant 2 — dangerous controls are stripped

Removed: C0 controls (U+0000..U+001F), DEL, C1 controls
(U+0080..U+009F), the line and paragraph separators (U+2028, U+2029),
bidi overrides and isolates (U+202A..U+202E, U+2066..U+2069),
zero-width characters (U+200B..U+200D) and U+FEFF. HT / LF / CR are
preserved (a multi-line paste is legitimate). Other characters pass
through unchanged.

### Invariant 3 — length capped at 4096 chars

`kInsertCommandMaxChars = 4096` (QString length units / UTF-16 chars,
not bytes — the sanitizer is codepoint-oriented). Excess chars are
truncated. The stripped counter includes both the truncation count and
the control-codepoint count.

### Invariant 4 — `out_stripped` reports total filtered bytes

Zero when the input was already clean. Non-zero otherwise. The
dialog surfaces this count in the confirmation dialog's footer. The footer
and the truncated-preview warning count characters, not bytes (ANTS-6014).

### Invariant 5 — user confirmation REQUIRED

The `insertCommand` signal MUST NOT fire until the user clicks Yes
in a confirmation dialog that displays the sanitized bytes verbatim.
The dialog says the command will be run, not only typed:
`TerminalWidget::writeCommand` adds Enter (ANTS-6644).

This test exercises the pure extractAndSanitizeCommand helper — the
UI confirmation is a source-grep assertion that the `emit
insertCommand` call is preceded by a `QMessageBox::question` in the
same click handler.

## Regression history

- **Introduced:** when the AI Insert Cmd feature shipped. The design
  assumed the user reads and approves the AI's response text;
  cognitively, clicking Insert Cmd feels like approval, but the actual
  bytes can be different from what the user saw (hidden chars, ESC
  sequences invisible in the chat widget).
- **Discovered:** 2026-04-23 via `/indie-review`. AI subsystem reviewer
  flagged OWASP LLM01+LLM02.
- **Fixed:** 0.7.12 — `extractAndSanitizeCommand` helper + confirmation
  dialog. Context-redaction (LLM06) and rate-limit visibility (LLM10)
  deferred.
- **ANTS-6830:** an empty last fenced block fell through to the
  last-line fallback and offered the closing fence ``` as the command.
  It now yields no command.
