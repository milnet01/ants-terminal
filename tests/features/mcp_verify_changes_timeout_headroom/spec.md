# ANTS-1579 — `verify_changes` `timeout_sec` end-to-end plumb

See `docs/specs/ANTS-1579-verify-changes-timeout-sec-end.md`. This spec.md mirrors the invariants the
test enforces.

## Contract

A caller-supplied `timeout_sec` actually reaches `runOneGate`'s
per-gate budget. A gate that runs under the supplied budget completes
naturally — it is NOT killed by the kill timer. Pairs with the
existing `verify_changes_engine.Inv11TimedOutGateReapsBackgroundedChild` for
bidirectional plumb coverage.

## Invariants

- **INV-1** — A 1 s `sleep 1` gate under `opts.timeoutSec=3` runs to
  completion (not killed).
- **INV-2** — On the headroom path the gate carries no "timeout"
  `skippedReason` (proves natural completion, not kill-on-expiry; no
  wall-clock bound is asserted).
- **INV-3** — `gateResult.exitCode == 0` and `gateResult.passed ==
  true` on the headroom path.
- **INV-4** — The `verify_changes` tool description names both the
  literal "tool-side" and "transport" keywords in proximity (within
  300 chars) so a Claude reader sees the asymmetry up front. (Source-
  scrape.)
- **INV-A** (ANTS-1628) — the success envelope carries `wall_clock_ms`,
  `pre_gate_ms` and `gate_ms`. (Source-scrape.)
- **INV-B** (ANTS-1628) — the tool description names those three fields in
  its phase-timing block. (Source-scrape.)
