# tokens_saved_chip — feature-conformance contract (ANTS-3572)

Source-grep wiring contract for the MCP tokens-saved status-bar chip +
persisted month / YTD / all-time aggregate. Full design:
`docs/specs/ANTS-3572-mcp-tokens-saved-status-bar.md`. The pure fold/sum/humanize math is covered by
`tests/features/token_usage_engine/` (FOLD-*/HUMAN-1). This bundle locks the
cross-file wiring that a pure test can't reach, and the config keys:
`TokensSavedDefaults` (the chip flag defaults on, the three data keys empty),
`TokensSavedRoundTrip` (they persist after `save()`) and
`TokensSavedDataSettersAreStoreOnly` (ANTS-3572 INV-7: a data setter alone
writes nothing).

- **TSC-1 (INV-6)** — `ClaudeIntegration` declares `tokensSavedUpdated(qint64)`
  and `tokenSessionEnding()`; the report-valued (non-zero) `emit
  tokensSavedUpdated` lives in `recordDispatch` (the single dispatch hook).
- **TSC-2 (INV-2/INV-3)** — `endTokenSession()` is the *only* body containing
  `m_tokenUsage.reset()` and emits `tokenSessionEnding` before it; the
  initialize handler and `resetTokenUsage()` both delegate to it; `MainWindow`
  defines `foldTokenSavingsIntoConfig`, calls `endTokenSession()` in
  `closeEvent`, and connects `tokenSessionEnding` to the fold slot with no
  `Qt::QueuedConnection` argument.
- **TSC-3 (INV-5/INV-11)** — the chip update slot gates `show()` on
  `claudeTokensSavedChipEnabled()`, and hides it when stored plus session
  savings are `<= 0`;
  the chip is added after the context bar.
- **TSC-4 (INV-7)** — no persistence (`setClaudeTokensSaved…`) in the dispatch
  layer.
- **TSC-5 (INV-10)** — the four aggregate fields are set on the verb response;
  they are absent from the `token_usage` input schema.
- **TSC-6 (INV-4)** — the fold derives its bucket key with
  `toString("yyyy-MM")`.
- **TSC-7 (INV-12)** — the fold never references `totalFailedBytes`.
- **TSC-8 (INV-1)** — the summary combines a stored getter with the live
  session total.
- **TSC-9 (ANTS-5092)** — the `tokensSavedUpdated` connection in
  `claudestatuswidgets.cpp` starts `m_tokensSavedRefresh`, a single-shot
  timer, instead of calling `refreshTokensSavedChip()` itself. A burst of
  MCP calls then costs one refresh, not one config stat, one path
  canonicalisation and one report build per call.
- **TSC-10 (ANTS-7346)** — `refreshTokensSavedChip` reads the ants-mcpd peer
  snapshots only when `m_peerUsageStale` is set or the last read is
  `kPeerUsageMaxAgeMs` old, and keeps the last totals otherwise. The age
  limit keeps the totals moving when the directory watcher is missing or
  stops. `MainWindow` sets it through `markPeerUsageStale()`
  when the snapshot directory changes (the peer-fold throttle) and when a
  fold releases snapshots (`settleClaimedPeers`). A burst of the terminal's
  own calls then reads no snapshot.
