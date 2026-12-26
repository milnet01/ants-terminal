# spec_log — test contract

Behavioural conformance for the `spec_log` MCP verb (ANTS-1963). Drives
the pure `SpecLog` transforms directly + the `RemoteControl::cmdSpecLog`
handler (caller_cwd canonical root, m_main-independent) for routing,
refusals, atomicity.

Invariants exercised (docs/specs/ANTS-1963-spec-log-mcp-tool-write.md §3 / §6):

- T1 — set_status rewrites only the Status line; no Status line, header field
  or title → unrecognised_format.
- T2 — append_loop appends a bullet at the end of an existing Cold-eyes
  loop log section, before any trailing `## ` section.
- T3 — append_inv appends INV-N at the end of the Invariants section with
  the *Test:* clause on its own indented line; existing INVs unchanged.
- T4 — append_inv with an existing inv_id → bad_args; malformed inv_id →
  bad_args.
- T5 — append_loop on a spec with no Cold-eyes loop log section creates
  the section at EOF.
- T6 — refusals: bad op → bad_mode; malformed id → bad_id; path "../x" →
  bad_path; neither id nor path → bad_id; absent spec file → not_found.
- T7 — atomicity: the setForceSpecWriteFailForTest seam leaves the
  original byte-identical and returns write_failed.
- T8 — fenced-region safety: a `## ` line inside a fence within a section
  does not prematurely end the section for append.
- T11 — (ANTS-2136) `dry_run:true` returns the resolved landing `line` and
  `bytes` (would-be size, replacing `bytes_written`) for all three ops
  (set_status / append_inv / append_loop) WITHOUT writing the spec; the
  file is byte-identical to its pre-call content. Parity with
  `roadmap_log` / `changelog_log` dry_run.
- T12 — (ANTS-3724) a successful write returns `bytes_written` as the
  ADDED-bytes delta (post-write size minus pre-write size, which is
  NEGATIVE when a `set_status` replacement is shorter than what it
  replaced) and `file_bytes` as the whole file. Parity with `roadmap_log`
  (ANTS-3702) / `changelog_log` (ANTS-3723). Neither field appears on a
  dry_run preview, which reports `bytes` instead.
- T13 — (ANTS-4114) `set_status` reports `previous_status`: the replaced
  value, space-joined across the field's continuation lines (a wrapped
  Status reports its whole extent, not just the opener), on the write
  envelope AND the `dry_run` preview, as does `append_status`.
  `append_loop` and `append_inv` omit the key — an
  empty string there would read as "the Status was blank". The verb
  validates no vocabulary, so this is the caller's only project-agnostic
  read of the one in use.
- T14 — (ANTS-6434) a spec the `id` route finds that resolves outside the
  project root, by a symlink, refuses `bad_path` from `spec_log` and from
  `spec_query`, and the outside file is left byte-identical.
- T14 — (ANTS-5476) a blank line inside a table-shaped loop log does not
  end it: rows after the gap with the header's column count are the same
  table, so append_loop writes after the log's last row. A second table
  (a row followed by its own separator) is not part of the log.
- T15 — (ANTS-5769) a bullet-shaped loop log's direction is inferred from
  its first and last rows: by leading loop number, else by date. A
  newest-first log takes the row above its first row; an oldest-first or
  ambiguous one takes it at the section's end. `row_order` reports which.
- T16 — (ANTS-4959) `append_status` adds `status` after one space at the
  end of the Status field's LAST line and changes no other byte; `line`
  names that line. No Status field → unrecognised_format; an empty
  `status` → bad_args. ANTS-6364: the write and the `dry_run` preview both
  return `new_status`, the field as it reads after the edit.
- T17 — (ANTS-5346) a loop-log section that holds no rows and links exactly
  one relative `.md` file sends `append_loop` to that file: the row lands
  there, the spec is byte-identical, `path` names the file written and
  `followed_from` the spec. A link to a missing file refuses `not_found`
  naming it; a link leaving the project refuses `bad_path`.
