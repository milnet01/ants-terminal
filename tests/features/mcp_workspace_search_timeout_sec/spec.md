# ANTS-1565 — `workspace_search` configurable wall-clock budget

See `docs/specs/ANTS-1565-workspace-search-configurable-wall-clock.md` for the full design + rationale. This
spec.md mirrors the invariants the test enforces.

## Contract

`workspace_search` accepts an optional `timeout_sec` integer arg that
overrides the default rg wall-clock budget. The default is raised from
2 s (ANTS-1248) to 5 s (ANTS-1565). The effective value is echoed on
every response envelope; on hard-kill the error envelope also carries a
fallback hint.

## Invariants

- **INV-1** — `kWorkspaceSearchHardKillMs` constant has the value 5000.
- **INV-2** — `cmdWorkspaceSearch` parses `timeout_sec` and clamps it
  against `kWorkspaceSearchMinBudgetMs` (1000) /
  `kWorkspaceSearchMaxBudgetMs` (30000); out-of-range falls back to
  default. The test drives the verb and reads the echoed value.
- **INV-3** — the hard-kill error envelope (sent only when no match was
  parsed, in any mode — ANTS-5711) carries a `hint` field naming the
  three viable next steps.
- **INV-4** — the ok:true and hard-kill envelopes both carry the
  effective `timeout_sec` field (in seconds). A successful reply carries it
  only when `verbose`, truncated, or not the default (ANTS-7907).
- **INV-5** — the `workspace_search` inputSchema in
  `claudeintegration.cpp` declares `timeout_sec` as an integer property
  with `default: 5`, `minimum: 1`, `maximum: 30`.
- **INV-6** — the `workspace_search` tool description mentions
  `timeout_sec` and the new default of 5 seconds.
- **INV-7** — (ANTS-5893) the `timeout_sec` description does not call an
  out-of-range value clamped: it uses the default.
