# Feature: every --remote refusal carries a code (ANTS-7279)

A `--remote` client branches on a refusal's `code`, as an MCP client does
(`docs/standards/mcp-error-codes.md`). The reply is `{ok:false, code, error}`.

## Invariants

**INV-1 — send-text, select-window, set-title, launch, an unknown command
and a line that is not JSON each refuse with a code.** A missing or malformed
field refuses `bad_args`; an unknown `cmd` refuses `bad_mode`, as a
multi-op verb answers an unknown `op`. A tab that does not exist refuses
`no_window`, as get-text does. *Test:*
`RcRefusalCodes.Inv1EveryRefusalCarriesACode`, over the socket on a
`RemoteControl` with no window, so the no-window cases are not reached.
