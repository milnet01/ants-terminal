# ANTS-1883 — `session_orient` bundle verb

**Status:** shipped (resolved 2026-05-26; no CHANGELOG entry names ANTS-1883).
**Kind:** enhancement.
**Source:** ROADMAP.md ANTS-1883 (vestige-feedback-2026-05-26
Wishlist #3).

**Layman:** Every fresh session opens by asking three things:
"what state is this project in?" + "where do things live?" + "what
active sections does the roadmap have?". Today that's three MCP
calls + three ETag round-trips. A single bundle verb returning all
three saves the latency + token tax on every session start.

## 1. Problem

Sessions cold-start by composing `current_state` (ANTS-1569,
ETag-eligible) + `project_layout` (ETag-eligible) + `roadmap_query
mode:section_index status:"active"` (ETag-eligible) to orient
themselves. Each call costs a round-trip and (when state hasn't
changed) a 304 negotiation. Three separate ETags mean three
separate "did anything change?" checks, each potentially missing
the cache.

## 2. Surface

### 2.1 New verb

`session_orient` — a new MCP tool that composes the three
on-disk reads into one envelope. Behaviour:

```cpp
QJsonObject result;
result["ok"]   = true;
result["current_state"]   = <body of cmdCurrentState>;
result["project_layout"]  = <body of cmdProjectLayout>;
result["sections_index"]  = <body of cmdRoadmapQuery with
                             mode:"section_index" status:"active">;
```

> **Later extended** — beyond the original 3-verb core above, the
> bundle also embeds `active_bullets` + `server_build` (ANTS-1922 /
> ANTS-2073) and `codebase_index` (ANTS-2140 — a trimmed codebase-map
> summary; the call eagerly refreshes the index per ANTS-1637 so it is
> fresh at session start, with the per-call-volatile `generated_at_ms`
> / `refreshed_files` stripped to keep the bundle ETag stable).

Each upstream call is made with the same `caller_cwd` the caller
passed. The bundled ETag is computed at the dispatch layer over
the serialized envelope bytes, same as every other ETag-supported
tool.

Note on `mode:"section_index" + status:"active"`: per ANTS-1437
INV-7 as amended by ANTS-1848, the `status:"active"` filter is
NOT a no-op for section_index mode — it drops sections whose
`active_count_id_only` is 0 (the lean planning slice — exactly
what session-orientation needs). Without the filter the index
would include every shipped release block.

**Partial-failure contract.** When any upstream call returns
`ok:false`, the bundle's top-level `ok` is `false` AND the
failing upstream's verbatim refusal envelope is embedded at its
respective key. Succeeding upstreams still emit their bodies at
their keys; the caller can use those even on a partial failure.
The bundle's top-level `ok` is `true` IF AND ONLY IF all three
upstreams succeeded — the caller never has to merge partial data.

### 2.2 Dispatch + descriptor

Implementer touchpoints (four files, named explicitly so a
partial implementation can't ship):

- `src/remotecontrol_state.cpp` + `src/remotecontrol.h` —
  `RemoteControl::cmdSessionOrient` new method, same shape as
  `cmdSessionBrief` (removed in ANTS-5485).
- `src/mcptoolregistry.cpp` — add
  `registerToolProvider("session_orient", ..., rcDelegate(rc, &RemoteControl::cmdSessionOrient))`.
- `src/claudeintegration_orientation.cpp`, `src/claudeintegration_callpolicy.cpp` and
  `src/claudeintegration.cpp` — register in FOUR places:
  1. `tools/list` descriptor (the `session_orient` block, now in
     `src/claudeintegration_orientation.cpp`; the `sessionBriefTool`
     block was removed in ANTS-5485).
  2. `isEtagSupportedTool` allowlist (now in
     `src/claudeintegration_callpolicy.cpp`): add
     `"session_orient"`.
  3. `callerCwdContractFor` (now in
     `src/claudeintegration_callpolicy.cpp`): add an explicit row mapping
     `"session_orient"` → `Required` (matches `session_brief`
     precedent).
  4. `tokenCostFor` table (in `src/claudeintegration.cpp`): add `{"session_orient", {2500, 17000}}`
     — composer of three large reads, so the typical / worst-case
     bucket is the sum of the constituents.

### 2.3 No new caches

Composer-only. Each upstream call uses its existing cache; no
new cache shape is introduced. The bundle's ETag is one
sha256(payload) hash that flips when any of the three upstreams'
payloads flips — naturally combining the three independent
freshness signals into one.

**Trade-off.** The combined ETag flips MORE often than any
individual ETag would (any change to project state ⇒ bundle
miss). On a busy repo where only one component changes at a
time, three separate calls would 304 more frequently than the
bundle does. Cold-start orientation (Vestige's actual use case)
benefits from the bundle's one round-trip; warm-cache mid-session
polling is better served by the individual verbs.

## 3. Invariants

- **INV-1** — `session_orient` envelope on success carries
  `ok:true` plus the three keys
  `current_state`, `project_layout`, `sections_index`. Each
  key's value is the verbatim body of the upstream call (no
  re-shaping, no key renaming). *Test:*
  `tests/features/session_orient_bundle/test_session_orient_bundle.cpp::Inv1EnvelopeShape`.
- **INV-2** — `session_orient`'s `sections_index` upstream call
  uses `mode:"section_index"` AND `status:"active"`. Per
  ANTS-1437 INV-7 as amended by ANTS-1848, `status:"active"` is
  meaningful for section_index mode (drops sections with
  `active_count_id_only:0` — the lean planning slice). *Test:*
  `…::Inv2SectionsIndexModeAndStatus`.
- **INV-3** — `session_orient` is in `isEtagSupportedTool`. The
  dispatch-layer `applyEtagPattern` wraps the response, computing
  one sha256 over the serialized bundle bytes. *Test:*
  `…::Inv3EtagAllowlistMembership`.
- **INV-4** — `CallerCwdContract` for `session_orient` is
  `Required` (matches `session_brief`'s precedent). *Test:*
  `…::Inv4CallerCwdRequired`.
- **INV-5** — `tools/list` schema declares the new tool with a
  description naming all three composed verbs. *Test:*
  `…::Inv5ToolsListDescribesBundle`.
- **INV-6** — Top-level `ok` is `true` iff ALL three upstreams
  succeeded. On any upstream `ok:false`, the bundle's top-level
  `ok` is `false` AND the failing upstream's verbatim refusal
  envelope is embedded at its respective key. *Test:*
  `…::Inv6PartialUpstreamFailure`.
- **INV-7** — `tokenCostFor` table carries
  `{"session_orient", {2500, 17000}}` (or a similar bucket
  matching the bundled sum of the three constituents). *Test:*
  `…::Inv7TokenCostBucketRegistered`.

## 4. Tests

`tests/features/session_orient_bundle/` (added to `test_claude`
bundle, label `features;fast`). Source-grep style against
`cmdSessionOrient` + the registration sites in `src/claudeintegration_orientation.cpp`,
`src/claudeintegration_callpolicy.cpp` and `src/claudeintegration.cpp`.
Per project convention, each invariant first verified to FAIL
against pre-fix code (the `cmdSessionOrient` symbol absent), then
GREEN after the fix.

## 5. RAM / build cost

Zero new state. ~70 LoC composer in `cmdSessionOrient`, ~25 LoC
descriptor entry, ~15 LoC `isEtagSupportedTool` +
`callerCwdContractFor` + dispatch registration, ~120 LoC test →
**~230 LoC** total.

## 6. Migration

None. Additive verb. Existing `current_state`, `project_layout`,
`roadmap_query` calls byte-identical.

## 7. Tool-descriptor update

The `session_orient` descriptor block lives in
`src/claudeintegration_orientation.cpp`; the `sessionBriefTool`
block beside it was removed in ANTS-5485. Description: *"Single-call session-orientation bundle:
composes current_state (project / git / audit state) +
project_layout (where docs/specs/roadmap live) + roadmap_query
mode:section_index status:\"active\" (active roadmap sections)
into one envelope. Use as the first read on a fresh /clear
session — saves three MCP round-trips and three ETag misses vs
the per-verb-call orientation pattern (ANTS-1883)."*

## 8. Cross-doc impact

- `CLAUDE.md` (project) — no change (composer-only).
- `docs/standards/mcp-tools.md` — no change (no new contract).

## 9. Cold-eyes loop log

Rows live in [`../reviews/ANTS-1883-session-orient-bundle-verb-loop-log.md`](../reviews/ANTS-1883-session-orient-bundle-verb-loop-log.md).

## 10. ANTS-5166 amendment

`last_session` is an optional record of recent work from the project's
Claude Code transcripts. The shared MCP connection supplies no caller
session id. The worker chooses the newest main transcript idle for at least
60 seconds (`picked_by` is `newest_idle_60s`). It checks that the last
entry is within seven days, even for a recently touched file. No match
leaves the field absent and does not affect `ok`.

The worker reuses its last scrubbed record while the project, path, size
and file modification time match. It checks the age again on every call.
The record adds at most 2,500 compact JSON bytes. The bundle ETag covers
it before the usual `fields` projection. Current uncommitted changes stay
in `current_state`. See the [record contract](../../tests/features/session_digest/spec.md)
for the facts, redaction and trimming order. After compaction,
`session_returns` with `mode` set to `digest` reads the running session.
