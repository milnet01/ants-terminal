# mcp_session_memory — feature-conformance spec

**Owner:** ANTS-1283 (`docs/specs/ANTS-1283-session-memory-mcp-key-value.md`)
**Subject:** MCP wiring layer (RemoteControl + ClaudeIntegration +
MainWindow) for the `session_memory` tool.

Pure source-grep tests against the as-shipped source files — no
process spawn, no Qt event loop. Mirror to `mcp_cold_eyes`'s
pattern: anchor on `// ANTS-1283` comments + walk to the next
`tools.append(t);` for block-end.

## Cases (REG-1..REG-6)

| # | Case | Asserts |
|---|---|---|
| REG-1 | `session_memory` registered under ANTS-1283 anchor | tool name + comment anchor both present in `claudeintegration.cpp` |
| REG-2 | Schema `required:["op"]` (INV-9) | only `op` is schema-required; key/value enforcement is handler-side |
| REG-3 | `cmdSessionMemory` extracts its args (ANTS-1336) | `op`, `key`, `value` are `req.value(...)`d; the legacy `cwd` is not |
| REG-3b | The focused-tab gate covers writes only (ANTS-1336, ANTS-1435) | `RcGate::checkCallerCwd` sits in the else arm of `if (isReadOp)`; reads check `caller_cwd` with `canonicalCallerDir` |
| REG-4 | Error codes complete | `bad_mode`, `bad_key`, `bad_value` strings all present; `no_project` comes from the gate and the engine |
| REG-5 | Provider registered (ANTS-1782) | `registerToolProvider("session_memory", ...)` and a `cmdSessionMemory` reference |
| REG-6 | Handler delegates to engine | `cmdSessionMemory` body calls `SessionMemoryEngine::execute` |

## Build wiring

`tests/features/mcp_session_memory/test_mcp_session_memory.cpp` joins
the `test_claude` bundle alongside
`tests/features/mcp_cold_eyes/test_mcp_cold_eyes.cpp`.
