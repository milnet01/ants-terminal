# Feature spec: MCP per-tool rate-limit / quota (ANTS-1356)

Per-(toolName, callerCwd) sliding-window rate-limit on the MCP
dispatcher. Five tiers: SharedLookup (480 calls/60 s), Cheap (60
calls/60 s), BriefAssembly (30 calls/60 s), Expensive (10 calls/60 s),
ControlPlane (uncapped).
Refuses with
`{ok:false, code:"rate_limited", retry_after_ms}` when the bucket
is full. See `docs/specs/ANTS-1356-mcp-per-tool-rate-limit.md` for the full design.

## Invariants

- **INV-1 / under-cap accepts.** A call below the cap returns 0
  (accepted) and appends the timestamp to the bucket.
- **INV-2 / at-cap refuses with positive retry_after_ms.** Exactly
  `capPerWindow` Expensive calls within the 60 s window cause the
  next call to refuse with `retry_after_ms = (ts[0] + 60'000) - now`.
- **INV-3 / post-window allowed again.** A call at
  `nowMs ≥ oldest_ts + windowMs` is accepted; the prune-front step
  drops the expired entry.
- **INV-4 / ControlPlane never refuses.** A `ControlPlane` tool
  always returns 0 and does not grow `m_rateLimitBuckets`.
- **INV-5 / cache hits consume.** Source-grep proves
  `rateLimitCheck` runs BEFORE `tryGetIdempotentReadCache` so a
  cacheable tool at the cap refuses even when the underlying call
  would be cache-served.
- **INV-6 / stale entries pruned.** After all entries fall out of
  the window, the next rateLimitCheck on that key drops them and
  accepts the call, so the bucket's depth is 1. The map entry stays;
  INV-7 bounds the map.
- **INV-7 / map cap enforced.** `m_rateLimitBuckets` never exceeds
  `kRateLimitMapCap = 256` entries; insertion at the cap evicts
  the bucket with the oldest most-recent timestamp.
- **INV-8 / per-(tool, cwd) isolation.** `("audit_run", "/proj/A")`
  and `("audit_run", "/proj/B")` get independent buckets.
- **INV-9 / caller-cwd-less buckets share.** Two `tab_list`
  calls with empty `caller_cwd` count toward the same
  `(toolName, "")` bucket.
- **INV-10 / refusal routed through recordDispatch.** Source-grep
  proves the refusal branch sets `dispatchResult = "rate_limited"`
  and that `recordDispatch` is called with `dispatchResult`
  (not the literal `"ok"`).
- **INV-11 / refusal envelope shape.** Source-grep verifies the
  envelope has `ok:false`, `code:"rate_limited"`, `retry_after_ms`,
  and an `error` string.
- **INV-12 / order vs caller_cwd_required.** Source-grep verifies
  the `caller_cwd_required` check in `mcpToolsCall` runs before
  the rate-limit branch.
- **INV-13 / tier classification source-grep.** The ControlPlane
  allowlist contains exactly the five expected tools; the
  Expensive list contains the documented heavy verbs.
- **INV-14 / test-only cap override.** `setRateLimitCapsForTest`
  + `resetRateLimitCapsForTest` round-trip cleanly.
- **INV-15 / probe accessors.** `rateLimitBucketCountForTest()`
  and `rateLimitBucketDepthForTest(tool, cwd)` return correct
  values on empty / one-entry / post-prune-empty states.
- **INV-16 / monotonic clock declared.** Source-grep verifies a
  `QElapsedTimer s_rateLimitClock` lives in an anonymous namespace in
  `claudeintegration.cpp` and is started in the constructor.
- **INV-19 / bucket key memoised (ANTS-5090).** `rateLimitCheck`
  resolves a raw `caller_cwd` to its canonical key at most once per
  30 s: a call inside that window reuses the stored key, and a call at
  or past it resolves again. Each raw value still maps to exactly one
  canonical key, so INV-8's synonym collapse (ANTS-1771) holds. The
  memo is keyed on the raw string, capped, and cleared when full.
- **INV-20 / a cap of 0 refuses (ANTS-6626).** With a tier's cap at 0,
  `rateLimitCheck` refuses every call, the first of a window included,
  and adds no bucket.
- **INV-21 / the two-argument override is whole (ANTS-6626).**
  `setRateLimitCapsForTest(cheap, expensive)` clears an earlier
  BriefAssembly override, so that tier is back at its default of 30.
- **INV-22 / roadmap_query fits parallel helpers (ANTS-7306).**
  `roadmap_query` is in its own SharedLookup tier, capped at 480 calls a
  minute: helpers sharing one `caller_cwd` share its bucket, and seven of
  them each keep the Cheap rate. The 481st call of a minute refuses, and
  the other Cheap verbs keep their cap of 60.
- **INV-23 / the code-reading verbs fit parallel lanes (ANTS-7815).**
  `workspace_search`, `read_region`, `read_regions`, `read_spill`,
  `file_outline`, `find_definition`, `find_caller` and `trace` are in the
  SharedLookup tier, each with its own bucket of 480 calls a minute.
- **The refusal says the cap is shared (ANTS-7826).** `rateLimitMessage`
  says the cap is per tool and `caller_cwd`, shared by every session and
  agent calling from that folder, and suggests one regex query or one
  `ids:[...]` fetch; the dispatcher's refusal uses it.
