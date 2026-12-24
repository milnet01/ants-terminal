# mcp_result_offload — ANTS-2094 conformance

Test contract for proactive MCP result offload (observation masking).
Full design: `docs/specs/ANTS-2094-proactive-server-side-result-offload.md`. Behavioural coverage of the
`mcp::` offload/spill API (in `ants_core_lib`) under an isolated test
cache dir (`QStandardPaths` test mode), plus source-scrapes for the
dispatch-site and verb-wiring invariants.

## Cases → invariants

| Test | Covers |
|---|---|
| `Inv1EligibilityAndRequestResolution` | INV-1 — eligible set is the large-body read verbs, separate from the compaction table; write/control-plane never eligible; `offloadRequested` resolves per-call over session default. |
| `Ants6827OffloadSentAsTextIsHonoured` | INV-1 (ANTS-6827) — `offload` sent as the text `"true"` or `"false"`, in any case, wins like the bool; other text keeps the default. |
| `Inv12ConfigClamps` | INV-12 — threshold clamps to `[4096,1048576]`, head to `[256,16384]`. |
| `Inv2And3EnvelopeAndSpillFile` | INV-2 (envelope: `offloaded`, 64-hex `handle`, `bytes`, `head` prefix, `head_truncated`, `hint` names `read_spill`) + INV-3 (spill file holds the body verbatim; `sha256(file)==handle`). |
| `Inv2EnvelopeNamesItsThreshold` | INV-2 (ANTS-4954) — the envelope carries `threshold_bytes`, the threshold the call crossed. |
| `Inv4OwnerOnlyPerms` | INV-4 — spill file is 0600 (group/other bits clear). |
| `Inv12HeadCharBoundary` | INV-12 — head cut never splits a UTF-8 multi-byte sequence. |
| `Inv5And6ReadSpillPaging` | INV-5/INV-6 — `readSpill` round-trips, byte-pages by returned `offset+bytes`, offset-past-end → empty/`!truncated`, unknown handle → `not_found`. |
| `Ants5104ReadSpillPageEndsOnACharacterBoundary` | INV-6 (ANTS-5104) — a multi-byte body paged at a `max_bytes` that is not a multiple of the character width returns no U+FFFD, `bytes` equals `content`'s UTF-8 length, pages reassemble the body, and a 1-byte `max_bytes` returns one whole character. |
| `Inv8IdempotentReSpill` | INV-8 — same body twice → one file, stable handle. |
| `Inv7EvictionAndSweep` | INV-7 — file cap holds, just-written handle survives; 24 h `spillSweep()` drops a backdated file, and a temporary a killed writer left (ANTS-8080). `ants-mcpd` sweeps at start. |
| `Ants8080ARowHeadEndsOnAWholeCharacter` | ANTS-8080 — a `rows_preview` head does not end on half a surrogate pair. |
| `Inv9OffloadPrecedesRecordDispatch` | INV-9 — `mcp::offloadBody(` precedes `recordDispatch(` in the dispatch body; `read_spill` schema registered. |
| `Inv10ReadSpillWiring` | INV-10 — `registerToolProvider("read_spill"` with `CallerCwdContract::Optional` + `cmdReadSpill`; handler validates `^[0-9a-f]{64}$`. |
| `Inv11FailOpenWiring` | INV-11 — `offloadBody` returns the body on `ensurePrivateDir`/`commit` failure, and removes a spill it cannot make owner-only (ANTS-5104). |
| `Ants5104PreviewLadderIsLinearPerRung` | ANTS-5104 — the `rows_preview` ladder builds each row's JSON once and sums row lengths per rung, rather than re-serialising the growing array for each row. Source scrape; the preview's content stays pinned by the ANTS-4397/4474/4519 cases. |
| `Ants4397ShapeSummaryForLongRows` | ANTS-4397 — a body of few, very WIDE rows carries `rows_preview`: one `{index, bytes, head}` row per row, covering every row where the body prefix covered one. |
| `Ants4519HeadlessShapePreviewIsOmittedNotEmitted` | ANTS-4519 — when a text sample cannot fit for every row, `rows_preview` is omitted entirely (`rows_preview_omitted:true`, `row_count` kept) rather than emitted headless. A bare list of row LENGTHS conveys nothing `row_count` + `bytes` do not, and cost ~1k tokens on the session's most expensive calls. |
| `Ants4474NarrowsHeadsBeforeDroppingThem` | ANTS-4474 — the head gives way by SHRINKING before it gives way by vanishing. When a full-width sample cannot cover every row the width steps down (60 → 40 → 24 → 12) and the narrowest that covers them all is used, reported as `rows_preview_head_chars`. Only when no width covers every row does ANTS-4519's omission apply. A row label, a Markdown heading, a table cell name and a function signature all live in the first ~40 characters, so the narrowed head still answers "what is this row?" — the one question `bytes` cannot. |
| `McpResultOffloadWire.SpilledReplyKeepsItsHandleAndNamesTheRightRows` | ANTS-5356, ANTS-5363 — through a real `ants-mcpd` over stdio: a spilled `workspace_search` reply keeps its handle under `fields` and `read_spill` pages its rows. In `test_claude`. |

## Pre-fix expectation

Against pre-feature code the bundle does not compile (`mcp::offloadBody`,
`mcp::readSpill`, `mcp::isOffloadEligible`, `read_spill` wiring all
absent) — the conformance is "feature present and wired", so the failing
state is a build/link error, then the behavioural asserts above.

Label: `features;fast`. Built into the `test_core` bundle (do NOT
`add_executable`).
| `Inv15PreservesTopLevelFields` | INV-15 (ANTS-4692) — the body's own top-level members survive an offload. A `roadmap_query`-shaped body keeps `source`, `file_in_sync`, `path` and `count`; the dominant array does not come back and is not an omission (`head_rows_key` names it); the envelope stays strictly smaller than the body. |
| `Inv15FloorCapOverrideAndCollision` | INV-15 — the four edges. A `*_checked:false` survives however much the ordinary members have spent (the protected floor), because dropping it reads as a clean pass over nothing examined. The floor does not lift the PER-MEMBER cap: an oversized protected key is still dropped, and NAMED in `preserved_omitted`. A body's `ok:false` overrides the envelope's placeholder. A body member named `handle` does not overwrite the spill handle. |
| `Ants7919ExportNamesTheWholeReadRoutes` | ANTS-7919 — a call with `mode:"export"` spills with `spill_path` (the spill file) and a hint naming it and `read_spill`, without the ask-for-less advice, since an export is every item by design. Another call carries no `spill_path`. |
| `Inv15NoPreservationAboveParseCap` | INV-15 — a body over `kStructuredParseMaxBytes` is never parsed, so nothing is preserved AND no `preserved_omitted` is emitted. A guard against over-firing rather than a red-to-green case: it passes against pre-fix code too, because pre-fix preserved nothing anywhere. |
| `Ants7372HeadIsShortBesideHeadRows` | INV-16 (ANTS-7372) — beside at least one `head_rows` row, `head` is a strict prefix of at most 256 bytes. |
| `Ants7372LongSpillAdviceOncePerTool` | INV-17 (ANTS-7372) — with the hint latch on, a tool's second spill carries the short read path in `hint` and no `rows_preview_hint`; another tool still gets the long forms. |
