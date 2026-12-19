# Feature: `roadmap_log op:create_section`

Part of **ANTS-1878**. Full design + invariants live in
[`docs/specs/ANTS-1878-roadmap-log-op-create-section.md`](../../../docs/specs/ANTS-1878-roadmap-log-op-create-section.md).

## Scope

- `RemoteControl::cmdRoadmapLogCreateSection` — handler for
  `op:"create_section"`.
- `RemoteControl::cmdRoadmapLogCreateSectionForTest` — test seam
  (m_main-independent, mirrors `cmdRoadmapLogFlipBatchForTest`).
- `RemoteControl::cmdRoadmapLog` dispatch ladder routing
  `op:"create_section"` to the new handler.
- `bad_op_combo` error string updated to include `create_section`.

## Invariants tested

- **INV-1** dispatch — source-grep `op == "create_section"` in
  `cmdRoadmapLog`.
- **INV-2** required fields → `missing_field`, with `missing[]` naming
  each (`Ants7858*`); `headline` stands in for `title` (`Ants7851*`).
- **INV-3** `level` ∈ {2,3} → otherwise `bad_level`.
- **INV-4** unknown `after_section` → `bad_section`; case-only mismatch
  → `bad_case` + `canonical_slug`.
- **INV-5** slug computed via `RoadmapIndex::slugifyHeading` —
  source-grep + a behavioural assertion (title with mixed case +
  punctuation → expected slug).
- **INV-6** computed slug already present → `slug_collision`.
- **INV-7** `line == lineEnd + 1` (1-based heading line).
- **INV-8** source-grep: the handler writes through `rlAtomicWrite`,
  whose `QSaveFile::commit()` is the only write path.
- **INV-9** `unrecognised_format` gate (parseBullets empty AND
  bytes > `kRoadmapMinParseableSize`).
- **INV-10** `bad_intro` on a line the next import reads as a section or
  title (ANTS-7429) — positive (`## stray`) + negative (`#1234 ref`,
  `#### Phase 1`, bare `#`) cases.

- **INV-11** (ANTS-5315) derived release placement per
  `docs/specs/ANTS-1878-roadmap-log-op-create-section.md` § 2.3a — `Ants5315*` cases: placed after the
  greatest lower version, or before the first release when it is the lowest
  (`Ants5563*`); unplaceable titles still `missing_field`; `v`,
  pre-release and repeated versions `bad_title` placed or supplied, ahead
  of `slug_collision`; no placement keys on a supplied `after_section`.
- **INV-12** (ANTS-6995) `before_section` — `Ants6995*` cases: placed
  ahead of the named section; `bad_args` with both anchors or before a
  deeper section; `bad_section` on an unknown slug.

## Method

`QTemporaryDir` holds a synthetic `ROADMAP.md` per test. The test
calls `cmdRoadmapLogCreateSectionForTest(req)` directly, asserts the
envelope + the resulting file content. Source-grep tests check
dispatch wiring against the remotecontrol TUs.
