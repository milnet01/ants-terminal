# ANTS-1359 — `verify_changes` session build-cache conformance

Behavioural feature test for the session-scoped cache wrapping
`mcp__ants__verify_changes`. Spec: `docs/specs/ANTS-1359-verify-changes-session-build-cache.md`.

## Invariants covered

- **INV-1 (byte-identity)** — hit returns the same `gates` object the
  fresh run did, plus `cache_hit:true`. (HitWithinTtl)
- **INV-2 (TTL)** — an entry 240 s old hits; one 301 s old misses.
  (MissAfterTtl, ageing the entry with `ageVerifyCacheForTest`.)
- **INV-3 (no mid-run contamination)** — INV-3 framed at the helper
  level: an entry whose pre-snapshot differs from the post-snapshot
  is not inserted. Direct-API LRU/insert tests prove the eviction
  path; the snapshot drift is exercised indirectly through the
  exclusion-list test below (a `bad_config` returned from a fresh
  run is not in the cache).
- **INV-4 (failure classes excluded)** — `bad_config`, `none`,
  `verify_untrusted`, non-git, command-not-resolvable, timeout-killed
  each bypass insert.
- **INV-5 (git-snapshot invalidation)** — tracked-content edit between
  two calls busts the cache; untracked-file creation busts; an empty
  commit busts. The snapshot stamps every file under an untracked folder,
  up to 10,000 files across all of them; past that it is invalid and the
  run is not cached (ANTS-6522).
- **INV-6 (cap + LRU)** — cap 8; insert past cap evicts the LRU
  entry; hit on an entry bumps it to MRU. (HitBumpsToMru)
- **INV-7 (trust-state binding)** — driven via the `cfgSource` +
  `verifyUntrusted` key-material: the key material differs when the
  trust outcome flips, so the same project state hits a different
  key after a trust change. (TrustFlipChangesKeyAndUntrustedIsNotCached,
  which also covers the untrusted exclusion of INV-4)
- **INV-8 (force_refresh)** — bypasses lookup; runs gates; inserts on
  success. (ForceRefreshBypassesLookup, ForceRefreshInsertsItsResult)
- **INV-9 (cache_only + incompatible-args)** — `cache_only:true` on a
  miss returns the cache_miss envelope without running gates; both
  flags together return `incompatible_args`. A probe never prompts for
  trust: it reads the trust file through a client that cannot prompt, so
  an untrusted config is a `cache_miss` and a trusted one still hits
  (ANTS-6639; Ants6639CacheOnlyProbeNeverPrompts,
  Ants6639CacheOnlyProbeHitsTrustedRun).
- **Regression (added sources)** — a `.cpp` inside a new untracked folder,
  which git lists as one `?? dir/` entry, reaches `orphaned_sources`
  (ANTS-6639; Ants6639SourceInUntrackedDirIsOrphaned).
- **Regression (outside the root)** — where the project root is a subfolder
  of its repository, a source added outside the root is not in
  `orphaned_sources` (ANTS-6992; Ants6992SourceOutsideRootIsNotOrphaned).
- **INV-11 (reentrancy)** — flag set across a call; a synthetic
  second call mid-flight returns `verify_in_flight`.

## Out of scope

- End-to-end `cmdVerifyChanges` driven through a full MainWindow.
  Tests use `cmdVerifyChangesWithRoot(root, req)` against a
  `QTemporaryDir` git project to avoid that cost.
- The real `minTotalTimeoutSec` floor. Test 13 (TimeoutKilledNotCached)
  lowers it on its own instance with `setVerifyTimeoutFloorForTest(1)`.
- Trust-modal interaction (`FakeTrustClient` is used for trust-state
  tests; the real modal client is exercised by the
  `verify_trust_gate` test bundle).
