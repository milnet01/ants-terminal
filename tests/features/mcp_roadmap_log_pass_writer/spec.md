# Feature test — roadmap_log pass-headings writer (ANTS-2126)

Drives the `cmdRoadmapLog*ForTest` seams against a seeded
`#### Pass N.M` heading-format `ROADMAP.md` in a `QTemporaryDir`, plus
pure-helper unit cases for `PassHeadingWrite`. Verifies the writer that
ANTS-2031 punted (it shipped only the `format_mismatch` refusal). The
spec these invariants implement is `docs/specs/ANTS-2126-roadmap-log-heading-format-writer.md`; the INV
numbers below are this test file's own namespace (distinct from the
design spec's INV-1..16 and from the format-mismatch test's INVs).

- **INV-2** — `op:append` with a valid `pass` writes a `#### Pass <pass>
  <headline>` + `- **Status**: <keyword>` block at the end of the named
  section and returns `id:"PASS-<major>-<minor>[-<sub>]"` +
  `format:"pass-headings"`. The written block re-parses through the
  reader to the intended id/status/headline (round-trip, INV-12).
- **INV-3** — `op:append` refuses `bad_args` when `pass` is absent, when
  `pass` is malformed, or when `status` is absent, and `too_large` for
  a headline over its cap; the file is untouched.
- **INV-4** — `op:flip` by `PASS-N-M` id rewrites the located pass's
  `- **Status**:` line to the new keyword; every other byte is identical.
- **INV-5** — flip preserves the Status line's style: keyword-only stays
  keyword-only, emoji-only stays emoji-only, emoji+keyword keeps both.
- **INV-6** — flip of a pass with no `- **Status**:` line inserts one
  under the heading.
- **INV-7** — `op:flip_batch` flips N passes by id in one commit; an
  unresolvable id lands in `skipped[]` while the rest apply. With
  `dry_run` it reports `would_flip_count` and leaves the file untouched.
- **INV-8** — `op:annotate` appends `note` as a body line at the end of
  the pass block, status unchanged; an empty note refuses `bad_args`.
- **INV-10** — no pass write path mutates `.roadmap-counter` (byte-equal
  before/after an append).
- **INV-11/12** — `passStatusKeyword` round-trips through the reader to
  the intended emoji; an appended pass re-parses to its reported id.
- **INV-13** — when a pass has two `- **Status**:` lines, flip targets
  the first; the second is byte-identical.
- **INV-14** — `op:append_batch` skip-and-continue: a malformed entry
  lands in `skipped[]` while valid entries commit; an all-invalid batch
  leaves the file untouched. The call-level `pass` (ANTS-4354) and
  `status` (ANTS-6372) are each the fallback for a bullet naming none; a
  bullet's own value wins. Two bullets cannot name one pass: the later is
  skipped `id_taken`. Cases `Ants4354…` and `Ants6372…`, and the store
  route's `RoadmapPassStoreWrite.Ants6372…`.
- **INV-15** — `op:append` into an empty section inserts the block under
  the section heading.
- **INV-16** — a stray `pass` arg on a GFM/ants-v1 roadmap is ignored,
  not refused (the normal bullet still writes).
- **INV-17** (ANTS-4117) — on a roadmap whose pass blocks are separated by
  a `---` rule, an appended block copies its section's last block: it closes
  with one where that block does, and otherwise the rule moves onto that
  block (ANTS-6734); a roadmap that does
  not use them is byte-unchanged in shape. Detected from the file (a `---`
  whose next non-blank line is a `#### Pass` heading), never assumed. Both
  the write and `dry_run` envelopes echo the rendered block as `bullet`,
  so a caller who did not preview can still see what was written. The
  rendered SHAPE is otherwise unchanged and stays ANTS-2126 § 2.2's: the
  canonical Status keyword (not the caller's `status` word), `body`
  verbatim, and no `kind`/`source`/`lanes`/`layman` slot — the `pass`
  schema description now states all three so it is knowable before the
  call rather than after it.

Pure-helper unit cases additionally cover `passStatusKeyword` (the total
4→keyword map) and `passIdFromDesignator` (leading-zero stripping).

## ANTS-6928 — the writers' dates

The date a flip writes on a Status line, and the date on an annotate note, are
`RoadmapClock::today()`. *Test:* `Ants6928WriterDatesReadTheRoadmapClock`.

## ANTS-7272 — every writer reads the reader's Status line

The redate, the resolution note and the house-word vote all act on the first
`Status` line whose value classifies, the line the reader reads. A
content-free `- **Status**:` line above it is skipped. *Test:*
`Ants7272EmptyStatusLineIsSkippedByEveryWriter`.

## ANTS-7428 — an unknown section is refused like every other route's

`op:append` to a section the file does not hold refuses `bad_section` with
ranked `candidates[]` and `sections_total`, or `bad_case` with
`canonical_slug` when only the case differs; both carry
`format:"pass-headings"`. *Test:* `Ants7428SectionRefusalRanksCandidates`.

## ANTS-7273 — an all-refused dry run says it was a dry run

An `append_batch` dry run whose every bullet is refused carries
`dry_run:true`, as the store path's reply does. *Test:*
`Inv14AppendBatchPartial`.
