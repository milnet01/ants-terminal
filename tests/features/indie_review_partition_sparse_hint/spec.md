# Feature spec: `indie_review_partition` sparse-partition hint (ANTS-3567)

## Problem

`cold_eyes_partition` emits `sparse_partition` + `sparse_partition_hint` +
`next_step_hint` (ANTS-1634a / ANTS-1571) when a default-scope partition
comes back near-empty, pointing callers at the `cold_eyes_brief`
`doc_paths[]` ad-hoc escape hatch and the `.cold-eyes/partition.json`
override.

`indie_review_partition` (the module-map-driven code-review analogue) had
**no** equivalent: when a project lacks a CLAUDE.md `## Module map` /
`docs/subsystems.md`, the derived partition is empty and the caller gets no
pointer to the now-available `indie_review_brief` `source_paths[]` ad-hoc
mode (ANTS-3375). The observed failure pattern is "give up and skip the
verb" (cross-session reports). This is a symmetry follow-up to ANTS-3375.

## Surface

`RemoteControl::cmdIndieReviewPartition` (the remotecontrol TUs).

## Invariants

- **INV-1 — hint names the ad-hoc escape hatch.** When the partition is
  sparse, `sparse_partition_hint` points at the review-code skill. No hint in
  `cmdIndieReviewPartition` names `indie_review_brief`: ANTS-5485 removed that
  verb, and ANTS-6226 took its name out of the hints.
- **INV-2 — hint names the override file.** The hint also points at
  `<projectPath>/.indie-review/partition.json` as the persisted-override
  path.
- **INV-3 — gated on a sparse partition.** The `sparse_partition` boolean
  and the hint are emitted only when the deriver yields ≤1 lane, mirroring
  `cmdColdEyesPartition`'s `lanes.size() <= 1` gate — never on a healthy
  multi-lane partition.
- **Regression (ANTS-6639) — the source is named right.** A sparse reply
  whose lanes came from `.indie-review/partition.json` says
  `partition_source:"override"`, not `"module_map"`. Run through
  `cmdIndieReviewPartition` on a scratch root
  (Ants6639OneLaneOverrideIsNamedOverride).
- **Regression (ANTS-6993) — an empty override is not the source.** A
  zero-byte `.indie-review/partition.json` is listed in `map_rejected`, and
  neither `path` nor `partition_source` names it
  (Ants6993EmptyOverrideIsNotTheSource).

## Test scope

Source-scrape against the remotecontrol TUs, scoped to the
`cmdIndieReviewPartition` function body (this mirrors how the sibling
`mcp_cold_eyes` sparse-hint test greps `cmdColdEyesPartition`). The
ANTS-6639 regression runs the handler with an `ants::ServerCwdRootProvider`
and no MainWindow. The
existing `mcp_cold_eyes` test is updated in the same change to scope its
lookup to `cmdColdEyesPartition` (a second `sparse_partition_hint` now
precedes it in file order).
