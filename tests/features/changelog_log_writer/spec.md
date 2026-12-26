# ANTS-1548 — changelog_log MCP tool

## Problem

The per-change CHANGELOG entry is a hand-written Edit (read the file for
context, then format a Keep-a-Changelog bullet under the right
`### <category>` in `## [Unreleased]`). That costs formatting prose +
a Read every time. `changelog_log` renders + splices the entry
server-side.

This ships the two token-saving modes against the project's actual
Keep-a-Changelog format (the 2026-05-18 proposal's "emoji-dated
section" shape does not match the current CHANGELOG, which uses standard
Added/Changed/Deprecated/Removed/Fixed/Security categories). The
`roadmap_log op:flip also_write_changelog` integration (mode 3) is
deferred — tracked separately.

## Invariants

### INV-1 — kind → category mapping

`ChangelogLog::kindToCategory` maps roadmap `Kind:` values onto the six
canonical categories: feature/implement/enhancement → Added;
fix/doc-fix/audit-fix/review-fix → Fixed; security → Security; all
other kinds → Changed.

### INV-2 — bullet formatting

`ChangelogLog::formatBullet(summary, body, id)` renders
`- **<summary>**`, appends ` (<id>)` only when `id` is non-empty, and
indents each non-empty `body` line two spaces. No trailing newline.

### INV-3 — insert under existing category, most-recent-first

`insertUnreleasedEntry` inserts the bullet at the TOP of the named
category's list within `## [Unreleased]` (right after the heading +
spacer), leaving older entries below.

### INV-4 — create missing category in canonical order

When the category heading is absent, it is created in canonical order
(Added, Changed, Deprecated, Removed, Fixed, Security) within the
Unreleased section, and `created_category` is reported.

### INV-5 — refusals

`not_unreleased` when there is no `## [Unreleased]` heading;
`bad_category` for a non-canonical category;
`feature_grouped_section` (INV-11) when the section is feature-grouped.
The `changelog_log` handler adds `no_changelog`, `id_not_in_roadmap`
(add_from_roadmap), `missing_field`, and `bad_mode` (unknown op).

### INV-6 — op:"add" end to end

`cmdChangelogLog` op:"add" with {caller_cwd, summary, kind} writes the
bullet under the derived category in the project's CHANGELOG.md
atomically, returning {ok, op, file, category, line, bytes_written}.

### INV-7 — op:"add_from_roadmap" reuses bullet prose

op:"add_from_roadmap" with {caller_cwd, id} pulls the cited ROADMAP
bullet's headline (→ summary) and `Layman:` line (→ body) verbatim and
derives the category from the bullet's `Kind:`. A missing id refuses
`id_not_in_roadmap`.

The reused headline is collapsed to a single line via the same
newline/whitespace-run folding `roadmap_query` already applies to
`headline_oneline` (ANTS-1868) — a wrapped multi-line ROADMAP
headline cannot leak a hard newline into the rendered CHANGELOG
bullet's bold summary.

### INV-8 — caller_cwd Required + descriptor

`changelog_log` is classified `Required` in `callerCwdContractFor` and
registered with the Required contract; the descriptor names the tool
and its ops.

### INV-9 — malformed-section advisory (ANTS-2125)

When the `## [Unreleased]` section already interleaves non-heading prose
(a `---` rule, a stray footer/separator, a flush-left paragraph) between
its `### <category>` blocks, the insert still lands in canonical order
but the result carries a non-blocking advisory:

- `insertUnreleasedEntry` sets `malformed_section = true` and
  `malformed_line` to the 1-based first offending line (detected on the
  pre-insert body); a clean section leaves `malformed_section = false`
  and `malformed_line = -1`.
- `cmdChangelogLog` / the `add_batch` envelope carries an `advisory`
  string on a successful write into a malformed section, omitted for a
  clean one.

Scanning starts only once the first `### ` category heading is seen, so
a legitimate description paragraph directly under `## [Unreleased]`
(before any category) is not flagged. Mirrors roadmap_log's
`possible_duplicates` advisory shape.

