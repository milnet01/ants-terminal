# ANTS-1894 — Near-miss telemetry: log gate-hit-but-blocked decisions

**Status:** accepted (2026-05-27); amended 2026-06-02 by **ANTS-1946**
(new INV-14 — suppress `target_equals_current` near-misses) +
**ANTS-1947** (INV-10 `Σ by_blocked_by ≥ total` clarification).
Original cold-eyes loops 1–5 folded; the loop was paused at the
`--max-loops=5` runaway-guard cap at the user's gate (see § 10
convergence note). The 2026-06-02 amendment ran its own cold-eyes
loop — see § 10 *Amendment loop (2026-06-02)*.
**Kind:** implement.
**Source:** ROADMAP.md ANTS-1894 (in-session-2026-05-26 — ANTS-1891
brainstorm; diagnostic gap surfaced once the trust-signal v2 headline
read "auto-switch ON (floor=haiku) in this project: no switches yet"
with no way to tell *why* no switch had fired).

**Layman:** When the auto-model-switcher decides NOT to switch, Ants
now writes down why; the end-of-session summary tells you something
like "switcher held back 42 times today, mostly because you were
typing in the composer" instead of "no switches yet" with no
explanation.

**Pairs with:** ANTS-1891 (trust signal v2 — once near-miss is recorded,
"insufficient data" can be qualified as "0 firings but 47 near-misses
dominated by composer_not_empty" instead of an opaque silence).
**Composes with:** ANTS-1735 §2.3 (the gate this spec instruments) and
the ANTS-1735 ledger contract (this spec adds a *sibling* ledger, not
a change to the existing one).
**Blocker for:** ANTS-1895 (dry-run mode reuses this spec's emit /
throttle / stats infrastructure to record `would_have_switched`
records); ANTS-1896 (recommender confidence calibration uses the
near-miss + dry-run distributions to pick a confidence floor). The
dependency-driven sequencing 1894 → 1895 → 1893 → 1896 was agreed
in-session.

## 1. Problem

The auto-switcher's decide gate
(`src/modelautoswitch.cpp` `decide`, L14–36) short-circuits at the
first failing guard and returns an empty `Decision`. The controller
(`src/claudestatuswidgets.cpp` L1417–1418) silently drops the result.
Nothing is recorded when a switch was *almost* fired but blocked.

On 2026-05-26 the live ledger for
`/mnt/Games/Scripts/Linux/Ants_Terminal` held 0 firing records
(`model_switch_stats` headline: `"in this project: no switches yet"`).
A user asking "why doesn't the auto-switcher fire in this project?"
cannot today distinguish four very different states:

1. The recommender silently agrees with the current tier on every
   tick — the switcher would have done nothing anyway, regardless of
   guards. The "feature dormant because the recommender approves of
   the current tier" case.
2. The recommender disagrees, but the user is always typing in the
   composer (`composerEmpty=false`) — every tick the switcher hits the
   gate, wants to switch, but is blocked by INV-3.
3. The recommender disagrees, the composer is idle, but the dwell
   floor (default 90 s, configurable to 1800 s) is never met because
   the user closes the tab inside 90 s.
4. The recommender disagrees, every other guard passes, but the
   per-project override cool-down (ANTS-1890, 10 min) has been active
   since an earlier override.

Each of (1)–(4) wants a different remedy (lower the recommender's
confidence floor; relax the composer guard; lower min-dwell; tune the
override cool-down). With no observable record of "gate evaluated,
declined to fire, here is why," neither the user nor a future change
can pick the right remedy.

The diagnostic question repeats at every brainstorm of the autoswitch
lane — ANTS-1891 §1 problem (d), ANTS-1893's "I haven't seen it
change once since the implementation" framing, and the ANTS-1896
confidence-threshold calibration all need this data. Without near-miss
telemetry every further calibration is a guess.

## 2. Surface

Four concerns. Pure-infra: no new external libraries, no MCP tool
additions (one new mode on an existing tool), no schema break for the
firing ledger, no behavioural change to the firing-side path.

### 2.1 `ModelAutoSwitch::decide` — evaluate-all refactor

Today `decide()` short-circuits on the first failing guard (`return d`
at lines 16, 17, 18, 24, 25, 26, and 30–31 — the last guard is the
ANTS-1890 override cool-down whose `if` wraps across two source
lines, with the `return d` landing on L31). For near-miss telemetry the
caller needs **the full list of guards that would have blocked the
switch on this tick**, not just the first one. Refactor `decide()` to
evaluate every guard and accumulate blocker reasons into a list. The
"would have fired" path is unchanged bit-for-bit — when the
accumulated list is empty, `act=true` and `tierArg` is computed
exactly as today.

Extend `Decision` (`src/modelautoswitch.h` L41–44):

```cpp
struct Decision {
    bool        act = false;
    QString     tierArg;          // unchanged
    QStringList blockedBy;        // NEW — populated when act=false (see § 2.2)
    ModelRecommender::Tier currentTier     = ModelRecommender::Tier::Sonnet;
    ModelRecommender::Tier recommendedTier = ModelRecommender::Tier::Sonnet;
};
```

`currentTier` echoes `gate.current`; `recommendedTier` is the
*clamped* target (`clampToFloor(gate.recommended, gate.floor)`) so the
caller doesn't recompute. Both are set on every call regardless of
`act` (the near-miss record needs them whether or not the switch
fired).

Replace the body of `decide()` (`src/modelautoswitch.cpp` L14–36)
with the evaluate-all form:

```cpp
Decision decide(const Gate &g) {
    Decision d;
    d.currentTier = g.current;
    const ModelRecommender::Tier target = clampToFloor(g.recommended, g.floor);
    d.recommendedTier = target;

    if (!g.enabled)                          d.blockedBy << QStringLiteral("auto_switch_disabled");
    if (g.focusedState != ClaudeState::Idle) d.blockedBy << QStringLiteral("focused_state_not_idle");
    if (!g.composerEmpty)                    d.blockedBy << QStringLiteral("composer_not_empty");
    if (target == g.current)                 d.blockedBy << QStringLiteral("target_equals_current");
    if (g.ticksTargetStable < kStableTicks)  d.blockedBy << QStringLiteral("ticks_target_stable_insufficient");
    if (g.msSinceLastSwitch < effectiveMinDwellMs(g))
                                             d.blockedBy << QStringLiteral("dwell_time_insufficient");
    if (g.msSinceLastOverride >= 0
            && g.msSinceLastOverride < kOverrideCooldownMs)
                                             d.blockedBy << QStringLiteral("override_cooldown_active");

    if (d.blockedBy.isEmpty()) {
        d.act     = true;
        d.tierArg = ModelRecommender::tierName(target);
    }
    return d;
}
```

Where `effectiveMinDwellMs(g) = std::max(kMinDwellMs, g.configuredMinDwellMs)`
is a file-static helper inside `modelautoswitch.cpp` that folds in the
configurable min-dwell floor the controller pre-checks today (see
§ 2.2). The 7 blocker tokens are the v1 canonical taxonomy (extended to
9 by ANTS-1917 + ANTS-1959) — see INV-9 for the stability contract.

`Decision`'s `tierArg` stays empty (the existing default) when
`act=false` — no caller reads `tierArg` on a non-acting decision, and
keeping it empty makes the near-miss record's "would have switched
to" derive solely from `recommendedTier` (a tier enum), not a string
that might mismatch `tierName(recommendedTier)`.

### 2.2 `ModelAutoSwitch::Gate` — `configuredMinDwellMs`

Add one field to `Gate` (`src/modelautoswitch.h` L25–39, slotting
alongside `msSinceLastSwitch`):

```cpp
qint64 configuredMinDwellMs = kMinDwellMs;   // NEW — per-config dwell floor;
                                             // slot between msSinceLastSwitch
                                             // (currently L33) and
                                             // msSinceLastOverride (currently
                                             // L38) so it reads as a
                                             // dwell-family field.
```

Default value `kMinDwellMs` (90 s) means a v1 caller that constructs
a `Gate` without setting the field behaves bit-for-bit as today
(`max(kMinDwellMs, kMinDwellMs) == kMinDwellMs`). The controller is
updated in § 2.4 to set it from `autoCfg.value("min_dwell_sec")` and
**drop** the pre-decide short-circuit at L1415 so the new gate-level
check is reached.

### 2.3 `modelnearmissledger.{h,cpp}` — new module

New TU pair in **`ants_core_lib`** — placed alongside
`modelswitchledger.cpp` (`CMakeLists.txt` L230 SRC list), parallel to
the firing ledger and reachable from `RemoteControl::cmdModelSwitchStats`
(also in `ants_core_lib`) without cross-lib calls. The producer side
(`maybeEmitNearMiss` on `ClaudeStatusBarController` in
`ants_claude_lib`) calls across libs the same way it already does for
`ModelSwitchLedger::appendRecord`. Mirrors the existing
`modelswitchledger` writer + reader pattern.

**File layout:**

```
src/modelnearmissledger.h         — public API
src/modelnearmissledger.cpp       — Record, append, evict, parse, stats
```

**Record struct** (`src/modelnearmissledger.h`):

```cpp
struct Record {
    QString     ts;                  // ISO-8601 UTC, second precision
                                     // ("2026-05-27T09:30:00Z") via the
                                     // reused ModelSwitchLedger::nowIso8601()
                                     // helper — Qt::ISODate format.
    QString     sessionId;           // ClaudeIntegration::lastHookSessionId() or ""
    QString     project;             // focused tab shellCwd()
    QString     currentTier;         // "haiku" | "sonnet" | "opus"
    QString     recommendedTier;     // "haiku" | "sonnet" | "opus" (clamped)
    QStringList blockedBy;           // ordered subset of the 7 taxonomy tokens
    // Gate snapshot — small ints/bools, no nested objects, for cheap JSON.
    bool        composerEmpty   = true;
    QString     focusedState;        // ClaudeState as lowercase snake_case
                                     // ("not_running"|"idle"|"thinking"|"tool_use"|"compacting")
    int         ticksTargetStable = 0;
    qint64      dwellMs           = 0;
    qint64      msSinceLastOverride = -1;
};
```

**JSON shape** (one line per record, `QJsonDocument::Compact`):

```json
{"ts":"2026-05-27T09:30:00Z","session_id":"abc123","project":"/path/to/proj",
 "current_tier":"opus","recommended_tier":"haiku","blocked_by":["composer_not_empty","dwell_time_insufficient"],
 "composer_empty":false,"focused_state":"thinking","ticks_target_stable":1,
 "dwell_ms":45000,"ms_since_last_override":-1}
```

snake_case JSON keys match the existing firing-ledger key style.

**Public API** (`src/modelnearmissledger.h`):

```cpp
namespace ModelNearMissLedger {

constexpr qint64 kMaxLedgerBytes = 256 * 1024;   // matches firing ledger
constexpr qint64 kStatsWindowMs  = 24 * 60 * 60 * 1000;   // 24 h cutoff used
                                                          //   by statsSlim /
                                                          //   statsFull

struct Record { /* as above */ };

QString defaultLedgerPath();        // ~/.cache/ants-terminal/model-switch-nearmiss.jsonl
QJsonObject toJson(const Record &r);
Record      fromJson(const QJsonObject &o);   // missing fields → struct defaults (INV-13)

bool appendRecord(const QString &ledgerPath, const Record &r);
QList<Record> readRecords(const QString &ledgerPath);

// Aggregation. Returns the slim near_misses block that
// model_switch_stats folds into its default envelope (§ 2.5).
struct StatsSlim {
    int     total24h        = 0;
    QString dominantBlocker;        // "" when total24h == 0
};
StatsSlim statsSlim(const QList<Record> &recs,
                    const QString       &projectScope,   // "" for global
                    qint64               nowMs);

// Full breakdown — returned when model_switch_stats is called with
// mode:"near_misses" (§ 2.5).
QJsonObject statsFull(const QList<Record> &recs,
                      const QString       &projectScope,
                      qint64               nowMs);

}  // namespace ModelNearMissLedger
```

**Eviction.** Mirrors `ModelSwitchLedger::evictToCap`
(`src/modelswitchledger.cpp` L109–126) — drop whole oldest lines
until total ≤ `kMaxLedgerBytes`. **No pending-pinning**: near-miss
records have no outcome backfill, so the firing-ledger's
`isPendingLine` skip is omitted and every line is fair game. The
newest line is never dropped (matches the firing ledger's
`lines.size() > 1` guard — keeps the file non-empty on a degenerate
over-cap append).

**File perms.** `setOwnerOnlyPerms` (0600), same as the firing ledger.

**Timestamp helpers.** `ModelNearMissLedger` reuses the firing-
ledger helpers `ModelSwitchLedger::nowIso8601()`
(`src/modelswitchledger.cpp:499–501`, second-precision Qt::ISODate)
on the write side and `ModelSwitchLedger::parseIso8601Ms()`
(`src/modelswitchledger.cpp:503–507`) on the stats / window-filter
side — no parallel helper, no format divergence between the two
ledgers.

**`statsSlim` algorithm:**

```
filter recs to (nowMs - parseIso8601Ms(ts) <= kStatsWindowMs) AND (projectScope == "" OR project == projectScope)
total24h = size of filtered list
dominantBlocker = the blocker token with the highest occurrence count
                  across all filtered records' blocked_by arrays
                  (ties broken by taxonomy order; "" if total24h == 0)
```

A record contributes one count per *distinct* token it carries (a
record with `["composer_not_empty", "dwell_time_insufficient"]`
contributes +1 to each of those two counters). This matches the
"why did the switcher hold back this minute" semantics — a tick can
be blocked for multiple reasons and each should be visible.

**`statsFull` envelope:**

```json
{
  "ok": true,
  "mode": "near_misses",
  "scope": "project",
  "window_24h": {
    "total": 42,
    "by_blocked_by": {
      "composer_not_empty": 31,
      "dwell_time_insufficient": 14,
      "override_cooldown_active": 3
    },
    "dominant_blocker": "composer_not_empty",
    "distinct_signatures": 5,
    "idle_end_suppressed": 7
  },
  "all_time": {
    "total": 187,
    "by_blocked_by": { /* … */ },
    "distinct_signatures": 12,
    "idle_end_suppressed": 30
  },
  "headline": "42 near-misses in last 24 h, dominated by composer_not_empty (74%)"
}
```

Note the `by_blocked_by` values sum to 48 against `window_24h.total`
of 42 — `Σ by_blocked_by ≥ total` is expected (INV-10), not a bug:
multi-gate near-misses contribute one count per distinct token, so
`total` counts events while `by_blocked_by` counts gate-hits.

`distinct_signatures` is the count of distinct `blocked_by` arrays
seen (after sorting tokens within each array) — diagnostic value for
"the recommender's blockage shape is consistent across the window"
vs "it's hitting many different walls."

### 2.4 Controller — emit-on-signature-change

Update `src/claudestatuswidgets.cpp` `refreshAutoModelSwitch`
(declaration at L1319, body runs to L1446):

1. **Line 1415 short-circuit removed.** The configurable min-dwell
   now lives in the Gate as `configuredMinDwellMs` (§ 2.2). decide()
   handles it via `effectiveMinDwellMs(g)`. Without this removal the
   "dwell_time_insufficient" near-miss reason for *configured* dwell
   (≠ 90 s) would never fire.

2. **Gate construction (L1400–1409)** gains one assignment:

   ```cpp
   gate.configuredMinDwellMs = minDwellMs;
   ```

   The existing `minDwellMs` local at L1385–1386 is reused as-is —
   note that local is **already in milliseconds** (the
   seconds-to-ms conversion `* 1000` lives on L1386:
   `static_cast<qint64>(autoCfg.value("min_dwell_sec").toInt(90)) * 1000`).
   No extra config lookup or unit conversion needed.

3. **Post-decide branch (L1418):**

   ```cpp
   const ModelAutoSwitch::Decision dec = ModelAutoSwitch::decide(gate);
   if (!dec.act) {
       maybeEmitNearMiss(dec, gate, projectRoot, nowMs);
       return;
   }
   // (existing firing-side path unchanged — § 2.5 of ANTS-1735)
   ```

   `maybeEmitNearMiss` is a new private method on
   `ClaudeStatusBarController` that owns the throttle / signature
   state (§ 2.5).

4. **Two new private members on `ClaudeStatusBarController`**
   (`src/claudestatuswidgets.h`):

   ```cpp
   QHash<QString, QStringList> m_nearMissLastSigByProject;   // project -> last blocked_by
   QHash<QString, qint64>      m_nearMissLastEmitMsByProject; // project -> last emit ts
   ```

   Both keyed on `projectRoot` (the focused tab's `shellCwd()`).
   Process-local; not persisted to disk (state is cheap to rebuild
   on relaunch — the very next tick that sees a different signature
   from "" emits one record).

### 2.5 `maybeEmitNearMiss` — emit-on-change rule

New private method on `ClaudeStatusBarController`:

```cpp
void ClaudeStatusBarController::maybeEmitNearMiss(
        const ModelAutoSwitch::Decision &dec,
        const ModelAutoSwitch::Gate     &gate,
        const QString                   &projectRoot,
        qint64                           nowMs)
{
    if (dec.blockedBy.isEmpty()) return;  // defensive — act must be false
    if (projectRoot.isEmpty())   return;  // can't key the throttle

    // Sort tokens for a stable, order-independent signature comparison.
    // The emitted record preserves the original order so the diagnostic
    // chain ("typing AND past cool-down") reads in evaluation order.
    QStringList sig = dec.blockedBy;
    std::sort(sig.begin(), sig.end());

    const QStringList &lastSig = m_nearMissLastSigByProject.value(projectRoot);
    const qint64       lastMs  = m_nearMissLastEmitMsByProject.value(projectRoot, 0);

    if (sig == lastSig) return;                          // INV-5 — same shape, skip
    if (nowMs - lastMs < kNearMissEmitFloorMs) return;  // INV-6 — 5 s floor

    ModelNearMissLedger::Record r;
    r.ts                  = ModelSwitchLedger::nowIso8601();
    // `m_integration` is the existing `ClaudeIntegration *` member on
    // ClaudeStatusBarController (declared in claudestatuswidgets.h).
    r.sessionId           = m_integration ? m_integration->lastHookSessionId() : QString();
    r.project             = projectRoot;
    r.currentTier         = ModelRecommender::tierName(dec.currentTier);
    r.recommendedTier     = ModelRecommender::tierName(dec.recommendedTier);
    r.blockedBy           = dec.blockedBy;       // original order, not sorted
    r.composerEmpty       = gate.composerEmpty;
    r.focusedState        = claudeStateName(gate.focusedState);
    r.ticksTargetStable   = gate.ticksTargetStable;
    r.dwellMs             = gate.msSinceLastSwitch;
    r.msSinceLastOverride = gate.msSinceLastOverride;

    ModelNearMissLedger::appendRecord(
        ModelNearMissLedger::defaultLedgerPath(), r);

    m_nearMissLastSigByProject[projectRoot]    = sig;
    m_nearMissLastEmitMsByProject[projectRoot] = nowMs;
}
```

Constant declared in `src/claudestatuswidgets.h`:

```cpp
static constexpr qint64 kNearMissEmitFloorMs = 5 * 1000;   // 5 s per project
```

`claudeStateName(ClaudeState)` is a **new** file-static helper added
in `src/claudestatuswidgets.cpp` (no equivalent exists today — grep
confirms `claudestateresolver.cpp:34`'s switch maps to
`Display::Idle`-style glyph enums, a different domain). The new
helper is a 5-case switch over the enum at `src/claudeintegration.h`
L47–53, returning lowercase snake_case: `ClaudeState::NotRunning →
"not_running"`, `Idle → "idle"`, `Thinking → "thinking"`,
`ToolUse → "tool_use"`, `Compacting → "compacting"`.

### 2.6 `model_switch_stats` — slim block + `mode:"near_misses"` arm

Update `src/remotecontrol.cpp` `cmdModelSwitchStats` (L7553):

1. **Default mode (no `mode` arg, or `mode:"firings"`)** — unchanged
   firing envelope per ANTS-1891, plus one new key:

   ```json
   "near_misses": {
     "total_24h": 42,
     "dominant_blocker": "composer_not_empty"
   }
   ```

   The slim block is computed by calling
   `ModelNearMissLedger::statsSlim` (§ 2.3) with the same `scope` and
   `projectRoot` the firing aggregator uses.

   The slim block is ALWAYS present (~30 bytes when empty:
   `{"total_24h":0,"dominant_blocker":""}`) so callers can rely on
   the field's presence per INV-12 (no version-sniffing).

2. **`mode:"near_misses"`** — new mode. Returns the `statsFull`
   envelope (§ 2.3) instead of the firing envelope. Mutually
   exclusive with `mode:"firings"` (the default). An unknown mode
   value returns `code:"bad_mode"`.

3. The tool descriptor in `src/claudeintegration.cpp` (the
   `model_switch_stats` entry — the descriptor block runs from
   ~L2152 to the `tools.append(t);` at L2225) gains:

   - Schema: `mode` enum `["firings","near_misses"]`, default
     `"firings"`. Slots into the existing `props` object alongside
     `caller_cwd` / `etag_match` / `fields` / `scope`. Per
     `docs/standards/mcp-tools.md` § 10 schema-hygiene checklist:
     (a) `additionalProperties:false` on the inputSchema continues
     to hold (additive `props` entry); (b) `mode` is **NOT** added
     to `required[]` (it defaults to `"firings"` — making it
     required would break the additive contract in INV-12 / § 6);
     (c) per-property `description` is set on the `mode` prop
     itself ("Optional mode arm; `\"firings\"` (default) returns
     the firing envelope with a slim near-miss block; `\"near_misses\"`
     returns the full near-miss breakdown.").
   - Description: appended sentence — "ANTS-1894 — envelope
     additionally carries a slim `near_misses:{total_24h,
     dominant_blocker}` block; pass `mode:\"near_misses\"` for the
     full blocker breakdown."

4. **`fields=` projection (ANTS-1720)** composes — a caller passing
   `fields:["near_misses"]` gets only that subtree, useful for the
   end-of-session summary (see auto-memory entry
   `feedback_model_switch_stats_each_session.md`).

5. **ETag** — the envelope's ETag computation already covers all
   top-level fields. Adding `near_misses` to the body naturally bumps
   the ETag whenever the near-miss ledger changes. No special
   handling needed.

## 3. Invariants

- **INV-1** — `decide()` returns `act=true` if and only if
  `blockedBy.isEmpty()`. When `act=true`, `tierArg` equals
  `ModelRecommender::tierName(recommendedTier)` (where
  `recommendedTier` is the *clamped* target per INV-4 — preserves
  ANTS-1735 INV-7's contract that `tierArg` derives from
  `clampToFloor(recommended, floor)` and nothing else). Any gate
  state that fired a switch pre-1894 still fires now. *Test:*
  `tests/features/model_near_miss_ledger/test_decide_act_iff_unblocked.cpp`.
- **INV-2** — For each of the 7 guards in § 2.1, `decide()` appends
  the canonical blocker token to `blockedBy` when (and only when) the
  guard fails. A gate that fails N guards produces a `blockedBy` list
  of length N with tokens in the evaluation order shown in § 2.1
  (`auto_switch_disabled` first; `override_cooldown_active` last).
  *Test:*
  `tests/features/model_near_miss_ledger/test_decide_all_blockers.cpp`
  (table-driven over a representative subset of the 2^7 guard
  combinations; verifies token order matches evaluation order).
- **INV-3** — `effectiveMinDwellMs(g)` equals
  `std::max(kMinDwellMs, g.configuredMinDwellMs)`. A `Gate` with
  `configuredMinDwellMs = 0` (degenerate input) still respects the
  hard 90 s floor. A `Gate` with `configuredMinDwellMs = 300_000`
  (5 min) requires 5 min of dwell. *Test:*
  `tests/features/model_near_miss_ledger/test_effective_min_dwell.cpp`.
- **INV-4** — `Decision.currentTier` and `Decision.recommendedTier`
  are set on every `decide()` call regardless of `act`.
  `recommendedTier` is the *clamped* target
  (`clampToFloor(g.recommended, g.floor)`), not the raw
  `g.recommended`. *Test:*
  `tests/features/model_near_miss_ledger/test_decision_tiers_always_set.cpp`.
- **INV-5** — `maybeEmitNearMiss` writes a record iff
  `sort(dec.blockedBy) != sort(m_nearMissLastSigByProject[project])`.
  Two consecutive ticks with the same (post-sort) signature produce
  exactly one record. The signature is order-independent; the
  *recorded* `blocked_by` field preserves evaluation order. *Test:*
  `tests/features/model_near_miss_ledger/test_emit_on_sig_change.cpp`.
  *(amended by ANTS-1946 INV-14 — a decision whose `blocked_by`
  contains `target_equals_current` is suppressed BEFORE this rule is
  evaluated, so it never participates in the signature comparison and
  never updates the throttle state.)*
- **INV-6** — `maybeEmitNearMiss` skips emission when
  `nowMs - m_nearMissLastEmitMsByProject[project] < kNearMissEmitFloorMs`
  (5 s). A second signature transition inside the floor is dropped —
  not deferred, not queued — and the throttle state is NOT updated
  (so a third transition past the floor still fires, regardless of
  whether the second was suppressed). *Test:*
  `tests/features/model_near_miss_ledger/test_emit_floor_throttle.cpp`.
- **INV-7** — The on-disk file at
  `ModelNearMissLedger::defaultLedgerPath()` resolves to
  `~/.cache/ants-terminal/model-switch-nearmiss.jsonl` (XDG_CACHE_HOME
  honoured), is created with mode 0600, and is one JSON-per-line
  (no array wrapper, no comments, no leading/trailing whitespace).
  *Test:*
  `tests/features/model_near_miss_ledger/test_ledger_file_shape.cpp`.
- **INV-8** — `appendRecord` after a write that would exceed
  `kMaxLedgerBytes` (256 KiB) evicts whole oldest lines until ≤ cap;
  the newest line is never dropped. No mid-line truncation. (Mirrors
  ANTS-1735 ledger INV-10; no pending-pinning — every line is fair
  game.) *Test:*
  `tests/features/model_near_miss_ledger/test_evict_to_cap.cpp`.
- **INV-9** — The 7 blocker tokens (`auto_switch_disabled`,
  `focused_state_not_idle`, `composer_not_empty`,
  `target_equals_current`, `ticks_target_stable_insufficient`,
  `dwell_time_insufficient`, `override_cooldown_active`) are the
  v1 taxonomy. They are stable handles — never renamed or
  renumbered once written to disk. Adding a new token requires a
  superseding spec and is gated on the same compatibility rule as
  invariant ids (`docs/standards/specs.md` § 5.5 *Invariant
  immutability*). *Test:* source-grep —
  `tests/features/model_near_miss_ledger/test_blocker_taxonomy.cpp`
  - **INV-9 amended (ANTS-1992):** the taxonomy has since grown to **9**
    tokens under the superseding-spec rule above — ANTS-1917 appended
    `idle_end_of_session` (8th), ANTS-1959 appended
    `downgrade_requires_active_work` (9th), both kept last so the v1
    7-token ordering is never renumbered (`modelnearmissledger.cpp`
    `taxonomyOrder()`).
  greps `modelautoswitch.cpp` for the literal alternation
  `"auto_switch_disabled|focused_state_not_idle|composer_not_empty|target_equals_current|ticks_target_stable_insufficient|dwell_time_insufficient|override_cooldown_active"`
  and asserts exactly 7 distinct token-string-literals appear.
- **INV-10** — `statsSlim`'s `dominantBlocker` is the token with the
  highest *occurrence* count across the 24 h window's filtered
  records (where each record contributes one count per distinct
  token in its `blocked_by` array). Ties broken by taxonomy order
  (INV-9). `total24h == 0` ⇒ `dominantBlocker == ""`. *Test:*
  `tests/features/model_near_miss_ledger/test_stats_slim_dominant.cpp`.
  *(ANTS-1947 clarification: because a single near-miss record may
  carry several blocker tokens — a multi-gate near-miss — the
  per-token counts that feed `dominantBlocker` (and the
  `by_blocked_by` map in `statsFull`, INV-11) SUM to **more** than
  the record count. `Σ by_blocked_by ≥ total` is the expected
  invariant, never a bug; `total` counts events, `by_blocked_by`
  counts gate-hits.)*
- **INV-11** — `statsFull`'s `window_24h.total` equals the count of
  records whose `ts` is within 24 h of `nowMs` and (when
  `projectScope` is non-empty) whose `project` matches, less those
  blocked only by `idle_end_of_session`, which `idle_end_suppressed`
  counts in each window (ANTS-6013). `all_time` has no window filter. `distinct_signatures` counts distinct
  *post-sort* `blocked_by` arrays. *Test:*
  `tests/features/model_near_miss_ledger/test_stats_full_windows.cpp`.
- **INV-12** — The default `model_switch_stats` envelope
  (`mode:"firings"`, the default) carries a slim `near_misses` key
  (`{total_24h, dominant_blocker}`) alongside every existing firing
  field, **including the ANTS-1889 config triple**
  (`auto_model_switch_enabled`, `floor_tier`, `min_dwell_sec`) and
  the `scope` echo. The `mode:"near_misses"` envelope replaces the
  firing fields with the full near-miss breakdown (§ 2.3 `statsFull`
  shape) but preserves the config triple + `scope` echo so a caller
  in this mode can still distinguish "feature OFF" from "ON". An
  unknown `mode` value returns refusal envelope
  `{ok:false, code:"bad_mode"}` (canonical taxonomy entry under
  `docs/standards/mcp-error-codes.md` § "Input validation").
  *Test:*
  `tests/features/mcp_model_switch_stats_near_misses/test_mode_arm.cpp`.
- **INV-13** — `fromJson` of a near-miss Record JSON missing any
  optional field (e.g. `ms_since_last_override`) returns a Record
  with that field defaulted (`-1` for `msSinceLastOverride`, `0` for
  `dwellMs`/`ticksTargetStable`, `true` for `composerEmpty`, etc.) —
  matching the struct defaults. Idempotent re-serialisation:
  `toJson(fromJson(toJson(r)))` equals `toJson(r)` for any
  well-formed Record. Legacy JSON missing optional keys round-trips
  to the **canonical form** (the writer always emits every key);
  this means `fromJson(toJson(r)) == r` holds for any Record produced
  by `toJson`, but does NOT hold for legacy partial JSON
  hand-crafted to omit fields — that's the by-design back-compat
  path mirroring ANTS-1891 INV-10. *Test:*
  `tests/features/model_near_miss_ledger/test_json_roundtrip.cpp`.
- **INV-14** *(ANTS-1946 — supersedes the emit precondition of INV-5)*
  — `maybeEmitNearMiss` early-returns **without emitting and without
  updating the throttle state** (`m_nearMissLastSigByProject` /
  `m_nearMissLastEmitMsByProject` left untouched) when
  `dec.blockedBy.contains("target_equals_current")`. Rationale: that
  token is present iff `clampToFloor(g.recommended, g.floor) ==
  g.current` (INV-4), i.e. the (clamped) recommendation already equals
  the current tier — **no switch was ever possible**, so the decision
  is the healthy idle default, not a switch the gate blocked. A
  near-miss means "the switcher wanted to switch but a guard stopped
  it"; a `target_equals_current` decision wanted nothing. The guard
  is placed alongside the `dec.blockedBy.isEmpty()` / `projectRoot`
  guards, BEFORE the signature/floor logic, so INV-5/INV-6 only ever
  see emittable decisions. Consequences: (a) `dominant_blocker` is no
  longer dragged toward `ticks_target_stable_insufficient` (which
  cannot accrue stability while `target==current`, so the two tokens
  always co-fired) — it now reflects the genuine bottleneck; (b) the
  256 KiB drop-oldest cap (INV-8) stops evicting real near-misses in
  favour of non-events. A decision blocked by
  `[target_equals_current]` alone, or by `[target_equals_current,
  ticks_target_stable_insufficient, …]`, emits **zero** records.
  *Test:*
  `tests/features/model_near_miss_ledger/test_no_emit_target_equals_current.cpp`.

## 4. RAM / build cost

- **Disk:** 256 KiB cap on
  `~/.cache/ants-terminal/model-switch-nearmiss.jsonl`. Per-record
  size ≈ 250–350 bytes (JSON), so ~750–1000 records at cap. With
  emit-on-sig-change throttling (§ 2.5), typical 24 h emission is
  10–50 records per active project; cap pressure is rare except on a
  project that flickers many distinct signatures rapidly.
- **RAM (per process):** two `QHash<QString, …>` on the controller —
  `m_nearMissLastSigByProject` and `m_nearMissLastEmitMsByProject`.
  One entry per project seen this process. Per-entry footprint
  ~120 bytes (QString key + small value); 10 active projects =
  ~1.2 KiB. **Eviction policy:** at most
  `ClaudeStatusBarController::kMaxProjectKeys` folders; past it the one
  with the oldest emit is dropped from both (ANTS-6521). Process-lifetime;
  rebuilt from disk-less state on relaunch.
- **CPU per tick:** `decide()` now evaluates all 7 guards instead of
  short-circuiting. Each guard is a cheap boolean — a single
  comparison or a struct-field read. Worst case adds ~6 boolean
  evaluations per tick to the existing 1; at the 2 s tick rate this
  is < 1 µs per tick on any plausible hardware. Below measurement
  noise; no benchmark needed.
- **I/O per tick:** zero on stable signatures (the dominant case).
  Writes only on signature transitions past the 5 s floor — typical
  rate well under 1/minute per project.
- **Build cost:** one new TU pair in `ants_core_lib`
  (`modelnearmissledger.{h,cpp}`), ~250 lines total (mirrors
  `modelswitchledger`'s shape but smaller — no outcome backfill, no
  settlement clauses). Test files split across two existing bundles
  per the no-new-exe convention (ANTS-1217), based on which lib each
  test exercises:
  - `test_core` (`ants_core_lib` only) gets 10 pure ledger/decide
    tests + 1 MCP test (11 total):
    `test_decide_act_iff_unblocked.cpp`,
    `test_decide_all_blockers.cpp`, `test_effective_min_dwell.cpp`,
    `test_decision_tiers_always_set.cpp`,
    `test_ledger_file_shape.cpp`, `test_evict_to_cap.cpp`,
    `test_blocker_taxonomy.cpp`,
    `test_stats_slim_dominant.cpp`, `test_stats_full_windows.cpp`,
    `test_json_roundtrip.cpp`, and the MCP-side
    `mcp_model_switch_stats_near_misses/test_mode_arm.cpp` (all
    behaviours exercised live in `ants_core_lib` or are pure / IPC).
  - `test_claude` (`ants_claude_lib` + `ants_core_lib`) gets 3
    controller-touching tests:
    `test_emit_on_sig_change.cpp`, `test_emit_floor_throttle.cpp`,
    and `test_no_emit_target_equals_current.cpp` (ANTS-1946 INV-14)
    (all drive `ClaudeStatusBarController::maybeEmitNearMiss`,
    whose TU is in `ants_claude_lib`).
  Total 14 small test `.cpp` files, ~640 lines. No new
  `add_executable`. No new external libraries.

## 5. Out of scope

(IDs marked *ROADMAP-only* below are 📋 bullets in `ROADMAP.md` at
this spec's writing — no `docs/specs/<id>.md` file exists yet. A
reader following the reference should look in `ROADMAP.md`.)

- **Dry-run mode (record what *would have* switched).** A separate
  third state for the switcher config that records `would_have_fired`
  records — sibling to near-miss but on the firing side. Tracked by
  **ANTS-1895** (ROADMAP-only). Will reuse this spec's emit-on-change
  throttle and the `mode:` arm pattern on `model_switch_stats`.
- **Switch-event surfacing (toast, chip-pulse, Undo).** UI surface
  for the firing-side records. Tracked by **ANTS-1893** (ROADMAP-only).
- **Recommender confidence + `top_signals` refactor.** Calibration
  uses this spec's near-miss distribution to pick a confidence floor.
  Tracked by **ANTS-1896** (ROADMAP-only).
- **Master MCP on/off toggle.** Independent feature; tracked by
  **ANTS-1901** (ROADMAP-only).
- **Retroactive replay of past gate decisions.** Pre-1894 history is
  lost; the ledger starts populating from the first sig change after
  this spec ships. Acceptable — the diagnostic value comes from
  rolling-window data, not historic.
- **Cross-project aggregation in `statsSlim`.** The slim block is
  always project-scoped (matches the default `scope` of
  `model_switch_stats`). A future caller wanting a cross-project
  dominant-blocker breakdown can call `mode:"near_misses"` with
  `scope:"global"`.

## 6. Migration / compatibility

- **No existing on-disk file** for near-miss — the file is created
  on first append. No legacy schema to read.
- **`Decision` struct gains two new fields + `blockedBy`.** No
  external out-of-tree consumer exists; in-tree the firing-side
  caller (`claudestatuswidgets.cpp` L1417) reads `dec.act` and
  `dec.tierArg` unchanged. The new fields are additive — every
  existing access still compiles.
- **`Gate` struct gains `configuredMinDwellMs`.** Default value
  `kMinDwellMs` preserves bit-for-bit pre-1894 behaviour for any
  caller that constructs a Gate without setting the field (the
  existing `test_model_auto_switch.cpp` tests, where applicable).
- **`decide()` body changes from short-circuit to evaluate-all.**
  Observable behaviour for the `act=true` path is unchanged; the
  test `test_decide_act_iff_unblocked.cpp` (INV-1) locks the
  equivalence. The `act=false` path now carries blocker reasons —
  observable but additive (every existing test that asserted
  `!dec.act` still passes; the new field is ignored unless read).
- **`model_switch_stats` envelope gains the `near_misses` key.**
  Additive. Existing readers ignoring unknown keys (the standard
  JSON-tolerance pattern; ANTS-1891 § 6 confirmed for the firing
  envelope) are unaffected. ETag bumps when the near-miss ledger
  changes.
- **`model_switch_stats` gains the `mode` arg.** Default is
  `"firings"`; absence of the arg behaves identically to today.
  `mode:"near_misses"` is a new shape (no firing fields); a v1
  caller that omits the arg never sees the new shape.

## 7. Tests

Two feature directories (new):
- **`tests/features/model_near_miss_ledger/`** — 13 `test_*.cpp`
  files (INV-1..11, INV-13, INV-14; INV-12 lives in the MCP dir
  below). Suite name `ModelNearMissLedger` per
  `tests/features/README.md` § "Suite-name convention".
- **`tests/features/mcp_model_switch_stats_near_misses/`** — 1
  `test_mode_arm.cpp` (INV-12). Suite name
  `McpModelSwitchStatsNearMisses`.

**Bundle membership** (per § 4 build cost — split by which lib the
test exercises):
- **`test_core`** (ANTS-1217's core bundle) — all 11 (10 pure
  ledger/decide + 1 MCP) tests:
  `test_decide_act_iff_unblocked.cpp`,
  `test_decide_all_blockers.cpp`,
  `test_effective_min_dwell.cpp`,
  `test_decision_tiers_always_set.cpp`,
  `test_ledger_file_shape.cpp`,
  `test_evict_to_cap.cpp`,
  `test_blocker_taxonomy.cpp`,
  `test_stats_slim_dominant.cpp`,
  `test_stats_full_windows.cpp`,
  `test_json_roundtrip.cpp`,
  + `mcp_model_switch_stats_near_misses/test_mode_arm.cpp`.
- **`test_claude`** (links `ants_claude_lib`) — the 3
  controller-touching tests:
  `test_emit_on_sig_change.cpp`,
  `test_emit_floor_throttle.cpp`,
  `test_no_emit_target_equals_current.cpp` (INV-14, ANTS-1946).

All sources are added as SOURCES entries on the respective existing
bundles (the same way `tests/features/model_switch_ledger/test_model_switch_ledger.cpp`
sits on `test_core` per ANTS-1891 § 7) — **no new `add_executable`**
per the ANTS-1217 bundle-consolidation policy and the convention
documented under `tests/features/README.md` § "Bundles (ANTS-1217)"
(literal section heading at `tests/features/README.md:25`).

**Test label.** All 14 test blocks inherit the `features;fast`
label via their bundle (`test_core` and `test_claude` both carry
this label per the table at `tests/features/README.md:33–41`); the
spec adds nothing new on the label side.

| Test file | Invariants | Approach |
|---|---|---|
| `test_decide_act_iff_unblocked.cpp` | INV-1 | Drive `decide()` with two `Gate`s — one with all guards passing, one with `composerEmpty=false`. Assert `act == blockedBy.isEmpty()` in both. Assert `tierArg` matches `tierName(recommendedTier)` on the acting case and is empty on the blocked case. |
| `test_decide_all_blockers.cpp` | INV-2 | Table-driven: 8 Gates, each failing 0–7 guards. For each, assert `blockedBy` length matches the failure count and tokens appear in the documented evaluation order. |
| `test_effective_min_dwell.cpp` | INV-3 | Three Gates with `configuredMinDwellMs` of 0 / 90_000 / 300_000 and `msSinceLastSwitch` of 60_000 / 95_000 / 100_000. Assert `dwell_time_insufficient` blocker appears iff `msSinceLastSwitch < max(kMinDwellMs, configuredMinDwellMs)`. |
| `test_decision_tiers_always_set.cpp` | INV-4 | Drive `decide()` with `g.composerEmpty=false` (forces `act=false`) AND a non-default `g.recommended`. Assert `dec.currentTier == g.current` and `dec.recommendedTier == clampToFloor(g.recommended, g.floor)` (the *clamped*, not raw, value). |
| `test_emit_on_sig_change.cpp` | INV-5 | Construct a `ClaudeStatusBarController` test seam (or call `maybeEmitNearMiss` via a friend / test-only public alias). Drive 3 ticks at +6 s each: tick 1 with `[composer_not_empty]`, tick 2 with `[composer_not_empty]` (same sig), tick 3 with `[composer_not_empty, dwell_time_insufficient]`. Assert disk has 2 records (ticks 1, 3), in that order. |
| `test_emit_floor_throttle.cpp` | INV-6 | Drive 3 ticks at +2 s each with three different signatures. Assert disk has 1 record (the first); the second and third are dropped by the 5 s floor and the throttle state is NOT updated on the dropped attempts. A fourth tick at +6 s past the first emit with a new signature lands the second record. |
| `test_no_emit_target_equals_current.cpp` | INV-14 | Drive `maybeEmitNearMiss` with a decision blocked by `[target_equals_current]` (then `[target_equals_current, ticks_target_stable_insufficient]`): assert disk has **0** records and the throttle maps stay empty. Then drive a genuine `[composer_not_empty]` decision at the same project and assert it emits (one record) — proving the suppressed decisions did not poison the throttle state for a later real near-miss. |
| `test_ledger_file_shape.cpp` | INV-7 | `appendRecord` two records to a temp `XDG_CACHE_HOME`. Assert the resulting file path matches `ants-terminal/model-switch-nearmiss.jsonl`, mode is `0600`, content is exactly 2 `\n`-terminated lines, each parses as `QJsonDocument::fromJson` non-null. No leading whitespace, no array wrapper. |
| `test_evict_to_cap.cpp` | INV-8 | Write a synthetic ledger of 1000 records (above 256 KiB). Call `appendRecord` once more. Assert: (a) result file ≤ 256 KiB, (b) the newest line (the just-appended one) is present, (c) some prefix of older lines is missing, (d) every surviving line is whole (parses). |
| `test_blocker_taxonomy.cpp` | INV-9 | Read the source — `grep -E "\"(auto_switch_disabled\|...)\""` in `modelautoswitch.cpp`. Assert exactly 7 distinct tokens and the list matches the documented 7. Sentinel test against accidental rename. |
| `test_stats_slim_dominant.cpp` | INV-10 | Build a `QList<Record>` with mixed blockers; verify dominant logic on (a) clear winner, (b) tie-broken-by-taxonomy-order, (c) empty list. |
| `test_stats_full_windows.cpp` | INV-11 | Build records spanning 48 h. Verify `window_24h.total` excludes the older half; `all_time.total` includes everything; `distinct_signatures` counts the right number of post-sort distinct arrays. |
| `test_json_roundtrip.cpp` | INV-13 | Hand-craft minimal JSON (missing optional fields); `fromJson` populates with defaults; `toJson(round-tripped)` lossless for the fields that were present. |
| `mcp_model_switch_stats_near_misses/test_mode_arm.cpp` | INV-12 | Drive the MCP tool via the in-process dispatcher: default mode envelope carries `near_misses:{total_24h,dominant_blocker}` AND preserves the ANTS-1889 config triple (`auto_model_switch_enabled`, `floor_tier`, `min_dwell_sec`) + `scope` echo; `mode:"near_misses"` envelope carries the full breakdown, drops firing fields, AND **still preserves the same config triple + `scope` echo** (so the caller can distinguish "feature OFF" from "ON" in either mode); `mode:"bogus"` returns `{ok:false, code:"bad_mode"}`. |

**Pre-fix failure check.** Per the project test convention, every
new test is run against pre-spec source (the tests compile + link +
fail) before the spec's code lands. The test names follow the
"hide the fix → tests RED → restore → tests GREEN" loop.

## 8. Cross-doc impact

- **CHANGELOG.md** — Four new `[Unreleased]` entries matching the
  prevailing voice at CHANGELOG.md L40–63 (ANTS-1891 style: bold
  user-facing headline + `(ANTS-NNNN)` parenthetical + plain-prose
  technical paragraph with the "what changed and why it matters"
  framing — **no separate `*Layman:*` line**; the user-facing prose
  IS the layman gloss). All additive — no `BREAKING` flag needed
  (contrast with ANTS-1891's `regret_count` tighten which carried
  one). Draft text:

  - `### Added` — **Near-miss telemetry: see why the auto-model
    switcher held back a switch.** (ANTS-1894) Even when Ants
    doesn't switch the model, the why-not is now recorded so you
    can see at a glance whether the switcher is silently happy with
    the current model or constantly held back by composer typing /
    cool-down. New `~/.cache/ants-terminal/model-switch-nearmiss.jsonl`
    sibling ledger, 256 KiB cap, drop-oldest, 0600; emit-on-
    signature-change with a 5 s per-project floor. 7-token
    `blocked_by` taxonomy (canonical list at
    `docs/specs/ANTS-1894-near-miss-telemetry-log-gate.md` INV-9).
  - `### Added` — **`model_switch_stats` envelope gains a slim
    `near_misses` block.** (ANTS-1894) The end-of-session summary
    now reports a "42 near-misses in 24 h, dominated by
    composer_not_empty" line alongside the existing avoided/regret
    figures, so "no switches yet" is no longer the only observable
    signal. New `near_misses:{total_24h, dominant_blocker}` key
    on every envelope.
  - `### Added` — **`mode:"near_misses"` arm on
    `model_switch_stats`.** (ANTS-1894) Pass `mode:"near_misses"`
    to get the full per-blocker breakdown (24 h + all-time
    windows, distinct-signature count). Default mode keeps the
    slim block for end-of-session summaries; the new arm is for
    deep diagnostics. New mode enum on the tool descriptor;
    unknown mode values return `bad_mode` refusal envelope.
  - `### Changed` — **Auto-model switcher internals now report
    every reason a switch was held back.** (ANTS-1894) Internal
    refactor enabling the near-miss telemetry above; the
    firing-side actuator path is bit-for-bit unchanged (any gate
    state that fired pre-1894 still fires). The `ModelAutoSwitch::decide`
    helper's `Decision` grows `blockedBy[]`, `currentTier`,
    `recommendedTier`; `Gate` grows `configuredMinDwellMs`; the
    controller's pre-decide configurable-min-dwell short-circuit
    moves into the gate so the `dwell_time_insufficient` blocker
    becomes observable. ANTS-1735 INV-6 amended-by-annotation;
    INV-7's postcondition preserved.
- **CLAUDE.md** — Two-part edit to the `model_switch_stats`
  behavioural-notes paragraph (the long run-on block beginning
  "`model_switch_stats` (ANTS-1735, extended by ANTS-1889,
  sharpened by ANTS-1891)" — anchored by content rather than
  line number since the paragraph is mid-growth and absolute
  line cites drift on each loop):
  (i) The existing closing sentence — verbatim:
  "Envelope readers should check `measured_downgrades > 0`
  before treating `regret_rate` as meaningful."
  — currently reads as gating *the whole envelope*; ANTS-1894's
  `near_misses.total_24h` is meaningful from the first record
  and is NOT under that gate. Re-scope the gate to its actual
  subject by replacing the sentence with:
  "Envelope readers should check `measured_downgrades > 0`
  before treating `regret_rate` as meaningful (the new
  `near_misses` block — INV-12 — is independent and meaningful
  from the first record)."
  (ii) Append the new ANTS-1894 sentence **in-paragraph** (no
  new paragraph) immediately AFTER the now-rescoped gate
  sentence, matching the mid-paragraph "ANTS-1891 —" sentence
  style:
  "ANTS-1894 — envelope additionally carries a slim
  `near_misses:{total_24h, dominant_blocker}` block; pass
  `mode:\"near_misses\"` for the full blocker breakdown."
  Placement note: the new mode arm is a structural extension,
  not merely a behavioural observation, but the user-facing
  surface IS the slim block (what `model_switch_stats` callers
  read every session-end). Keeping it under "Behavioral notes"
  is intentional; the descriptor at `src/claudeintegration.cpp`
  (§ 2.6(3)) remains the authoritative contract.
  No module-map edit to CLAUDE.md — the lane catalogue moved to
  `docs/subsystems.md` per ANTS-1292 and is handled in the
  subsystems.md bullet below.
- **CLAUDE.md config-keys block** (L159+) — no change. ANTS-1894
  adds no new persisted config keys
  (`kNearMissEmitFloorMs` is a code constant per OQ-1).
- **`src/claudeintegration.cpp` tool descriptor** — Update the
  `model_switch_stats` descriptor (the C-string concatenation that
  spans ~L2152 to the `tools.append(t);` at L2225): add the `mode`
  schema enum (slots into `props` alongside
  `caller_cwd` / `etag_match` / `fields` / `scope`); append the
  proposed sentence in § 2.6(3) to the description.
- **`docs/subsystems.md`** — Two updates in the `Module map (src/)`
  section:
  (i) **New row** (under the `modelautoswitch` / `modelswitchledger`
  lane, em-dash format matching `modelswitchledger`'s 7-line depth
  at L182–188):

      - `modelnearmissledger` (Qt6::Core, `ants_core_lib`) — near-miss
        sibling to `modelswitchledger`: records gate-evaluated-but-
        blocked auto-switch decisions to `~/.cache/ants-terminal/
        model-switch-nearmiss.jsonl` (256 KiB cap, drop-oldest, 0600,
        no pending-pinning) with the 7-token `blocked_by` taxonomy
        (see `docs/specs/ANTS-1894-near-miss-telemetry-log-gate.md` INV-9). Emit-on-signature-
        change with a 5 s per-project floor (controller-side throttle
        in `claudestatuswidgets`). Aggregated by `model_switch_stats`
        — slim `near_misses` block in default mode, full breakdown in
        `mode:"near_misses"`. ANTS-1894.

  (ii) **Append to the `claudestatuswidgets` row** at L134–141 — its
  responsibilities now include the near-miss emit path. Add at the
  end of the existing paragraph:

      ANTS-1894 — also emits near-miss records via
      `maybeEmitNearMiss`, using two process-local
      `QHash<project, …>` maps to throttle by signature change.
- **ROADMAP.md** — Two updates:
  (a) **Now** (in the spec-acceptance commit): correct the
  ANTS-1894 bullet body's stale figures so the bullet matches the
  spec. Four changes:
    - **Throttle:** "same per-process throttle to ≤1 line per
      30 s per project" → "per-process, emit-on-signature-change
      with a 5 s per-project floor (rebuilt on relaunch — see
      § 2.4(4) for the controller-side maps)" — keeps the
      per-process / non-persistent semantics visible (§ 2.5 +
      OQ-1).
    - **Taxonomy:** replace the 5-reason enumeration
      ("focusedState != Idle, composerEmpty=false,
      ticksTargetStable<2, override cool-down active, floor clamp
      produced no change") with the canonical 7-token list per
      INV-9. **Two tokens absent from the ROADMAP bullet** that
      this spec adds: `auto_switch_disabled` (gate `enabled`
      check; elided in practice — see OQ-3) and
      `dwell_time_insufficient` (configurable min-dwell, now in
      the gate per § 2.2). Both must appear in the corrected
      list.
    - **Kind:** the ROADMAP bullet body reads `Kind: feature.`;
      rewrite to `Kind: implement.` to match the spec header and
      the `roadmap-format.md` § 3.5.3 taxonomy (`feature` is not
      a recognised value; only `implement`, `fix`, `refactor`, …
      are).
    - **Record schema:** the ROADMAP bullet's inline schema
      `{ts, project, current_tier, recommended_tier,
      blocked_by:[…], dwell_ms, composer_empty, focused_state,
      ticks_stable}` uses the working-name `ticks_stable` (spec
      canonical: `ticks_target_stable`) and omits `session_id`
      and `ms_since_last_override` that the spec adds.
      **Preferred fix:** replace the inline schema with the pointer
      "see `docs/specs/ANTS-1894-near-miss-telemetry-log-gate.md` § 2.3 for the full record
      schema" — keeps the schema in one place so future additions
      (e.g. the OQ-2 `recommender_silent_pct` follow-up) don't
      re-create the drift. Verbatim rewrite is the fallback only
      if the roadmap-card render needs the schema visible.
  (b) **At shipping** (`✅`): promote ANTS-1894 and migrate the
  bullet body to CHANGELOG per the project convention.
- **ROADMAP.md sibling bullets** — both ANTS-1893
  (`ROADMAP.md:19442`, ROADMAP-only) and ANTS-1895
  (`ROADMAP.md:19456`, ROADMAP-only) cite
  `claudestatuswidgets.cpp:1425` as the PTY-injection line.
  ANTS-1894's § 2.4(1) removes the ~4-line short-circuit block
  around L1410–1415 (the `Note: the spec's kMinDwellMs` comment
  + the `if (gate.msSinceLastSwitch < minDwellMs) return;`
  guard), so the PTY-injection sendToPty call shifts by ~4 lines
  upward. **Re-grep the actual post-edit line number for
  `focused->sendToPty(QStringLiteral("/model "))` in the
  spec-acceptance commit and update BOTH bullet cites to the
  freshly-measured line** (not just decrement by 4 — line shifts
  compound with any unrelated near-line edits). Alternative:
  annotate each bullet as "pre-1894 line reference" if the new
  line cannot be measured at commit time.
- **`docs/specs/ANTS-1735-autonomous-claude-code-model-switcher.md`** — Annotate INV-6 per the
  invariant-immutability rule (`docs/standards/specs.md` § 5.5).
  The existing INV-6 reads `decide requires msSinceLastSwitch >=
  kMinDwellMs`; ANTS-1894 INV-3 lifts the floor to
  `max(kMinDwellMs, configuredMinDwellMs)`. Append to ANTS-1735's
  INV-6 line: " *(amended by ANTS-1894 INV-3 — dwell floor lifted
  to `max(kMinDwellMs, configuredMinDwellMs)`).*"
  ANTS-1735 INV-7 (`tierArg = tierName(clamped)` on `act=true`) is
  **NOT amended** — ANTS-1894 INV-1 preserves the existing
  postcondition; the new `blockedBy.isEmpty()` precondition is
  additive (decide's behaviour on the act=true path is bit-for-bit
  unchanged). No annotation needed on INV-7.

  **Header relationship reciprocity** — append a
  `**Composed with:** ANTS-1894 (near-miss telemetry — sibling
  ledger on the `decide()` refactored to evaluate every guard).`
  line to ANTS-1735-autonomous-claude-code-model-switcher.md's header block (matches the
  `docs/standards/specs.md` § 3.2 *Optional relationship lines*
  convention so the dependency graph reads bidirectionally and
  not only from this spec's side).
- **`docs/specs/ANTS-1890-scorer-v2-commit-intent-recency.md`** — Header reciprocity. ANTS-1894's
  blocker taxonomy includes `override_cooldown_active`, sourced
  from ANTS-1890's INV-7/INV-8. Append to ANTS-1890-scorer-v2-commit-intent-recency.md's header
  block: `**Composed with:** ANTS-1894 (near-miss telemetry —
  records `override_cooldown_active` ticks via the canonical
  taxonomy).` No invariant amendment needed — ANTS-1890's
  contract is observed unchanged.
- **`docs/specs/ANTS-1891-auto-switcher-trust-signal-v2.md`** — No change needed. Header
  already carries `Pairs with: ANTS-1894` (verified at
  ANTS-1891-auto-switcher-trust-signal-v2.md L12–14); § 5 already lists 1894 as out of scope;
  no invariant renumbering. The reciprocity is already
  bidirectional on this pair.
- **README.md** — No change. Near-miss is a diagnostic surface; not
  a user-facing feature.
- **packaging/** — No change. AppStream metainfo
  (`packaging/linux/org.ants.Terminal.metainfo.xml`), `.desktop`
  file, flatpak manifest, debian/, archlinux/, opensuse/ — none
  reference the auto-switcher or `model_switch_stats`; verified
  via `grep -ri "model_switch_stats\|auto.model\|near.miss"
  packaging/` returning zero hits.

## 9. Open questions

- **OQ-1: 5 s per-project emit floor.** Picked to bound a flickering
  signature (e.g. composer typing pauses producing
  `[composer_not_empty]` → `[]` → `[composer_not_empty]` on
  successive ticks). Could legitimately be 2 s (matches the tick
  rate, tighter trace) or 10 s (coarser but more cap headroom). The
  constant is centralised (`kNearMissEmitFloorMs`) for easy
  adjustment. Re-tune if cap pressure on real-world ledgers
  warrants.
- **OQ-2: Slim block contents.** *(Resolved/obsoleted by ANTS-1946
  INV-14, 2026-06-02.)* The original idea was a
  `recommender_silent_pct` field = the 24 h share of records whose
  *only* blocker is `target_equals_current` ("switcher dormant
  because the recommender approves"). INV-14 now suppresses those
  records entirely, so the metric can no longer be derived from the
  near-miss ledger — and is no longer needed: the *absence* of
  near-misses while the switcher is enabled IS the "recommender
  approves" signal. If a future caller wants an explicit
  recommender-silent measure it must come from a firing-side or
  dry-run (ANTS-1895) counter, not this ledger. The slim block stays
  `total_24h` + `dominant_blocker`.
- **OQ-3: Should `auto_switch_disabled` be elided from records?**
  The controller's L1349 `if (!enabled) return;` short-circuit
  means `decide()` is never called when the feature is off, so
  `auto_switch_disabled` records never appear in real ledger files
  via the production path. The token still exists in `decide()`'s
  taxonomy (and tests exercise it directly). The pure function and
  the producer-side path stay aligned without an extra suppression
  rule; the consequence is benign (no spurious "feature disabled"
  noise in real data). Decision: keep the token in the taxonomy for
  test/API symmetry, document the elision-in-practice here.

## 10. Cold-eyes loop log

Rows live in [`../reviews/ANTS-1894-near-miss-telemetry-log-gate-loop-log.md`](../reviews/ANTS-1894-near-miss-telemetry-log-gate-loop-log.md).