- T18 — (ANTS-6652) a `status`, `label` or `body` holding a line break
  refuses `bad_args` from `set_status`, `append_status` and `append_loop`,
  and nothing is written. *Test:* `Ants6652LineBreakInAOneLineFieldRefuses`.
- T19 — (ANTS-6652) a table inside a fenced example is not a loop log: a
  spec whose only table is fenced gets a new loop-log section. *Test:*
  `Ants6652FencedTableDoesNotBlockANewLoopLog`.
- T20 — (ANTS-6972) append_inv writes into the section its duplicate guard
  reads, SpecParse::invariantsSection: a fenced `## Invariants` example before
  the real section is skipped, so an id only in the example is accepted and an
  id in the real section is refused. *Test:*
  `Ants6972AppendInvSkipsAFencedInvariantsExample`.
- T21 — (ANTS-7022) a loop log whose latest row is a `**<label>** — <body>`
  paragraph gets a paragraph row (`row_shape` "paragraph"), one blank line
  from its neighbours, at the end its rows run towards; an empty `label`
  refuses bad_args. Where the section's last non-blank line closes a
  doc-examples region, a bullet or paragraph row goes above that marker.
  *Test:* `Ants7022ParagraphRowGoesInsideTheDocExamplesRegion`.
- T22 — (ANTS-6833) append_inv writes the specs' shape: the bullet line,
  then `  *Test:* ...` and each further line of `test` (a `*Breaks when:*`)
  on its own indented line. A body or test already ending in "." gets no
  second one, and a test that names its own `*Test:*` gets no second.
  *Test:* `Ants6833AppendInvTestClauseOnItsOwnLine`.
- T23 — (ANTS-7031) append_inv refuses `bad_args` when `inv_id` or
  `body` holds a line break, and writes nothing; `test` keeps its
  one-line-per-clause form. A table cell's carriage return, alone or before a
  line feed, becomes `<br>` as a line feed does.
  *Test:* `Ants7031LineBreakInAnInvOrCellIsNotWrittenRaw`.
- T24 — (ANTS-7255) `loopLogPointer` finds the log's heading and reads its
  rows as `append_loop` does: a `**<label>** — ` paragraph row means the log
  is here, and a plain `## Loop log` heading can hold the pointer.
  *Test:* `Ants7255PointerReadsRowsAndHeadingsAsAppendLoopDoes`.
- T25 — (ANTS-7255) two plain `## Loop log` headings refuse
  `unrecognised_format`, as two Cold-eyes ones do, and open no third log.
  *Test:* `Ants7255RefusesWhenThePlainLoopLogIsDuplicated`.
- T26 — (ANTS-7891) a bullet directly under a `**<label>** — ` paragraph row,
  with no blank line between, is that row's finding and not a row: the log
  still takes a paragraph row. A bullet after a blank line is a row.
  *Test:* `Ants7891FindingBulletsUnderAParagraphRowAreNotRows`.
- T27 — (ANTS-5412) `body`, `test`, `cells` and `status` are stripped of
  leaked tool-call markup before they are written; the reply names matched
  parameters in `scrubbed_params` and other removed text in
  `removed_fragments`. *Test:* `Ants5412AppendInvScrubsLeakedToolMarkup`.
- T28 — (ANTS-5690) `set_status` and `append_status` edit a Status written as
  `- **Status:**` or `> **Status:**` in that form. `set_status` adds an absent
  one after the header's first run of fields, else under the title, and the
  reply carries `inserted:true`. *Test:* `Ants5690ListQuoteAndAbsentStatus`.
- T29 — (ANTS-5797) with no link, one backticked relative path ending
  `loop-log.md` is the pointer T17 follows; another file named in prose
  is not. *Test:* `Ants5797BacktickedPathIsAPointer`.
- T30 — an added Status goes above a last field that owns a list or a fence, so
  a second `set_status` removes none of its lines.
  *Test:* `InsertedStatusLeavesAFieldsOwnBlockAlone`.
- T31 — a pointer to a file absent beside the spec is tried from the project
  root. *Test:* `BacktickedLoopLogMayBeRootRelative`.