**ANTS-4103 — two shapes the scan must NOT flag.** Both used to arrive
attached to a *successful* write, so they read as "the write worked but
your file is malformed" and invited a restructuring edit to a file that
needed none.

- **An HTML comment**, on one line or several. It does not render, so it
  is never prose a reader sees wedged between blocks. Tracked across
  lines so a multi-line comment block is skipped whole.
- **Prose between a `### ` heading and that block's FIRST bullet** — the
  heading's own description. This is the general form of the shape this
  verb's `op:"add_subsection"` writes (dated topic heading, blank,
  flush-left body prose, blank, then bullets), so the scanner was flagging
  its own canonical output. That exact layout reaches the scan through
  `op:"normalize"`; a purely feature-grouped section refuses a flat
  `op:"add"` earlier, at the ANTS-3416 gate.

The stray-footer shape ANTS-2125 exists for arrives **after** a block's
bullets and still trips — `kMalformedChangelog` puts its `---` two lines
below `### Added`'s bullet, so INV-9's original assertion is unchanged.
The bullet-seen flag resets at each `### `.

**ANTS-7056 — a dated topic (`ChangelogLog::isDatedTopic`) is not a category
heading.** Its body is prose by design, as `changelog_query mode:"lint"` reads
it, so nothing under it is flagged. The next flat `### ` heading starts the
check again. Test: `Ants7056DatedTopicProseIsNotFlagged`.

### INV-10 — add_from_roadmap reuses the untruncated headline (ANTS-2127)

`op:"add_from_roadmap"` builds the bold summary from the bullet's
untruncated headline (`BulletRecord.headlineFull`, ANTS-2075), not the
120-char display cap (`headline`, ANTS-1811). A roadmap headline longer
than 120 chars renders in full in the CHANGELOG with no `…` ellipsis
leaked into the bold span. Applies to both the single op and the
`add_batch` per-entry path.

### INV-11 — feature-grouped section refusal (ANTS-3416)

When the `## [Unreleased]` section is **feature-grouped** — its direct
`### ` children are dated topic headings (`### <id> — <topic> (<date>)`,
newest-first, the MAME Curator house style) with `**Bold**` category runs
(`**Fixed**`, inline `**Security:**`) beneath, rather than flat
Keep-a-Changelog `### <category>` blocks — `insertUnreleasedEntry` refuses
with `feature_grouped_section` (no rewritten body) rather than inserting a
flat `### <category>` block that would land mis-ordered at the section end.
The refusal message names the first dated-topic heading line so the caller
can hand-edit. `cmdChangelogLog` / `add_batch` propagate the refusal (single
op returns it; batch routes each entry to `skipped[]`) and leave
CHANGELOG.md untouched.

