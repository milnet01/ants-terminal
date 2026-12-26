# Feature: similar_code `include_bodies` (ANTS-2156)

Test contract for the exemplar-retrieval enhancement. Vestige Obs #16:
before writing a new subsystem the agent did ~13 read/grep round-trips,
the expensive half being "show me this codebase's canonical example of
pattern X" — `similar_code` / `workspace_search` return MATCH LINES
(pointers), so to copy an idiom the agent opened each whole file anyway.

Per the reporter's offered alternative (reuse-first, CLAUDE.md §3), this
is implemented as an `include_bodies` option on the existing
`similar_code` verb rather than a new verb: when true, each (already
top-N, score-ranked) match also carries the FULL enclosing definition —
`symbol`, `body` lines, `body_start_line`/`body_end_line`,
`body_truncated` — extracted via the existing `ReadRegion` symbol-body
slicer. One call returns the complete idiom.

The behavioural invariants drive `cmdSimilarCode` on a bare
`RemoteControl`; the wiring invariant source-greps the handler + schema.

## Invariants

- **INV-1** — a shape query with `include_bodies` locates a function and
  the match carries its full multi-line body.
- **INV-2** — `cmdSimilarCode` honours `include_bodies`, reuses
  `ReadRegion::extract`, emits `body_unavailable` on a non-resolving
  signature, and the `similar_code` schema advertises the option.
- **INV-3** (ANTS-6642) — through `cmdSimilarCode`, a match whose name the
  file defines more than once carries `body_unavailable` and no `body`, as
  `find_definition`'s `include_body` refuses an ambiguous name.
- **INV-4** (ANTS-7016) — with `claude.mcp_redact_secrets` on (the default),
  each `body` line from `cmdSimilarCode` has its secrets blanked to
  `[REDACTED:<kind>]`, as read_region's are.
- **INV-5** (ANTS-7127) — a body with a blanked secret carries `redacted`, the
  count read_region reports.
- **INV-6** (ANTS-5234) — each body is cut at 8192 bytes, or at
  `max_body_bytes`, and `body_truncated` says so; `max_body_bytes:0` leaves
  read_region's own cap.

## Out of scope (v1)

Canonical-ness ranking beyond structural similarity (call-count /
recency / convention-proximity, named in the roadmap) — v1 ranks by the
existing similarity score. A concept-STRING query (vs a code shape) stays
`workspace_search`'s job; this reuses the shape matcher.

## Pre-fix check

Against pre-fix code the `include_bodies` arg, `scSymbolFromSignature`,
and the schema property are absent → INV-2's greps fail. Verified before
wiring.

Label: `features;fast`.
