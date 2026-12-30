# standalone_mcp_server — ANTS-4932

The contract is `docs/specs/ANTS-4932-standalone-mcp-server.md` § 3. This
directory holds the cases § 6.1 assigns to it; each test is named for its
invariant.

| Case | Invariant | How |
|---|---|---|
| `Inv1LinksNoGuiLibrary` | INV-1 | `readelf -d` on `ants-mcpd`: no `libQt6Gui`, `libQt6Widgets` or `libQt6DBus`. The same probe on `ants-terminal` finds all three, which is the positive control. |
| `Inv2OneEnumerationOfTheProjectScopedSet` | INV-2 | A recording `ToolSink` gets every name `mcp::registerProjectScopedVerbs` registers; none is in `mcp::terminalScopedVerbNames()`. Every `registerToolProvider("<name>"` in `src/mainwindow.cpp` is in that set. |
| `Inv3ToolsListAgreesWithTheTerminalPipeline` | INV-3 | `tools/list` from `ants-mcpd` against an in-process `ClaudeIntegration`: the same count, and the same `inputSchema` for each name. |
| `Inv5NoTerminalRefusesForwardedVerbsOnly` | INV-5 | `ANTS_MCP_SOCKET` names a path with no listener: `tab_list` refuses `no_terminal`, and `spec_lint` with a `caller_cwd` is `ok:true`. |
| `Inv6FallbackIsTheServerCwd` | INV-6 | Started in a fixture directory, `caller_cwd_info` with no `caller_cwd` reports `"source":"ServerCwd"` and that directory. |
| `Inv8ForwardNeverSynthesisesCallerCwd` | INV-8 | A stub terminal records the forwarded request. With no `caller_cwd` the arguments have none; with one, it arrives byte-identical. |
| `Inv9ConcurrentWritesFromBothHosts` | INV-9 | `ants-mcpd` and an in-process `RemoteControl` each append to one migrated project at once. Each host has at least one `ok:true`; the item count is the seeded item plus every `ok:true`; `PRAGMA integrity_check` is `ok`. |
| `Inv11UidChecksRefuseAnotherUid` | INV-11 | `mcpd::socketOwnedBy` and `mcpd::peerUidIs`, each called with this process's uid and with another; and `socketOwnedBy` on a symlink to an owned socket refuses it (lstat, not stat). |
| `Inv13HoldIsSeenAcrossProcesses` | INV-13 | A migration hold taken in the test process makes `roadmap_log` through `ants-mcpd` refuse `roadmap_busy`; after release it is `ok:true`. |
| `Ants5420WriterTurnIsSeenAcrossProcesses` | ANTS-2132 INV-22 | While a writer's turn is held in the test process, `roadmap_log` through `ants-mcpd` neither replies nor writes. Once released, it answers `ok:true` and the item is in the roadmap. A second turn with a short wait is not held while the first is. |
| `ThrowingVerbRefusesHandlerFailed` | — | A registered verb that throws, on the sync path and the deferred path, answers `code:"handler_failed"` (`mcp-error-codes.md` § 5) rather than terminating the process that hosts every session's PTY. |
| `OversizedStdinRequestIsRefusedOnce` | — | A stdin line over the 256 KiB request ceiling (ANTS-1659) gets exactly one JSON-RPC `-32600` reply with `id:null`; its tail is skipped, never parsed as a request, and the next request is answered. |
| `OversizedStdinRequestInPiecesIsRefusedOnce` | — | The same when the line arrives in pieces: the ceiling trips before its newline, one `-32600` is sent once the newline arrives, and the tail is skipped rather than parsed. |
| `OversizedStdinRefusalCarriesTheTrailingId` | — | ANTS-4709: an over-ceiling line ending `"id":N}` gets its `-32600` under id N, so a client matching by id sees the refusal. The next request is answered. |
| `OversizedStdinRefusalCarriesTheLeadingId` | — | An over-ceiling line opening with its `id` is refused under that id as soon as the ceiling trips, before its newline. The tail is skipped and the next request is answered. |
| `RepliesInFlightAtStdinEofAreStillSent` | — | ANTS-5320: a forwarded `get_text` (to a stub terminal that answers only when the test pumps events) and a `tools/list` are sent, then stdin is closed. `ants-mcpd` exits, and both ids have a reply. |
| `Ants7941RefusalNamesTheStartFolder` | — | ANTS-7941: started in a fixture directory, a `workflow_state` clear from another folder refuses `cwd_mismatch` naming the fixture as the folder the session started in, never a "focused tab"; `caller_cwd_info` for that folder answers `NoMatch` with a `note` saying `ants-mcpd` has no tab list. |
| `Ants7347LongReplyInPiecesIsRelayedWhole` | — | ANTS-7347: a server thread writes an 8 MiB reply in 4 KiB pieces; `mcpd::Forwarder` relays it byte for byte. |
| `Ants4845SlowTerminalIsATimeoutNotNoTerminal` | — | ANTS-4845: a `mcpd::Forwarder` with a 300 ms deadline, pointed at a socket that takes the request and never answers, refuses `code:"terminal_timeout"`, and its `hint` does not tell the caller to start Ants Terminal. |
| `Ants5912SentThenClosedIsReplyLost` | — | ANTS-5912: a socket that takes the request and closes without replying gets `code:"reply_lost"`, not `no_terminal`. The same code covers a reply cut off mid-line or over the size cap. |
| `Ants5912OversizeReplyHintAsksForLess` | — | ANTS-5912: a reply over the size cap gets `reply_lost` with a `hint` that says to ask for less, not that a read can be retried unchanged. |

INV-4 lives in `tests/features/mcp_dispatch_forward_completeness/` and INV-7
in `tests/features/mcp_tabspecific_contract/`, which own those contracts. INV-10
is the manual recipe in the parent spec's § 6.2. INV-12 is the existing
`McpMasterToggle.INV2_StartupGate` and `McpOrientation_Inv14.MainWindowExportsSocket`,
unmodified.

**Isolation.** The child inherits the bundle's `XDG_DATA_HOME` and
`XDG_CONFIG_HOME` sandbox (`tests/bundle_main_gui.cpp`), so it opens the test
process's store and never the user's. `ANTS_MCP_SOCKET` is always set, to a stub
or to a path with no listener, so no case forwards to a running terminal.

ANTS-8074: `ants-mcpd` is killed ten seconds after it starts to exit if its
teardown has not finished, whether or not a request is unanswered.
