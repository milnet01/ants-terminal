# token_usage_no_ci_diagnostic — ANTS-1422

See `docs/specs/ANTS-1422-token-usage-no-claude-integration.md`.

## Test scope

Source-scrape regression for the shape `cmdTokenUsage` has after the
diagnostic envelope and the `m_main->claudeIntegration()` fallback were
retired. The directory keeps its old name so the CMake target is stable.

## Invariants checked

- **INV-1.** `cmdTokenUsage` takes one mandatory `ClaudeIntegration *ci`:
  no default and no `lambdaThisPtr`.
- **INV-2.** Its body assigns no `debug` block and no `m_main_ptr` or
  `ci_via_getter_null` field.
- **INV-3.** Its body has no `m_main->claudeIntegration()` fallback and no
  `no_claude_integration` or `no_main` literal.
- **INV-4.** The success path assigns no `debug` field, and builds the
  session fields with `TokenUsageEngine::sessionFieldsJson`.
- **INV-5.** The MCP registration passes `args` and `m_claudeIntegration`
  only.