Detection requires all three signals, to keep the refusal precise (never
block a legitimate insert): ≥1 `### ` heading, NONE of them a canonical
category word (a single canonical heading → flat layout, handled by the
normal insert + the INV-9 advisory), and ≥1 flush-left `**Bold**` run line.
A list-item bold run (`- **summary**`) counts too, the shape
op:"add_subsection" writes (ANTS-3803). A section whose every `### `
heading is a dated topic (`### YYYY-MM-DD …`, the date parsed by
`ChangelogLog::isDatedTopic`, changelog_query's rule too) needs no bold
run: its topics may carry plain prose (ANTS-4946). The refusal calls the
headings topics, since an undated one can trip it (ANTS-7292).

### INV-12 — new bullets copy the block's style (ANTS-6800)

op:"add" and each op:"add_batch" entry on a flat section render through
`unreleasedBulletStyle`, which reads the bullets under the target
`### <category>`, else any bullet in `[Unreleased]`: bold or plain; for
plain, the wrap width (the widest line, 40 to 120, when a bullet wraps)
and whether the id sits before the final period; and whether bullets are
separated by blank lines. With no bullets the style is INV-2's.
*Tests:* `changelog_log_writer.Ants6800BulletStyleIsReadFromTheFile`,
`changelog_log_add_batch.Ants6800NewBulletsMatchThePlainWrappedStyle`.

## Test plan

INV-1..5 are exercised behaviourally on the pure `ChangelogLog` helpers.
INV-6/7 drive `cmdChangelogLog` against a seeded temp project
(CHANGELOG.md + ROADMAP.md). INV-8 is source-scrape. INV-9 drives both
the pure helper (malformed vs clean) and the handler (advisory present
vs absent). INV-10 drives `add_from_roadmap` with a >120-char headline
and asserts no ellipsis leaks into the rendered bullet.

### ANTS-5484 — dated release for a versionless project

`closeUnreleasedDated` closes `## [Unreleased]` under `## <date>`
(changelog-format.md § 4.1) and opens a fresh `[Unreleased]` above it. When
that day's heading already exists it merges instead: each `### <Category>`
block joins the same category there, new bullets first, and a missing
category is created in § 4.2 order; the reply carries `merged:true`. It
refuses `bad_args` on a date that is not YYYY-MM-DD, `nothing_to_release`
on an empty section, and `merge_unsupported` when a merge meets text outside
a category block. The verb takes it as `op:"release"` with `dated:true`,
which refuses `bad_args` alongside a `version`. *Tests:*
`Ants5484DatedCloseAndSameDayMerge`, `Ants5484DatedReleaseThroughTheVerb`.

### ANTS-5522 — a release writes its theme

`op:"release"` takes a one-line `theme`. `closeUnreleased` writes it as
`**Theme:** <theme>` under the new version heading, with a blank line either
side, and it leads `released_body`; the reply echoes `theme`. It refuses
`bad_args`, writing nothing, on a theme of two lines, a theme that is not a
string, a section that already has a `**Theme:**` line, and `dated:true`.
*Test:* `Ants5522ReleaseWritesTheTheme`.

### ANTS-5108 — a `### ` heading is read as the reader reads it

The writer treats a line as a category heading only at column 0 and
outside a code fence, as `ChangelogQuery::parse` does. An indented or
fenced `### Added` inside a bullet is not an insert target, a normalize
boundary, or a block in a same-day dated merge. The reader is the
oracle: an inserted entry parses under the category it was written to.
*Tests:* `Ants5108IndentedHeadingIsNotAnInsertTarget`,
`Ants5108FencedHeadingIsNotAnInsertTarget`,
`Ants5108NormalizeKeepsAnIndentedHeadingInItsBullet`,
`Ants5108DatedMergeIgnoresAnIndentedHeading`.

### ANTS-5673 — a Fixed entry does not inherit a fix item's Layman line

A fix item's Layman line describes the defect. So `add_from_roadmap`
does not reuse it as the body when the entry's category is Fixed and
the item's kind maps to Fixed (`ChangelogLog::inheritsLaymanBody`). The
reply hands the line back as `layman_body_omitted`. An explicit `body`
still wins, and any other item keeps inheriting its Layman line.
*Test:* `Ants5673FixedEntryDropsTheDefectLayman`.

### ANTS-6624 — a placeholder note releases nothing

Both release paths refuse `nothing_to_release` when `[Unreleased]` holds only
headings, comments and paragraphs wrapped whole in parentheses, such as the
skeleton's `(Nothing yet. …)`. An entry beside such a note still releases.
*Test:* `Ants6624PlaceholderNoteIsNothingToRelease`.

### ANTS-6030 — a release date is an ISO date

`op:"release"` with a `date` that is not `YYYY-MM-DD` refuses `bad_args` and
writes nothing.
*Test:* `Ants6030ReleaseDateMustBeIso`.

### ANTS-7075 — a moved size cap is reported

`op:"release"` moves a positive `max_body_bytes` into 2000–1048576. When that
changes it, the reply carries `max_body_bytes_effective`; a value used as given
adds nothing.
*Test:* `Ants4561ReleasedBodyIsCappedAndSaysSo`.
