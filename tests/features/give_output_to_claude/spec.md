# Feature: give a command's output to Claude

ANTS-5180. Right-click a finished command and choose "Give Output to Claude".
The output goes into a file, and one line naming that file goes into the chat,
so long output is not pasted there. The user adds their question and sends it.

## Invariants

**INV-1 — the file is private.** Only the user can read it. It holds the
command, its output and its exit code. *Test:* `TheFileHoldsTheBlockForItsOwnerOnly`.

**INV-2 — the line in the chat shows no part of the command but the program's
name.** The rest can hold a password. *Test:* `TheLineNamesOnlyTheProgram`.

**INV-3 — files of more than a week ago are deleted when Ants starts.**
*Test:* `OldFilesAreDeleted`.

**INV-4 — the entry gives the output to the chat and sends nothing.** It is
there when a tab of the same window runs Claude. Secrets are hidden first, as the MCP verbs hide
them (`claude.mcp_redact_secrets`), also one that goes on in the next row. *Test:* `TheMenuPutsOneLineInTheChatUnsent`.

**INV-5 — nothing is pasted while Claude asks a question.** The text would go to
the question. *Test:* `NothingIsGivenWhileClaudeAsks`.

## Not tested

The list of tabs shown when more than one runs Claude.
