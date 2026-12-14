# roadmap_query mode:"export" — a project's whole roadmap in one reply (ANTS-7901)

## Context

Another program (Hearth's Roadmap window) reads a project's roadmap through
`ants-mcpd --call roadmap_query`. The list path cuts each reply near 20 KB
and each body near 2,000 characters, so a whole roadmap took dozens of calls.
`mode:"export"` returns it in one.

## Contract

`roadmap_query` with `mode:"export"` returns every item of the caller's live
roadmap, each with its whole body, plus every `##` and `###` heading, in one
reply with no paging. Items the store renders into archive files are not
included, as in every other mode; an id fetch names them in `archived_ids`. An MCP client still gets the dispatcher's offload for a
large reply, whose envelope names the spill file in `spill_path` and
`read_spill` as the ways to read it whole (ANTS-7919); `--call` turns the
offload off, so a local caller reads the reply whole.

## Invariants

- **INV-1** — On a store-served project, `mode:"export"` returns every item,
  with no `truncated` or `next_offset`, and each item's `body` whole: the
  same text an id fetch returns. `sections` lists every `##` and `###`
  heading in file order, each with `slug`, `headline` and `level`.
  *Test:* `Inv1ExportReturnsEveryItemWhole`.
- **INV-2** — An argument that narrows or pages the rows (`id`, `ids`,
  `section`, `version`, `query`, `body_match`, `kind`, `source`,
  `shipped_since`, `shipped_until`, `source_group`, `offset`, `limit`,
  `bullet_fields`, or a `status` other than `all`), and one that shapes bodies
  (`max_body_bytes`, `body_from_end`, `include_body:false`), is refused with
  `bad_mode_combo`, never ignored. Rows follow the list path's rule: rollup
  and narrator bullets only when `include_section_headers` /
  `include_narrator_bullets` asks.
  *Test:* `Inv2ExportRefusesNarrowingArguments`.

INV-1 and INV-2 fail against the code before ANTS-7901, which refuses the
mode as `bad_mode`.

## Build

Compiled into the `test_claude` bundle. Label `features;fast`.
