# `session_orient` bundle verb — feature-conformance test

Locks the invariants in `docs/specs/ANTS-1883-session-orient-bundle-verb.md`. Composes three
ETag-eligible verbs into one envelope.

## Anchors

| INV | Test                              | What it checks |
|-----|-----------------------------------|----------------|
| 1   | `Inv1EnvelopeShape`               | `current_state`, `project_layout`, `sections_index` keys present in bundle. |
| 2   | `Inv2SectionsIndexModeAndStatus`  | Upstream `roadmap_query` call uses `mode:"section_index"` AND `status:"active"`. |
| 3   | `Inv3EtagAllowlistMembership`     | `session_orient` registered in `isEtagSupportedTool`. |
| 4   | `Inv4CallerCwdRequired`           | `session_orient` mapped to `Required` in `callerCwdContractFor`. |
| 5   | `Inv5ToolsListDescribesBundle`    | the `session_orient` tools/list descriptor names its three parts. |
| 6   | `Inv6PartialUpstreamFailure`      | bundle's `ok` reflects all-three success/failure. |
| 6b  | `Ants3587AbsentRoadmapKeepsOkAddsNotice` | an upstream that refuses ONLY for an absent optional artifact (`no_roadmap_loaded`/`no_roadmap`) keeps top-level `ok:true` and is surfaced in a `notices[]` array, not `ok:false`; real failures (bad cwd, unreadable state) still fail (ANTS-3587). |
| 7   | `Inv7TokenCostBucketRegistered`   | `tokenCostFor` table carries an entry for `session_orient`. |
| 8   | `Inv8CodebaseIndexRefreshTrimmed` | bundle invokes `cmdCodebaseIndex` under a `codebase_index` key (eager refresh at session start) AND strips volatile `generated_at_ms`/`refreshed_files` to keep the ETag stable (ANTS-2140). |
| 9   | `Inv9FeedbackPendingScan`         | bundle surfaces the cross-session feedback backlog under a `feedback_pending` key, filled from `RemoteControl::buildFeedbackPendingBlock`, which reuses `FeedbackFile::parse`, is gated to the maintainer project by `docs/standards/mcp-feedback-files.md`, and surfaces only files with an un-triaged `deltaPresent` (ANTS-1964; extracted by ANTS-4896 so the scan is testable without a MainWindow). |
| 10  | `Inv10CodebaseIndexLaneDigest`    | bundle forwards the caller's `lane_files` (default false) into `cmdCodebaseIndex`; with `true` the embedded map carries the per-lane `source_files` digest (ANTS-3468, ANTS-7354). The digest is deterministic, so the ETag stays stable. |
| 11  | `Inv11ServerBuildStaleFlag`       | bundle actively flags a stale server binary: compares `ANTS_BUILD_COMMIT` against project HEAD via `git rev-list --count <build>..HEAD` and, when behind, emits a `server_build_stale` block with `behind_commits`; advisory-only (never fails the bundle) (ANTS-3499). |

INV-6 and 6b also run `cmdSessionOrient` live: no roadmap keeps `ok:true`
with a notice, and a prose roadmap it cannot read gives `ok:false`.

## Pre-fix verification

Before the fix the literal `"session_orient"` is absent from
`claudeintegration.cpp` and `cmdSessionOrient` is undeclared. After
the fix, every test turns GREEN.

## ANTS-5940 — the suggestion's next step

`project_settings_suggestion.next_step` speaks of recording the suggested
settings, not of `source_roots`, since a path key alone can open the block.
*Test:* `SessionOrientBundle.Ants3353SuggestionCoversTheAuxLayout`.
